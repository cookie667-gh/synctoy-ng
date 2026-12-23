#pragma once

#include "synctoy/execution_journal.h"

namespace synctoy::detail
{

enum class StagingCheckpoint { reserved, directory_made, created, written, backup_reserved, backup_created, backup_written };
using StagingFault = std::error_code (*)(StagingCheckpoint) noexcept;
enum class InstallationCheckpoint { before_validation, before_rename, at_native_rename, after_rename };
using InstallationFault = void (*)(InstallationCheckpoint) noexcept;

// Internal staging and a fault-injection entry point for the approved installation.
struct ExecutionStaging
{
    static std::u8string name(const ExecutionRunId& run, std::size_t operation);
    static RecoveryArtifact prepare(ExecutionJournalSession& session, PreparedExecutionOperation& operation,
                                    StagingFault fault = nullptr, bool backup = false);
    static ObjectIdentity install(ExecutionJournalSession& session, PreparedExecutionOperation& operation,
                                  InstallationFault fault = nullptr);
};

} // namespace synctoy::detail
