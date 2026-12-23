#pragma once

#include <cstddef>
#include <string_view>

namespace synctoy::detail
{
inline constexpr std::size_t max_execution_operations = 4096;
inline constexpr std::size_t max_execution_journal_bytes = 16 * 1024 * 1024;
inline bool reserved_execution_name(std::u8string_view name)
{
    constexpr auto matches = [](std::u8string_view component, std::u8string_view prefix)
    {
        if (component.size() < prefix.size())
            return false;
        for (std::size_t index = 0; index < prefix.size(); ++index)
        {
            auto ch = component[index];
            if (ch >= u8'A' && ch <= u8'Z')
                ch += u8'a' - u8'A';
            if (ch != prefix[index])
                return false;
        }
        return true;
    };
    return matches(name, u8".synctoy-stage-") || matches(name, u8".synctoy-backup-")
        || matches(name, u8".synctoy-clean-");
}
}
