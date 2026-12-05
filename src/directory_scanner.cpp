#include "synctoy/directory_scanner.h"

#include <algorithm>
#include <system_error>
#include <utility>
#include <vector>

namespace synctoy
{

ScanResult scan_directory(const std::filesystem::path& root)
{
    ScanResult result;

    std::error_code ec;
    const auto absolute_root = std::filesystem::absolute(root, ec);

    if (ec)
    {
        result.root_error = ec;
        return result;
    }

    const auto root_status = std::filesystem::status(absolute_root, ec);

    if (ec)
    {
        result.root_error = ec;
        return result;
    }

    if (!std::filesystem::is_directory(root_status))
    {
        result.root_error = std::make_error_code(
            std::errc::not_a_directory);
        return result;
    }

    auto mark_incomplete = [&](const std::filesystem::path& directory)
    {
        const auto relative =
            directory.lexically_relative(absolute_root);

        const auto it = std::find(
            result.incomplete_directories.begin(),
            result.incomplete_directories.end(),
            relative);

        if (it == result.incomplete_directories.end())
            result.incomplete_directories.push_back(relative);
    };

    std::vector<std::filesystem::path> pending_directories;
    pending_directories.push_back(absolute_root);

    while (!pending_directories.empty())
    {
        const auto current_directory = pending_directories.back();
        pending_directories.pop_back();

        std::filesystem::directory_iterator iterator(
            current_directory,
            std::filesystem::directory_options::none,
            ec);

        if (ec)
        {
            result.issues.push_back({
                current_directory.lexically_relative(absolute_root),
                ScanOperation::enumerate_directory,
                ec
            });

            mark_incomplete(current_directory);
            ec.clear();
            continue;
        }

        const std::filesystem::directory_iterator end;

        while (iterator != end)
        {
            const auto entry_path = iterator->path();
            const auto relative_path =
                entry_path.lexically_relative(absolute_root);

            const auto status = iterator->symlink_status(ec);

            if (ec)
            {
                result.issues.push_back({
                    relative_path,
                    ScanOperation::inspect_entry,
                    ec
                });

                mark_incomplete(current_directory);
                ec.clear();
            }
            else
            {
                FileEntry entry;
                entry.relative_path = relative_path;

                if (std::filesystem::is_symlink(status))
                {
                    entry.type = EntryType::symlink;
                }
                else if (std::filesystem::is_regular_file(status))
                {
                    entry.type = EntryType::regular_file;

                    const auto size = iterator->file_size(ec);

                    if (ec)
                    {
                        result.issues.push_back({
                            relative_path,
                            ScanOperation::inspect_entry,
                            ec
                        });

                        mark_incomplete(current_directory);
                        ec.clear();
                    }
                    else
                    {
                        entry.size = size;
                    }
                }
                else if (std::filesystem::is_directory(status))
                {
                    entry.type = EntryType::directory;
                    pending_directories.push_back(entry_path);
                }
                else
                {
                    entry.type = EntryType::other;
                }

                // Do not follow symbolic links when reading metadata.
                if (entry.type != EntryType::symlink)
                {
                    const auto write_time = iterator->last_write_time(ec);

                    if (ec)
                    {
                        result.issues.push_back({
                            relative_path,
                            ScanOperation::inspect_entry,
                            ec
                        });

                        mark_incomplete(current_directory);
                        ec.clear();
                    }
                    else
                    {
                        entry.last_write_time = write_time;
                    }
                }

                result.entries.push_back(std::move(entry));
            }

            iterator.increment(ec);

            if (ec)
            {
                result.issues.push_back({
                    current_directory.lexically_relative(absolute_root),
                    ScanOperation::enumerate_directory,
                    ec
                });

                mark_incomplete(current_directory);
                ec.clear();
                break;
            }
        }
    }

    return result;
}

} // namespace synctoy
