#include "synctoy/snapshot_store.h"

#ifdef __linux__
#include "snapshot_store_test_access.h"

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <cstring>
#include <memory>
#else
#include <cerrno>
#include <sys/stat.h>
#endif

namespace
{

namespace fs = std::filesystem;
using namespace synctoy;
using Bytes = std::vector<std::uint8_t>;

const SyncPair pair{{1, 2, 3}, {u8"/left", u8"left-id"}, {u8"/right", u8"right-id"}};
constexpr auto first_name = "snapshot-00000000000000000001.bin";
constexpr auto second_name = "snapshot-00000000000000000002.bin";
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

static_assert(std::is_same_v<PublishResult,
    std::variant<Published, GenerationConflict, PublicationUncertain>>);
static_assert(std::is_same_v<decltype(&SnapshotStore::publish),
    PublishResult (SnapshotStore::*)(const PairSnapshot&, std::optional<std::uint64_t>) const>);

template<class Error, class Action>
Error expect_publish_error(Action action)
{
    try
    {
        action();
    }
    catch (const Error& error)
    {
        return error;
    }
    throw std::runtime_error("publish accepted an invalid or unsupported request");
}

void test_publish_generation_arguments()
{
    TempDirectory dir;
    const auto missing = dir.path / "missing";
    const SnapshotStore store(missing);

    (void)expect_publish_error<std::invalid_argument>([&]
    {
        (void)store.publish({pair, 2, {}, {}}, std::nullopt);
    });
    (void)expect_publish_error<std::invalid_argument>([&]
    {
        (void)store.publish({pair, 1, {}, {}}, 0);
    });
    (void)expect_publish_error<std::invalid_argument>([&]
    {
        (void)store.publish({pair, 3, {}, {}}, 1);
    });
    (void)expect_publish_error<std::invalid_argument>([&]
    {
        (void)store.publish({pair, 0, {}, {}}, std::numeric_limits<std::uint64_t>::max());
    });
    auto invalid_pair = pair;
    invalid_pair.id = {};
    (void)expect_publish_error<SnapshotFormatError>([&]
    {
        (void)store.publish({invalid_pair, 1, {}, {}}, std::nullopt);
    });
    require(!fs::exists(missing), "publish created a directory during argument validation");
}

void test_publish_maximum_generation()
{
    TempDirectory dir;
    const SnapshotStore store(dir.path);
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    const PairSnapshot previous{pair, maximum - 1, {}, {}};
    write_bytes(dir.path / "snapshot-18446744073709551614.bin", serialize_snapshot(previous));
    write_bytes(dir.path / "CURRENT", marker(previous.generation));

    const PairSnapshot next{pair, maximum, {}, {}};
#if defined(__linux__) || defined(_WIN32)
    const auto result = store.publish(next, previous.generation);
    const auto* published = std::get_if<Published>(&result);
    require(published && published->generation == maximum && store.load_latest(pair) == next,
        "valid maximum generation was not published");
#else
    const auto error = expect_publish_error<std::system_error>([&]
    {
        (void)store.publish(next, previous.generation);
    });
    require(error.code() == std::errc::operation_not_supported,
        "valid maximum generation did not reach the read-only publication boundary");
    require(store.load_latest(pair) == previous && !fs::exists(dir.path / high_name),
        "publish wrote the maximum generation");
#endif
}

void test_publish_conflicts()
{
    TempDirectory dir;
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    const PairSnapshot next{pair, 2, {}, {}};

    const auto absent = store.publish(next, 1);
    const auto* absent_conflict = std::get_if<GenerationConflict>(&absent);
    require(absent_conflict && absent_conflict->actual_generation == std::nullopt,
        "publish did not report the missing predecessor");
#if !defined(__linux__) && !defined(_WIN32)
    const auto first_error = expect_publish_error<std::system_error>([&]
    {
        (void)store.publish(first, std::nullopt);
    });
    require(first_error.code() == std::errc::operation_not_supported && fs::is_empty(dir.path),
        "publish did not report unavailable writes for an empty store");
#endif

    write_bytes(dir.path / first_name, serialize_snapshot(first));
    write_bytes(dir.path / "CURRENT", marker());
    const auto present = store.publish(first, std::nullopt);
    const auto* present_conflict = std::get_if<GenerationConflict>(&present);
    require(present_conflict && present_conflict->actual_generation == 1,
        "publish did not report the existing predecessor");

#if !defined(__linux__) && !defined(_WIN32)
    const auto next_error = expect_publish_error<std::system_error>([&]
    {
        (void)store.publish(next, 1);
    });
    require(next_error.code() == std::errc::operation_not_supported && store.load_latest(pair) == first,
        "publish did not preserve the published generation");
    for (const auto& entry : fs::directory_iterator(dir.path))
        require(entry.path().filename() == "CURRENT" || entry.path().filename() == first_name,
            "publish created an unexpected file");
#endif

    write_bytes(dir.path / second_name, serialize_snapshot(next));
    write_bytes(dir.path / "CURRENT", marker(next.generation));
    const auto stale = store.publish(next, first.generation);
    const auto* stale_conflict = std::get_if<GenerationConflict>(&stale);
    require(stale_conflict && stale_conflict->actual_generation == next.generation,
        "publish did not report the newer published generation for a stale predecessor");
}

void test_publish_rejects_invalid_baseline()
{
    TempDirectory dir;
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    auto corrupt_current = marker();
    corrupt_current.back() ^= 1;
    write_bytes(dir.path / "CURRENT", corrupt_current);
    const auto marker_error = expect_publish_error<SnapshotFormatError>([&]
    {
        (void)store.publish(first, std::nullopt);
    });
    require(std::string_view(marker_error.what()).find("CURRENT CRC32C") != std::string_view::npos,
        "publish did not validate CURRENT before reporting a conflict");

    write_bytes(dir.path / "CURRENT", marker());
    const auto missing_error = expect_publish_error<SnapshotFormatError>([&]
    {
        (void)store.publish(first, std::nullopt);
    });
    require(std::string_view(missing_error.what()).find("referenced by CURRENT is missing") != std::string_view::npos,
        "publish did not validate the referenced snapshot before reporting a conflict");

    auto other_pair = pair;
    other_pair.right.identity = u8"other-right-id";
    write_bytes(dir.path / first_name, serialize_snapshot({other_pair, 1, {}, {}}));
    const auto binding_error = expect_publish_error<SnapshotFormatError>([&]
    {
        (void)store.publish(first, std::nullopt);
    });
    require(std::string_view(binding_error.what()).find("right root binding mismatch") != std::string_view::npos,
        "publish did not validate the referenced snapshot's root bindings");
}

void test_publish_io_error_translation()
{
    TempDirectory dir;
    const SnapshotStore store(dir.path);
    const auto current = dir.path / "CURRENT";
    const PairSnapshot snapshot{pair, 1, {}, {}};
    write_bytes(dir.path / first_name, serialize_snapshot(snapshot));

#ifdef _WIN32
    write_bytes(current, marker());
    const auto handle = CreateFileW(current.c_str(), GENERIC_READ, 0, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "cannot exclusively open the CURRENT fixture");
    const std::unique_ptr<void, decltype(&CloseHandle)> locked_current(handle, &CloseHandle);
    const std::error_code expected(ERROR_SHARING_VIOLATION, std::system_category());
#else
    write_bytes(dir.path / "marker", marker());
    fs::create_symlink("marker", current);
    const std::error_code expected(ELOOP, std::generic_category());
#endif

    const auto error = expect_publish_error<std::system_error>([&]
    {
        (void)store.publish(snapshot, std::nullopt);
    });
    require(error.code() == expected, "publish did not preserve the original OS error code");
    expect_error(dir.path, error.what());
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

#if defined(__linux__) || defined(_WIN32)

Bytes read_bytes(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    input.exceptions(std::ios::badbit | std::ios::failbit);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void require_no_temporaries(const fs::path& path)
{
    for (const auto& entry : fs::directory_iterator(path))
        require(!entry.path().filename().string().starts_with(".publish-"),
            "temporary publication file was left behind");
}

void require_published(const PublishResult& result, std::uint64_t generation)
{
    const auto* published = std::get_if<Published>(&result);
    require(published && published->generation == generation, "publish did not acknowledge the expected generation");
}

#endif

#ifdef __linux__

void test_linux_publish_first_and_update()
{
    TempDirectory dir;
    const auto root = dir.path / "store";
    const SnapshotStore store(root);
    const PairSnapshot first{pair, 1, {}, {}};
    const PairSnapshot next{pair, 2, {}, {}};
    const auto missing = expect_publish_error<std::system_error>([&] { (void)store.publish(first, std::nullopt); });
    require(missing.code() == std::errc::no_such_file_or_directory && !fs::exists(root),
        "publication did not require a provisioned store directory");

    fs::create_directory(root);
    require_published(store.publish(first, std::nullopt), 1);
    require(read_bytes(root / "CURRENT") == marker(), "first marker differs from the independent v1 fixture");
    require(store.load_latest(pair) == first, "first published snapshot cannot be read");
    const auto lock = root / "PUBLISH.lock";
    struct stat original{};
    require(stat(lock.c_str(), &original) == 0 && S_ISREG(original.st_mode), "missing permanent regular lock file");

    require_published(store.publish(next, 1), 2);
    require(read_bytes(root / "CURRENT") == marker(2), "updated marker differs from the independent v1 fixture");
    require(store.load_latest(pair) == next, "updated snapshot cannot be read");
    require(read_bytes(root / first_name) == serialize_snapshot(first), "first generation was changed");
    struct stat current{};
    require(stat(lock.c_str(), &current) == 0 && original.st_dev == current.st_dev && original.st_ino == current.st_ino,
        "lock file was removed or replaced");
    require_no_temporaries(root);
}

void test_linux_publish_restrictive_umask()
{
    TempDirectory dir;
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    const PairSnapshot next{pair, 2, {}, {}};
    struct RestoreUmask
    {
        mode_t previous;
        ~RestoreUmask() { umask(previous); }
    } restore{umask(0400)};

    require_published(store.publish(first, std::nullopt), 1);
    require(store.load_latest(pair) == first, "first publication was unreadable under umask 0400");
    require_published(store.publish(next, 1), 2);
    require(store.load_latest(pair) == next, "updated publication was unreadable under umask 0400");
    for (const auto name : {"PUBLISH.lock", "CURRENT", first_name, second_name})
    {
        struct stat info{};
        require(stat((dir.path / name).c_str(), &info) == 0 && (info.st_mode & 0777) == 0600,
            "publication file did not have mode 0600 under umask 0400");
    }
    require_no_temporaries(dir.path);
}

using detail::PublishOperation;

// Each child uses its own socket to report the selected operation to the
// parent. A paused child stays in that operation until resumed or killed.
struct ChildGate
{
    int socket;
    PublishOperation operation;
    bool pause;
};

ChildGate child_gate{};

std::error_code signal_publish_phase(PublishOperation operation) noexcept
{
    if (operation != child_gate.operation)
        return {};
    const char ready = 'R';
    if (send(child_gate.socket, &ready, 1, MSG_NOSIGNAL) != 1)
        _exit(3);
    if (child_gate.pause)
    {
        char resume = 0;
        if (recv(child_gate.socket, &resume, 1, 0) != 1 || resume != 'G')
            _exit(3);
    }
    return {};
}

class PublishingChild
{
public:
    PublishingChild(const fs::path& path, PublishOperation operation, bool pause)
    {
        int sockets[2];
        require(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0,
            "could not create publisher control socket");
        pid_ = fork();
        if (pid_ == 0)
        {
            close(sockets[0]);
            child_gate = {sockets[1], operation, pause};
            try
            {
                const auto outcome = detail::publish_snapshot(path, {pair, 2, {}, {}}, 1, signal_publish_phase);
                if (const auto* published = std::get_if<Published>(&outcome); published && published->generation == 2)
                    _exit(0);
                if (const auto* conflict = std::get_if<GenerationConflict>(&outcome);
                    conflict && conflict->actual_generation == 2)
                    _exit(1);
                _exit(2);
            }
            catch (const std::system_error& error)
            {
                if (error.code() == std::errc::file_exists)
                    _exit(5);
                std::cerr << "publish child failed: " << error.what() << '\n';
                _exit(4);
            }
            catch (const std::exception& error)
            {
                std::cerr << "publish child failed: " << error.what() << '\n';
                _exit(4);
            }
        }
        close(sockets[1]);
        if (pid_ < 0)
        {
            close(sockets[0]);
            throw std::runtime_error("could not fork publisher");
        }
        socket_ = sockets[0];
    }

    PublishingChild(const PublishingChild&) = delete;
    PublishingChild& operator=(const PublishingChild&) = delete;

    ~PublishingChild()
    {
        if (pid_ > 0)
        {
            kill(pid_, SIGKILL);
            (void)reap();
        }
        close(socket_);
    }

    void wait_for_phase() const
    {
        pollfd event{socket_, POLLIN, 0};
        char ready = 0;
        require(poll(&event, 1, 5000) == 1 && recv(socket_, &ready, 1, 0) == 1 && ready == 'R',
            "publisher did not reach the expected operation");
    }

    void resume() const
    {
        const char go = 'G';
        require(send(socket_, &go, 1, MSG_NOSIGNAL) == 1, "could not resume publisher");
    }

    int exit_code()
    {
        const auto status = reap();
        require(status >= 0 && WIFEXITED(status), "publisher did not exit normally");
        return WEXITSTATUS(status);
    }

    void kill_and_wait()
    {
        require(kill(pid_, SIGKILL) == 0, "could not kill publisher");
        const auto status = reap();
        require(status >= 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL,
            "publisher did not terminate with SIGKILL");
    }

private:
    int reap() noexcept
    {
        int status = 0;
        pid_t waited;
        do
        {
            waited = waitpid(pid_, &status, 0);
        } while (waited < 0 && errno == EINTR);
        pid_ = -1;
        return waited > 0 ? status : -1;
    }

    pid_t pid_;
    int socket_;
};

void test_linux_concurrent_publishers()
{
    TempDirectory dir;
    const SnapshotStore store(dir.path);
    const PairSnapshot first_snapshot{pair, 1, {}, {}};
    require_published(store.publish(first_snapshot, std::nullopt), 1);

    PublishingChild first(dir.path, PublishOperation::replace_current, true);
    first.wait_for_phase();
    PublishingChild second(dir.path, PublishOperation::lock_contended, false);
    second.wait_for_phase(); // The second flock has already reported EWOULDBLOCK.
    require(store.load_latest(pair) == first_snapshot, "CURRENT changed while the first writer was paused");
    first.resume();
    require(first.exit_code() == 0 && second.exit_code() == 1,
        "contending publishers did not produce first-writer success and second-writer conflict");
    require(store.load_latest(pair) == PairSnapshot{pair, 2, {}, {}}, "process winner's generation cannot be read");
    require_no_temporaries(dir.path);
}

void test_linux_killed_publisher()
{
    for (const auto phase : {PublishOperation::replace_current, PublishOperation::sync_current_directory})
    {
        TempDirectory dir;
        const SnapshotStore store(dir.path);
        const PairSnapshot first{pair, 1, {}, {}};
        const PairSnapshot next{pair, 2, {}, {}};
        require_published(store.publish(first, std::nullopt), 1);

        PublishingChild interrupted(dir.path, phase, true);
        interrupted.wait_for_phase();
        PublishingChild waiting(dir.path, PublishOperation::lock_contended, false);
        waiting.wait_for_phase();
        interrupted.kill_and_wait();

        const bool current_replaced = phase == PublishOperation::sync_current_directory;
        require(store.load_latest(pair) == (current_replaced ? next : first),
            "SIGKILL left CURRENT unreadable or pointing to the wrong generation");
        require(read_bytes(dir.path / second_name) == serialize_snapshot(next), "installed generation was lost after SIGKILL");
        // The waiting writer must acquire the lock once SIGKILL closes the old descriptor.
        require(waiting.exit_code() == (current_replaced ? 1 : 5),
            "waiting publisher did not acquire the lock and observe the expected state");
        if (current_replaced)
        {
            const PairSnapshot third{pair, 3, {}, {}};
            require_published(store.publish(third, 2), 3);
            require(store.load_latest(pair) == third, "next generation could not be published after SIGKILL");
        }
        else
        {
            const auto retry = expect_publish_error<std::system_error>([&] { (void)store.publish(next, 1); });
            require(retry.code() == std::errc::file_exists, "SIGKILL orphan was reused or overwritten");
        }
    }
}

void test_linux_generation_collision()
{
    TempDirectory dir;
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    const auto destination = dir.path / first_name;
    const Bytes existing{1, 2, 3};
    write_bytes(destination, existing);
    const auto check_collision = [&]
    {
        const auto error = expect_publish_error<std::system_error>([&] { (void)store.publish(first, std::nullopt); });
        require(error.code() == std::errc::file_exists, "occupied generation did not report file_exists");
        require(!store.load_latest(pair), "collision published a generation");
        require_no_temporaries(dir.path);
    };
    check_collision();
    require(read_bytes(destination) == existing, "existing generation was overwritten");

    fs::remove(destination);
    write_bytes(dir.path / "target", existing);
    fs::create_symlink("target", destination);
    check_collision();
    require(fs::is_symlink(destination) && read_bytes(dir.path / "target") == existing,
        "generation symlink or its target was changed");

    fs::remove(destination);
    fs::create_directory(destination);
    check_collision();
    require(fs::is_directory(destination), "directory occupying the generation was changed");
}

void test_linux_publish_rejects_unsafe_objects()
{
    TempDirectory dir;
    const PairSnapshot first{pair, 1, {}, {}};
    const auto publish_in = [&](const fs::path& path) { (void)SnapshotStore(path).publish(first, std::nullopt); };
    const auto target = dir.path / "target";
    fs::create_directory(target);
    fs::create_directory_symlink("target", dir.path / "alias");
    (void)expect_publish_error<std::system_error>([&] { publish_in(dir.path / "alias"); });
    require(fs::is_empty(target), "writer followed a store-directory symlink");

    const auto lock = target / "PUBLISH.lock";
    fs::create_symlink("other", lock);
    const auto link_error = expect_publish_error<std::system_error>([&] { publish_in(target); });
    require(link_error.code() == std::errc::too_many_symbolic_link_levels
        && !fs::exists(target / "other") && fs::is_symlink(lock), "writer followed or replaced a lock symlink");
    fs::remove(lock);
    require(mkfifo(lock.c_str(), 0600) == 0, "could not create a lock FIFO");
    (void)expect_publish_error<SnapshotFormatError>([&] { publish_in(target); });
    require(fs::is_fifo(lock), "writer replaced a lock FIFO");
    fs::remove(lock);

    const auto marker_path = target / "CURRENT";
    require(mkfifo(marker_path.c_str(), 0600) == 0, "could not create a CURRENT FIFO");
    (void)expect_publish_error<SnapshotFormatError>([&] { publish_in(target); });
    require(fs::is_fifo(marker_path) && !fs::exists(target / first_name), "writer changed store with a CURRENT FIFO");
}

void test_linux_publication_failures()
{
    using detail::PublishOperation;
    for (const auto phase : {PublishOperation::sync_generation_directory, PublishOperation::replace_current,
                             PublishOperation::sync_current_directory})
    {
        TempDirectory dir;
        const SnapshotStore store(dir.path);
        const PairSnapshot first{pair, 1, {}, {}};
        const PairSnapshot next{pair, 2, {}, {}};
        require_published(store.publish(first, std::nullopt), 1);
        const auto cause = std::make_error_code(std::errc::io_error);
        if (phase == PublishOperation::sync_generation_directory)
        {
            const auto error = expect_publish_error<std::system_error>([&]
            {
                (void)detail::publish_snapshot(dir.path, next, 1, [](PublishOperation operation) noexcept
                {
                    return operation == PublishOperation::sync_generation_directory
                        ? std::make_error_code(std::errc::io_error) : std::error_code{};
                });
            });
            require(error.code() == cause, "directory sync failure before CURRENT did not preserve the error");
        }
        else
        {
            const auto fail_replace = [](PublishOperation operation) noexcept
            {
                return operation == PublishOperation::replace_current
                    ? std::make_error_code(std::errc::io_error) : std::error_code{};
            };
            const auto fail_sync = [](PublishOperation operation) noexcept
            {
                return operation == PublishOperation::sync_current_directory
                    ? std::make_error_code(std::errc::io_error) : std::error_code{};
            };
            const auto result = detail::publish_snapshot(dir.path, next, 1,
                phase == PublishOperation::replace_current ? +fail_replace : +fail_sync);
            const auto* uncertain = std::get_if<PublicationUncertain>(&result);
            require(uncertain && uncertain->cause == cause, "marker-phase error was not reported as uncertain");
        }

        const bool changed = phase == PublishOperation::sync_current_directory;
        require(read_bytes(dir.path / "CURRENT") == marker(changed ? 2 : 1)
            && store.load_latest(pair) == (changed ? next : first), "failure changed or rolled back CURRENT unexpectedly");
        require(read_bytes(dir.path / second_name) == serialize_snapshot(next), "installed generation was removed");
        require_no_temporaries(dir.path);
        if (!changed)
        {
            const auto retry = expect_publish_error<std::system_error>([&] { (void)store.publish(next, 1); });
            require(retry.code() == std::errc::file_exists, "orphaned generation was reused");
        }
    }
}

template<PublishOperation phase>
void check_linux_file_failure()
{
    constexpr bool writing = phase == PublishOperation::write_generation || phase == PublishOperation::write_current;
    constexpr bool installed = phase == PublishOperation::write_current || phase == PublishOperation::sync_current_file;
    constexpr auto cause = writing ? std::errc::no_space_on_device : std::errc::io_error;
    TempDirectory dir;
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    const PairSnapshot next{pair, 2, {}, {}};
    require_published(store.publish(first, std::nullopt), 1);
    const auto error = expect_publish_error<std::system_error>([&]
    {
        (void)detail::publish_snapshot(dir.path, next, 1, [](PublishOperation operation) noexcept
        {
            return operation == phase ? std::make_error_code(cause) : std::error_code{};
        });
    });
    require(error.code() == cause, "file write or sync failure did not preserve the error code");
    require(read_bytes(dir.path / "CURRENT") == marker() && store.load_latest(pair) == first,
        "file write or sync failure changed the published generation");
    require(fs::exists(dir.path / second_name) == installed,
        "file write or sync failure left the wrong generation state");
    if (installed)
        require(read_bytes(dir.path / second_name) == serialize_snapshot(next), "installed orphan was damaged");
    require_no_temporaries(dir.path);
}

void test_linux_publication_file_failures()
{
    check_linux_file_failure<PublishOperation::write_generation>();
    check_linux_file_failure<PublishOperation::sync_generation_file>();
    check_linux_file_failure<PublishOperation::write_current>();
    check_linux_file_failure<PublishOperation::sync_current_file>();
}

#endif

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

using WindowsTestHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

WindowsTestHandle own_windows_handle(HANDLE handle, const char* message)
{
    if (!handle || handle == INVALID_HANDLE_VALUE)
        fixture_error(message, GetLastError());
    return WindowsTestHandle(handle, &CloseHandle);
}

void test_windows_publish_with_open_reader()
{
    TempDirectory dir;
    require_ntfs_junctions(dir.path);
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    const PairSnapshot next{pair, 2, {}, {}};
    require_published(store.publish(first, std::nullopt), 1);
    require(store.load_latest(pair) == first && read_bytes(dir.path / "CURRENT") == marker(),
        "first NTFS publication is unreadable or has invalid marker bytes");
    const auto current = dir.path / "CURRENT";
    const auto reader = own_windows_handle(CreateFileW(current.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr), "cannot open shared marker reader");

    require_published(store.publish(next, 1), 2);
    require(store.load_latest(pair) == next && read_bytes(current) == marker(2),
        "new reader did not see the new NTFS publication");
    Bytes old_marker(40);
    DWORD count = 0;
    require(ReadFile(reader.get(), old_marker.data(), static_cast<DWORD>(old_marker.size()), &count, nullptr)
        && count == old_marker.size() && old_marker == marker(), "open reader lost its old marker");
    require(read_bytes(dir.path / first_name) == serialize_snapshot(first), "first generation was changed");
    require_no_temporaries(dir.path);
}

void test_windows_publish_collision_and_reparse()
{
    TempDirectory dir;
    require_ntfs_junctions(dir.path);
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    const auto existing = dir.path / first_name;
    write_bytes(existing, {1, 2, 3});
    const auto collision = expect_publish_error<std::system_error>([&] { (void)store.publish(first, std::nullopt); });
    require(collision.code() == std::errc::file_exists && read_bytes(existing) == Bytes{1, 2, 3}
        && !store.load_latest(pair), "NTFS generation collision was mishandled");
    require_no_temporaries(dir.path);

    const auto target = dir.path / "target";
    fs::create_directory(target);
    const auto alias = dir.path / "store-junction";
    Junction junction(alias);
    junction.point_to(target);
    bool rejected = false;
    try
    {
        (void)SnapshotStore(alias).publish(first, std::nullopt);
    }
    catch (const SnapshotFormatError&)
    {
        rejected = true;
    }
    catch (const std::system_error& error)
    {
        rejected = error.code().value() == ERROR_REPARSE_POINT_ENCOUNTERED;
    }
    require(rejected && fs::is_empty(target), "writer used a Junction store root");
}

void test_windows_publish_marker_refusal()
{
    TempDirectory dir;
    require_ntfs_junctions(dir.path);
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    const PairSnapshot next{pair, 2, {}, {}};
    require_published(store.publish(first, std::nullopt), 1);
    const auto current = dir.path / "CURRENT";
    require(SetFileAttributesW(current.c_str(), FILE_ATTRIBUTE_READONLY) != 0,
        "cannot set up read-only CURRENT fixture");
    struct Restore
    {
        const fs::path& path;
        ~Restore() { SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL); }
    } restore{current};

    const auto result = store.publish(next, 1);
    const auto* uncertain = std::get_if<PublicationUncertain>(&result);
    require(uncertain && uncertain->cause && uncertain->cause.category() == std::system_category(),
        "the failed NTFS marker switch was not reported as uncertain with its Win32 error");
    require(store.load_latest(pair) == first && read_bytes(dir.path / second_name) == serialize_snapshot(next),
        "failed NTFS marker switch changed CURRENT or removed the installed generation");
}

int run_windows_publish_child(std::string_view command, const char* raw_event)
{
    try
    {
        // The parent passed an inheritable event handle and set the child's cwd to the store.
        const auto ready = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(raw_event)));
        if (command == "--hold-publish-lock")
        {
            const auto lock = own_windows_handle(CreateFileW(L"PUBLISH.lock", GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr), "cannot open child lock");
            OVERLAPPED range{};
            if (!LockFileEx(lock.get(), LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &range))
                fixture_error("cannot acquire child lock", GetLastError());
            require(SetEvent(ready) != 0, "cannot signal lock acquisition");
            Sleep(INFINITE);
            return 2;
        }
        require(SetEvent(ready) != 0, "cannot signal child publication start");
        require_published(SnapshotStore(".").publish({pair, 2, {}, {}}, 1), 2);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "publish child failed: " << error.what() << '\n';
        return 1;
    }
}

class WindowsPublishChild
{
public:
    WindowsPublishChild(const fs::path& root, std::wstring_view command)
    {
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
        ready_ = own_windows_handle(CreateEventW(&attributes, TRUE, FALSE, nullptr), "cannot create child event");
        std::vector<wchar_t> executable(32768);
        const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        require(length != 0 && length < executable.size(), "cannot resolve publication test executable");
        std::wstring invocation = L"\"" + std::wstring(executable.data(), length) + L"\" ";
        invocation += command;
        invocation += L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(ready_.get()));
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(executable.data(), invocation.data(), nullptr, nullptr, TRUE, 0,
                            nullptr, root.c_str(), &startup, &process))
            fixture_error("cannot start publication test child", GetLastError());
        CloseHandle(process.hThread);
        process_.reset(process.hProcess);
    }

    ~WindowsPublishChild()
    {
        if (WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT)
        {
            TerminateProcess(process_.get(), 3);
            WaitForSingleObject(process_.get(), 5000);
        }
    }

    void wait_ready() const
    {
        const HANDLE handles[]{ready_.get(), process_.get()};
        require(WaitForMultipleObjects(2, handles, FALSE, 5000) == WAIT_OBJECT_0,
            "publication child failed to reach its starting point");
    }

    bool waiting() const { return WaitForSingleObject(process_.get(), 200) == WAIT_TIMEOUT; }

    void terminate() const
    {
        require(TerminateProcess(process_.get(), 3) != 0, "cannot terminate lock holder");
        require(exit_code() == 3, "lock holder did not terminate");
    }

    DWORD exit_code() const
    {
        DWORD status = 0;
        require(WaitForSingleObject(process_.get(), 5000) == WAIT_OBJECT_0
            && GetExitCodeProcess(process_.get(), &status), "publication child did not exit");
        return status;
    }

private:
    WindowsTestHandle ready_{nullptr, &CloseHandle};
    WindowsTestHandle process_{nullptr, &CloseHandle};
};

void test_windows_publish_process_abort()
{
    TempDirectory dir;
    require_ntfs_junctions(dir.path);
    const SnapshotStore store(dir.path);
    const PairSnapshot first{pair, 1, {}, {}};
    require_published(store.publish(first, std::nullopt), 1);

    WindowsPublishChild holder(dir.path, L"--hold-publish-lock");
    holder.wait_ready();
    WindowsPublishChild writer(dir.path, L"--publish-after-lock");
    writer.wait_ready();
    require(writer.waiting() && store.load_latest(pair) == first, "writer bypassed the held Windows lock");
    holder.terminate();
    require(writer.exit_code() == 0 && store.load_latest(pair) == PairSnapshot{pair, 2, {}, {}},
        "Windows lock was not released after process termination");
    require(fs::is_regular_file(dir.path / "PUBLISH.lock"), "Windows publication removed the persistent lock");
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
        if (argc == 3 && (std::string_view(argv[1]) == "--hold-publish-lock"
                         || std::string_view(argv[1]) == "--publish-after-lock"))
            return run_windows_publish_child(argv[1], argv[2]);
#endif
        std::cerr << "Unknown snapshot store test argument: " << argv[1] << '\n';
        return 1;
    }

    const std::pair<const char*, void (*)()> tests[]{
        {"empty and uninitialized store", test_uninitialized},
        {"CURRENT selects one generation", test_current_selects_generation},
        {"CURRENT validation", test_invalid_current},
        {"referenced snapshot validation", test_referenced_file_errors},
        {"publish generation arguments", test_publish_generation_arguments},
        {"publish maximum generation", test_publish_maximum_generation},
        {"publish conflicts", test_publish_conflicts},
        {"publish rejects invalid baselines", test_publish_rejects_invalid_baseline},
        {"publish I/O error translation", test_publish_io_error_translation},
        {"nonregular store objects", test_nonregular_objects},
        {"symlink and reparse-point rejection", test_links},
#ifdef __linux__
        {"Linux first publication and update", test_linux_publish_first_and_update},
        {"Linux publication with restrictive umask", test_linux_publish_restrictive_umask},
        {"Linux concurrent publishers", test_linux_concurrent_publishers},
        {"Linux publisher SIGKILL recovery", test_linux_killed_publisher},
        {"Linux generation collisions", test_linux_generation_collision},
        {"Linux publication object checks", test_linux_publish_rejects_unsafe_objects},
        {"Linux publication phase failures", test_linux_publication_failures},
        {"Linux publication file write and sync failures", test_linux_publication_file_failures},
#endif
#ifdef _WIN32
        {"NTFS Junction rejection", test_junctions},
        {"NTFS publication with open marker reader", test_windows_publish_with_open_reader},
        {"NTFS publication collisions and Junction rejection", test_windows_publish_collision_and_reparse},
        {"NTFS refused marker switch", test_windows_publish_marker_refusal},
        {"NTFS publication lock release after process termination", test_windows_publish_process_abort},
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
