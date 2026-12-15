#include "synctoy/directory_scanner.h"

#include "directory_scanner_test_access.h"

#include <algorithm>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace synctoy
{
namespace fs = std::filesystem;
namespace
{

bool is_same_or_below(const fs::path& path, const fs::path& ancestor)
{
    if (ancestor == ".")
        return true;

    return std::mismatch(ancestor.begin(), ancestor.end(), path.begin(), path.end())
        .first == ancestor.end();
}

bool is_opaque(EntryType type)
{
    return type == EntryType::symlink || type == EntryType::reparse_point;
}

EntryType inspect_path(const fs::path& path, std::error_code& ec)
{
    const auto status = fs::symlink_status(path, ec);
    if (ec)
        return EntryType::other;

    if (!fs::status_known(status) || status.type() == fs::file_type::unknown)
    {
        ec = std::make_error_code(std::errc::io_error);
        return EntryType::other;
    }
    if (!fs::exists(status))
    {
        ec = std::make_error_code(std::errc::no_such_file_or_directory);
        return EntryType::other;
    }

    if (fs::is_symlink(status))
        return EntryType::symlink;

#ifdef _WIN32
    // Junctions and other reparse points need not report file_type::symlink.
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        return EntryType::other;
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return EntryType::reparse_point;
#endif

    if (fs::is_directory(status))
        return EntryType::directory;
    if (fs::is_regular_file(status))
        return EntryType::regular_file;
    return EntryType::other;
}

std::error_code check_directory(const fs::path& path)
{
    std::error_code ec;
    const auto type = inspect_path(path, ec);
    if (ec)
        return ec;
    if (is_opaque(type))
        return std::make_error_code(std::errc::too_many_symbolic_link_levels);
    if (type != EntryType::directory)
        return std::make_error_code(std::errc::not_a_directory);
    return {};
}

std::error_code check_root(const fs::path& absolute_root)
{
    // Check components before they are used as parents. In particular, keep
    // link/, link/. and link/.. from hiding a link from symlink_status.
    auto prefix = absolute_root.root_path();
    const auto relative = absolute_root.relative_path();
    auto component = relative.begin();
#ifdef _WIN32
    // For ordinary UNC paths the server and share form the search anchor.
    // GetFileAttributesW does not support querying a bare share.
    const auto root_name = absolute_root.root_name().native();
    if (root_name.size() > 2
        && (root_name.starts_with(L"\\\\") || root_name.starts_with(L"//"))
        && root_name != L"\\\\?" && root_name != L"\\\\.")
    {
        if (component == relative.end())
            return std::make_error_code(std::errc::invalid_argument);
        prefix /= *component++;
    }
#endif
    for (; component != relative.end(); ++component)
    {
        if (component->empty() || *component == ".")
            continue;

        prefix /= *component;
        if (auto ec = check_directory(prefix))
            return ec;
    }
    return {};
}

} // namespace

ScanEntryState ScanResult::entry_state(const fs::path& relative_path) const
{
    if (root_error || relative_path.empty() || relative_path.has_root_path()
        || std::ranges::any_of(relative_path, [](const fs::path& component)
        {
            return component.empty() || component == "." || component == "..";
        }))
    {
        return ScanEntryState::unknown;
    }

    for (const auto& issue : issues)
    {
        switch (issue.operation)
        {
        case ScanOperation::inspect_entry:
            if (is_same_or_below(relative_path, issue.relative_path))
                return ScanEntryState::unknown;
            break;
        case ScanOperation::read_file_size:
        case ScanOperation::read_last_write_time:
            if (relative_path == issue.relative_path)
                return ScanEntryState::unknown;
            break;
        case ScanOperation::open_directory:
        case ScanOperation::enumerate_directory:
            break;
        }
    }

    for (const auto& entry : entries)
    {
        if (relative_path == entry.relative_path)
            return ScanEntryState::present;
        if (is_opaque(entry.type) && is_same_or_below(relative_path, entry.relative_path))
            return ScanEntryState::unknown;
    }

    for (const auto& directory : incomplete_directories)
    {
        if (is_same_or_below(relative_path, directory))
            return ScanEntryState::unknown;
    }

    return ScanEntryState::absent;
}

ScanResult scan_directory(const fs::path& root)
{
    return detail::scan_directory(root, nullptr);
}

ScanResult detail::scan_directory(const fs::path& root, ScanFault fault)
{
    ScanResult result;
    if (root.empty())
    {
        result.root_error = std::make_error_code(std::errc::invalid_argument);
        return result;
    }

    std::error_code ec;
    const auto absolute_root = fs::absolute(root, ec);
    result.root_error = ec ? ec : check_root(absolute_root);
    if (result.root_error)
        return result;

    const auto inject_error = [fault](ScanOperation operation, const fs::path& path)
    {
        return fault ? fault(operation, path) : std::error_code{};
    };

    std::vector<fs::path> pending_directories{absolute_root};
    while (!pending_directories.empty())
    {
        const auto directory = std::move(pending_directories.back());
        pending_directories.pop_back();
        const auto relative_directory = directory.lexically_relative(absolute_root);
        const bool at_root = relative_directory == ".";

        // A queued directory may have changed since we inspected its entry.
        if (!at_root)
        {
            if (const auto directory_error = check_directory(directory))
            {
                result.issues.push_back({
                    relative_directory, ScanOperation::inspect_entry, directory_error
                });
                result.incomplete_directories.push_back(relative_directory);
                continue;
            }
        }

        fs::directory_iterator iterator;
        ec = inject_error(ScanOperation::open_directory, relative_directory);
        if (!ec)
            iterator = fs::directory_iterator(directory, fs::directory_options::none, ec);

        if (ec)
        {
            if (at_root)
                result.root_error = ec;
            result.issues.push_back({relative_directory, ScanOperation::open_directory, ec});
            result.incomplete_directories.push_back(relative_directory);
            continue;
        }

        const fs::directory_iterator end;
        while (iterator != end)
        {
            const auto entry_path = iterator->path();
            const auto relative_path = entry_path.lexically_relative(absolute_root);

            ec = inject_error(ScanOperation::inspect_entry, relative_path);
            const auto type = ec ? EntryType::other : inspect_path(entry_path, ec);

            if (ec)
            {
                result.issues.push_back({relative_path, ScanOperation::inspect_entry, ec});
            }
            else
            {
                FileEntry entry{relative_path, type, {}, {}};
                if (type == EntryType::regular_file)
                {
                    ec = inject_error(ScanOperation::read_file_size, relative_path);
                    if (!ec)
                        entry.size = iterator->file_size(ec);
                    if (ec)
                    {
                        entry.size.reset();
                        result.issues.push_back({
                            relative_path, ScanOperation::read_file_size, ec
                        });
                    }
                }
                else if (type == EntryType::directory)
                {
                    pending_directories.push_back(entry_path);
                }

                if (!is_opaque(type))
                {
                    ec = inject_error(ScanOperation::read_last_write_time, relative_path);
                    if (!ec)
                        entry.last_write_time = iterator->last_write_time(ec);
                    if (ec)
                    {
                        entry.last_write_time.reset();
                        result.issues.push_back({
                            relative_path, ScanOperation::read_last_write_time, ec
                        });
                    }
                }
                result.entries.push_back(std::move(entry));
            }

            ec = inject_error(ScanOperation::enumerate_directory, relative_directory);
            if (!ec)
                iterator.increment(ec);

            if (ec)
            {
                result.issues.push_back({
                    relative_directory, ScanOperation::enumerate_directory, ec
                });
                result.incomplete_directories.push_back(relative_directory);
                break;
            }
        }
    }

    return result;
}

} // namespace synctoy
