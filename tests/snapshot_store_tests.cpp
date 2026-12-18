#include "synctoy/snapshot_store.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <string_view>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <cstring>
#include <system_error>
#else
#include <sys/stat.h>
#endif

namespace
{

namespace fs = std::filesystem;
using namespace synctoy;
using Bytes = std::vector<std::uint8_t>;

const SyncPair pair{{1, 2, 3}, {u8"/left", u8"left-id"}, {u8"/right", u8"right-id"}};
constexpr auto first_name = "snapshot-00000000000000000001.bin";
constexpr auto high_name = "snapshot-18446744073709551615.bin";

fs::path create_temp_directory(const fs::path& parent)
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        const auto candidate = parent / ("synctoy-store-" + std::to_string(stamp) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate))
            return candidate;
    }
    throw std::runtime_error("could not create a unique snapshot store test directory");
}

class TempDirectory
{
public:
    TempDirectory() : path(create_temp_directory(fs::canonical(fs::temp_directory_path()))) {}

    ~TempDirectory()
    {
        std::error_code error;
        fs::remove_all(path, error);
    }

    fs::path path;
};

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void write_bytes(const fs::path& path, const Bytes& bytes)
{
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
}

void checksum(Bytes& bytes)
{
    // Bitwise CRC32C keeps the format fixtures independent of the codec.
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < 36; ++i)
    {
        crc ^= bytes.at(i);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) != 0 ? 0x82f63b78u : 0u);
    }
    crc ^= 0xffffffffu;
    for (std::size_t i = 0; i < 4; ++i)
        bytes.at(36 + i) = static_cast<std::uint8_t>(crc >> (8 * i));
}

Bytes marker(std::uint64_t generation = 1, const PairId& id = pair.id)
{
    Bytes bytes{'S', 'T', 'N', 'G', 'C', 'U', 'R', 'R', 1, 0, 0, 0};
    bytes.insert(bytes.end(), id.begin(), id.end());
    for (std::size_t i = 0; i < 8; ++i)
        bytes.push_back(static_cast<std::uint8_t>(generation >> (8 * i)));
    bytes.resize(40);
    checksum(bytes);
    return bytes;
}

void expect_error(const fs::path& path, std::string_view message = {}, const SyncPair& expected = pair)
{
    try
    {
        (void)SnapshotStore(path).load_latest(expected);
    }
    catch (const SnapshotFormatError& error)
    {
        if (std::string_view(error.what()).find(message) == std::string_view::npos)
            throw std::runtime_error("unexpected diagnostic: " + std::string(error.what()));
        return;
    }
    throw std::runtime_error("invalid snapshot store was accepted");
}

void test_uninitialized()
{
    TempDirectory dir;
    require(!SnapshotStore(dir.path / "missing").load_latest(pair), "missing store returned data");
    require(!SnapshotStore(dir.path).load_latest(pair), "empty store returned data");
    write_bytes(dir.path / "snapshot-00000000000000000001.bin.tmp", {0});
    require(!SnapshotStore(dir.path).load_latest(pair), "temporary file was treated as published");
    write_bytes(dir.path / first_name, serialize_snapshot({pair, 1, {}, {}}));
    require(SnapshotStore(dir.path).load_latest(pair) == std::nullopt,
        "unpublished generation was used without CURRENT");
}

void test_current_selects_generation()
{
    TempDirectory dir;
    const PairSnapshot first{pair, 1, {}, {}};
    const PairSnapshot high{pair, std::numeric_limits<std::uint64_t>::max(), {}, {}};
    write_bytes(dir.path / first_name, serialize_snapshot(first));
    write_bytes(dir.path / high_name, serialize_snapshot(high));
    write_bytes(dir.path / "CURRENT", marker());
    require(SnapshotStore(dir.path).load_latest(pair) == first, "higher unreferenced generation was selected");
    write_bytes(dir.path / high_name, {0});
    require(SnapshotStore(dir.path).load_latest(pair) == first, "unreferenced damaged snapshot was loaded");
    write_bytes(dir.path / high_name, serialize_snapshot(high));
    write_bytes(dir.path / "CURRENT", marker(high.generation));
    require(SnapshotStore(dir.path).load_latest(pair) == high, "maximum generation was not resolved");
}

void test_invalid_current()
{
    TempDirectory dir;
    auto bytes = marker();
    bytes[0] = 'X';
    checksum(bytes);
    write_bytes(dir.path / "CURRENT", bytes);
    expect_error(dir.path, "CURRENT magic");

    bytes = marker();
    bytes[8] = 2;
    checksum(bytes);
    write_bytes(dir.path / "CURRENT", bytes);
    expect_error(dir.path, "CURRENT version");

    bytes = marker();
    bytes.back() ^= 1;
    write_bytes(dir.path / "CURRENT", bytes);
    expect_error(dir.path, "CURRENT CRC32C");

    bytes = marker();
    bytes.pop_back();
    write_bytes(dir.path / "CURRENT", bytes);
    expect_error(dir.path, "exactly 40 bytes");
    bytes = marker();
    bytes.push_back(0);
    write_bytes(dir.path / "CURRENT", bytes);
    expect_error(dir.path, "exactly 40 bytes");

    auto id = pair.id;
    id[1]++;
    write_bytes(dir.path / "CURRENT", marker(1, id));
    expect_error(dir.path, "CURRENT pair ID");
    auto invalid_pair = pair;
    invalid_pair.id = {};
    write_bytes(dir.path / "CURRENT", marker(1, invalid_pair.id));
    expect_error(dir.path, "CURRENT pair ID", invalid_pair);

    write_bytes(dir.path / "CURRENT", marker(0));
    expect_error(dir.path, "CURRENT generation");
}

void test_referenced_file_errors()
{
    TempDirectory dir;
    write_bytes(dir.path / "CURRENT", marker());
    write_bytes(dir.path / high_name, serialize_snapshot({pair, std::numeric_limits<std::uint64_t>::max(), {}, {}}));
    expect_error(dir.path, "referenced by CURRENT is missing");

    auto bytes = serialize_snapshot({pair, 1, {}, {}});
    bytes.back() ^= 1;
    write_bytes(dir.path / first_name, bytes);
    expect_error(dir.path, "snapshot CRC32C");

    const auto file = dir.path / first_name;
    fs::resize_file(file, 64ull * 1024 * 1024 + 1);
    expect_error(dir.path, "64 MiB limit");

    auto changed = pair;
    changed.id[0]++;
    write_bytes(file, serialize_snapshot({changed, 1, {}, {}}));
    expect_error(dir.path, "different pair");

    changed = pair;
    changed.right.identity += u8"-other";
    write_bytes(file, serialize_snapshot({changed, 1, {}, {}}));
    expect_error(dir.path, "right root binding mismatch");

    write_bytes(file, serialize_snapshot({pair, 2, {}, {}}));
    expect_error(dir.path, "snapshot generation mismatch");
}

void test_nonregular_objects()
{
    TempDirectory dir;
    write_bytes(dir.path / "file", {0});
    expect_error(dir.path / "file");

    fs::create_directory(dir.path / "CURRENT");
    expect_error(dir.path, "not a regular file");
    fs::remove(dir.path / "CURRENT");

#ifndef _WIN32
    // A FIFO cannot serve as CURRENT and must not block the reader.
    require(mkfifo((dir.path / "CURRENT").c_str(), 0600) == 0, "could not create fixture FIFO");
    expect_error(dir.path, "not a regular file");
    fs::remove(dir.path / "CURRENT");
#endif

    write_bytes(dir.path / "CURRENT", marker());
    fs::create_directory(dir.path / first_name);
    expect_error(dir.path, "not a regular file");
}

void test_links()
{
    TempDirectory dir;
    const auto target = dir.path / "target";
    fs::create_directories(target / "child");
    std::error_code error;
    fs::create_directory_symlink(target, dir.path / "alias", error);
#ifdef _WIN32
    if (error)
    {
        std::cout << "SKIP: directory symlink creation unavailable: " << error.message() << '\n';
    }
    else
#endif
    {
        require(!error, "could not create directory symlink");
        expect_error(dir.path / "alias");
        expect_error(dir.path / "alias" / "");
        expect_error(dir.path / "alias" / "child");
        expect_error(dir.path / "alias" / "..");
    }

    write_bytes(target / "marker", marker());
    const auto snapshot = serialize_snapshot({pair, 1, {}, {}});
    write_bytes(target / "data", snapshot);
    // Following the CURRENT link would otherwise resolve a valid generation.
    write_bytes(dir.path / first_name, snapshot);
    fs::create_symlink(target / "marker", dir.path / "CURRENT", error);
#ifdef _WIN32
    if (error)
    {
        std::cout << "SKIP: file symlink creation unavailable: " << error.message() << '\n';
        return;
    }
#endif
    require(!error, "could not create file symlink");
    expect_error(dir.path);
    fs::remove(dir.path / "CURRENT");
    fs::create_symlink(target / "missing", dir.path / "CURRENT");
    expect_error(dir.path);
    fs::remove(dir.path / "CURRENT");

    write_bytes(dir.path / "CURRENT", marker());
    fs::remove(dir.path / first_name);
    fs::create_symlink(target / "data", dir.path / first_name);
    expect_error(dir.path);
}


#ifdef _WIN32

class JunctionUnavailable : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

[[noreturn]] void fixture_error(const char* operation, DWORD error)
{
    const std::error_code code(static_cast<int>(error), std::system_category());
    throw std::runtime_error(std::string(operation) + " (Windows error "
        + std::to_string(error) + "): " + code.message());
}

void require_ntfs_junctions(const fs::path& directory)
{
    const auto handle = CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        fixture_error("cannot open the temporary directory to check Junction support", GetLastError());

    std::array<wchar_t, MAX_PATH + 1> filesystem{};
    DWORD flags = 0;
    const auto ok = GetVolumeInformationByHandleW(handle, nullptr, 0, nullptr, nullptr,
        &flags, filesystem.data(), static_cast<DWORD>(filesystem.size()));
    const auto error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(handle);
    if (!ok)
        fixture_error("cannot query the temporary volume's Junction support", error);

    if (std::wstring_view(filesystem.data()) != L"NTFS" || !(flags & FILE_SUPPORTS_REPARSE_POINTS))
    {
        const auto filesystem_name = fs::path(filesystem.data()).string();
        throw JunctionUnavailable("temporary volume must be NTFS with reparse-point support"
            " (filesystem: " + filesystem_name + ", FILE_SUPPORTS_REPARSE_POINTS: "
            + ((flags & FILE_SUPPORTS_REPARSE_POINTS) ? "yes)" : "no)"));
    }
}

class Junction
{
public:
    explicit Junction(fs::path path) : path_(std::move(path))
    {
        require(fs::create_directory(path_), "could not create the Junction fixture directory");
    }

    Junction(const Junction&) = delete;
    Junction& operator=(const Junction&) = delete;

    ~Junction()
    {
        // Remove the directory entry itself and leave its target untouched.
        RemoveDirectoryW(path_.c_str());
    }

    void point_to(const fs::path& target) const
    {
        auto print_name = target.native();
        if (print_name.starts_with(L"\\\\?\\"))
            print_name.erase(0, 4);
        require(print_name.size() >= 3 && print_name[1] == L':' && print_name[2] == L'\\',
            "a Junction fixture requires an absolute target on a local drive");
        const auto substitute_name = L"\\??\\" + print_name;

        // FSCTL_SET_REPARSE_POINT expects a common header, mount-point
        // fields, and two NUL-terminated UTF-16 names. Offsets and lengths
        // are in bytes and relative to the beginning of PathBuffer.
        struct MountPointHeader
        {
            DWORD tag;
            USHORT data_length;
            USHORT reserved;
            USHORT substitute_offset;
            USHORT substitute_length;
            USHORT print_offset;
            USHORT print_length;
        };
        static_assert(sizeof(MountPointHeader) == 16);
        constexpr auto generic_header_size = 8u;
        const auto substitute_bytes = substitute_name.size() * sizeof(wchar_t);
        const auto print_bytes = print_name.size() * sizeof(wchar_t);
        const auto print_offset = substitute_bytes + sizeof(wchar_t);
        const auto size = sizeof(MountPointHeader) + print_offset + print_bytes + sizeof(wchar_t);
        require(size <= MAXIMUM_REPARSE_DATA_BUFFER_SIZE, "Junction fixture target path is too long");
        const MountPointHeader header{
            IO_REPARSE_TAG_MOUNT_POINT, static_cast<USHORT>(size - generic_header_size), 0,
            0, static_cast<USHORT>(substitute_bytes), static_cast<USHORT>(print_offset),
            static_cast<USHORT>(print_bytes)
        };
        Bytes buffer(size);
        std::memcpy(buffer.data(), &header, sizeof(header));
        auto* names = buffer.data() + sizeof(header);
        std::memcpy(names, substitute_name.data(), substitute_bytes);
        std::memcpy(names + print_offset, print_name.data(), print_bytes);

        const auto handle = CreateFileW(path_.c_str(), GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            fixture_error("cannot open the Junction fixture directory for writing", GetLastError());

        DWORD returned = 0;
        const auto ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(),
            static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr);
        const auto error = ok ? ERROR_SUCCESS : GetLastError();
        CloseHandle(handle);
        if (!ok)
            fixture_error("cannot create an NTFS Mount-Point Junction with FSCTL_SET_REPARSE_POINT", error);
    }

private:
    fs::path path_;
};

void expect_junction_rejection(const fs::path& store, std::string_view fixture)
{
    try
    {
        (void)SnapshotStore(store).load_latest(pair);
    }
    catch (const SnapshotFormatError& error)
    {
        const auto native_refusal = std::string("cannot open snapshot store entry: ")
            + std::system_category().message(ERROR_REPARSE_POINT_ENCOUNTERED);
        const std::string_view message(error.what());
        if (message == "snapshot store does not allow reparse points" || message == native_refusal)
            return;
        throw std::runtime_error(std::string(fixture) + " failed for a reason other than the Junction: "
            + error.what());
    }
    throw std::runtime_error(std::string(fixture) + " was not rejected");
}

void test_junctions()
{
    TempDirectory dir;
    require_ntfs_junctions(dir.path);

    const auto target = dir.path / "target";
    fs::create_directory(target);
    const auto snapshot = serialize_snapshot({pair, 1, {}, {}});
    write_bytes(target / "CURRENT", marker());
    write_bytes(target / first_name, snapshot);
    {
        const auto alias = dir.path / "store-junction";
        Junction junction(alias);
        junction.point_to(target);
        expect_junction_rejection(alias, "store root");
    }
    {
        write_bytes(dir.path / first_name, snapshot);
        Junction junction(dir.path / "CURRENT");
        junction.point_to(target);
        expect_junction_rejection(dir.path, "CURRENT");
    }
    fs::remove(dir.path / first_name);
    write_bytes(dir.path / "CURRENT", marker());
    {
        Junction junction(dir.path / first_name);
        junction.point_to(target);
        expect_junction_rejection(dir.path, "referenced snapshot");
    }
}


std::optional<fs::path> unc_test_root()
{
    constexpr auto variable = L"SYNCTOY_TEST_UNC_STORE_ROOT";
    SetLastError(ERROR_SUCCESS);
    const auto capacity = GetEnvironmentVariableW(variable, nullptr, 0);
    if (capacity == 0)
    {
        const auto error = GetLastError();
        if (error == ERROR_ENVVAR_NOT_FOUND)
            return std::nullopt;
        if (error == ERROR_SUCCESS)
            throw std::runtime_error("SYNCTOY_TEST_UNC_STORE_ROOT is empty");
        fixture_error("cannot read SYNCTOY_TEST_UNC_STORE_ROOT", error);
    }

    std::wstring value(capacity, L'\0');
    SetLastError(ERROR_SUCCESS);
    const auto length = GetEnvironmentVariableW(variable, value.data(), capacity);
    if (length == 0 || length >= capacity)
    {
        const auto error = GetLastError();
        if (error != ERROR_SUCCESS)
            fixture_error("cannot read SYNCTOY_TEST_UNC_STORE_ROOT", error);
        throw std::runtime_error("SYNCTOY_TEST_UNC_STORE_ROOT is empty or changed during lookup");
    }
    value.resize(length);

    fs::path root(value);
    const auto root_name = root.make_preferred().root_name().native();
    const auto relative = root.relative_path();
    const auto share = relative.begin();
    if (!root.is_absolute() || !root_name.starts_with(L"\\\\") || root_name.size() <= 2
        || root_name == L"\\\\?" || root_name == L"\\\\."
        || share == relative.end() || share->empty() || *share == "." || *share == "..")
    {
        throw std::runtime_error("SYNCTOY_TEST_UNC_STORE_ROOT must name a UNC SMB share or a directory on one");
    }
    return root;
}

void test_unc_store(const fs::path& unc_root)
{
    // An atomic directory creation reserves this private fixture on the share.
    // Use the UNC path as supplied, without canonicalizing it to a local path.
    const auto temporary = create_temp_directory(unc_root);
    const auto display_path = temporary.u8string();
    std::cout << "UNC/SMB test directory: "
              << std::string(display_path.begin(), display_path.end()) << std::endl;
    const auto store_root = temporary / "store";
    const auto current = store_root / "CURRENT";
    const auto snapshot_file = store_root / first_name;
    const SnapshotStore store(store_root);

    require(store.load_latest(pair) == std::nullopt, "missing UNC store returned a snapshot");
    require(fs::create_directory(store_root), "cannot create the UNC snapshot store fixture");
    require(store.load_latest(pair) == std::nullopt, "UNC store without CURRENT returned a snapshot");

    const PairSnapshot snapshot{pair, 1, {}, {}};
    write_bytes(snapshot_file, serialize_snapshot(snapshot));
    const auto valid_current = marker();
    write_bytes(current, valid_current);
    require(store.load_latest(pair) == snapshot, "valid UNC snapshot was not loaded");

    auto bad_current = valid_current;
    bad_current.back() ^= 1;
    write_bytes(current, bad_current);
    expect_error(store_root, "CURRENT CRC32C");

    write_bytes(current, valid_current);
    require(fs::remove(snapshot_file), "cannot remove the UNC snapshot fixture");
    expect_error(store_root, "referenced by CURRENT is missing");

    // Remove only the entries created by this test. Any unexpected content
    // causes cleanup to fail rather than being removed recursively.
    require(fs::remove(current), "cannot remove the UNC CURRENT fixture");
    require(fs::remove(store_root), "cannot remove the empty UNC store fixture");
    require(fs::remove(temporary), "cannot remove the temporary UNC test directory");
}

int run_unc_test()
{
    try
    {
        const auto root = unc_test_root();
        if (!root)
        {
            std::cout << "SKIP: UNC/SMB snapshot store test (SYNCTOY_TEST_UNC_STORE_ROOT is unset)\n";
            return 77; // CTest's skip return code for this test.
        }
        test_unc_store(*root);
        std::cout << "PASS: UNC/SMB snapshot store test\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL: UNC/SMB snapshot store test (SYNCTOY_TEST_UNC_STORE_ROOT): "
                  << error.what() << '\n';
        return 1;
    }
}

#endif

} // namespace

int main(int argc, char* argv[])
{
    if (argc != 1)
    {
#ifdef _WIN32
        if (argc == 2 && std::string_view(argv[1]) == "--unc")
            return run_unc_test();
#endif
        std::cerr << "Unknown snapshot store test argument: " << argv[1] << '\n';
        return 1;
    }

    const std::pair<const char*, void (*)()> tests[]{
        {"empty and uninitialized store", test_uninitialized},
        {"CURRENT selects one generation", test_current_selects_generation},
        {"CURRENT validation", test_invalid_current},
        {"referenced snapshot validation", test_referenced_file_errors},
        {"nonregular store objects", test_nonregular_objects},
        {"symlink and reparse-point rejection", test_links},
#ifdef _WIN32
        {"NTFS Junction rejection", test_junctions},
#endif
    };
    bool success = true;
    for (const auto& [name, run] : tests)
    {
        try
        {
            run();
            std::cout << "PASS: " << name << '\n';
        }
#ifdef _WIN32
        catch (const JunctionUnavailable& reason)
        {
            std::cout << "SKIP: " << name << ": " << reason.what() << '\n';
        }
#endif
        catch (const std::exception& error)
        {
            success = false;
            std::cerr << "FAIL: " << name << ": " << error.what() << '\n';
        }
    }
    return success ? 0 : 1;
}
