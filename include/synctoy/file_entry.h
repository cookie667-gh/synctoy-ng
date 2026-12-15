#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>

namespace synctoy
{

enum class EntryType
{
    regular_file,
    directory,
    symlink,
    other,
    reparse_point
};

struct FileEntry
{
    std::filesystem::path relative_path;
    EntryType type;

    std::optional<std::uintmax_t> size;
    std::optional<std::filesystem::file_time_type> last_write_time;
};

} // namespace synctoy
