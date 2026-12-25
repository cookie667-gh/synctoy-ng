#include "synctoy/execution_journal.h"
#include "synctoy/snapshot_store.h"

#include "snapshot_binary.h"
#include "directory_scanner_test_access.h"
#include "execution_preview.h"
#include "execution_staging.h"
#include "snapshot_store_test_access.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <thread>
#include <type_traits>

#ifdef __linux__
#include <sys/wait.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#include <aclapi.h>
#endif

namespace
{
namespace fs = std::filesystem;
using namespace synctoy;

constexpr ExecutionRunId run{0x41};
constexpr ExecutionRunId another_run{0x42};
constexpr auto create_file = ExecutionOperation::create_file;
constexpr auto create_directory = ExecutionOperation::create_directory;
constexpr auto right = SyncSide::right;
constexpr auto left = SyncSide::left;
constexpr auto release_mode = SyncMode::echo;

const SyncPair pair{{9}, {u8"/left", u8"left-id"}, {u8"/right", u8"right-id"}};
constexpr ExpectedFileContent content{17, {0xC0, 0xDE, 0x42}};
static_assert(!std::is_copy_assignable_v<ExecutionApproval>);

#ifdef _WIN32
void secure_test_coordinator(const fs::path& path)
{
    HANDLE raw_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token))
        throw std::runtime_error("OpenProcessToken failed while securing test coordinator");
    const auto close_token = [](HANDLE handle) { if (handle) CloseHandle(handle); };
    const std::unique_ptr<void, decltype(close_token)> token(raw_token, close_token);

    DWORD required = 0;
    (void)GetTokenInformation(raw_token, TokenUser, nullptr, 0, &required);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || required == 0)
        throw std::runtime_error("cannot size current-user token information");
    std::vector<std::byte> token_data(required);
    if (!GetTokenInformation(raw_token, TokenUser, token_data.data(), required, &required))
        throw std::runtime_error("cannot read current-user token information");
    const auto* user = reinterpret_cast<const TOKEN_USER*>(token_data.data());

    std::array<std::byte, SECURITY_MAX_SID_SIZE> system_sid{};
    std::array<std::byte, SECURITY_MAX_SID_SIZE> administrators_sid{};
    DWORD system_size = static_cast<DWORD>(system_sid.size());
    DWORD administrators_size = static_cast<DWORD>(administrators_sid.size());
    if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, system_sid.data(), &system_size)
        || !CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, administrators_sid.data(), &administrators_size))
        throw std::runtime_error("cannot create well-known coordinator security identities");

    EXPLICIT_ACCESSW grants[3]{};
    PSID principals[]{user->User.Sid, system_sid.data(), administrators_sid.data()};
    for (std::size_t i = 0; i < std::size(grants); ++i)
    {
        grants[i].grfAccessPermissions = FILE_ALL_ACCESS;
        grants[i].grfAccessMode = SET_ACCESS;
        grants[i].grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        grants[i].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        grants[i].Trustee.TrusteeType = TRUSTEE_IS_USER;
        grants[i].Trustee.ptstrName = static_cast<LPWSTR>(principals[i]);
    }

    PACL raw_acl = nullptr;
    const auto acl_error = SetEntriesInAclW(static_cast<ULONG>(std::size(grants)), grants, nullptr, &raw_acl);
    if (acl_error != ERROR_SUCCESS)
        throw std::runtime_error("SetEntriesInAclW failed while securing test coordinator");
    const std::unique_ptr<void, decltype(&LocalFree)> acl(raw_acl, LocalFree);

    const auto error = SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        user->User.Sid, nullptr, raw_acl, nullptr);
    if (error != ERROR_SUCCESS)
        throw std::runtime_error("SetNamedSecurityInfoW failed while securing test coordinator");
}
#endif

void check(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

template<class Error, class Function>
Error rejects(Function&& action)
{
    try
    {
        action();
    }
    catch (const Error& error)
    {
        return error;
    }
    throw std::runtime_error("unexpected acceptance");
}

ObjectIdentity fake_identity(std::uint8_t number, IdentityBackend backend = IdentityBackend::linux_filesystem,
    std::uint64_t volume = 42)
{
    return {backend, volume, {number}};
}

ApprovalBinding binding(ObjectIdentity store = fake_identity(10), std::optional<std::uint64_t> previous = std::nullopt)
{
    return {pair, release_mode, store, fake_identity(20, store.backend), fake_identity(30, store.backend), previous};
}

ObjectIdentity object_on(const ObjectIdentity& root, std::uint8_t number)
{
    return fake_identity(number, root.backend, root.volume);
}

ApprovedOperation file(const ApprovalBinding& pair_binding, RelativePath path = {u8"note"})
{
    return {create_file, right, std::move(path),
        {pair_binding.left_root, ExpectedPresent{object_on(pair_binding.left_root, 21), EntryType::regular_file, content}},
        {pair_binding.right_root, ExpectedAbsent{}}};
}

RecoveryInfo staged(const ApprovalBinding& pair_binding)
{
    return {RecoveryArtifact{{u8"stage"}, object_on(pair_binding.right_root, 32)}, {}};
}

void repair_crc(std::vector<std::uint8_t>& bytes)
{
    auto crc = detail::crc32c(std::span(bytes).first(bytes.size() - 4));
    for (auto& byte : std::span(bytes).last<4>())
    {
        byte = static_cast<std::uint8_t>(crc);
        crc >>= 8;
    }
}

void test_conflict_record_round_trip()
{
    auto context = binding(fake_identity(10, IdentityBackend::windows_ntfs), 1);
    context.previous_snapshot_digest = ExecutionDigest{0x34};
    auto operation = file(context);
    operation.kind = ExecutionOperation::replace_file;
    const auto original = object_on(context.right_root, 41);
    operation.destination.observation = ExpectedPresent{original, EntryType::regular_file, content};
    ExecutionJournal journal(run, ExecutionApproval(context, {operation}));
    const auto legacy = serialize_execution_journal(journal);
    check(legacy[8] == 9 && deserialize_execution_journal(legacy) == journal,
        "ordinary journals must remain readable in version 9");

    const auto foreign = object_on(context.right_root, 42);
    ConflictCopy copy{object_on(context.store, 51), detail::ConflictStaging::name(run),
        ConflictReason::foreign_identity, foreign, {}};
    journal.record_conflict(copy);
    const auto round_trip = [&]
    {
        const auto bytes = serialize_execution_journal(journal);
        check(bytes[8] == 10 && deserialize_execution_journal(bytes) == journal,
            "version 10 lost conflict evidence");
    };
    round_trip();
    rejects<ExecutionJournalError>([&] { journal.prepare_publication({}); });
    rejects<ExecutionJournalError>([&] { journal.cancel_unstarted(); });
    rejects<ExecutionJournalError>([&] { journal.begin(0, {}); });
    copy.state = ConflictCopyState::created;
    copy.object = original;
    rejects<ExecutionJournalError>([&] { journal.record_conflict(copy); });
    copy.object = object_on(context.store, 52);
    journal.record_conflict(copy);
    round_trip();
    copy.state = ConflictCopyState::stage_ready;
    journal.record_conflict(copy);
    round_trip();
    copy.state = ConflictCopyState::secured;
    copy.recovered = true;
    journal.record_conflict(copy);
    round_trip();
    check(!journal.operations_completed() && !journal.terminal(), "a saved copy is not a resolved synchronization");
}

void test_round_trip()
{
    const auto context = binding();
    const ApprovedOperation parent{create_directory, right, {u8"folder"},
        {context.left_root, ExpectedPresent{object_on(context.left_root, 22), EntryType::directory, {}}},
        {context.right_root, ExpectedAbsent{}}};
    auto child = file(context, {u8"folder", u8"\u00e9.txt"});
    child.source.parent = object_on(context.left_root, 22);
    child.destination.parent = CreatedParent{0};
    ExecutionJournal journal(run, ExecutionApproval(context, {parent, child}));
    auto round_trip = [&]
    {
        const auto bytes = serialize_execution_journal(journal);
        check(deserialize_execution_journal(bytes) == journal, "journal round trip lost state");
        check(std::ranges::equal(std::span(bytes).first<8>(), std::array<std::uint8_t, 8>{'S','T','N','G','E','X','E','C'}),
            "unexpected journal magic");
    };
    round_trip();
    rejects<ExecutionJournalError>([&] { journal.begin(1, staged(context)); });
    rejects<ExecutionJournalError>([&] { journal.complete(0, object_on(context.right_root, 31)); });
    journal.begin(0, {});
    round_trip();
    journal.complete(0, object_on(context.right_root, 31));
    journal.begin(1, staged(context));
    round_trip();
    rejects<ExecutionJournalError>([&] { journal.complete(1, object_on(context.right_root, 33)); });
    journal.complete(1, object_on(context.right_root, 32));
    check(journal.operations_completed(), "operation completion was not tracked");
    round_trip();
}

void test_approval_and_recovery_validation()
{
    const auto context = binding();
    auto invalid = [&](ApprovedOperation op, const ApprovalBinding& b)
    {
        rejects<ExecutionJournalError>([&] { (void)ExecutionApproval(b, {op}); });
    };

    auto op = file(context);
    op.destination.observation = UnknownObservation{};
    invalid(op, context);
    op = file(context);
    op.source.observation = ExpectedPresent{object_on(context.left_root, 21), EntryType::regular_file, {}};
    invalid(op, context);
    op = file(context, {u8"..", u8"outside"});
    invalid(op, context);
    op = file(context);
    op.destination.parent = CreatedParent{0};
    invalid(op, context);
    op = file(context);
    op.target = left;
    invalid(op, context);
    op = file(context);
    rejects<ExecutionJournalError>([&] { (void)ExecutionApproval(context, {op, op}); });

    auto stale = context;
    stale.previous_generation = 0;
    invalid(op, stale);
    stale.previous_generation = 1;
    auto remove = ApprovedOperation{ExecutionOperation::remove_file, right, {u8"note"},
        {context.left_root, ExpectedAbsent{}},
        {context.right_root, ExpectedPresent{object_on(context.right_root, 36), EntryType::regular_file, content}}};
    invalid(remove, context);
    stale.mode = SyncMode::contribute;
    invalid(remove, stale);
    stale.mode = SyncMode::echo;
    ExecutionJournal removal(run, ExecutionApproval(stale, {remove}));
    rejects<ExecutionJournalError>([&] { removal.begin(0, {}); });
    rejects<ExecutionJournalError>([&]
    {
        removal.begin(0, {{}, RecoveryArtifact{{u8"backup"}, object_on(context.right_root, 35)}});
    });
    removal.begin(0, {{}, RecoveryArtifact{{u8"backup"}, object_on(context.right_root, 36)}});
    removal.complete(0, std::nullopt);
    check(deserialize_execution_journal(serialize_execution_journal(removal)) == removal,
        "removal recovery information did not round trip");
}

void test_corrupt_bytes()
{
    const auto context = binding();
    const auto bytes = serialize_execution_journal(ExecutionJournal(run, ExecutionApproval(context, {file(context)})));
    for (std::size_t length = 0; length < bytes.size(); ++length)
        rejects<ExecutionJournalError>([&] { (void)deserialize_execution_journal(std::span(bytes).first(length)); });

    auto bad = bytes;
    bad.back() ^= 1;
    rejects<ExecutionJournalError>([&] { (void)deserialize_execution_journal(bad); });
    bad = bytes;
    bad[8] = 10;
    repair_crc(bad);
    rejects<ExecutionJournalError>([&] { (void)deserialize_execution_journal(bad); });
    bad = bytes;
    bad[bad.size() - 16] = 2; // Completed progress without recovery or a result.
    repair_crc(bad);
    rejects<ExecutionJournalError>([&] { (void)deserialize_execution_journal(bad); });
    bad = bytes;
    bad.insert(bad.end() - 4, 0);
    repair_crc(bad);
    rejects<ExecutionJournalError>([&] { (void)deserialize_execution_journal(bad); });
}

void test_directory_removal_journal_receipt()
{
    auto context = binding();
    context.store.backend = context.left_root.backend = context.right_root.backend = IdentityBackend::windows_ntfs;
    context.previous_generation = 1;
    const auto identity = object_on(context.right_root, 22);
    const ApprovedOperation operation{ExecutionOperation::remove_empty_directory, right, {u8"empty"},
        {context.left_root, ExpectedAbsent{}}, {context.right_root, ExpectedPresent{identity, EntryType::directory, {}}}};

    ExecutionJournal journal(run, ExecutionApproval(context, {operation}));
    journal.begin(0, {});
    rejects<ExecutionJournalError>([&] { (void)serialize_execution_journal(journal); });
    rejects<ExecutionJournalError>([&] { journal.start_directory_removal(0, object_on(context.right_root, 23), {}); });
    journal.start_directory_removal(0, identity, {});
    check(deserialize_execution_journal(serialize_execution_journal(journal)) == journal,
        "directory removal intent lost its approved identity");
    rejects<ExecutionJournalError>([&] { journal.complete(0, std::nullopt); });

    auto contradictory = serialize_execution_journal(journal);
    contradictory[contradictory.size() - 14] = 1; // Removed status, but operation still begun.
    repair_crc(contradictory);
    rejects<ExecutionJournalError>([&] { (void)deserialize_execution_journal(contradictory); });

    auto uncertain = journal;
    uncertain.record_directory_removal(0, DirectoryRemovalProgress::uncertain);
    rejects<ExecutionJournalError>([&] { uncertain.record_directory_removal(0, DirectoryRemovalProgress::removed); });
    rejects<ExecutionJournalError>([&] { uncertain.complete(0, std::nullopt); });
    journal.record_directory_removal(0, DirectoryRemovalProgress::removed);
    journal.complete(0, std::nullopt);
    const auto reopened = deserialize_execution_journal(serialize_execution_journal(journal));
    check(reopened == journal && reopened.operations_completed()
        && reopened.progress()[0].removal->object == identity, "directory removal lost its verified receipt");
}

void test_v5_journal_without_backup_is_readable()
{
    const auto context = binding();
    const ExecutionJournal journal(run, ExecutionApproval(context, {file(context)}));
    auto legacy = serialize_execution_journal(journal);
    legacy[8] = 8;
    legacy.erase(legacy.end() - 14); // v8 has no removal record flag.
    repair_crc(legacy);
    check(deserialize_execution_journal(legacy) == journal, "v8 journal lost its original operation state");
    legacy[8] = 7;
    legacy.erase(legacy.end() - 19, legacy.end() - 17); // v7 has no ancestor count.
    repair_crc(legacy);
    check(deserialize_execution_journal(legacy) == journal, "v7 journal lost its original operation state");
    legacy[8] = 6;
    legacy.erase(legacy.end() - 8, legacy.end() - 4); // v6 has no cleanup count.
    repair_crc(legacy);
    check(deserialize_execution_journal(legacy) == journal, "v6 journal lost its original operation state");
    legacy[8] = 5;
    legacy.erase(legacy.end() - 12); // v5 has no per-operation backup flag.
    repair_crc(legacy);
    check(deserialize_execution_journal(legacy) == journal, "v5 journal lost its original operation state");
}

void test_v1_journal_reopens_as_active()
{
    const auto context = binding();
    ExecutionJournal journal(run, ExecutionApproval(context, {file(context)}));
    journal.begin(0, staged(context));
    auto legacy = serialize_execution_journal(journal);
    legacy[8] = 1;
    legacy.erase(legacy.end() - 15, legacy.end() - 4); // v1 has no installation flag, run state or recovery count.
    constexpr auto binding_fields = 8 + 4 + 16 + 16 + 1 + 3 * (1 + 8 + 16) + 8;
    const auto plan = binding_fields + 4 * 4 + pair.left.location.size() + pair.left.identity.size()
        + pair.right.location.size() + pair.right.identity.size();
    legacy.erase(legacy.begin() + plan, legacy.begin() + plan + 3);
    // One planned create-file record: count, tags, name and both conditions.
    constexpr auto operation_bytes = 4 + 2 + 2 + 4 + 4 + (1 + 25 + 1 + 25 + 1 + 8 + 32) + (1 + 25 + 1);
    legacy.erase(legacy.begin() + plan + operation_bytes, legacy.begin() + plan + operation_bytes + 4);
    repair_crc(legacy);
    const auto reopened = deserialize_execution_journal(legacy);
    check(reopened == journal && reopened.state() == ExecutionRunState::active && !reopened.terminal(),
        "a legacy unfinished journal was treated as terminal");
}

#if defined(__linux__) || defined(_WIN32)
class Fixture
{
public:
    explicit Fixture(bool with_file = true)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto parent = fs::canonical(fs::temp_directory_path());
        for (int attempt = 0; attempt < 20; ++attempt)
        {
            root = parent / ("synctoy-execution-" + std::to_string(stamp) + "-" + std::to_string(attempt));
            if (fs::create_directory(root))
            {
                fs::create_directory(coordinator());
#ifdef _WIN32
                secure_test_coordinator(coordinator());
#endif
                fs::create_directory(store());
                fs::create_directory(other_store());
                fs::create_directory(left_root());
                fs::create_directory(right_root());
                fs::create_directory(staging());
                if (with_file)
                    write(left_root() / "note", "abc");
                return;
            }
        }
        throw std::runtime_error("cannot claim execution fixture directory");
    }

    ~Fixture() { std::error_code error; fs::remove_all(root, error); }

    fs::path coordinator() const { return root / "coordinator"; }
    fs::path store() const { return root / "store"; }
    fs::path other_store() const { return root / "other-store"; }
    fs::path journal() const { return coordinator() / "EXECUTION.journal"; }
    fs::path left_root() const { return root / "left"; }
    fs::path right_root() const { return root / "right"; }
    fs::path staging() const { return root / "staging"; }

    SyncPair sync_pair() const
    {
        return {pair.id, {left_root().u8string(), u8"left-id"}, {right_root().u8string(), u8"right-id"}};
    }

    ApprovalBinding context(const ExecutionJournalSession& session, std::optional<std::uint64_t> previous = {}) const
    {
        ApprovalBinding result{sync_pair(), release_mode, session.store_identity(), inspect_execution_object(left_root()).identity,
            inspect_execution_object(right_root()).identity, previous};
        result.approved_inventory = session.capture_inventory(result);
        return result;
    }

    ApprovedOperation approved_file(const ApprovalBinding& binding) const
    {
        auto approved = file(binding);
        approved.source.observation = inspect_execution_object(left_root(), {u8"note"});
        return approved;
    }

    RecoveryInfo prepare_file() const
    {
        write(staging() / "stage", "abc");
        return {RecoveryArtifact{{u8"stage"}, inspect_execution_object(staging(), {u8"stage"}).identity}, {}};
    }

    static void write(const fs::path& path, std::string_view contents)
    {
        std::ofstream out(path, std::ios::binary);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << contents;
        out.close();
    }

private:
    fs::path root;
};

void test_generation_conflict()
{
    Fixture temp;
    const SnapshotStore store(temp.store());
    check(std::holds_alternative<Published>(store.publish({temp.sync_pair(), 1, {}, {}}, std::nullopt)),
        "failed to prepare snapshot");
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto initial = temp.context(session);
    const auto error = rejects<ExecutionGenerationConflict>([&]
    {
        session.start(run, ExecutionApproval(initial, {temp.approved_file(initial)}));
    });
    check(error.actual_generation() == 1 && !fs::exists(temp.journal()), "stale approval created a journal");
    const auto later = temp.context(session, 2);
    check(rejects<ExecutionGenerationConflict>([&]
    {
        session.start(run, ExecutionApproval(later, {temp.approved_file(later)}));
    }).actual_generation() == 1, "wrong generation conflict value");
    check(rejects<std::system_error>([&] { (void)store.publish({temp.sync_pair(), 2, {}, {}}, 1); }).code()
        == std::errc::resource_unavailable_try_again, "recursive publication did not fail promptly");
    auto valid = temp.context(session, 1);
    auto wrong_store = valid;
    wrong_store.store.object[0] ^= 0x80;
    rejects<ExecutionJournalError>([&] { session.start(run, ExecutionApproval(wrong_store, {})); });
    session.start(run, ExecutionApproval(valid, {temp.approved_file(valid)}));
    check(session.journal() && fs::exists(temp.journal()) && store.load_latest(temp.sync_pair())->generation == 1,
        "journal creation changed the baseline");
}

void test_coordinator_excludes_other_stores()
{
    Fixture temp;
    ExecutionJournalSession first(temp.coordinator(), temp.store());
    bool contention = false;
    bool same_store_contention = false;
    std::exception_ptr unexpected;
    const auto other_coordinator = temp.other_store() / "other-coordinator";
    fs::create_directory(other_coordinator);
    std::thread second([&]
    {
        try
        {
            contention = rejects<std::system_error>([&]
            {
                ExecutionJournalSession other(temp.coordinator(), temp.other_store());
            }).code().value() != 0;
            same_store_contention = rejects<std::system_error>([&]
            {
                ExecutionJournalSession other(other_coordinator, temp.store());
            }).code().value() != 0;
        }
        catch (...)
        {
            unexpected = std::current_exception();
        }
    });
    second.join();
    if (unexpected)
        std::rethrow_exception(unexpected);
    check(contention && same_store_contention, "execution or publication lock was bypassed");
}

#ifdef _WIN32
void make_interrupted_run(const Fixture& temp, bool complete)
{
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto initial = temp.context(session);
    session.start(run, ExecutionApproval(initial, {temp.approved_file(initial)}));
    const auto recovery = temp.prepare_file();
    session.begin(0, recovery);
    if (complete)
    {
        fs::rename(temp.staging() / "stage", temp.right_root() / "note");
        session.complete(0, recovery.staged->identity);
    }
}
#endif

void test_reopened_journal_requires_recovery()
{
    for (const bool complete : {false, true})
    {
        Fixture temp;
#ifdef __linux__
        const auto child = fork();
        check(child >= 0, "cannot start crash simulation");
        if (child == 0)
        {
            try
            {
                ExecutionJournalSession session(temp.coordinator(), temp.store());
                const auto initial = temp.context(session);
                session.start(run, ExecutionApproval(initial, {temp.approved_file(initial)}));
                const auto recovery = temp.prepare_file();
                session.begin(0, recovery);
                if (complete)
                {
                    fs::rename(temp.staging() / "stage", temp.right_root() / "note");
                    session.complete(0, recovery.staged->identity);
                }
                _exit(0); // Skip all C++ cleanup while holding both locks.
            }
            catch (...)
            {
                _exit(1);
            }
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "crash setup failed");
#else
        make_interrupted_run(temp, complete);
#endif
        {
            ExecutionJournalSession reopened(temp.coordinator(), temp.store());
            check(reopened.recovery_required() && reopened.journal() && reopened.journal()->run_id() == run,
                "reopened journal was not recognized");
            const auto& operation = reopened.journal()->progress().front();
            check(operation.progress == (complete ? OperationProgress::completed : OperationProgress::begun)
                && operation.recovery && operation.recovery->staged->path == RelativePath{u8"stage"},
                "recovery did not recover the durable operation evidence");
            check(reopened.journal()->operations_completed() == complete, "completion was not persisted");
            rejects<ExecutionJournalError>([&] { reopened.complete(0, object_on(reopened.store_identity(), 32)); });
            const auto initial = temp.context(reopened);
            rejects<ExecutionJournalError>([&] { reopened.start(another_run, ExecutionApproval(initial, {temp.approved_file(initial)})); });
        }
        rejects<ExecutionJournalError>([&] { ExecutionJournalSession other(temp.coordinator(), temp.other_store()); });
        check(!SnapshotStore(temp.store()).load_latest(temp.sync_pair()), "crash simulation changed CURRENT");
    }
}

void test_live_identity_and_content_changes()
{
    Fixture temp;
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    const auto operation = temp.approved_file(context);
    const auto& file_evidence = std::get<ExpectedPresent>(operation.source.observation);
    check(file_evidence.content && file_evidence.content->size == 3
        && file_evidence.content->sha256 == ExecutionDigest{
            0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
            0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad},
        "live SHA-256 disagrees with the known digest of abc");

    session.start(run, ExecutionApproval(context, {operation}));
    session.verify_operation(0);
    const auto source = temp.left_root() / "note";
    Fixture::write(source, "xyz");
    rejects<ExecutionJournalError>([&] { session.verify_operation(0); });
    Fixture::write(source, "abc");
    fs::rename(source, temp.left_root() / "old-note");
    Fixture::write(source, "abc");
    rejects<ExecutionJournalError>([&] { session.verify_operation(0); });
    fs::remove(source);
    fs::rename(temp.left_root() / "old-note", source);

    Fixture::write(temp.right_root() / "note", "abc");
    rejects<ExecutionJournalError>([&] { session.begin(0, temp.prepare_file()); });
    fs::remove(temp.right_root() / "note");
    auto old_root = temp.right_root();
    old_root += "-old";
    fs::rename(temp.right_root(), old_root);
    fs::create_directory(temp.right_root());
    rejects<ExecutionJournalError>([&] { session.verify_operation(0); });
    fs::remove(temp.right_root());
#ifdef __linux__
    fs::create_directory_symlink(old_root, temp.right_root());
    rejects<std::system_error>([&] { session.verify_operation(0); });
    fs::remove(temp.right_root());
#endif
    fs::rename(old_root, temp.right_root());
    session.verify_operation(0);
    check(session.journal()->progress().front().progress == OperationProgress::planned,
        "an identity failure advanced the journal");
}

void test_parent_identity()
{
    Fixture temp(false);
    fs::create_directory(temp.left_root() / "dir");
    fs::create_directory(temp.right_root() / "dir");
    Fixture::write(temp.left_root() / "dir" / "note", "abc");
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    auto operation = file(context, {u8"dir", u8"note"});
    operation.source = {inspect_execution_object(temp.left_root(), {u8"dir"}).identity,
        inspect_execution_object(temp.left_root(), operation.path)};
    operation.destination.parent = inspect_execution_object(temp.right_root(), {u8"dir"}).identity;
    session.start(run, ExecutionApproval(context, {operation}));
    session.verify_operation(0);
    fs::rename(temp.right_root() / "dir", temp.right_root() / "old-dir");
    fs::create_directory(temp.right_root() / "dir");
    rejects<ExecutionJournalError>([&] { session.verify_operation(0); });
}

void test_publication_and_reuse()
{
    Fixture temp(false);
    const PairSnapshot next{temp.sync_pair(), 1, {}, {}};
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        const auto initial = temp.context(session);
        session.start(run, ExecutionApproval(initial, {}));
        const auto result = session.publish(next);
        check(std::holds_alternative<Published>(result) && session.journal()->state() == ExecutionRunState::committed
            && !session.recovery_required(), "publication did not durably complete the run");
    }
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        const auto context = temp.context(session, 1);
        check(session.journal()->state() == ExecutionRunState::committed && session.journal()->publication_digest(),
            "committed journal was not recovered");
        rejects<ExecutionJournalError>([&] { session.start(run, ExecutionApproval(context, {})); });
        session.start(another_run, ExecutionApproval(context, {}));
    }
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        check(session.recovery_required(), "abandoned planned run was not detected");
        rejects<ExecutionJournalError>([&] { session.cancel_unstarted(run); });
        session.cancel_unstarted(another_run);
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    check(session.journal()->state() == ExecutionRunState::cancelled && !session.recovery_required(),
        "explicit cancellation was not durable");
    check(SnapshotStore(temp.store()).load_latest(temp.sync_pair()) == next,
        "cancellation changed the published snapshot");
}

void test_publication_failure()
{
    Fixture temp(false);
    const PairSnapshot next{temp.sync_pair(), 1, {}, {}};
    Fixture::write(temp.store() / "snapshot-00000000000000000001.bin", "orphan");
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        session.start(run, ExecutionApproval(temp.context(session), {}));
        rejects<std::system_error>([&] { (void)session.publish(next); });
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    check(session.recovery_required() && session.journal()->state() == ExecutionRunState::publication_failed
        && !SnapshotStore(temp.store()).load_latest(temp.sync_pair()), "failed publication was not retained");
    rejects<ExecutionJournalError>([&] { session.cancel_unstarted(run); });
    rejects<ExecutionJournalError>([&] { session.reconcile_publication(run); });
    rejects<ExecutionJournalError>([&] { session.start(another_run, ExecutionApproval(temp.context(session), {})); });
}

void test_publish_completed_target()
{
    Fixture temp;
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto initial = temp.context(session);
    session.start(run, ExecutionApproval(initial, {temp.approved_file(initial)}));
    const auto recovery = temp.prepare_file();
    session.begin(0, recovery);
    fs::rename(temp.staging() / "stage", temp.right_root() / "note");
    Fixture::write(temp.right_root() / "note", "xyz");
    rejects<ExecutionJournalError>([&] { session.complete(0, recovery.staged->identity); });
    Fixture::write(temp.right_root() / "note", "abc");
    session.complete(0, recovery.staged->identity);

    const auto next = session.verify_result();
    auto invalid = next;
    invalid.right.entries.clear();
    rejects<ExecutionJournalError>([&] { (void)session.publish(invalid); });
    check(session.journal()->state() == ExecutionRunState::active, "invalid candidate advanced journal");
    check(std::holds_alternative<Published>(session.publish(next)), "verified completed target was not published");
}

#ifdef __linux__
void test_uncertain_publication()
{
    Fixture temp(false);
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        session.start(run, ExecutionApproval(temp.context(session), {}));
        const auto result = detail::publish_execution_snapshot(session, {temp.sync_pair(), 1, {}, {}},
            [](detail::PublishOperation operation) noexcept
            {
                return operation == detail::PublishOperation::sync_current_directory
                    ? std::make_error_code(std::errc::io_error) : std::error_code{};
            });
        check(std::holds_alternative<PublicationUncertain>(result) && session.recovery_required(),
            "uncertain publication did not gate the run");
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    check(session.journal()->state() == ExecutionRunState::publication_uncertain, "uncertain state was not durable");
    rejects<ExecutionJournalError>([&] { session.start(another_run, ExecutionApproval(temp.context(session, 1), {})); });
    rejects<ExecutionJournalError>([&] { session.reconcile_publication(another_run); });
    session.reconcile_publication(run);
    check(session.journal()->state() == ExecutionRunState::committed, "matching publication could not be reconciled");
}

void test_crash_with_publication_intent()
{
    for (const bool marker_switched : {false, true})
    {
        Fixture temp(false);
        const auto child = fork();
        check(child >= 0, "cannot start a publication crash fixture");
        if (child == 0)
        {
            try
            {
                ExecutionJournalSession session(temp.coordinator(), temp.store());
                session.start(run, ExecutionApproval(temp.context(session), {}));
                using detail::PublishOperation;
                const auto before = [](PublishOperation phase) noexcept
                {
                    if (phase == PublishOperation::replace_current) _exit(0);
                    return std::error_code{};
                };
                const auto after = [](PublishOperation phase) noexcept
                {
                    if (phase == PublishOperation::sync_current_directory) _exit(0);
                    return std::error_code{};
                };
                (void)detail::publish_execution_snapshot(session, {temp.sync_pair(), 1, {}, {}},
                    marker_switched ? +after : +before);
                _exit(3);
            }
            catch (...)
            {
                _exit(2);
            }
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "publication crash did not reach the requested phase");

        const SnapshotStore store(temp.store());
        if (!marker_switched)
        {
            check(!store.load_latest(temp.sync_pair()), "crash before marker switch published a snapshot");
            // Simulate an independent publisher (or repair) installing the
            // same generation number with different inventory bytes.
            fs::remove(temp.store() / "snapshot-00000000000000000001.bin");
            PairSnapshot unrelated{temp.sync_pair(), 1, {}, {}};
            unrelated.right.entries.push_back({{u8"other"}, EntryType::directory, {}, {}});
            check(std::holds_alternative<Published>(store.publish(unrelated, {})), "cannot prepare competing receipt");
        }
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        check(session.recovery_required() && session.journal()->state() == ExecutionRunState::publishing,
            "crash lost the durable publication intent");
        rejects<ExecutionJournalError>([&] { session.start(another_run, ExecutionApproval(temp.context(session, 1), {})); });
        if (marker_switched)
        {
            session.reconcile_publication(run);
            check(!session.recovery_required() && session.journal()->state() == ExecutionRunState::committed,
                "post-switch crash could not be reconciled");
        }
        else
            rejects<ExecutionJournalError>([&] { session.reconcile_publication(run); });
    }
}
#endif

void test_pinned_parent_and_source()
{
    Fixture temp(false);
    fs::create_directory(temp.left_root() / "p");
    fs::create_directory(temp.right_root() / "p");
    Fixture::write(temp.left_root() / "p" / "note", "abc");
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    auto operation = file(context, {u8"p", u8"note"});
    operation.source = {inspect_execution_object(temp.left_root(), {u8"p"}).identity,
        inspect_execution_object(temp.left_root(), operation.path)};
    operation.destination.parent = inspect_execution_object(temp.right_root(), {u8"p"}).identity;
    session.start(run, ExecutionApproval(context, {operation}));
    auto pinned = session.prepare_operation(0);
    session.revalidate(pinned);

    fs::rename(temp.right_root() / "p", temp.right_root() / "old-p");
    fs::create_directory(temp.right_root() / "p");
    rejects<ExecutionJournalError>([&] { (void)detail::ExecutionStaging::prepare(session, pinned); });
    check(fs::is_empty(temp.right_root() / "p") && fs::is_empty(temp.right_root() / "old-p")
        && !session.journal()->progress()[0].staging, "changed parent accepted staging");
    fs::remove(temp.right_root() / "p");
    fs::rename(temp.right_root() / "old-p", temp.right_root() / "p");
    fs::rename(temp.left_root() / "p" / "note", temp.left_root() / "p" / "old-note");
    Fixture::write(temp.left_root() / "p" / "note", "abc");
    rejects<ExecutionJournalError>([&] { session.revalidate(pinned); });
}

void test_staging()
{
    Fixture temp;
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
    RecoveryArtifact artifact;
    {
        auto prepared = session.prepare_operation(0);
        artifact = detail::ExecutionStaging::prepare(session, prepared);
        const auto status = session.journal()->progress()[0].staging;
        check(status && status->progress == StagingProgress::ready && status->object == artifact.identity
            && status->parent == context.right_root, "verified staging result was not journaled");
        session.revalidate(prepared);
#ifdef __linux__
        const auto stage = temp.right_root() / fs::path(artifact.path.back());
        const auto saved = temp.right_root() / "saved-stage";
        fs::rename(stage, saved);
        Fixture::write(stage, "abc");
        rejects<ExecutionJournalError>([&] { session.revalidate(prepared); });
        fs::remove(stage);
        fs::rename(saved, stage);
#endif
    }
    const auto observed = inspect_execution_object(temp.right_root(), artifact.path);
    check(observed.identity == artifact.identity
        && observed.content == inspect_execution_object(temp.left_root(), {u8"note"}).content,
        "staging content does not match the approval");
    check(!fs::exists(temp.right_root() / "note"), "staging installed the destination");
}

void test_staging_collision()
{
    Fixture temp;
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
    const auto name = detail::ExecutionStaging::name(run, 0);
    Fixture::write(temp.right_root() / fs::path(name), "collision");
    const auto existing = inspect_execution_object(temp.right_root(), {name});
    auto prepared = session.prepare_operation(0);
    rejects<ExecutionNameCollision>([&] { (void)detail::ExecutionStaging::prepare(session, prepared); });
    const auto stage = session.journal()->progress()[0].staging;
    check(stage && stage->progress == StagingProgress::collision && !stage->object && session.recovery_required(),
        "collision was not recorded as an unowned failed stage");
    check(session.inspect_staging(run, 0) == StagingObservation::unowned,
        "inspection attributed the foreign staging occupant to the run");
    check(inspect_execution_object(temp.right_root(), {name}) == existing && !fs::exists(temp.right_root() / "note"),
        "staging collision changed an existing entry");
}

void test_partial_staging()
{
    Fixture temp;
    constexpr std::size_t length = 200'000;
    Fixture::write(temp.left_root() / "note", std::string(length, 's'));
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        const auto context = temp.context(session);
        session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
        auto prepared = session.prepare_operation(0);
        rejects<std::system_error>([&]
        {
            (void)detail::ExecutionStaging::prepare(session, prepared, [](detail::StagingCheckpoint point) noexcept
            {
                return point == detail::StagingCheckpoint::written ? std::make_error_code(std::errc::io_error) : std::error_code{};
            });
        });
        check(session.recovery_required(), "partial write did not block the session");
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto stage = session.journal()->progress()[0].staging;
    check(session.recovery_required() && stage && stage->progress == StagingProgress::failed && stage->object,
        "partial stage ownership disappeared");
    check(session.inspect_staging(run, 0) == StagingObservation::incomplete,
        "inspection treated a partial write as a ready artifact");
    rejects<ExecutionJournalError>([&] { (void)session.recover_new_file(run, 0); });
    const auto path = temp.right_root() / fs::path(stage->path.back());
    check(fs::file_size(path) > 0 && fs::file_size(path) < length && !fs::exists(temp.right_root() / "note"),
        "partial data was cleaned up or incorrectly installed");
}

#ifdef __linux__
void test_staging_abort()
{
    Fixture temp;
    const auto child = fork();
    check(child >= 0, "cannot simulate a staging abort");
    if (child == 0)
    {
        try
        {
            ExecutionJournalSession session(temp.coordinator(), temp.store());
            const auto context = temp.context(session);
            session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
            auto prepared = session.prepare_operation(0);
            (void)detail::ExecutionStaging::prepare(session, prepared, [](detail::StagingCheckpoint point) noexcept
            {
                if (point == detail::StagingCheckpoint::written)
                    _exit(0);
                return std::error_code{};
            });
            _exit(2);
        }
        catch (...)
        {
            _exit(1);
        }
    }
    int status{};
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "staging crash phase not reached");
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto stage = session.journal()->progress()[0].staging;
    check(session.recovery_required() && stage && stage->progress == StagingProgress::created && stage->object
        && fs::exists(temp.right_root() / fs::path(stage->path.back())) && !fs::exists(temp.right_root() / "note"),
        "interrupted stage was lost or treated as complete");
    rejects<ExecutionJournalError>([&] { session.cancel_unstarted(run); });
}
#endif

void test_cli_approval_rejects_late_changes()
{
    Fixture temp;
    const auto left = scan_directory(temp.left_root());
    const auto right = scan_directory(temp.right_root());
    const auto path = temp.left_root() / "note";
    const auto time = fs::last_write_time(path);

    auto approve = [&]
    {
        return detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(),
            SyncMode::echo, std::nullopt, left, right);
    };
    fs::last_write_time(path, time - std::chrono::hours(1));
    rejects<ExecutionJournalError>([&] { (void)approve(); });
    fs::last_write_time(path, time);

    const auto ready = approve();
    const auto& binding = ready.approval.binding();
    check(ready.approval.operations().size() == 1 && !fs::exists(temp.journal())
        && !fs::exists(temp.store() / "PUBLISH.lock"), "approval capture was not read-only");

    const auto old_coordinator = temp.staging() / "original-coordinator";
    fs::rename(temp.coordinator(), old_coordinator);
    fs::create_directory(temp.coordinator());
    rejects<ExecutionJournalError>([&]
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store(), binding, ready.coordinator);
    });
    check(!fs::exists(temp.coordinator() / "EXECUTION.lock")
        && !fs::exists(temp.store() / "PUBLISH.lock"), "replaced metadata directory was opened for writing");
    fs::remove(temp.coordinator());
    fs::rename(old_coordinator, temp.coordinator());

    // A same-size edit with the old timestamp invalidates the approved digest.
    Fixture::write(path, "xyz");
    fs::last_write_time(path, time);
    ExecutionJournalSession session(temp.coordinator(), temp.store(), binding, ready.coordinator);
    rejects<ExecutionJournalError>([&] { session.start(run, ready.approval); });
    check(!fs::exists(temp.journal()) && !fs::exists(temp.right_root() / "note"),
        "stale approval created a journal or a destination");
}

void test_exclusive_installation()
{
    Fixture temp;
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
    auto prepared = session.prepare_operation(0);
    const auto result = session.install_new_file(prepared);
    const auto& operation = session.journal()->progress().front();
    check(operation.result == result && operation.progress == OperationProgress::completed
        && operation.installation->events == std::vector{InstallationEvent::intent, InstallationEvent::installed},
        "installation did not record its durable result");
    check(!fs::exists(temp.right_root() / fs::path(operation.staging->path.back()))
        && inspect_execution_object(temp.right_root(), {u8"note"}).identity == result,
        "installation did not move the verified object to the final name");
    check(std::holds_alternative<Published>(session.publish(session.verify_result())),
        "verified installation could not publish the snapshot");
}

#ifdef _WIN32
fs::path metadata_fixture;

void set_fixture_ntfs_time(const fs::path& path)
{
    // 1969-12-31 23:59:59.1234567 UTC, expressed independently of file_clock.
    constexpr auto ticks = 11'644'473'599ull * 10'000'000 + 1'234'567;
    const FILETIME time{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    const auto handle = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    check(handle != INVALID_HANDLE_VALUE, "cannot open NTFS timestamp fixture");
    const auto written = SetFileTime(handle, nullptr, nullptr, &time);
    CloseHandle(handle);
    check(written, "cannot set NTFS timestamp fixture");
}

std::error_code change_after_ntfs_listing(ScanOperation operation, const fs::path& path)
{
    if (operation == ScanOperation::inspect_entry && path == fs::path("sub") / "note")
    {
        Fixture::write(metadata_fixture, "new bytes");
        set_fixture_ntfs_time(metadata_fixture);
    }
    return {};
}

void test_ntfs_preview_uses_open_object_metadata()
{
    Fixture temp(false);
    fs::create_directory(temp.left_root() / "sub");
    fs::create_directory(temp.right_root() / "sub");
    metadata_fixture = temp.left_root() / "sub" / "note";
    Fixture::write(metadata_fixture, "abc");
    const auto before = scan_directory(temp.left_root());
    const auto right_scan = scan_directory(temp.right_root());
    const auto left_scan = detail::scan_directory(temp.left_root(), change_after_ntfs_listing);
    check(left_scan.complete(), "NTFS preview scan did not complete");
    const auto entry = std::ranges::find(left_scan.entries, fs::path("sub") / "note", &FileEntry::relative_path);
    check(entry != left_scan.entries.end() && entry->size == 9
        && detail::preview_timestamp(*entry) == SnapshotTime{-1, 123'456'700},
        "NTFS preview used stale directory metadata or lost FILETIME precision");

    const auto approve = [&](const ScanResult& scan)
    {
        return detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(),
            SyncMode::echo, std::nullopt, scan, right_scan);
    };
    rejects<ExecutionJournalError>([&] { (void)approve(before); });
    const auto result = approve(left_scan);
    const auto operations = result.approval.operations();
    check(operations.size() == 1, "NTFS approval did not retain the approved plan");
    const auto& source = std::get<ExpectedPresent>(operations.front().source.observation);
    check(source == inspect_execution_object(temp.left_root(), {u8"sub", u8"note"})
        && source.content->size == 9, "NTFS approval did not verify the scanned file");

    fs::last_write_time(metadata_fixture, *entry->last_write_time + std::chrono::hours(1));
    const auto changed = rejects<ExecutionJournalError>([&] { (void)approve(left_scan); });
    check(std::string_view(changed.what()).find("current last-write timestamp differs") != std::string_view::npos,
        "NTFS approval accepted a same-size timestamp change");
}

HANDLE open_ntfs_directory_for_delete(const fs::path& path)
{
    return CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}

std::array<fs::path, 2> guarded_directories;
std::array<DWORD, 2> directory_delete_errors;

void check_ntfs_delete_sharing(detail::InstallationCheckpoint phase) noexcept
{
    if (phase != detail::InstallationCheckpoint::at_native_rename)
        return;
    for (std::size_t i = 0; i < guarded_directories.size(); ++i)
    {
        const auto handle = open_ntfs_directory_for_delete(guarded_directories[i]);
        directory_delete_errors[i] = handle == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }
}

void test_ntfs_namespace_guard_lifetime()
{
    Fixture temp(false);
    const auto left_parent = temp.left_root() / "sub";
    const auto right_parent = temp.right_root() / "sub";
    fs::create_directory(left_parent);
    fs::create_directory(right_parent);
    Fixture::write(left_parent / "note", "abc");

    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    const RelativePath path{u8"sub", u8"note"};
    auto operation = file(context, path);
    operation.source = {inspect_execution_object(temp.left_root(), {u8"sub"}).identity,
        inspect_execution_object(temp.left_root(), path)};
    operation.destination.parent = inspect_execution_object(temp.right_root(), {u8"sub"}).identity;
    session.start(run, ExecutionApproval(context, {operation}));
    auto prepared = session.prepare_operation(0);
    const auto stage = detail::ExecutionStaging::prepare(session, prepared);

    guarded_directories = {temp.right_root(), right_parent};
    directory_delete_errors.fill(ERROR_SUCCESS);
    const auto installed = detail::ExecutionStaging::install(session, prepared, check_ntfs_delete_sharing);
    check(std::ranges::all_of(directory_delete_errors, [](DWORD error) { return error == ERROR_SHARING_VIOLATION; }),
        "NTFS admitted a competing DELETE handle during installation");
    check(installed == stage.identity && installed == inspect_execution_object(temp.right_root(), path).identity,
        "guarded NTFS installation substituted the staging object");
    for (const auto& directory : guarded_directories)
    {
        const auto handle = open_ntfs_directory_for_delete(directory);
        check(handle != INVALID_HANDLE_VALUE, "NTFS directory guard survived installation");
        CloseHandle(handle);
    }
}
#endif

fs::path racing_name;
#ifndef _WIN32
fs::path displaced_root;
#endif

void collide_at_native_rename(detail::InstallationCheckpoint phase) noexcept
{
    if (phase == detail::InstallationCheckpoint::at_native_rename)
        std::ofstream(racing_name, std::ios::binary) << "original";
}

#ifndef _WIN32
void replace_parent_before_validation(detail::InstallationCheckpoint phase) noexcept
{
    if (phase == detail::InstallationCheckpoint::before_validation)
    {
        std::error_code error;
        fs::rename(racing_name, displaced_root, error);
        if (!error)
            fs::create_directory(racing_name, error);
    }
}
#endif

void test_installation_collision()
{
    Fixture temp;
    racing_name = temp.right_root() / "note";
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        const auto context = temp.context(session);
        session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
        auto prepared = session.prepare_operation(0);
        const auto artifact = detail::ExecutionStaging::prepare(session, prepared);
        rejects<ExecutionNameCollision>([&]
        {
            (void)detail::ExecutionStaging::install(session, prepared, collide_at_native_rename);
        });
        const auto& op = session.journal()->progress().front();
        std::ifstream existing(racing_name, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(existing), {}};
        check(session.recovery_required() && op.installation->events.back() == InstallationEvent::collision
            && bytes == "original" && fs::exists(temp.right_root() / fs::path(artifact.path.back())),
            "installation collision clobbered an occupant or lost its staging evidence");
    }
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        rejects<ExecutionNameCollision>([&] { (void)session.recover_new_file(run, 0); });
        check(session.journal()->progress()[0].installation->events.back() == InstallationEvent::collision
            && fs::file_size(racing_name) == 8, "recovery modified a competing file");
    }
    fs::remove(racing_name); // An explicit external resolution in the fixture.
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto result = session.recover_new_file(run, 0);
    const auto& events = session.journal()->progress()[0].installation->events;
    check(result == inspect_execution_object(temp.right_root(), {u8"note"}).identity
        && events[events.size() - 2] == InstallationEvent::recovery_retry
        && events.back() == InstallationEvent::installed, "approved recovery did not record its retry");
}

void test_collision_before_staging()
{
    Fixture temp;
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
    auto prepared = session.prepare_operation(0);
    Fixture::write(temp.right_root() / "note", "original");
    rejects<ExecutionNameCollision>([&] { (void)session.install_new_file(prepared); });
    const auto& op = session.journal()->progress().front();
    check(session.recovery_required() && op.staging && op.staging->progress == StagingProgress::collision
        && !op.staging->object && fs::file_size(temp.right_root() / "note") == 8,
        "early destination collision was not recorded without staging");
    session.cancel_unstarted(run);
    check(session.journal()->state() == ExecutionRunState::cancelled
        && fs::file_size(temp.right_root() / "note") == 8, "safe early cancellation changed the destination");
}

void test_installation_parent_exchange()
{
    Fixture temp;
    racing_name = temp.right_root();
#ifndef _WIN32
    displaced_root = temp.right_root();
    displaced_root += "-displaced";
#endif

    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
    auto prepared = session.prepare_operation(0);
    const auto stage = detail::ExecutionStaging::prepare(session, prepared);
#ifdef _WIN32
    // A competing directory handle with delete access must prevent entry
    // into the protected rename phase.
    const auto handle = open_ntfs_directory_for_delete(racing_name);
    check(handle != INVALID_HANDLE_VALUE, "cannot prepare competing NTFS directory handle");
    const std::unique_ptr<void, decltype(&CloseHandle)> competing(handle, &CloseHandle);
    const auto error = rejects<std::system_error>([&] { (void)session.install_new_file(prepared); });
    check(error.code().value() == ERROR_SHARING_VIOLATION, "NTFS did not report the conflicting DELETE handle");
    const auto& op = session.journal()->progress().front();
    check(!session.recovery_required() && !op.installation
        && !fs::exists(temp.right_root() / "note")
        && fs::exists(temp.right_root() / fs::path(stage.path.back())),
        "competing NTFS directory handle did not block installation before its intent");
#else
    rejects<ExecutionJournalError>([&]
    {
        (void)detail::ExecutionStaging::install(session, prepared, replace_parent_before_validation);
    });
    const auto& op = session.journal()->progress().front();
    check(session.recovery_required() && op.installation->events.back() == InstallationEvent::validation_failed
        && !fs::exists(displaced_root / "note") && !fs::exists(temp.right_root() / "note")
        && fs::exists(displaced_root / fs::path(stage.path.back())), "exchanged parent reached installation");
#endif
}

#ifdef __linux__
void test_linux_installation_requires_protected_parent()
{
    Fixture temp;
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
    auto prepared = session.prepare_operation(0);
    fs::permissions(temp.right_root(), fs::perms::group_write, fs::perm_options::add);
    rejects<ExecutionJournalError>([&] { (void)session.install_new_file(prepared); });
    check(fs::is_empty(temp.right_root()) && !session.journal()->progress().front().staging,
        "Linux wrote into an unprotected target directory");
}

void test_installation_abort_and_recovery()
{
    for (const bool renamed : {false, true})
    {
        Fixture temp;
        const auto child = fork();
        check(child >= 0, "cannot simulate interrupted installation");
        if (child == 0)
        {
            try
            {
                ExecutionJournalSession session(temp.coordinator(), temp.store());
                const auto context = temp.context(session);
                session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
                auto prepared = session.prepare_operation(0);
                const auto before = [](detail::InstallationCheckpoint phase) noexcept
                {
                    if (phase == detail::InstallationCheckpoint::before_rename) _exit(0);
                };
                const auto after = [](detail::InstallationCheckpoint phase) noexcept
                {
                    if (phase == detail::InstallationCheckpoint::after_rename) _exit(0);
                };
                (void)detail::ExecutionStaging::install(session, prepared, renamed ? +after : +before);
                _exit(3);
            }
            catch (...)
            {
                _exit(2);
            }
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "installation crash did not reach the requested checkpoint");

        ExecutionJournalSession session(temp.coordinator(), temp.store());
        const auto& pending = session.journal()->progress().front();
        const auto identity = pending.staging->object;
        check(session.recovery_required() && pending.installation->events.back() == InstallationEvent::intent
            && fs::exists(temp.right_root() / "note") == renamed, "installation intent was lost on exit");
        rejects<ExecutionJournalError>([&] { (void)session.recover_new_file(another_run, 0); });
        const auto result = session.recover_new_file(run, 0);
        const auto& events = session.journal()->progress().front().installation->events;
        check(result == identity && events[events.size() - 2] == (renamed
            ? InstallationEvent::recovery_confirm : InstallationEvent::recovery_retry)
            && events.back() == InstallationEvent::installed, "installation recovery took the wrong branch");
        check(std::holds_alternative<Published>(session.publish(session.verify_result())),
            "recovered installation did not reach snapshot publication");
    }
}
#endif

#ifdef __linux__
void test_recovery_crash_matrix()
{
    enum class Phase { planned, reserved, created, written, ready, before_rename, after_rename,
        first_completed, all_completed, before_current, after_current };
    static Phase phase;
    for (const auto checkpoint : {Phase::planned, Phase::reserved, Phase::created, Phase::written,
        Phase::ready, Phase::before_rename, Phase::after_rename, Phase::first_completed,
        Phase::all_completed, Phase::before_current, Phase::after_current})
    {
        phase = checkpoint;
        Fixture temp;
        Fixture::write(temp.left_root() / "extra", "next");
        const auto child = fork();
        check(child >= 0, "cannot start recovery crash fixture");
        if (child == 0)
        {
            try
            {
                const auto plan = detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(),
                    SyncMode::echo, std::nullopt, scan_directory(temp.left_root()), scan_directory(temp.right_root()));
                ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
                session.start(run, plan.approval);
                if (phase == Phase::planned) _exit(0);
                auto first = session.prepare_operation(0);
                if (phase >= Phase::reserved && phase <= Phase::ready)
                {
                    (void)detail::ExecutionStaging::prepare(session, first,
                        [](detail::StagingCheckpoint point) noexcept
                        {
                            using CP = detail::StagingCheckpoint;
                            if ((phase == Phase::reserved && point == CP::reserved)
                                || (phase == Phase::created && point == CP::created)
                                || (phase == Phase::written && point == CP::written)) _exit(0);
                            return std::error_code{};
                        });
                    _exit(phase == Phase::ready ? 0 : 4);
                }
                (void)detail::ExecutionStaging::install(session, first, [](detail::InstallationCheckpoint point) noexcept
                {
                    using CP = detail::InstallationCheckpoint;
                    if ((phase == Phase::before_rename && point == CP::before_rename)
                        || (phase == Phase::after_rename && point == CP::after_rename)) _exit(0);
                });
                if (phase == Phase::first_completed) _exit(0);
                auto second = session.prepare_operation(1);
                (void)session.install_new_file(second);
                if (phase == Phase::all_completed) _exit(0);
                (void)detail::publish_execution_snapshot(session, session.verify_result(),
                    [](detail::PublishOperation point) noexcept
                    {
                        using CP = detail::PublishOperation;
                        if ((phase == Phase::before_current && point == CP::replace_current)
                            || (phase == Phase::after_current && point == CP::sync_current_directory)) _exit(0);
                        return std::error_code{};
                    });
                _exit(3);
            }
            catch (...)
            {
                _exit(2);
            }
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            ("recovery crash did not reach phase " + std::to_string(static_cast<int>(phase))).c_str());

        {
            ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
            const auto journal_before = *session.journal();
            const auto assessment = session.assess_recovery();
            check(journal_before == *session.journal() && assessment.attempts == 0,
                "inspection changed the durable recovery receipt");
            const auto state = assessment.operations.front().state;
            if (phase >= Phase::reserved && phase <= Phase::written)
            {
                check(assessment.disposition == RecoveryDisposition::blocked && state == RecoveryOperationState::uncertain,
                    "incomplete staging was eligible for recovery");
                rejects<ExecutionJournalError>([&] { (void)session.resume_recovery(assessment); });
                check(journal_before == *session.journal() && !fs::exists(temp.right_root() / "extra"),
                    "blocked recovery changed the run or installed a file");
                continue;
            }
            if (phase == Phase::before_current)
            {
                check(assessment.disposition == RecoveryDisposition::blocked && !assessment.current_generation,
                    "uncertain publication with old CURRENT was eligible for retry");
                rejects<ExecutionJournalError>([&] { (void)session.resume_recovery(assessment); });
                check(journal_before == *session.journal() && fs::exists(temp.store() / "snapshot-00000000000000000001.bin"),
                    "ambiguous publication changed the receipt or removed an orphan");
                continue;
            }
            check(assessment.disposition == (phase == Phase::after_current
                ? RecoveryDisposition::confirm_publication : RecoveryDisposition::resume), assessment.reason.c_str());
            const auto expected = phase == Phase::planned ? RecoveryOperationState::unstarted
                : ((phase == Phase::ready || phase == Phase::before_rename) ? RecoveryOperationState::staged
                    : (phase == Phase::after_rename ? RecoveryOperationState::installed : RecoveryOperationState::completed));
            check(state == expected, "incorrect operation state in recovery matrix");

            const auto copy = temp.right_root() / "extra";
            const auto identity = fs::exists(copy) ? std::optional{inspect_execution_object(temp.right_root(), {u8"extra"}).identity}
                : std::nullopt;
            const auto result = session.resume_recovery(assessment);
            check(std::get<Published>(result).generation == 1 && fs::exists(temp.right_root() / "note")
                && (!identity || inspect_execution_object(temp.right_root(), {u8"extra"}).identity == *identity),
                "recovery did not preserve the checked installation or finish the run");
        }
        ExecutionJournalSession reopened(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        check(reopened.journal()->state() == ExecutionRunState::committed && reopened.journal()->recovery_attempts() == 1,
            "confirmed recovery was not durable");
    }
}

void test_crash_during_confirmed_recovery()
{
    using CP = detail::RecoveryCheckpoint;
    static CP interrupted_at;
    for (const auto checkpoint : {CP::receipt, CP::resumed_installation})
    {
        interrupted_at = checkpoint;
        Fixture temp;
        {
            const auto plan = detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(),
                SyncMode::echo, std::nullopt, scan_directory(temp.left_root()), scan_directory(temp.right_root()));
            ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
            session.start(run, plan.approval);
        }
        const auto child = fork();
        check(child >= 0, "cannot start resumed execution");
        if (child == 0)
        {
            try
            {
                ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
                (void)detail::resume_execution_recovery(session, session.assess_recovery(), [](CP point) noexcept
                {
                    if (point == interrupted_at) _exit(0);
                });
                _exit(3);
            }
            catch (...)
            {
                _exit(2);
            }
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "confirmed recovery did not reach its crash checkpoint");

        ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        const auto assessment = session.assess_recovery();
        const auto expected = checkpoint == CP::receipt ? RecoveryOperationState::unstarted : RecoveryOperationState::completed;
        check(assessment.attempts == 1 && assessment.disposition == RecoveryDisposition::resume
            && assessment.operations.front().state == expected && !assessment.current_generation,
            "interrupted recovery lost the approval receipt or the operation state");
        check(std::holds_alternative<Published>(session.resume_recovery(assessment))
            && session.journal()->recovery_attempts() == 2, "fresh confirmation was not recorded after interruption");
    }
}

#endif

void test_recovery_rechecks_before_writing()
{
    Fixture temp;
    {
        const auto plan = detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(),
            SyncMode::echo, std::nullopt, scan_directory(temp.left_root()), scan_directory(temp.right_root()));
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(run, plan.approval);
    }
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        const auto assessment = session.assess_recovery();
        check(assessment.disposition == RecoveryDisposition::resume, assessment.reason.c_str());
        Fixture::write(temp.right_root() / "unexpected", "unapproved");
        rejects<ExecutionJournalError>([&] { (void)session.resume_recovery(assessment); });
        check(!session.journal()->recovery_attempts() && !fs::exists(temp.right_root() / "note"),
            "stale recovery assessment wrote files or recorded approval");
        fs::remove(temp.right_root() / "unexpected");
    }
    check(std::holds_alternative<Published>(SnapshotStore(temp.store()).publish({temp.sync_pair(), 1, {}, {}}, {})),
        "cannot prepare an independent publication");
    ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    const auto assessment = session.assess_recovery();
    check(assessment.disposition == RecoveryDisposition::blocked && assessment.current_generation == 1,
        "an unexpected CURRENT was accepted");
    rejects<ExecutionJournalError>([&] { (void)session.resume_recovery(assessment); });
}

void test_recovery_rejects_replaced_baseline_contents()
{
    Fixture temp;
    const PairSnapshot baseline{temp.sync_pair(), 1, {}, {}};
    check(std::holds_alternative<Published>(SnapshotStore(temp.store()).publish(baseline, {})),
        "cannot prepare a baseline snapshot");
    {
        const auto plan = detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(),
            SyncMode::echo, baseline, scan_directory(temp.left_root()), scan_directory(temp.right_root()));
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(run, plan.approval);
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    const auto assessment = session.assess_recovery();
    check(assessment.disposition == RecoveryDisposition::resume, assessment.reason.c_str());

    auto changed = baseline;
    changed.right.entries.push_back({{u8"substitute"}, EntryType::directory, {}, {}});
    const auto bytes = serialize_snapshot(changed);
    Fixture::write(temp.store() / "snapshot-00000000000000000001.bin",
        std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    const auto rejected = session.assess_recovery();
    check(rejected.current_generation == 1 && rejected.disposition == RecoveryDisposition::blocked,
        "valid changed snapshot bytes with the same generation were accepted");
    rejects<ExecutionJournalError>([&] { (void)session.resume_recovery(assessment); });
    check(!session.journal()->recovery_attempts() && !fs::exists(temp.right_root() / "note"),
        "an altered baseline allowed recovery to write");
}

detail::InstallationApproval replacement_plan(const Fixture& temp)
{
    const SnapshotStore store(temp.store());
    const auto approve = [&]
    {
        return detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(),
            SyncMode::echo, store.load_latest(temp.sync_pair()), scan_directory(temp.left_root()), scan_directory(temp.right_root()));
    };
    {
        const auto initial = approve();
        ExecutionJournalSession session(temp.coordinator(), temp.store(), initial.approval.binding(), initial.coordinator);
        session.start(run, initial.approval);
        auto operation = session.prepare_operation(0);
        (void)session.install_new_file(operation);
        check(std::holds_alternative<Published>(session.publish(session.verify_result())), "cannot prepare replacement baseline");
    }
    Fixture::write(temp.left_root() / "note", "new approved bytes");
    const auto replacement = approve();
    check(replacement.approval.operations().size() == 1
        && replacement.approval.operations().front().kind == ExecutionOperation::replace_file,
        "fixture did not produce an approved replacement");
    return replacement;
}

std::string read_fixture_file(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    in.exceptions(std::ios::badbit | std::ios::failbit);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void test_contribute_refuses_legacy_replacement_recovery()
{
    Fixture temp;
    const auto plan = replacement_plan(temp);
    auto contribute_binding = plan.approval.binding();
    contribute_binding.mode = SyncMode::contribute;
    const auto replace = plan.approval.operations().front();
    rejects<ExecutionJournalError>([&] { (void)ExecutionApproval(contribute_binding, {replace}); });

    {
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(another_run, plan.approval);
#ifndef _WIN32
        auto operation = session.prepare_operation(0);
        (void)detail::ExecutionStaging::prepare(session, operation);
#endif
    }
    const auto old = read_fixture_file(temp.journal());
    std::vector<std::uint8_t> bytes(old.begin(), old.end());
    constexpr std::size_t mode_offset = 8 + 4 + 16 + 16;
    check(bytes[mode_offset] == 1, "wrong fixture mode tag");
    bytes[mode_offset] = 2; // Contribute under the former approval semantics.
    repair_crc(bytes);
    const std::string serialized(bytes.begin(), bytes.end());
    Fixture::write(temp.journal(), serialized);

    ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    check(session.journal()->approval().binding().mode == SyncMode::contribute,
        "an older Contribute journal cannot be inspected");
    const auto assessment = session.assess_recovery();
    check(assessment.disposition == RecoveryDisposition::blocked && assessment.reason.find("Contribute") != std::string::npos,
        "legacy Contribute replacement was offered for recovery");
    rejects<ExecutionJournalError>([&] { (void)session.resume_recovery(assessment); });
    rejects<ExecutionJournalError>([&] { session.reconcile_publication(another_run); });
    check(read_fixture_file(temp.right_root() / "note") == "abc"
        && read_fixture_file(temp.journal()) == serialized
        && SnapshotStore(temp.store()).load_latest(temp.sync_pair())->generation == 1,
        "refused legacy recovery changed the destination, journal or baseline");
}

void test_contribute_recovery_publishes_preserved_divergence()
{
    Fixture temp(false);
    Fixture::write(temp.left_root() / "shared", "left baseline");
    Fixture::write(temp.right_root() / "shared", "right original");
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        auto context = temp.context(session);
        context.mode = SyncMode::contribute;
        session.start(run, ExecutionApproval(context, {}));
        check(std::holds_alternative<Published>(session.publish(session.verify_result())),
            "could not publish baseline with right-hand divergence");
    }
    Fixture::write(temp.left_root() / "shared", "changed left source that must not overwrite");
    Fixture::write(temp.left_root() / "new", "recoverable new data");
    auto store = SnapshotStore(temp.store());
    const auto prior = store.load_latest(temp.sync_pair());
    const auto plan = detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(), SyncMode::contribute,
        prior, scan_directory(temp.left_root()), scan_directory(temp.right_root()));
    check(plan.approval.operations().size() == 1 && plan.approval.operations().front().kind == create_file
        && plan.approval.operations().front().path == RelativePath{u8"new"}, "Contribute approved more than the new file");
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(another_run, plan.approval);
        auto operation = session.prepare_operation(0);
        (void)detail::ExecutionStaging::prepare(session, operation);
    }

    ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    const auto assessment = session.assess_recovery();
    check(assessment.disposition == RecoveryDisposition::resume, assessment.reason.c_str());
    check(std::get<Published>(session.resume_recovery(assessment)).generation == 2,
        "Contribute recovery did not publish the new generation");
    const auto current = store.load_latest(temp.sync_pair());
    check(current && current->right.entries.size() == 2 && current->left.entries.size() == 2
        && current->right.entries.back() == prior->right.entries.back()
        && current->left.entries.back().size != current->right.entries.back().size
        && read_fixture_file(temp.right_root() / "shared") == "right original"
        && read_fixture_file(temp.right_root() / "new") == "recoverable new data",
        "Contribute recovery or the snapshot erased divergence");
}

void test_snapshot_only_echo_recovery_keeps_right_only_data()
{
    Fixture temp(false);
    Fixture::write(temp.right_root() / "right-only", "keep this");
    const auto plan = detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(), SyncMode::echo,
        std::nullopt, scan_directory(temp.left_root()), scan_directory(temp.right_root()));
    check(plan.approval.operations().empty(), "Echo authorized a right-only change to the left");
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(run, plan.approval);
    }

    ExecutionJournalSession recovery(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    const auto assessment = recovery.assess_recovery();
    check(assessment.disposition == RecoveryDisposition::resume && assessment.operations.empty(),
        "a confirmed snapshot-only run did not survive interruption");
    check(std::get<Published>(recovery.resume_recovery(assessment)).generation == 1,
        "snapshot-only recovery did not publish the inventory");
    const auto result = SnapshotStore(temp.store()).load_latest(temp.sync_pair());
    check(result && result->left.entries.empty() && result->right.entries.size() == 1
        && !fs::exists(temp.left_root() / "right-only") && read_fixture_file(temp.right_root() / "right-only") == "keep this",
        "snapshot-only recovery made an unapproved file change");
}

fs::path replacement_backup(const Fixture& temp, const ExecutionJournal& journal)
{
    const auto progress = journal.progress();
    const auto& backup = progress.front().backup;
    check(backup.has_value(), "replacement journal has no backup");
    return temp.right_root() / fs::path(backup->path.back());
}

#ifdef _WIN32
using NtfsTestHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

NtfsTestHandle ntfs_test_handle(HANDLE handle, const char* message)
{
    if (!handle || handle == INVALID_HANDLE_VALUE)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), message);
    return {handle, CloseHandle};
}

template<class Function>
Function ntfs_test_function(const char* name)
{
    const auto address = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), name);
    check(address != nullptr, "required NTFS test API is unavailable");
    return reinterpret_cast<Function>(address);
}

void test_ntfs_rename_share_modes()
{
    constexpr DWORD read_delete = FILE_SHARE_READ | FILE_SHARE_DELETE;
    constexpr ULONG sharing_violation = 0xc0000043u;
    using Open = NTSTATUS (NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
        PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    using Set = NTSTATUS (NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
    using Convert = ULONG (NTAPI*)(NTSTATUS);
    const auto open = ntfs_test_function<Open>("NtCreateFile");
    const auto set = ntfs_test_function<Set>("NtSetInformationFile");
    const auto convert = ntfs_test_function<Convert>("RtlNtStatusToDosError");

    // A, B and C reproduce the native matrix. D tries a competing rename
    // with an independent open while B's guard is still live.
    for (const auto variant : {'A', 'B', 'C', 'D'})
    {
        Fixture temp(false);
        const auto directory = temp.right_root();
        const auto target = directory / "target";
        const auto moved = directory / "moved";
        Fixture::write(target, "old-approved");
        const auto original = inspect_execution_object(directory, {u8"target"});
        const auto parent = ntfs_test_handle(CreateFileW(directory.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr), "cannot protect fixture parent");
        constexpr DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT;
        const auto attributes = ntfs_test_handle(CreateFileW(target.c_str(), FILE_READ_ATTRIBUTES,
            read_delete | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr), "cannot inspect fixture target");
        const auto reader = ntfs_test_handle(CreateFileW(target.c_str(), FILE_READ_DATA | FILE_READ_ATTRIBUTES,
            read_delete, nullptr, OPEN_EXISTING, flags, nullptr), "cannot retain fixture target reader");
        const auto guard = variant == 'A' ? NtfsTestHandle{nullptr, CloseHandle}
            : ntfs_test_handle(ReOpenFile(attributes.get(), GENERIC_READ,
                variant == 'C' ? FILE_SHARE_READ : read_delete, flags), "cannot open fixture target guard");
        if (variant == 'D')
        {
            check(MoveFileExW(target.c_str(), moved.c_str(), 0) != FALSE,
                "FILE_SHARE_DELETE unexpectedly prevented a competing name change");
            check(!fs::exists(target) && inspect_execution_object(directory, {u8"moved"}) == original
                && read_fixture_file(moved) == "old-approved",
                "competing rename did not preserve the original object at its new name");
            continue;
        }

        wchar_t stage_name[] = L"stage";
        UNICODE_STRING name{5 * sizeof(wchar_t), 5 * sizeof(wchar_t), stage_name};
        OBJECT_ATTRIBUTES object{};
        object.Length = sizeof(object);
        object.RootDirectory = parent.get();
        object.ObjectName = &name;
        object.Attributes = 0x1040; // OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE
        IO_STATUS_BLOCK opened{};
        HANDLE raw = INVALID_HANDLE_VALUE;
        const auto create_status = open(&raw, GENERIC_READ | GENERIC_WRITE | DELETE | SYNCHRONIZE,
            &object, &opened, nullptr, 0, FILE_SHARE_READ, 2, 0x00200020, nullptr, 0);
        check(create_status == 0, "cannot create native replacement stage");
        auto stage = ntfs_test_handle(raw, "cannot retain replacement stage");
        constexpr std::string_view contents = "new-approved";
        DWORD written{};
        check(WriteFile(stage.get(), contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr)
            && written == contents.size() && FlushFileBuffers(stage.get()), "cannot write fixture stage");
        BY_HANDLE_FILE_INFORMATION staged{};
        check(GetFileInformationByHandle(stage.get(), &staged) != FALSE, "cannot identify fixture stage");

        struct RenameInformation
        {
            ULONG flags;
            HANDLE root;
            ULONG name_bytes;
            wchar_t name[7];
        } request{0x03, parent.get(), 6 * sizeof(wchar_t), L"target"};
        IO_STATUS_BLOCK renamed{};
        const auto status = set(stage.get(), &renamed, &request,
            static_cast<ULONG>(offsetof(RenameInformation, name) + request.name_bytes), 65);
        std::cout << "NTFS variant " << variant << " NTSTATUS=0x" << std::hex
                  << static_cast<ULONG>(status) << std::dec << " Win32=" << convert(status) << '\n';
        stage.reset();
        if (variant == 'C')
        {
            check(static_cast<ULONG>(status) == sharing_violation && convert(status) == ERROR_SHARING_VIOLATION,
                "deny-DELETE target guard did not refuse the atomic replacement with the measured status");
            check(inspect_execution_object(directory, {u8"target"}) == original
                && read_fixture_file(target) == "old-approved" && read_fixture_file(directory / "stage") == contents,
                "a refused native replacement changed the original or the stage");
        }
        else
        {
            const auto installed = ntfs_test_handle(CreateFileW(target.c_str(), FILE_READ_ATTRIBUTES,
                read_delete | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr), "cannot open installed fixture");
            BY_HANDLE_FILE_INFORMATION actual{};
            check(status == 0 && !fs::exists(directory / "stage") && read_fixture_file(target) == contents
                && GetFileInformationByHandle(installed.get(), &actual)
                && actual.dwVolumeSerialNumber == staged.dwVolumeSerialNumber
                && actual.nFileIndexHigh == staged.nFileIndexHigh && actual.nFileIndexLow == staged.nFileIndexLow,
                "A or B did not replace the target with the staged data");
        }
    }
}

void test_ntfs_conflict_preserves_foreign_identity()
{
    Fixture temp;
    const auto plan = replacement_plan(temp);
    const SnapshotStore store(temp.store());
    const auto baseline = store.load_latest(temp.sync_pair());
    const auto marker = read_fixture_file(temp.store() / "CURRENT");
    const auto original = inspect_execution_object(temp.right_root(), {u8"note"});
    Fixture::write(temp.staging() / "foreign", "abc");
    const auto prepared_foreign = inspect_execution_object(temp.staging(), {u8"foreign"});
    check(prepared_foreign.identity != original.identity && prepared_foreign.content == original.content,
        "fixture requires an independently created byte-identical object");

    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    check(length && length < executable.size(), "cannot locate the fixture executable");
    executable.resize(length);
    auto command = L"\"" + executable + L"\" --conflict-foreign-target";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    check(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
        nullptr, temp.right_root().c_str(), &startup, &process), "cannot start the independent target writer");
    const NtfsTestHandle child(process.hProcess, CloseHandle);
    const NtfsTestHandle thread(process.hThread, CloseHandle);
    if (WaitForSingleObject(child.get(), 5000) != WAIT_OBJECT_0)
    {
        TerminateProcess(child.get(), 1);
        throw std::runtime_error("competing target fixture timed out");
    }
    DWORD code{};
    check(GetExitCodeProcess(child.get(), &code) && code == 0, "competing target fixture failed");

    const auto foreign = inspect_execution_object(temp.right_root(), {u8"note"});
    check(foreign == prepared_foreign, "foreign object did not reach the approved target name");
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(another_run, plan.approval);
        session.preserve_replacement_conflict();
        const auto& saved = session.journal()->conflict();
        check(saved && saved->state == ConflictCopyState::secured
            && saved->reason == ConflictReason::foreign_identity && saved->observed == foreign.identity
            && !session.journal()->operations_completed() && !session.journal()->progress().front().staging,
            "foreign target identity or durable copy was not recorded");
        const auto copy = inspect_execution_object(temp.coordinator(), {saved->name});
        const auto source = std::get<ExpectedPresent>(plan.approval.operations().front().source.observation);
        check(copy.identity == saved->object && copy.content == source.content
            && read_fixture_file(temp.coordinator() / fs::path(saved->name)) == "new approved bytes",
            "conflict copy differs from the verified source");
        rejects<ExecutionJournalError>([&] { (void)session.verify_result(); });
    }
    ExecutionJournalSession reopened(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    check(reopened.assess_recovery().disposition == RecoveryDisposition::blocked
        && reopened.journal()->conflict()->state == ConflictCopyState::secured
        && inspect_execution_object(temp.right_root(), {u8"note"}) == foreign
        && inspect_execution_object(temp.staging(), {u8"original"}) == original
        && read_fixture_file(temp.store() / "CURRENT") == marker
        && store.load_latest(temp.sync_pair()) == baseline
        && !fs::exists(temp.store() / "snapshot-00000000000000000002.bin"),
        "conflict preservation changed the target, original, or baseline");
}

void test_ntfs_orphan_conflict_copy_blocks_new_run()
{
    Fixture temp(false);
    const auto name = detail::ConflictStaging::name(run);
    const auto orphan = temp.coordinator() / fs::path(name);
    constexpr std::string_view evidence = "unresolved conflict evidence";
    Fixture::write(orphan, evidence);
    const auto original = inspect_execution_object(temp.coordinator(), {name});

    const auto error = rejects<ExecutionJournalError>([&]
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
    });
    const auto recovery_error = rejects<ExecutionJournalError>([&]
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    });
    check(std::string_view(error.what()).find("unresolved conflict copy") != std::string_view::npos
        && std::string_view(recovery_error.what()).find("unresolved conflict copy") != std::string_view::npos
        && fs::exists(orphan) && inspect_execution_object(temp.coordinator(), {name}) == original
        && read_fixture_file(orphan) == evidence && !fs::exists(temp.journal()),
        "a missing journal allowed a new run or changed the orphan conflict evidence");
}

#endif

[[maybe_unused]] void test_replacement_retains_backup()
{
    Fixture temp;
    const auto plan = replacement_plan(temp);
    ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
    session.start(another_run, plan.approval);
    auto operation = session.prepare_operation(0);
    rejects<ExecutionJournalError>([&] { (void)session.install_new_file(operation); });
    const auto old = inspect_execution_object(temp.right_root(), {u8"note"}).identity;
    const auto installed = session.replace_file(operation);
    const auto backup = replacement_backup(temp, *session.journal());
    check(installed != old && read_fixture_file(backup) == "abc"
        && read_fixture_file(temp.right_root() / "note") == "new approved bytes",
        "replacement lost original contents or installed wrong bytes");
    const auto snapshot = session.verify_result();
    check(snapshot.generation == 2 && snapshot.right.entries.size() == 1,
        "retained artifacts leaked into the published inventory");
    check(std::holds_alternative<Published>(session.publish(snapshot)) && read_fixture_file(backup) == "abc",
        "publication removed the replacement backup");
}

[[maybe_unused]] void test_replacement_blocks_changed_target_and_backup_collision()
{
    for (const bool collide : {false, true})
    {
        Fixture temp;
        const auto plan = replacement_plan(temp);
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(another_run, plan.approval);
        auto operation = session.prepare_operation(0);
        if (collide)
        {
            auto backup_name = detail::ExecutionStaging::name(another_run, 0);
            backup_name.replace(0, std::u8string_view(u8".synctoy-stage-").size(), u8".synctoy-backup-");
            const auto occupied = temp.right_root() / fs::path(backup_name);
            Fixture::write(occupied, "name occupant");
            rejects<ExecutionNameCollision>([&] { (void)session.replace_file(operation); });
            check(read_fixture_file(occupied) == "name occupant" && read_fixture_file(temp.right_root() / "note") == "abc",
                "backup collision overwrote a file");
        }
        else
        {
            const auto target = temp.right_root() / "note";
            fs::rename(target, temp.staging() / "original");
            Fixture::write(target, "abc");
            rejects<ExecutionJournalError>([&] { (void)session.replace_file(operation); });
            check(!session.journal()->progress().front().installation && read_fixture_file(target) == "abc",
                "replacement overwrote an object with a different identity");
        }
    }
}

[[maybe_unused]] void test_replacement_blocks_missing_changed_backup_and_failed_publication()
{
    for (int failure = 0; failure < 3; ++failure)
    {
        Fixture temp;
        const auto plan = replacement_plan(temp);
        fs::path backup;
        {
            ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
            session.start(another_run, plan.approval);
            auto operation = session.prepare_operation(0);
            (void)session.replace_file(operation);
            backup = replacement_backup(temp, *session.journal());
            if (failure == 2)
            {
                Fixture::write(temp.store() / "snapshot-00000000000000000002.bin", "occupied");
                rejects<std::system_error>([&] { (void)session.publish(session.verify_result()); });
            }
        }
        if (failure == 0)
            fs::rename(backup, temp.staging() / "withheld");
        else if (failure == 1)
        {
            fs::rename(backup, temp.staging() / "withheld");
            Fixture::write(backup, "different contents");
        }
        ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        const auto assessment = session.assess_recovery();
        check(assessment.disposition == RecoveryDisposition::blocked && assessment.current_generation == 1,
            "incomplete replacement evidence allowed recovery");
        check(read_fixture_file(temp.right_root() / "note") == "new approved bytes", "inspection touched installed data");
        const auto retained = failure == 2 ? backup : temp.staging() / "withheld";
        check(read_fixture_file(retained) == "abc", "replacement failure lost the retained contents");
    }
}

#ifdef __linux__
void test_replacement_crash_transitions()
{
    enum class Phase { before_stage, stage_reserved, stage_created, stage_written, stage_ready, backup_reserved,
        backup_created, backup_written, backup_ready, before_exchange, after_exchange, before_verify, after_verify,
        before_current, after_current, recovery_receipt, recovery_installed };
    static Phase phase;
    for (const auto checkpoint : {Phase::before_stage, Phase::stage_reserved, Phase::stage_created, Phase::stage_written, Phase::stage_ready,
        Phase::backup_reserved, Phase::backup_created, Phase::backup_written, Phase::backup_ready, Phase::before_exchange, Phase::after_exchange,
        Phase::before_verify, Phase::after_verify, Phase::before_current, Phase::after_current,
        Phase::recovery_receipt, Phase::recovery_installed})
    {
        phase = checkpoint;
        Fixture temp;
        const auto plan = replacement_plan(temp);
        const auto child = fork();
        check(child >= 0, "cannot spawn replacement crash fixture");
        if (child == 0)
        {
            try
            {
                ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
                session.start(another_run, plan.approval);
                if (phase == Phase::before_stage) _exit(0);
                if (phase >= Phase::recovery_receipt)
                {
                    (void)detail::resume_execution_recovery(session, session.assess_recovery(), [](detail::RecoveryCheckpoint point) noexcept
                    {
                        using CP = detail::RecoveryCheckpoint;
                        if ((phase == Phase::recovery_receipt && point == CP::receipt)
                            || (phase == Phase::recovery_installed && point == CP::resumed_installation)) _exit(0);
                    });
                    _exit(4);
                }
                auto operation = session.prepare_operation(0);
                const auto stage_fault = [](detail::StagingCheckpoint point) noexcept
                {
                    using CP = detail::StagingCheckpoint;
                    if ((phase == Phase::stage_reserved && point == CP::reserved)
                        || (phase == Phase::stage_created && point == CP::created)
                        || (phase == Phase::stage_written && point == CP::written)
                        || (phase == Phase::backup_reserved && point == CP::backup_reserved)
                        || (phase == Phase::backup_created && point == CP::backup_created)
                        || (phase == Phase::backup_written && point == CP::backup_written)) _exit(0);
                    return std::error_code{};
                };
                (void)detail::ExecutionStaging::prepare(session, operation, stage_fault);
                if (phase == Phase::stage_ready) _exit(0);
                (void)detail::ExecutionStaging::prepare(session, operation, stage_fault, true);
                if (phase == Phase::backup_ready) _exit(0);
                (void)detail::ExecutionStaging::install(session, operation, [](detail::InstallationCheckpoint point) noexcept
                {
                    using CP = detail::InstallationCheckpoint;
                    if ((phase == Phase::before_exchange && point == CP::before_rename)
                        || (phase == Phase::after_exchange && point == CP::after_rename)) _exit(0);
                });
                if (phase == Phase::before_verify) _exit(0);
                const auto verified = session.verify_result();
                if (phase == Phase::after_verify) _exit(0);
                (void)detail::publish_execution_snapshot(session, verified, [](detail::PublishOperation point) noexcept
                {
                    using CP = detail::PublishOperation;
                    if ((phase == Phase::before_current && point == CP::replace_current)
                        || (phase == Phase::after_current && point == CP::sync_current_directory)) _exit(0);
                    return std::error_code{};
                });
                _exit(3);
            }
            catch (...)
            {
                _exit(2);
            }
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            ("replacement did not reach crash phase " + std::to_string(static_cast<int>(phase))).c_str());

        ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        const auto assessment = session.assess_recovery();
        const auto receipt = *session.journal();
        const bool installed = (phase >= Phase::after_exchange && phase <= Phase::after_current)
            || phase == Phase::recovery_installed;
        check(read_fixture_file(temp.right_root() / "note") == (installed ? "new approved bytes" : "abc"),
            "unexpected destination bytes after replacement crash");
        if (installed)
            check(read_fixture_file(replacement_backup(temp, receipt)) == "abc", "replacement crash lost the old contents");

        const bool blocked = (phase >= Phase::stage_reserved && phase <= Phase::stage_written)
            || (phase >= Phase::backup_reserved && phase <= Phase::backup_written) || phase == Phase::before_current;
        if (blocked)
        {
            check(assessment.disposition == RecoveryDisposition::blocked, "unsafe replacement was eligible for recovery");
            rejects<ExecutionJournalError>([&] { (void)session.resume_recovery(assessment); });
            check(*session.journal() == receipt, "blocked recovery changed the replacement journal");
            continue;
        }
        check(assessment.disposition == (phase == Phase::after_current
            ? RecoveryDisposition::confirm_publication : RecoveryDisposition::resume), assessment.reason.c_str());
        if (phase == Phase::after_exchange)
            check(assessment.operations.front().state == RecoveryOperationState::installed, "exchanged file was not recognized");
        const auto identity = installed ? std::optional{inspect_execution_object(temp.right_root(), {u8"note"}).identity}
            : std::nullopt;
        check(std::get<Published>(session.resume_recovery(assessment)).generation == 2, "replacement recovery failed");
        check(read_fixture_file(replacement_backup(temp, *session.journal())) == "abc"
            && (!identity || *identity == inspect_execution_object(temp.right_root(), {u8"note"}).identity),
            "recovery replaced a verified installation or lost the backup");
        check(session.journal()->recovery_attempts() == (phase >= Phase::recovery_receipt ? 2 : 1),
            "confirmed replacement recovery did not retain the attempt receipts");
    }
}
#endif

void test_replacement_rechecks_competing_writer()
{
    Fixture temp;
    const auto plan = replacement_plan(temp);
    ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
    session.start(another_run, plan.approval);
#ifdef _WIN32
    const auto path = temp.right_root() / "note";
    {
        const auto writer = ntfs_test_handle(CreateFileW(path.c_str(), GENERIC_WRITE, 0,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr), "cannot exclusively open the target fixture");
        session.preserve_replacement_conflict();
    }
    const auto& saved = session.journal()->conflict();
    check(saved && saved->state == ConflictCopyState::secured && saved->reason == ConflictReason::inaccessible
        && saved->target_error == ERROR_SHARING_VIOLATION && read_fixture_file(path) == "abc",
        "locked target changed or did not receive a verified conflict copy");
#else
    auto operation = session.prepare_operation(0);
    static fs::path path;
    path = temp.right_root() / "note";
    rejects<ExecutionJournalError>([&]
    {
        (void)detail::ExecutionStaging::install(session, operation, [](detail::InstallationCheckpoint point) noexcept
        {
            if (point == detail::InstallationCheckpoint::at_native_rename)
                Fixture::write(path, "xyz");
        });
    });
    check(read_fixture_file(path) == "xyz", "replacement overwrote a concurrent edit");
    check(read_fixture_file(replacement_backup(temp, *session.journal())) == "abc",
        "replacement lost the approved original after concurrent access");
#endif
}

#ifdef _WIN32
void test_windows_replacement_preserves_alternate_stream()
{
    Fixture temp;
    const auto plan = replacement_plan(temp);
    ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
    session.start(another_run, plan.approval);
    const auto path = temp.right_root() / "note";
    const fs::path stream(path.native() + L":retained");
    Fixture::write(stream, "alternate data");
    auto operation = session.prepare_operation(0);
    rejects<ExecutionJournalError>([&] { (void)session.replace_file(operation); });
    check(!session.journal()->progress().front().staging && read_fixture_file(stream) == "alternate data"
        && read_fixture_file(path) == "abc", "replacement changed a target carrying an alternate data stream");
}
#endif

void commit_cleanup_fixture(const Fixture& temp)
{
    const auto plan = replacement_plan(temp);
    ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
    session.start(another_run, plan.approval);
    auto operation = session.prepare_operation(0);
    (void)session.replace_file(operation);
    check(std::holds_alternative<Published>(session.publish(session.verify_result())),
        "could not commit replacement for cleanup tests");
}

[[maybe_unused]] void test_cleanup_rejects_missing_changed_files_and_current()
{
    for (int failure = 0; failure < 4; ++failure)
    {
        Fixture temp;
        commit_cleanup_fixture(temp);
        ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        const auto initial = session.assess_cleanup();
        const auto before = *session.journal();
        check(!initial.candidates.empty() && initial.candidates.front().disposition == CleanupDisposition::eligible,
            "committed backup is not a cleanup candidate");
        const auto backup = replacement_backup(temp, before);
        const auto retained = temp.staging() / "kept";
        if (failure < 2)
        {
            fs::rename(backup, retained);
            if (failure == 1)
                Fixture::write(backup, "unrelated");
        }
        else if (failure == 2)
            Fixture::write(temp.store() / "CURRENT", "corrupted");
        else
            Fixture::write(temp.right_root() / "note", "edited after commit");
        rejects<std::exception>([&] { (void)session.assess_cleanup(); });
        rejects<std::exception>([&] { session.cleanup(initial); });
        check(*session.journal() == before
            && read_fixture_file(temp.right_root() / "note") == (failure == 3 ? "edited after commit" : "new approved bytes")
            && read_fixture_file(failure >= 2 ? backup : retained) == "abc",
            "rejected cleanup changed the journal or removed preserved contents");
        if (failure == 1)
            check(read_fixture_file(backup) == "unrelated", "cleanup removed an unrelated file");
    }
}

[[maybe_unused]] void test_cleanup_serializes_with_execution_and_other_cleanup()
{
    Fixture temp;
    commit_cleanup_fixture(temp);
    {
        ExecutionJournalSession competing(temp.coordinator(), temp.store());
        const auto error = rejects<ExecutionJournalError>([&]
        {
            competing.start(ExecutionRunId{0x73}, ExecutionApproval(temp.context(competing, 2), {}));
        });
        check(std::string_view(error.what()).find("explicit cleanup") != std::string_view::npos,
            "a committed run with pending artifacts could be archived and replaced");
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    const auto assessment = session.assess_cleanup();
    const auto before = *session.journal();
    for (const bool cleanup_session : {false, true})
    {
        bool excluded = false;
        std::thread concurrent([&]
        {
            try
            {
                if (cleanup_session)
                {
                    ExecutionJournalSession runner(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
                    runner.cleanup(runner.assess_cleanup());
                }
                else
                {
                    ExecutionJournalSession runner(temp.coordinator(), temp.store());
                    runner.start(run, ExecutionApproval(temp.context(runner, 2), {}));
                }
            }
            catch (const std::exception&)
            {
                excluded = true;
            }
        });
        concurrent.join();
        check(excluded, "another execution or cleanup entered the held store");
    }
    check(*session.journal() == before && read_fixture_file(replacement_backup(temp, before)) == "abc",
        "cleanup inspection or a contender modified the committed evidence");
    session.cleanup(assessment);
    const auto finished = session.assess_cleanup();
    check(std::ranges::all_of(finished.candidates, [](const auto& candidate)
        { return candidate.disposition == CleanupDisposition::recorded; }), "cleanup receipt was not retained");
    rejects<ExecutionJournalError>([&] { session.cleanup(assessment); });
    session.cleanup(finished);
}

#ifdef __linux__
void test_cleanup_excludes_other_processes()
{
    Fixture temp;
    commit_cleanup_fixture(temp);
    int handshake[2]{};
    check(pipe(handshake) == 0, "cannot create cleanup concurrency handshake");
    const auto child = fork();
    check(child >= 0, "cannot fork cleanup contender");
    if (child == 0)
    {
        close(handshake[1]);
        char ready{};
        if (read(handshake[0], &ready, 1) != 1) _exit(2);
        close(handshake[0]);
        for (const bool cleanup_session : {false, true})
        {
            try
            {
                if (cleanup_session)
                    ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
                else
                    ExecutionJournalSession session(temp.coordinator(), temp.store());
                _exit(3);
            }
            catch (const std::system_error& error)
            {
                if (error.code() != std::errc::operation_would_block) _exit(4);
            }
            catch (...)
            {
                _exit(5);
            }
        }
        _exit(0);
    }
    close(handshake[0]);
    ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    const char ready = '1';
    check(write(handshake[1], &ready, 1) == 1, "cannot release cleanup contender");
    close(handshake[1]);
    int status = 0;
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "cleanup did not exclude a competing process through the native lock");
}

void test_cleanup_refuses_publication_uncertainty()
{
    Fixture temp;
    const auto plan = replacement_plan(temp);
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(another_run, plan.approval);
        auto operation = session.prepare_operation(0);
        (void)session.replace_file(operation);
        const auto result = detail::publish_execution_snapshot(session, session.verify_result(),
            [](detail::PublishOperation operation) noexcept
            {
                return operation == detail::PublishOperation::sync_current_directory
                    ? std::make_error_code(std::errc::io_error) : std::error_code{};
            });
        check(std::holds_alternative<PublicationUncertain>(result), "fixture lacks uncertain publication");
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
    const auto before = *session.journal();
    const auto backup = replacement_backup(temp, before);
    rejects<ExecutionJournalError>([&] { (void)session.assess_cleanup(); });
    rejects<ExecutionJournalError>([&] { session.cleanup({another_run, 2, {}}); });
    check(*session.journal() == before && read_fixture_file(backup) == "abc", "uncertain run lost its recovery artifact");
    const auto recovery = session.assess_recovery();
    check(recovery.disposition == RecoveryDisposition::confirm_publication,
        "cleanup refusal made publication unrecoverable");
    check(std::holds_alternative<Published>(session.resume_recovery(recovery))
        && read_fixture_file(backup) == "abc", "recover removed the old contents");
}

void test_cleanup_crash_checkpoints()
{
    using CP = detail::CleanupCheckpoint;
    static CP stop;
    for (const auto checkpoint : {CP::intent, CP::relocated, CP::delete_intent, CP::unlinked, CP::receipt})
    {
        stop = checkpoint;
        Fixture temp;
        commit_cleanup_fixture(temp);
        const auto child = fork();
        check(child >= 0, "cannot spawn cleanup crash fixture");
        if (child == 0)
        {
            try
            {
                ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
                detail::cleanup_execution_backup(session, session.assess_cleanup(), [](CP point) noexcept
                {
                    if (point == stop) _exit(0);
                });
                _exit(3);
            }
            catch (...)
            {
                _exit(2);
            }
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "cleanup did not reach its crash checkpoint");

        {
            ExecutionJournalSession competing(temp.coordinator(), temp.store());
            const auto error = rejects<ExecutionJournalError>([&]
            {
                competing.start(ExecutionRunId{0x73}, ExecutionApproval(temp.context(competing, 2), {}));
            });
            check(std::string_view(error.what()).find("explicit cleanup") != std::string_view::npos,
                "partial cleanup did not block a new execution");

        }
        ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        const auto assessment = session.assess_cleanup();
        check(assessment.candidates.size() == 2 && assessment.candidates[1].disposition == CleanupDisposition::eligible,
            "interruption affected a candidate outside its current intent");
        const auto disposition = checkpoint == CP::intent ? CleanupDisposition::eligible
            : checkpoint == CP::unlinked ? CleanupDisposition::confirm_absence
            : checkpoint == CP::receipt ? CleanupDisposition::recorded : CleanupDisposition::quarantined;
        check(assessment.candidates.front().disposition == disposition, "wrong cleanup restart state");

        session.cleanup(assessment);
        if (checkpoint == CP::unlinked)
        {
            const auto checked_again = session.assess_cleanup();
            check(checked_again.candidates[1].disposition == CleanupDisposition::eligible
                && session.journal()->cleanup_progress().front() == CleanupProgress::absent_after_intent,
                "disputed absence removed an additional file or lost its distinct receipt");
            session.cleanup(checked_again);
        }
        const auto completed = session.assess_cleanup();
        check(std::ranges::all_of(completed.candidates, [](const auto& candidate)
            { return candidate.disposition == CleanupDisposition::recorded; }), "interrupted cleanup did not finish");
        check(read_fixture_file(temp.right_root() / "note") == "new approved bytes"
            && SnapshotStore(temp.store()).load_latest(temp.sync_pair())->generation == 2,
            "cleanup changed the installed file or CURRENT");
    }
}
#endif

detail::InstallationApproval approve_directory_fixture(const Fixture& temp)
{
    return detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(), SyncMode::echo,
        std::nullopt, scan_directory(temp.left_root()), scan_directory(temp.right_root()));
}

void test_directory_ancestry_and_existing_identity()
{
    for (const bool exchange_ancestor : {false, true})
    {
        Fixture temp(false);
        fs::create_directories(temp.left_root() / "a" / "b" / "new");
        fs::create_directories(temp.right_root() / "a" / "b");
        Fixture::write(temp.left_root() / "a" / "b" / "new" / "file.txt", "nested file");
        const auto expected_parent = inspect_execution_object(temp.right_root(), {u8"a", u8"b"}).identity;
        const auto approval = approve_directory_fixture(temp);
        const auto plan = approval.approval.operations();
        check(plan.size() == 2 && plan[0].kind == create_directory && plan[0].destination_ancestry.size() == 2
            && plan[1].kind == create_file && plan[1].destination.parent == ApprovedParent{CreatedParent{0}},
            "directory plan did not bind existing ancestors and the planned parent");
        ExecutionJournalSession session(temp.coordinator(), temp.store(), approval.approval.binding(), approval.coordinator);
        session.start(run, approval.approval);
        rejects<ExecutionJournalError>([&] { session.begin(0, {}); });
        if (exchange_ancestor)
        {
            fs::rename(temp.right_root() / "a", temp.staging() / "old-a");
            fs::create_directory(temp.right_root() / "a");
            fs::rename(temp.staging() / "old-a" / "b", temp.right_root() / "a" / "b");
            check(inspect_execution_object(temp.right_root(), {u8"a", u8"b"}).identity == expected_parent,
                "ancestry fixture changed the immediate parent identity");
            rejects<ExecutionJournalError>([&] { (void)session.prepare_operation(0); });
            check(!fs::exists(temp.right_root() / "a" / "b" / "new")
                && !session.journal()->progress()[0].staging, "replacement of a grandparent went unnoticed");
            continue;
        }

        rejects<ExecutionJournalError>([&] { (void)session.prepare_operation(1); });
        auto dir = session.prepare_operation(0);
        const auto made = session.create_directory(dir);
        auto file_operation = session.prepare_operation(1);
        (void)session.install_new_file(file_operation);
        const auto verified = session.verify_result();
        check(verified.right.entries.size() == 4 && session.journal()->progress()[0].result == made
            && inspect_execution_object(temp.right_root(), {u8"a", u8"b"}).identity == expected_parent
            && read_fixture_file(temp.right_root() / "a" / "b" / "new" / "file.txt") == "nested file",
            "directory creation did not preserve the existing directory or verify the new tree");
        check(std::holds_alternative<Published>(session.publish(verified)), "directory snapshot was not published");
    }
}

void test_directory_collision_and_failed_publication()
{
    for (const bool collision : {true, false})
    {
        Fixture temp(false);
        fs::create_directory(temp.left_root() / "new");
        const auto approval = approve_directory_fixture(temp);
        {
            ExecutionJournalSession session(temp.coordinator(), temp.store(), approval.approval.binding(), approval.coordinator);
            session.start(run, approval.approval);
            auto checked = session.prepare_operation(0);
            if (collision)
            {
                Fixture::write(temp.right_root() / "new", "pre-existing file");
                rejects<ExecutionNameCollision>([&] { (void)session.create_directory(checked); });
                check(!session.journal()->progress()[0].result
                    && read_fixture_file(temp.right_root() / "new") == "pre-existing file",
                    "directory collision adopted or changed an existing file");
            }
            else
            {
                (void)session.create_directory(checked);
                Fixture::write(temp.store() / "snapshot-00000000000000000001.bin", "occupied generation");
                rejects<std::system_error>([&] { (void)session.publish(session.verify_result()); });
                check(fs::is_directory(temp.right_root() / "new")
                    && session.journal()->progress()[0].progress == OperationProgress::completed,
                    "snapshot publication failure lost the created directory");
            }
        }
        ExecutionJournalSession recovery(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        const auto assessment = recovery.assess_recovery();
        check(assessment.disposition == RecoveryDisposition::blocked && !assessment.current_generation,
            "colliding or failed directory run was recoverable without evidence");
    }
}

#ifdef __linux__
void test_directory_rejects_symlink_and_competing_process()
{
    {
        Fixture temp(false);
        fs::create_directories(temp.left_root() / "a" / "new");
        fs::create_directory(temp.right_root() / "a");
        const auto approval = approve_directory_fixture(temp);
        ExecutionJournalSession session(temp.coordinator(), temp.store(), approval.approval.binding(), approval.coordinator);
        session.start(run, approval.approval);
        auto checked = session.prepare_operation(0);
        fs::rename(temp.right_root() / "a", temp.staging() / "a");
        fs::create_directory_symlink(temp.staging() / "a", temp.right_root() / "a");
        rejects<ExecutionJournalError>([&] { (void)session.create_directory(checked); });
        check(fs::is_empty(temp.staging() / "a") && fs::is_symlink(temp.right_root() / "a"),
            "directory installation followed a symlink introduced after approval");
    }
    {
        Fixture temp(false);
        fs::create_directory(temp.left_root() / "new");
        const auto approval = approve_directory_fixture(temp);
        ExecutionJournalSession session(temp.coordinator(), temp.store(), approval.approval.binding(), approval.coordinator);
        session.start(run, approval.approval);
        auto checked = session.prepare_operation(0);
        static fs::path rival;
        rival = temp.right_root() / "new";
        rejects<ExecutionNameCollision>([&]
        {
            (void)detail::ExecutionStaging::install(session, checked, [](detail::InstallationCheckpoint point) noexcept
            {
                if (point != detail::InstallationCheckpoint::at_native_rename)
                    return;
                const auto child = fork();
                if (child == 0)
                {
                    if (!fs::create_directory(rival)) _exit(1);
                    Fixture::write(rival / "owned-by-rival", "preserve");
                    _exit(0);
                }
                int status = 0;
                if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
                    std::terminate();
            });
        });
        const auto& evidence = session.journal()->progress()[0];
        check(evidence.installation->events.back() == InstallationEvent::collision && !evidence.result
            && read_fixture_file(rival / "owned-by-rival") == "preserve",
            "atomic directory installation clobbered the competing process's object");
        check(session.assess_recovery().disposition == RecoveryDisposition::blocked,
            "competing directory was accepted as an owned creation");
    }
}

void test_directory_crash_transitions()
{
    enum class Phase { planned, reservation, unrecorded, created, ready, intent, installed, complete, recovery_receipt, recovery_install };
    static Phase stop;
    for (const auto checkpoint : {Phase::planned, Phase::reservation, Phase::unrecorded, Phase::created, Phase::ready,
        Phase::intent, Phase::installed, Phase::complete, Phase::recovery_receipt, Phase::recovery_install})
    {
        stop = checkpoint;
        Fixture temp(false);
        fs::create_directories(temp.left_root() / "new" / "child");
        Fixture::write(temp.left_root() / "new" / "child" / "file.txt", "nested file");
        const auto approval = approve_directory_fixture(temp);
        const auto child = fork();
        check(child >= 0, "cannot start directory crash fixture");
        if (child == 0)
        {
            try
            {
                ExecutionJournalSession session(temp.coordinator(), temp.store(), approval.approval.binding(), approval.coordinator);
                session.start(run, approval.approval);
                if (stop == Phase::planned) _exit(0);
                if (stop >= Phase::recovery_receipt)
                {
                    (void)detail::resume_execution_recovery(session, session.assess_recovery(), [](detail::RecoveryCheckpoint point) noexcept
                    {
                        using CP = detail::RecoveryCheckpoint;
                        if ((stop == Phase::recovery_receipt && point == CP::receipt)
                            || (stop == Phase::recovery_install && point == CP::resumed_installation)) _exit(0);
                    });
                    _exit(2);
                }
                auto first = session.prepare_operation(0);
                if (stop <= Phase::ready)
                {
                    (void)detail::ExecutionStaging::prepare(session, first, [](detail::StagingCheckpoint point) noexcept
                    {
                        using CP = detail::StagingCheckpoint;
                        if ((stop == Phase::reservation && point == CP::reserved)
                            || (stop == Phase::unrecorded && point == CP::directory_made)
                            || (stop == Phase::created && point == CP::created)) _exit(0);
                        return std::error_code{};
                    });
                    _exit(stop == Phase::ready ? 0 : 3);
                }
                (void)detail::ExecutionStaging::install(session, first, [](detail::InstallationCheckpoint point) noexcept
                {
                    using CP = detail::InstallationCheckpoint;
                    if ((stop == Phase::intent && point == CP::before_rename)
                        || (stop == Phase::installed && point == CP::after_rename)) _exit(0);
                });
                _exit(stop == Phase::complete ? 0 : 4);
            }
            catch (...)
            {
                _exit(5);
            }
        }

        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            ("directory crash did not reach phase " + std::to_string(static_cast<int>(stop))).c_str());
        ExecutionJournalSession session(temp.coordinator(), temp.store(), ExecutionSessionMode::recovery_only);
        const auto assessment = session.assess_recovery();
        const auto phase = assessment.operations.front().state;
        if (stop >= Phase::reservation && stop <= Phase::created)
        {
            const auto stage = session.journal()->progress().front().staging;
            check(stage && (stop == Phase::reservation
                || fs::is_directory(temp.right_root() / fs::path(stage->path.back()))),
                "interrupted stage was not preserved for inspection");
            check(assessment.disposition == RecoveryDisposition::blocked && phase == RecoveryOperationState::uncertain
                && !fs::exists(temp.right_root() / "new"), "partially prepared directory was claimed by recovery");
            rejects<ExecutionJournalError>([&] { (void)session.resume_recovery(assessment); });
            continue;
        }
        check(assessment.disposition == RecoveryDisposition::resume, assessment.reason.c_str());
        const auto expected = stop == Phase::planned || stop == Phase::recovery_receipt ? RecoveryOperationState::unstarted
            : stop == Phase::ready ? RecoveryOperationState::staged : stop == Phase::intent ? RecoveryOperationState::creation_intent
            : stop == Phase::installed ? RecoveryOperationState::installed : RecoveryOperationState::completed;
        check(phase == expected && assessment.operations[1].state == RecoveryOperationState::unstarted,
            "directory recovery lost an intent or an ordered dependency");
        const auto identity = fs::exists(temp.right_root() / "new")
            ? std::optional{inspect_execution_object(temp.right_root(), {u8"new"}).identity} : std::nullopt;
        check(std::get<Published>(session.resume_recovery(assessment)).generation == 1
            && read_fixture_file(temp.right_root() / "new" / "child" / "file.txt") == "nested file"
            && (!identity || *identity == inspect_execution_object(temp.right_root(), {u8"new"}).identity),
            "directory recovery did not preserve the owned directory and publish the completed tree");
    }
}
#endif

#ifdef _WIN32
detail::InstallationApproval approve_removal_fixture(const Fixture& temp)
{
    fs::create_directories(temp.left_root() / "parent" / "old");
    fs::create_directories(temp.right_root() / "parent" / "old");
    Fixture::write(temp.right_root() / "parent" / "neighbor", "retain");
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        session.start(run, ExecutionApproval(temp.context(session), {}));
        check(std::holds_alternative<Published>(session.publish(session.verify_result())),
            "cannot publish directory removal baseline");
    }
    fs::remove(temp.left_root() / "parent" / "old");
    const auto baseline = SnapshotStore(temp.store()).load_latest(temp.sync_pair());
    const auto result = detail::approve_installations(temp.coordinator(), temp.store(), temp.sync_pair(), SyncMode::echo,
        baseline, scan_directory(temp.left_root()), scan_directory(temp.right_root()));
    check(result.approval.operations().size() == 1
        && result.approval.operations()[0].kind == ExecutionOperation::remove_empty_directory,
        "fixture did not produce exactly one empty directory removal");
    return result;
}

void test_ntfs_directory_removal_rechecks_changes_and_preserves_neighbors()
{
    for (int change = 0; change < 4; ++change)
    {
        Fixture temp(false);
        const auto plan = approve_removal_fixture(temp);
        const auto parent = temp.right_root() / "parent";
        const auto path = parent / "old";
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(another_run, plan.approval);
        auto operation = session.prepare_operation(0);
        if (change == 0)
        {
            Fixture::write(path / "late-file", "late contents");
            rejects<std::exception>([&] { session.remove_empty_directory(operation); });
            check(read_fixture_file(path / "late-file") == "late contents", "filled directory was removed");
        }
        else if (change == 1)
        {
            fs::rename(path, temp.staging() / "previous");
            fs::create_directory(path);
            rejects<std::exception>([&] { session.remove_empty_directory(operation); });
            check(fs::is_directory(path) && fs::is_directory(temp.staging() / "previous"),
                "directory removal adopted a different object");
        }
        else if (change == 2)
        {
            const auto displaced_parent = temp.staging() / "old-parent";
            std::error_code rename_error;
            fs::rename(parent, displaced_parent, rename_error);
            if (rename_error == std::errc::permission_denied)
            {
                // The pinned parent handle may deny the namespace exchange
                // before the test can perform it. That is a valid defense:
                // the approved directory and its neighbor must remain intact.
                check(fs::is_directory(parent) && fs::is_directory(path)
                    && read_fixture_file(parent / "neighbor") == "retain",
                    "denied parent exchange changed the directory or its neighbor");
                check(!session.journal()->progress()[0].result
                    && !session.journal()->progress()[0].removal,
                    "denied parent exchange unexpectedly advanced the journal");
                continue;
            }
            if (rename_error)
                throw fs::filesystem_error("cannot move parent for directory-removal race test",
                    parent, displaced_parent, rename_error);
            fs::create_directory(parent);
            fs::rename(displaced_parent / "old", path);
            rejects<std::exception>([&] { session.remove_empty_directory(operation); });
            check(fs::is_directory(path), "directory removal ignored parent exchange");
            continue;
        }
        else
        {
            Fixture::write(fs::path(path.native() + L":retained"), "named stream");
            rejects<std::exception>([&] { session.remove_empty_directory(operation); });
            check(read_fixture_file(fs::path(path.native() + L":retained")) == "named stream",
                "directory removal destroyed a named data stream");
        }
        check(!session.journal()->progress()[0].result && !session.journal()->progress()[0].removal
            && read_fixture_file(parent / "neighbor") == "retain", "rejected deletion changed the directory or its neighbor");
    }
}

void test_ntfs_directory_removal_race_and_failed_publication()
{
    {
        Fixture temp(false);
        const auto plan = approve_removal_fixture(temp);
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(another_run, plan.approval);
        auto operation = session.prepare_operation(0);
        static fs::path competing_file;
        static bool added;
        competing_file = temp.right_root() / "parent" / "old" / "concurrent";
        added = false;
        bool refused = false;
        try
        {
            detail::remove_directory_for_test(session, operation, [](detail::DirectoryRemovalCheckpoint point) noexcept
            {
                if (point != detail::DirectoryRemovalCheckpoint::before_delete)
                    return;
                std::thread other([&]
                {
                    std::ofstream out(competing_file, std::ios::binary);
                    if (out)
                    {
                        out << "concurrent";
                        out.close();
                        added = static_cast<bool>(out);
                    }
                });
                other.join();
            });
        }
        catch (const std::exception&)
        {
            refused = true;
        }
        if (added)
            check(refused && read_fixture_file(competing_file) == "concurrent", "native removal deleted a concurrently created file");
        else
            check(!refused && !fs::exists(competing_file.parent_path()), "empty directory removal did not finish");
        check(read_fixture_file(temp.right_root() / "parent" / "neighbor") == "retain",
            "competing fill changed the unapproved neighbor");
    }
    {
        Fixture temp(false);
        const auto plan = approve_removal_fixture(temp);
        ExecutionJournalSession session(temp.coordinator(), temp.store(), plan.approval.binding(), plan.coordinator);
        session.start(another_run, plan.approval);
        auto operation = session.prepare_operation(0);
        session.remove_empty_directory(operation);
        Fixture::write(temp.store() / "snapshot-00000000000000000002.bin", "already occupied");
        rejects<std::system_error>([&] { (void)session.publish(session.verify_result()); });
        check(session.journal()->progress()[0].removal->progress == DirectoryRemovalProgress::removed
            && session.assess_recovery().disposition == RecoveryDisposition::blocked
            && read_fixture_file(temp.right_root() / "parent" / "neighbor") == "retain",
            "publication failure discarded the deletion receipt or modified a neighbor");
    }
}
#else
void test_linux_directory_removal_is_blocked_before_intent()
{
    Fixture temp(false);
    fs::create_directory(temp.right_root() / "old");
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session, 1);
    const auto target = inspect_execution_object(temp.right_root(), {u8"old"});
    const ApprovedOperation operation{ExecutionOperation::remove_empty_directory, right, {u8"old"},
        {context.left_root, ExpectedAbsent{}}, {context.right_root, target}};
    rejects<ExecutionJournalError>([&] { session.start(run, ExecutionApproval(context, {operation})); });
    check(!session.journal() && inspect_execution_object(temp.right_root(), {u8"old"}) == target,
        "Linux accepted a name-relative deletion without an identity-bound operation");
}
#endif

void test_installation_publish_failure()
{
    Fixture temp;
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
    auto prepared = session.prepare_operation(0);
    const auto result = session.install_new_file(prepared);
    const auto snapshot = session.verify_result();
    Fixture::write(temp.store() / "snapshot-00000000000000000001.bin", "unreferenced generation");
    rejects<std::system_error>([&] { (void)session.publish(snapshot); });
    check(session.recovery_required() && session.journal()->state() == ExecutionRunState::publication_failed
        && session.journal()->progress().front().installation->events.back() == InstallationEvent::installed
        && result == inspect_execution_object(temp.right_root(), {u8"note"}).identity
        && !SnapshotStore(temp.store()).load_latest(temp.sync_pair()), "publication failure erased a completed installation");
}

void test_recover_ready_stage_without_intent()
{
    Fixture temp;
    ObjectIdentity staged_identity;
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        const auto context = temp.context(session);
        session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
        auto prepared = session.prepare_operation(0);
        staged_identity = detail::ExecutionStaging::prepare(session, prepared).identity;
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    check(session.recovery_required() && session.inspect_staging(run, 0) == StagingObservation::verified
        && !session.journal()->progress()[0].installation, "ready pre-installation artifact was lost");
    check(session.recover_new_file(run, 0) == staged_identity
        && session.inspect_staging(run, 0) == StagingObservation::missing
        && session.journal()->progress()[0].installation->events.back() == InstallationEvent::installed,
        "verified ready artifact was not installed by explicit recovery");
}

void test_recover_completed_installation_before_publish()
{
    Fixture temp;
    ObjectIdentity installed;
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        const auto context = temp.context(session);
        session.start(run, ExecutionApproval(context, {temp.approved_file(context)}));
        auto prepared = session.prepare_operation(0);
        installed = session.install_new_file(prepared);
    }
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    check(session.recovery_required() && session.journal()->operations_completed()
        && session.journal()->progress()[0].installation->events.back() == InstallationEvent::installed,
        "completed installation lost its unpublished state");
    check(session.recover_new_file(run, 0) == installed && !session.recovery_required()
        && session.journal()->progress()[0].installation->events.back() == InstallationEvent::recovery_validated,
        "completed installation was not durably revalidated");
    check(std::holds_alternative<Published>(session.publish(session.verify_result())),
        "revalidated plan could not be published");
}

void test_complete_inventory_gate()
{
    Fixture temp;
    Fixture::write(temp.right_root() / "stable", "one");
    ExecutionJournalSession session(temp.coordinator(), temp.store());
    const auto context = temp.context(session);
    Fixture::write(temp.right_root() / "unplanned", "x");
    rejects<ExecutionJournalError>([&] { session.start(run, ExecutionApproval(context, {})); });
    fs::remove(temp.right_root() / "unplanned");

    session.start(run, ExecutionApproval(temp.context(session), {}));
    const auto snapshot = session.verify_result();
    const auto reject_result = [&]
    {
        rejects<ExecutionJournalError>([&] { (void)session.verify_result(); });
        rejects<ExecutionJournalError>([&] { (void)session.publish(snapshot); });
        check(!SnapshotStore(temp.store()).load_latest(temp.sync_pair()), "inventory mismatch published CURRENT");
    };

    Fixture::write(temp.right_root() / "unplanned", "x");
    reject_result();
    fs::remove(temp.right_root() / "unplanned");

#ifdef __linux__
    fs::create_symlink("stable", temp.right_root() / "unknown");
    reject_result();
    fs::remove(temp.right_root() / "unknown");
#endif

    Fixture::write(temp.right_root() / "stable", "two");
    reject_result();
    fs::remove(temp.right_root() / "stable");
    reject_result();
}

void test_corrupt_journal_stops_session()
{
    Fixture temp;
    {
        ExecutionJournalSession session(temp.coordinator(), temp.store());
        const auto initial = temp.context(session);
        session.start(run, ExecutionApproval(initial, {temp.approved_file(initial)}));
        std::ofstream(temp.journal(), std::ios::binary | std::ios::trunc) << "partial";
        rejects<ExecutionJournalError>([&] { session.begin(0, staged(initial)); });
        check(session.recovery_required(), "failed persistence did not poison the current session");
    }
    rejects<ExecutionJournalError>([&] { ExecutionJournalSession reopened(temp.coordinator(), temp.store()); });
    const auto size = fs::file_size(temp.journal());
    check(size == 7 && !SnapshotStore(temp.store()).load_latest(temp.sync_pair()), "invalid journal was modified or bypassed");
}

#endif
} // namespace

int main(int argc, char* argv[])
{
#if defined(__linux__) || defined(_WIN32)
    const auto command = argc == 2 ? std::string_view(argv[1]) : std::string_view{};
#ifdef _WIN32
    if (command == "--secure-coordinator")
    {
        try
        {
            secure_test_coordinator(L"coord");
            return 0;
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (command == "--conflict-foreign-target")
        return MoveFileExW(L"note", L"../staging/original", 0)
            && MoveFileExW(L"../staging/foreign", L"note", 0) ? 0 : 1;
    if (command == "--conflict-copy-crash")
    {
        try
        {
            const SyncPair configured{pair.id, {u8"left", u8"l"}, {u8"right", u8"r"}};
            const auto baseline = SnapshotStore("store").load_latest(configured);
            const auto plan = detail::approve_installations("coord", "store", configured, SyncMode::echo,
                baseline, scan_directory("left"), scan_directory("right"));
            ExecutionJournalSession session("coord", "store", plan.approval.binding(), plan.coordinator);
            session.start(another_run, plan.approval);
            detail::ConflictStaging::preserve(session, []() noexcept { std::_Exit(73); });
            return 3;
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (command == "--ntfs-replacement-regressions")
    {
        try
        {
            test_ntfs_rename_share_modes();
            std::cout << "PASS: native NTFS replacement share modes\n";
            test_ntfs_conflict_preserves_foreign_identity();
            std::cout << "PASS: Stage A foreign same-content target, conflict copy and unchanged baseline\n";
            test_ntfs_orphan_conflict_copy_blocks_new_run();
            std::cout << "PASS: orphan NTFS conflict copy blocks a new run without modifying evidence\n";
            return 0;
        }
        catch (const std::exception& error)
        {
            std::cerr << "FAIL: NTFS replacement regression: " << error.what() << '\n';
            return 1;
        }
    }
    if (command.starts_with("--removal-crash-"))
    {
        try
        {
            using CP = detail::DirectoryRemovalCheckpoint;
            static const auto stop = command.ends_with("intent") ? CP::before_delete
                : command.ends_with("receipt") ? CP::receipt : CP::namespace_absent;
            const auto interrupt = [](CP point) noexcept { if (point == stop) std::_Exit(0); };
            if (command.ends_with("recovery"))
            {
                ExecutionJournalSession session("coord", "store", ExecutionSessionMode::recovery_only);
                (void)detail::resume_directory_removal_for_test(session, session.assess_recovery(), interrupt);
                return 3;
            }
            const SyncPair configured{pair.id, {u8"left", u8"l"}, {u8"right", u8"r"}};
            const auto baseline = SnapshotStore("store").load_latest(configured);
            const auto plan = detail::approve_installations("coord", "store", configured, SyncMode::echo,
                baseline, scan_directory("left"), scan_directory("right"));
            ExecutionJournalSession session("coord", "store", plan.approval.binding(), plan.coordinator);
            session.start(another_run, plan.approval);
            auto first = session.prepare_operation(0);
            detail::remove_directory_for_test(session, first, interrupt);
            return 3;
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
#endif
    if (command == "--cleanup-crash")
    {
        try
        {
            ExecutionJournalSession session("coord", "store", ExecutionSessionMode::recovery_only);
            detail::cleanup_execution_backup(session, session.assess_cleanup(), [](detail::CleanupCheckpoint point) noexcept
            {
                if (point == detail::CleanupCheckpoint::unlinked) std::_Exit(0);
            });
            return 3;
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (command == "--replace-crash-before" || command == "--replace-crash-after"
        || command == "--directory-crash-before" || command == "--directory-crash-after")
    {
        try
        {
            static const auto stop = command.ends_with("-before")
                ? detail::InstallationCheckpoint::before_rename : detail::InstallationCheckpoint::after_rename;
            const SyncPair configured{pair.id, {u8"left", u8"l"}, {u8"right", u8"r"}};
            const auto baseline = SnapshotStore("store").load_latest(configured);
            const auto plan = detail::approve_installations("coord", "store", configured, SyncMode::echo,
                baseline, scan_directory("left"), scan_directory("right"));
            ExecutionJournalSession session("coord", "store", plan.approval.binding(), plan.coordinator);
            session.start(another_run, plan.approval);
            auto first = session.prepare_operation(0);
            (void)detail::ExecutionStaging::install(session, first, [](detail::InstallationCheckpoint point) noexcept
            {
                if (point == stop) std::_Exit(0);
            });
            return 3;
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (command == "--recovery-fixture")
    {
        try
        {
            const SyncPair configured{pair.id, {u8"left", u8"l"}, {u8"right", u8"r"}};
            const auto plan = detail::approve_installations("coord", "store", configured, SyncMode::echo,
                std::nullopt, scan_directory("left"), scan_directory("right"));
            ExecutionJournalSession session("coord", "store", plan.approval.binding(), plan.coordinator);
            session.start(run, plan.approval);
            auto first = session.prepare_operation(0);
            (void)session.install_new_file(first);
            return 0;
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
#endif
    const std::pair<const char*, void (*)()> tests[]{
        {"conflict journal format and publication guard", test_conflict_record_round_trip},
        {"round trip and transitions", test_round_trip},
        {"approval and recovery validation", test_approval_and_recovery_validation},
        {"corrupt bytes rejected", test_corrupt_bytes},
        {"directory removal journal integrity", test_directory_removal_journal_receipt},
        {"legacy journals stay active", test_v1_journal_reopens_as_active},
        {"v5 journals remain readable", test_v5_journal_without_backup_is_readable},
#if defined(__linux__) || defined(_WIN32)
        {"generation conflict and same-process publication", test_generation_conflict},
        {"execution lock excludes other stores", test_coordinator_excludes_other_stores},
        {"interrupted run is visible and blocked", test_reopened_journal_requires_recovery},
        {"corrupt on-disk journal stops the session", test_corrupt_journal_stops_session},
        {"live identity, type and content checks", test_live_identity_and_content_changes},
        {"live parent identity", test_parent_identity},
        {"publication, durable completion and cancellation", test_publication_and_reuse},
        {"failed publication blocks new runs", test_publication_failure},
        {"snapshot must record a completed target", test_publish_completed_target},
        {"pinned parent and source substitution", test_pinned_parent_and_source},
        {"verified staging in the checked target parent", test_staging},
        {"stage name collisions preserve the occupant", test_staging_collision},
        {"partial staging remains recorded and untouched", test_partial_staging},
        {"complete inventory gates publication", test_complete_inventory_gate},
        {"CLI approval rejects late changes", test_cli_approval_rejects_late_changes},
        {"atomic exclusive file installation", test_exclusive_installation},
#ifdef _WIN32
        {"NTFS preview uses current handle metadata", test_ntfs_preview_uses_open_object_metadata},
        {"NTFS installation denies competing DELETE opens", test_ntfs_namespace_guard_lifetime},
#endif
#ifdef __linux__
        {"replacement retains original byte copy", test_replacement_retains_backup},
#endif
        {"legacy Contribute replacements are blocked", test_contribute_refuses_legacy_replacement_recovery},
        {"Contribute recovery preserves divergence", test_contribute_recovery_publishes_preserved_divergence},
        {"snapshot-only Echo recovery preserves right-only data", test_snapshot_only_echo_recovery_keeps_right_only_data},
        {"directory ancestry and existing identities", test_directory_ancestry_and_existing_identity},
        {"directory collision and failed snapshot publication", test_directory_collision_and_failed_publication},
#ifdef _WIN32
        {"NTFS empty directory removal protects changed targets and neighbors", test_ntfs_directory_removal_rechecks_changes_and_preserves_neighbors},
        {"NTFS directory removal race and failed publication", test_ntfs_directory_removal_race_and_failed_publication},
#else
        {"Linux blocks unsupported directory removal", test_linux_directory_removal_is_blocked_before_intent},
#endif
#ifdef __linux__
        {"cleanup rejects missing, modified and unrelated objects", test_cleanup_rejects_missing_changed_files_and_current},
#endif
#ifdef __linux__
        {"cleanup excludes competing sessions", test_cleanup_serializes_with_execution_and_other_cleanup},
#endif
#ifdef __linux__
        {"replacement rejects updated targets and occupied backup", test_replacement_blocks_changed_target_and_backup_collision},
#endif
        {"replacement rechecks a competing writer", test_replacement_rechecks_competing_writer},
#ifdef _WIN32
        {"replacement preserves alternate NTFS streams", test_windows_replacement_preserves_alternate_stream},
#endif
#ifdef __linux__
        {"replacement blocks unresolved backup or publication", test_replacement_blocks_missing_changed_backup_and_failed_publication},
#endif
        {"installation collision and verified retry", test_installation_collision},
        {"early destination collision is journaled", test_collision_before_staging},
        {"installation rejects parent substitution", test_installation_parent_exchange},
        {"recovery rechecks before writing", test_recovery_rechecks_before_writing},
        {"recovery binds baseline contents", test_recovery_rejects_replaced_baseline_contents},
        {"failed snapshot publication preserves installed data", test_installation_publish_failure},
        {"explicit recovery of ready stage before intent", test_recover_ready_stage_without_intent},
        {"completed installation recovered before snapshot", test_recover_completed_installation_before_publish},
#ifdef __linux__
        {"uncertain publication requires exact reconciliation", test_uncertain_publication},
        {"crashes before and after CURRENT", test_crash_with_publication_intent},
        {"staging abort retains uncertain artifact", test_staging_abort},
        {"controlled recovery crash matrix", test_recovery_crash_matrix},
        {"replacement crash transitions", test_replacement_crash_transitions},
        {"cleanup excludes other processes", test_cleanup_excludes_other_processes},
        {"cleanup refuses uncertain publication", test_cleanup_refuses_publication_uncertainty},
        {"cleanup crash checkpoints", test_cleanup_crash_checkpoints},
        {"directory blocks symlink and competing process", test_directory_rejects_symlink_and_competing_process},
        {"directory crash transitions and recovery", test_directory_crash_transitions},
        {"crashes during a confirmed recovery", test_crash_during_confirmed_recovery},
        {"installation abort before and after rename", test_installation_abort_and_recovery},
        {"Linux installation requires protected parent permissions", test_linux_installation_requires_protected_parent},
#endif
#endif
    };
    for (const auto& [name, test] : tests)
    {
        try
        {
            test();
            std::cout << "PASS: " << name << '\n';
        }
        catch (const std::exception& error)
        {
            std::cerr << "FAIL: " << name << ": " << error.what() << '\n';
            return 1;
        }
    }
    return 0;
}
