#pragma once

#include "synctoy/directory_scanner.h"
#include "synctoy/snapshot.h"

namespace synctoy
{

enum class SyncMode { synchronize, echo, contribute };
enum class SyncSide { left, right };
enum class ChangeKind { unchanged, added, modified, deleted, unknown };
enum class PreviewOperation { copy_file, create_directory, remove_file, remove_empty_directory };
enum class PreviewStatus { no_action, proposed, conflict, blocked };
enum class PreviewBackend { local_linux, local_ntfs, read_only };

[[nodiscard]] constexpr PreviewBackend native_preview_backend() noexcept
{
#ifdef _WIN32
    return PreviewBackend::local_ntfs;
#elif defined(__linux__)
    return PreviewBackend::local_linux;
#else
    return PreviewBackend::read_only;
#endif
}
enum class PreviewReason
{
    none, right_only, deletion_disabled, both_changed, unknown_scan, insufficient_metadata,
    unsupported_type, type_mismatch, unsupported_path, name_collision, unsafe_ancestor,
    directory_contents, contribute_preserves_existing, file_removal_unavailable,
    directory_removal_unavailable, missing_source_parent, read_only_backend
};

struct SideChange
{
    ScanEntryState observed{ScanEntryState::unknown};
    ChangeKind change{ChangeKind::unknown};
    std::optional<EntryType> previous_type;
    std::optional<EntryType> current_type;
};

struct ProposedOperation
{
    PreviewOperation operation;
    SyncSide target;
};

struct PreviewEntry
{
    std::filesystem::path relative_path;
    SideChange left;
    SideChange right;
    PreviewStatus status{PreviewStatus::no_action};
    PreviewReason reason{PreviewReason::none};
    std::optional<ProposedOperation> operation;
    std::optional<ProposedOperation> unavailable_operation{};
};

struct PreviewScanDiagnostics
{
    std::error_code root_error;
    std::vector<ScanIssue> issues;
    std::vector<std::filesystem::path> incomplete_directories;
};

struct SyncPreview
{
    std::optional<std::uint64_t> baseline_generation;
    PreviewScanDiagnostics left_scan;
    PreviewScanDiagnostics right_scan;
    std::vector<PreviewEntry> entries;
};

// Supply scans of the ordered roots and a validated snapshot for that pair.
// nullptr denotes a first run. Entries are in component path order, with
// unresolved cases alongside proposed operations. This function performs no file I/O.
[[nodiscard]] SyncPreview make_sync_preview(SyncMode mode, const ScanResult& left,
    const ScanResult& right, const PairSnapshot* baseline = nullptr,
    PreviewBackend backend = native_preview_backend());

} // namespace synctoy
