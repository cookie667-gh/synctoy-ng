#pragma once

#include "synctoy/file_entry.h"

#include <filesystem>
#include <system_error>
#include <vector>

namespace synctoy
{

enum class ScanOperation
{
    inspect_entry,
    enumerate_directory,
    open_directory,
    read_file_size,
    read_last_write_time
};

struct ScanIssue
{
    std::filesystem::path relative_path;
    ScanOperation operation;
    std::error_code error;
};

enum class ScanEntryState
{
    present,
    absent,
    unknown
};

struct ScanResult
{
    std::vector<FileEntry> entries;
    std::vector<ScanIssue> issues;

    // Directories whose immediate children could not be fully enumerated.
    // "." denotes the scan root.
    std::vector<std::filesystem::path> incomplete_directories;

    // Failure to resolve, validate or open the root. All entries are unknown.
    std::error_code root_error;

    [[nodiscard]] bool complete() const noexcept
    {
        return !root_error && issues.empty() && incomplete_directories.empty();
    }

    // Query a root-relative entry using its exact path components, without
    // ".", ".." or a trailing separator. Invalid paths are unknown.
    // Missing entries below incomplete directories or opaque links are unknown.
    // A metadata error leaves the affected entry unknown even if it is listed.
    // An observed directory can be present while its children are unknown.
    // Use this on a returned scan result. It describes the observed inventory.
    [[nodiscard]] ScanEntryState entry_state(
        const std::filesystem::path& relative_path) const;
};

// Links in the root path are rejected. Links inside the tree are inventoried
// without following their targets. Windows reparse points are also opaque.
ScanResult scan_directory(const std::filesystem::path& root);

} // namespace synctoy
