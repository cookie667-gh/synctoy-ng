#pragma once

#include "synctoy/execution_journal.h"

namespace synctoy::detail
{

// Convert scanner metadata using the same clock rules as the preview.
[[nodiscard]] std::optional<SnapshotTime> preview_timestamp(const FileEntry& entry);

[[nodiscard]] bool is_installation_preview(const SyncPreview& preview);

// A name-relative Unix rmdir cannot compare the child inode atomically.
[[nodiscard]] constexpr bool directory_removal_supported() noexcept
{
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

// Read-only capability probe. This does not open execution lock files.
[[nodiscard]] PreviewBackend preview_backend(const std::filesystem::path& store, const SyncPair& pair,
    const std::filesystem::path& coordinator = {});

struct InstallationApproval
{
    ExecutionApproval approval;
    ObjectIdentity coordinator;
};

// Collect complete native evidence before prompting, without acquiring locks
// or writing metadata. The scanner observations must match that evidence.
[[nodiscard]] InstallationApproval approve_installations(const std::filesystem::path& coordinator,
    const std::filesystem::path& store, const SyncPair& pair, SyncMode mode,
    const std::optional<PairSnapshot>& baseline, const ScanResult& left, const ScanResult& right);

[[nodiscard]] ExecutionRunId new_execution_run_id();

} // namespace synctoy::detail
