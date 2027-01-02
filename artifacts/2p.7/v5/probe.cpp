#include <windows.h>
#include <sddl.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

struct Handle {
    HANDLE value;
    ~Handle() { if (ok()) CloseHandle(value); }
    bool ok() const { return value && value != INVALID_HANDLE_VALUE; }
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

[[noreturn]] void fail(const char* operation, DWORD error = GetLastError())
{
    throw std::runtime_error(std::string(operation) + " win32=" + std::to_string(error));
}

void verify_token(const wchar_t* expected)
{
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) fail("OpenProcessToken");
    Handle token(raw);
    DWORD length = 0;
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &length);
    if (!length) fail("TokenUser size");
    std::vector<std::byte> bytes(length);
    if (!GetTokenInformation(token.value, TokenUser, bytes.data(), length, &length)) fail("TokenUser");
    wchar_t* sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid, &sid))
        fail("ConvertSidToStringSid");
    const bool match = std::wstring_view(sid) == expected;
    const std::wstring sidText(sid);
    std::cout << "SID=" << std::string(sidText.begin(), sidText.end())
        << " PID=" << GetCurrentProcessId() << std::endl;
    LocalFree(sid);
    if (!match) fail("unexpected SID", ERROR_ACCESS_DENIED);
    TOKEN_ELEVATION elevation{};
    if (!GetTokenInformation(token.value, TokenElevation, &elevation, sizeof(elevation), &length))
        fail("TokenElevation");
    if (elevation.TokenIsElevated) fail("elevated test token", ERROR_ACCESS_DENIED);
}

Handle open(const fs::path& path, DWORD access, DWORD shares = share)
{
    return Handle(CreateFileW(path.c_str(), access, shares, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
}

FILE_ID_INFO identity(const Handle& handle, bool directory = false, bool allowUnlinked = false)
{
    if (!handle.ok()) fail("open");
    FILE_ID_INFO id{};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle.value, &info)) fail("GetFileInformationByHandle");
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory
        || (!directory && info.nNumberOfLinks != 1 && !(allowUnlinked && info.nNumberOfLinks == 0)))
        fail("unexpected object or alias", ERROR_INVALID_DATA);
    if (!GetFileInformationByHandleEx(handle.value, FileIdInfo, &id, sizeof(id))) fail("FileIdInfo");
    return id;
}

bool same(const FILE_ID_INFO& left, const FILE_ID_INFO& right)
{
    return left.VolumeSerialNumber == right.VolumeSerialNumber
        && std::memcmp(&left.FileId, &right.FileId, sizeof(left.FileId)) == 0;
}

void emit(const char* label, const FILE_ID_INFO& id)
{
    std::cout << label << '=' << std::hex << id.VolumeSerialNumber << ':';
    for (auto byte : id.FileId.Identifier)
        std::cout << std::setw(2) << std::setfill('0') << static_cast<unsigned>(byte);
    std::cout << std::dec << std::setfill(' ') << std::endl;
}

void await(const fs::path& signal)
{
    for (unsigned attempt = 0; attempt < 3000; ++attempt) {
        if (fs::exists(signal)) return;
        Sleep(20);
    }
    fail("barrier timeout", WAIT_TIMEOUT);
}

void replace(const fs::path& root, std::wstring_view mode)
{
    const auto target = root / L"target";
    const auto parent = open(root, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
    const auto parentId = identity(parent, true);
    const auto previous = open(target, FILE_READ_ATTRIBUTES);
    const auto approved = identity(previous);
    const auto stage = open(root / (mode == L"inject" ? L"incoming" : L"stage"), DELETE | GENERIC_WRITE | FILE_READ_ATTRIBUTES);
    const auto next = identity(stage);
    if (same(approved, next) || next.VolumeSerialNumber != parentId.VolumeSerialNumber)
        fail("invalid stage identity", ERROR_INVALID_DATA);
    if (!FlushFileBuffers(stage.value)) fail("flush stage");
    emit("OLD", approved);
    emit("STAGE", next);
    std::cout << "READY" << std::endl;
    if (mode != L"inject") await(root / L"go");
    const auto visible = open(target, FILE_READ_ATTRIBUTES);
    if (!same(approved, identity(visible))) {
        std::cout << "IDENTITY_CONFLICT" << std::endl;
        if (mode == L"reject") return;
        fail("target changed", ERROR_INVALID_DATA);
    }
    if (mode == L"reject") fail("expected a different file ID", ERROR_INVALID_DATA);

    // Stage and destination share a protected parent. The target is a fixed fixture basename.
    constexpr std::wstring_view basename = L"target";
    const auto bytes = basename.size() * sizeof(wchar_t);
    const auto size = sizeof(FILE_RENAME_INFO) + bytes;
    std::vector<std::byte> buffer(size);
    auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    rename->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    rename->RootDirectory = parent.value;
    rename->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(rename->FileName, basename.data(), bytes);
    if (!SetFileInformationByHandle(stage.value, FileRenameInfoEx, rename, static_cast<DWORD>(size)))
        fail("FileRenameInfoEx");
    const auto installed = open(target, FILE_READ_ATTRIBUTES);
    const auto installedId = identity(installed);
    if (!same(next, installedId)) fail("unexpected installed file", ERROR_INVALID_DATA);
    emit("INSTALLED", installedId);
    if (mode == L"hold-after") {
        std::cout << "AFTER" << std::endl;
        await(root / L"never");
    }
}

bool denied(const char* operation, bool succeeded, DWORD error)
{
    std::cout << operation << " ok=" << succeeded << " win32=" << error << std::endl;
    return !succeeded && error == ERROR_ACCESS_DENIED;
}

bool deny_open(const fs::path& file, DWORD right, const char* operation)
{
    const auto handle = open(file, right);
    const auto code = handle.ok() ? ERROR_SUCCESS : GetLastError();
    return denied(operation, handle.ok(), code);
}

bool peer(const fs::path& root, const fs::path& scratch)
{
    const auto target = root / L"target";
    const auto foreign = scratch / L"foreign";
    const auto foreignHandle = open(foreign, FILE_READ_ATTRIBUTES);
    emit("FOREIGN", identity(foreignHandle));
    const auto observed = open(target, FILE_READ_ATTRIBUTES);
    emit("OBSERVED", identity(observed));
    bool ok = true;
    ok = deny_open(target, FILE_WRITE_DATA, "file-write") && ok;
    ok = deny_open(target, WRITE_DAC, "file-write-dac") && ok;
    ok = deny_open(target, WRITE_OWNER, "file-write-owner") && ok;
    ok = deny_open(target, DELETE, "file-delete-open") && ok;
    ok = deny_open(root, FILE_DELETE_CHILD, "parent-delete-child") && ok;
    ok = deny_open(root, FILE_ADD_FILE, "parent-add-file") && ok;
    ok = deny_open(root, WRITE_DAC, "parent-write-dac") && ok;
    ok = deny_open(root, WRITE_OWNER, "parent-write-owner") && ok;
    ok = deny_open(root, DELETE, "parent-delete-open") && ok;
    ok = deny_open(root.parent_path(), FILE_DELETE_CHILD, "anchor-delete-child") && ok;
    ok = deny_open(root.parent_path(), WRITE_DAC, "anchor-write-dac") && ok;
    ok = deny_open(root.parent_path(), WRITE_OWNER, "anchor-write-owner") && ok;
    ok = deny_open(root.parent_path(), DELETE, "anchor-delete-open") && ok;
    const auto anchor = root.parent_path().parent_path();
    ok = deny_open(anchor, FILE_DELETE_CHILD, "provisioned-anchor-delete-child") && ok;
    ok = deny_open(anchor, WRITE_DAC, "provisioned-anchor-write-dac") && ok;
    ok = deny_open(anchor, WRITE_OWNER, "provisioned-anchor-write-owner") && ok;
    ok = deny_open(anchor, DELETE, "provisioned-anchor-delete-open") && ok;
    ok = deny_open(anchor.root_path(), FILE_DELETE_CHILD, "volume-root-delete-child") && ok;
    bool changed = DeleteFileW(target.c_str());
    ok &= denied("delete", changed, changed ? 0 : GetLastError());
    changed = MoveFileExW(target.c_str(), (root / L"moved").c_str(), 0);
    ok &= denied("rename", changed, changed ? 0 : GetLastError());
    changed = MoveFileExW(foreign.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
    ok &= denied("replace-same-bytes", changed, changed ? 0 : GetLastError());
    changed = MoveFileExW(root.c_str(), (root.parent_path() / (root.filename().wstring() + L"-moved")).c_str(), 0);
    ok &= denied("rename-parent", changed, changed ? 0 : GetLastError());
    changed = CreateHardLinkW((scratch / L"alias").c_str(), target.c_str(), nullptr);
    // NTFS can allow a read-only alias. Record it and require the authority's link-count guard.
    const auto aliasError = changed ? 0 : GetLastError();
    std::cout << "hardlink ok=" << changed << " win32=" << aliasError << std::endl;
    if (changed) {
        ok &= deny_open(scratch / L"alias", FILE_WRITE_DATA, "alias-write");
        if (!DeleteFileW((scratch / L"alias").c_str())) fail("remove fixture alias");
    }
    return ok;
}

bool race_peer(const fs::path& root, const fs::path& scratch)
{
    const auto target = root / L"target";
    const auto foreign = scratch / L"foreign";
    std::cout << "READY" << std::endl;
    await(root / L"go");
    for (unsigned attempt = 0; attempt < 30; ++attempt) {
        if (!deny_open(target, FILE_WRITE_DATA, "race-write")) return false;
        const bool changed = MoveFileExW(foreign.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (!denied("race-replace", changed, changed ? 0 : GetLastError())) return false;
        Sleep(1);
    }
    emit("RACE_FINAL", identity(open(target, FILE_READ_ATTRIBUTES)));
    return true;
}

void reader(const fs::path& root)
{
    const auto initial = open(root / L"target", GENERIC_READ);
    const auto oldId = identity(initial);
    emit("READER_OLD", oldId);
    std::cout << "READY" << std::endl;
    for (unsigned attempt = 0; attempt < 3000; ++attempt) {
        const auto current = open(root / L"target", GENERIC_READ);
        const auto id = identity(current, false, true);
        if (!same(oldId, id)) {
            emit("READER_NEW", id);
            // The retained read handle still addresses the original object.
            // FileIdInfo is enough here because the original may now be unlinked.
            FILE_ID_INFO retained{};
            if (!GetFileInformationByHandleEx(initial.value, FileIdInfo, &retained, sizeof(retained))
                || !same(oldId, retained)) fail("reader handle changed");
            return;
        }
        Sleep(1);
    }
    fail("reader did not observe replacement", WAIT_TIMEOUT);
}

void mapped_peer(const fs::path& root)
{
    const auto file = open(root / L"target", GENERIC_READ | GENERIC_WRITE);
    if (!file.ok()) fail("preexisting open");
    Handle mapping(CreateFileMappingW(file.value, nullptr, PAGE_READWRITE, 0, 0, nullptr));
    if (!mapping.ok()) fail("CreateFileMapping");
    auto* bytes = static_cast<char*>(MapViewOfFile(mapping.value, FILE_MAP_WRITE, 0, 0, 1));
    if (!bytes) fail("MapViewOfFile");
    std::cout << "READY" << std::endl;
    await(root / L"go");
    const bool freshDenied = deny_open(root / L"target", FILE_WRITE_DATA, "fresh-write-after-revoke");
    *bytes = 'X';
    if (!FlushViewOfFile(bytes, 1)) fail("FlushViewOfFile");
    if (!UnmapViewOfFile(bytes)) fail("UnmapViewOfFile");
    const char second = 'Y';
    LARGE_INTEGER offset{};
    offset.QuadPart = 1;
    if (!SetFilePointerEx(file.value, offset, nullptr, FILE_BEGIN))
        fail("seek prior handle");
    DWORD written = 0;
    if (!WriteFile(file.value, &second, 1, &written, nullptr) || written != 1)
        fail("previously granted write");
    if (!FlushFileBuffers(file.value)) fail("flush previous handle");
    std::cout << "PREEXISTING_WRITE_AND_MAPPING_SUCCEEDED" << std::endl;
    if (!freshDenied) fail("revoked open remained possible", ERROR_ACCESS_DENIED);
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc != 5) fail("expected role, fixture, SID and scratch", ERROR_INVALID_PARAMETER);
        verify_token(argv[3]);
        const fs::path root = argv[2];
        const std::wstring_view role = argv[1];
        if (role == L"peer") return peer(root, argv[4]) ? 0 : 1;
        if (role == L"race") return race_peer(root, argv[4]) ? 0 : 1;
        if (role == L"reader") reader(root);
        else if (role == L"inspect") emit("TARGET", identity(open(root / L"target", FILE_READ_ATTRIBUTES)));
        else if (role == L"map") mapped_peer(root);
        else if (role == L"replace" || role == L"reject" || role == L"hold-after" || role == L"inject") replace(root, role);
        else fail("unknown role", ERROR_INVALID_PARAMETER);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
