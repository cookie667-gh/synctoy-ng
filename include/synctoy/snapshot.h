#pragma once

#include "synctoy/file_entry.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace synctoy
{

using PairId = std::array<std::uint8_t, 16>;

struct RootBinding
{
    // Configured locator and expected identity. The codec compares these
    // values exactly. Obtaining and verifying a live identity is separate.
    std::u8string location;
    std::u8string identity;

    bool operator==(const RootBinding&) const = default;
};

struct SyncPair
{
    PairId id{};
    RootBinding left;
    RootBinding right;

    bool operator==(const SyncPair&) const = default;
};

struct SnapshotTime
{
    // Floor seconds since the Unix epoch plus a nonnegative fractional part.
    std::int64_t seconds{};
    std::uint32_t nanoseconds{};

    bool operator==(const SnapshotTime&) const = default;
};

struct SnapshotEntry
{
    // Root-relative path components in exact UTF-8. No native separators.
    std::vector<std::u8string> relative_path;
    EntryType type{EntryType::regular_file};
    std::optional<std::uint64_t> size;
    std::optional<SnapshotTime> last_write_time;

    bool operator==(const SnapshotEntry&) const = default;
};

struct Inventory
{
    // Strictly ordered by relative_path (lexicographically by component).
    std::vector<SnapshotEntry> entries;

    bool operator==(const Inventory&) const = default;
};

struct PairSnapshot
{
    SyncPair pair;
    std::uint64_t generation{};
    Inventory left;
    Inventory right;

    bool operator==(const PairSnapshot&) const = default;
};

class SnapshotFormatError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

// The codec works on buffers and throws SnapshotFormatError for invalid data.
[[nodiscard]] std::vector<std::uint8_t> serialize_snapshot(const PairSnapshot& snapshot);
[[nodiscard]] PairSnapshot deserialize_snapshot(
    std::span<const std::uint8_t> bytes, const SyncPair& expected_pair,
    std::optional<std::uint64_t> expected_generation = std::nullopt);

} // namespace synctoy
