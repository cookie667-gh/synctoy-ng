#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>

namespace synctoy::detail
{

using HashChunk = std::function<std::size_t(std::span<std::uint8_t>)>;
std::array<std::uint8_t, 32> execution_sha256(const HashChunk& read);
std::array<std::uint8_t, 32> execution_sha256(std::span<const std::uint8_t> bytes);

} // namespace synctoy::detail
