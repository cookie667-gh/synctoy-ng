#include "synctoy/snapshot_store.h"
#include "synctoy/execution_journal.h"

#include "execution_journal_limits.h"
#include "execution_preview.h"
#include "execution_hash.h"
#include "execution_staging.h"
#include "snapshot_binary.h"
#include "snapshot_path.h"
#include "snapshot_store_test_access.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <aclapi.h>
#include <sddl.h>
#include <winternl.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef __linux__
#include <cstdio>
#include <dirent.h>
#include <linux/magic.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/vfs.h>
#endif

namespace synctoy
{
namespace fs = std::filesystem;
namespace
{

constexpr std::array<std::uint8_t, 8> current_magic{'S', 'T', 'N', 'G', 'C', 'U', 'R', 'R'};
constexpr std::uint32_t current_version = 1;
constexpr std::size_t current_size = 40;
constexpr std::string_view generation_prefix = "snapshot-";
constexpr std::string_view generation_suffix = ".bin";
constexpr std::size_t generation_digits = 20;

enum class DirectorySharing { allow_rename, deny_rename };

std::string generation_filename(std::uint64_t generation)
{
    std::array<char, generation_digits> digits{};
    const auto end = std::to_chars(digits.data(), digits.data() + digits.size(), generation).ptr;
    const auto digit_count = static_cast<std::size_t>(end - digits.data());
    std::string name(generation_prefix);
    name.append(generation_digits - digit_count, '0');
    name.append(digits.data(), digit_count);
    name.append(generation_suffix);
    return name;
}

class StoreIoError : public std::system_error
{
public:
    StoreIoError(std::string_view operation, std::error_code error)
        : std::system_error(error), message_(std::string(operation) + ": " + error.message()) {}

    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

[[noreturn]] void io_error(std::string_view operation, std::error_code error)
{
    throw StoreIoError(operation, error);
}

#ifdef _WIN32
using NativeHandle = HANDLE;
const auto invalid_handle = INVALID_HANDLE_VALUE;
void close_handle(NativeHandle handle) { CloseHandle(handle); }
#else
using NativeHandle = int;
constexpr auto invalid_handle = -1;
void close_handle(NativeHandle handle) { close(handle); }
#endif

class Handle
{
public:
    explicit Handle(NativeHandle handle = invalid_handle) : handle_(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, invalid_handle)) {}
    Handle& operator=(Handle&& other) noexcept
    {
        std::swap(handle_, other.handle_);
        return *this;
    }
    ~Handle()
    {
        if (*this)
            close_handle(handle_);
    }

    NativeHandle get() const { return handle_; }
    explicit operator bool() const { return handle_ != invalid_handle; }

private:
    NativeHandle handle_;
};

#ifdef _WIN32

std::error_code windows_code(DWORD error)
{
    return {static_cast<int>(error), std::system_category()};
}

[[noreturn]] void windows_error(std::string_view operation, DWORD error = GetLastError())
{
    io_error(operation, windows_code(error));
}

template<typename Function>
Function nt_function(const char* name)
{
    const auto address = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), name);
    if (!address)
        io_error(name, std::make_error_code(std::errc::operation_not_supported));
    return reinterpret_cast<Function>(address);
}

auto status_converter()
{
    using ConvertStatus = ULONG (NTAPI*)(NTSTATUS);
    static const auto convert = nt_function<ConvertStatus>("RtlNtStatusToDosError");
    return convert;
}

void check_handle(const Handle& handle, bool directory)
{
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &info, sizeof(info)))
        windows_error("cannot inspect snapshot store object");

    if ((info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        throw SnapshotFormatError("snapshot store does not allow reparse points");
    if (GetFileType(handle.get()) != FILE_TYPE_DISK
        || ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory)
    {
        throw SnapshotFormatError(directory ? "snapshot store component is not a directory"
                                            : "snapshot store entry is not a regular file");
    }
}

DWORD windows_directory_sharing(DirectorySharing sharing)
{
    return FILE_SHARE_READ | FILE_SHARE_WRITE
        | (sharing == DirectorySharing::allow_rename ? FILE_SHARE_DELETE : 0);
}

Handle open_anchor(const fs::path& anchor, DirectorySharing sharing = DirectorySharing::allow_rename)
{
    Handle handle(CreateFileW(anchor.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        windows_directory_sharing(sharing), nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!handle)
        windows_error("cannot open snapshot store anchor");
    check_handle(handle, true);
    return handle;
}

constexpr ULONG nt_open_existing = 1; // FILE_OPEN
constexpr ULONG nt_create_new = 2; // FILE_CREATE
constexpr ULONG nt_open_or_create = 3; // FILE_OPEN_IF

Handle open_windows_relative(const Handle& parent, const fs::path& name, ACCESS_MASK access,
    ULONG sharing, ULONG disposition, DWORD& error, PSECURITY_DESCRIPTOR security = nullptr,
    ULONG object_options = 0)
{
    // A native relative open uses the already inspected directory handle.
    // Rebuilding a Win32 path here would reopen all ancestor components.
    using OpenFile = NTSTATUS (NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
        PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    static const auto open_file = nt_function<OpenFile>("NtCreateFile");

    const auto& text = name.native();
    if (text.empty() || text.find_first_of(L":/\\") != std::wstring::npos
        || text.find(L'\0') != std::wstring::npos
        || text.size() > std::numeric_limits<USHORT>::max() / sizeof(wchar_t))
    {
        throw SnapshotFormatError("invalid snapshot store path component");
    }
    UNICODE_STRING native_name{};
    native_name.Length = native_name.MaximumLength = static_cast<USHORT>(text.size() * sizeof(wchar_t));
    native_name.Buffer = const_cast<wchar_t*>(text.data());
    OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    attributes.RootDirectory = parent.get();
    attributes.ObjectName = &native_name;
    attributes.SecurityDescriptor = security;
    constexpr ULONG case_insensitive = 0x40; // OBJ_CASE_INSENSITIVE
    constexpr ULONG dont_reparse = 0x1000; // OBJ_DONT_REPARSE
    attributes.Attributes = case_insensitive | dont_reparse;
    IO_STATUS_BLOCK status_block{};
    HANDLE opened = INVALID_HANDLE_VALUE;
    constexpr ULONG synchronous = 0x20; // FILE_SYNCHRONOUS_IO_NONALERT
    constexpr ULONG open_reparse_point = 0x00200000; // FILE_OPEN_REPARSE_POINT
    const auto status = open_file(&opened, access | SYNCHRONIZE, &attributes, &status_block, nullptr, 0,
        sharing, disposition,
        synchronous | open_reparse_point | object_options, nullptr, 0);
    error = status < 0 ? status_converter()(status) : ERROR_SUCCESS;
    return Handle(status < 0 ? invalid_handle : opened);
}

Handle open_relative(const Handle& parent, const fs::path& name, bool directory,
    DirectorySharing directory_sharing = DirectorySharing::allow_rename)
{
    const auto access = FILE_READ_ATTRIBUTES | (directory ? FILE_LIST_DIRECTORY : FILE_READ_DATA);
    const auto sharing = directory ? windows_directory_sharing(directory_sharing)
                                   : FILE_SHARE_READ | FILE_SHARE_DELETE;
    DWORD error;
    auto handle = open_windows_relative(parent, name, access, sharing, nt_open_existing, error);
    if (!handle && error == ERROR_FILE_NOT_FOUND)
        return Handle{};
    if (!handle)
        windows_error("cannot open snapshot store entry", error);
    check_handle(handle, directory);
    return handle;
}

std::uint64_t file_size(const Handle& file)
{
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size))
        windows_error("cannot size snapshot store file");
    return static_cast<std::uint64_t>(size.QuadPart);
}

std::size_t read_some(const Handle& file, std::span<std::uint8_t> bytes)
{
    DWORD count = 0;
    if (!ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr))
    {
        const auto error = GetLastError();
        if (error == ERROR_HANDLE_EOF)
            return 0;
        windows_error("cannot read snapshot store file", error);
    }
    return count;
}

#else

Handle open_anchor(const fs::path& anchor)
{
    Handle handle(open(anchor.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!handle)
        io_error("cannot open snapshot store anchor", {errno, std::generic_category()});
    return handle;
}

Handle open_relative(const Handle& parent, const fs::path& name, bool directory)
{
    auto flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC;
    flags |= directory ? O_DIRECTORY : O_NONBLOCK;
    int opened;
    do
    {
        opened = openat(parent.get(), name.c_str(), flags);
    } while (opened < 0 && errno == EINTR);

    Handle handle(opened);
    if (!handle)
    {
        const auto error = errno;
        if (error == ENOENT)
            return Handle{};
        io_error("cannot open snapshot store entry", {error, std::generic_category()});
    }
    return handle;
}

std::uint64_t file_size(const Handle& file)
{
    struct stat info{};
    if (fstat(file.get(), &info) != 0)
        io_error("cannot inspect snapshot store file", {errno, std::generic_category()});
    if (!S_ISREG(info.st_mode))
        throw SnapshotFormatError("snapshot store entry is not a regular file");
    return static_cast<std::uint64_t>(info.st_size);
}

std::size_t read_some(const Handle& file, std::span<std::uint8_t> bytes)
{
    ssize_t count;
    do
    {
        count = read(file.get(), bytes.data(), bytes.size());
    } while (count < 0 && errno == EINTR);
    if (count < 0)
        io_error("cannot read snapshot store file", {errno, std::generic_category()});
    return static_cast<std::size_t>(count);
}

#endif

using DirectoryVisitor = std::function<void(const Handle&)>;

std::vector<Handle> open_store_chain(const fs::path& root,
    [[maybe_unused]] DirectorySharing sharing = DirectorySharing::allow_rename)
{
    if (root.empty() || root.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
        throw SnapshotFormatError("invalid snapshot store root");
    auto absolute_root = root;
    if (!root.is_absolute())
    {
        if (root.has_root_name() || root.has_root_directory())
            throw SnapshotFormatError("invalid relative snapshot store root");
        std::error_code error;
        absolute_root = fs::current_path(error) / root;
        if (error)
            io_error("cannot resolve snapshot store root", error);
    }

    auto anchor = absolute_root.root_path();
    const auto relative = absolute_root.relative_path();
    auto component = relative.begin();
#ifdef _WIN32
    const auto root_name = absolute_root.root_name().native();
    if (root_name.starts_with(L"\\\\") || root_name.starts_with(L"//"))
    {
        if (root_name == L"\\\\?" || root_name == L"\\\\." || root_name == L"//?" || root_name == L"//."
            || component == relative.end() || component->empty() || *component == "." || *component == "..")
        {
            throw SnapshotFormatError("invalid snapshot store UNC root");
        }
        anchor /= *component;
        ++component;
    }

    anchor.make_preferred();
#endif
    std::vector<Handle> directories;
#ifdef _WIN32
    directories.push_back(open_anchor(anchor, sharing));
#else
    directories.push_back(open_anchor(anchor));
#endif
    for (; component != relative.end(); ++component)
    {
        if (component->empty() || *component == ".")
            continue;
        if (*component == "..")
        {
            if (directories.size() > 1)
                directories.pop_back();
            continue;
        }

#ifdef _WIN32
        auto directory = open_relative(directories.back(), *component, true, sharing);
#else
        auto directory = open_relative(directories.back(), *component, true);
#endif
        if (!directory)
            return {};
        directories.push_back(std::move(directory));
    }
    return directories;
}

Handle open_store(const fs::path& root, const DirectoryVisitor& visit = {})
{
    auto directories = open_store_chain(root);
    if (directories.empty())
        return Handle{};
    if (visit)
        for (const auto& directory : directories)
            visit(directory);
    return std::move(directories.back());
}

std::vector<std::uint8_t> read_bounded(const Handle& file, std::size_t limit,
    std::optional<std::size_t> exact_size = std::nullopt,
    const char* oversize_message = "snapshot file exceeds the 64 MiB limit")
{
    const auto size = file_size(file);
    if (exact_size && size != *exact_size)
        throw SnapshotFormatError("CURRENT must contain exactly 40 bytes");
    if (size > limit)
        throw SnapshotFormatError(oversize_message);

    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(size));
    auto remaining = std::span(buffer);
    while (!remaining.empty())
    {
        const auto count = read_some(file, remaining);
        if (count == 0)
            throw SnapshotFormatError("snapshot store file shrank while reading");
        remaining = remaining.subspan(count);
    }
    std::array<std::uint8_t, 1> extra{};
    if (read_some(file, extra) != 0)
        throw SnapshotFormatError("snapshot store file grew while reading");
    return buffer;
}

std::uint64_t read_le(std::span<const std::uint8_t> bytes)
{
    std::uint64_t value = 0;
    for (auto byte = bytes.rbegin(); byte != bytes.rend(); ++byte)
        value = (value << 8) | *byte;
    return value;
}

std::uint64_t current_generation(std::span<const std::uint8_t> bytes, const PairId& expected_id)
{
    if (!std::ranges::equal(bytes.first<8>(), current_magic))
        throw SnapshotFormatError("invalid CURRENT magic");
    if (read_le(bytes.subspan<8, 4>()) != current_version)
        throw SnapshotFormatError("unsupported CURRENT version");
    if (read_le(bytes.last<4>()) != detail::crc32c(bytes.first<36>()))
        throw SnapshotFormatError("CURRENT CRC32C mismatch");

    const auto id = bytes.subspan<12, 16>();
    if (std::ranges::all_of(id, [](std::uint8_t byte) { return byte == 0; })
        || !std::ranges::equal(id, expected_id))
    {
        throw SnapshotFormatError("CURRENT pair ID mismatch or invalid ID");
    }
    const auto generation = read_le(bytes.subspan<28, 8>());
    if (generation == 0)
        throw SnapshotFormatError("CURRENT generation must be at least one");
    return generation;
}

std::optional<PairSnapshot> load_current_snapshot(const Handle& directory, const SyncPair& expected_pair)
{
    if (!directory)
        return std::nullopt;

    const auto current = open_relative(directory, "CURRENT", false);
    if (!current)
        return std::nullopt;

    const auto current_bytes = read_bounded(current, current_size, current_size);
    const auto generation = current_generation(current_bytes, expected_pair.id);
    const auto snapshot = open_relative(directory, generation_filename(generation), false);
    if (!snapshot)
        throw SnapshotFormatError("snapshot file referenced by CURRENT is missing");

    return deserialize_snapshot(read_bounded(snapshot, detail::max_snapshot_bytes), expected_pair, generation);
}

void validate_generation_sequence(
    std::uint64_t generation, std::optional<std::uint64_t> expected_previous_generation)
{
    const auto previous = expected_previous_generation.value_or(0);
    if (expected_previous_generation && previous == 0)
        throw std::invalid_argument("expected previous generation must be at least one");
    if (previous == std::numeric_limits<std::uint64_t>::max())
        throw std::invalid_argument("expected previous generation cannot be incremented");
    if (generation != previous + 1)
        throw std::invalid_argument("snapshot generation must immediately follow the expected generation");
}

std::optional<std::uint64_t> load_current_generation(const Handle& directory, const SyncPair& pair)
{
    if (const auto current = load_current_snapshot(directory, pair))
        return current->generation;
    return std::nullopt;
}

#if defined(__linux__) || defined(_WIN32)

ObjectIdentity directory_identity(const Handle& directory)
{
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(directory.get(), &info))
        windows_error("cannot identify execution directory");
    // The local NTFS backend uses the volume serial and 64-bit file index.
    ObjectIdentity id{IdentityBackend::windows_ntfs, info.dwVolumeSerialNumber, {}};
    auto inode = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
#else
    struct stat info{};
    if (fstat(directory.get(), &info) < 0)
        io_error("cannot identify execution directory", {errno, std::generic_category()});
    ObjectIdentity id{IdentityBackend::linux_filesystem, static_cast<std::uint64_t>(info.st_dev), {}};
    auto inode = static_cast<std::uint64_t>(info.st_ino);
#endif
    for (auto& byte : std::span(id.object).first<8>())
    {
        byte = static_cast<std::uint8_t>(inode);
        inode >>= 8;
    }
    return id;
}

struct ExecutionOwners
{
    std::mutex mutex;
    std::map<std::thread::id, ObjectIdentity> stores;
};

ExecutionOwners& execution_owners()
{
    static ExecutionOwners owners;
    return owners;
}

class ExecutionLockOwner
{
public:
    explicit ExecutionLockOwner(ObjectIdentity store) : thread_(std::this_thread::get_id())
    {
        auto& owners = execution_owners();
        std::scoped_lock lock(owners.mutex);
        if (!owners.stores.emplace(thread_, store).second)
            throw ExecutionJournalError("this thread already owns an execution session");
    }

    ExecutionLockOwner(const ExecutionLockOwner&) = delete;
    ExecutionLockOwner& operator=(const ExecutionLockOwner&) = delete;

    ~ExecutionLockOwner()
    {
        auto& owners = execution_owners();
        std::scoped_lock lock(owners.mutex);
        owners.stores.erase(thread_);
    }

private:
    std::thread::id thread_;
};

void reject_nested_publication(const Handle& directory)
{
    auto& owners = execution_owners();
    std::scoped_lock lock(owners.mutex);
    if (owners.stores.empty())
        return;
    const auto identity = directory_identity(directory);
    if (std::ranges::any_of(owners.stores, [&](const auto& owner) { return owner.second == identity; }))
        io_error("an execution session in this process already owns the store publication lock",
                 std::make_error_code(std::errc::resource_unavailable_try_again));
}

#endif

#if defined(__linux__) || defined(_WIN32)

void write_le(std::span<std::uint8_t> bytes, std::uint64_t value)
{
    for (auto& byte : bytes)
    {
        byte = static_cast<std::uint8_t>(value);
        value >>= 8;
    }
}

std::array<std::uint8_t, current_size> make_current(const PairSnapshot& snapshot)
{
    std::array<std::uint8_t, current_size> buffer{};
    const auto bytes = std::span(buffer);
    std::ranges::copy(current_magic, bytes.begin());
    write_le(bytes.subspan<8, 4>(), current_version);
    std::ranges::copy(snapshot.pair.id, bytes.subspan<12, 16>().begin());
    write_le(bytes.subspan<28, 8>(), snapshot.generation);
    write_le(bytes.last<4>(), detail::crc32c(bytes.first<36>()));
    return buffer;
}

#endif

#ifdef __linux__

std::error_code linux_error(int error = errno)
{
    return {error, std::generic_category()};
}

void check_publish_filesystem(const Handle& directory)
{
    // These statfs(2) values are missing from some Linux UAPI headers.
    constexpr std::uint32_t cifs_magic = 0xff534d42;
    constexpr std::uint32_t smb2_magic = 0xfe534d42;
    struct statfs info{};
    if (fstatfs(directory.get(), &info) < 0)
        io_error("cannot inspect snapshot store filesystem", linux_error());
    switch (static_cast<std::uint32_t>(info.f_type))
    {
    case cifs_magic:
    case smb2_magic:
    case SMB_SUPER_MAGIC:
    case NFS_SUPER_MAGIC:
        io_error("snapshot publication requires a local Linux filesystem",
                 std::make_error_code(std::errc::operation_not_supported));
    }
}

bool same_regular_file(const Handle& directory, const char* name, const Handle& file, std::error_code& error)
{
    struct stat opened{}, named{};
    if (fstat(file.get(), &opened) < 0 || fstatat(directory.get(), name, &named, AT_SYMLINK_NOFOLLOW) < 0)
    {
        error = linux_error();
        return false;
    }
    return S_ISREG(opened.st_mode) && opened.st_nlink == 1
        && named.st_dev == opened.st_dev && named.st_ino == opened.st_ino;
}

void check_stable_regular_file(const Handle& directory, const char* name, const Handle& file,
    const char* diagnostic)
{
    std::error_code error;
    if (same_regular_file(directory, name, file, error))
        return;
    if (error)
        io_error(diagnostic, error);
    throw SnapshotFormatError(diagnostic);
}

ExecutionRunId local_random_id()
{
    ExecutionRunId random{};
    auto remaining = std::span<std::uint8_t>(random);
    while (!remaining.empty())
    {
        const auto count = getrandom(remaining.data(), remaining.size(), 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            io_error("cannot generate a local random identifier", linux_error(count == 0 ? EIO : errno));
        remaining = remaining.subspan(static_cast<std::size_t>(count));
    }
    return random;
}

std::string temporary_name()
{
    const auto random = local_random_id();
    constexpr std::string_view hex = "0123456789abcdef";
    std::string name = ".publish-";
    for (const auto byte : random)
    {
        name.push_back(hex[byte >> 4]);
        name.push_back(hex[byte & 0x0f]);
    }
    return name;
}

std::error_code sync_file(const Handle& file) noexcept
{
    int result;
    do
    {
        result = fsync(file.get());
    } while (result < 0 && errno == EINTR);
    return result < 0 ? linux_error() : std::error_code{};
}

std::error_code injected(detail::PublishFault fault, detail::PublishOperation operation) noexcept
{
    return fault ? fault(operation) : std::error_code{};
}

constexpr mode_t publish_file_mode = S_IRUSR | S_IWUSR;

class TemporaryFile
{
public:
    explicit TemporaryFile(const Handle& directory) : directory_(directory)
    {
        for (int attempt = 0; attempt < 16; ++attempt)
        {
            name_ = temporary_name();
            int opened;
            do
            {
                opened = openat(directory_.get(), name_.c_str(),
                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, publish_file_mode);
            } while (opened < 0 && errno == EINTR);
            if (opened >= 0)
            {
                file_ = Handle(opened);
                return;
            }
            if (errno != EEXIST)
                io_error("cannot create temporary snapshot store file", linux_error());
        }
        io_error("cannot allocate a unique temporary snapshot store filename", linux_error(EEXIST));
    }

    ~TemporaryFile()
    {
        std::error_code ignored;
        if (!name_.empty() && same_regular_file(directory_, name_.c_str(), file_, ignored))
            unlinkat(directory_.get(), name_.c_str(), 0);
    }

    void set_mode() const
    {
        if (fchmod(file_.get(), publish_file_mode) < 0)
            io_error("cannot set temporary snapshot store file permissions", linux_error());
    }

    void sync() const
    {
        if (const auto error = sync_file(file_))
            io_error("cannot sync temporary snapshot store file", error);
    }

    void write_and_sync(std::span<const std::uint8_t> bytes, detail::PublishFault fault,
        detail::PublishOperation write_operation, detail::PublishOperation sync_operation) const
    {
        set_mode();
        if (const auto error = injected(fault, write_operation))
            io_error("cannot write temporary snapshot store file", error);
        while (!bytes.empty())
        {
            const auto count = write(file_.get(), bytes.data(), bytes.size());
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                io_error("cannot write temporary snapshot store file", linux_error(count == 0 ? EIO : errno));
            bytes = bytes.subspan(static_cast<std::size_t>(count));
        }
        if (const auto error = injected(fault, sync_operation))
            io_error("cannot sync temporary snapshot store file", error);
        sync();
    }

    const char* checked_name() const
    {
        check_stable_regular_file(directory_, name_.c_str(), file_,
            "temporary snapshot store file changed before publication");
        return name_.c_str();
    }

    void renamed() noexcept { name_.clear(); }

private:
    const Handle& directory_;
    std::string name_;
    Handle file_;
};

constexpr auto lock_name = "PUBLISH.lock";

void install_lock(const Handle& directory, const char* name)
{
    TemporaryFile temporary(directory);
    temporary.set_mode();
    temporary.sync();
    // Install only a fully prepared inode. A competing installer keeps its
    // inode if it wins, and both writers then lock the same directory entry.
    if (renameat2(directory.get(), temporary.checked_name(), directory.get(),
                  name, RENAME_NOREPLACE) == 0)
        temporary.renamed();
    else if (errno != EEXIST)
        io_error("cannot install snapshot publication lock", linux_error());
}

Handle open_lock(const Handle& directory, const char* name)
{
    int opened;
    do
    {
        opened = openat(directory.get(), name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    } while (opened < 0 && errno == EINTR);
    if (opened < 0 && errno != ENOENT)
        io_error("cannot open snapshot publication lock", linux_error());
    return Handle(opened);
}

std::error_code acquire_lock(const Handle& lock, int flags)
{
    int result;
    do
    {
        result = flock(lock.get(), flags);
    } while (result < 0 && errno == EINTR);
    return result < 0 ? linux_error() : std::error_code{};
}

Handle lock_local_file(const Handle& directory, const char* name, bool wait, detail::PublishFault fault = nullptr,
    bool existing_only = false)
{
    auto lock = open_lock(directory, name);
    if (!lock)
    {
        if (existing_only)
            throw ExecutionJournalError("journal exists but a required lock file is missing");
        install_lock(directory, name);
        lock = open_lock(directory, name);
        if (!lock)
            io_error("snapshot publication lock disappeared", linux_error(ENOENT));
    }
    check_stable_regular_file(directory, name, lock, "snapshot publication lock is not a stable regular file");

    auto error = acquire_lock(lock, LOCK_EX | LOCK_NB);
    if (wait && error == std::errc::operation_would_block)
    {
        error = injected(fault, detail::PublishOperation::lock_contended);
        if (!error)
            error = acquire_lock(lock, LOCK_EX);
    }
    if (error)
        io_error("cannot acquire snapshot publication lock", error);
    check_stable_regular_file(directory, name, lock, "snapshot publication lock changed while acquiring it");
    return lock;
}

Handle lock_publish(const Handle& directory, detail::PublishFault fault)
{
    return lock_local_file(directory, lock_name, true, fault);
}

PublishResult publish_linux(const Handle& directory, const PairSnapshot& snapshot,
    std::span<const std::uint8_t> bytes, detail::PublishFault fault)
{
    using detail::PublishOperation;
    const auto target = generation_filename(snapshot.generation);
    TemporaryFile generation(directory);
    generation.write_and_sync(bytes, fault, PublishOperation::write_generation, PublishOperation::sync_generation_file);
    if (renameat2(directory.get(), generation.checked_name(), directory.get(),
                  target.c_str(), RENAME_NOREPLACE) < 0)
        io_error("cannot install snapshot generation without replacing an existing entry", linux_error());
    generation.renamed();

    auto error = injected(fault, PublishOperation::sync_generation_directory);
    if (!error)
        error = sync_file(directory);
    if (error)
        io_error("cannot sync snapshot store after installing generation", error);

    TemporaryFile current(directory);
    current.write_and_sync(make_current(snapshot), fault, PublishOperation::write_current, PublishOperation::sync_current_file);
    const auto name = current.checked_name();

    // From the marker replacement attempt onward, preserve any published state
    // and report the original error without retrying the replacement.
    error = injected(fault, PublishOperation::replace_current);
    if (!error && renameat(directory.get(), name, directory.get(), "CURRENT") < 0)
        error = linux_error();
    if (error)
        return PublicationUncertain{error};
    current.renamed();

    error = injected(fault, PublishOperation::sync_current_directory);
    if (!error)
        error = sync_file(directory);
    if (error)
        return PublicationUncertain{error};
    return Published{snapshot.generation};
}

#endif

#ifdef _WIN32

[[noreturn]] void reject_nonlocal_ntfs()
{
    io_error("snapshot publication requires a local NTFS volume",
             std::make_error_code(std::errc::operation_not_supported));
}

void check_local_ntfs(const Handle& directory)
{
    // The device flag also identifies redirectors accessed through a drive letter.
    using QueryVolume = NTSTATUS (NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
    static const auto query_volume = nt_function<QueryVolume>("NtQueryVolumeInformationFile");
    struct DeviceInformation
    {
        ULONG type;
        ULONG characteristics;
    } device{};
    IO_STATUS_BLOCK info{};
    constexpr ULONG device_information = 4; // FileFsDeviceInformation
    const auto status = query_volume(directory.get(), &info, &device, sizeof(device), device_information);
    if (status < 0)
        windows_error("cannot identify snapshot store volume", status_converter()(status));
    constexpr ULONG network_filesystem = 0x14; // FILE_DEVICE_NETWORK_FILE_SYSTEM
    constexpr ULONG remote_device = 0x10; // FILE_REMOTE_DEVICE
    if (device.type == network_filesystem || (device.characteristics & remote_device) != 0)
        reject_nonlocal_ntfs();

    std::array<wchar_t, MAX_PATH + 1> filesystem{};
    if (!GetVolumeInformationByHandleW(directory.get(), nullptr, 0, nullptr, nullptr, nullptr,
                                       filesystem.data(), static_cast<DWORD>(filesystem.size())))
        windows_error("cannot inspect snapshot store volume");
    if (std::wstring_view(filesystem.data()) != L"NTFS")
        reject_nonlocal_ntfs();
}

Handle lock_local_file(const Handle& directory, const wchar_t* name, bool wait, bool existing_only = false)
{
    DWORD error;
    // With no delete sharing, ordinary opens cannot remove or replace the lock.
    auto lock = open_windows_relative(directory, name, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, existing_only ? nt_open_existing : nt_open_or_create, error);
    if (!lock)
        windows_error("cannot open snapshot publication lock", error);
    check_handle(lock, false);

    OVERLAPPED range{};
    const auto flags = LOCKFILE_EXCLUSIVE_LOCK | (wait ? 0 : LOCKFILE_FAIL_IMMEDIATELY);
    if (!LockFileEx(lock.get(), flags, 0, 1, 0, &range))
        windows_error("cannot acquire snapshot publication lock");
    return lock;
}

Handle lock_windows_publish(const Handle& directory)
{
    return lock_local_file(directory, L"PUBLISH.lock", true);
}

bool windows_name_collision(DWORD error)
{
    return error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS;
}

ExecutionRunId local_random_id()
{
    ExecutionRunId random{};
    const auto status = BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0)
        windows_error("cannot generate a local random identifier", status_converter()(status));
    return random;
}

fs::path windows_temporary_name()
{
    const auto random = local_random_id();
    constexpr std::wstring_view hex = L"0123456789abcdef";
    std::wstring name = L".publish-";
    for (const auto byte : random)
    {
        name.push_back(hex[byte >> 4]);
        name.push_back(hex[byte & 0x0f]);
    }
    return fs::path(std::move(name));
}

DWORD windows_rename(const Handle& file, const Handle& directory, std::wstring_view name, bool replace)
{
    using SetInformation = NTSTATUS (NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
    static const auto set_information = nt_function<SetInformation>("NtSetInformationFile");
    const auto convert = status_converter();
    // FILE_RENAME_INFORMATION with room for the validated component.
    struct RenameInformation
    {
        ULONG flags;
        HANDLE root;
        ULONG name_bytes;
        wchar_t name[1024];
    } request{};
    if (name.size() > std::size(request.name))
        throw std::invalid_argument("relative rename destination name is too long");
    constexpr ULONG replace_existing = 0x01; // FILE_RENAME_REPLACE_IF_EXISTS
    constexpr ULONG posix_semantics = 0x02; // FILE_RENAME_POSIX_SEMANTICS
    constexpr ULONG rename_information = 10; // FileRenameInformation
    constexpr ULONG rename_information_ex = 65; // FileRenameInformationEx
    request.flags = replace ? replace_existing | posix_semantics : 0;
    request.root = directory.get();
    request.name_bytes = static_cast<ULONG>(name.size() * sizeof(wchar_t));
    std::ranges::copy(name, request.name);
    IO_STATUS_BLOCK status_block{};

    const auto status = set_information(file.get(), &status_block, &request,
        static_cast<ULONG>(offsetof(RenameInformation, name) + request.name_bytes),
        replace ? rename_information_ex : rename_information);
    if (status < 0)
        return convert(status);
    return ERROR_SUCCESS;
}

class WindowsTemporaryFile
{
public:
    explicit WindowsTemporaryFile(const Handle& directory)
    {
        for (int attempt = 0; attempt < 16; ++attempt)
        {
            DWORD error;
            file_ = open_windows_relative(directory, windows_temporary_name(),
                GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_DELETE,
                nt_create_new, error);
            if (file_)
                return; // FILE_CREATE guarantees a new object; this open cannot follow a reparse point.
            if (!windows_name_collision(error))
                windows_error("cannot create temporary snapshot store file", error);
        }
        io_error("cannot allocate a unique temporary snapshot store filename",
                 std::make_error_code(std::errc::file_exists));
    }

    ~WindowsTemporaryFile()
    {
        if (file_)
        {
            FILE_DISPOSITION_INFO remove{TRUE};
            SetFileInformationByHandle(file_.get(), FileDispositionInfo, &remove, sizeof(remove));
        }
    }

    void write_and_sync(std::span<const std::uint8_t> bytes)
    {
        check_handle(file_, false);
        while (!bytes.empty())
        {
            DWORD count = 0;
            if (!WriteFile(file_.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr))
                windows_error("cannot write temporary snapshot store file");
            if (count == 0)
                windows_error("cannot write temporary snapshot store file", ERROR_WRITE_FAULT);
            bytes = bytes.subspan(count);
        }
        if (!FlushFileBuffers(file_.get()))
            windows_error("cannot flush temporary snapshot store file");

        // Drop the write open before installing the name. A reader shares delete
        // access but intentionally does not share write access.
        Handle rename_handle(ReOpenFile(file_.get(), DELETE | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_FLAG_OPEN_REPARSE_POINT));
        if (!rename_handle)
            windows_error("cannot reopen temporary snapshot store file for rename");
        check_handle(rename_handle, false);
        file_ = std::move(rename_handle);
    }

    DWORD rename(const Handle& directory, std::wstring_view name, bool replace)
    {
        const auto error = windows_rename(file_, directory, name, replace);
        // After attempting replacement the handle might name the published
        // entry. Closing it is safe even if the operation was uncertain.
        if (replace || error == ERROR_SUCCESS)
            file_ = Handle{};
        return error;
    }

private:
    Handle file_;
};

PublishResult publish_windows_locked(const Handle& directory, const PairSnapshot& snapshot,
    std::span<const std::uint8_t> bytes)
{
    WindowsTemporaryFile generation(directory);
    generation.write_and_sync(bytes);
    const auto name = fs::path(generation_filename(snapshot.generation));
    const auto generation_error = generation.rename(directory, name.native(), false);
    if (windows_name_collision(generation_error))
        io_error("snapshot generation name is already occupied", std::make_error_code(std::errc::file_exists));
    if (generation_error != ERROR_SUCCESS)
        windows_error("cannot install snapshot generation without replacing an existing entry", generation_error);

    WindowsTemporaryFile current(directory);
    current.write_and_sync(make_current(snapshot));
    const auto current_error = current.rename(directory, L"CURRENT", true);
    if (current_error != ERROR_SUCCESS)
        return PublicationUncertain{windows_code(current_error)};
    return Published{snapshot.generation};
}

PublishResult publish_windows(const fs::path& root, const PairSnapshot& snapshot,
    std::optional<std::uint64_t> expected_previous_generation)
{
    validate_generation_sequence(snapshot.generation, expected_previous_generation);
    const auto bytes = serialize_snapshot(snapshot);
    const auto root_name = root.root_name().native();
    if (root_name.starts_with(L"\\\\") || root_name.starts_with(L"//"))
        reject_nonlocal_ntfs();
    const auto directory = open_store(root);
    if (!directory)
    {
        if (expected_previous_generation)
            return GenerationConflict{std::nullopt};
        windows_error("snapshot store directory must exist before publication", ERROR_PATH_NOT_FOUND);
    }
    check_local_ntfs(directory);
    reject_nested_publication(directory);
    const auto lock = lock_windows_publish(directory);
    const auto actual_generation = load_current_generation(directory, snapshot.pair);
    if (actual_generation != expected_previous_generation)
        return GenerationConflict{actual_generation};
    return publish_windows_locked(directory, snapshot, bytes);
}

#endif

#if defined(__linux__) || defined(_WIN32)

Handle open_execution_directory(const fs::path& path, const DirectoryVisitor& visit = {})
{
#ifdef _WIN32
    const auto root_name = path.root_name().native();
    if (root_name.starts_with(L"\\\\") || root_name.starts_with(L"//"))
        reject_nonlocal_ntfs();
#endif
    auto directory = open_store(path, visit);
    if (!directory)
        throw ExecutionJournalError("execution store and coordinator directories must already exist");
#ifdef _WIN32
    check_local_ntfs(directory);
#else
    check_publish_filesystem(directory);
#endif
    return directory;
}

struct ExecutionDirectory
{
    Handle handle;
    std::vector<ObjectIdentity> ancestry;

    const ObjectIdentity& identity() const { return ancestry.back(); }
};

ExecutionDirectory execution_directory(const fs::path& path)
{
    ExecutionDirectory result;
    result.handle = open_execution_directory(path,
        [&](const Handle& directory) { result.ancestry.push_back(directory_identity(directory)); });
    return result;
}

bool includes_directory(const ExecutionDirectory& path, const ObjectIdentity& identity)
{
    return std::ranges::find(path.ancestry, identity) != path.ancestry.end();
}

void require_separate(const ExecutionDirectory& a, const ExecutionDirectory& b)
{
    if (includes_directory(a, b.identity()) || includes_directory(b, a.identity()))
        throw ExecutionJournalError("sync roots must be isolated from one another and from execution metadata");
}

std::array<ExecutionDirectory, 2> open_execution_roots(const SyncPair& pair,
    const ExecutionDirectory& coordinator, const ExecutionDirectory& store)
{
    std::array roots{execution_directory(fs::path(pair.left.location)),
                     execution_directory(fs::path(pair.right.location))};
    require_separate(roots[0], roots[1]);
    for (const auto& root : roots)
    {
        require_separate(root, coordinator);
        require_separate(root, store);
    }
    return roots;
}

void validate_execution_path(const RelativePath& relative_path)
{
    try
    {
        detail::validate_snapshot_path(relative_path);
    }
    catch (const SnapshotFormatError& error)
    {
        throw ExecutionJournalError(error.what());
    }
}

Handle open_live_object(const Handle& parent, const fs::path& name)
{
#ifdef _WIN32
    DWORD error;
    auto object = open_windows_relative(parent, name, FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nt_open_existing, error);
    if (!object && error != ERROR_FILE_NOT_FOUND)
        windows_error("cannot inspect approved execution path", error);
    return object;
#else
    int fd;
    do
    {
        fd = openat(parent.get(), name.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0 && errno != ENOENT)
        io_error("cannot inspect approved execution path", linux_error());
    return Handle(fd);
#endif
}

EntryType live_type(const Handle& object)
{
#ifdef _WIN32
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (!GetFileInformationByHandleEx(object.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)))
        windows_error("cannot inspect approved object type");
    if (GetFileType(object.get()) != FILE_TYPE_DISK || (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw ExecutionJournalError("approved path contains an unsupported object or reparse point");
    return (attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? EntryType::directory : EntryType::regular_file;
#else
    struct stat status{};
    if (fstat(object.get(), &status) < 0)
        io_error("cannot inspect approved object type", linux_error());
    if (S_ISDIR(status.st_mode))
        return EntryType::directory;
    if (S_ISREG(status.st_mode))
        return EntryType::regular_file;
    throw ExecutionJournalError("approved path contains a symlink or unsupported object");
#endif
}

#ifdef __linux__
std::uint64_t mount_id(const Handle& object)
{
#ifdef STATX_MNT_ID
    struct statx info{};
    if (statx(object.get(), "", AT_EMPTY_PATH, STATX_MNT_ID, &info) == 0 && (info.stx_mask & STATX_MNT_ID))
        return info.stx_mnt_id;
#endif
    throw ExecutionJournalError("cannot verify the Linux mount boundary");
}
#endif

void require_root_volume(const Handle& root, const Handle& object)
{
#ifdef __linux__
    if (mount_id(root) != mount_id(object))
        throw ExecutionJournalError("approved path crosses a mount boundary");
#else
    if (directory_identity(root).volume != directory_identity(object).volume)
        throw ExecutionJournalError("approved path crosses a volume boundary");
#endif
}

bool same_live_object(const Handle& a, const Handle& b)
{
#ifdef __linux__
    if (mount_id(a) != mount_id(b))
        return false;
#endif
    return directory_identity(a) == directory_identity(b);
}

const Handle& open_live_parent(const Handle& root, const RelativePath& path, std::vector<Handle>& parents)
{
    for (std::size_t i = 0; i + 1 < path.size(); ++i)
    {
        auto parent = open_live_object(parents.empty() ? root : parents.back(), fs::path(path[i]));
        if (!parent || live_type(parent) != EntryType::directory)
            throw ExecutionJournalError("approved directory ancestor is absent or changed type");
        require_root_volume(root, parent);
        parents.push_back(std::move(parent));
    }
    return parents.empty() ? root : parents.back();
}

Handle open_live_data(const Handle& parent, const fs::path& name, const Handle& observed)
{
#ifdef _WIN32
    auto data = open_relative(parent, name, false);
#else
    (void)parent;
    (void)name;
    // Reopen the pinned regular file, rather than re-resolving its name.
    const Handle proc(open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    struct statfs info{};
    if (!proc || fstatfs(proc.get(), &info) < 0 || info.f_type != PROC_SUPER_MAGIC)
        throw ExecutionJournalError("checked procfs descriptors are required to read approved files");
    const auto descriptor = std::to_string(observed.get());
    Handle data(openat(proc.get(), descriptor.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
#endif
    if (!data || directory_identity(data) != directory_identity(observed) || live_type(data) != EntryType::regular_file)
        throw ExecutionJournalError("approved file changed before its contents could be read");
    return data;
}

ExpectedFileContent hash_live_data(const Handle& data, std::optional<std::uint64_t> expected_size)
{
#ifdef __linux__
    struct stat before{}, after{};
    if (fstat(data.get(), &before) < 0)
        io_error("cannot inspect approved file before hashing", linux_error());
#endif
    const auto size = file_size(data);
    if (expected_size && size != *expected_size)
        throw ExecutionJournalError("approved file size changed");
    auto remaining = size;
    const auto digest = detail::execution_sha256([&](std::span<std::uint8_t> chunk)
    {
        if (remaining == 0)
            return std::size_t{0};
        const auto count = read_some(data, chunk.first(std::min<std::uint64_t>(remaining, chunk.size())));
        if (!count)
            throw ExecutionJournalError("approved file shrank while hashing");
        remaining -= count;
        return count;
    });
    std::array<std::uint8_t, 1> extra{};
    if (read_some(data, extra) || file_size(data) != size)
        throw ExecutionJournalError("approved file grew while hashing");
#ifdef __linux__
    if (fstat(data.get(), &after) < 0)
        io_error("cannot inspect approved file after hashing", linux_error());
    if (before.st_mtim.tv_sec != after.st_mtim.tv_sec || before.st_mtim.tv_nsec != after.st_mtim.tv_nsec
        || before.st_ctim.tv_sec != after.st_ctim.tv_sec || before.st_ctim.tv_nsec != after.st_ctim.tv_nsec)
        throw ExecutionJournalError("approved file changed while hashing");
#endif
    return {size, digest};
}

ExpectedPresent inspect_live(const Handle& root, const Handle& parent, const fs::path& name,
    const Handle& object, const ExpectedPresent* expected = nullptr, Handle* retained_data = nullptr)
{
    require_root_volume(root, object);
    ExpectedPresent observed{directory_identity(object), live_type(object), {}};
    if (expected && (expected->identity != observed.identity || expected->type != observed.type))
        throw ExecutionJournalError("approved object identity or type changed");
    if (observed.type == EntryType::regular_file)
    {
        auto data = open_live_data(parent, name, object);
        observed.content = hash_live_data(data, expected ? std::optional{expected->content->size} : std::nullopt);
        const auto current = open_live_object(parent, name);
        if (!current || directory_identity(current) != observed.identity || live_type(current) != observed.type)
            throw ExecutionJournalError("approved filename changed while hashing");
        if (expected && expected->content != observed.content)
            throw ExecutionJournalError("approved file content changed");
        if (retained_data)
            *retained_data = std::move(data);
    }
    return observed;
}

ObjectIdentity expected_parent(const ApprovedParent& parent, const ExecutionJournal& journal)
{
    if (const auto* existing = std::get_if<ObjectIdentity>(&parent))
        return *existing;
    const auto index = std::get<CreatedParent>(parent).operation_index;
    const auto& result = journal.progress()[index];
    if (result.progress != OperationProgress::completed || !result.result)
        throw ExecutionJournalError("approved parent creation has not completed");
    return *result.result;
}

struct VerifiedPath
{
    std::vector<Handle> parents;
    Handle object;
    Handle data;

    const Handle& parent(const Handle& root) const { return parents.empty() ? root : parents.back(); }
};

VerifiedPath verify_live_condition(const Handle& root, const RelativePath& path,
    const PathPrecondition& condition, const ExecutionJournal& journal)
{
    VerifiedPath verified;
    const auto& parent = open_live_parent(root, path, verified.parents);
    if (directory_identity(parent) != expected_parent(condition.parent, journal))
        throw ExecutionJournalError("approved directory parent identity changed");
    const fs::path name(path.back());
    verified.object = open_live_object(parent, name);
    if (const auto* present = std::get_if<ExpectedPresent>(&condition.observation))
    {
        if (!verified.object)
            throw ExecutionJournalError("approved object is missing");
        (void)inspect_live(root, parent, name, verified.object, present, &verified.data);
    }
    else if (!std::holds_alternative<ExpectedAbsent>(condition.observation))
        throw ExecutionJournalError("approved absence could not be verified");
    else if (verified.object)
        throw ExecutionNameCollision("an object occupies the expected absent name");
    return verified;
}

constexpr std::size_t max_inventory_entries = 100'000;
constexpr std::size_t max_inventory_path_bytes = 16 * 1024 * 1024;

struct InventoryBudget
{
    std::size_t entries{};
    std::size_t path_bytes{};

    void charge(const RelativePath& path)
    {
        if (++entries > max_inventory_entries)
            throw ExecutionJournalError("execution inventory exceeds entry limit");
        for (const auto& component : path)
        {
            const auto charge = component.size() + sizeof(std::u8string);
            if (charge > max_inventory_path_bytes - path_bytes)
                throw ExecutionJournalError("execution inventory exceeds path budget");
            path_bytes += charge;
        }
    }
};

struct ObjectStamp
{
    SnapshotTime modified;
    SnapshotTime changed;
    bool operator==(const ObjectStamp&) const = default;
};

ObjectStamp object_stamp(const Handle& object)
{
#ifdef _WIN32
    FILE_BASIC_INFO info{};
    if (!GetFileInformationByHandleEx(object.get(), FileBasicInfo, &info, sizeof(info)))
        windows_error("cannot read execution inventory timestamps");
    const auto time = [](std::int64_t ticks)
    {
        if (ticks < 0)
            throw ExecutionJournalError("invalid NTFS execution timestamp");
        return SnapshotTime{ticks / 10'000'000 - 11'644'473'600ll,
            static_cast<std::uint32_t>((ticks % 10'000'000) * 100)};
    };
    return {time(info.LastWriteTime.QuadPart), time(info.ChangeTime.QuadPart)};
#else
    struct stat status{};
    if (fstat(object.get(), &status) < 0)
        io_error("cannot read execution inventory timestamps", linux_error());
    return {{status.st_mtim.tv_sec, static_cast<std::uint32_t>(status.st_mtim.tv_nsec)},
        {status.st_ctim.tv_sec, static_cast<std::uint32_t>(status.st_ctim.tv_nsec)}};
#endif
}

std::vector<fs::path> live_children(const Handle& directory)
{
    std::vector<fs::path> names;
    const auto add = [&](fs::path name)
    {
        if (name == "." || name == "..")
            return;
        if (name.empty() || name.has_parent_path() || name.has_root_path()
            || names.size() == max_inventory_entries)
            throw ExecutionJournalError("invalid directory entry in execution inventory");
        names.push_back(std::move(name));
    };
#ifdef _WIN32
    // FileNamesInformation contains only a fixed header and a UTF-16 name.
    using QueryDirectory = NTSTATUS (NTAPI*)(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK,
        PVOID, ULONG, ULONG, BOOLEAN, PUNICODE_STRING, BOOLEAN);
    static const auto query = nt_function<QueryDirectory>("NtQueryDirectoryFile");
    struct Header { ULONG next, index, length; };
    alignas(8) std::array<std::uint8_t, 32768> buffer;
    BOOLEAN restart = TRUE;
    while (true)
    {
        IO_STATUS_BLOCK info{};
        const auto status = query(directory.get(), nullptr, nullptr, nullptr, &info, buffer.data(),
            static_cast<ULONG>(buffer.size()), 12, FALSE, nullptr, restart);
        if (static_cast<ULONG>(status) == 0x80000006u) // STATUS_NO_MORE_FILES
            break;
        if (status != 0)
            windows_error("cannot enumerate execution directory", status_converter()(status));
        restart = FALSE;
        auto records = std::span(buffer).first(info.Information <= buffer.size() ? info.Information : 0);
        while (true)
        {
            if (records.size() < sizeof(Header))
                throw ExecutionJournalError("invalid NTFS execution directory information");
            Header header{};
            std::memcpy(&header, records.data(), sizeof(header));
            if (!header.length || header.length % sizeof(wchar_t) || header.length > records.size() - sizeof(header)
                || (header.next && (header.next < sizeof(header) + header.length || header.next >= records.size())))
                throw ExecutionJournalError("invalid NTFS execution directory name");
            std::wstring name(header.length / sizeof(wchar_t), L'\0');
            std::memcpy(name.data(), records.data() + sizeof(header), header.length);
            if (name.find(L'\0') != std::wstring::npos)
                throw ExecutionJournalError("invalid NTFS execution directory name");
            add(fs::path(std::move(name)));
            if (!header.next)
                break;
            records = records.subspan(header.next);
        }
    }
#else
    const auto fd = openat(directory.get(), ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        io_error("cannot open execution directory for enumeration", linux_error());
    auto* opened = fdopendir(fd);
    if (!opened)
    {
        const auto error = linux_error();
        close(fd);
        io_error("cannot start execution directory enumeration", error);
    }
    const auto closer = [](DIR* handle) { closedir(handle); };
    const std::unique_ptr<DIR, decltype(closer)> stream(opened, closer);
    while (true)
    {
        errno = 0;
        const auto* entry = readdir(stream.get());
        if (!entry)
        {
            if (errno)
                io_error("cannot enumerate execution directory", linux_error());
            break;
        }
        add(fs::path(entry->d_name));
    }
#endif
    return names;
}

void verify_empty_directory(const Handle& parent, const fs::path& name, const Handle& object)
{
#ifdef _WIN32
    const auto listed = open_relative(parent, name, true);
    if (!listed || !same_live_object(listed, object))
        throw ExecutionJournalError("staged directory changed before enumeration");
    const auto& directory = listed;
#else
    (void)parent;
    (void)name;
    const auto& directory = object;
#endif
    if (!live_children(directory).empty())
        throw ExecutionJournalError("approved directory is not empty");
}

struct InventoryEvidence
{
    ExpectedPresent observed;
    std::optional<SnapshotTime> modified;

    bool operator==(const InventoryEvidence&) const = default;
};

using ExecutionInventory = std::map<RelativePath, InventoryEvidence>;
using ExecutionInventories = std::array<ExecutionInventory, 2>;

void inventory_directory(const Handle& root, const Handle& directory, RelativePath& path,
    ExecutionInventory& inventory, InventoryBudget& budget)
{
    const auto before = object_stamp(directory);
    for (const auto& name : live_children(directory))
    {
        path.push_back(name.u8string());
        validate_execution_path(path);
        budget.charge(path);
        const auto object = open_live_object(directory, name);
        if (!object)
            throw ExecutionJournalError("directory entry disappeared during execution inventory");
        const auto stamp = object_stamp(object);
        const auto observed = inspect_live(root, directory, name, object);
        if (!inventory.emplace(path, InventoryEvidence{observed, stamp.modified}).second)
            throw ExecutionJournalError("duplicate path in execution inventory");
        if (observed.type == EntryType::directory)
        {
#ifdef _WIN32
            const auto children = open_relative(directory, name, true);
            if (!children || directory_identity(children) != observed.identity)
                throw ExecutionJournalError("directory changed before execution enumeration");
            inventory_directory(root, children, path, inventory, budget);
#else
            inventory_directory(root, object, path, inventory, budget);
#endif
        }
        const auto current = open_live_object(directory, name);
        if (!current || directory_identity(current) != observed.identity || object_stamp(object) != stamp)
            throw ExecutionJournalError("entry changed during execution inventory");
        path.pop_back();
    }
    if (object_stamp(directory) != before)
        throw ExecutionJournalError("directory changed during execution inventory");
}

ExecutionInventories capture_inventories(const std::array<ExecutionDirectory, 2>& roots)
{
    ExecutionInventories result;
    InventoryBudget budget;
    RelativePath relative;
    for (std::size_t i = 0; i < roots.size(); ++i)
        inventory_directory(roots[i].handle, roots[i].handle, relative, result[i], budget);
    return result;
}

PairSnapshot inventory_snapshot(const ApprovalBinding& binding, const ExecutionInventories& trees)
{
    PairSnapshot result{binding.pair, binding.previous_generation.value_or(0) + 1, {}, {}};
    std::array sections{&result.left, &result.right};
    for (std::size_t i = 0; i < trees.size(); ++i)
        for (const auto& [path, entry] : trees[i])
        {
            const auto size = entry.observed.content ? std::optional{entry.observed.content->size} : std::nullopt;
            sections[i]->entries.push_back({path, entry.observed.type, size, entry.modified});
        }
    return result;
}

ExecutionDigest inventory_fingerprint(const ApprovalBinding& binding, const ExecutionInventories& trees)
{
    auto bytes = serialize_snapshot(inventory_snapshot(binding, trees));
    for (const auto& tree : trees)
        for (const auto& [path, entry] : tree)
        {
            const auto& identity = entry.observed.identity;
            for (std::size_t shift = 0; shift < 64; shift += 8)
                bytes.push_back(static_cast<std::uint8_t>(identity.volume >> shift));
            bytes.insert(bytes.end(), identity.object.begin(), identity.object.end());
            if (entry.observed.content)
                bytes.insert(bytes.end(), entry.observed.content->sha256.begin(), entry.observed.content->sha256.end());
        }
    return detail::execution_sha256(bytes);
}

std::size_t target_index(const ApprovedOperation& operation) { return operation.target == SyncSide::right ? 1 : 0; }

void require_inventory_observation(const ExecutionInventory& inventory, const RelativePath& path, const PathPrecondition& condition)
{
    const auto found = inventory.find(path);
    if (const auto* expected = std::get_if<ExpectedPresent>(&condition.observation))
    {
        if (found != inventory.end() && found->second.observed == *expected)
            return;
    }
    else if (std::holds_alternative<ExpectedAbsent>(condition.observation) && found == inventory.end())
        return;
    throw ExecutionJournalError("approved path disagrees with the complete initial inventory");
}

void mask_destination_parent_time(ExecutionInventory& inventory, const RelativePath& path)
{
    if (path.size() > 1)
    {
        const auto parent = inventory.find(RelativePath(path.begin(), path.end() - 1));
        if (parent != inventory.end())
            parent->second.modified.reset();
    }
}

void apply_inventory_plan(ExecutionInventories& trees, const ExecutionApproval& approval)
{
    for (const auto& operation : approval.operations())
    {
        const auto target = target_index(operation);
        auto& destination = trees[target];
        const auto& source = trees[1 - target];
        require_inventory_observation(source, operation.path, operation.source);
        require_inventory_observation(destination, operation.path, operation.destination);
        if (operation.kind == ExecutionOperation::remove_file || operation.kind == ExecutionOperation::remove_empty_directory)
        {
            destination.erase(operation.path);
            if (operation.kind == ExecutionOperation::remove_empty_directory)
            {
                const auto child = destination.lower_bound(operation.path);
                if (child != destination.end() && child->first.size() > operation.path.size()
                    && std::equal(operation.path.begin(), operation.path.end(), child->first.begin()))
                    throw ExecutionJournalError("approved directory removal would leave unapproved descendants");
            }
        }
        else
        {
            auto result = source.at(operation.path);
            result.observed.identity = {};
            result.modified.reset(); // Timestamp of an installed object is destination-specific.
            destination.insert_or_assign(operation.path, std::move(result));
        }
        mask_destination_parent_time(destination, operation.path);
    }
}

Handle create_execution_stage(const Handle& parent, const fs::path& name, bool private_rename)
{
#ifdef _WIN32
    // Keep write and read access private to the file owner and SYSTEM.
    PSECURITY_DESCRIPTOR raw = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;FA;;;OW)(A;;FA;;;SY)", SDDL_REVISION_1, &raw, nullptr))
        windows_error("cannot set a private staging DACL");
    const std::unique_ptr<void, decltype(&LocalFree)> security(raw, LocalFree);
    DWORD error;
    const auto access = GENERIC_READ | GENERIC_WRITE | (private_rename ? DELETE : 0);
    const auto sharing = FILE_SHARE_READ | (private_rename ? 0 : FILE_SHARE_DELETE);
    auto file = open_windows_relative(parent, name, access, sharing, nt_create_new, error, security.get());
    if (!file && windows_name_collision(error))
        throw ExecutionNameCollision("an object occupies the staging name");
    if (!file)
        windows_error("cannot exclusively create the staging file", error);
    return file;
#else
    (void)private_rename;
    int fd;
    do
    {
        fd = openat(parent.get(), name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0 && errno == EEXIST)
        throw ExecutionNameCollision("an object occupies the staging name");
    if (fd < 0)
        io_error("cannot exclusively create the staging file", linux_error());
    return Handle(fd);
#endif
}

void rewind_file(const Handle& file)
{
#ifdef _WIN32
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(file.get(), zero, nullptr, FILE_BEGIN))
        windows_error("cannot rewind execution file");
#else
    if (lseek(file.get(), 0, SEEK_SET) < 0)
        io_error("cannot rewind execution file", linux_error());
#endif
}

void staging_checkpoint(detail::StagingFault fault, detail::StagingCheckpoint checkpoint)
{
    if (fault)
        if (const auto error = fault(checkpoint))
            io_error("staging interrupted", error);
}

void write_execution_stage(const Handle& parent, const Handle& source, const Handle& stage,
    const ExpectedFileContent& expected, detail::StagingFault fault, bool backup)
{
#ifdef __linux__
    if (fchmod(stage.get(), 0600) < 0)
        io_error("cannot restrict staging permissions", linux_error());
#endif
    rewind_file(source);
    auto remaining = expected.size;
    std::array<std::uint8_t, 64 * 1024> buffer;
    while (remaining)
    {
        const auto count = read_some(source, std::span(buffer).first(std::min<std::uint64_t>(remaining, buffer.size())));
        if (!count)
            throw ExecutionJournalError("approved source shrank during staging");
        auto bytes = std::span(buffer).first(count);
        while (!bytes.empty())
        {
#ifdef _WIN32
            DWORD written = 0;
            if (!WriteFile(stage.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr))
                windows_error("cannot write staging data");
#else
            ssize_t written;
            do
            {
                written = write(stage.get(), bytes.data(), bytes.size());
            } while (written < 0 && errno == EINTR);
            if (written < 0)
                io_error("cannot write staging data", linux_error());
#endif
            if (!written)
                throw ExecutionJournalError("staging write made no progress");
            bytes = bytes.subspan(static_cast<std::size_t>(written));
            staging_checkpoint(fault, backup ? detail::StagingCheckpoint::backup_written : detail::StagingCheckpoint::written);
        }
        remaining -= count;
    }
    std::array<std::uint8_t, 1> extra{};
    if (read_some(source, extra))
        throw ExecutionJournalError("approved source grew during staging");

    rewind_file(stage);
    if (hash_live_data(stage, expected.size) != expected)
        throw ExecutionJournalError("staging content does not match the approval");
#ifdef _WIN32
    (void)parent;
    if (!FlushFileBuffers(stage.get()))
        windows_error("cannot flush staging file");
#else
    if (const auto error = sync_file(stage))
        io_error("cannot sync staging file", error);
    const Handle directory(openat(parent.get(), ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!directory || directory_identity(directory) != directory_identity(parent))
        throw ExecutionJournalError("cannot reopen checked staging parent");
    if (const auto error = sync_file(directory))
        io_error("cannot sync staging directory", error);
#endif
}

void require_single_file_link(const Handle& file)
{
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info))
        windows_error("cannot inspect installation link count");
    const auto links = info.nNumberOfLinks;
#else
    struct stat status{};
    if (fstat(file.get(), &status) < 0)
        io_error("cannot inspect installation link count", linux_error());
    const auto links = status.st_nlink;
#endif
    if (links != 1)
        throw ExecutionJournalError("installation file must have exactly one name");
}

#ifdef _WIN32
void require_plain_ntfs_data(const Handle& file)
{
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (!GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)))
        windows_error("cannot inspect replacement file attributes");
    if (attributes.FileAttributes & FILE_ATTRIBUTE_ENCRYPTED)
        throw ExecutionJournalError("encrypted NTFS files are outside the replacement contract");

    alignas(FILE_STREAM_INFO) std::array<std::byte, 4096> buffer{};
    if (!GetFileInformationByHandleEx(file.get(), FileStreamInfo, buffer.data(), static_cast<DWORD>(buffer.size())))
        windows_error("cannot verify that the NTFS file has only a default data stream");
    DWORD next{}, length{};
    std::memcpy(&next, buffer.data() + offsetof(FILE_STREAM_INFO, NextEntryOffset), sizeof(next));
    std::memcpy(&length, buffer.data() + offsetof(FILE_STREAM_INFO, StreamNameLength), sizeof(length));
    constexpr std::wstring_view default_stream = L"::$DATA";
    constexpr auto default_bytes = default_stream.size() * sizeof(wchar_t);
    if (next || length != default_bytes
        || std::memcmp(buffer.data() + offsetof(FILE_STREAM_INFO, StreamName), default_stream.data(), default_bytes) != 0)
        throw ExecutionJournalError("NTFS files with alternate data streams are outside the replacement contract");
}
#endif

void require_replaceable_file(const Handle& file)
{
    require_single_file_link(file);
#ifdef _WIN32
    require_plain_ntfs_data(file);
#else
    struct stat status{};
    if (fstat(file.get(), &status) < 0)
        io_error("cannot inspect replacement destination permissions", linux_error());
    if (status.st_uid != geteuid() || (status.st_mode & (S_IWGRP | S_IWOTH)) != 0)
        throw ExecutionJournalError("replacement destination must be owned by the effective user and protected from other writers");
#endif
}

#ifdef _WIN32
Handle pin_windows_stage(const Handle& stage)
{
    Handle pinned(ReOpenFile(stage.get(), DELETE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_FLAG_OPEN_REPARSE_POINT));
    if (!pinned)
        windows_error("cannot protect staging file from rename");
    check_handle(pinned, false);
    if (!same_live_object(stage, pinned))
        throw ExecutionJournalError("staging file changed while acquiring rename protection");
    return pinned;
}
#else
uid_t linux_directory_owner(const Handle& directory)
{
    struct stat status{};
    if (fstat(directory.get(), &status) < 0)
        io_error("cannot identify the namespace administrator", linux_error());
    return status.st_uid;
}

void check_linux_namespace_permissions(const Handle& directory, uid_t administrator, bool destination_parent)
{
    struct stat status{};
    if (fstat(directory.get(), &status) < 0)
        io_error("cannot inspect installation directory permissions", linux_error());
    const auto user = geteuid();
    const bool foreign_writer = (status.st_mode & (S_IWGRP | S_IWOTH)) != 0;
    // A trusted sticky ancestor such as /tmp protects its trusted child.
    // The directory receiving the final name must exclude foreign writers.
    if (!S_ISDIR(status.st_mode) || (status.st_uid != user && status.st_uid != administrator && status.st_uid != 0)
        || (destination_parent && status.st_uid != user)
        || (foreign_writer && (destination_parent || (status.st_mode & S_ISVTX) == 0)))
        throw ExecutionJournalError("Linux installation requires a protected owner-controlled directory chain");
}
#endif

void sync_execution_directory(const Handle& parent)
{
#ifdef __linux__
    const Handle directory(openat(parent.get(), ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!directory || !same_live_object(directory, parent))
        throw ExecutionJournalError("cannot reopen execution directory for sync");
    if (const auto error = sync_file(directory))
        io_error("cannot sync execution directory", error);
#else
    (void)parent;
#endif
}

Handle open_directory_stage(const Handle& parent, const fs::path& name, bool create)
{
#ifdef _WIN32
    DWORD error;
    constexpr ULONG directory_file = 0x00000001; // FILE_DIRECTORY_FILE
    auto result = open_windows_relative(parent, name, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, create ? nt_create_new : nt_open_existing, error, nullptr, directory_file);
    if (!result && create && windows_name_collision(error))
        throw ExecutionNameCollision("an object occupies the directory staging name");
    if (!result)
        windows_error("cannot open the exclusive directory stage", error);
    check_handle(result, true);
#else
    if (create && mkdirat(parent.get(), name.c_str(), 0700) < 0)
    {
        const auto error = linux_error();
        if (error == std::errc::file_exists)
            throw ExecutionNameCollision("an object occupies the directory staging name");
        io_error("cannot create the exclusive directory stage", error);
    }
    auto result = open_live_object(parent, name);
    if (!result || live_type(result) != EntryType::directory)
        throw ExecutionJournalError("directory stage is missing or changed type");
#endif
    return result;
}

void flush_installation(const Handle& parent, const Handle& file)
{
#ifdef _WIN32
    // The staged contents were flushed before the rename. A rename handle is
    // intentionally opened without write access or delete sharing.
    (void)parent;
    (void)file;
#else
    if (const auto error = sync_file(file))
        io_error("cannot sync installed file", error);
    sync_execution_directory(parent);
#endif
}

constexpr auto journal_name = "EXECUTION.journal";
#ifdef __linux__
thread_local detail::PublishFault execution_publish_fault{};
#endif

fs::path archived_journal_name(const ExecutionRunId& run)
{
    constexpr std::string_view hex = "0123456789abcdef";
    std::string name = "EXECUTION-";
    for (const auto byte : run)
    {
        name.push_back(hex[byte >> 4]);
        name.push_back(hex[byte & 0x0f]);
    }
    return fs::path(name + ".journal");
}

std::unique_ptr<ExecutionJournal> read_execution_journal(const Handle& directory, const fs::path& name = fs::path(journal_name))
{
    try
    {
        const auto file = open_relative(directory, name, false);
        if (!file)
            return {};
#ifdef __linux__
        check_stable_regular_file(directory, name.c_str(), file, "execution journal is not a stable regular file");
#else
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(file.get(), &info))
            windows_error("cannot inspect execution journal");
        if (info.nNumberOfLinks != 1)
            throw ExecutionJournalError("execution journal has multiple hard links");
#endif
        return std::make_unique<ExecutionJournal>(deserialize_execution_journal(
            read_bounded(file, detail::max_execution_journal_bytes, std::nullopt, "execution journal exceeds 16 MiB")));
    }
    catch (const SnapshotFormatError& error)
    {
        throw ExecutionJournalError(error.what());
    }
}

#ifdef _WIN32
void reject_orphan_conflict_copies(const Handle& directory)
{
    constexpr std::wstring_view prefix = L".synctoy-conflict-";
    for (const auto& entry : live_children(directory))
    {
        const auto& name = entry.native();
        if (name.size() >= prefix.size()
            && CompareStringOrdinal(name.data(), static_cast<int>(prefix.size()),
                prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL)
        {
            throw ExecutionJournalError(
                "an unresolved conflict copy exists without its execution journal; manual resolution is required");
        }
    }
}
#endif

void persist_execution_journal(const Handle& directory, const ExecutionJournal& journal, bool replace,
    const fs::path& name = fs::path(journal_name))
{
    const auto bytes = serialize_execution_journal(journal);
#ifdef _WIN32
    WindowsTemporaryFile temporary(directory);
    temporary.write_and_sync(bytes);
    if (const auto error = temporary.rename(directory, name.native(), replace); error != ERROR_SUCCESS)
        windows_error("cannot install execution journal", error);
#else
    using detail::PublishOperation;
    TemporaryFile temporary(directory);
    temporary.write_and_sync(bytes, nullptr, PublishOperation::write_generation, PublishOperation::sync_generation_file);
    const auto source = temporary.checked_name();
    const auto result = replace ? renameat(directory.get(), source, directory.get(), name.c_str())
        : renameat2(directory.get(), source, directory.get(), name.c_str(), RENAME_NOREPLACE);
    if (result < 0)
        io_error("cannot install execution journal", linux_error());
    temporary.renamed();
    if (const auto error = sync_file(directory))
        io_error("cannot sync directory after installing execution journal", error);
#endif
}

#endif

} // namespace

SnapshotStore::SnapshotStore(fs::path store_root) : store_root_(std::move(store_root)) {}

std::optional<PairSnapshot> SnapshotStore::load_latest(const SyncPair& expected_pair) const
{
    try
    {
        return load_current_snapshot(open_store(store_root_), expected_pair);
    }
    catch (const StoreIoError& error)
    {
        // Preserve the reader's existing exception type and diagnostic.
        throw SnapshotFormatError(error.what());
    }
}

PublishResult SnapshotStore::publish(
    const PairSnapshot& snapshot, std::optional<std::uint64_t> expected_previous_generation) const
{
#ifdef __linux__
    return detail::publish_snapshot(store_root_, snapshot, expected_previous_generation);
#elif defined(_WIN32)
    return publish_windows(store_root_, snapshot, expected_previous_generation);
#else
    validate_generation_sequence(snapshot.generation, expected_previous_generation);
    (void)serialize_snapshot(snapshot);

    const auto actual_generation = load_current_generation(open_store(store_root_), snapshot.pair);
    if (actual_generation != expected_previous_generation)
        return GenerationConflict{actual_generation};

    throw std::system_error(std::make_error_code(std::errc::operation_not_supported),
                            "snapshot publication writing is not implemented");
#endif
}

#ifdef __linux__
PublishResult detail::publish_snapshot(const fs::path& store_root, const PairSnapshot& snapshot,
    std::optional<std::uint64_t> expected_previous_generation, PublishFault fault)
{
    validate_generation_sequence(snapshot.generation, expected_previous_generation);
    const auto bytes = serialize_snapshot(snapshot);
    const auto directory = open_store(store_root);
    if (!directory)
    {
        if (expected_previous_generation)
            return GenerationConflict{std::nullopt};
        io_error("snapshot store directory must exist before publication", linux_error(ENOENT));
    }
    check_publish_filesystem(directory);

    reject_nested_publication(directory);
    const auto lock = lock_publish(directory, fault);
    const auto actual_generation = load_current_generation(directory, snapshot.pair);
    if (actual_generation != expected_previous_generation)
        return GenerationConflict{actual_generation};
    return publish_linux(directory, snapshot, bytes, fault);
}
#endif

std::u8string detail::ExecutionStaging::name(const ExecutionRunId& run, std::size_t operation)
{
    constexpr std::u8string_view hex = u8"0123456789abcdef";
    std::u8string result = u8".synctoy-stage-";
    for (const auto byte : run)
    {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0x0f]);
    }
    result.push_back(u8'-');
    const auto digits = std::to_string(operation);
    result.append(digits.begin(), digits.end());
    return result;
}

#if defined(__linux__) || defined(_WIN32)

ExpectedPresent inspect_execution_object(const fs::path& root, const RelativePath& relative_path)
{
    const auto directory = open_execution_directory(root);
    if (relative_path.empty())
        return {directory_identity(directory), EntryType::directory, {}};
    validate_execution_path(relative_path);
    std::vector<Handle> parents;
    const auto& parent = open_live_parent(directory, relative_path, parents);
    const fs::path name(relative_path.back());
    const auto object = open_live_object(parent, name);
    if (!object)
        throw ExecutionJournalError("cannot collect identity for an absent object");
    return inspect_live(directory, parent, name, object);
}

namespace
{

RelativePath execution_path(const fs::path& path)
{
    RelativePath result;
    for (const auto& component : path)
        result.push_back(component.u8string());
    validate_execution_path(result);
    return result;
}

void require_matching_scan(const ScanResult& scan, const ExecutionInventory& inventory)
{
    if (!scan.complete() || scan.entries.size() != inventory.size())
        throw ExecutionJournalError("current inventory differs from the preview scan");
    std::set<RelativePath> seen;
    for (const auto& entry : scan.entries)
    {
        const auto path = execution_path(entry.relative_path);
        const auto found = inventory.find(path);
        if (found == inventory.end() || !seen.insert(path).second)
            throw ExecutionJournalError("current paths differ from the preview scan");
        const auto& evidence = found->second;
        const auto size = evidence.observed.content ? std::optional{evidence.observed.content->size} : std::nullopt;
        const auto mismatch = [&](const char* field)
        {
            const auto name = entry.relative_path.generic_u8string();
            throw ExecutionJournalError(std::string("current ") + field + " differs from the preview scan: "
                + std::string(name.begin(), name.end()));
        };
        if (entry.type != evidence.observed.type)
            mismatch("object type");
        if (size != entry.size)
            mismatch("file size");
        if (detail::preview_timestamp(entry) != evidence.modified)
            mismatch("last-write timestamp");
    }
}

} // namespace

PreviewBackend detail::preview_backend(const fs::path& store, const SyncPair& pair, const fs::path& coordinator)
{
    const auto local = [](const fs::path& path)
    {
        if (path.empty())
            return true;
#ifdef _WIN32
        const auto root_name = path.root_name().native();
        if (root_name.starts_with(L"\\\\") || root_name.starts_with(L"//"))
            return false;
#endif
        try
        {
            // A first-run store can be absent. Its nearest existing ancestor
            // still identifies the filesystem without creating directories.
            for (auto current = fs::absolute(path); !current.empty(); current = current.parent_path())
            {
                const auto directory = open_store(current);
                if (directory)
                {
#ifdef _WIN32
                    check_local_ntfs(directory);
#else
                    check_publish_filesystem(directory);
#endif
                    return true;
                }
                if (current == current.parent_path())
                    break;
            }
        }
        catch (const std::system_error&) {}
        catch (const SnapshotFormatError&) {}
        return false;
    };

    return local(store) && local(fs::path(pair.left.location)) && local(fs::path(pair.right.location)) && local(coordinator)
        ? native_preview_backend() : PreviewBackend::read_only;
}

detail::InstallationApproval detail::approve_installations(const fs::path& coordinator_path, const fs::path& store_path,
    const SyncPair& pair, SyncMode mode, const std::optional<PairSnapshot>& baseline,
    const ScanResult& left, const ScanResult& right)
{
    const auto preview = make_sync_preview(mode, left, right, baseline ? &*baseline : nullptr,
        preview_backend(store_path, pair, coordinator_path));
    if (!is_installation_preview(preview))
        throw ExecutionJournalError("preview contains unresolved cases or unsupported operations");

    const auto coordinator = execution_directory(coordinator_path);
    const auto store = execution_directory(store_path);
    const auto roots = open_execution_roots(pair, coordinator, store);
    if (load_current_snapshot(store.handle, pair) != baseline)
        throw ExecutionJournalError("snapshot baseline changed after the preview");
    if (preview.baseline_generation == std::numeric_limits<std::uint64_t>::max())
        throw ExecutionJournalError("snapshot generation cannot be advanced");

    const auto trees = capture_inventories(roots);
    require_matching_scan(left, trees[0]);
    require_matching_scan(right, trees[1]);
    for (const auto& tree : trees)
        for (const auto& [path, evidence] : tree)
            if (std::ranges::any_of(path, detail::reserved_execution_name))
                throw ExecutionJournalError("a reserved execution artifact is present; inspect the original journal and archive retained files before starting a new run");
    ApprovalBinding binding{pair, mode, store.identity(), roots[0].identity(), roots[1].identity(),
        preview.baseline_generation};
    binding.approved_inventory = inventory_fingerprint(binding, trees);
    if (baseline)
        binding.previous_snapshot_digest = detail::execution_sha256(serialize_snapshot(*baseline));

    std::vector<ApprovedOperation> operations;
    std::map<std::pair<std::size_t, RelativePath>, std::uint32_t> created;
    for (const auto& entry : preview.entries)
    {
        if (entry.status != PreviewStatus::proposed)
            continue;
        if (operations.size() == detail::max_execution_operations)
            throw ExecutionJournalError("too many journal operations");
        auto path = execution_path(entry.relative_path);
        const auto target = entry.operation->target == SyncSide::right ? 1u : 0u;
        const auto source = 1u - target;
        const auto& observed = target == 0 ? entry.left : entry.right;
        const auto directory = entry.operation->operation == PreviewOperation::create_directory;
        const bool remove = entry.operation->operation == PreviewOperation::remove_empty_directory;
        const auto replace = !remove && observed.observed == ScanEntryState::present;

        std::vector<ApprovedParent> ancestry;
        RelativePath prefix;
        Handle current_parent;
        for (std::size_t depth = 0; depth + 1 < path.size(); ++depth)
        {
            prefix.push_back(path[depth]);
            if (const auto dependency = created.find({target, prefix}); dependency != created.end())
                ancestry.emplace_back(CreatedParent{dependency->second});
            else
            {
                if (!ancestry.empty() && std::holds_alternative<CreatedParent>(ancestry.back()))
                    throw ExecutionJournalError("a destination under a planned directory lacks its own parent approval");
                const auto& evidence = trees[target].at(prefix).observed;
                auto checked = open_live_object(current_parent ? current_parent : roots[target].handle, fs::path(path[depth]));
                if (!checked || live_type(checked) != EntryType::directory || directory_identity(checked) != evidence.identity)
                    throw ExecutionJournalError("a proposed destination ancestor has changed");
                ancestry.emplace_back(evidence.identity);
                current_parent = std::move(checked);
            }
        }
        const auto source_directory = trees[source].find(prefix);
        if (!prefix.empty() && (source_directory == trees[source].end()
            || source_directory->second.observed.type != EntryType::directory))
            throw ExecutionJournalError("approved source parent is missing or not a directory");
        const auto source_parent = prefix.empty() ? roots[source].identity() : source_directory->second.observed.identity;
        PathPrecondition original{source_parent, ExpectedAbsent{}};
        if (!remove)
            original.observation = trees[source].at(path).observed;
        PathPrecondition destination{ancestry.empty() ? ApprovedParent{roots[target].identity()} : ancestry.back(), ExpectedAbsent{}};
        if (std::holds_alternative<ObjectIdentity>(destination.parent))
        {
            const auto& parent = current_parent ? current_parent : roots[target].handle;
            const fs::path name(path.back());
            const auto object = open_live_object(parent, name);
            if (replace || remove)
            {
                const auto& previous = trees[target].at(path).observed;
                if (!object || directory_identity(object) != previous.identity || live_type(object) != previous.type)
                    throw ExecutionJournalError("approved destination changed before approval");
                if (remove)
                    verify_empty_directory(parent, name, object);
                else
                    require_replaceable_file(object);
                destination.observation = previous;
            }
            else if (object)
                throw ExecutionNameCollision("a proposed destination is occupied");
        }
        else if (replace || remove)
            throw ExecutionJournalError("a present destination cannot have a not-yet-created parent");

        if (directory)
            created.emplace(std::pair{target, path}, static_cast<std::uint32_t>(operations.size()));
        const auto kind = directory ? ExecutionOperation::create_directory
            : remove ? ExecutionOperation::remove_empty_directory
            : replace ? ExecutionOperation::replace_file : ExecutionOperation::create_file;
        operations.push_back({kind, entry.operation->target, std::move(path), std::move(original),
            std::move(destination), std::move(ancestry)});
    }
    return {ExecutionApproval(std::move(binding), std::move(operations)), coordinator.identity()};
}

ExecutionRunId detail::new_execution_run_id()
{
    auto id = local_random_id();
    // Reserve the version bits so the identifier cannot be all zero.
    id[6] = static_cast<std::uint8_t>((id[6] & 0x0f) | 0x40);
    return id;
}

struct PreparedExecutionOperation::Impl
{
    std::weak_ptr<const int> session;
    ExecutionRunId run;
    std::size_t index{};
    std::size_t target{};
    std::array<ExecutionDirectory, 2> roots;
    VerifiedPath source;
    VerifiedPath destination;
    Handle staged;
};

PreparedExecutionOperation::PreparedExecutionOperation(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
PreparedExecutionOperation::~PreparedExecutionOperation() = default;
PreparedExecutionOperation::PreparedExecutionOperation(PreparedExecutionOperation&&) noexcept = default;
PreparedExecutionOperation& PreparedExecutionOperation::operator=(PreparedExecutionOperation&&) noexcept = default;

namespace
{

bool may_have_installed(const InstallationRecord& installation)
{
    const auto& events = installation.events;
    const auto last_attempt = std::find_if(events.rbegin(), events.rend(), [](InstallationEvent event)
    {
        return event != InstallationEvent::recovery_started && event != InstallationEvent::recovery_blocked;
    });
    return last_attempt != events.rend() && *last_attempt != InstallationEvent::collision
        && *last_attempt != InstallationEvent::validation_failed;
}

} // namespace

struct ExecutionJournalSession::Impl
{
    Impl(const fs::path& coordinator_root, const fs::path& store_root,
        const ApprovalBinding* approval = nullptr, const ObjectIdentity* expected_coordinator = nullptr,
        bool recovery_only = false)
        : coordinator_path(fs::absolute(coordinator_root)), store_path(fs::absolute(store_root)),
          coordinator(open_execution_directory(coordinator_path)), store(open_execution_directory(store_path)),
          identity(directory_identity(store)), owner(identity), recovery_only(recovery_only)
    {
        if (approval)
        {
            if (directory_identity(coordinator) != *expected_coordinator || identity != approval->store)
                throw ExecutionJournalError("approved execution metadata directory identity changed");
            (void)verify_roots(*approval);
        }
        if (recovery_only && !open_live_object(coordinator, fs::path(journal_name)))
        {
#ifdef _WIN32
            reject_orphan_conflict_copies(coordinator);
#endif
            return;
        }
#ifdef _WIN32
        coordinator_lock = lock_local_file(coordinator, L"EXECUTION.lock", false, recovery_only);
        store_lock = lock_local_file(store, L"PUBLISH.lock", false, recovery_only);
#else
        coordinator_lock = lock_local_file(coordinator, "EXECUTION.lock", false, nullptr, recovery_only);
        store_lock = lock_local_file(store, "PUBLISH.lock", false, nullptr, recovery_only);
#endif
        current = read_execution_journal(coordinator);
#ifdef _WIN32
        if (!current)
            reject_orphan_conflict_copies(coordinator);
#endif
        recovery = current && !current->terminal();
        if (recovery && current->approval().binding().store != identity)
            throw ExecutionJournalError("unfinished execution journal belongs to a different store");
    }

    void require_active() const
    {
        if (recovery || !current || current->state() != ExecutionRunState::active)
            throw ExecutionJournalError("no mutable execution journal in this session");
        current->approval().require_mode_policy();
    }

    void require_reconcilable(ExecutionRunId run_id) const
    {
        if (poisoned || !current || current->terminal() || current->run_id() != run_id
            || current->approval().binding().store != identity)
            throw ExecutionJournalError("the requested run cannot be reconciled in this session");
    }

    std::array<ExecutionDirectory, 2> verify_roots(const ApprovalBinding& binding) const
    {
        const auto live_coordinator = execution_directory(coordinator_path);
        const auto live_store = execution_directory(store_path);
        if (live_coordinator.identity() != directory_identity(coordinator) || live_store.identity() != identity)
            throw ExecutionJournalError("execution metadata directory identity changed");

        auto roots = open_execution_roots(binding.pair, live_coordinator, live_store);
        if (roots[0].identity() != binding.left_root || roots[1].identity() != binding.right_root)
            throw ExecutionJournalError("approved sync root identity changed");
        return roots;
    }

#ifdef _WIN32
    std::vector<Handle> protect_conflict_directory() const
    {
        auto guards = open_store_chain(coordinator_path, DirectorySharing::deny_rename);
        if (guards.size() < 2 || !same_live_object(guards.back(), coordinator))
            throw ExecutionJournalError("conflict coordinator no longer matches the execution directory");
        check_local_ntfs(guards.back());

        // ReOpenFile requires a handle originating from CreateFile. The pinned
        // coordinator chain was opened with NtCreateFile, so reopen the final
        // component relative to its already-pinned parent instead.
        DWORD open_error = ERROR_SUCCESS;
        const Handle security_handle(open_windows_relative(guards[guards.size() - 2],
            coordinator_path.filename(), READ_CONTROL | FILE_READ_ATTRIBUTES,
            windows_directory_sharing(DirectorySharing::deny_rename), nt_open_existing, open_error));
        if (!security_handle)
            windows_error("cannot read conflict coordinator security", open_error);
        if (!same_live_object(security_handle, coordinator))
            throw ExecutionJournalError("conflict coordinator identity changed");

        PSID owner_sid = nullptr;
        PACL acl = nullptr;
        PSECURITY_DESCRIPTOR raw = nullptr;
        const auto error = GetSecurityInfo(security_handle.get(), SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner_sid, nullptr, &acl, nullptr, &raw);
        const std::unique_ptr<void, decltype(&LocalFree)> security(raw, LocalFree);
        if (error != ERROR_SUCCESS)
            windows_error("cannot inspect conflict coordinator access control", error);

        HANDLE raw_token = nullptr;
        if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &raw_token))
        {
            if (GetLastError() != ERROR_NO_TOKEN || !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token))
                windows_error("cannot identify the conflict coordinator owner");
        }
        const Handle token_handle(raw_token);
        alignas(TOKEN_USER) std::array<std::byte, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> user{};
        DWORD size = 0;
        if (!GetTokenInformation(token_handle.get(), TokenUser, user.data(), static_cast<DWORD>(user.size()), &size))
            windows_error("cannot inspect current user identity");
        TOKEN_USER token_user{};
        std::memcpy(&token_user, user.data(), sizeof(token_user));
        if (!acl || !owner_sid || !EqualSid(owner_sid, token_user.User.Sid))
            throw ExecutionJournalError("conflict coordinator must be owned and protected by the current user");

        // A directory grant can remove a file independently of its private DACL.
        constexpr ACCESS_MASK mutating = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_DELETE_CHILD
            | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_ALL | GENERIC_WRITE;
        for (DWORD i = 0; i < acl->AceCount; ++i)
        {
            void* entry = nullptr;
            if (!GetAce(acl, i, &entry))
                windows_error("cannot inspect conflict coordinator access entry");
            const auto* header = static_cast<const ACE_HEADER*>(entry);
            if ((header->AceFlags & INHERIT_ONLY_ACE) || header->AceType == ACCESS_DENIED_ACE_TYPE)
                continue;
            if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
                throw ExecutionJournalError("unsupported conflict coordinator access entry");
            auto* grant = static_cast<ACCESS_ALLOWED_ACE*>(entry);
            auto* sid = &grant->SidStart;
            if ((grant->Mask & mutating) && !EqualSid(sid, owner_sid)
                && !IsWellKnownSid(sid, WinLocalSystemSid) && !IsWellKnownSid(sid, WinBuiltinAdministratorsSid)
                && !IsWellKnownSid(sid, WinCreatorOwnerRightsSid))
                throw ExecutionJournalError("conflict coordinator grants mutation to another principal");
        }
        return guards;
    }

    ConflictCopy observe_replacement_target(const Handle& root) const
    {
        const auto& operation = current->approval().operations().front();
        const auto& expected = std::get<ExpectedPresent>(operation.destination.observation);
        ConflictCopy record{directory_identity(coordinator), detail::ConflictStaging::name(current->run_id()),
            ConflictReason::ambiguous, {}, {}};
        try
        {
            std::vector<Handle> parents;
            const auto& parent = open_live_parent(root, operation.path, parents);
            if (directory_identity(parent) != expected_parent(operation.destination.parent, *current)
                || parents.size() != operation.destination_ancestry.size())
                return record;
            for (std::size_t depth = 0; depth < parents.size(); ++depth)
                if (directory_identity(parents[depth]) != expected_parent(operation.destination_ancestry[depth], *current))
                    return record;
            const fs::path leaf(operation.path.back());
            const auto object = open_live_object(parent, leaf);
            if (!object)
                record.reason = ConflictReason::missing;
            else if (live_type(object) == EntryType::regular_file)
            {
                require_root_volume(root, object);
                record.observed = directory_identity(object);
                if (record.observed != expected.identity)
                    record.reason = ConflictReason::foreign_identity;
                else
                {
                    const auto data = open_live_data(parent, leaf, object);
                    const bool unchanged = file_size(data) == expected.content->size
                        && hash_live_data(data, expected.content->size) == *expected.content;
                    const auto named = open_live_object(parent, leaf);
                    if (named && same_live_object(named, object) && live_type(named) == EntryType::regular_file)
                        record.reason = unchanged ? ConflictReason::replacement_unavailable : ConflictReason::modified;
                }
            }
        }
        catch (const std::system_error& error)
        {
            record.target_error = static_cast<std::uint32_t>(error.code().value());
            // Reparse points or invalid paths must remain ambiguous.
            if (*record.target_error == ERROR_ACCESS_DENIED || *record.target_error == ERROR_SHARING_VIOLATION
                || *record.target_error == ERROR_LOCK_VIOLATION || *record.target_error == ERROR_READ_FAULT)
                record.reason = ConflictReason::inaccessible;
        }
        catch (const ExecutionJournalError&) {}
        catch (const SnapshotFormatError&) {}
        return record;
    }

    void save_conflict(ConflictCopy record)
    {
        auto updated = std::make_unique<ExecutionJournal>(*current);
        updated->record_conflict(std::move(record));
        persist(std::move(updated));
    }

    const ExpectedFileContent& conflict_content() const
    {
        return *std::get<ExpectedPresent>(current->approval().operations().front().source.observation).content;
    }

    Handle verify_conflict_copy(const Handle& parent, bool writable) const
    {
        const auto& record = *current->conflict();
        if (record.parent != directory_identity(parent) || !record.object
            || (record.state != ConflictCopyState::created && record.state != ConflictCopyState::stage_ready
                && record.state != ConflictCopyState::secured))
            throw ExecutionJournalError("conflict copy lacks a verified creation identity");
        DWORD error;
        auto file = open_windows_relative(parent, fs::path(record.name),
            GENERIC_READ | (writable ? GENERIC_WRITE : 0), FILE_SHARE_READ, nt_open_existing, error);
        if (!file)
            windows_error("cannot reopen conflict copy for identity and content verification", error);
        check_handle(file, false);
        require_single_file_link(file);
        require_plain_ntfs_data(file);
        if (directory_identity(file) != *record.object || hash_live_data(file, conflict_content().size) != conflict_content())
            throw ExecutionJournalError("conflict copy has unexpected identity or content");
        return file;
    }
#endif

    std::unique_ptr<PreparedExecutionOperation::Impl> prepare(std::size_t index,
        const JournalOperation* completed = nullptr, bool verify_source = true) const
    {
        if (index >= current->progress().size())
            throw ExecutionJournalError("invalid operation index");
        const auto& operation = current->approval().operations()[index];
        auto prepared = std::make_unique<PreparedExecutionOperation::Impl>();
        prepared->session = token;
        prepared->run = current->run_id();
        prepared->index = index;
        prepared->target = target_index(operation);
        prepared->roots = verify_roots(current->approval().binding());
        if (verify_source)
            prepared->source = verify_live_condition(prepared->roots[1 - prepared->target].handle,
                operation.path, operation.source, *current);
        auto destination = operation.destination;
        if (completed)
        {
            if (completed->result)
            {
                const auto& source = std::get<ExpectedPresent>(operation.source.observation);
                destination.observation = ExpectedPresent{*completed->result, source.type, source.content};
            }
            else
                destination.observation = ExpectedAbsent{};
        }
        prepared->destination = verify_live_condition(prepared->roots[prepared->target].handle,
            operation.path, destination, *current);
        if ((operation.kind == ExecutionOperation::create_directory || operation.kind == ExecutionOperation::remove_empty_directory
            || !operation.destination_ancestry.empty())
            && prepared->destination.parents.size() != operation.destination_ancestry.size())
            throw ExecutionJournalError("operation has no approved destination ancestor chain");
        for (std::size_t depth = 0; depth < operation.destination_ancestry.size(); ++depth)
            if (directory_identity(prepared->destination.parents[depth])
                != expected_parent(operation.destination_ancestry[depth], *current))
                throw ExecutionJournalError("approved destination ancestor identity changed");
        return prepared;
    }

    void revalidate(const PreparedExecutionOperation::Impl& pinned) const
    {
        require_active();
        if (pinned.session.lock() != token || pinned.run != current->run_id()
            || current->progress()[pinned.index].progress == OperationProgress::completed)
            throw ExecutionJournalError("verified handles no longer belong to an active operation");

        const auto fresh = prepare(pinned.index);
        for (std::size_t i = 0; i < fresh->roots.size(); ++i)
            if (fresh->roots[i].ancestry != pinned.roots[i].ancestry
                || !same_live_object(fresh->roots[i].handle, pinned.roots[i].handle))
                throw ExecutionJournalError("approved root ancestry changed");

        const auto compare = [](const VerifiedPath& a, const VerifiedPath& b)
        {
            if (a.parents.size() != b.parents.size() || static_cast<bool>(a.object) != static_cast<bool>(b.object)
                || (a.object && !same_live_object(a.object, b.object)))
                throw ExecutionJournalError("pinned execution object changed");
            for (std::size_t i = 0; i < a.parents.size(); ++i)
                if (!same_live_object(a.parents[i], b.parents[i]))
                    throw ExecutionJournalError("pinned execution directory changed");
        };
        compare(pinned.source, fresh->source);
        compare(pinned.destination, fresh->destination);
        if (pinned.staged)
        {
            const auto& saved = current->progress()[pinned.index].staging;
            if (!saved || !saved->object
                || (saved->progress != StagingProgress::created && saved->progress != StagingProgress::ready))
                throw ExecutionJournalError("pinned staging object has no valid journal record");
            const auto& parent = pinned.destination.parent(pinned.roots[pinned.target].handle);
            const auto stage = open_live_object(parent, fs::path(saved->path.back()));
            const auto& operation = current->approval().operations()[pinned.index];
            const auto& expected = std::get<ExpectedPresent>(operation.source.observation);
            if (!stage || live_type(stage) != expected.type || !same_live_object(stage, pinned.staged)
                || directory_identity(stage) != *saved->object)
                throw ExecutionJournalError("pinned staging name no longer identifies its object");
            if (saved->progress == StagingProgress::ready)
            {
                if (expected.type == EntryType::directory)
                    verify_empty_directory(parent, fs::path(saved->path.back()), stage);
                else
                {
                    rewind_file(pinned.staged);
                    if (hash_live_data(pinned.staged, expected.content->size) != *expected.content)
                        throw ExecutionJournalError("ready staging content changed");
                }
            }
        }
    }

    ExecutionDigest target_namespace(const PreparedExecutionOperation::Impl& pinned) const
    {
        std::vector<std::uint8_t> bytes;
        const auto append = [&](const ObjectIdentity& id)
        {
            for (std::size_t shift = 0; shift < 64; shift += 8)
                bytes.push_back(static_cast<std::uint8_t>(id.volume >> shift));
            bytes.insert(bytes.end(), id.object.begin(), id.object.end());
        };
        for (const auto& id : pinned.roots[pinned.target].ancestry)
            append(id);
        for (const auto& parent : pinned.destination.parents)
            append(directory_identity(parent));
        return detail::execution_sha256(bytes);
    }

    std::vector<Handle> protect_namespace(const PreparedExecutionOperation::Impl& pinned) const
    {
        const auto& binding = current->approval().binding();
        const auto& locator = pinned.target == 1 ? binding.pair.right.location : binding.pair.left.location;
#ifdef _WIN32
        // Take each deny-delete handle as part of the checked traversal. An
        // attributes-only open does not participate in the share-access check.
        auto guards = open_store_chain(fs::path(locator), DirectorySharing::deny_rename);
        const auto& ancestry = pinned.roots[pinned.target].ancestry;
        if (guards.empty() || guards.size() != ancestry.size())
            throw ExecutionJournalError("installation root ancestry changed while acquiring protection");
        check_local_ntfs(guards.back());
        for (std::size_t i = 0; i < guards.size(); ++i)
            if (directory_identity(guards[i]) != ancestry[i])
                throw ExecutionJournalError("installation root ancestry changed while acquiring protection");

        const auto& operation = current->approval().operations()[pinned.index];
        for (std::size_t i = 0; i < pinned.destination.parents.size(); ++i)
        {
            auto parent = open_relative(guards.back(), fs::path(operation.path[i]), true,
                DirectorySharing::deny_rename);
            if (!parent || !same_live_object(parent, pinned.destination.parents[i]))
                throw ExecutionJournalError("installation parent changed while acquiring protection");
            guards.push_back(std::move(parent));
        }
        return guards;
#else
        // The owner of the process namespace root is a deployment administrator
        // even in an id-mapped container where that owner is not numeric UID 0.
        const auto anchor = open_anchor("/");
        const auto administrator = linux_directory_owner(anchor);
        const auto protect = [&](const Handle& directory)
        {
            check_linux_namespace_permissions(directory, administrator, false);
        };
        const auto root = open_execution_directory(fs::path(locator), protect);
        if (!same_live_object(root, pinned.roots[pinned.target].handle))
            throw ExecutionJournalError("installation root changed while acquiring namespace protection");
        for (const auto& parent : pinned.destination.parents)
            protect(parent);
        check_linux_namespace_permissions(pinned.destination.parent(pinned.roots[pinned.target].handle), administrator, true);
        return {};
#endif
    }

    void record_installation(std::size_t index, InstallationEvent event)
    {
        auto updated = std::make_unique<ExecutionJournal>(*current);
        updated->record_installation(index, event);
        persist(std::move(updated));
        recovery = event == InstallationEvent::collision || event == InstallationEvent::uncertain
            || event == InstallationEvent::recovery_started || event == InstallationEvent::recovery_blocked
            || event == InstallationEvent::validation_failed;
    }

    ObjectIdentity finish_installation(std::size_t index)
    {
        auto updated = std::make_unique<ExecutionJournal>(*current);
        const auto identity = *updated->progress()[index].staging->object;
        updated->record_installation(index, InstallationEvent::installed);
        updated->complete(index, identity);
        persist(std::move(updated));
        return identity;
    }

    void verify_artifact(const PreparedExecutionOperation::Impl& pinned, const StagingRecord& artifact,
        const ExpectedPresent& expected, ExecutionInventory* inventory = nullptr) const
    {
        const auto& root = pinned.roots[pinned.target].handle;
        const auto& parent = pinned.destination.parent(root);
        const fs::path name(artifact.path.back());
        if (directory_identity(parent) != artifact.parent)
            throw ExecutionJournalError("execution artifact parent has changed");
        const auto object = open_live_object(parent, name);
        if (!object)
            throw ExecutionJournalError("a required staging or backup artifact is missing");
        (void)inspect_live(root, parent, name, object, &expected);
        require_single_file_link(object);
#ifdef _WIN32
        require_plain_ntfs_data(object);
#endif
        if (inventory)
        {
            const auto found = inventory->find(artifact.path);
            if (found == inventory->end() || found->second.observed != expected)
                throw ExecutionJournalError("inventoried execution artifact does not match the journal");
            inventory->erase(found);
        }
    }

    void verify_backup(const PreparedExecutionOperation::Impl& pinned, ExecutionInventory* inventory = nullptr) const
    {
        const auto& approved = current->approval().operations()[pinned.index];
        const auto& record = current->progress()[pinned.index];
        if (!record.backup || record.backup->progress != StagingProgress::ready || !record.backup->object
            || record.backup->target_namespace != target_namespace(pinned))
            throw ExecutionJournalError("replacement lacks a verified backup in the approved namespace");
        const auto& previous = std::get<ExpectedPresent>(approved.destination.observation);
        verify_artifact(pinned, *record.backup,
            ExpectedPresent{*record.backup->object, EntryType::regular_file, previous.content}, inventory);
    }

    void verify_displaced(const PreparedExecutionOperation::Impl& pinned, ExecutionInventory* inventory = nullptr) const
    {
        const auto& approved = current->approval().operations()[pinned.index];
        const auto& record = current->progress()[pinned.index];
#ifdef __linux__
        if (approved.kind == ExecutionOperation::replace_file)
        {
            verify_artifact(pinned, *record.staging, std::get<ExpectedPresent>(approved.destination.observation), inventory);
            return;
        }
#else
        (void)approved;
        (void)inventory;
#endif
        const auto& parent = pinned.destination.parent(pinned.roots[pinned.target].handle);
        if (open_live_object(parent, fs::path(record.staging->path.back())))
            throw ExecutionJournalError("staging name is unexpectedly occupied after installation");
    }

    std::unique_ptr<PreparedExecutionOperation::Impl> check_installed(std::size_t index) const
    {
        const auto& record = current->progress()[index];
        auto result = record;
        result.result = record.staging->object;
        auto installed = prepare(index, &result);
        if (target_namespace(*installed) != record.installation->target_namespace)
            throw ExecutionJournalError("installation namespace changed");
        verify_displaced(*installed);
        if (current->approval().operations()[index].kind == ExecutionOperation::replace_file)
        {
            verify_backup(*installed);
#ifdef _WIN32
            require_plain_ntfs_data(installed->destination.object);
#endif
        }
        if (current->approval().operations()[index].kind == ExecutionOperation::create_directory)
        {
            if (record.progress != OperationProgress::completed)
                verify_empty_directory(installed->destination.parent(installed->roots[installed->target].handle),
                    fs::path(current->approval().operations()[index].path.back()), installed->destination.object);
        }
        else
            require_single_file_link(installed->destination.object);
        return installed;
    }

    void sync_installed(const PreparedExecutionOperation::Impl& pinned) const
    {
        const auto& parent = pinned.destination.parent(pinned.roots[pinned.target].handle);
        if (current->approval().operations()[pinned.index].kind == ExecutionOperation::create_directory)
        {
            sync_execution_directory(pinned.destination.object);
            sync_execution_directory(parent);
        }
        else
            flush_installation(parent, pinned.destination.data);
    }

    ObjectIdentity perform_installation(PreparedExecutionOperation::Impl& pinned, detail::InstallationFault fault)
    {
        const auto index = pinned.index;
        const auto recorded = *current->progress()[index].installation;
        const auto staging = *current->progress()[index].staging;
        const auto& approved = current->approval().operations()[index];
        const bool replace = approved.kind == ExecutionOperation::replace_file;
#ifdef _WIN32
        if (replace)
            throw ExecutionJournalError("NTFS replacement is blocked; preserve the approved source as a conflict copy");
#endif
        const bool directory = approved.kind == ExecutionOperation::create_directory;
        const fs::path final_name(approved.path.back());
        const fs::path stage_name(staging.path.back());
        bool attempt_started = false;
        try
        {
            if (fault)
                fault(detail::InstallationCheckpoint::before_validation);
            const auto guards = protect_namespace(pinned);
#ifdef _WIN32
            const auto& parent = guards.back();
#else
            const auto& parent = pinned.destination.parent(pinned.roots[pinned.target].handle);
#endif
            revalidate(pinned);
            if (target_namespace(pinned) != recorded.target_namespace)
                throw ExecutionJournalError("installation ancestry differs from the journal");
            if (!directory)
                require_single_file_link(pinned.staged);
            if (replace)
            {
                require_replaceable_file(pinned.destination.object);
                verify_backup(pinned);
            }
#ifdef _WIN32
            const auto rename_handle = directory ? Handle{} : pin_windows_stage(pinned.staged);
#endif
            if (fault)
            {
                fault(detail::InstallationCheckpoint::before_rename);
                revalidate(pinned);
            }
            const auto named_stage = open_live_object(parent, stage_name);
            if (!named_stage || !same_live_object(named_stage, pinned.staged)
                || directory_identity(named_stage) != staging.object)
                throw ExecutionJournalError("staging name changed before installation");
            if (directory)
                revalidate(pinned);
            if (fault)
                fault(detail::InstallationCheckpoint::at_native_rename);
            if (replace)
            {
                revalidate(pinned);
                require_replaceable_file(pinned.destination.object);
                verify_backup(pinned);
#ifdef _WIN32
                require_plain_ntfs_data(pinned.source.object);
                require_plain_ntfs_data(pinned.staged);
#endif
            }
#ifdef _WIN32
            if (!replace && !directory)
                pinned.staged = Handle{};
            attempt_started = true;
            const auto error = windows_rename(directory ? pinned.staged : rename_handle,
                parent, final_name.native(), false);
            if (windows_name_collision(error))
                throw ExecutionNameCollision("an object occupies the installation destination");
            if (error != ERROR_SUCCESS)
                windows_error("cannot install approved file without replacement", error);
            // The verification reader denies write sharing. Release the staging
            // writer only after the rename has consumed its name.
            if (directory)
                pinned.staged = Handle{};
#else
            attempt_started = true;
            const auto flags = replace ? RENAME_EXCHANGE : RENAME_NOREPLACE;
            if (renameat2(parent.get(), stage_name.c_str(), parent.get(), final_name.c_str(), flags) < 0)
            {
                const auto error = linux_error();
                if (error == std::errc::file_exists)
                    throw ExecutionNameCollision("an object occupies the installation destination");
                io_error(replace ? "cannot atomically exchange approved file" : "cannot install approved file without replacement", error);
            }
#endif
            if (fault)
                fault(detail::InstallationCheckpoint::after_rename);
            const auto installed = check_installed(index);
            sync_installed(*installed);
            (void)check_installed(index);
        }
        catch (const ExecutionNameCollision&)
        {
            record_installation(index, InstallationEvent::collision);
            throw;
        }
        catch (...)
        {
            // Even a pre-rename namespace failure leaves a staged artifact.
            // Only explicit recovery may inspect and advance this intent.
            record_installation(index, attempt_started ? InstallationEvent::uncertain : InstallationEvent::validation_failed);
            throw;
        }
        return finish_installation(index);
    }

    void verify_completed_removal(std::size_t index) const
    {
        const auto& progress = current->progress()[index];
        const auto& approved = current->approval().operations()[index];
        if (progress.progress != OperationProgress::completed || !progress.removal
            || progress.removal->progress != DirectoryRemovalProgress::removed
            || progress.removal->object != std::get<ExpectedPresent>(approved.destination.observation).identity)
            throw ExecutionJournalError("missing verified deletion receipt for the approved directory identity");
        const auto checked = prepare(index, &progress);
        if (target_namespace(*checked) != progress.removal->target_namespace)
            throw ExecutionJournalError("removed directory's parent chain changed after removal");
    }

#ifdef _WIN32
    void perform_directory_removal(PreparedExecutionOperation::Impl& pinned, bool resuming);
#endif

    PairSnapshot verified_result() const
    {
        if (!current->operations_completed() || !current->expected_inventory())
            throw ExecutionJournalError("publication requires a completed plan with approved inventory evidence");
        const auto& approval = current->approval();
        const auto& binding = approval.binding();
        const auto roots = verify_roots(binding);
        auto observed = capture_inventories(roots);
        const auto repeat = capture_inventories(verify_roots(binding));
        if (observed != repeat)
            throw ExecutionJournalError("execution inventories changed during final verification");
        for (std::size_t i = 0; i < approval.operations().size(); ++i)
        {
            const auto& operation = approval.operations()[i];
            const auto& progress = current->progress()[i];
            if (operation.kind == ExecutionOperation::remove_empty_directory)
            {
                verify_completed_removal(i);
                continue;
            }
            if (operation.kind == ExecutionOperation::create_directory)
            {
                if (!progress.installation || !progress.staging || progress.staging->object != progress.result)
                    throw ExecutionJournalError("directory completion lacks the staged identity and installation receipt");
                (void)check_installed(i);
                continue;
            }
            if (operation.kind != ExecutionOperation::replace_file)
                continue;
            if (!progress.installation || !progress.backup || !progress.staging)
                throw ExecutionJournalError("replacement completion lacks backup or installation evidence");
            const auto checked = check_installed(i);
            auto& target = observed[target_index(operation)];
            verify_backup(*checked, &target);
            verify_displaced(*checked, &target);
        }

        auto snapshot = inventory_snapshot(binding, observed);

        for (std::size_t i = 0; i < approval.operations().size(); ++i)
        {
            const auto& operation = approval.operations()[i];
            const auto& completed = current->progress()[i];
            auto& target = observed[target_index(operation)];
            auto found = target.find(operation.path);
            if (completed.result)
            {
                if (found == target.end() || *completed.result != found->second.observed.identity)
                    throw ExecutionJournalError("completed target is missing or its identity changed");
                found->second.observed.identity = {};
                found->second.modified.reset();
            }
            else if (found != target.end())
                throw ExecutionJournalError("removed target is still present");
            mask_destination_parent_time(target, operation.path);
        }
        if (inventory_fingerprint(binding, observed) != *current->expected_inventory())
            throw ExecutionJournalError("complete inventories differ from the approved execution result");
        return snapshot;
    }

    std::uint64_t require_published(const ExecutionJournal& journal) const
    {
        const auto& binding = journal.approval().binding();
        const auto generation = binding.previous_generation.value_or(0) + 1;
        const auto installed = load_current_snapshot(store, binding.pair);
        if (!installed || installed->generation != generation || !journal.publication_digest()
            || detail::execution_sha256(serialize_snapshot(*installed)) != *journal.publication_digest())
            throw ExecutionJournalError("CURRENT does not match the recorded publication intent");
        return generation;
    }

    std::unique_ptr<PreparedExecutionOperation::Impl> prepare_cleanup(const CleanupTarget& target) const
    {
        const auto& progress = current->progress()[target.operation];
        // Only the installed object and its retained artifacts belong to cleanup.
        // Changes to the old source after commit do not affect that proof.
        auto installed = prepare(target.operation, &progress, false);
        if (target_namespace(*installed) != progress.installation->target_namespace)
            throw ExecutionJournalError("cleanup target namespace differs from the committed execution");
        return installed;
    }

    ExpectedPresent cleanup_identity(const CleanupTarget& target) const
    {
        const auto& operation = current->approval().operations()[target.operation];
        auto original = std::get<ExpectedPresent>(operation.destination.observation);
        if (!target.displaced)
            original.identity = *current->progress()[target.operation].backup->object;
        return original;
    }

    const StagingRecord& cleanup_record(const CleanupTarget& target) const
    {
        const auto& progress = current->progress()[target.operation];
        return target.displaced ? *progress.staging : *progress.backup;
    }

    CleanupCandidate inspect_cleanup_target(const PreparedExecutionOperation::Impl& pinned, const CleanupTarget& target,
        std::optional<CleanupProgress> status) const
    {
        const auto& saved = cleanup_record(target);
        CleanupCandidate candidate{current->approval().operations()[target.operation].target,
            saved.path, std::nullopt, CleanupDisposition::eligible};
#ifdef __linux__
        auto holding = saved.path;
        holding.back() = u8".synctoy-clean-" + holding.back().substr(std::u8string_view(u8".synctoy-").size());
        candidate.holding_path = std::move(holding);
#endif
        const auto& parent = pinned.destination.parent(pinned.roots[pinned.target].handle);
        const auto original = open_live_object(parent, fs::path(candidate.original.back()));
        const auto held = candidate.holding_path ? open_live_object(parent, fs::path(candidate.holding_path->back())) : Handle{};
        if (original && held)
            throw ExecutionJournalError("both cleanup artifact names are occupied");
        if (status == CleanupProgress::removed || status == CleanupProgress::absent_after_intent)
        {
            if (original || held)
                throw ExecutionJournalError("a recorded cleanup name is occupied again");
            candidate.disposition = CleanupDisposition::recorded;
            return candidate;
        }
        if (!original && !held)
        {
            if (status != CleanupProgress::delete_intent)
                throw ExecutionJournalError("required committed backup or displaced file is missing");
            candidate.disposition = CleanupDisposition::confirm_absence;
            return candidate;
        }
        if (held && !status)
            throw ExecutionJournalError("cleanup holding name is occupied before a relocation intent");
        if (original && candidate.holding_path && status == CleanupProgress::delete_intent)
            throw ExecutionJournalError("artifact returned to its original name after deletion intent");
        auto record = saved;
        if (held)
        {
            record.path = *candidate.holding_path;
            candidate.disposition = CleanupDisposition::quarantined;
        }
        verify_artifact(pinned, record, cleanup_identity(target));
        return candidate;
    }

    void persist_cleanup(std::size_t index, CleanupProgress status)
    {
        auto updated = std::make_unique<ExecutionJournal>(*current);
        updated->record_cleanup(index, status);
        persist(std::move(updated));
    }

    void archive_terminal_journal() const
    {
        if (!current || !current->terminal())
            return;
        const auto name = archived_journal_name(current->run_id());
        if (const auto archive = read_execution_journal(coordinator, name))
        {
            if (*archive != *current)
                throw ExecutionJournalError("archived journal conflicts with the current terminal receipt");
            return;
        }
        persist_execution_journal(coordinator, *current, false, name);
    }

    void persist(std::unique_ptr<ExecutionJournal> next)
    {
        try
        {
            if (directory_identity(open_execution_directory(coordinator_path)) != directory_identity(coordinator)
                || directory_identity(open_execution_directory(store_path)) != identity)
                throw ExecutionJournalError("execution metadata directory identity changed");
            if (current)
            {
                const auto on_disk = read_execution_journal(coordinator);
                if (!on_disk || *on_disk != *current)
                    throw ExecutionJournalError("execution journal changed on disk");
            }
            persist_execution_journal(coordinator, *next, current != nullptr);
            current = std::move(next);
            recovery = current->state() != ExecutionRunState::active && !current->terminal();
        }
        catch (...)
        {
            // A failed persistence attempt may already be visible. Reopen for inspection.
            recovery = true;
            poisoned = true;
            throw;
        }
    }

    void record_failure(bool uncertain)
    {
        auto failed = std::make_unique<ExecutionJournal>(*current);
        failed->record_publication_failure(uncertain);
        persist(std::move(failed));
    }

    fs::path coordinator_path;
    fs::path store_path;
    Handle coordinator;
    Handle store;
    ObjectIdentity identity;
    ExecutionLockOwner owner;
    Handle coordinator_lock;
    Handle store_lock;
    std::unique_ptr<ExecutionJournal> current;
    bool recovery_only{};
    bool recovery{};
    bool poisoned{};
    std::shared_ptr<const int> token = std::make_shared<const int>(0);
};

ExecutionJournalSession::ExecutionJournalSession(const fs::path& coordinator_root, const fs::path& store_root)
    : impl_(std::make_unique<Impl>(coordinator_root, store_root)) {}

ExecutionJournalSession::ExecutionJournalSession(const fs::path& coordinator_root, const fs::path& store_root,
    const ApprovalBinding& binding, const ObjectIdentity& coordinator_identity)
    : impl_(std::make_unique<Impl>(coordinator_root, store_root, &binding, &coordinator_identity)) {}

ExecutionJournalSession::ExecutionJournalSession(const fs::path& coordinator_root, const fs::path& store_root,
    ExecutionSessionMode)
    : impl_(std::make_unique<Impl>(coordinator_root, store_root, nullptr, nullptr, true)) {}

ExecutionJournalSession::~ExecutionJournalSession() = default;

ObjectIdentity ExecutionJournalSession::store_identity() const { return impl_->identity; }

const ExecutionJournal* ExecutionJournalSession::journal() const noexcept { return impl_->current.get(); }

bool ExecutionJournalSession::recovery_required() const noexcept { return impl_->recovery; }

ExecutionDigest ExecutionJournalSession::capture_inventory(const ApprovalBinding& binding) const
{
    if (binding.store != impl_->identity)
        throw ExecutionJournalError("execution inventory belongs to a different store");
    const auto trees = capture_inventories(impl_->verify_roots(binding));
    if (trees != capture_inventories(impl_->verify_roots(binding)))
        throw ExecutionJournalError("execution inventories changed during approval capture");
    return inventory_fingerprint(binding, trees);
}

namespace
{

void require_executable_approval(const ExecutionApproval& approval)
{
    approval.require_mode_policy();
    for (const auto& operation : approval.operations())
    {
        if (operation.kind == ExecutionOperation::remove_file)
            throw ExecutionJournalError("file removal is unsupported");
        if (operation.kind == ExecutionOperation::remove_empty_directory && !detail::directory_removal_supported())
            throw ExecutionJournalError("directory removal requires an identity-bound NTFS delete operation");
    }
}
} // namespace

void ExecutionJournalSession::start(ExecutionRunId run_id, ExecutionApproval approval)
{
    require_executable_approval(approval);
    if (impl_->recovery_only || impl_->recovery || (impl_->current && !impl_->current->terminal()))
        throw ExecutionJournalError("an existing execution journal must be reconciled before another run");
    if ((impl_->current && impl_->current->run_id() == run_id)
        || open_live_object(impl_->coordinator, archived_journal_name(run_id)))
        throw ExecutionJournalError("execution run ID has already been used");
    if (impl_->current && impl_->current->state() == ExecutionRunState::committed
        && std::ranges::any_of(impl_->current->approval().operations(), [](const auto& operation)
            { return operation.kind == ExecutionOperation::replace_file; }))
    {
        const auto receipts = impl_->current->cleanup_progress();
        if (receipts.empty() || receipts.size() != impl_->current->cleanup_targets().size()
            || receipts.back() == CleanupProgress::relocate_intent || receipts.back() == CleanupProgress::delete_intent)
            throw ExecutionJournalError("finish the committed run's explicit cleanup before starting another run");
    }
    if (impl_->current && impl_->current->state() == ExecutionRunState::committed
        && impl_->current->approval().binding().store == impl_->identity)
        (void)impl_->require_published(*impl_->current);

    const auto& binding = approval.binding();
    if (binding.store != impl_->identity)
        throw ExecutionJournalError("execution approval belongs to a different store");
    const auto baseline = load_current_snapshot(impl_->store, binding.pair);
    const auto actual = baseline ? std::optional{baseline->generation} : std::nullopt;
    if (actual != binding.previous_generation)
        throw ExecutionGenerationConflict(actual);
    if (binding.previous_snapshot_digest
        && detail::execution_sha256(serialize_snapshot(*baseline)) != *binding.previous_snapshot_digest)
        throw ExecutionJournalError("snapshot baseline contents changed after approval");
    if (!binding.approved_inventory)
        throw ExecutionJournalError("approval has no complete initial inventory evidence");
#ifdef _WIN32
    if (std::ranges::any_of(approval.operations(), [](const auto& operation)
            { return operation.kind == ExecutionOperation::replace_file; }))
    {
        if (approval.operations().size() != 1 || !binding.previous_snapshot_digest)
            throw ExecutionJournalError("NTFS conflict preservation requires a single replacement and an exact snapshot baseline");
        const auto guards = impl_->protect_conflict_directory();
        (void)impl_->verify_roots(binding);
        auto conflict_binding = binding;
        // An artifact-only approval cannot lead to a proposed new inventory.
        conflict_binding.approved_inventory.reset();
        auto conflict_approval = ExecutionApproval(std::move(conflict_binding), {approval.operations().front()});
        impl_->archive_terminal_journal();
        impl_->persist(std::make_unique<ExecutionJournal>(run_id, std::move(conflict_approval)));
        return;
    }
#endif
    auto trees = capture_inventories(impl_->verify_roots(binding));
    if (inventory_fingerprint(binding, trees) != *binding.approved_inventory)
        throw ExecutionJournalError("initial inventories differ from the execution approval");
    apply_inventory_plan(trees, approval);
    const auto expected = inventory_fingerprint(binding, trees);
    impl_->archive_terminal_journal();
    impl_->persist(std::make_unique<ExecutionJournal>(run_id, std::move(approval), expected));
}

PreparedExecutionOperation ExecutionJournalSession::prepare_operation(std::size_t operation) const
{
    impl_->require_active();
    if (operation >= impl_->current->progress().size()
        || impl_->current->progress()[operation].progress == OperationProgress::completed)
        throw ExecutionJournalError("only a planned or begun operation can be verified");
    return PreparedExecutionOperation(impl_->prepare(operation));
}

void ExecutionJournalSession::revalidate(const PreparedExecutionOperation& operation) const
{
    if (!operation.impl_)
        throw ExecutionJournalError("verified operation handle is empty");
    impl_->revalidate(*operation.impl_);
}

void ExecutionJournalSession::verify_operation(std::size_t operation) const
{
    (void)prepare_operation(operation);
}

void detail::ConflictStaging::preserve(ExecutionJournalSession& session, void (*flushed)() noexcept)
{
#ifdef _WIN32
    auto& owner = *session.impl_;
    owner.require_active();
    if (owner.current->approval().operations().size() != 1 || owner.current->expected_inventory()
        || owner.current->conflict()
        || owner.current->approval().operations().front().kind != ExecutionOperation::replace_file)
        throw ExecutionJournalError("no unstarted NTFS conflict-only action");
    const auto& operation = owner.current->approval().operations().front();
    const auto guards = owner.protect_conflict_directory();
    const auto roots = owner.verify_roots(owner.current->approval().binding());
    const auto& parent = guards.back();
    auto record = owner.observe_replacement_target(roots[target_index(operation)].handle);
    owner.save_conflict(record);
    Handle stage;
    const auto failed = [&](std::optional<std::uint32_t> error)
    {
        record.state = ConflictCopyState::failed;
        record.copy_error = error;
        owner.save_conflict(record);
    };
    VerifiedPath source;
    try
    {
        source = verify_live_condition(roots[1 - target_index(operation)].handle,
            operation.path, operation.source, *owner.current);
        require_single_file_link(source.object);
        require_plain_ntfs_data(source.data);
        stage = create_execution_stage(parent, fs::path(record.name), true);
    }
    catch (const std::system_error& error) { failed(static_cast<std::uint32_t>(error.code().value())); throw; }
    catch (const std::exception&) { failed({}); throw; }

    record.object = directory_identity(stage);
    record.state = ConflictCopyState::created;
    owner.save_conflict(record);
    try
    {
        require_single_file_link(stage);
        write_execution_stage(parent, source.data, stage, owner.conflict_content(), nullptr, false);
        require_plain_ntfs_data(stage);
        const auto named = open_live_object(parent, fs::path(record.name));
        if (!named || !same_live_object(named, stage))
            throw ExecutionJournalError("conflict name changed during staging");
    }
    catch (const std::system_error& error) { failed(static_cast<std::uint32_t>(error.code().value())); throw; }
    catch (const std::exception&) { failed({}); throw; }
    if (flushed)
        flushed();
    record.state = ConflictCopyState::stage_ready;
    owner.save_conflict(record);
    record.state = ConflictCopyState::secured;
    owner.save_conflict(record);
#else
    (void)session;
    (void)flushed;
    throw ExecutionJournalError("conflict preservation requires local Windows NTFS");
#endif
}

void ExecutionJournalSession::preserve_replacement_conflict()
{
    detail::ConflictStaging::preserve(*this);
}

void ExecutionJournalSession::confirm_conflict_copy(const ExecutionRecoveryAssessment& confirmed)
{
#ifdef _WIN32
    impl_->require_reconcilable(confirmed.run_id);
    const auto actual = assess_recovery();
    if (actual != confirmed || actual.disposition != RecoveryDisposition::confirm_conflict_copy)
        throw ExecutionJournalError("conflict recovery is no longer available with the approved evidence");
    const auto guards = impl_->protect_conflict_directory();
    auto record = *impl_->current->conflict();
    const auto file = impl_->verify_conflict_copy(guards.back(), record.state == ConflictCopyState::created);
    auto started = std::make_unique<ExecutionJournal>(*impl_->current);
    started->record_recovery_attempt();
    impl_->persist(std::move(started));
    if (record.state == ConflictCopyState::created)
    {
        if (!FlushFileBuffers(file.get()))
            windows_error("cannot confirm durable conflict copy data");
        record.state = ConflictCopyState::stage_ready;
        impl_->save_conflict(record);
    }
    record.state = ConflictCopyState::secured;
    record.recovered = true;
    impl_->save_conflict(record);
#else
    (void)confirmed;
    throw ExecutionJournalError("conflict recovery requires local Windows NTFS");
#endif
}

RecoveryArtifact detail::ExecutionStaging::prepare(ExecutionJournalSession& session,
    PreparedExecutionOperation& operation, StagingFault fault, bool backup)
{
    auto& owner = *session.impl_;
    owner.require_active();
#ifdef _WIN32
    if (!owner.current->expected_inventory()
        && owner.current->approval().operations().front().kind == ExecutionOperation::replace_file)
        throw ExecutionJournalError("conflict-only runs cannot stage inside a sync root");
#endif

    if (!operation.impl_ || operation.impl_->session.lock() != owner.token || operation.impl_->run != owner.current->run_id())
        throw ExecutionJournalError("prepared staging belongs to a different session or run");
    auto& pinned = *operation.impl_;
    const auto& approved = owner.current->approval().operations()[pinned.index];
    const bool directory = approved.kind == ExecutionOperation::create_directory;
    if (!installs_object(approved.kind) || (!directory && !pinned.source.data)
        || (backup && (approved.kind != ExecutionOperation::replace_file || !pinned.destination.data)))
        throw ExecutionJournalError("invalid execution staging request");
    const auto& input = backup ? pinned.destination.data : pinned.source.data;
    const auto expected = std::get<ExpectedPresent>(
        backup ? approved.destination.observation : approved.source.observation).content;
    const bool replacing = approved.kind == ExecutionOperation::replace_file;
    if (replacing)
    {
        require_replaceable_file(pinned.destination.object);
#ifdef _WIN32
        require_plain_ntfs_data(pinned.source.object);
#endif
    }
    auto relative_path = approved.path;
    relative_path.back() = name(pinned.run, pinned.index);
    if (backup)
        relative_path.back().replace(0, std::u8string_view(u8".synctoy-stage-").size(), u8".synctoy-backup-");
    const fs::path filename(relative_path.back());
    const auto& parent = pinned.destination.parent(pinned.roots[pinned.target].handle);

    auto reserved = std::make_unique<ExecutionJournal>(*owner.current);
    reserved->reserve_staging(pinned.index, relative_path, directory_identity(parent), owner.target_namespace(pinned), backup);
    try
    {
        session.revalidate(operation);
    }
    catch (const ExecutionNameCollision&)
    {
        reserved->finish_staging(pinned.index, false, true, backup);
        owner.persist(std::move(reserved));
        owner.recovery = true;
        throw;
    }
    owner.persist(std::move(reserved));
    const auto fail = [&](bool collision)
    {
        if (!owner.poisoned)
        {
            auto failed = std::make_unique<ExecutionJournal>(*owner.current);
            failed->finish_staging(pinned.index, false, collision, backup);
            owner.persist(std::move(failed));
        }
        owner.recovery = true;
    };
    try
    {
        staging_checkpoint(fault, backup ? StagingCheckpoint::backup_reserved : StagingCheckpoint::reserved);
        Handle backup_file;
        auto& output = backup ? backup_file : pinned.staged;
        output = directory ? open_directory_stage(parent, filename, true)
                           : create_execution_stage(parent, filename, replacing && !backup);
        if (directory)
            staging_checkpoint(fault, StagingCheckpoint::directory_made);
        require_root_volume(pinned.roots[pinned.target].handle, output);
        const auto identity = directory_identity(output);
        auto created = std::make_unique<ExecutionJournal>(*owner.current);
        created->record_staging_object(pinned.index, identity, backup);
        owner.persist(std::move(created));
        staging_checkpoint(fault, backup ? StagingCheckpoint::backup_created : StagingCheckpoint::created);

        if (directory)
        {
            verify_empty_directory(parent, filename, output);
            sync_execution_directory(output);
            sync_execution_directory(parent);
        }
        else
            write_execution_stage(parent, input, output, *expected, fault, backup);
        const auto observed = open_live_object(parent, filename);
        if (!observed || live_type(observed) != (directory ? EntryType::directory : EntryType::regular_file)
            || !same_live_object(observed, output))
            throw ExecutionJournalError("artifact name changed during preparation");
        session.revalidate(operation);
        auto ready = std::make_unique<ExecutionJournal>(*owner.current);
        ready->finish_staging(pinned.index, true, false, backup);
        owner.persist(std::move(ready));
        return {std::move(relative_path), identity};
    }
    catch (const ExecutionNameCollision&)
    {
        fail(true);
        throw;
    }
    catch (...)
    {
        fail(false);
        throw;
    }
}

ObjectIdentity detail::ExecutionStaging::install(ExecutionJournalSession& session,
    PreparedExecutionOperation& operation, InstallationFault fault)
{
    auto& owner = *session.impl_;
    owner.require_active();
    if (!operation.impl_ || operation.impl_->session.lock() != owner.token || operation.impl_->run != owner.current->run_id())
        throw ExecutionJournalError("prepared installation belongs to a different session or run");

    auto& pinned = *operation.impl_;
    const auto index = pinned.index;
    const auto& approved = owner.current->approval().operations()[index];
    if (!installs_object(approved.kind))
        throw ExecutionJournalError("unsupported installation operation");
    const bool replace = approved.kind == ExecutionOperation::replace_file;
#ifdef _WIN32
    if (replace)
        throw ExecutionJournalError("NTFS replacement is blocked; use conflict preservation without preparing the target");
#endif
    const auto guards = owner.protect_namespace(pinned);
    if (!pinned.staged)
        (void)prepare(session, operation);
    if (replace && !owner.current->progress()[index].backup)
        (void)prepare(session, operation, nullptr, true);

    const auto& record = owner.current->progress()[index];
    if (!record.staging || record.staging->progress != StagingProgress::ready || !record.staging->object)
        throw ExecutionJournalError("installation requires a ready staging file");
    std::optional<RecoveryArtifact> saved;
    if (replace)
    {
        owner.verify_backup(pinned);
        saved = RecoveryArtifact{record.backup->path, *record.backup->object};
    }
    auto intent = std::make_unique<ExecutionJournal>(*owner.current);
    intent->begin(index, {RecoveryArtifact{record.staging->path, *record.staging->object}, saved});
    intent->start_installation(index, owner.target_namespace(pinned));
    owner.persist(std::move(intent));
    return owner.perform_installation(pinned, fault);
}

ObjectIdentity ExecutionJournalSession::install_new_file(PreparedExecutionOperation& operation)
{
    impl_->require_active();
    if (!operation.impl_ || operation.impl_->session.lock() != impl_->token || operation.impl_->run != impl_->current->run_id()
        || impl_->current->approval().operations()[operation.impl_->index].kind != ExecutionOperation::create_file)
        throw ExecutionJournalError("operation is not an approved file creation");
    return detail::ExecutionStaging::install(*this, operation);
}

ObjectIdentity ExecutionJournalSession::replace_file(PreparedExecutionOperation& operation)
{
    impl_->require_active();
    if (!operation.impl_ || operation.impl_->session.lock() != impl_->token || operation.impl_->run != impl_->current->run_id()
        || impl_->current->approval().operations()[operation.impl_->index].kind != ExecutionOperation::replace_file)
        throw ExecutionJournalError("operation is not an approved file replacement");
    return detail::ExecutionStaging::install(*this, operation);
}

ObjectIdentity ExecutionJournalSession::create_directory(PreparedExecutionOperation& operation)
{
    impl_->require_active();
    if (!operation.impl_ || operation.impl_->session.lock() != impl_->token || operation.impl_->run != impl_->current->run_id()
        || impl_->current->approval().operations()[operation.impl_->index].kind != ExecutionOperation::create_directory)
        throw ExecutionJournalError("operation is not an approved directory creation");
    return detail::ExecutionStaging::install(*this, operation);
}

StagingObservation ExecutionJournalSession::inspect_staging(ExecutionRunId run_id, std::size_t operation) const
{
    const auto* journal = impl_->current.get();
    if (!journal || journal->run_id() != run_id || journal->approval().binding().store != impl_->identity
        || operation >= journal->progress().size() || !journal->progress()[operation].staging)
        throw ExecutionJournalError("no staging reservation for the requested run and operation");
    const auto& approved = journal->approval().operations()[operation];
    const auto& stage = *journal->progress()[operation].staging;
    const auto roots = impl_->verify_roots(journal->approval().binding());
    const auto& root = roots[target_index(approved)].handle;
    std::vector<Handle> directories;
    const auto& parent = open_live_parent(root, stage.path, directories);
    if (directory_identity(parent) != stage.parent)
        throw ExecutionJournalError("recorded staging parent was exchanged");
    const fs::path name(stage.path.back());
    const auto object = open_live_object(parent, name);
    if (!object)
        return StagingObservation::missing;
    if (!stage.object)
        return StagingObservation::unowned;
    if (directory_identity(object) != *stage.object)
        return StagingObservation::exchanged;
    if (stage.progress != StagingProgress::ready)
        return StagingObservation::incomplete;
    auto expected = std::get<ExpectedPresent>(approved.source.observation);
    expected.identity = *stage.object;
    (void)inspect_live(root, parent, name, object, &expected);
    if (expected.type == EntryType::directory)
        verify_empty_directory(parent, name, object);
    return StagingObservation::verified;
}

ObjectIdentity ExecutionJournalSession::recover_new_file(ExecutionRunId run_id, std::size_t operation)
{
    impl_->require_reconcilable(run_id);
    if (operation >= impl_->current->progress().size()
        || impl_->current->approval().operations()[operation].kind != ExecutionOperation::create_file)
        throw ExecutionJournalError("operation is not an approved file creation");
    return recover_creation(run_id, operation, std::nullopt);
}

ObjectIdentity ExecutionJournalSession::recover_creation(ExecutionRunId run_id, std::size_t operation,
    std::optional<RecoveryOperationState> expected)
{
    impl_->require_reconcilable(run_id);
    require_executable_approval(impl_->current->approval());
    const auto& journal = *impl_->current;
    if (journal.state() != ExecutionRunState::active || operation >= journal.progress().size())
        throw ExecutionJournalError("no open installation for this run");
    const auto& progress = journal.progress()[operation];
    if (!progress.staging || progress.staging->progress != StagingProgress::ready || !progress.staging->object
        || (!progress.installation && (progress.progress != OperationProgress::planned || !progress.staging->target_namespace)))
        throw ExecutionJournalError("installation recovery requires verified staging and a recorded namespace");

    const auto approved = journal.approval().operations()[operation];
    const bool directory = approved.kind == ExecutionOperation::create_directory;
    if (!directory && approved.kind != ExecutionOperation::create_file)
        throw ExecutionJournalError("operation is not an approved creation");
    const auto type = directory ? EntryType::directory : EntryType::regular_file;
    const auto binding = journal.approval().binding();
    const auto stage = *progress.staging;
    const auto actual = load_current_generation(impl_->store, binding.pair);
    if (actual != binding.previous_generation)
        throw ExecutionGenerationConflict(actual);

    if (progress.progress == OperationProgress::completed)
    {
        // The whole plan reached a durable result, but CURRENT was never
        // attempted. Reopen the result under the same inventory gate.
        const auto installed = impl_->check_installed(operation);
        const auto guards = impl_->protect_namespace(*installed);
        (void)impl_->verified_result();
        const auto confirmed = impl_->check_installed(operation);
        impl_->sync_installed(*confirmed);
        impl_->record_installation(operation, InstallationEvent::recovery_validated);
        return *stage.object;
    }

    if (!progress.installation)
    {
        // A ready stage can survive a crash before any installation intent.
        // In that case only a fresh no-replace attempt is eligible.
        auto retry = impl_->prepare(operation);
        const auto& parent = retry->destination.parent(retry->roots[retry->target].handle);
        const fs::path name(stage.path.back());
        const auto staged = open_live_object(parent, name);
        if (!staged || live_type(staged) != type || directory_identity(staged) != *stage.object
            || impl_->target_namespace(*retry) != stage.target_namespace)
            throw ExecutionJournalError("ready stage or its recorded namespace changed before installation");
        retry->staged = directory ? open_directory_stage(parent, name, false) : open_live_data(parent, name, staged);
        if (!same_live_object(retry->staged, staged))
            throw ExecutionJournalError("stage changed while opening it for recovery");

        auto intent = std::make_unique<ExecutionJournal>(journal);
        intent->begin(operation, {RecoveryArtifact{stage.path, *stage.object}, {}});
        intent->start_installation(operation, *stage.target_namespace);
        intent->record_installation(operation, InstallationEvent::recovery_started);
        intent->record_installation(operation, InstallationEvent::recovery_retry);
        impl_->persist(std::move(intent));
        return impl_->perform_installation(*retry, nullptr);
    }

    const auto target_namespace = progress.installation->target_namespace;
    const bool could_be_installed = may_have_installed(*progress.installation);
    impl_->record_installation(operation, InstallationEvent::recovery_started);

    std::unique_ptr<PreparedExecutionOperation::Impl> retry;
    try
    {
        const auto roots = impl_->verify_roots(binding);
        const auto& root = roots[target_index(approved)].handle;
        std::vector<Handle> directories;
        const auto& parent = open_live_parent(root, approved.path, directories);
        if (directory_identity(parent) != stage.parent)
            throw ExecutionJournalError("recorded installation parent was exchanged");
        const auto staged = open_live_object(parent, fs::path(stage.path.back()));
        const auto installed = open_live_object(parent, fs::path(approved.path.back()));
        if (expected && ((installed && *expected != RecoveryOperationState::installed)
            || (!installed && *expected != RecoveryOperationState::staged && *expected != RecoveryOperationState::creation_intent)))
            throw ExecutionJournalError("installation state changed after confirmation");
        if (installed && directory_identity(installed) != *stage.object)
            throw ExecutionNameCollision("recovery found a different object at the approved destination");
        if (installed && !staged)
        {
            if (!could_be_installed)
                throw ExecutionJournalError("journal records no possible installation of this destination");
            auto checked = impl_->check_installed(operation);
            const auto guards = impl_->protect_namespace(*checked);
            impl_->record_installation(operation, InstallationEvent::recovery_confirm);
            checked = impl_->check_installed(operation);
            impl_->sync_installed(*checked);
            (void)impl_->check_installed(operation);
        }
        else
        {
            if (installed || !staged || live_type(staged) != type
                || directory_identity(staged) != *stage.object)
                throw ExecutionJournalError("recovery cannot identify an exclusive staging survivor");
            retry = impl_->prepare(operation);
            if (impl_->target_namespace(*retry) != target_namespace)
                throw ExecutionJournalError("installation ancestry differs from the journal");
            const fs::path name(stage.path.back());
            retry->staged = directory ? open_directory_stage(parent, name, false) : open_live_data(parent, name, staged);
            if (!same_live_object(retry->staged, staged))
                throw ExecutionJournalError("stage changed while opening it for recovery");
            if (!same_live_object(parent, retry->destination.parent(retry->roots[retry->target].handle)))
                throw ExecutionJournalError("installation parent changed during recovery");
            impl_->record_installation(operation, InstallationEvent::recovery_retry);
        }
    }
    catch (const ExecutionNameCollision&)
    {
        if (!impl_->poisoned)
            impl_->record_installation(operation, InstallationEvent::collision);
        throw;
    }
    catch (...)
    {
        if (!impl_->poisoned)
            impl_->record_installation(operation, InstallationEvent::recovery_blocked);
        throw;
    }

    if (retry)
        return impl_->perform_installation(*retry, nullptr);
    return impl_->finish_installation(operation);
}

ObjectIdentity ExecutionJournalSession::recover_replacement(ExecutionRunId run_id, std::size_t index,
    RecoveryOperationState expected)
{
#ifdef _WIN32
    throw ExecutionJournalError("legacy NTFS replacement cannot be replayed");
#endif

    impl_->require_reconcilable(run_id);
    require_executable_approval(impl_->current->approval());
    const auto record = impl_->current->progress()[index];
    const auto& approved = impl_->current->approval().operations()[index];
    if (approved.kind != ExecutionOperation::replace_file || !record.staging
        || record.staging->progress != StagingProgress::ready || !record.staging->object)
        throw ExecutionJournalError("replacement recovery requires verified staging");

    if (expected == RecoveryOperationState::installed)
    {
        if (!record.installation || !may_have_installed(*record.installation))
            throw ExecutionJournalError("the journal has no possible replacement to confirm");
        const auto checked = impl_->check_installed(index);
        const auto guards = impl_->protect_namespace(*checked);
        impl_->record_installation(index, InstallationEvent::recovery_started);
        impl_->record_installation(index, InstallationEvent::recovery_confirm);
        const auto& parent = checked->destination.parent(checked->roots[checked->target].handle);
        flush_installation(parent, checked->destination.data);
        (void)impl_->check_installed(index);
        return impl_->finish_installation(index);
    }
    if (expected != RecoveryOperationState::staged)
        throw ExecutionJournalError("replacement state changed after confirmation");

    auto pinned = impl_->prepare(index);
    const auto guards = impl_->protect_namespace(*pinned);
    const auto& original = std::get<ExpectedPresent>(approved.source.observation);
    if (impl_->target_namespace(*pinned) != record.staging->target_namespace)
        throw ExecutionJournalError("replacement staging namespace has changed");
    impl_->verify_artifact(*pinned, *record.staging,
        ExpectedPresent{*record.staging->object, EntryType::regular_file, original.content});
    const auto& parent = pinned->destination.parent(pinned->roots[pinned->target].handle);
    const fs::path filename(record.staging->path.back());
    const auto staged = open_live_object(parent, filename);
    if (!staged || directory_identity(staged) != *record.staging->object)
        throw ExecutionJournalError("verified replacement stage changed");
#ifdef _WIN32
    DWORD error;
    pinned->staged = open_windows_relative(parent, filename, GENERIC_READ | DELETE,
        FILE_SHARE_READ, nt_open_existing, error);
    if (!pinned->staged)
        windows_error("cannot protect the recovered staging file from competing access", error);
    check_handle(pinned->staged, false);
    if (!same_live_object(pinned->staged, staged))
        throw ExecutionJournalError("replacement stage changed while acquiring the rename handle");
#else
    pinned->staged = open_live_data(parent, filename, staged);
#endif

    if (record.installation)
    {
        impl_->verify_backup(*pinned);
        impl_->record_installation(index, InstallationEvent::recovery_started);
        impl_->record_installation(index, InstallationEvent::recovery_retry);
        return impl_->perform_installation(*pinned, nullptr);
    }

    auto operation = PreparedExecutionOperation(std::move(pinned));
    return replace_file(operation);
}

#ifdef _WIN32
namespace
{

thread_local detail::DirectoryRemovalFault directory_removal_fault{};

struct ScopedDirectoryRemovalFault
{
    detail::DirectoryRemovalFault previous;
    explicit ScopedDirectoryRemovalFault(detail::DirectoryRemovalFault fault)
        : previous(std::exchange(directory_removal_fault, fault)) {}
    ~ScopedDirectoryRemovalFault() { directory_removal_fault = previous; }
};

void removal_checkpoint(detail::DirectoryRemovalCheckpoint checkpoint)
{
    if (directory_removal_fault)
        directory_removal_fault(checkpoint);
}

void verify_no_directory_streams(const Handle& directory)
{
    using QueryInformation = NTSTATUS (NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
    static const auto query = nt_function<QueryInformation>("NtQueryInformationFile");
    alignas(FILE_STREAM_INFO) std::array<std::byte, 4096> buffer{};
    IO_STATUS_BLOCK result{};
    constexpr ULONG stream_information = 22; // FileStreamInformation
    const auto status = query(directory.get(), &result, buffer.data(), static_cast<ULONG>(buffer.size()), stream_information);
    constexpr ULONG end_of_file = 0xc0000011; // No streams on a directory.
    if (static_cast<ULONG>(status) == end_of_file)
        return;
    if (status != 0)
        windows_error("cannot verify that the directory has no data streams", status_converter()(status));
    if (result.Information > buffer.size())
        throw ExecutionJournalError("invalid NTFS directory stream information");
    constexpr auto header_bytes = offsetof(FILE_STREAM_INFO, StreamName);
    auto records = std::span(buffer).first(result.Information);
    while (!records.empty())
    {
        if (records.size() < header_bytes)
            throw ExecutionJournalError("truncated NTFS directory stream information");
        const auto read_field = [&](auto& value, std::size_t offset)
        {
            std::memcpy(&value, records.data() + offset, sizeof(value));
        };
        DWORD next{}, length{};
        LARGE_INTEGER size{};
        read_field(next, offsetof(FILE_STREAM_INFO, NextEntryOffset));
        read_field(length, offsetof(FILE_STREAM_INFO, StreamNameLength));
        read_field(size, offsetof(FILE_STREAM_INFO, StreamSize));
        if (length > records.size() - header_bytes || length % sizeof(wchar_t)
            || (next && (next < header_bytes + length || next >= records.size())))
            throw ExecutionJournalError("invalid NTFS directory stream name");
        const auto stream_is = [&](std::wstring_view name)
        {
            const auto bytes = name.size() * sizeof(wchar_t);
            return length == bytes && std::memcmp(records.data() + header_bytes, name.data(), bytes) == 0;
        };
        // A filesystem may expose its ordinary directory index in the listing.
        // An index is metadata, whereas a named $DATA stream contains user data.
        if (!stream_is(L"::$INDEX_ALLOCATION") && !stream_is(L":$I30:$INDEX_ALLOCATION")
            && !(size.QuadPart == 0 && stream_is(L"::$DATA")))
            throw ExecutionJournalError("directory with a data stream is outside the empty directory removal contract");
        if (!next)
            break;
        records = records.subspan(next);
    }
}

} // namespace

void ExecutionJournalSession::Impl::perform_directory_removal(PreparedExecutionOperation::Impl& pinned, bool resuming)
{
    require_active();
    if (pinned.session.lock() != token || pinned.run != current->run_id()
        || current->approval().operations()[pinned.index].kind != ExecutionOperation::remove_empty_directory)
        throw ExecutionJournalError("operation is not an approved empty directory removal");

    const auto index = pinned.index;
    const auto& operation = current->approval().operations()[index];
    const fs::path name(operation.path.back());
    const auto expected = std::get<ExpectedPresent>(operation.destination.observation).identity;
    const auto& root = pinned.roots[pinned.target].handle;
    const auto& parent = pinned.destination.parent(root);
    const auto guards = protect_namespace(pinned);
    revalidate(pinned);

    DWORD error;
    constexpr ULONG directory_file = 0x01; // FILE_DIRECTORY_FILE
    auto exact = open_windows_relative(parent, name, DELETE | FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        0, nt_open_existing, error, nullptr, directory_file);
    if (!exact)
        windows_error("cannot obtain exclusive delete access to the approved directory", error);
    check_handle(exact, true);
    require_root_volume(root, exact);
    if (directory_identity(exact) != expected || !same_live_object(pinned.destination.object, exact))
        throw ExecutionJournalError("directory changed while obtaining its delete handle");
    const auto ancestry = target_namespace(pinned);
    const auto& progress = current->progress()[index];
    if (resuming)
    {
        if (!progress.removal || progress.removal->progress != DirectoryRemovalProgress::intent
            || progress.removal->object != expected || progress.removal->target_namespace != ancestry)
            throw ExecutionJournalError("directory removal intent does not match the live object and parent chain");
    }
    else
    {
        if (progress.progress != OperationProgress::planned)
            throw ExecutionJournalError("directory removal has already begun");
        if (!live_children(exact).empty())
            throw ExecutionJournalError("approved directory is no longer empty");
        verify_no_directory_streams(exact);
        auto intent = std::make_unique<ExecutionJournal>(*current);
        intent->begin(index, {});
        intent->start_directory_removal(index, expected, ancestry);
        persist(std::move(intent));
    }

    try
    {
        revalidate(pinned);
        if (!live_children(exact).empty())
            throw ExecutionJournalError("approved directory is no longer empty");
        verify_no_directory_streams(exact);
        // Keep only the identity-bound delete handle for the disposition and close.
        // NTFS must itself reject setting delete disposition on a nonempty directory.
        pinned.destination.object = Handle{};
        removal_checkpoint(detail::DirectoryRemovalCheckpoint::before_delete);
        check_handle(exact, true);
        verify_no_directory_streams(exact);
        FILE_DISPOSITION_INFO disposition{};
        disposition.DeleteFile = TRUE;
        if (!SetFileInformationByHandle(exact.get(), FileDispositionInfo, &disposition, sizeof(disposition)))
            windows_error("NTFS refused removal of the approved empty directory");
        exact = Handle{};
        if (open_live_object(parent, name))
            throw ExecutionJournalError("removed directory name is occupied again");
        removal_checkpoint(detail::DirectoryRemovalCheckpoint::namespace_absent);

        auto removed = std::make_unique<ExecutionJournal>(*current);
        removed->record_directory_removal(index, DirectoryRemovalProgress::removed);
        removed->complete(index, std::nullopt);
        persist(std::move(removed));
        removal_checkpoint(detail::DirectoryRemovalCheckpoint::receipt);
    }
    catch (...)
    {
        if (!poisoned)
        {
            auto uncertain = std::make_unique<ExecutionJournal>(*current);
            uncertain->record_directory_removal(index, DirectoryRemovalProgress::uncertain);
            persist(std::move(uncertain));
        }
        recovery = true;
        throw;
    }
}

void detail::remove_directory_for_test(ExecutionJournalSession& session, PreparedExecutionOperation& operation,
    DirectoryRemovalFault fault)
{
    const ScopedDirectoryRemovalFault scoped(fault);
    session.remove_empty_directory(operation);
}

PublishResult detail::resume_directory_removal_for_test(ExecutionJournalSession& session,
    const ExecutionRecoveryAssessment& assessment, DirectoryRemovalFault fault)
{
    const ScopedDirectoryRemovalFault scoped(fault);
    return session.resume_recovery(assessment);
}
#endif

void ExecutionJournalSession::remove_empty_directory(PreparedExecutionOperation& operation)
{
#ifdef _WIN32
    if (!operation.impl_)
        throw ExecutionJournalError("verified operation handle is empty");
    impl_->perform_directory_removal(*operation.impl_, false);
#else
    (void)operation;
    throw ExecutionJournalError("directory removal requires an identity-bound NTFS delete operation");
#endif
}

void ExecutionJournalSession::begin(std::size_t operation, RecoveryInfo recovery)
{
    impl_->require_active();
    if (operation < impl_->current->progress().size()
        && impl_->current->approval().operations()[operation].kind == ExecutionOperation::remove_empty_directory)
        throw ExecutionJournalError("directory removal requires the exclusive removal workflow");
    if (operation < impl_->current->progress().size()
        && impl_->current->approval().operations()[operation].kind == ExecutionOperation::create_directory)
        throw ExecutionJournalError("directory creation must use exclusive staging");
    auto next = std::make_unique<ExecutionJournal>(*impl_->current);
    next->begin(operation, std::move(recovery));
    (void)impl_->prepare(operation);
    impl_->persist(std::move(next));
}

void ExecutionJournalSession::complete(std::size_t operation, std::optional<ObjectIdentity> result)
{
    impl_->require_active();
    if (operation < impl_->current->progress().size()
        && impl_->current->approval().operations()[operation].kind == ExecutionOperation::remove_empty_directory)
        throw ExecutionJournalError("directory removal requires the exclusive removal workflow");
    if (operation < impl_->current->progress().size()
        && impl_->current->approval().operations()[operation].kind == ExecutionOperation::create_directory)
        throw ExecutionJournalError("directory creation requires the verified installation receipt");
    auto next = std::make_unique<ExecutionJournal>(*impl_->current);
    next->complete(operation, result);
    (void)impl_->prepare(operation, &next->progress()[operation]);
    impl_->persist(std::move(next));
}

PairSnapshot ExecutionJournalSession::verify_result() const
{
    impl_->require_active();
    return impl_->verified_result();
}

PublishResult ExecutionJournalSession::publish(const PairSnapshot& snapshot)
{
    impl_->require_active();
    const auto& binding = impl_->current->approval().binding();
    if (snapshot.pair != binding.pair)
        throw ExecutionJournalError("publication does not match the execution approval pair");
    const auto previous = binding.previous_generation;
    validate_generation_sequence(snapshot.generation, previous);
    const auto bytes = serialize_snapshot(snapshot);
    if (snapshot != impl_->verified_result())
        throw ExecutionJournalError("publication candidate differs from the verified full inventories");

    auto pending = std::make_unique<ExecutionJournal>(*impl_->current);
    pending->prepare_publication(detail::execution_sha256(bytes));
    impl_->persist(std::move(pending));

    PublishResult result;
    try
    {
        const auto actual = load_current_generation(impl_->store, snapshot.pair);
        if (actual != previous)
            result = GenerationConflict{actual};
        else
        {
#ifdef _WIN32
            result = publish_windows_locked(impl_->store, snapshot, bytes);
#else
            result = publish_linux(impl_->store, snapshot, bytes, execution_publish_fault);
#endif
        }
    }
    catch (...)
    {
        impl_->record_failure(false);
        throw;
    }

    if (std::holds_alternative<Published>(result))
    {
        auto committed = std::make_unique<ExecutionJournal>(*impl_->current);
        committed->commit_publication();
        impl_->persist(std::move(committed));
    }
    else
        impl_->record_failure(std::holds_alternative<PublicationUncertain>(result));
    return result;
}

#ifdef __linux__
PublishResult detail::publish_execution_snapshot(ExecutionJournalSession& session, const PairSnapshot& snapshot,
    PublishFault fault)
{
    struct Restore
    {
        PublishFault previous;
        ~Restore() { execution_publish_fault = previous; }
    } restore{std::exchange(execution_publish_fault, fault)};
    return session.publish(snapshot);
}
#endif

ExecutionRecoveryAssessment ExecutionJournalSession::assess_recovery() const
{
    const auto* journal = impl_->current.get();
    if (!journal || journal->terminal())
        throw ExecutionJournalError("no unfinished execution journal to assess");
    impl_->require_reconcilable(journal->run_id());
    const auto& binding = journal->approval().binding();
    const auto operations = journal->approval().operations();
    const auto progress = journal->progress();
    ExecutionRecoveryAssessment assessment;
    assessment.run_id = journal->run_id();
    assessment.attempts = journal->recovery_attempts();
    for (const auto& record : progress)
    {
        if (record.progress == OperationProgress::completed)
            assessment.operations.push_back({RecoveryOperationState::completed, "recorded completion, not yet verified"});
        else if (record.progress == OperationProgress::planned && !record.staging)
            assessment.operations.push_back({RecoveryOperationState::unstarted, "no recorded staging or installation"});
        else
            assessment.operations.push_back({RecoveryOperationState::uncertain, "unfinished staging or installation"});
    }

    try
    {
        const auto on_disk = read_execution_journal(impl_->coordinator);
        if (!on_disk || *on_disk != *journal)
            throw ExecutionJournalError("execution journal changed on disk");
        const auto snapshot = load_current_snapshot(impl_->store, binding.pair);
        assessment.current_generation = snapshot ? std::optional{snapshot->generation} : std::nullopt;
        assessment.current_read = true;
        require_executable_approval(journal->approval());
#ifdef _WIN32
        if (const auto& conflict = journal->conflict())
        {
            auto& report = assessment.operations.front();
            report = {RecoveryOperationState::conflict_copy, std::string(conflict_reason_name(conflict->reason))};
            if (assessment.current_generation != binding.previous_generation || !snapshot || !binding.previous_snapshot_digest
                || detail::execution_sha256(serialize_snapshot(*snapshot)) != *binding.previous_snapshot_digest)
                throw ExecutionJournalError("conflict recovery cannot confirm the approved snapshot baseline");
            if (conflict->state == ConflictCopyState::failed)
                throw ExecutionJournalError("conflict copy failed; keep all evidence for manual inspection");
            const auto guards = impl_->protect_conflict_directory();
            (void)impl_->verify_conflict_copy(guards.back(), false);
            if (conflict->state == ConflictCopyState::secured)
                assessment.reason = "verified conflict copy is secured; manual resolution is required";
            else
                assessment.disposition = RecoveryDisposition::confirm_conflict_copy;
            return assessment;
        }
        for (std::size_t i = 0; i < operations.size(); ++i)
            if (operations[i].kind == ExecutionOperation::replace_file
                && progress[i].progress != OperationProgress::completed)
                throw ExecutionJournalError("unfinished NTFS replacement cannot be replayed; inspect and preserve existing artifacts");
#endif


        const auto state = journal->state();
        const bool active = state == ExecutionRunState::active;
        if (!binding.approved_inventory || !journal->expected_inventory()
            || binding.previous_generation == std::numeric_limits<std::uint64_t>::max())
            throw ExecutionJournalError("recovery requires complete approval for executable operations");

        const auto next = binding.previous_generation.value_or(0) + 1;
        const auto roots = impl_->verify_roots(binding);
        auto observed = capture_inventories(roots);
        if (observed != capture_inventories(impl_->verify_roots(binding)))
            throw ExecutionJournalError("the inventories changed during recovery inspection");

        if (active && std::ranges::all_of(progress, [](const auto& record)
            { return record.progress == OperationProgress::planned && !record.staging; })
            && inventory_fingerprint(binding, observed) != binding.approved_inventory)
            throw ExecutionJournalError("the untouched run no longer matches the original inventories");

        bool blocked = false;
        for (std::size_t index = 0; index < operations.size(); ++index)
        {
            const auto& operation = operations[index];
            const auto& record = progress[index];
            auto& report = assessment.operations[index];
            auto& target = observed[target_index(operation)];
            const auto found = target.find(operation.path);
            if (operation.kind == ExecutionOperation::remove_empty_directory)
            {
                try
                {
                    if (record.progress == OperationProgress::completed)
                    {
                        if (found != target.end())
                            throw ExecutionJournalError("a recorded removal name is occupied again");
                        impl_->verify_completed_removal(index);
                        report = {RecoveryOperationState::removed, "durable removal receipt matches the approved identity and the name is absent"};
                    }
                    else
                    {
                        if (found == target.end())
                            throw ExecutionJournalError("directory is absent without a verified removal receipt");
                        if (record.progress == OperationProgress::begun
                            && (!record.removal || record.removal->progress != DirectoryRemovalProgress::intent))
                            throw ExecutionJournalError("directory removal has an uncertain or missing deletion intent");
                        const auto checked = impl_->prepare(index);
                        const auto guards = impl_->protect_namespace(*checked);
                        const auto& parent = checked->destination.parent(checked->roots[checked->target].handle);
                        verify_empty_directory(parent, fs::path(operation.path.back()), checked->destination.object);
                        if (record.removal && (record.removal->object != found->second.observed.identity
                            || record.removal->target_namespace != impl_->target_namespace(*checked)))
                            throw ExecutionJournalError("directory or parent no longer matches the recorded removal intent");
#ifdef _WIN32
                        verify_no_directory_streams(checked->destination.object);
#endif
                        report = record.removal
                            ? RecoveryOperationAssessment{RecoveryOperationState::removal_intent, "delete intent recorded; the approved empty directory is still present"}
                            : RecoveryOperationAssessment{RecoveryOperationState::unstarted, "approved empty directory is still present"};
                        target.erase(found);
                    }
                    mask_destination_parent_time(target, operation.path);
                }
                catch (const std::exception& error)
                {
                    report = {RecoveryOperationState::uncertain, error.what()};
                    blocked = true;
                }
                continue;
            }
            const auto& source = std::get<ExpectedPresent>(operation.source.observation);
            const auto* previous = std::get_if<ExpectedPresent>(&operation.destination.observation);
            const bool still_original = previous && found != target.end() && found->second.observed == *previous;
            try
            {
                const bool parent_pending = std::ranges::any_of(operation.destination_ancestry,
                    [&](const ApprovedParent& parent)
                    {
                        const auto* dependency = std::get_if<CreatedParent>(&parent);
                        return dependency && progress[dependency->operation_index].progress != OperationProgress::completed;
                    });
                if (parent_pending)
                {
                    if (found != target.end() || record.progress != OperationProgress::planned || record.staging)
                        throw ExecutionJournalError("dependent operation has objects or progress before its parent was confirmed");
                    RelativePath prefix;
                    for (std::size_t depth = 0; depth < operation.destination_ancestry.size(); ++depth)
                    {
                        prefix.push_back(operation.path[depth]);
                        const auto& parent = operation.destination_ancestry[depth];
                        if (const auto* dependency = std::get_if<CreatedParent>(&parent))
                        {
                            if (assessment.operations[dependency->operation_index].state == RecoveryOperationState::uncertain)
                                throw ExecutionJournalError("a planned parent cannot be verified");
                        }
                        else
                        {
                            const auto ancestor = target.find(prefix);
                            if (ancestor == target.end() || ancestor->second.observed.type != EntryType::directory
                                || ancestor->second.observed.identity != std::get<ObjectIdentity>(parent))
                                throw ExecutionJournalError("approved destination ancestor identity changed");
                        }
                    }
                    const auto from = 1u - target_index(operation);
                    (void)verify_live_condition(roots[from].handle, operation.path, operation.source, *journal);
                    report = {RecoveryOperationState::unstarted, "waiting for verified creation of an approved parent"};
                    target.emplace(operation.path, InventoryEvidence{ExpectedPresent{{}, source.type, source.content}, std::nullopt});
                    mask_destination_parent_time(target, operation.path);
                    continue;
                }
                if (found != target.end() && !still_original)
                {
                    if (!record.installation || !record.staging || !record.staging->object
                        || !may_have_installed(*record.installation)
                        || found->second.observed != ExpectedPresent{*record.staging->object, source.type, source.content}
                        || (record.progress == OperationProgress::completed && found->second.observed.identity != record.result))
                        throw ExecutionJournalError("destination cannot be identified as the recorded installation");
                    const auto checked = impl_->check_installed(index);
                    const auto guards = impl_->protect_namespace(*checked);
                    if (previous)
                    {
                        impl_->verify_backup(*checked, &target);
                        impl_->verify_displaced(*checked, &target);
                    }
                    const bool completed = record.progress == OperationProgress::completed;
                    std::string proof = source.type == EntryType::directory ? "installed directory identity verified"
                                                                          : "installed identity and content verified";
                    if (!completed)
                        proof += "; completion not recorded";
                    report = {completed ? RecoveryOperationState::completed : RecoveryOperationState::installed, std::move(proof)};
                    found->second.observed.identity = {};
                    found->second.modified.reset();
                }
                else
                {
                    if (record.progress == OperationProgress::completed || (previous && !still_original))
                        throw ExecutionJournalError("recorded destination is missing or has reverted unexpectedly");
                    const auto checked = impl_->prepare(index);
                    const auto guards = impl_->protect_namespace(*checked);
                    if (previous)
                    {
                        require_replaceable_file(checked->destination.object);
                        if (record.backup)
                            impl_->verify_backup(*checked, &target);
                    }
                    if (record.staging)
                    {
                        const auto& stage = *record.staging;
                        const auto ancestry = record.installation
                            ? std::optional{record.installation->target_namespace} : stage.target_namespace;
                        if (stage.progress != StagingProgress::ready || !stage.object || !ancestry
                            || (!record.installation && record.progress != OperationProgress::planned))
                            throw ExecutionJournalError("staging has no durable ready record; artifact will be preserved");

                        const auto stage_entry = target.find(stage.path);
                        if (impl_->target_namespace(*checked) != *ancestry || stage_entry == target.end()
                            || stage_entry->second.observed != ExpectedPresent{*stage.object, source.type, source.content}
                            || inspect_staging(journal->run_id(), index) != StagingObservation::verified)
                            throw ExecutionJournalError("recorded staging object, content or parent has changed");
                        const auto& parent = checked->destination.parent(checked->roots[checked->target].handle);
                        const auto object = open_live_object(parent, fs::path(stage.path.back()));
                        if (!object || directory_identity(object) != *stage.object)
                            throw ExecutionJournalError("verified staging name changed");
                        if (source.type == EntryType::regular_file)
                            require_single_file_link(object);
                        target.erase(stage_entry);
                        const bool directory_intent = source.type == EntryType::directory && record.installation.has_value();
                        report = {directory_intent ? RecoveryOperationState::creation_intent : RecoveryOperationState::staged, previous
                            ? (record.backup ? "verified staging and backup; original destination verified"
                                             : "verified staging and original destination; backup still to prepare")
                            : (directory_intent ? "directory creation intent recorded; staged identity and destination absence verified"
                                : "verified staging object; destination is absent")};
                    }
                    else if (record.progress != OperationProgress::planned || record.installation)
                        throw ExecutionJournalError("begun operation has no usable staging record");
                    else
                        report.reason = previous ? "source and original destination verified; replacement has not begun"
                                                 : "source and parent verified; destination is absent";
                    target.insert_or_assign(operation.path, InventoryEvidence{
                        ExpectedPresent{{}, source.type, source.content}, std::nullopt});
                }
                mask_destination_parent_time(target, operation.path);
            }
            catch (const std::exception& error)
            {
                report = {RecoveryOperationState::uncertain, error.what()};
                blocked = true;
            }
        }

        if (active && assessment.current_generation != binding.previous_generation)
            throw ExecutionJournalError("CURRENT differs from the approved previous generation");
        if (active && snapshot && (!binding.previous_snapshot_digest
            || detail::execution_sha256(serialize_snapshot(*snapshot)) != *binding.previous_snapshot_digest))
            throw ExecutionJournalError("CURRENT contents cannot be matched to the original approved snapshot");
        if (state == ExecutionRunState::publication_failed)
            throw ExecutionJournalError("snapshot publication previously failed; automatic retry is disabled");
        if (blocked)
            throw ExecutionJournalError("one or more operation states cannot be established");
        if (inventory_fingerprint(binding, observed) != journal->expected_inventory())
            throw ExecutionJournalError("the complete inventories contain changes outside the approved result");

        if (active)
        {
            if (open_live_object(impl_->store, fs::path(generation_filename(next))))
                throw ExecutionJournalError("the next snapshot generation name is already occupied");
            assessment.disposition = RecoveryDisposition::resume;
        }
        else
        {
            if (assessment.current_generation != next)
                throw ExecutionJournalError("CURRENT does not establish that the recorded publication succeeded");
            (void)impl_->require_published(*journal);
            const auto verified = impl_->verified_result();
            if (detail::execution_sha256(serialize_snapshot(verified)) != journal->publication_digest())
                throw ExecutionJournalError("live inventories do not match the recorded publication");
            assessment.disposition = RecoveryDisposition::confirm_publication;
        }
    }
    catch (const std::exception& error)
    {
        assessment.reason = error.what();
    }
    return assessment;
}

#ifdef __linux__
namespace
{
thread_local detail::RecoveryFault execution_recovery_fault{};
}

PublishResult detail::resume_execution_recovery(ExecutionJournalSession& session,
    const ExecutionRecoveryAssessment& assessment, RecoveryFault fault)
{
    struct Restore
    {
        RecoveryFault previous;
        ~Restore() { execution_recovery_fault = previous; }
    } restore{std::exchange(execution_recovery_fault, fault)};
    return session.resume_recovery(assessment);
}
#endif

PublishResult ExecutionJournalSession::resume_recovery(const ExecutionRecoveryAssessment& confirmed)
{
    impl_->require_reconcilable(confirmed.run_id);
    const auto checked = assess_recovery();
    if (checked.disposition == RecoveryDisposition::blocked)
        throw ExecutionJournalError(checked.reason);
    if (checked.disposition == RecoveryDisposition::confirm_conflict_copy)
        throw ExecutionJournalError("conflict recovery cannot publish a snapshot");
    if (checked != confirmed)
        throw ExecutionJournalError("recovery assessment changed; inspect it again before confirming");

    auto started = std::make_unique<ExecutionJournal>(*impl_->current);
    started->record_recovery_attempt();
    impl_->persist(std::move(started));
#ifdef __linux__
    if (execution_recovery_fault)
        execution_recovery_fault(detail::RecoveryCheckpoint::receipt);
#endif

    try
    {
        if (checked.disposition == RecoveryDisposition::confirm_publication)
        {
            const auto generation = *checked.current_generation;
            reconcile_publication(checked.run_id);
            return Published{generation};
        }

        for (std::size_t index = 0; index < checked.operations.size(); ++index)
        {
            const auto kind = impl_->current->approval().operations()[index].kind;
            const bool replace = kind == ExecutionOperation::replace_file;
            switch (checked.operations[index].state)
            {
            case RecoveryOperationState::completed:
            case RecoveryOperationState::removed:
                break;
            case RecoveryOperationState::removal_intent:
#ifdef _WIN32
            {
                auto operation = prepare_operation(index);
                impl_->perform_directory_removal(*operation.impl_, true);
                break;
            }
#else
                throw ExecutionJournalError("directory removal requires an identity-bound NTFS delete operation");
#endif
            case RecoveryOperationState::staged:
            case RecoveryOperationState::creation_intent:
            case RecoveryOperationState::installed:
                if (replace)
                    (void)recover_replacement(checked.run_id, index, checked.operations[index].state);
                else
                    (void)recover_creation(checked.run_id, index, checked.operations[index].state);
                break;
            case RecoveryOperationState::unstarted:
            {
                auto operation = prepare_operation(index);
                if (replace)
                    (void)replace_file(operation);
                else if (kind == ExecutionOperation::create_directory)
                    (void)create_directory(operation);
                else if (kind == ExecutionOperation::remove_empty_directory)
                    remove_empty_directory(operation);
                else
                    (void)install_new_file(operation);
                break;
            }
            case RecoveryOperationState::conflict_copy:
            case RecoveryOperationState::uncertain:
                throw ExecutionJournalError("operation is not eligible for recovery");
            }
#ifdef __linux__
            if (execution_recovery_fault && checked.operations[index].state != RecoveryOperationState::completed)
                execution_recovery_fault(detail::RecoveryCheckpoint::resumed_installation);
#endif
        }
        return publish(verify_result());
    }
    catch (...)
    {
        impl_->recovery = true;
        throw;
    }
}

void ExecutionJournalSession::reconcile_publication(ExecutionRunId run_id)
{
    impl_->require_reconcilable(run_id);
    require_executable_approval(impl_->current->approval());
    const auto& journal = *impl_->current;
    if (journal.state() != ExecutionRunState::publishing && journal.state() != ExecutionRunState::publication_uncertain)
        throw ExecutionJournalError("journal has no unresolved publication to confirm");
    const auto verified = impl_->verified_result();
    if (detail::execution_sha256(serialize_snapshot(verified)) != journal.publication_digest())
        throw ExecutionJournalError("live inventories do not match the recorded publication");
    const auto generation = impl_->require_published(journal);
#ifdef __linux__
    const auto snapshot = open_relative(impl_->store, generation_filename(generation), false);
    const auto marker = open_relative(impl_->store, "CURRENT", false);
    if (!snapshot || !marker)
        throw ExecutionJournalError("published snapshot or CURRENT disappeared during reconciliation");
    for (const auto* file : std::array<const Handle*, 3>{&snapshot, &marker, &impl_->store})
        if (const auto error = sync_file(*file))
            io_error("cannot confirm publication durability", error);
    (void)impl_->require_published(journal);
#else
    for (const auto& name : {fs::path("CURRENT"), fs::path(generation_filename(generation))})
    {
        DWORD error;
        const auto file = open_windows_relative(impl_->store, name, GENERIC_WRITE | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nt_open_existing, error);
        if (!file)
            windows_error("cannot reopen publication files for recovery flush", error);
        check_handle(file, false);
        if (!FlushFileBuffers(file.get()))
            windows_error("cannot confirm publication file flush", GetLastError());
    }
    (void)impl_->require_published(journal);
#endif
    auto committed = std::make_unique<ExecutionJournal>(journal);
    committed->commit_publication();
    impl_->persist(std::move(committed));
}

namespace
{

thread_local detail::CleanupFault execution_cleanup_fault{};

void cleanup_checkpoint(detail::CleanupCheckpoint checkpoint)
{
    if (execution_cleanup_fault)
        execution_cleanup_fault(checkpoint);
}

} // namespace

void detail::cleanup_execution_backup(ExecutionJournalSession& session,
    const ExecutionCleanupAssessment& assessment, CleanupFault fault)
{
    struct Restore
    {
        CleanupFault previous;
        ~Restore() { execution_cleanup_fault = previous; }
    } restore{std::exchange(execution_cleanup_fault, fault)};
    session.cleanup(assessment);
}

ExecutionCleanupAssessment ExecutionJournalSession::assess_cleanup() const
{
    const auto* journal = impl_->current.get();
    if (impl_->poisoned || !journal || journal->state() != ExecutionRunState::committed
        || journal->approval().binding().store != impl_->identity)
        throw ExecutionJournalError("only a committed execution for this store can be cleaned");
    const auto on_disk = read_execution_journal(impl_->coordinator);
    if (!on_disk || *on_disk != *journal)
        throw ExecutionJournalError("execution journal changed on disk");

    const auto targets = journal->cleanup_targets();
    ExecutionCleanupAssessment assessment{journal->run_id(), impl_->require_published(*journal), {}};
    if (targets.empty())
        return assessment;

    const auto progress = journal->cleanup_progress();
    for (std::size_t index = 0; index < targets.size(); ++index)
    {
        const auto pinned = impl_->prepare_cleanup(targets[index]);
        const auto guards = impl_->protect_namespace(*pinned);
        const auto status = index < progress.size() ? std::optional{progress[index]} : std::nullopt;
        assessment.candidates.push_back(impl_->inspect_cleanup_target(*pinned, targets[index], status));
    }
    return assessment;
}

void ExecutionJournalSession::cleanup(const ExecutionCleanupAssessment& confirmed)
{
    if (assess_cleanup() != confirmed)
        throw ExecutionJournalError("cleanup assessment changed; inspect it again before confirming");

    const auto targets = impl_->current->cleanup_targets();
    for (std::size_t index = 0; index < targets.size(); ++index)
    {
        const auto& reviewed = confirmed.candidates[index];
        if (reviewed.disposition == CleanupDisposition::recorded)
            continue;
        const auto& target = targets[index];
        const auto pinned = impl_->prepare_cleanup(target);
        const auto guards = impl_->protect_namespace(*pinned);
        const auto& parent = pinned->destination.parent(pinned->roots[pinned->target].handle);
        const auto progress = impl_->current->cleanup_progress();
        auto status = index < progress.size() ? std::optional{progress[index]} : std::nullopt;
        if (impl_->inspect_cleanup_target(*pinned, target, status) != reviewed)
            throw ExecutionJournalError("cleanup artifact changed after confirmation");

        if (reviewed.disposition == CleanupDisposition::confirm_absence)
        {
            sync_execution_directory(parent);
            impl_->persist_cleanup(index, CleanupProgress::absent_after_intent);
            cleanup_checkpoint(detail::CleanupCheckpoint::receipt);
            // Do not remove any other files under a confirmation that needed
            // to reconcile an unexplained absence.
            return;
        }

        if (!status)
        {
            status = reviewed.holding_path ? CleanupProgress::relocate_intent : CleanupProgress::delete_intent;
            impl_->persist_cleanup(index, *status);
            cleanup_checkpoint(detail::CleanupCheckpoint::intent);
        }

#ifdef __linux__
        const fs::path original(reviewed.original.back());
        const fs::path holding(reviewed.holding_path->back());
        if (status == CleanupProgress::relocate_intent)
        {
            if (reviewed.disposition != CleanupDisposition::quarantined)
            {
                if (impl_->inspect_cleanup_target(*pinned, target, status).disposition != CleanupDisposition::eligible)
                    throw ExecutionJournalError("cleanup artifact changed before relocation");
                if (renameat2(parent.get(), original.c_str(), parent.get(), holding.c_str(), RENAME_NOREPLACE) < 0)
                    io_error("cannot quarantine cleanup artifact without replacement", linux_error());
                cleanup_checkpoint(detail::CleanupCheckpoint::relocated);
            }
            if (impl_->inspect_cleanup_target(*pinned, target, status).disposition != CleanupDisposition::quarantined)
                throw ExecutionJournalError("quarantined artifact does not match the journal");
            sync_execution_directory(parent);
            impl_->persist_cleanup(index, CleanupProgress::delete_intent);
            status = CleanupProgress::delete_intent;
        }
        cleanup_checkpoint(detail::CleanupCheckpoint::delete_intent);
        if (impl_->inspect_cleanup_target(*pinned, target, status).disposition != CleanupDisposition::quarantined)
            throw ExecutionJournalError("quarantined artifact changed before deletion");
        const auto object = open_live_object(parent, holding);
        if (!object || directory_identity(object) != impl_->cleanup_identity(target).identity)
            throw ExecutionJournalError("quarantined object identity changed");
        check_stable_regular_file(parent, holding.c_str(), object, "quarantined cleanup name changed");
        if (unlinkat(parent.get(), holding.c_str(), 0) < 0)
            io_error("cannot unlink verified cleanup artifact", linux_error());
#else
        cleanup_checkpoint(detail::CleanupCheckpoint::delete_intent);
        const fs::path original(reviewed.original.back());
        DWORD error;
        auto object = open_windows_relative(parent, original, DELETE | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, nt_open_existing, error);
        if (!object)
            windows_error("cannot lock cleanup artifact for handle-relative deletion", error);
        check_handle(object, false);
        if (directory_identity(object) != impl_->cleanup_identity(target).identity
            || impl_->inspect_cleanup_target(*pinned, target, status).disposition != CleanupDisposition::eligible)
            throw ExecutionJournalError("cleanup file changed before handle-relative deletion");
        using SetInformation = NTSTATUS (NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
        static const auto set_information = nt_function<SetInformation>("NtSetInformationFile");
        constexpr ULONG disposition_ex = 64; // FileDispositionInformationEx
        ULONG flags = 0x01 | 0x02; // FILE_DISPOSITION_DELETE | FILE_DISPOSITION_POSIX_SEMANTICS
        IO_STATUS_BLOCK result{};
        const auto deleted = set_information(object.get(), &result, &flags, sizeof(flags), disposition_ex);
        if (deleted < 0)
            windows_error("cannot remove verified cleanup artifact", status_converter()(deleted));
        object = Handle{};
#endif
        cleanup_checkpoint(detail::CleanupCheckpoint::unlinked);
        sync_execution_directory(parent);
        if (impl_->inspect_cleanup_target(*pinned, target, status).disposition != CleanupDisposition::confirm_absence)
            throw ExecutionJournalError("cleanup name remains occupied after deletion");
        impl_->persist_cleanup(index, CleanupProgress::removed);
        cleanup_checkpoint(detail::CleanupCheckpoint::receipt);
    }
}

void ExecutionJournalSession::cancel_unstarted(ExecutionRunId run_id)
{
    impl_->require_reconcilable(run_id);
    auto cancelled = std::make_unique<ExecutionJournal>(*impl_->current);
    cancelled->cancel_unstarted();
    const auto& binding = cancelled->approval().binding();
    const auto actual = load_current_generation(impl_->store, binding.pair);
    if (actual != binding.previous_generation)
        throw ExecutionGenerationConflict(actual);
    impl_->persist(std::move(cancelled));
}

#else

ExpectedPresent inspect_execution_object(const fs::path&, const RelativePath&)
{
    throw ExecutionJournalError("live execution verification requires local Linux or Windows NTFS");
}

RecoveryArtifact detail::ExecutionStaging::prepare(ExecutionJournalSession&, PreparedExecutionOperation&, StagingFault, bool)
{
    throw ExecutionJournalError("local execution staging is unavailable on this platform");
}

void detail::ConflictStaging::preserve(ExecutionJournalSession&, void (*)() noexcept)
{
    throw ExecutionJournalError("conflict preservation requires local Windows NTFS");
}
void ExecutionJournalSession::preserve_replacement_conflict() { detail::ConflictStaging::preserve(*this); }
void ExecutionJournalSession::confirm_conflict_copy(const ExecutionRecoveryAssessment&)
{
    throw ExecutionJournalError("conflict recovery requires local Windows NTFS");
}
struct PreparedExecutionOperation::Impl {};
PreparedExecutionOperation::PreparedExecutionOperation(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
PreparedExecutionOperation::~PreparedExecutionOperation() = default;
PreparedExecutionOperation::PreparedExecutionOperation(PreparedExecutionOperation&&) noexcept = default;
PreparedExecutionOperation& PreparedExecutionOperation::operator=(PreparedExecutionOperation&&) noexcept = default;
struct ExecutionJournalSession::Impl {};

ExecutionJournalSession::ExecutionJournalSession(const fs::path&, const fs::path&)
{
    throw ExecutionJournalError("persistent execution journals require local Linux or Windows NTFS");
}

ExecutionJournalSession::ExecutionJournalSession(const fs::path&, const fs::path&,
    const ApprovalBinding&, const ObjectIdentity&)
{
    throw ExecutionJournalError("file creation requires local Linux or Windows NTFS");
}

PreviewBackend detail::preview_backend(const fs::path&, const SyncPair&, const fs::path&)
{
    return PreviewBackend::read_only;
}

detail::InstallationApproval detail::approve_installations(const fs::path&, const fs::path&,
    const SyncPair&, SyncMode, const std::optional<PairSnapshot>&, const ScanResult&, const ScanResult&)
{
    throw ExecutionJournalError("file creation requires local Linux or Windows NTFS");
}

ExecutionRunId detail::new_execution_run_id()
{
    throw ExecutionJournalError("file creation requires local Linux or Windows NTFS");
}

ExecutionJournalSession::ExecutionJournalSession(const fs::path&, const fs::path&, ExecutionSessionMode)
{
    throw ExecutionJournalError("execution recovery requires local Linux or Windows NTFS");
}

ExecutionJournalSession::~ExecutionJournalSession() = default;
ObjectIdentity ExecutionJournalSession::store_identity() const { return {}; }
const ExecutionJournal* ExecutionJournalSession::journal() const noexcept { return nullptr; }
bool ExecutionJournalSession::recovery_required() const noexcept { return true; }
void ExecutionJournalSession::start(ExecutionRunId, ExecutionApproval) { std::terminate(); }
void ExecutionJournalSession::begin(std::size_t, RecoveryInfo) { std::terminate(); }
void ExecutionJournalSession::complete(std::size_t, std::optional<ObjectIdentity>) { std::terminate(); }
void ExecutionJournalSession::remove_empty_directory(PreparedExecutionOperation&) { std::terminate(); }
void ExecutionJournalSession::verify_operation(std::size_t) const { std::terminate(); }
ExecutionDigest ExecutionJournalSession::capture_inventory(const ApprovalBinding&) const { std::terminate(); }
PreparedExecutionOperation ExecutionJournalSession::prepare_operation(std::size_t) const { std::terminate(); }
void ExecutionJournalSession::revalidate(const PreparedExecutionOperation&) const { std::terminate(); }
ObjectIdentity ExecutionJournalSession::install_new_file(PreparedExecutionOperation&) { std::terminate(); }
ObjectIdentity ExecutionJournalSession::replace_file(PreparedExecutionOperation&) { std::terminate(); }
ObjectIdentity ExecutionJournalSession::create_directory(PreparedExecutionOperation&) { std::terminate(); }
StagingObservation ExecutionJournalSession::inspect_staging(ExecutionRunId, std::size_t) const { std::terminate(); }
ObjectIdentity ExecutionJournalSession::recover_new_file(ExecutionRunId, std::size_t) { std::terminate(); }
ObjectIdentity detail::ExecutionStaging::install(ExecutionJournalSession&, PreparedExecutionOperation&, InstallationFault)
{
    throw ExecutionJournalError("local exclusive installation is unavailable on this platform");
}
PairSnapshot ExecutionJournalSession::verify_result() const { std::terminate(); }
PublishResult ExecutionJournalSession::publish(const PairSnapshot&) { std::terminate(); }
ExecutionRecoveryAssessment ExecutionJournalSession::assess_recovery() const { std::terminate(); }
ExecutionCleanupAssessment ExecutionJournalSession::assess_cleanup() const { std::terminate(); }
void ExecutionJournalSession::cleanup(const ExecutionCleanupAssessment&) { std::terminate(); }
PublishResult ExecutionJournalSession::resume_recovery(const ExecutionRecoveryAssessment&) { std::terminate(); }
void ExecutionJournalSession::reconcile_publication(ExecutionRunId) { std::terminate(); }
void ExecutionJournalSession::cancel_unstarted(ExecutionRunId) { std::terminate(); }

#endif

} // namespace synctoy
