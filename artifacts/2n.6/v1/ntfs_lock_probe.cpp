// Standalone NTFS diagnostic. Every mutable object belongs to a fresh fixture.
#include <windows.h>
#include <winioctl.h>
#include <winternl.h>
#include <ktmw32.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifndef _M_X64
#error Build this diagnostic for MSVC x64.
#endif

namespace
{
namespace fs = std::filesystem;
constexpr DWORD shares = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr DWORD stage_access = GENERIC_READ | GENERIC_WRITE | DELETE;
constexpr DWORD checkpoint_timeout = 1500;
constexpr DWORD peer_timeout = 8000;
constexpr DWORD case_timeout = 24000;
constexpr DWORD simulated_crash = 73;
constexpr std::string_view original_bytes = "approved original\n";
constexpr std::string_view new_bytes = "approved stage\n";
constexpr std::string_view foreign_bytes = "competing file\n";

struct Handle
{
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            value = std::exchange(other.value, nullptr);
        }
        return *this;
    }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
    void reset()
    {
        if (*this)
            CloseHandle(value);
        value = nullptr;
    }
};

[[noreturn]] void fail(const char* api, DWORD error = GetLastError())
{
    throw std::system_error(static_cast<int>(error), std::system_category(), api);
}

template<class Function>
Function nt(const char* name)
{
    const auto address = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), name);
    if (!address)
        fail(name);
    return reinterpret_cast<Function>(address);
}

std::string utf8(std::wstring_view value)
{
    if (value.empty())
        return {};
    const auto count = static_cast<int>(value.size());
    const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        count, nullptr, 0, nullptr, nullptr);
    if (!size)
        fail("WideCharToMultiByte");
    std::string result(static_cast<std::size_t>(size), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), count,
            result.data(), size, nullptr, nullptr))
        fail("WideCharToMultiByte");
    return result;
}

std::string hex(unsigned long long value, int width = 8)
{
    std::ostringstream result;
    result << std::hex << std::setfill('0') << std::setw(width) << value;
    return result.str();
}

std::string json(std::string_view value)
{
    std::string result = "\"";
    for (unsigned char ch : value)
    {
        if (ch == '"' || ch == '\\')
        {
            result += '\\';
            result += static_cast<char>(ch);
        }
        else if (ch < 32)
            result += "\\u" + hex(ch, 4);
        else
            result += static_cast<char>(ch);
    }
    return result + '"';
}

struct Log
{
    std::ofstream machine;
    std::ofstream human;
    std::string test;
    std::string actor;
    unsigned sequence = 0;

    Log(const fs::path& directory, const std::string& id, const std::string& role)
        : machine(directory / (role + ".jsonl"), std::ios::binary | std::ios::app),
          human(directory / (role + ".txt"), std::ios::binary | std::ios::app),
          test(id), actor(role)
    {
        machine.exceptions(std::ios::badbit | std::ios::failbit);
        human.exceptions(std::ios::badbit | std::ios::failbit);
    }

    void event(std::string_view operation, std::string_view detail, std::string fields = {})
    {
        FILETIME filetime{};
        GetSystemTimePreciseAsFileTime(&filetime);
        const auto timestamp = (static_cast<unsigned long long>(filetime.dwHighDateTime) << 32)
            | filetime.dwLowDateTime;
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        ++sequence;
        machine << "{\"test_id\":" << json(test) << ",\"actor\":" << json(actor)
            << ",\"pid\":" << GetCurrentProcessId() << ",\"sequence\":" << sequence
            << ",\"utc_filetime\":" << timestamp << ",\"qpc\":" << qpc.QuadPart
            << ",\"operation\":" << json(operation) << ",\"detail\":" << json(detail)
            << fields << "}" << std::endl;
        human << qpc.QuadPart << " " << test << " " << actor << "/" << GetCurrentProcessId()
            << " #" << sequence << " " << operation << " " << detail << fields << std::endl;
    }
};

struct Call
{
    bool ok = false;
    DWORD error = 0;
    std::optional<DWORD> native;
    std::optional<DWORD> iosb;
    std::optional<DWORD> last_error;

    static Call win(BOOL ok, DWORD last)
    {
        return {ok != FALSE, ok ? 0u : last, {}, {}, last};
    }

    void report(Log& log, std::string_view api, std::string_view parameters) const
    {
        log.event(api, parameters, std::string(",\"ok\":") + (ok ? "true" : "false")
            + ",\"win32\":" + std::to_string(error)
            + ",\"get_last_error\":" + (last_error ? std::to_string(*last_error) : "null")
            + ",\"ntstatus\":" + (native ? json("0x" + hex(*native)) : "null")
            + ",\"iosb_status\":" + (iosb ? json("0x" + hex(*iosb)) : "null"));
    }
};

template<class Invoke>
Call win_call(Invoke invoke)
{
    SetLastError(ERROR_SUCCESS);
    const BOOL okay = invoke();
    const auto error = GetLastError();
    return Call::win(okay, error);
}

std::string win_class(DWORD error)
{
    switch (error)
    {
    case ERROR_SUCCESS: return "success";
    case ERROR_SHARING_VIOLATION: return "sharing_violation";
    case ERROR_TRANSACTIONAL_CONFLICT: return "transactional_conflict";
    case ERROR_NOT_SUPPORTED:
    case ERROR_INVALID_FUNCTION:
    case ERROR_CALL_NOT_IMPLEMENTED:
    case ERROR_TRANSACTIONS_UNSUPPORTED_REMOTE:
    case ERROR_RM_NOT_ACTIVE: return "unavailable";
    case ERROR_OPLOCK_NOT_GRANTED: return "oplock_not_granted";
    case ERROR_ACCESS_DENIED: return "access_denied";
    case ERROR_INVALID_PARAMETER: return "invalid_parameter";
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: return "name_collision";
    default: return "other_error";
    }
}

Handle open_file(const fs::path& path, DWORD access, DWORD share = shares,
    DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT, DWORD disposition = OPEN_EXISTING)
{
    return Handle(CreateFileW(path.c_str(), access, share, nullptr, disposition, flags, nullptr));
}

struct Identity
{
    DWORD error = 0;
    std::string id;

    bool present() const { return !id.empty(); }
    bool missing() const { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }
};

Identity identity(const Handle& handle)
{
    FILE_ID_INFO info{};
    if (!GetFileInformationByHandleEx(handle.value, FileIdInfo, &info, sizeof(info)))
        return {GetLastError(), {}};
    std::string id = hex(info.VolumeSerialNumber, 16) + ":";
    for (const auto byte : info.FileId.Identifier)
        id += hex(byte, 2);
    return {0, id};
}

Identity identity(const fs::path& path)
{
    const auto handle = open_file(path, FILE_READ_ATTRIBUTES);
    return handle ? identity(handle) : Identity{GetLastError(), {}};
}

void record_identity(Log& log, std::string_view phase, const char* name, const Identity& id)
{
    log.event("identity", phase, ",\"name\":" + json(name)
        + ",\"file_id\":" + (id.present() ? json(id.id) : "null")
        + ",\"win32\":" + std::to_string(id.error));
}

struct View
{
    Identity target;
    Identity stage;
    Identity old;
    Identity foreign;
    Identity backup;
};

View snapshot(Log& log, const fs::path& directory, std::string_view phase)
{
    View view{identity(directory / L"target"), identity(directory / L"stage"),
        identity(directory / L"old"), identity(directory / L"foreign"),
        identity(directory / L"backup")};
    record_identity(log, phase, "target", view.target);
    record_identity(log, phase, "stage", view.stage);
    record_identity(log, phase, "old", view.old);
    record_identity(log, phase, "foreign", view.foreign);
    record_identity(log, phase, "backup", view.backup);
    return view;
}

bool same(const Identity& left, const Identity& right)
{
    return left.present() && left.id == right.id;
}

std::optional<std::string> content(const Handle& handle)
{
    LARGE_INTEGER start{};
    std::array<char, 128> bytes{};
    DWORD count = 0;
    if (!SetFilePointerEx(handle.value, start, nullptr, FILE_BEGIN)
        || !ReadFile(handle.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr)
        || count == bytes.size())
        return std::nullopt;
    return std::string(bytes.data(), count);
}

bool content_is(const Handle& file, std::string_view expected)
{
    const auto read = content(file);
    return read && std::string_view(*read) == expected;
}

bool content_is(const fs::path& path, std::string_view expected)
{
    const auto file = open_file(path, GENERIC_READ);
    return file && content_is(file, expected);
}

void make_file(const fs::path& path, std::string_view bytes)
{
    const auto file = open_file(path, GENERIC_WRITE, shares, FILE_FLAG_OPEN_REPARSE_POINT, CREATE_NEW);
    if (!file)
        fail("CreateFileW CREATE_NEW fixture");
    DWORD count = 0;
    if (!WriteFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr))
        fail("WriteFile fixture");
    if (count != bytes.size())
        throw std::runtime_error("short fixture write");
    if (!FlushFileBuffers(file.value))
        fail("FlushFileBuffers fixture");
}

Handle pin_directory(const fs::path& directory)
{
    auto pin = open_file(directory, FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS);
    if (!pin)
        fail("CreateFileW directory pin");
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(pin.value, FileAttributeTagInfo, &info, sizeof(info)))
        fail("FileAttributeTagInfo directory");
    if (!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        || (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("directory required, reparse points forbidden");
    return pin;
}

std::wstring token()
{
    GUID id{};
    if (FAILED(CoCreateGuid(&id)))
        throw std::runtime_error("CoCreateGuid failed");
    std::array<wchar_t, 40> buffer{};
    if (!StringFromGUID2(id, buffer.data(), static_cast<int>(buffer.size())))
        throw std::runtime_error("StringFromGUID2 failed");
    return buffer.data();
}

struct Environment
{
    std::string build;
    std::string volume;
};

Environment validate(const fs::path& root)
{
    using Version = LONG (WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW os{};
    os.dwOSVersionInfoSize = sizeof(os);
    if (nt<Version>("RtlGetVersion")(&os) != 0 || os.dwMajorVersion != 10)
        throw std::runtime_error("Windows 10 or 11 required");
    SYSTEM_INFO machine{};
    GetNativeSystemInfo(&machine);
    if (machine.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64)
        throw std::runtime_error("native Windows x64 required");

    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))
        fail("OpenProcessToken");
    Handle user(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!GetTokenInformation(user.value, TokenElevation, &elevation, sizeof(elevation), &size))
        fail("GetTokenInformation");
    if (elevation.TokenIsElevated)
        throw std::runtime_error("launch as a normal non-elevated user");

    for (auto current = root; !current.empty(); current = current.parent_path())
    {
        const auto attributes = GetFileAttributesW(current.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
            fail("GetFileAttributesW fixture ancestor");
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("fixture ancestors must be plain directories");
        if (current == current.parent_path())
            break;
    }
    std::array<wchar_t, MAX_PATH> volume{};
    std::array<wchar_t, MAX_PATH> format{};
    DWORD serial = 0;
    if (!GetVolumePathNameW(root.c_str(), volume.data(), static_cast<DWORD>(volume.size())))
        fail("GetVolumePathNameW");
    if (GetDriveTypeW(volume.data()) != DRIVE_FIXED)
        throw std::runtime_error("fixed local volume required");
    if (!GetVolumeInformationW(volume.data(), nullptr, 0, &serial, nullptr, nullptr,
            format.data(), static_cast<DWORD>(format.size())))
        fail("GetVolumeInformationW");
    if (std::wstring_view(format.data()) != L"NTFS")
        throw std::runtime_error("NTFS required");
    return {std::to_string(os.dwMajorVersion) + "." + std::to_string(os.dwMinorVersion)
        + "." + std::to_string(os.dwBuildNumber), hex(serial)};
}

void record_environment(Log& log, const Environment& env)
{
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    log.event("environment", "native x64; non-elevated; NTFS",
        ",\"windows_version\":" + json(env.build) + ",\"filesystem\":\"NTFS\",\"volume\":"
            + json(env.volume) + ",\"msvc\":" + std::to_string(_MSC_FULL_VER)
            + ",\"qpc_frequency\":" + std::to_string(frequency.QuadPart));
}

Call rename_file(const Handle& source, const Handle& parent, std::wstring_view name, bool replace)
{
    using SetInformation = NTSTATUS (NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
    using Convert = ULONG (NTAPI*)(NTSTATUS);
    static const auto set = nt<SetInformation>("NtSetInformationFile");
    static const auto convert = nt<Convert>("RtlNtStatusToDosError");
    struct Rename
    {
        ULONG flags;
        HANDLE root;
        ULONG length;
        wchar_t name[32];
    } request{};
    if (name.size() > std::size(request.name))
        throw std::invalid_argument("fixture name too long");
    request.flags = replace ? 3u : 0u;
    request.root = parent.value;
    request.length = static_cast<ULONG>(name.size() * sizeof(wchar_t));
    std::copy(name.begin(), name.end(), request.name);
    IO_STATUS_BLOCK ios{};
    constexpr NTSTATUS pending = 0x103;
    const auto returned = set(source.value, &ios, &request,
        static_cast<ULONG>(offsetof(Rename, name) + request.length), replace ? 65u : 10u);
    auto outcome = returned;
    if (returned == pending)
    {
        // Keep the stack request and IOSB alive until completion. The outer job
        // is the watchdog if a native call remains stuck.
        if (WaitForSingleObject(source.value, INFINITE) != WAIT_OBJECT_0)
            std::terminate();
        outcome = ios.Status;
    }
    return {outcome >= 0, outcome >= 0 ? 0u : convert(outcome),
        static_cast<DWORD>(returned), static_cast<DWORD>(ios.Status), {}};
}

Call tested_rename(Log& log, const Handle& source, const Handle& parent,
    std::wstring_view name, bool replace)
{
    const std::string args = "destination=" + utf8(name)
        + (replace ? " class=65 flags=0x03" : " class=10 flags=0x00");
    log.event("rename_enter", args);
    const auto result = rename_file(source, parent, name, replace);
    result.report(log, "NtSetInformationFile", args);
    return result;
}

struct Barriers
{
    Handle ready, start, entered, execute, done, succeeded, finish;

    Barriers(const std::wstring& key, bool create)
        : ready(event(key, L"ready", create)), start(event(key, L"start", create)),
          entered(event(key, L"entered", create)), execute(event(key, L"execute", create)),
          done(event(key, L"done", create)),
          succeeded(event(key, L"succeeded", create)), finish(event(key, L"finish", create))
    {}

    static Handle event(const std::wstring& key, const wchar_t* name, bool create)
    {
        const auto full = L"Local\\SyncToyNtfsProbe-" + key + L"-" + name;
        Handle result(create ? CreateEventW(nullptr, TRUE, FALSE, full.c_str())
            : OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, full.c_str()));
        const auto error = GetLastError();
        if (!result || (create && error == ERROR_ALREADY_EXISTS))
            fail("fixture barrier event", error);
        return result;
    }
};

DWORD wait(const Handle& handle, DWORD timeout)
{
    const auto value = WaitForSingleObject(handle.value, timeout);
    if (value == WAIT_FAILED)
        fail("WaitForSingleObject");
    return value;
}

void signal(Log& log, const Handle& handle, std::string_view name)
{
    log.event("barrier_release", name);
    if (!SetEvent(handle.value))
        fail("SetEvent");
}

void require_event(Log& log, const Handle& handle, std::string_view name)
{
    if (wait(handle, peer_timeout) != WAIT_OBJECT_0)
    {
        log.event("timeout", name);
        throw std::runtime_error("barrier timeout: " + std::string(name));
    }
    log.event("barrier_observed", name);
}

struct Process
{
    Handle process;
    Handle thread;
};

Process spawn(const std::vector<std::wstring>& args, bool suspended = false)
{
    std::array<wchar_t, 32768> executable{};
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length == executable.size())
        fail("GetModuleFileNameW");
    std::wstring command = L"\"" + std::wstring(executable.data(), length) + L"\"";
    for (const auto& arg : args)
        command += L" \"" + arg + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.data(), command.data(), nullptr, nullptr, FALSE,
            suspended ? CREATE_SUSPENDED : 0, nullptr, nullptr, &startup, &process))
        fail("CreateProcessW");
    return {Handle(process.hProcess), Handle(process.hThread)};
}

enum class Action { rename, erase, replace, same, fill, fill_same, race_fill, write_target, write_old, erase_old };
enum class Family { txf, oplock, exchange };
enum class Guard { writer, reader, none, r, rh, rw, rwh, level1, level2, batch, filter, dir_r, dir_rh, both };
enum class End { commit, rollback, normal, crash_before, crash_middle, crash_after };

struct Case
{
    std::wstring name;
    Family family;
    Guard guard;
    Action action;
    End end;
};

std::vector<Case> matrix()
{
    std::vector<Case> cases;
    const std::array actions{std::pair{L"rename", Action::rename}, std::pair{L"delete", Action::erase},
        std::pair{L"replace", Action::replace}, std::pair{L"same", Action::same},
        std::pair{L"write", Action::write_target}};
    for (const auto& [label, guard] : {std::pair{L"writer", Guard::writer},
             std::pair{L"reader", Guard::reader}, std::pair{L"control", Guard::none}})
        for (const auto& [action, kind] : actions)
            for (const auto end : {End::commit, End::rollback})
            {
                if (guard == Guard::none && end == End::rollback)
                    continue;
                cases.push_back({std::wstring(L"txf-") + label + L"-" + action
                    + (end == End::commit ? L"-commit" : L"-rollback"), Family::txf, guard, kind, end});
            }
    for (const auto& [label, guard] : {std::pair{L"r", Guard::r}, std::pair{L"rh", Guard::rh},
             std::pair{L"rw", Guard::rw}, std::pair{L"rwh", Guard::rwh},
             std::pair{L"level1", Guard::level1}, std::pair{L"level2", Guard::level2},
             std::pair{L"batch", Guard::batch}, std::pair{L"filter", Guard::filter},
             std::pair{L"dir-r", Guard::dir_r}, std::pair{L"dir-rh", Guard::dir_rh},
             std::pair{L"file-and-dir-rh", Guard::both}})
        for (const auto& [action, kind] : actions)
            cases.push_back({std::wstring(L"oplock-") + label + L"-" + action,
                Family::oplock, guard, kind, End::normal});
    for (const auto& [label, action] : {std::pair{L"replace-before", Action::replace},
             std::pair{L"fill", Action::fill}, std::pair{L"fill-same", Action::fill_same},
             std::pair{L"race", Action::race_fill}, std::pair{L"write-old", Action::write_old},
             std::pair{L"delete-old", Action::erase_old}})
        cases.push_back({std::wstring(L"exchange-") + label, Family::exchange, Guard::none, action, End::normal});
    for (const auto& [label, end] : {std::pair{L"before", End::crash_before},
             std::pair{L"middle", End::crash_middle}, std::pair{L"after", End::crash_after}})
        cases.push_back({std::wstring(L"exchange-crash-") + label, Family::exchange, Guard::none, Action::fill, end});
    return cases;
}

Case find_case(std::wstring_view id)
{
    for (const auto& test : matrix())
        if (test.name == id)
            return test;
    throw std::runtime_error("unknown test ID");
}

bool same_bytes(Action action)
{
    return action == Action::same || action == Action::fill_same;
}

bool uses_foreign_source(Action action)
{
    return action == Action::replace || action == Action::same
        || action == Action::fill || action == Action::fill_same || action == Action::race_fill;
}

Call compete(Log& log, const fs::path& directory, const Handle& parent, Action action)
{
    if (action == Action::erase || action == Action::erase_old)
    {
        const auto path = directory / (action == Action::erase ? L"target" : L"old");
        const auto result = win_call([&] { return DeleteFileW(path.c_str()); });
        result.report(log, "DeleteFileW", utf8(path.filename().native()));
        return result;
    }

    const bool foreign = uses_foreign_source(action);
    const auto name = foreign ? L"foreign" : action == Action::write_old ? L"old" : L"target";
    const bool write = action == Action::write_old || action == Action::write_target;
    const auto access = write ? GENERIC_WRITE : stage_access;
    SetLastError(ERROR_SUCCESS);
    const auto source = open_file(directory / name, access);
    const auto error = GetLastError();
    const auto opened = Call::win(source ? TRUE : FALSE, error);
    opened.report(log, "CreateFileW", utf8(name) + " access=0x" + hex(access) + " share=0x" + hex(shares));
    if (!source)
        return opened;
    record_identity(log, "competing source handle", "source", identity(source));
    if (write)
    {
        DWORD count = 0;
        const auto result = win_call([&] { return WriteFile(source.value,
            foreign_bytes.data(), static_cast<DWORD>(foreign_bytes.size()), &count, nullptr); });
        result.report(log, "WriteFile", utf8(name) + " count=" + std::to_string(count));
        return result;
    }
    if (action == Action::rename)
        return tested_rename(log, source, parent, L"moved", false);
    return tested_rename(log, source, parent, L"target", action == Action::replace || action == Action::same);
}

int run_peer(const Case& test, const fs::path& directory, const std::wstring& key)
{
    Barriers barriers(key, false);
    const auto parent = pin_directory(directory);
    Log log(directory, utf8(test.name), "peer");
    record_environment(log, validate(directory));
    record_identity(log, "pinned parent", "directory", identity(parent));
    signal(log, barriers.ready, "peer_ready");
    require_event(log, barriers.start, "begin_competition");
    snapshot(log, directory, "peer_before_call");
    signal(log, barriers.entered, "peer_ready_to_call");
    require_event(log, barriers.execute, "enter_competing_api");
    log.event("peer_api_enter", "released from call barrier");
    const auto result = compete(log, directory, parent, test.action);
    log.event("peer_result", win_class(result.error));
    if (result.ok)
        signal(log, barriers.succeeded, "peer_mutation_succeeded");
    signal(log, barriers.done, "peer_call_returned");
    snapshot(log, directory, "peer_after_call");
    require_event(log, barriers.finish, "own_operation_finished");
    snapshot(log, directory, "peer_final");
    return 0;
}

struct Peer
{
    Barriers barriers;
    Process process;

    Peer(const Case& test, const fs::path& directory, const std::wstring& key, Log& log)
        : barriers(key, true), process(spawn({L"--peer", directory.native(), test.name, key}))
    {
        require_event(log, barriers.ready, "peer_ready");
    }

    void begin(Log& log, bool defer_api = false)
    {
        signal(log, barriers.start, "begin_competition");
        require_event(log, barriers.entered, "peer_ready_to_call");
        if (!defer_api)
            release(log);
    }

    void release(Log& log) { signal(log, barriers.execute, "enter_competing_api"); }

    bool completed() const { return wait(barriers.done, 0) == WAIT_OBJECT_0; }
    bool succeeded() const { return wait(barriers.succeeded, 0) == WAIT_OBJECT_0; }

    void finish(Log& log)
    {
        signal(log, barriers.finish, "own_operation_finished");
        require_event(log, process.process, "peer_process_exit");
        DWORD code = 0;
        if (!GetExitCodeProcess(process.process.value, &code) || code)
            throw std::runtime_error("peer process failed");
    }
};

bool observation_complete(const View& view)
{
    const auto known = [](const Identity& id) { return id.present() || id.missing(); };
    return known(view.target) && known(view.stage) && known(view.old)
        && known(view.foreign) && view.backup.present();
}

void verdict(Log& log, std::string_view status, const Call& own, bool peer_success,
    bool own_target, bool backup, bool gap, bool conclusive, bool peer_before_own, Action action)
{
    const auto boolean = [](bool value) { return value ? "true" : "false"; };
    const bool writes = action == Action::write_target || action == Action::write_old;
    const bool moves_target = action == Action::rename || action == Action::erase || uses_foreign_source(action);
    log.event("assessment", status, std::string(",\"own_success\":") + boolean(own.ok)
        + ",\"peer_success\":" + boolean(peer_success) + ",\"target_has_stage_id\":" + boolean(own_target)
        + ",\"backup_unchanged\":" + boolean(backup) + ",\"visible_gap\":" + boolean(gap)
        + ",\"peer_finished_before_own\":" + boolean(peer_before_own)
        + ",\"foreign_write_succeeded\":" + (writes ? boolean(peer_success) : "null")
        + ",\"foreign_target_name_operation_succeeded\":" + (moves_target ? boolean(peer_success) : "null")
        + ",\"foreign_file_installed\":" + (uses_foreign_source(action) ? boolean(peer_success) : "null")
        + ",\"evidence_complete\":" + boolean(conclusive)
        + ",\"safety_requirement_demonstrated\":false");
}

bool verified_backup(const fs::path& directory, const View& baseline, const View& final)
{
    return same(baseline.backup, final.backup) && content_is(directory / L"backup", original_bytes);
}

Handle tx_file(const fs::path& name, const Handle& tx, DWORD access, Log& log)
{
    SetLastError(ERROR_SUCCESS);
    auto handle = Handle(CreateFileTransactedW(name.c_str(), access, shares, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr, tx.value, nullptr, nullptr));
    const auto error = GetLastError();
    Call::win(handle ? TRUE : FALSE, error).report(log, "CreateFileTransactedW",
        utf8(name.filename().native()) + " access=0x" + hex(access) + " share=0x" + hex(shares));
    if (!handle)
        log.event("transactional_open_result", win_class(error));
    return handle;
}

void tx_view(Log& log, const fs::path& directory, const Handle& tx, std::string_view phase)
{
    const auto handle = tx_file(directory / L"target", tx, FILE_READ_ATTRIBUTES, log);
    const auto id = handle ? identity(handle) : Identity{};
    record_identity(log, phase, "target_transaction_view", id);
}

int tx_case(Log& log, const Case& test, const fs::path& directory, const Handle& parent,
    const std::wstring& key, const View& baseline)
{
    const bool transacted = test.guard != Guard::none;
    Handle tx;
    Handle target;
    if (transacted)
    {
        SetLastError(ERROR_SUCCESS);
        tx = Handle(CreateTransaction(nullptr, nullptr, 0, 0, 0, case_timeout, nullptr));
        const auto error = GetLastError();
        Call::win(tx ? TRUE : FALSE, error).report(log, "CreateTransaction", "timeout bounded");
        if (!tx)
        {
            log.event("assessment", win_class(error));
            return 2;
        }
        const DWORD access = test.guard == Guard::writer ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
        target = tx_file(directory / L"target", tx, access, log);
        if (!target)
        {
            log.event("assessment", "transactional target could not be opened");
            const auto rollback = win_call([&] { return RollbackTransaction(tx.value); });
            rollback.report(log, "RollbackTransaction", "transactional target open failed");
            return 2;
        }
        const auto locked = identity(target);
        record_identity(log, "after transactional open", "locked_target", locked);
        if (!same(locked, baseline.target) || !content_is(target, original_bytes))
            throw std::runtime_error("transacted handle differs from fixture original");
    }

    Handle stage;
    if (!transacted)
    {
        stage = open_file(directory / L"stage", stage_access);
        if (!stage)
            fail("CreateFileW stage");
        record_identity(log, "control stage", "stage_handle", identity(stage));
    }

    Peer peer(test, directory, key, log);
    peer.begin(log);
    const bool returned_early = wait(peer.barriers.done, checkpoint_timeout) == WAIT_OBJECT_0;
    bool foreign_before_finalization = false;
    log.event("competition_checkpoint", returned_early ? "peer returned" : "peer pending or unscheduled");
    const auto before = snapshot(log, directory, "outside_before_own_rename");
    if (transacted)
        tx_view(log, directory, tx, "inside_before_own_rename");

    Call own;
    Call end;
    if (transacted)
    {
        log.event("rename_enter", "MoveFileTransactedW stage->target flags=MOVEFILE_REPLACE_EXISTING");
        own = win_call([&] { return MoveFileTransactedW((directory / L"stage").c_str(),
            (directory / L"target").c_str(), nullptr, nullptr, MOVEFILE_REPLACE_EXISTING, tx.value); });
        own.report(log, "MoveFileTransactedW", "stage->target flags=MOVEFILE_REPLACE_EXISTING");
        tx_view(log, directory, tx, "inside_before_finalization");
        snapshot(log, directory, "outside_before_finalization");
        foreign_before_finalization = peer.succeeded();
        log.event("transaction_checkpoint", "external success checked before transaction finalization",
            std::string(",\"foreign_succeeded_before_finalize\":")
                + (foreign_before_finalization ? "true" : "false"));
        const bool commit = own.ok && test.end == End::commit;
        end = commit ? win_call([&] { return CommitTransaction(tx.value); })
            : win_call([&] { return RollbackTransaction(tx.value); });
        end.report(log, commit ? "CommitTransaction" : "RollbackTransaction",
            commit ? "commit" : "rollback (requested or own rename failed)");
        record_identity(log, "transaction finalized; original handle retained", "locked_target", identity(target));
        target.reset();
    }
    else
        own = tested_rename(log, stage, parent, L"target", true);
    stage.reset();
    peer.finish(log);
    const auto final = snapshot(log, directory, "after_finalization");
    const bool backup = verified_backup(directory, baseline, final);
    const bool own_target = same(baseline.stage, final.target);
    const auto result = peer.succeeded() && (returned_early || foreign_before_finalization)
        ? "foreign_operation_completed_before_own_commit"
        : !own.ok ? win_class(own.error) : transacted && !end.ok ? "finalization_failed"
        : transacted && test.end == End::rollback ? "rollback_observed" : "rename_completed";
    const bool evidence = returned_early && observation_complete(before) && observation_complete(final);
    verdict(log, result, own, peer.succeeded(), own_target, backup, before.target.missing(), evidence, returned_early, test.action);
    const bool final_expected = (test.end == End::rollback && same(final.target, baseline.target))
        || (test.end == End::commit && own_target);
    const bool foreign_early = peer.succeeded() && (returned_early || foreign_before_finalization);
    return own.ok && backup && evidence && final_expected && !foreign_early && (!transacted || end.ok) ? 0 : 2;
}

struct Oplock
{
    Handle object;
    Handle notification;
    Handle ack_event;
    OVERLAPPED request{};
    OVERLAPPED ack{};
    REQUEST_OPLOCK_INPUT_BUFFER input{};
    REQUEST_OPLOCK_OUTPUT_BUFFER output{};
    REQUEST_OPLOCK_INPUT_BUFFER ack_input{};
    REQUEST_OPLOCK_OUTPUT_BUFFER ack_output{};
    DWORD code = 0;
    bool modern = false;
    bool requested = false;
    bool pending = false;
    bool ack_pending = false;
    bool break_seen = false;
    bool needs_ack = false;
    DWORD legacy_information = 0;

    static DWORD control(Guard guard)
    {
        switch (guard)
        {
        case Guard::level1: return FSCTL_REQUEST_OPLOCK_LEVEL_1;
        case Guard::level2: return FSCTL_REQUEST_OPLOCK_LEVEL_2;
        case Guard::batch: return FSCTL_REQUEST_BATCH_OPLOCK;
        case Guard::filter: return FSCTL_REQUEST_FILTER_OPLOCK;
        default: return FSCTL_REQUEST_OPLOCK;
        }
    }

    static DWORD level(Guard guard)
    {
        switch (guard)
        {
        case Guard::r:
        case Guard::dir_r: return OPLOCK_LEVEL_CACHE_READ;
        case Guard::rw: return OPLOCK_LEVEL_CACHE_READ | OPLOCK_LEVEL_CACHE_WRITE;
        case Guard::rwh: return OPLOCK_LEVEL_CACHE_READ | OPLOCK_LEVEL_CACHE_WRITE | OPLOCK_LEVEL_CACHE_HANDLE;
        default: return OPLOCK_LEVEL_CACHE_READ | OPLOCK_LEVEL_CACHE_HANDLE;
        }
    }

    Oplock(Log& log, const fs::path& path, Guard guard, bool directory)
        : notification(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          ack_event(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          code(control(guard)), modern(code == FSCTL_REQUEST_OPLOCK)
    {
        if (!notification || !ack_event)
            fail("CreateEventW oplock");
        const DWORD access = directory ? FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES
            : guard == Guard::filter ? FILE_READ_ATTRIBUTES : GENERIC_READ;
        const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OVERLAPPED
            | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0u);
        SetLastError(ERROR_SUCCESS);
        object = open_file(path, access, shares, flags);
        const auto open_error = GetLastError();
        Call::win(object ? TRUE : FALSE, open_error).report(log, "CreateFileW oplock",
            std::string(directory ? "directory" : "target") + " access=0x" + hex(access)
                + " share=0x" + hex(shares) + " flags=0x" + hex(flags));
        if (!object)
            return;

        request.hEvent = notification.value;
        ack.hEvent = ack_event.value;
        input.StructureVersion = REQUEST_OPLOCK_CURRENT_VERSION;
        input.StructureLength = static_cast<USHORT>(sizeof(input));
        input.RequestedOplockLevel = modern ? level(guard) : 0;
        input.Flags = REQUEST_OPLOCK_INPUT_FLAG_REQUEST;
        output.StructureVersion = REQUEST_OPLOCK_CURRENT_VERSION;
        output.StructureLength = static_cast<USHORT>(sizeof(output));

        record_identity(log, "before oplock request", directory ? "directory" : "target", identity(object));
        const auto result = win_call([&] { return DeviceIoControl(object.value, code,
            modern ? &input : nullptr, modern ? static_cast<DWORD>(sizeof(input)) : 0,
            modern ? &output : nullptr, modern ? static_cast<DWORD>(sizeof(output)) : 0,
            nullptr, &request); });
        // A grant leaves this IRP pending until the oplock breaks.
        pending = result.error == ERROR_IO_PENDING;
        requested = pending;
        result.report(log, "DeviceIoControl request", "code=0x" + hex(code) + " level=0x"
            + hex(input.RequestedOplockLevel) + (directory ? " directory" : " file"));
        log.event("oplock_grant", pending ? "request pending per FSCTL contract"
            : result.ok ? "completed synchronously; grant not established" : win_class(result.error));
    }

    Oplock(const Oplock&) = delete;
    Oplock& operator=(const Oplock&) = delete;
    ~Oplock() { close(); }

    void collect(Log& log)
    {
        if (!pending || wait(notification, 0) != WAIT_OBJECT_0)
            return;
        DWORD bytes = 0;
        const auto result = win_call([&] { return GetOverlappedResult(object.value, &request, &bytes, FALSE); });
        if (result.error == ERROR_IO_INCOMPLETE)
            return;
        pending = false;
        break_seen = result.ok;
        legacy_information = bytes;
        needs_ack = result.ok && (modern ? (output.Flags & REQUEST_OPLOCK_OUTPUT_FLAG_ACK_REQUIRED) != 0
            : code != FSCTL_REQUEST_OPLOCK_LEVEL_2);
        auto completed = result;
        completed.iosb = static_cast<DWORD>(request.Internal);
        completed.report(log, "GetOverlappedResult break", "bytes_or_legacy_information=" + std::to_string(bytes));
        log.event("oplock_break", result.ok ? "notification completed" : "completion error",
            ",\"old_level\":" + std::to_string(output.OriginalOplockLevel)
                + ",\"new_level\":" + std::to_string(output.NewOplockLevel)
                + ",\"flags\":" + std::to_string(output.Flags)
                + ",\"break_win32\":" + std::to_string(result.error)
                + ",\"share_mode\":" + std::to_string(output.ShareMode)
                + ",\"access_mode\":" + std::to_string(output.AccessMode)
                + ",\"ack_required\":" + (needs_ack ? "true" : "false"));
    }

    void acknowledge(Log& log)
    {
        if (!needs_ack)
            return;
        ack_input.StructureVersion = REQUEST_OPLOCK_CURRENT_VERSION;
        ack_input.StructureLength = static_cast<USHORT>(sizeof(ack_input));
        // Release all caching rights after the guarded observation.
        ack_input.RequestedOplockLevel = 0;
        ack_input.Flags = REQUEST_OPLOCK_INPUT_FLAG_ACK;
        ack_output.StructureVersion = REQUEST_OPLOCK_CURRENT_VERSION;
        ack_output.StructureLength = static_cast<USHORT>(sizeof(ack_output));
        constexpr DWORD broken_to_level_2 = 7; // FILE_OPLOCK_BROKEN_TO_LEVEL_2
        const DWORD ack_code = modern ? FSCTL_REQUEST_OPLOCK
            : legacy_information == broken_to_level_2
                ? FSCTL_OPLOCK_BREAK_ACK_NO_2 : FSCTL_OPLOCK_BREAK_ACKNOWLEDGE;
        const auto result = win_call([&] { return DeviceIoControl(object.value, ack_code,
            modern ? &ack_input : nullptr, modern ? static_cast<DWORD>(sizeof(ack_input)) : 0,
            modern ? &ack_output : nullptr, modern ? static_cast<DWORD>(sizeof(ack_output)) : 0,
            nullptr, &ack); });
        ack_pending = result.error == ERROR_IO_PENDING;
        result.report(log, "DeviceIoControl ACK", "code=0x" + hex(ack_code) + " requested_level=0");
    }

    void report_ack_completion(Log& log)
    {
        if (!ack_pending)
            return;
        DWORD bytes = 0;
        auto result = win_call([&] { return GetOverlappedResult(object.value, &ack, &bytes, FALSE); });
        if (result.error != ERROR_IO_INCOMPLETE)
        {
            ack_pending = false;
            result.iosb = static_cast<DWORD>(ack.Internal);
        }
        result.report(log, "GetOverlappedResult ACK", "pending ACK status before handle release");
    }

    void close() noexcept
    {
        if (!object)
            return;
        drain(request, pending);
        drain(ack, ack_pending);
        object.reset();
    }

    void drain(OVERLAPPED& operation, bool& outstanding) noexcept
    {
        if (!outstanding)
            return;
        // The controller bounds this process if a kernel request does not complete.
        CancelIoEx(object.value, &operation);
        DWORD bytes = 0;
        GetOverlappedResult(object.value, &operation, &bytes, TRUE);
        outstanding = false;
    }
};

int oplock_case(Log& log, const Case& test, const fs::path& directory, const Handle& parent,
    const std::wstring& key, const View& baseline)
{
    const auto stage = open_file(directory / L"stage", stage_access);
    Call own;
    if (!stage)
        fail("CreateFileW stage");
    record_identity(log, "stage before protection", "stage_handle", identity(stage));

    Peer peer(test, directory, key, log);
    const bool directory_only = test.guard == Guard::dir_r || test.guard == Guard::dir_rh;
    Oplock primary(log, directory_only ? directory : directory / L"target",
        test.guard == Guard::both ? Guard::rh : test.guard, directory_only);
    std::optional<Oplock> additional;
    if (test.guard == Guard::both)
        additional.emplace(log, directory, Guard::dir_rh, true);

    if (!primary.requested || (additional && !additional->requested))
    {
        log.event("assessment", "required oplock grant not established");
        // Peer remains at its barrier and the worker's job closes it on exit.
        return 2;
    }
    primary.collect(log);
    if (additional)
        additional->collect(log);
    if (primary.break_seen || !primary.pending
        || (additional && (additional->break_seen || !additional->pending)))
    {
        log.event("assessment", "oplock protection already changed before contention");
        return 2;
    }

    const auto collect = [&] {
        primary.collect(log);
        if (additional)
            additional->collect(log);
    };
    peer.begin(log);
    const auto observe_until = [&](const Handle& completed) {
        const auto deadline = GetTickCount64() + checkpoint_timeout;
        do
        {
            collect();
            if (wait(completed, 0) == WAIT_OBJECT_0)
                return true;
            Sleep(10);
        } while (GetTickCount64() < deadline);
        return false;
    };
    const bool peer_returned_first = observe_until(peer.barriers.done);
    log.event("checkpoint_before_own", peer_returned_first ? "peer returned" : "peer pending or unscheduled");

    const Handle own_done(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!own_done)
        fail("CreateEventW own completion");
    std::exception_ptr own_error;
    std::jthread own_thread([&] {
        try
        {
            Log own_log(directory, utf8(test.name), "rename");
            own_log.event("open_parameters", "stage access=0x" + hex(stage_access) + " share=0x" + hex(shares));
            own = tested_rename(own_log, stage, parent, L"target", true);
        }
        catch (...)
        {
            own_error = std::current_exception();
        }
        SetEvent(own_done.value);
    });

    const bool own_returned_held = observe_until(own_done);
    const bool peer_returned_held = peer.completed();
    const bool peer_succeeded_held = peer.succeeded();
    const bool acknowledgement_pending = primary.needs_ack || (additional && additional->needs_ack);
    log.event("checkpoint_before_ack", own_returned_held ? "own returned" : "own pending or unscheduled",
        std::string(",\"peer_returned\":") + (peer_returned_held ? "true" : "false")
            + ",\"peer_succeeded\":" + (peer_succeeded_held ? "true" : "false")
            + ",\"break_ack_pending\":" + (acknowledgement_pending ? "true" : "false"));

    primary.acknowledge(log);
    if (additional)
        additional->acknowledge(log);
    if (!peer_returned_held)
        log.event("checkpoint_after_ack", wait(peer.barriers.done, checkpoint_timeout) == WAIT_OBJECT_0
            ? "peer returned before guard close" : "peer still pending or unscheduled");
    primary.report_ack_completion(log);
    if (additional)
        additional->report_ack_completion(log);
    log.event("oplock_release", "close handles after held-guard and ACK measurements");
    primary.close();
    if (additional)
        additional->close();
    require_event(log, own_done, "own_rename_finished_after_release");
    own_thread.join();
    if (own_error)
        std::rethrow_exception(own_error);
    peer.finish(log);
    const auto final = snapshot(log, directory, "after_oplock_release");
    const bool backup = verified_backup(directory, baseline, final);
    const bool own_target = same(baseline.stage, final.target);
    const bool evidence = observation_complete(final) && own_returned_held
        && (peer_returned_held || acknowledgement_pending);
    const auto result = !own_returned_held ? "own_rename_did_not_return_with_guard"
        : peer_succeeded_held ? "foreign_operation_completed_with_guard"
        : !own.ok ? win_class(own.error) : "own_rename_returned_with_guard";
    verdict(log, result, own, peer.succeeded(), own_target, backup, false, evidence, peer_returned_first, test.action);
    return own.ok && backup && evidence && own_target && !peer_succeeded_held ? 0 : 2;
}

[[noreturn]] void crash(Log& log, const char* checkpoint)
{
    log.event("simulated_process_abort", checkpoint);
    if (!TerminateProcess(GetCurrentProcess(), simulated_crash))
        fail("TerminateProcess crash fixture");
    std::terminate();
}

int exchange_case(Log& log, const Case& test, const fs::path& directory,
    const Handle& parent, const std::wstring& key, const View& baseline)
{
    const DWORD access = GENERIC_READ | DELETE;
    SetLastError(ERROR_SUCCESS);
    auto original = open_file(directory / L"target", access, FILE_SHARE_READ);
    const auto error = GetLastError();
    Call::win(original ? TRUE : FALSE, error).report(log, "CreateFileW original guard",
        "target access=0x" + hex(access) + " share=0x" + hex(FILE_SHARE_READ));
    if (!original)
    {
        log.event("assessment", win_class(error));
        return 2;
    }
    const auto stage = open_file(directory / L"stage", stage_access);
    if (!stage)
        fail("CreateFileW stage");
    record_identity(log, "checked original handle", "target_handle", identity(original));

    std::optional<Peer> peer;
    if (test.end == End::normal)
        peer.emplace(test, directory, key, log);
    const bool before = test.action == Action::replace;
    if (peer && before)
    {
        peer->begin(log);
        require_event(log, peer->barriers.done, "competing replace before first rename");
    }

    const auto live = snapshot(log, directory, "before_first_rename");
    if (!same(live.target, baseline.target) || !same(identity(original), baseline.target)
        || !content_is(original, original_bytes) || !same(identity(stage), baseline.stage))
    {
        if (peer)
            peer->finish(log);
        log.event("assessment", "original or stage changed before first rename; stopped");
        return 2;
    }
    if (test.end == End::crash_before)
        crash(log, "before first rename");

    const Call move_old = tested_rename(log, original, parent, L"old", false);
    if (!move_old.ok)
    {
        if (peer)
            peer->finish(log);
        log.event("assessment", win_class(move_old.error));
        return 2;
    }
    const auto middle = snapshot(log, directory, "after_first_rename");
    if (!same(middle.old, baseline.target) || !content_is(original, original_bytes) || !middle.target.missing())
        throw std::runtime_error("middle state differs before releasing peer");
    if (test.end == End::crash_middle)
        crash(log, "old verified; stage not installed");

    const bool race = test.action == Action::race_fill;
    if (peer && !before)
    {
        peer->begin(log, race);
        if (!race)
            require_event(log, peer->barriers.done, "competing operation in gap");
    }

    const auto prior_to_install = snapshot(log, directory, "before_second_rename");
    if (peer && race)
        peer->release(log);
    const Call own = tested_rename(log, stage, parent, L"target", false);
    if (test.end == End::crash_after && own.ok)
        crash(log, "stage installed; original retained under old");

    if (peer)
        peer->finish(log);
    const auto final = snapshot(log, directory, "after_second_rename");
    const bool foreign_preserved = same(final.target, baseline.foreign) || same(final.foreign, baseline.foreign);
    const bool old_preserved = same(final.old, baseline.target) && content_is(original, original_bytes);
    const bool backup = verified_backup(directory, baseline, final);
    const bool own_target = same(final.target, baseline.stage);
    const bool safe_outcome = foreign_preserved && old_preserved && backup
        && ((own.ok && own_target) || (!own.ok && same(final.target, baseline.foreign)));
    log.event("exchange_evidence", "two renames expose an absent target",
        std::string(",\"original_preserved\":") + (old_preserved ? "true" : "false")
            + ",\"foreign_preserved\":" + (foreign_preserved ? "true" : "false")
            + ",\"no_replace_outcome_verified\":" + (safe_outcome ? "true" : "false"));
    verdict(log, safe_outcome ? "no_replace_verified_but_visible_gap" : "unexpected_exchange_outcome",
        own, peer && peer->succeeded(), own_target, backup, middle.target.missing(),
        observation_complete(prior_to_install) && observation_complete(final), before, test.action);
    return safe_outcome && test.end == End::normal ? 0 : 2;
}

std::wstring lease_name(const std::wstring& key)
{
    return L"Local\\SyncToyNtfsProbe-" + key + L"-controller";
}

void require_controller(const fs::path& directory, const Case& test, const std::wstring& key)
{
    if (key.size() != 38 || key.front() != L'{' || key.back() != L'}'
        || directory.filename() != test.name || directory.parent_path().filename() != L"ntfs-probe-" + key)
        throw std::runtime_error("invalid internal fixture path");
    const Handle lease(OpenEventW(SYNCHRONIZE, FALSE, lease_name(key).c_str()));
    if (!lease || wait(lease, 0) != WAIT_OBJECT_0)
        throw std::runtime_error("no active diagnostic controller");
}

int worker(const Case& test, const fs::path& directory, const std::wstring& key)
{
    const auto parent = pin_directory(directory);
    Log log(directory, utf8(test.name), "worker");
    try
    {
        record_environment(log, validate(directory));
        record_identity(log, "pinned parent", "directory", identity(parent));
        const auto initial = snapshot(log, directory, "worker_baseline");
        if (!initial.target.present() || !initial.stage.present() || !initial.backup.present()
            || !initial.foreign.present() || !initial.old.missing()
            || same(initial.target, initial.stage) || same(initial.target, initial.backup)
            || same(initial.target, initial.foreign))
            throw std::runtime_error("invalid fixture baseline");
        switch (test.family)
        {
        case Family::txf: return tx_case(log, test, directory, parent, key, initial);
        case Family::oplock: return oplock_case(log, test, directory, parent, key, initial);
        case Family::exchange: return exchange_case(log, test, directory, parent, key, initial);
        }
    }
    catch (const std::exception& error)
    {
        log.event("worker_error", error.what());
        return 2;
    }
    return 2;
}

void make_directory(const fs::path& path)
{
    if (!CreateDirectoryW(path.c_str(), nullptr))
        fail("CreateDirectoryW exclusive fixture");
}

Handle kill_job()
{
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (!job)
        fail("CreateJobObjectW");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION policy{};
    policy.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &policy, sizeof(policy)))
        fail("SetInformationJobObject");
    return job;
}

bool verify_crash(Log& log, const Case& test, const fs::path& directory, const View& initial)
{
    const auto actual = snapshot(log, directory, "controller_read_only_after_crash");
    const bool backup = verified_backup(directory, initial, actual);
    const bool stage = same(initial.stage, actual.stage) && content_is(directory / L"stage", new_bytes);
    const bool original = same(initial.target, actual.target) && content_is(directory / L"target", original_bytes);
    const bool old = same(initial.target, actual.old) && content_is(directory / L"old", original_bytes);
    const bool installed = same(initial.stage, actual.target) && content_is(directory / L"target", new_bytes);
    const bool foreign = same(initial.foreign, actual.foreign);
    bool recognizable = false;
    switch (test.end)
    {
    case End::crash_before: recognizable = original && stage && actual.old.missing(); break;
    case End::crash_middle: recognizable = old && stage && actual.target.missing(); break;
    case End::crash_after: recognizable = old && installed && actual.stage.missing(); break;
    default: break;
    }
    const bool expected = recognizable && backup && foreign;
    log.event("crash_recovery_assessment", expected ? "checkpoint identified by IDs and bytes"
        : "ambiguous or unexpected checkpoint; retain fixture",
        std::string(",\"recoverable_checkpoint\":") + (expected ? "true" : "false")
            + ",\"recovery_mutation_attempted\":false");
    return expected;
}

bool cleanup_owned(Log& log, const fs::path& directory, const View& initial)
{
    const std::array known{initial.target, initial.stage, initial.foreign, initial.backup};
    std::vector<std::pair<std::string, Handle>> owned;
    // Open and validate all deletion handles before changing any object. Never recurse.
    for (const auto* name : {L"target", L"stage", L"old", L"foreign", L"backup", L"moved"})
    {
        auto object = open_file(directory / name, DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ);
        if (!object)
        {
            const auto code = GetLastError();
            if (code == ERROR_FILE_NOT_FOUND)
                continue;
            log.event("cleanup_refused", "could not open known fixture name", ",\"win32\":" + std::to_string(code));
            return false;
        }
        FILE_ATTRIBUTE_TAG_INFO info{};
        const auto id = identity(object);
        if (!GetFileInformationByHandleEx(object.value, FileAttributeTagInfo, &info, sizeof(info))
            || info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)
            || std::none_of(known.begin(), known.end(), [&](const Identity& expected) { return same(id, expected); }))
        {
            log.event("cleanup_refused", "unknown object, directory or reparse point");
            return false;
        }
        owned.emplace_back(utf8(name), std::move(object));
    }
    for (const auto& [name, object] : owned)
    {
        FILE_DISPOSITION_INFO disposition{TRUE};
        const auto result = win_call([&] { return SetFileInformationByHandle(object.value,
            FileDispositionInfo, &disposition, sizeof(disposition)); });
        result.report(log, "SetFileInformationByHandle cleanup", name);
        if (!result.ok)
            return false;
    }
    return true;
}

bool run_case(const Case& test, const fs::path& run, const std::wstring& key, const Environment& env)
{
    const auto directory = run / test.name;
    make_directory(directory);
    const auto parent = pin_directory(directory);
    Log log(directory, utf8(test.name), "controller");
    record_environment(log, env);
    record_identity(log, "controller parent", "directory", identity(parent));
    make_file(directory / L"target", original_bytes);
    make_file(directory / L"backup", original_bytes);
    make_file(directory / L"stage", new_bytes);
    make_file(directory / L"foreign", same_bytes(test.action) ? original_bytes : foreign_bytes);
    const auto initial = snapshot(log, directory, "created_fixture");
    auto job = kill_job();
    auto child = spawn({L"--worker", directory.native(), test.name, key}, true);
    if (!AssignProcessToJobObject(job.value, child.process.value))
    {
        const auto error = GetLastError();
        TerminateProcess(child.process.value, 2);
        fail("AssignProcessToJobObject", error);
    }
    if (ResumeThread(child.thread.value) == static_cast<DWORD>(-1))
        fail("ResumeThread");
    const bool ended = wait(child.process, case_timeout) == WAIT_OBJECT_0;
    DWORD code = 2;
    if (ended && !GetExitCodeProcess(child.process.value, &code))
        fail("GetExitCodeProcess worker");
    if (!ended)
    {
        log.event("watchdog", "case deadline exceeded; stopping case process tree");
        if (!TerminateJobObject(job.value, ERROR_TIMEOUT))
            fail("TerminateJobObject");
    }
    else
        log.event("worker_exit", "worker terminated", ",\"exit_code\":" + std::to_string(code));
    // Stop any peer still waiting at a barrier. Never inspect or delete while it can mutate.
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
    if (!TerminateJobObject(job.value, ERROR_CANCELLED))
        fail("TerminateJobObject");
    const auto deadline = GetTickCount64() + peer_timeout;
    do
    {
        if (!QueryInformationJobObject(job.value, JobObjectBasicAccountingInformation,
                &accounting, sizeof(accounting), nullptr))
            fail("QueryInformationJobObject");
        if (!accounting.ActiveProcesses)
            break;
        Sleep(10);
    } while (GetTickCount64() < deadline);
    if (accounting.ActiveProcesses)
    {
        log.event("assessment", "process tree still active; fixture untouched");
        return false;
    }
    job.reset();

    bool expected = ended && code == 0;
    if (ended && code == simulated_crash)
        expected = verify_crash(log, test, directory, initial);
    else
        snapshot(log, directory, "controller_final");
    if (expected && code == 0)
        expected = cleanup_owned(log, directory, initial);
    log.event("case_result", expected ? "diagnostic completed" : "failed, unsupported or inconclusive",
        std::string(",\"completed\":") + (expected ? "true" : "false")
            + ",\"fixture_policy\":" + json(expected && code == 0 ? "fixture files cleaned" : "fixture retained"));
    return expected;
}

void merge_logs(const fs::path& run, const std::vector<Case>& selected, const Environment& env)
{
    std::ofstream out(run / L"results.json", std::ios::binary);
    std::ofstream readable(run / L"results.txt", std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    readable.exceptions(std::ios::badbit | std::ios::failbit);
    out << "{\"schema_version\":1,\"windows_version\":" << json(env.build)
        << ",\"filesystem\":\"NTFS\",\"volume\":" << json(env.volume) << ",\"events\":[\n";
    bool first = true;
    for (const auto& test : selected)
    {
        const auto directory = run / test.name;
        for (const auto* actor : {"controller", "worker", "peer", "rename"})
        {
            std::ifstream records(directory / (std::string(actor) + ".jsonl"), std::ios::binary);
            std::string line;
            while (std::getline(records, line))
            {
                if (line.empty() || line.back() != '}')
                    continue; // An interrupted record remains in the raw log.
                out << (first ? "" : ",\n") << line;
                first = false;
            }
            std::ifstream human(directory / (std::string(actor) + ".txt"), std::ios::binary);
            if (human && human.peek() != std::char_traits<char>::eof())
                readable << human.rdbuf();
        }
    }
    out << "\n]}\n";
}

int controller(const fs::path& output, std::wstring_view prefix)
{
    const auto root = fs::absolute(output).lexically_normal();
    const auto env = validate(root);
    const auto output_pin = pin_directory(root);
    const auto key = token();
    const auto directory = root / (L"ntfs-probe-" + key);
    if (directory.native().size() > 200)
        throw std::runtime_error("choose a shorter output path");
    make_directory(directory);
    const auto run_pin = pin_directory(directory);
    SetLastError(ERROR_SUCCESS);
    const Handle lease(CreateEventW(nullptr, TRUE, TRUE, lease_name(key).c_str()));
    const auto lease_error = GetLastError();
    if (!lease || lease_error == ERROR_ALREADY_EXISTS)
        fail("CreateEventW controller lease", lease_error);

    std::vector<Case> selected;
    for (const auto& test : matrix())
        if (test.name.starts_with(prefix))
            selected.push_back(test);
    if (selected.empty())
        throw std::runtime_error("no test ID matches the prefix");

    std::wcout << L"Results: " << directory.native() << std::endl;
    unsigned completed = 0;
    for (const auto& test : selected)
    {
        try
        {
            if (run_case(test, directory, key, env))
                ++completed;
        }
        catch (const std::exception& error)
        {
            Log log(directory / test.name, utf8(test.name), "controller");
            log.event("case_error", error.what());
        }
    }
    merge_logs(directory, selected, env);
    std::cout << "Diagnostic cases completed: " << completed << "/" << selected.size()
        << ". See per-case assessments." << std::endl;
    return completed == selected.size() ? 0 : 2;
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    try
    {
        if (argc == 2 && std::wstring_view(argv[1]) == L"--list")
        {
            for (const auto& test : matrix())
                std::wcout << test.name << L'\n';
            return 0;
        }
        if (argc == 5 && (std::wstring_view(argv[1]) == L"--worker"
                || std::wstring_view(argv[1]) == L"--peer"))
        {
            const auto test = find_case(argv[3]);
            const fs::path directory(argv[2]);
            require_controller(directory, test, argv[4]);
            return std::wstring_view(argv[1]) == L"--worker"
                ? worker(test, directory, argv[4]) : run_peer(test, directory, argv[4]);
        }
        if ((argc == 3 || argc == 4) && std::wstring_view(argv[1]) == L"--run")
            return controller(argv[2], argc == 4 ? std::wstring_view(argv[3]) : std::wstring_view{});
        std::wcerr << L"Usage: ntfs_lock_probe --list | --run <existing-local-NTFS-directory> [case-prefix]\n";
        return 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
