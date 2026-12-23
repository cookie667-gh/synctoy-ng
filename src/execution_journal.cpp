#include "synctoy/execution_journal.h"

#include "execution_journal_limits.h"
#include "execution_staging.h"
#include "snapshot_binary.h"
#include "snapshot_path.h"

#include <algorithm>
#include <limits>
#include <map>
#include <type_traits>
#include <utility>

namespace synctoy
{
namespace
{

constexpr std::array<std::uint8_t, 8> magic{'S', 'T', 'N', 'G', 'E', 'X', 'E', 'C'};
constexpr std::uint32_t legacy_version = 9;
constexpr std::uint32_t version = 10;
constexpr std::array conflict_reasons{ConflictReason::replacement_unavailable, ConflictReason::foreign_identity,
    ConflictReason::modified, ConflictReason::missing, ConflictReason::inaccessible, ConflictReason::ambiguous};
constexpr std::array conflict_states{ConflictCopyState::reserved, ConflictCopyState::created,
    ConflictCopyState::stage_ready, ConflictCopyState::secured, ConflictCopyState::failed};
constexpr std::size_t max_binding_bytes = 4096;
constexpr std::size_t max_components = 256;
constexpr std::size_t max_component_bytes = 1024;

constexpr std::array backends{IdentityBackend::linux_filesystem, IdentityBackend::windows_ntfs};
constexpr std::array modes{SyncMode::synchronize, SyncMode::echo, SyncMode::contribute};
constexpr std::array sides{SyncSide::left, SyncSide::right};
constexpr std::array types{EntryType::regular_file, EntryType::directory};
constexpr std::array operations{ExecutionOperation::create_file, ExecutionOperation::replace_file,
    ExecutionOperation::create_directory, ExecutionOperation::remove_file, ExecutionOperation::remove_empty_directory};
constexpr std::array progress_tags{OperationProgress::planned, OperationProgress::begun, OperationProgress::completed};
constexpr std::array staging_tags{StagingProgress::reserved, StagingProgress::created,
    StagingProgress::ready, StagingProgress::failed, StagingProgress::collision};
constexpr std::array installation_tags{InstallationEvent::intent, InstallationEvent::collision,
    InstallationEvent::uncertain, InstallationEvent::recovery_started, InstallationEvent::recovery_retry,
    InstallationEvent::recovery_confirm, InstallationEvent::recovery_blocked, InstallationEvent::installed,
    InstallationEvent::validation_failed, InstallationEvent::recovery_validated};
constexpr std::size_t max_installation_events = 64;
constexpr std::array run_states{ExecutionRunState::active, ExecutionRunState::publishing,
    ExecutionRunState::publication_failed, ExecutionRunState::publication_uncertain,
    ExecutionRunState::committed, ExecutionRunState::cancelled};

constexpr std::array removal_states{DirectoryRemovalProgress::intent, DirectoryRemovalProgress::removed,
    DirectoryRemovalProgress::uncertain};
constexpr std::array cleanup_states{CleanupProgress::relocate_intent, CleanupProgress::delete_intent,
    CleanupProgress::removed, CleanupProgress::absent_after_intent};

[[noreturn]] void invalid(const char* message) { throw ExecutionJournalError(message); }

bool installation_complete(InstallationEvent event)
{
    return event == InstallationEvent::installed || event == InstallationEvent::recovery_validated;
}

bool nonzero(const std::array<std::uint8_t, 16>& bytes)
{
    return std::ranges::any_of(bytes, [](auto byte) { return byte != 0; });
}

void validate_identity(const ObjectIdentity& identity)
{
    if (!nonzero(identity.object) || std::ranges::find(backends, identity.backend) == backends.end())
        invalid("invalid object identity");
    if (std::ranges::any_of(std::span(identity.object).last<8>(), [](auto byte) { return byte != 0; }))
        invalid("invalid 64-bit object identity representation");
}

void require_volume(const ObjectIdentity& identity, const ObjectIdentity& root)
{
    validate_identity(identity);
    if (identity.backend != root.backend || identity.volume != root.volume)
        invalid("precondition crosses a filesystem boundary");
}

void validate_path(const RelativePath& path)
{
    try
    {
        detail::validate_snapshot_path(path);
    }
    catch (const SnapshotFormatError& error)
    {
        throw ExecutionJournalError(error.what());
    }
}

bool removing(ExecutionOperation operation)
{
    return operation == ExecutionOperation::remove_file || operation == ExecutionOperation::remove_empty_directory;
}

bool regular(ExecutionOperation operation)
{
    return operation == ExecutionOperation::create_file || operation == ExecutionOperation::replace_file
        || operation == ExecutionOperation::remove_file;
}

const ObjectIdentity& root_for(const ApprovalBinding& binding, SyncSide side)
{
    return side == SyncSide::left ? binding.left_root : binding.right_root;
}

void validate_condition(const PathPrecondition& condition, const ApprovedOperation& operation,
    const ObjectIdentity& root, bool source, bool absent, std::span<const ApprovedOperation> earlier)
{
    if (const auto* parent = std::get_if<ObjectIdentity>(&condition.parent))
    {
        require_volume(*parent, root);
        if (operation.path.size() == 1 && *parent != root)
            invalid("top-level precondition must name the bound root as parent");
    }
    else
    {
        const auto dependency = std::get<CreatedParent>(condition.parent).operation_index;
        if (source || !absent || dependency >= earlier.size())
            invalid("invalid dependency on a created parent");
        const auto& parent_operation = earlier[dependency];
        if (parent_operation.kind != ExecutionOperation::create_directory || parent_operation.target != operation.target
            || parent_operation.path.size() + 1 != operation.path.size()
            || !std::equal(parent_operation.path.begin(), parent_operation.path.end(), operation.path.begin()))
            invalid("created-parent dependency does not name the target parent");
    }

    if (std::holds_alternative<UnknownObservation>(condition.observation))
        invalid("unknown observation cannot be approved");
    if (absent)
    {
        if (!std::holds_alternative<ExpectedAbsent>(condition.observation))
            invalid("operation requires confirmed absence");
        return;
    }
    const auto* present = std::get_if<ExpectedPresent>(&condition.observation);
    const auto type = regular(operation.kind) ? EntryType::regular_file : EntryType::directory;
    if (!present || present->type != type || present->content.has_value() != (type == EntryType::regular_file))
        invalid("operation requires a matching present object and file content evidence");
    require_volume(present->identity, root);
}

void validate_binding(const ApprovalBinding& binding)
{
    if (binding.previous_snapshot_digest && !binding.previous_generation)
        invalid("first-run approval cannot bind a previous snapshot digest");
    if (binding.previous_generation && (*binding.previous_generation == 0
        || *binding.previous_generation == std::numeric_limits<std::uint64_t>::max()))
        invalid("invalid approval baseline generation");
    if (std::ranges::find(modes, binding.mode) == modes.end())
        invalid("invalid approval mode");
    validate_identity(binding.store);
    validate_identity(binding.left_root);
    validate_identity(binding.right_root);
    if (binding.store.backend != binding.left_root.backend || binding.store.backend != binding.right_root.backend
        || binding.store == binding.left_root || binding.store == binding.right_root
        || binding.left_root == binding.right_root)
        invalid("store and roots must have distinct identities on the same backend");

    for (const auto* root : {&binding.pair.left, &binding.pair.right})
        if (root->location.size() > max_binding_bytes || root->identity.size() > max_binding_bytes)
            invalid("approval pair binding exceeds the size limit");
    try
    {
        // Reuse the snapshot codec's pair binding contract without touching the store.
        (void)serialize_snapshot({binding.pair, 1, {}, {}});
    }
    catch (const SnapshotFormatError& error)
    {
        throw ExecutionJournalError(error.what());
    }
}

void validate_operations(const ApprovalBinding& binding, std::span<const ApprovedOperation> plan)
{
    if (plan.size() > detail::max_execution_operations)
        invalid("too many journal operations");
    std::map<std::pair<SyncSide, RelativePath>, std::size_t> targets;
    for (std::size_t i = 0; i < plan.size(); ++i)
    {
        const auto& operation = plan[i];
        validate_path(operation.path);
        if (std::ranges::any_of(operation.path, detail::reserved_execution_name))
            invalid("execution operation uses a reserved execution artifact name");
        if (std::ranges::find(operations, operation.kind) == operations.end()
            || std::ranges::find(sides, operation.target) == sides.end())
            invalid("invalid execution operation");
        if ((binding.mode != SyncMode::synchronize && operation.target != SyncSide::right)
            || (binding.mode == SyncMode::contribute && removing(operation.kind))
            || (!binding.previous_generation && operation.kind != ExecutionOperation::create_file
                && operation.kind != ExecutionOperation::create_directory))
            invalid("operation is forbidden for the approved mode or baseline");
        if (!targets.emplace(std::pair{operation.target, operation.path}, i).second)
            invalid("duplicate execution target");

        const auto source_side = operation.target == SyncSide::left ? SyncSide::right : SyncSide::left;
        validate_condition(operation.source, operation, root_for(binding, source_side), true, removing(operation.kind), {});
        const bool creates = operation.kind == ExecutionOperation::create_file || operation.kind == ExecutionOperation::create_directory;
        validate_condition(operation.destination, operation, root_for(binding, operation.target), false, creates, plan.first(i));
        if (!operation.destination_ancestry.empty())
        {
            if (operation.destination_ancestry.size() + 1 != operation.path.size()
                || operation.destination_ancestry.back() != operation.destination.parent)
                invalid("destination ancestry does not match the approved parent");
            for (std::size_t depth = 0; depth < operation.destination_ancestry.size(); ++depth)
            {
                const auto& ancestor = operation.destination_ancestry[depth];
                if (const auto* identity = std::get_if<ObjectIdentity>(&ancestor))
                    require_volume(*identity, root_for(binding, operation.target));
                else
                {
                    const auto dependency = std::get<CreatedParent>(ancestor).operation_index;
                    if (dependency >= i || plan[dependency].kind != ExecutionOperation::create_directory
                        || plan[dependency].target != operation.target || plan[dependency].path.size() != depth + 1
                        || !std::equal(plan[dependency].path.begin(), plan[dependency].path.end(), operation.path.begin()))
                        invalid("invalid destination ancestor creation dependency");
                }
            }
        }
        if (operation.kind == ExecutionOperation::replace_file
            && std::get<ExpectedPresent>(operation.source.observation).identity
                == std::get<ExpectedPresent>(operation.destination.observation).identity)
            invalid("replacement source and destination name the same object");
    }

    for (std::size_t i = 0; i < plan.size(); ++i)
    {
        const auto& operation = plan[i];
        auto parent = operation.path;
        while (parent.size() > 1)
        {
            parent.pop_back();
            const auto found = targets.find({operation.target, parent});
            if (found == targets.end())
                continue;
            const auto ancestor = plan[found->second].kind;
            if (ancestor == ExecutionOperation::create_directory
                && std::holds_alternative<CreatedParent>(operation.destination.parent))
                continue;
            if (ancestor == ExecutionOperation::remove_empty_directory && removing(operation.kind) && i < found->second)
                continue;
            invalid("operation conflicts with a planned change to its ancestor");
        }
    }
}

void validate_recovery(const ApprovedOperation& operation, const ObjectIdentity& root, const RecoveryInfo& recovery)
{
    const bool copy = operation.kind == ExecutionOperation::create_file || operation.kind == ExecutionOperation::replace_file;
    const bool saves_file = operation.kind == ExecutionOperation::replace_file || operation.kind == ExecutionOperation::remove_file;
    if ((operation.kind != ExecutionOperation::create_directory && recovery.staged.has_value() != copy)
        || recovery.backup.has_value() != saves_file)
        invalid("recovery information does not match the operation");
    for (const auto* artifact : {&recovery.staged, &recovery.backup})
    {
        if (*artifact)
        {
            validate_path((*artifact)->path);
            require_volume((*artifact)->identity, root);
        }
    }
    if (recovery.staged && recovery.backup
        && (recovery.staged->path == recovery.backup->path || recovery.staged->identity == recovery.backup->identity))
        invalid("staging and backup must be distinct");
    if (recovery.staged && operation.kind == ExecutionOperation::replace_file
        && recovery.staged->identity == std::get<ExpectedPresent>(operation.destination.observation).identity)
        invalid("staging must name a new object");
    if (recovery.staged && recovery.staged->identity == std::get<ExpectedPresent>(operation.source.observation).identity)
        invalid("staging cannot name the source object");
    if (operation.kind == ExecutionOperation::remove_file
        && recovery.backup->identity != std::get<ExpectedPresent>(operation.destination.observation).identity)
        invalid("quarantine identity does not match the approved file");
}

class Writer
{
public:
    void bytes(std::span<const std::uint8_t> data)
    {
        if (data.size() > detail::max_execution_journal_bytes - bytes_.size())
            invalid("execution journal exceeds the size limit");
        bytes_.insert(bytes_.end(), data.begin(), data.end());
    }

    template<class Integer>
    void number(Integer value)
    {
        static_assert(std::is_unsigned_v<Integer>);
        static_assert(sizeof(Integer) <= sizeof(std::uint64_t));
        auto remaining = static_cast<std::uint64_t>(value);
        std::array<std::uint8_t, sizeof(Integer)> encoded{};
        for (auto& byte : encoded)
        {
            byte = static_cast<std::uint8_t>(remaining);
            remaining >>= 8;
        }
        bytes(encoded);
    }

    void text(std::u8string_view value)
    {
        number(static_cast<std::uint32_t>(value.size()));
        bytes({reinterpret_cast<const std::uint8_t*>(value.data()), value.size()});
    }

    std::vector<std::uint8_t> finish()
    {
        number(detail::crc32c(bytes_));
        return std::move(bytes_);
    }

private:
    std::vector<std::uint8_t> bytes_;
};

class Reader
{
public:
    explicit Reader(std::span<const std::uint8_t> bytes) : remaining_(bytes) {}

    std::span<const std::uint8_t> take(std::size_t size)
    {
        if (size > remaining_.size())
            invalid("truncated execution journal");
        const auto result = remaining_.first(size);
        remaining_ = remaining_.subspan(size);
        return result;
    }

    template<class Integer>
    Integer number()
    {
        static_assert(std::is_unsigned_v<Integer>);
        const auto bytes = take(sizeof(Integer));
        std::uint64_t value = 0;
        for (auto it = bytes.rbegin(); it != bytes.rend(); ++it)
            value = (value << 8) | *it;
        return static_cast<Integer>(value);
    }

    template<std::size_t N>
    std::array<std::uint8_t, N> array()
    {
        std::array<std::uint8_t, N> result;
        std::ranges::copy(take(N), result.begin());
        return result;
    }

    std::u8string text(std::size_t max_size)
    {
        const auto size = number<std::uint32_t>();
        if (size > max_size)
            invalid("execution journal string exceeds the size limit");
        const auto value = take(size);
        return {value.begin(), value.end()};
    }

    bool flag()
    {
        const auto value = number<std::uint8_t>();
        if (value > 1)
            invalid("invalid execution journal flag");
        return value != 0;
    }

    bool empty() const { return remaining_.empty(); }

private:
    std::span<const std::uint8_t> remaining_;
};

template<class Enum, std::size_t N>
void tag(Writer& out, Enum value, const std::array<Enum, N>& table)
{
    const auto found = std::ranges::find(table, value);
    if (found == table.end())
        invalid("unsupported execution journal tag");
    out.number(static_cast<std::uint8_t>(found - table.begin()));
}

template<class Enum, std::size_t N>
Enum tag(Reader& in, const std::array<Enum, N>& table)
{
    const auto index = in.number<std::uint8_t>();
    if (index >= table.size())
        invalid("invalid execution journal tag");
    return table[index];
}

void write_identity(Writer& out, const ObjectIdentity& id)
{
    tag(out, id.backend, backends);
    out.number(id.volume);
    out.bytes(id.object);
}

ObjectIdentity read_identity(Reader& in)
{
    return {tag(in, backends), in.number<std::uint64_t>(), in.array<16>()};
}

void write_path(Writer& out, const RelativePath& path)
{
    out.number(static_cast<std::uint16_t>(path.size()));
    for (const auto& part : path)
        out.text(part);
}

RelativePath read_path(Reader& in)
{
    const auto count = in.number<std::uint16_t>();
    if (count == 0 || count > max_components)
        invalid("invalid execution journal component count");
    RelativePath result;
    result.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i)
        result.push_back(in.text(max_component_bytes));
    return result;
}

void write_parent(Writer& out, const ApprovedParent& parent)
{
    const auto* created = std::get_if<CreatedParent>(&parent);
    out.number<std::uint8_t>(created != nullptr);
    if (created)
        out.number(created->operation_index);
    else
        write_identity(out, std::get<ObjectIdentity>(parent));
}

ApprovedParent read_parent(Reader& in)
{
    if (in.flag())
        return CreatedParent{in.number<std::uint32_t>()};
    return read_identity(in);
}

void write_condition(Writer& out, const PathPrecondition& condition)
{
    write_parent(out, condition.parent);
    const auto* present = std::get_if<ExpectedPresent>(&condition.observation);
    out.number<std::uint8_t>(present != nullptr);
    if (!present)
        return;
    write_identity(out, present->identity);
    tag(out, present->type, types);
    if (present->content)
    {
        out.number(present->content->size);
        out.bytes(present->content->sha256);
    }
}

PathPrecondition read_condition(Reader& in)
{
    PathPrecondition condition;
    condition.parent = read_parent(in);
    if (in.flag())
    {
        ExpectedPresent present{read_identity(in), tag(in, types), {}};
        if (present.type == EntryType::regular_file)
            present.content = ExpectedFileContent{in.number<std::uint64_t>(), in.array<32>()};
        condition.observation = std::move(present);
    }
    else
        condition.observation = ExpectedAbsent{};
    return condition;
}

void write_artifact(Writer& out, const std::optional<RecoveryArtifact>& artifact)
{
    out.number<std::uint8_t>(artifact.has_value());
    if (artifact)
    {
        write_path(out, artifact->path);
        write_identity(out, artifact->identity);
    }
}

std::optional<RecoveryArtifact> read_artifact(Reader& in)
{
    if (!in.flag())
        return std::nullopt;
    return RecoveryArtifact{read_path(in), read_identity(in)};
}

} // namespace

ExecutionGenerationConflict::ExecutionGenerationConflict(std::optional<std::uint64_t> actual)
    : ExecutionJournalError("published generation differs from the execution approval"), actual_(actual) {}

ExecutionApproval::ExecutionApproval(ApprovalBinding binding, std::vector<ApprovedOperation> operations)
    : ExecutionApproval(std::move(binding), std::move(operations), JournalRead{})
{
    require_mode_policy();
}

ExecutionApproval::ExecutionApproval(ApprovalBinding binding, std::vector<ApprovedOperation> operations, JournalRead)
{
    validate_binding(binding);
    validate_operations(binding, operations);
    data_ = std::make_shared<const Data>(Data{std::move(binding), std::move(operations)});
}

void ExecutionApproval::require_mode_policy() const
{
    if (binding().mode == SyncMode::contribute && std::ranges::any_of(operations(), [](const auto& operation)
        { return operation.kind != ExecutionOperation::create_file && operation.kind != ExecutionOperation::create_directory; }))
        invalid("Contribute protects existing right-hand objects from replacement and removal");
}

ExecutionJournal::ExecutionJournal(ExecutionRunId run_id, ExecutionApproval approval,
    std::optional<ExecutionDigest> expected_inventory)
    : run_id_(run_id), approval_(std::move(approval)), progress_(approval_.operations().size()),
      expected_inventory_(expected_inventory)
{
    if (!nonzero(run_id_))
        invalid("execution run ID must be nonzero");
    if (expected_inventory_.has_value() != approval_.binding().approved_inventory.has_value())
        invalid("initial and final inventory evidence must be recorded together");
}

void ExecutionJournal::reserve_staging(std::size_t operation, RelativePath path, ObjectIdentity parent,
    std::optional<ExecutionDigest> target_namespace, bool backup)
{
    if (conflict_)
        invalid("a conflict-only action cannot stage in a sync root");
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || operation != next_
        || progress_[operation].progress != OperationProgress::planned)
        invalid("staging cannot be reserved for this operation");

    auto& progress = progress_[operation];
    auto& slot = backup ? progress.backup : progress.staging;
    const auto& approved = approval_.operations()[operation];
    const auto prefix = backup ? u8".synctoy-backup-" : u8".synctoy-stage-";
    validate_path(path);
    if (slot || !installs_object(approved.kind) || path.size() != approved.path.size()
        || !std::equal(path.begin(), path.end() - 1, approved.path.begin()) || path.back() == approved.path.back()
        || !path.back().starts_with(prefix)
        || (backup && (approved.kind != ExecutionOperation::replace_file || !progress.staging
            || progress.staging->progress != StagingProgress::ready
            || !target_namespace || target_namespace != progress.staging->target_namespace)))
        invalid("invalid artifact reservation for the approved destination");
    const auto* existing = std::get_if<ObjectIdentity>(&approved.destination.parent);
    const auto expected = existing ? std::optional{*existing}
        : progress_[std::get<CreatedParent>(approved.destination.parent).operation_index].result;
    if (expected != parent)
        invalid("staging parent does not match the approval");
    for (const auto& entry : progress_)
        for (const auto* record : {&entry.staging, &entry.backup})
            if (*record && (*record)->parent == parent && (*record)->path == path)
                invalid("artifact name is already reserved");
    slot = StagingRecord{std::move(path), parent, StagingProgress::reserved, {}, target_namespace};
}

void ExecutionJournal::record_staging_object(std::size_t operation, ObjectIdentity object, bool backup)
{
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || operation != next_)
        invalid("created staging object has no reservation");
    auto& progress = progress_[operation];
    auto& slot = backup ? progress.backup : progress.staging;
    if (!slot || slot->progress != StagingProgress::reserved)
        invalid("created staging object has no reservation");
    require_volume(object, slot->parent);
    const auto& approved = approval_.operations()[operation];
    const auto* destination = std::get_if<ExpectedPresent>(&approved.destination.observation);
    if (object == std::get<ExpectedPresent>(approved.source.observation).identity
        || (destination && object == destination->identity)
        || (backup && progress.staging->object == object))
        invalid("artifact aliases another approved object");
    slot->object = object;
    slot->progress = StagingProgress::created;
}

void ExecutionJournal::finish_staging(std::size_t operation, bool ready, bool collision, bool backup)
{
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || operation != next_)
        invalid("staging has no reservation");
    auto& slot = backup ? progress_[operation].backup : progress_[operation].staging;
    if (!slot || (ready && collision)
        || (slot->progress != StagingProgress::created && (ready || slot->progress != StagingProgress::reserved)))
        invalid("invalid staging completion");
    slot->progress = ready ? StagingProgress::ready
        : (collision ? StagingProgress::collision : StagingProgress::failed);
}

void ExecutionJournal::begin(std::size_t operation, RecoveryInfo recovery)
{
    if (conflict_)
        invalid("a conflict-only action cannot install a file");
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || operation != next_
        || progress_[operation].progress != OperationProgress::planned)
        invalid("operation cannot begin out of order or more than once");
    const auto& approved = approval_.operations()[operation];
    validate_recovery(approved, root_for(approval_.binding(), approved.target), recovery);
    const auto& stage = progress_[operation].staging;
    if (stage && (stage->progress != StagingProgress::ready || !recovery.staged
        || recovery.staged->path != stage->path || recovery.staged->identity != stage->object))
        invalid("operation requires the recorded ready staging object");
    if (approved.kind == ExecutionOperation::create_directory && recovery.staged && !stage)
        invalid("directory creation must use its recorded stage");
    const auto& backup = progress_[operation].backup;
    if (backup && (backup->progress != StagingProgress::ready || !recovery.backup
        || recovery.backup->path != backup->path || recovery.backup->identity != backup->object))
        invalid("operation requires the recorded ready backup");
    // Each artifact must retain its meaning across the whole run.
    if (recovery.staged || recovery.backup)
    {
        for (std::size_t i = 0; i < operation; ++i)
        {
            if (approval_.operations()[i].target != approved.target)
                continue;
            const auto& previous = *progress_[i].recovery;
            for (const auto* current : {&recovery.staged, &recovery.backup})
                for (const auto* old : {&previous.staged, &previous.backup})
                    if (*current && *old && (*current)->path == (*old)->path)
                        invalid("recovery artifact path is reused");
        }
    }
    progress_[operation].progress = OperationProgress::begun;
    progress_[operation].recovery = std::move(recovery);
}

void ExecutionJournal::complete(std::size_t operation, std::optional<ObjectIdentity> result)
{
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || operation != next_
        || progress_[operation].progress != OperationProgress::begun)
        invalid("only the begun operation can be completed");
    const auto& approved = approval_.operations()[operation];
    if (progress_[operation].installation
        && !installation_complete(progress_[operation].installation->events.back()))
        invalid("installation must be confirmed before completing its operation");
    if (progress_[operation].removal && progress_[operation].removal->progress != DirectoryRemovalProgress::removed)
        invalid("directory removal cannot complete without a verified removal receipt");
    if (result.has_value() == removing(approved.kind))
        invalid("completed operation has the wrong presence result");
    if (result)
    {
        require_volume(*result, root_for(approval_.binding(), approved.target));
        const auto& staged = progress_[operation].recovery->staged;
        if (staged && *result != staged->identity)
            invalid("installed object differs from the staged object");
    }
    progress_[operation].result = result;
    progress_[operation].progress = OperationProgress::completed;
    ++next_;
}

void ExecutionJournal::start_directory_removal(std::size_t operation, ObjectIdentity object,
    ExecutionDigest target_namespace)
{
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || operation != next_
        || progress_[operation].progress != OperationProgress::begun || progress_[operation].removal)
        invalid("directory removal requires a begun operation without an existing removal intent");
    const auto& approved = approval_.operations()[operation];
    if (approved.kind != ExecutionOperation::remove_empty_directory
        || std::get<ExpectedPresent>(approved.destination.observation).identity != object
        || object.backend != IdentityBackend::windows_ntfs
        || approved.destination_ancestry.size() + 1 != approved.path.size())
        invalid("directory removal intent does not match an approved NTFS directory and ancestor chain");
    progress_[operation].removal = DirectoryRemovalRecord{object, target_namespace, DirectoryRemovalProgress::intent};
}

void ExecutionJournal::record_directory_removal(std::size_t operation, DirectoryRemovalProgress progress)
{
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || operation != next_
        || progress_[operation].progress != OperationProgress::begun || !progress_[operation].removal
        || progress_[operation].removal->progress != DirectoryRemovalProgress::intent
        || (progress != DirectoryRemovalProgress::removed && progress != DirectoryRemovalProgress::uncertain))
        invalid("invalid directory removal transition");
    progress_[operation].removal->progress = progress;
}

void ExecutionJournal::start_installation(std::size_t operation, ExecutionDigest target_namespace)
{
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || operation != next_
        || progress_[operation].progress != OperationProgress::begun || progress_[operation].installation
        || !progress_[operation].staging || progress_[operation].staging->progress != StagingProgress::ready
        || !installs_object(approval_.operations()[operation].kind))
        invalid("installation requires a begun operation with verified staging");
    const auto& backup = progress_[operation].backup;
    if (approval_.operations()[operation].kind == ExecutionOperation::replace_file
        && (!backup || backup->progress != StagingProgress::ready || backup->target_namespace != target_namespace))
        invalid("replacement requires a verified backup in the approved namespace");
    const auto& staged_namespace = progress_[operation].staging->target_namespace;
    if (staged_namespace && *staged_namespace != target_namespace)
        invalid("installation namespace differs from the original staging reservation");
    progress_[operation].installation = InstallationRecord{target_namespace, {InstallationEvent::intent}};
}

void ExecutionJournal::record_installation(std::size_t operation, InstallationEvent event)
{
    using Event = InstallationEvent;
    if (state_ != ExecutionRunState::active || operation >= progress_.size() || !progress_[operation].installation
        || ((operation != next_ || progress_[operation].progress != OperationProgress::begun)
            && (event != Event::recovery_validated || progress_[operation].progress != OperationProgress::completed
                || !operations_completed())))
        invalid("no unfinished installation to record");
    auto& events = progress_[operation].installation->events;
    const auto previous = events.back();
    const bool attempting = previous == Event::intent || previous == Event::recovery_retry;
    const bool recovering = previous == Event::recovery_started;
    bool allowed = false;
    switch (event)
    {
    case Event::intent: break;
    case Event::recovery_started: allowed = !installation_complete(previous); break;
    case Event::recovery_retry:
    case Event::recovery_confirm: allowed = recovering; break;
    case Event::recovery_blocked: allowed = recovering || previous == Event::recovery_confirm; break;
    case Event::collision: allowed = attempting || recovering; break;
    case Event::uncertain: allowed = attempting; break;
    case Event::validation_failed: allowed = attempting; break;
    case Event::installed: allowed = attempting || previous == Event::recovery_confirm; break;
    case Event::recovery_validated: allowed = installation_complete(previous); break;
    }
    if (!allowed || events.size() == max_installation_events)
        invalid("invalid or excessive installation journal transitions");
    events.push_back(event);
}

bool ExecutionJournal::terminal() const noexcept
{
    return state_ == ExecutionRunState::committed || state_ == ExecutionRunState::cancelled;
}

void ExecutionJournal::prepare_publication(ExecutionDigest digest)
{
    if (state_ != ExecutionRunState::active || !operations_completed())
        invalid("publication requires all approved operations to be completed");
    digest_ = digest;
    state_ = ExecutionRunState::publishing;
}

void ExecutionJournal::record_publication_failure(bool uncertain)
{
    if (state_ != ExecutionRunState::publishing)
        invalid("publication failure requires a durable publication intent");
    state_ = uncertain ? ExecutionRunState::publication_uncertain : ExecutionRunState::publication_failed;
}

void ExecutionJournal::commit_publication()
{
    if (state_ != ExecutionRunState::publishing && state_ != ExecutionRunState::publication_uncertain)
        invalid("publication cannot be committed in this state");
    state_ = ExecutionRunState::committed;
}

void ExecutionJournal::cancel_unstarted()
{
    if (conflict_)
        invalid("a conflict copy requires manual resolution");
    const auto* stage = !progress_.empty() && progress_.front().staging ? &*progress_.front().staging : nullptr;
    if (state_ != ExecutionRunState::active || recovery_attempts_ || next_ != 0
        || (!progress_.empty() && (progress_.front().progress != OperationProgress::planned
            || (stage && (stage->progress != StagingProgress::collision || stage->object)))))
        invalid("only an unstarted execution can be cancelled");
    state_ = ExecutionRunState::cancelled;
}

void ExecutionJournal::record_recovery_attempt()
{
    if (terminal() || state_ == ExecutionRunState::publication_failed
        || recovery_attempts_ == std::numeric_limits<std::uint32_t>::max())
        invalid("the journal cannot record another recovery attempt");
    ++recovery_attempts_;
}

std::vector<CleanupTarget> ExecutionJournal::cleanup_targets() const
{
    std::vector<CleanupTarget> targets;
    if (state_ != ExecutionRunState::committed || !operations_completed()
        || !digest_ || !expected_inventory_)
        invalid("cleanup requires a committed execution and complete verification evidence");
    const auto plan = approval_.operations();
    for (std::size_t i = 0; i < plan.size(); ++i)
    {
        if (plan[i].kind != ExecutionOperation::replace_file)
            continue;
        const auto& item = progress_[i];
        if (!item.result || !item.installation || !item.backup || !item.backup->object
            || !item.staging || !item.staging->object || item.backup->progress != StagingProgress::ready
            || item.staging->progress != StagingProgress::ready || item.result != item.staging->object)
            invalid("committed replacement lacks evidence linking its retained files to the execution");
        targets.push_back({i, false});
        if (item.backup->parent.backend == IdentityBackend::linux_filesystem)
            targets.push_back({i, true});
    }
    return targets;
}

void ExecutionJournal::record_cleanup(std::size_t target, CleanupProgress progress)
{
    const auto targets = cleanup_targets();
    if (target >= targets.size() || target > cleanup_.size())
        invalid("invalid cleanup target");
    const bool linux_target = progress_[targets[target].operation].backup->parent.backend == IdentityBackend::linux_filesystem;
    if (target == cleanup_.size())
    {
        if ((!cleanup_.empty() && cleanup_.back() != CleanupProgress::removed
            && cleanup_.back() != CleanupProgress::absent_after_intent)
            || progress != (linux_target ? CleanupProgress::relocate_intent : CleanupProgress::delete_intent))
            invalid("cleanup must persist an intent in artifact order");
        cleanup_.push_back(progress);
        return;
    }
    if (target + 1 != cleanup_.size()
        || !((cleanup_[target] == CleanupProgress::relocate_intent && progress == CleanupProgress::delete_intent)
            || (cleanup_[target] == CleanupProgress::delete_intent
                && (progress == CleanupProgress::removed || progress == CleanupProgress::absent_after_intent))))
        invalid("invalid cleanup transition");
    cleanup_[target] = progress;
}

std::u8string detail::ConflictStaging::name(const ExecutionRunId& run)
{
    constexpr std::u8string_view hex = u8"0123456789abcdef";
    std::u8string result = u8".synctoy-conflict-";
    for (const auto byte : run)
    {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0x0f]);
    }
    return result;
}

std::string_view conflict_reason_name(ConflictReason reason)
{
    switch (reason)
    {
    case ConflictReason::replacement_unavailable: return "identity-bound replacement unavailable";
    case ConflictReason::foreign_identity: return "foreign target identity";
    case ConflictReason::modified: return "approved target content changed";
    case ConflictReason::missing: return "approved target is missing";
    case ConflictReason::inaccessible: return "target is locked or unreadable";
    case ConflictReason::ambiguous: return "ambiguous target identity or path";
    }
    invalid("invalid conflict reason");
}

void ExecutionJournal::validate_conflict(const ConflictCopy& record) const
{
    if (state_ != ExecutionRunState::active || progress_.size() != 1 || next_ != 0
        || progress_.front() != JournalOperation{} || expected_inventory_
        || approval_.operations().front().kind != ExecutionOperation::replace_file
        || !approval_.binding().previous_snapshot_digest
        || approval_.binding().store.backend != IdentityBackend::windows_ntfs)
        invalid("conflict preservation requires an NTFS conflict-only run");
    validate_identity(record.parent);
    validate_path({record.name});
    if (record.parent.backend != IdentityBackend::windows_ntfs
        || record.name != detail::ConflictStaging::name(run_id_))
        invalid("invalid conflict copy location");
    const auto& operation = approval_.operations().front();
    const auto& original = std::get<ExpectedPresent>(operation.destination.observation).identity;
    const auto& source = std::get<ExpectedPresent>(operation.source.observation).identity;
    if (record.observed)
        require_volume(*record.observed, original);
    if ((record.target_error && *record.target_error == 0) || (record.copy_error && *record.copy_error == 0)
        || std::ranges::find(conflict_states, record.state) == conflict_states.end())
        invalid("invalid conflict status or platform error");
    if ((record.reason == ConflictReason::foreign_identity && (!record.observed || record.observed == original))
        || (record.reason == ConflictReason::missing && record.observed)
        || ((record.reason == ConflictReason::modified || record.reason == ConflictReason::replacement_unavailable)
            && record.observed != original))
        invalid("invalid observed conflict identity");
    (void)conflict_reason_name(record.reason);
    if (record.object)
    {
        require_volume(*record.object, record.parent);
        if (record.object == source || record.object == original || record.object == record.observed)
            invalid("conflict copy aliases an approved or observed file");
    }
    const bool ready = record.state == ConflictCopyState::stage_ready || record.state == ConflictCopyState::secured;
    if ((record.state == ConflictCopyState::reserved && record.object)
        || ((record.state == ConflictCopyState::created || ready) && !record.object)
        || (record.copy_error && record.state != ConflictCopyState::failed)
        || (record.recovered && record.state != ConflictCopyState::secured))
        invalid("invalid conflict copy state");
}

void ExecutionJournal::record_conflict(ConflictCopy next)
{
    validate_conflict(next);
    if (!conflict_)
    {
        if (next.state != ConflictCopyState::reserved)
            invalid("conflict copy requires an initial reservation");
    }
    else
    {
        auto expected = *conflict_;
        const auto previous = expected.state;
        expected.state = next.state;
        expected.copy_error = next.copy_error;
        expected.recovered = next.recovered;
        if (next.state == ConflictCopyState::created)
            expected.object = next.object;
        const bool transition =
            (previous == ConflictCopyState::reserved
                && (next.state == ConflictCopyState::created || next.state == ConflictCopyState::failed))
            || (previous == ConflictCopyState::created
                && (next.state == ConflictCopyState::stage_ready || next.state == ConflictCopyState::failed))
            || (previous == ConflictCopyState::stage_ready && next.state == ConflictCopyState::secured);
        if (!transition || expected != next)
            invalid("invalid conflict copy transition");
    }
    conflict_ = std::move(next);
}

std::vector<std::uint8_t> serialize_execution_journal(const ExecutionJournal& journal)
{
    Writer out;
    out.bytes(magic);
    out.number(journal.conflict() ? version : legacy_version);
    out.bytes(journal.run_id());
    const auto& binding = journal.approval().binding();
    out.bytes(binding.pair.id);
    tag(out, binding.mode, modes);
    write_identity(out, binding.store);
    write_identity(out, binding.left_root);
    write_identity(out, binding.right_root);
    out.number(binding.previous_generation.value_or(0));
    for (const auto* root : {&binding.pair.left, &binding.pair.right})
    {
        out.text(root->location);
        out.text(root->identity);
    }
    out.number<std::uint8_t>(binding.approved_inventory.has_value());
    if (binding.approved_inventory)
        out.bytes(*binding.approved_inventory);
    out.number<std::uint8_t>(journal.expected_inventory().has_value());
    if (journal.expected_inventory())
        out.bytes(*journal.expected_inventory());
    const auto plan = journal.approval().operations();
    if (plan.size() != journal.progress().size())
        invalid("execution journal no longer has a complete operation table");
    out.number<std::uint8_t>(binding.previous_snapshot_digest.has_value());
    if (binding.previous_snapshot_digest)
        out.bytes(*binding.previous_snapshot_digest);
    out.number(static_cast<std::uint32_t>(plan.size()));
    for (const auto& operation : plan)
    {
        tag(out, operation.kind, operations);
        tag(out, operation.target, sides);
        write_path(out, operation.path);
        write_condition(out, operation.source);
        write_condition(out, operation.destination);
        out.number(static_cast<std::uint16_t>(operation.destination_ancestry.size()));
        for (const auto& parent : operation.destination_ancestry)
            write_parent(out, parent);
    }
    for (std::size_t index = 0; index < plan.size(); ++index)
    {
        const auto& operation = journal.progress()[index];
        const auto write_stage = [&](const std::optional<StagingRecord>& artifact)
        {
            out.number<std::uint8_t>(artifact.has_value());
            if (artifact)
            {
                const auto& stage = *artifact;
                write_path(out, stage.path);
                write_identity(out, stage.parent);
                tag(out, stage.progress, staging_tags);
                out.number<std::uint8_t>(stage.object.has_value());
                if (stage.object)
                    write_identity(out, *stage.object);
                out.number<std::uint8_t>(stage.target_namespace.has_value());
                if (stage.target_namespace)
                    out.bytes(*stage.target_namespace);
            }
        };
        write_stage(operation.staging);
        write_stage(operation.backup);
        tag(out, operation.progress, progress_tags);
        if (operation.recovery)
        {
            write_artifact(out, operation.recovery->staged);
            write_artifact(out, operation.recovery->backup);
        }
        out.number<std::uint8_t>(operation.installation.has_value());
        if (operation.installation)
        {
            const auto& installation = *operation.installation;
            if ((operation.progress == OperationProgress::completed)
                != installation_complete(installation.events.back()))
                invalid("installation and operation completion disagree");
            out.bytes(installation.target_namespace);
            out.number(static_cast<std::uint8_t>(installation.events.size()));
            for (const auto event : installation.events)
                tag(out, event, installation_tags);
        }
        if (plan[index].kind == ExecutionOperation::remove_empty_directory
            && operation.progress != OperationProgress::planned && !operation.removal)
            invalid("directory removal lacks a dedicated journal record");
        out.number<std::uint8_t>(operation.removal.has_value());
        if (operation.removal)
        {
            if ((operation.progress == OperationProgress::completed)
                != (operation.removal->progress == DirectoryRemovalProgress::removed))
                invalid("directory removal and operation completion disagree");
            write_identity(out, operation.removal->object);
            out.bytes(operation.removal->target_namespace);
            tag(out, operation.removal->progress, removal_states);
        }
        if (operation.progress == OperationProgress::completed)
        {
            out.number<std::uint8_t>(operation.result.has_value());
            if (operation.result)
                write_identity(out, *operation.result);
        }
    }
    tag(out, journal.state(), run_states);
    if (journal.publication_digest())
        out.bytes(*journal.publication_digest());
    out.number(journal.recovery_attempts());
    out.number(static_cast<std::uint32_t>(journal.cleanup_progress().size()));
    for (const auto progress : journal.cleanup_progress())
        tag(out, progress, cleanup_states);
    if (const auto& saved = journal.conflict())
    {
        write_identity(out, saved->parent);
        write_path(out, {saved->name});
        tag(out, saved->reason, conflict_reasons);
        tag(out, saved->state, conflict_states);
        for (const auto* identity : {&saved->observed, &saved->object})
        {
            out.number<std::uint8_t>(identity->has_value());
            if (*identity)
                write_identity(out, **identity);
        }
        out.number(saved->target_error.value_or(0));
        out.number(saved->copy_error.value_or(0));
        out.number<std::uint8_t>(saved->recovered);
    }
    return out.finish();
}

ExecutionJournal deserialize_execution_journal(std::span<const std::uint8_t> bytes)
{
    if (bytes.size() > detail::max_execution_journal_bytes || bytes.size() < magic.size() + 8)
        invalid("invalid execution journal size");
    const auto payload = bytes.first(bytes.size() - 4);
    Reader trailer(bytes.last<4>());
    if (trailer.number<std::uint32_t>() != detail::crc32c(payload))
        invalid("execution journal CRC32C mismatch");

    Reader in(payload);
    if (in.array<8>() != magic)
        invalid("unsupported execution journal format");
    const auto stored_version = in.number<std::uint32_t>();
    if (stored_version < 1 || stored_version > version)
        invalid("unsupported execution journal format");
    const auto run_id = in.array<16>();
    ApprovalBinding binding;
    binding.pair.id = in.array<16>();
    binding.mode = tag(in, modes);
    binding.store = read_identity(in);
    binding.left_root = read_identity(in);
    binding.right_root = read_identity(in);
    if (const auto generation = in.number<std::uint64_t>())
        binding.previous_generation = generation;
    for (auto* root : {&binding.pair.left, &binding.pair.right})
    {
        root->location = in.text(max_binding_bytes);
        root->identity = in.text(max_binding_bytes);
    }
    std::optional<ExecutionDigest> expected_inventory;
    if (stored_version >= 3)
    {
        if (in.flag())
            binding.approved_inventory = in.array<32>();
        if (in.flag())
            expected_inventory = in.array<32>();
    }
    if (stored_version >= 5 && in.flag())
        binding.previous_snapshot_digest = in.array<32>();
    const auto count = in.number<std::uint32_t>();
    if (count > detail::max_execution_operations)
        invalid("too many journal operations");

    std::vector<ApprovedOperation> plan;
    plan.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        ApprovedOperation operation{tag(in, operations), tag(in, sides), read_path(in), read_condition(in), read_condition(in)};
        if (stored_version >= 8)
        {
            const auto ancestors = in.number<std::uint16_t>();
            if (ancestors != 0 && ancestors + 1u != operation.path.size())
                invalid("invalid destination ancestry length");
            operation.destination_ancestry.reserve(ancestors);
            for (std::uint16_t depth = 0; depth < ancestors; ++depth)
                operation.destination_ancestry.push_back(read_parent(in));
        }
        plan.push_back(std::move(operation));
    }

    ExecutionJournal journal(run_id, ExecutionApproval(std::move(binding), std::move(plan),
        ExecutionApproval::JournalRead{}), expected_inventory);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        const auto read_stage = [&](bool backup)
        {
            if (in.flag())
            {
                if (stored_version < 8 && journal.approval().operations()[i].kind == ExecutionOperation::create_directory)
                    invalid("legacy directory operations cannot have staged objects");
                auto path = read_path(in);
                const auto parent = read_identity(in);
                const auto stage = tag(in, staging_tags);
                const auto object = in.flag() ? std::optional{read_identity(in)} : std::nullopt;
                const auto target_namespace = stored_version >= 4 && in.flag()
                    ? std::optional{in.array<32>()} : std::nullopt;
                journal.reserve_staging(i, std::move(path), parent, target_namespace, backup);
                if (object)
                    journal.record_staging_object(i, *object, backup);
                if (stage == StagingProgress::collision && stored_version < 4)
                    invalid("unsupported legacy staging state");
                if (stage == StagingProgress::ready || stage == StagingProgress::failed || stage == StagingProgress::collision)
                    journal.finish_staging(i, stage == StagingProgress::ready, stage == StagingProgress::collision, backup);
                if ((backup ? journal.progress()[i].backup : journal.progress()[i].staging)->progress != stage)
                    invalid("inconsistent staging journal state");
            }
        };
        if (stored_version >= 3)
            read_stage(false);
        if (stored_version >= 6)
            read_stage(true);
        const auto progress = tag(in, progress_tags);
        if (progress != OperationProgress::planned)
            journal.begin(i, {read_artifact(in), read_artifact(in)});
        if (stored_version >= 4 && in.flag())
        {
            const auto target_namespace = in.array<32>();
            const auto count_events = in.number<std::uint8_t>();
            if (count_events == 0 || count_events > max_installation_events || tag(in, installation_tags) != InstallationEvent::intent)
                invalid("invalid installation event list");
            journal.start_installation(i, target_namespace);
            for (std::size_t event = 1; event < count_events; ++event)
                journal.record_installation(i, tag(in, installation_tags));
            if ((progress == OperationProgress::completed)
                != installation_complete(journal.progress()[i].installation->events.back()))
                invalid("installation and operation completion disagree");
        }
        if (stored_version >= 9 && in.flag())
        {
            const auto object = read_identity(in);
            const auto target_namespace = in.array<32>();
            const auto removal = tag(in, removal_states);
            journal.start_directory_removal(i, object, target_namespace);
            if ((progress == OperationProgress::completed) != (removal == DirectoryRemovalProgress::removed))
                invalid("directory removal and operation completion disagree");
            if (removal != DirectoryRemovalProgress::intent)
                journal.record_directory_removal(i, removal);
        }
        if (stored_version >= 9 && progress != OperationProgress::planned
            && journal.approval().operations()[i].kind == ExecutionOperation::remove_empty_directory
            && !journal.progress()[i].removal)
            invalid("directory removal lacks a dedicated journal record");
        if (progress == OperationProgress::completed)
        {
            const auto result = in.flag() ? std::optional{read_identity(in)} : std::nullopt;
            journal.complete(i, result);
        }
    }
    if (!journal.operations_completed()
        && std::ranges::any_of(journal.progress(), [](const auto& operation)
        {
            return operation.installation
                && operation.installation->events.back() == InstallationEvent::recovery_validated;
        }))
        invalid("whole-plan recovery was recorded before all operations completed");

    if (stored_version >= 2)
    {
        const auto state = tag(in, run_states);
        switch (state)
        {
        case ExecutionRunState::active:
            break;
        case ExecutionRunState::cancelled:
            journal.cancel_unstarted();
            break;
        case ExecutionRunState::publishing:
        case ExecutionRunState::publication_failed:
        case ExecutionRunState::publication_uncertain:
        case ExecutionRunState::committed:
            journal.prepare_publication(in.array<32>());
            if (state == ExecutionRunState::committed)
                journal.commit_publication();
            else if (state != ExecutionRunState::publishing)
                journal.record_publication_failure(state == ExecutionRunState::publication_uncertain);
            break;
        }
    }
    if (stored_version >= 5)
    {
        journal.recovery_attempts_ = in.number<std::uint32_t>();
        if (journal.state() == ExecutionRunState::cancelled && journal.recovery_attempts())
            invalid("a cancelled run cannot have a recovery receipt");
    }
    if (stored_version >= 7)
    {
        const auto count_receipts = in.number<std::uint32_t>();
        if (count_receipts > 0)
        {
            const auto targets = journal.cleanup_targets();
            if (count_receipts > targets.size())
                invalid("too many cleanup records");
            for (std::size_t index = 0; index < count_receipts; ++index)
            {
                const auto status = tag(in, cleanup_states);
                const bool linux_target = journal.progress()[targets[index].operation]
                    .backup->parent.backend == IdentityBackend::linux_filesystem;
                if ((!linux_target && status == CleanupProgress::relocate_intent)
                    || (index + 1 != count_receipts && status != CleanupProgress::removed
                        && status != CleanupProgress::absent_after_intent))
                    invalid("invalid cleanup record sequence");
                journal.cleanup_.push_back(status);
            }
        }
    }
    if (stored_version >= 10)
    {
        const auto parent = read_identity(in);
        auto path = read_path(in);
        if (path.size() != 1)
            invalid("conflict copy requires a single path component");
        const auto reason = tag(in, conflict_reasons);
        const auto state = tag(in, conflict_states);
        const auto observed = in.flag() ? std::optional{read_identity(in)} : std::nullopt;
        const auto object = in.flag() ? std::optional{read_identity(in)} : std::nullopt;
        const auto target_error = in.number<std::uint32_t>();
        const auto copy_error = in.number<std::uint32_t>();
        ConflictCopy record{parent, std::move(path.front()), reason, observed,
            target_error ? std::optional{target_error} : std::nullopt, state, object,
            copy_error ? std::optional{copy_error} : std::nullopt, in.flag()};
        journal.validate_conflict(record);
        journal.conflict_ = std::move(record);
    }
    if (!in.empty())
        invalid("execution journal contains unexpected trailing data");
    return journal;
}

} // namespace synctoy
