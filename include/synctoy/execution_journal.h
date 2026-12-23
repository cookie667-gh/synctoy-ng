#pragma once

#include "synctoy/snapshot_store.h"
#include "synctoy/sync_preview.h"

#include <memory>
#include <variant>

namespace synctoy
{

using RelativePath = std::vector<std::u8string>;
using ExecutionRunId = std::array<std::uint8_t, 16>;
using ExecutionDigest = std::array<std::uint8_t, 32>;

enum class IdentityBackend { linux_filesystem, windows_ntfs };

struct ObjectIdentity
{
    IdentityBackend backend{};
    std::uint64_t volume{};
    std::array<std::uint8_t, 16> object{};

    bool operator==(const ObjectIdentity&) const = default;
};

struct ExpectedFileContent
{
    std::uint64_t size{};
    ExecutionDigest sha256{};

    bool operator==(const ExpectedFileContent&) const = default;
};

struct ExpectedPresent
{
    ObjectIdentity identity;
    EntryType type{};
    std::optional<ExpectedFileContent> content;

    bool operator==(const ExpectedPresent&) const = default;
};

struct ExpectedAbsent { bool operator==(const ExpectedAbsent&) const = default; };
struct UnknownObservation { bool operator==(const UnknownObservation&) const = default; };

struct CreatedParent
{
    std::uint32_t operation_index{};

    bool operator==(const CreatedParent&) const = default;
};

using ApprovedParent = std::variant<ObjectIdentity, CreatedParent>;

struct PathPrecondition
{
    // An absence is evidence about a name in a particular directory.
    ApprovedParent parent;
    std::variant<UnknownObservation, ExpectedAbsent, ExpectedPresent> observation;

    bool operator==(const PathPrecondition&) const = default;
};

enum class ExecutionOperation { create_file, replace_file, create_directory, remove_file, remove_empty_directory };

struct ApprovedOperation
{
    ExecutionOperation kind{};
    SyncSide target{};
    RelativePath path;
    PathPrecondition source;
    PathPrecondition destination;
    std::vector<ApprovedParent> destination_ancestry{};

    bool operator==(const ApprovedOperation&) const = default;
};

struct ApprovalBinding
{
    SyncPair pair;
    SyncMode mode{};
    ObjectIdentity store;
    ObjectIdentity left_root;
    ObjectIdentity right_root;
    std::optional<std::uint64_t> previous_generation;
    std::optional<ExecutionDigest> approved_inventory{};
    std::optional<ExecutionDigest> previous_snapshot_digest{};

    bool operator==(const ApprovalBinding&) const = default;
};

class ExecutionJournalError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

class ExecutionGenerationConflict : public ExecutionJournalError
{
public:
    explicit ExecutionGenerationConflict(std::optional<std::uint64_t> actual);
    [[nodiscard]] std::optional<std::uint64_t> actual_generation() const noexcept { return actual_; }

private:
    std::optional<std::uint64_t> actual_;
};

class ExecutionNameCollision : public ExecutionJournalError
{
public:
    using ExecutionJournalError::ExecutionJournalError;
};

class ExecutionJournal;

class ExecutionApproval
{
public:
    ExecutionApproval(ApprovalBinding binding, std::vector<ApprovedOperation> operations);
    ExecutionApproval(const ExecutionApproval&) = default;
    ExecutionApproval& operator=(const ExecutionApproval&) = delete;

    [[nodiscard]] const ApprovalBinding& binding() const noexcept { return data_->binding; }
    [[nodiscard]] std::span<const ApprovedOperation> operations() const noexcept { return data_->operations; }
    // Older journals can be inspected without authorizing obsolete operations.
    void require_mode_policy() const;

    bool operator==(const ExecutionApproval& other) const { return *data_ == *other.data_; }

private:
    friend ExecutionJournal deserialize_execution_journal(std::span<const std::uint8_t> bytes);
    struct JournalRead {};
    ExecutionApproval(ApprovalBinding binding, std::vector<ApprovedOperation> operations, JournalRead);
    struct Data
    {
        ApprovalBinding binding;
        std::vector<ApprovedOperation> operations;

        bool operator==(const Data&) const = default;
    };
    std::shared_ptr<const Data> data_;
};

struct RecoveryArtifact
{
    // Name in the protected, side-local recovery area.
    RelativePath path;
    ObjectIdentity identity;

    bool operator==(const RecoveryArtifact&) const = default;
};

struct RecoveryInfo
{
    std::optional<RecoveryArtifact> staged;
    std::optional<RecoveryArtifact> backup;

    bool operator==(const RecoveryInfo&) const = default;
};

[[nodiscard]] constexpr bool installs_regular_file(ExecutionOperation operation)
{
    return operation == ExecutionOperation::create_file || operation == ExecutionOperation::replace_file;
}

[[nodiscard]] constexpr bool installs_object(ExecutionOperation operation)
{
    return installs_regular_file(operation) || operation == ExecutionOperation::create_directory;
}

enum class OperationProgress { planned, begun, completed };
enum class ExecutionRunState { active, publishing, publication_failed, publication_uncertain, committed, cancelled };
enum class StagingProgress { reserved, created, ready, failed, collision };
enum class StagingObservation { missing, unowned, exchanged, incomplete, verified };
enum class InstallationEvent
{
    intent, collision, uncertain, recovery_started, recovery_retry, recovery_confirm, recovery_blocked, installed,
    validation_failed, recovery_validated
};

struct InstallationRecord
{
    ExecutionDigest target_namespace;
    std::vector<InstallationEvent> events;

    bool operator==(const InstallationRecord&) const = default;
};

enum class DirectoryRemovalProgress { intent, removed, uncertain };

struct DirectoryRemovalRecord
{
    ObjectIdentity object;
    ExecutionDigest target_namespace;
    DirectoryRemovalProgress progress;

    bool operator==(const DirectoryRemovalRecord&) const = default;
};

struct StagingRecord
{
    RelativePath path;
    ObjectIdentity parent;
    StagingProgress progress{StagingProgress::reserved};
    std::optional<ObjectIdentity> object;
    std::optional<ExecutionDigest> target_namespace{};

    bool operator==(const StagingRecord&) const = default;
};

struct JournalOperation
{
    OperationProgress progress{OperationProgress::planned};
    std::optional<RecoveryInfo> recovery;
    std::optional<ObjectIdentity> result;
    std::optional<StagingRecord> staging{};
    std::optional<InstallationRecord> installation{};
    std::optional<StagingRecord> backup{};
    std::optional<DirectoryRemovalRecord> removal{};

    bool operator==(const JournalOperation&) const = default;
};

enum class ConflictReason { replacement_unavailable, foreign_identity, modified, missing, inaccessible, ambiguous };
enum class ConflictCopyState { reserved, created, stage_ready, secured, failed };

struct ConflictCopy
{
    // One conflict-only action per run. Pair, relative path, original ID and
    // approved size/hash are bound by approval().operations().front().
    ObjectIdentity parent;
    std::u8string name;
    ConflictReason reason{};
    std::optional<ObjectIdentity> observed;
    std::optional<std::uint32_t> target_error;
    ConflictCopyState state{ConflictCopyState::reserved};
    std::optional<ObjectIdentity> object{};
    std::optional<std::uint32_t> copy_error{};
    bool recovered{};

    bool operator==(const ConflictCopy&) const = default;
};

[[nodiscard]] std::string_view conflict_reason_name(ConflictReason reason);

enum class RecoveryDisposition { blocked, resume, confirm_publication, confirm_conflict_copy };
enum class RecoveryOperationState { unstarted, staged, creation_intent, removal_intent, removed, installed, completed, uncertain, conflict_copy };

struct RecoveryOperationAssessment
{
    RecoveryOperationState state{};
    std::string reason;

    bool operator==(const RecoveryOperationAssessment&) const = default;
};

struct ExecutionRecoveryAssessment
{
    ExecutionRunId run_id{};
    RecoveryDisposition disposition{RecoveryDisposition::blocked};
    std::optional<std::uint64_t> current_generation;
    bool current_read{};
    std::uint32_t attempts{};
    std::vector<RecoveryOperationAssessment> operations;
    std::string reason;

    bool operator==(const ExecutionRecoveryAssessment&) const = default;
};

enum class CleanupProgress { relocate_intent, delete_intent, removed, absent_after_intent };
enum class CleanupDisposition { eligible, quarantined, confirm_absence, recorded };

struct CleanupTarget
{
    std::size_t operation;
    bool displaced;
};

struct CleanupCandidate
{
    SyncSide side;
    RelativePath original;
    std::optional<RelativePath> holding_path;
    CleanupDisposition disposition;

    bool operator==(const CleanupCandidate&) const = default;
};

struct ExecutionCleanupAssessment
{
    ExecutionRunId run_id;
    std::uint64_t generation;
    std::vector<CleanupCandidate> candidates;

    bool operator==(const ExecutionCleanupAssessment&) const = default;
};

enum class ExecutionSessionMode { recovery_only };

class ExecutionJournal
{
public:
    ExecutionJournal(ExecutionRunId run_id, ExecutionApproval approval,
        std::optional<ExecutionDigest> expected_inventory = std::nullopt);

    [[nodiscard]] const ExecutionRunId& run_id() const noexcept { return run_id_; }
    [[nodiscard]] const ExecutionApproval& approval() const noexcept { return approval_; }
    [[nodiscard]] std::span<const JournalOperation> progress() const noexcept { return progress_; }
    [[nodiscard]] bool operations_completed() const noexcept { return next_ == progress_.size(); }
    [[nodiscard]] ExecutionRunState state() const noexcept { return state_; }
    [[nodiscard]] const std::optional<ExecutionDigest>& publication_digest() const noexcept { return digest_; }
    [[nodiscard]] const std::optional<ExecutionDigest>& expected_inventory() const noexcept { return expected_inventory_; }
    [[nodiscard]] bool terminal() const noexcept;
    [[nodiscard]] std::uint32_t recovery_attempts() const noexcept { return recovery_attempts_; }
    [[nodiscard]] std::vector<CleanupTarget> cleanup_targets() const;
    [[nodiscard]] std::span<const CleanupProgress> cleanup_progress() const noexcept { return cleanup_; }
    void record_cleanup(std::size_t target, CleanupProgress progress);
    [[nodiscard]] const std::optional<ConflictCopy>& conflict() const noexcept { return conflict_; }
    void record_conflict(ConflictCopy next);


    // Recording a transition has no filesystem effect on either sync root.
    void begin(std::size_t operation, RecoveryInfo recovery);
    void complete(std::size_t operation, std::optional<ObjectIdentity> result);
    void reserve_staging(std::size_t operation, RelativePath path, ObjectIdentity parent,
        std::optional<ExecutionDigest> target_namespace = std::nullopt, bool backup = false);
    void record_staging_object(std::size_t operation, ObjectIdentity object, bool backup = false);
    void finish_staging(std::size_t operation, bool ready, bool collision = false, bool backup = false);
    void start_installation(std::size_t operation, ExecutionDigest target_namespace);
    void start_directory_removal(std::size_t operation, ObjectIdentity object, ExecutionDigest target_namespace);
    void record_directory_removal(std::size_t operation, DirectoryRemovalProgress progress);

    void record_installation(std::size_t operation, InstallationEvent event);
    void prepare_publication(ExecutionDigest digest);
    void record_publication_failure(bool uncertain);
    void commit_publication();
    void cancel_unstarted();
    void record_recovery_attempt();

    bool operator==(const ExecutionJournal&) const = default;

private:
    friend ExecutionJournal deserialize_execution_journal(std::span<const std::uint8_t> bytes);
    ExecutionRunId run_id_;
    ExecutionApproval approval_;
    std::vector<JournalOperation> progress_;
    std::size_t next_{};
    ExecutionRunState state_{ExecutionRunState::active};
    std::optional<ExecutionDigest> digest_;
    std::optional<ExecutionDigest> expected_inventory_;
    std::uint32_t recovery_attempts_{};
    std::vector<CleanupProgress> cleanup_;
    std::optional<ConflictCopy> conflict_;
    void validate_conflict(const ConflictCopy& record) const;
};

[[nodiscard]] std::vector<std::uint8_t> serialize_execution_journal(const ExecutionJournal& journal);
[[nodiscard]] ExecutionJournal deserialize_execution_journal(std::span<const std::uint8_t> bytes);

// Read-only evidence collection. An empty path refers to the directory root.
[[nodiscard]] ExpectedPresent inspect_execution_object(const std::filesystem::path& root,
    const RelativePath& relative_path = {});

namespace detail { struct ExecutionStaging; struct ConflictStaging; }

// Owns the native handles from the verified observation. Only the internal
// preparation backend can consume these handles for staging.
class PreparedExecutionOperation
{
public:
    ~PreparedExecutionOperation();
    PreparedExecutionOperation(PreparedExecutionOperation&&) noexcept;
    PreparedExecutionOperation& operator=(PreparedExecutionOperation&&) noexcept;
    PreparedExecutionOperation(const PreparedExecutionOperation&) = delete;
    PreparedExecutionOperation& operator=(const PreparedExecutionOperation&) = delete;

private:
    friend class ExecutionJournalSession;
    friend struct detail::ExecutionStaging;
    struct Impl;
    explicit PreparedExecutionOperation(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// All application sessions must share one provisioned local coordination
// directory. The session owns the coordinator lock and the store's publication
// lock. The coordinator holds the single active journal for the domain.
// Reopened unfinished journals permit explicit reconciliation only.
class ExecutionJournalSession
{
public:
    ExecutionJournalSession(const std::filesystem::path& coordinator_root,
                            const std::filesystem::path& store_root);
    // Check the approved metadata and root identities before opening lock files.
    ExecutionJournalSession(const std::filesystem::path& coordinator_root,
        const std::filesystem::path& store_root, const ApprovalBinding& binding,
        const ObjectIdentity& coordinator_identity);
    // Inspect an existing journal and take its existing locks, without creating files.
    ExecutionJournalSession(const std::filesystem::path& coordinator_root,
        const std::filesystem::path& store_root, ExecutionSessionMode mode);
    ~ExecutionJournalSession();
    ExecutionJournalSession(const ExecutionJournalSession&) = delete;
    ExecutionJournalSession& operator=(const ExecutionJournalSession&) = delete;

    [[nodiscard]] ObjectIdentity store_identity() const;
    [[nodiscard]] const ExecutionJournal* journal() const noexcept;
    [[nodiscard]] bool recovery_required() const noexcept;

    [[nodiscard]] ExecutionDigest capture_inventory(const ApprovalBinding& binding) const;
    void start(ExecutionRunId run_id, ExecutionApproval approval);
    [[nodiscard]] PreparedExecutionOperation prepare_operation(std::size_t operation) const;
    void revalidate(const PreparedExecutionOperation& operation) const;
    void verify_operation(std::size_t operation) const;
    [[nodiscard]] ObjectIdentity install_new_file(PreparedExecutionOperation& operation);
    [[nodiscard]] ObjectIdentity replace_file(PreparedExecutionOperation& operation);
    void preserve_replacement_conflict();
    void confirm_conflict_copy(const ExecutionRecoveryAssessment& confirmed);
    [[nodiscard]] ObjectIdentity create_directory(PreparedExecutionOperation& operation);
    void remove_empty_directory(PreparedExecutionOperation& operation);
    [[nodiscard]] StagingObservation inspect_staging(ExecutionRunId run_id, std::size_t operation) const;
    [[nodiscard]] ObjectIdentity recover_new_file(ExecutionRunId run_id, std::size_t operation);
    void begin(std::size_t operation, RecoveryInfo recovery);
    void complete(std::size_t operation, std::optional<ObjectIdentity> result);
    [[nodiscard]] PairSnapshot verify_result() const;
    // The caller supplies the fully validated post-run inventory. Both locks
    // remain held through the durable intent, publication and journal result.
    [[nodiscard]] PublishResult publish(const PairSnapshot& snapshot);
    void reconcile_publication(ExecutionRunId run_id);
    [[nodiscard]] ExecutionRecoveryAssessment assess_recovery() const;
    // The caller must explicitly approve the assessment. Revalidation and a
    // durable audit record precede any resumed operation.
    [[nodiscard]] PublishResult resume_recovery(const ExecutionRecoveryAssessment& confirmed);
    void cancel_unstarted(ExecutionRunId run_id);
    [[nodiscard]] ExecutionCleanupAssessment assess_cleanup() const;
    // The caller must explicitly confirm this exact assessment.
    void cleanup(const ExecutionCleanupAssessment& confirmed);

private:
    [[nodiscard]] ObjectIdentity recover_creation(ExecutionRunId run_id, std::size_t operation,
        std::optional<RecoveryOperationState> expected);
    [[nodiscard]] ObjectIdentity recover_replacement(ExecutionRunId run_id, std::size_t operation,
        RecoveryOperationState expected);
    friend struct detail::ExecutionStaging;
    friend struct detail::ConflictStaging;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace synctoy
