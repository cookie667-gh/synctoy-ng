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
    enumerate_directory
};

struct ScanIssue
{
    std::filesystem::path relative_path;
    ScanOperation operation;
    std::error_code error;
};

struct ScanResult
{
    std::vector<FileEntry> entries;
    std::vector<ScanIssue> issues;

    // Directories whose scan encountered an error.
    std::vector<std::filesystem::path> incomplete_directories;

    // A root error means the directory tree could not be scanned.
    std::error_code root_error;

    [[nodiscard]] bool complete() const noexcept
    {
        return !root_error && issues.empty();
    }
};

ScanResult scan_directory(const std::filesystem::path& root);

} // namespace synctoy
