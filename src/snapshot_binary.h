#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace synctoy::detail
{

inline constexpr std::size_t max_snapshot_bytes = 64 * 1024 * 1024;

constexpr auto make_crc32c_table()
{
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < table.size(); ++i)
    {
        auto remainder = i;
        for (int bit = 0; bit < 8; ++bit)
        {
            const auto polynomial = (remainder & 1) != 0 ? 0x82f63b78u : 0u;
            remainder = (remainder >> 1) ^ polynomial;
        }
        table[i] = remainder;
    }
    return table;
}

inline std::uint32_t crc32c(std::span<const std::uint8_t> bytes)
{
    static constexpr auto table = make_crc32c_table();
    std::uint32_t crc = 0xffffffffu;
    for (const auto byte : bytes)
        crc = (crc >> 8) ^ table[(crc ^ byte) & 0xffu];
    return crc ^ 0xffffffffu;
}

} // namespace synctoy::detail
