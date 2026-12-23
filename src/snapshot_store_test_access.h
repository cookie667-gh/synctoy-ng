#pragma once

#include "synctoy/snapshot_store.h"

#if defined(__linux__) || defined(_WIN32)
namespace synctoy { class ExecutionJournalSession; struct ExecutionCleanupAssessment; }

namespace synctoy::detail
{

enum class CleanupCheckpoint { intent, relocated, delete_intent, unlinked, receipt };
using CleanupFault = void (*)(CleanupCheckpoint) noexcept;
void cleanup_execution_backup(ExecutionJournalSession& session,
    const ExecutionCleanupAssessment& assessment, CleanupFault fault);

} // namespace synctoy::detail
#endif

#ifdef _WIN32
namespace synctoy { class PreparedExecutionOperation; struct ExecutionRecoveryAssessment; }

namespace synctoy::detail
{

enum class DirectoryRemovalCheckpoint { before_delete, namespace_absent, receipt };
using DirectoryRemovalFault = void (*)(DirectoryRemovalCheckpoint) noexcept;
void remove_directory_for_test(ExecutionJournalSession& session, PreparedExecutionOperation& operation,
    DirectoryRemovalFault fault);
PublishResult resume_directory_removal_for_test(ExecutionJournalSession& session,
    const ExecutionRecoveryAssessment& assessment, DirectoryRemovalFault fault);

} // namespace synctoy::detail
#endif

#ifdef __linux__
namespace synctoy { class ExecutionJournalSession; struct ExecutionRecoveryAssessment; }

namespace synctoy::detail
{

enum class RecoveryCheckpoint { receipt, resumed_installation };
using RecoveryFault = void (*)(RecoveryCheckpoint) noexcept;
PublishResult resume_execution_recovery(ExecutionJournalSession& session,
    const ExecutionRecoveryAssessment& assessment, RecoveryFault fault);

enum class PublishOperation
{
    lock_contended,
    write_generation,
    sync_generation_file,
    sync_generation_directory,
    write_current,
    sync_current_file,
    replace_current,
    sync_current_directory,
};

using PublishFault = std::error_code (*)(PublishOperation) noexcept;

PublishResult publish_snapshot(const std::filesystem::path& store_root, const PairSnapshot& snapshot,
    std::optional<std::uint64_t> expected_previous_generation, PublishFault fault = nullptr);

PublishResult publish_execution_snapshot(ExecutionJournalSession& session, const PairSnapshot& snapshot,
    PublishFault fault);

} // namespace synctoy::detail
#endif
