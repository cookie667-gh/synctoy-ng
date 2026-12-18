#include "synctoy/snapshot_store.h"

#include "snapshot_binary.h"

#include <algorithm>
#include <charconv>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>

#include <limits>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace synctoy
{
namespace fs = std::filesystem;
namespace
{

constexpr std::array<std::uint8_t, 8> current_magic{'S', 'T', 'N', 'G', 'C', 'U', 'R', 'R'};
constexpr std::size_t current_size = 40;
constexpr std::string_view generation_prefix = "snapshot-";
constexpr std::string_view generation_suffix = ".bin";
constexpr std::size_t generation_digits = 20;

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

[[noreturn]] void io_error(std::string_view operation, std::error_code error)
{
    throw SnapshotFormatError(std::string(operation) + ": " + error.message());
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

[[noreturn]] void windows_error(std::string_view operation, DWORD error = GetLastError())
{
    io_error(operation, {static_cast<int>(error), std::system_category()});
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

Handle open_anchor(const fs::path& anchor)
{
    Handle handle(CreateFileW(anchor.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!handle)
        windows_error("cannot open snapshot store anchor");
    check_handle(handle, true);
    return handle;
}

Handle open_relative(const Handle& parent, const fs::path& name, bool directory)
{
    // A native relative open uses the already inspected directory handle.
    // Rebuilding a Win32 path here would reopen all ancestor components.
    using OpenFile = NTSTATUS (NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
        PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    using ConvertStatus = ULONG (NTAPI*)(NTSTATUS);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    static const auto open_file = reinterpret_cast<OpenFile>(GetProcAddress(ntdll, "NtCreateFile"));
    static const auto convert_status =
        reinterpret_cast<ConvertStatus>(GetProcAddress(ntdll, "RtlNtStatusToDosError"));
    if (!open_file || !convert_status)
        throw SnapshotFormatError("Windows relative snapshot store open is unavailable");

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
    constexpr ULONG case_insensitive = 0x40; // OBJ_CASE_INSENSITIVE
    constexpr ULONG dont_reparse = 0x1000; // OBJ_DONT_REPARSE
    attributes.Attributes = case_insensitive | dont_reparse;
    IO_STATUS_BLOCK status_block{};
    HANDLE opened = INVALID_HANDLE_VALUE;
    constexpr ULONG open_existing = 1; // FILE_OPEN
    constexpr ULONG synchronous = 0x20; // FILE_SYNCHRONOUS_IO_NONALERT
    constexpr ULONG open_reparse_point = 0x00200000; // FILE_OPEN_REPARSE_POINT
    const auto access = FILE_READ_ATTRIBUTES | SYNCHRONIZE | (directory ? FILE_LIST_DIRECTORY : FILE_READ_DATA);
    const auto sharing = FILE_SHARE_READ | FILE_SHARE_DELETE | (directory ? FILE_SHARE_WRITE : 0);
    const auto status = open_file(&opened, access, &attributes, &status_block, nullptr, 0,
        sharing, open_existing,
        synchronous | open_reparse_point, nullptr, 0);
    if (status < 0)
    {
        const auto error = convert_status(status);
        if (error == ERROR_FILE_NOT_FOUND)
            return Handle{};
        windows_error("cannot open snapshot store entry", error);
    }
    Handle handle(opened);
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

Handle open_store(const fs::path& root)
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
    directories.push_back(open_anchor(anchor));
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

        auto directory = open_relative(directories.back(), *component, true);
        if (!directory)
            return Handle{};
        directories.push_back(std::move(directory));
    }
    return std::move(directories.back());
}

std::vector<std::uint8_t> read_bounded(const Handle& file, std::size_t limit,
                                       std::optional<std::size_t> exact_size = std::nullopt)
{
    const auto size = file_size(file);
    if (exact_size && size != *exact_size)
        throw SnapshotFormatError("CURRENT must contain exactly 40 bytes");
    if (size > limit)
        throw SnapshotFormatError("snapshot file exceeds the 64 MiB limit");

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
    if (read_le(bytes.subspan<8, 4>()) != 1)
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

} // namespace

SnapshotStore::SnapshotStore(fs::path store_root) : store_root_(std::move(store_root)) {}

std::optional<PairSnapshot> SnapshotStore::load_latest(const SyncPair& expected_pair) const
{
    const auto directory = open_store(store_root_);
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

} // namespace synctoy
