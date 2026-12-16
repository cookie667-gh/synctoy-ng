#include "synctoy/snapshot.h"

#include <algorithm>
#include <iostream>
#include <limits>
#include <string_view>
#include <utility>

namespace
{

using namespace synctoy;
using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t version_offset = 8;
constexpr std::size_t generation_offset = 28;
constexpr std::size_t left_section_length = 37;
constexpr std::size_t left_entry_count = 57;
constexpr std::size_t right_section_start = 61;
constexpr std::size_t checksum_size = 4;
constexpr std::uint32_t empty_left_payload_size = 20;
constexpr std::uint32_t empty_right_payload_size = 22;

const SyncPair pair{
    {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16},
    {u8"/left", u8"left-id"},
    {u8"/right", u8"right-id"}
};

const PairSnapshot empty_snapshot{pair, 7, {}, {}};

// Independent v1 wire fixture, including the CRC32C of the header and sections.
const Bytes empty_wire{
    0x53, 0x54, 0x4e, 0x47, 0x53, 0x4e, 0x41, 0x50, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c,
    0x0d, 0x0e, 0x0f, 0x10, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x4c, 0x14, 0x00, 0x00, 0x00, 0x05, 0x00, 0x2f, 0x6c, 0x65, 0x66, 0x74,
    0x07, 0x00, 0x6c, 0x65, 0x66, 0x74, 0x2d, 0x69, 0x64, 0x00, 0x00, 0x00,
    0x00, 0x52, 0x16, 0x00, 0x00, 0x00, 0x06, 0x00, 0x2f, 0x72, 0x69, 0x67,
    0x68, 0x74, 0x08, 0x00, 0x72, 0x69, 0x67, 0x68, 0x74, 0x2d, 0x69, 0x64,
    0x00, 0x00, 0x00, 0x00, 0xe1, 0xc6, 0xbc, 0x81,
};

// Separate v1 fixture with a regular file modified 250 ms before the epoch.
const Bytes pre_epoch_wire{
    0x53, 0x54, 0x4e, 0x47, 0x53, 0x4e, 0x41, 0x50, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c,
    0x0d, 0x0e, 0x0f, 0x10, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x4c, 0x2b, 0x00, 0x00, 0x00, 0x05, 0x00, 0x2f, 0x6c, 0x65, 0x66, 0x74,
    0x07, 0x00, 0x6c, 0x65, 0x66, 0x74, 0x2d, 0x69, 0x64, 0x01, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x05, 0x00, 0x63, 0x6c, 0x6f, 0x63, 0x6b, 0x01, 0x02,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x80, 0x17, 0xb4, 0x2c,
    0x52, 0x16, 0x00, 0x00, 0x00, 0x06, 0x00, 0x2f, 0x72, 0x69, 0x67, 0x68,
    0x74, 0x08, 0x00, 0x72, 0x69, 0x67, 0x68, 0x74, 0x2d, 0x69, 0x64, 0x00,
    0x00, 0x00, 0x00, 0xef, 0xaa, 0x59, 0x64,
};

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

template<class Action>
void expect_error(Action action, std::string_view message = {})
{
    try
    {
        action();
    }
    catch (const SnapshotFormatError& error)
    {
        if (std::string_view(error.what()).find(message) == std::string_view::npos)
            throw std::runtime_error("unexpected diagnostic: " + std::string(error.what()));
        return;
    }
    throw std::runtime_error("invalid snapshot was accepted");
}

void expect_invalid(const Bytes& bytes, std::string_view message = {})
{
    expect_error([&] { (void)deserialize_snapshot(bytes, pair); }, message);
}

void set_u32(Bytes& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t i = 0; i < 4; ++i)
        bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (8 * i));
}

// Repair the CRC after mutating the payload so validation reaches the
// intended check. Make the test implementation bitwise for independence.
void set_checksum(Bytes& bytes)
{
    const auto offset = bytes.size() - checksum_size;
    std::uint32_t remainder = 0xffffffffu;
    for (std::size_t i = 0; i < offset; ++i)
    {
        remainder ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
        {
            const bool low = (remainder & 1u) != 0;
            remainder >>= 1;
            if (low)
                remainder ^= 0x82f63b78u;
        }
    }
    set_u32(bytes, offset, ~remainder);
}

Bytes put_entries(const Bytes& left, std::uint32_t left_count,
                  const Bytes& right = {}, std::uint32_t right_count = 0,
                  std::size_t right_identity_padding = 0)
{
    auto bytes = empty_wire;
    const auto right_entry_count = bytes.size() - checksum_size - sizeof(std::uint32_t);
    const auto identity_length_offset =
        right_entry_count - pair.right.identity.size() - sizeof(std::uint16_t);
    const auto identity_length = pair.right.identity.size() + right_identity_padding;
    bytes.at(identity_length_offset) = static_cast<std::uint8_t>(identity_length);
    bytes.at(identity_length_offset + 1) = static_cast<std::uint8_t>(identity_length >> 8);
    bytes.insert(bytes.begin() + right_entry_count, right_identity_padding, 'x');

    set_u32(bytes, right_section_start + 1,
        empty_right_payload_size + static_cast<std::uint32_t>(right.size() + right_identity_padding));
    set_u32(bytes, right_entry_count + right_identity_padding, right_count);
    bytes.insert(bytes.end() - checksum_size, right.begin(), right.end());

    set_u32(bytes, left_section_length, empty_left_payload_size + static_cast<std::uint32_t>(left.size()));
    set_u32(bytes, left_entry_count, left_count);
    bytes.insert(bytes.begin() + right_section_start, left.begin(), left.end());
    set_checksum(bytes);
    return bytes;
}

void append_u16(Bytes& bytes, std::uint16_t value)
{
    bytes.push_back(static_cast<std::uint8_t>(value));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8));
}

Bytes path_entry(std::span<const std::u8string> path, std::uint8_t type = 1, std::uint8_t flags = 0)
{
    Bytes bytes;
    append_u16(bytes, static_cast<std::uint16_t>(path.size()));
    for (const auto& component : path)
    {
        append_u16(bytes, static_cast<std::uint16_t>(component.size()));
        bytes.insert(bytes.end(), component.begin(), component.end());
    }
    bytes.push_back(type);
    bytes.push_back(flags);
    return bytes;
}

Bytes one_entry(std::u8string_view name, std::uint8_t type = 1, std::uint8_t flags = 0)
{
    const std::u8string component(name);
    return path_entry(std::span(&component, 1), type, flags);
}

void test_empty_wire()
{
    require(serialize_snapshot(empty_snapshot) == empty_wire, "fixture bytes changed");
    require(deserialize_snapshot(empty_wire, pair, 7) == empty_snapshot, "empty inventory mismatch");
}

void test_pre_epoch_wire()
{
    auto expected = empty_snapshot;
    expected.left.entries = {{{u8"clock"}, EntryType::regular_file, {}, SnapshotTime{-1, 750'000'000}}};
    require(deserialize_snapshot(pre_epoch_wire, pair, 7) == expected, "pre-epoch fixture decoded incorrectly");
    require(serialize_snapshot(expected) == pre_epoch_wire, "pre-epoch fixture bytes changed");
}

void test_round_trip()
{
    auto input = empty_snapshot;
    input.pair.right.location = u8"\\\\server\\freigabe-\u00df";
    input.generation = std::numeric_limits<std::uint64_t>::max();
    input.left.entries = {
        {{u8"dir"}, EntryType::directory, {}, SnapshotTime{0, 0}},
        {{u8"dir", u8"Gr\u00f6\u00dfe-\U0001f600.txt"}, EntryType::regular_file, 42,
            SnapshotTime{-1, 750'000'000}},
        {{u8"link"}, EntryType::symlink, {}, {}},
        {{u8"no-size"}, EntryType::regular_file, {},
            SnapshotTime{std::numeric_limits<std::int64_t>::min(), 1}},
        {{u8"no-time"}, EntryType::regular_file, 0, {}}
    };
    input.right.entries = {
        {{u8"junction"}, EntryType::reparse_point, {}, {}},
        {{u8"other"}, EntryType::other, {}, SnapshotTime{std::numeric_limits<std::int64_t>::max(), 0}},
        {{u8"unknown-metadata"}, EntryType::regular_file, {}, {}}
    };

    const auto bytes = serialize_snapshot(input);
    require(deserialize_snapshot(bytes, input.pair, input.generation) == input, "round trip mismatch");
}

void test_pair_and_generation()
{
    auto wrong_pair = pair;
    wrong_pair.id[0]++;
    expect_error([&] { (void)deserialize_snapshot(empty_wire, wrong_pair); }, "different pair");
    wrong_pair = pair;
    wrong_pair.right.identity += u8"-other";
    expect_error([&] { (void)deserialize_snapshot(empty_wire, wrong_pair); }, "right root binding");

    auto swapped = pair;
    std::swap(swapped.left, swapped.right);
    expect_error([&] { (void)deserialize_snapshot(empty_wire, swapped); }, "left root binding");
    expect_error([&] { (void)deserialize_snapshot(empty_wire, pair, 6); }, "generation mismatch");

    auto bytes = empty_wire;
    std::fill_n(bytes.begin() + generation_offset, 8, std::uint8_t{0});
    set_checksum(bytes);
    expect_invalid(bytes, "generation must be at least one");

    auto input = empty_snapshot;
    input.pair.id = {};
    expect_error([&] { (void)serialize_snapshot(input); }, "pair ID must be nonzero");
    input = empty_snapshot;
    input.pair.left.identity.clear();
    expect_error([&] { (void)serialize_snapshot(input); }, "invalid root identity");
    input = empty_snapshot;
    input.pair.left.location = input.pair.right.location;
    expect_error([&] { (void)serialize_snapshot(input); }, "root locations must differ");
}

void test_integrity()
{
    auto bytes = empty_wire;
    bytes.back() ^= 1;
    expect_invalid(bytes, "CRC32C mismatch");
    bytes = empty_wire;
    bytes[right_section_start + 6] ^= 1;
    expect_invalid(bytes, "CRC32C mismatch");
    bytes = empty_wire;
    bytes.front() ^= 1;
    expect_invalid(bytes, "invalid snapshot magic");
    bytes = empty_wire;
    set_u32(bytes, version_offset, 2);
    set_checksum(bytes);
    expect_invalid(bytes, "unsupported snapshot format version");

    for (std::size_t size = 0; size < empty_wire.size(); ++size)
        expect_invalid(Bytes(empty_wire.begin(), empty_wire.begin() + size));

    bytes = empty_wire;
    bytes.insert(bytes.end() - checksum_size, 0);
    set_checksum(bytes);
    expect_invalid(bytes, "unexpected data after snapshot sections");
}

void test_section_bounds()
{
    auto bytes = empty_wire;
    set_u32(bytes, left_section_length, std::numeric_limits<std::uint32_t>::max());
    set_checksum(bytes);
    expect_invalid(bytes, "invalid length");

    bytes = empty_wire;
    bytes[right_section_start] = 'L';
    set_checksum(bytes);
    expect_invalid(bytes, "unexpected snapshot section marker");

    set_u32(bytes, left_section_length, 21);
    set_checksum(bytes);
    expect_invalid(bytes, "unexpected data at end of inventory section");

    expect_invalid(put_entries({}, 1'000'001), "invalid inventory entry count");
    expect_invalid(put_entries({1, 0, 0xff, 0xff, 'a', 1, 0}, 1), "invalid UTF-8 field length");
    expect_invalid(put_entries({1, 0, 4, 0, 'a', 1, 0}, 1), "invalid length");
    expect_invalid(Bytes(64 * 1024 * 1024 + 1), "64 MiB limit");
}

void test_paths_and_metadata()
{
    for (const auto* name : {u8".", u8"..", u8"a/b", u8"a\\b", u8"C:relative",
                             u8"NUL.txt", u8"COM\u00b2", u8"trailing.", u8"trailingspace ", u8"x\x7f"})
    {
        expect_invalid(put_entries(one_entry(name), 1), "path component");
    }
    const std::u8string invalid_utf8{static_cast<char8_t>(0xed), static_cast<char8_t>(0xa0),
                                     static_cast<char8_t>(0x80)}; // A surrogate.
    expect_invalid(put_entries(one_entry(invalid_utf8), 1), "invalid UTF-8 path component");
    expect_invalid(put_entries(one_entry(std::u8string_view(u8"a\0b", 3)), 1), "path component");

    auto encoded = one_entry(u8"duplicate");
    const auto duplicate = encoded;
    encoded.insert(encoded.end(), duplicate.begin(), duplicate.end());
    expect_invalid(put_entries(encoded, 2), "duplicate or out-of-order");

    expect_invalid(put_entries(one_entry(u8"file", 0), 1), "unknown entry type");
    expect_invalid(put_entries(one_entry(u8"file", 1, 4), 1), "unknown metadata flag");
    auto bad_metadata = one_entry(u8"directory", 2, 1);
    bad_metadata.resize(bad_metadata.size() + 8);
    expect_invalid(put_entries(bad_metadata, 1), "file size is only valid for a regular file");

    auto input = empty_snapshot;
    input.left.entries = {{{u8"ok", u8"../escape"}, EntryType::regular_file, {}, {}}};
    expect_error([&] { (void)serialize_snapshot(input); }, "left inventory entry 1: path component");
    input.left.entries[0] = {{invalid_utf8}, EntryType::regular_file, {}, {}};
    expect_error([&] { (void)serialize_snapshot(input); }, "invalid UTF-8 path component");
    input.left.entries[0] = {{u8"bad-time"}, EntryType::regular_file, {}, SnapshotTime{0, 1'000'000'000}};
    expect_error([&] { (void)serialize_snapshot(input); }, "timestamp fraction is out of range");
    input.left.entries[0].last_write_time.reset();
    const auto same_entry = input.left.entries[0];
    input.left.entries.push_back(same_entry);
    expect_error([&] { (void)serialize_snapshot(input); }, "duplicate or out-of-order");

    input.left.entries = {{{u8"x\x7f"}, EntryType::regular_file, {}, {}}};
    expect_error([&] { (void)serialize_snapshot(input); }, "path component");
}

void test_path_boundaries()
{
    auto input = empty_snapshot;
    auto& entry = input.left.entries.emplace_back();
    auto& path = entry.relative_path;
    path.assign(256, u8"a");
    auto bytes = put_entries(path_entry(path), 1);
    require(deserialize_snapshot(bytes, pair) == input, "256 components were rejected");
    require(serialize_snapshot(input) == bytes, "256-component encoding differs");

    path.push_back(u8"a");
    expect_invalid(put_entries(path_entry(path), 1), "invalid path component count");
    expect_error([&] { (void)serialize_snapshot(input); }, "invalid path component count");

    // Four components plus three implicit separators total exactly 4096 bytes.
    path.assign(4, std::u8string(1024, u8'a'));
    path.back().resize(1021);
    bytes = put_entries(path_entry(path), 1);
    require(deserialize_snapshot(bytes, pair) == input, "4096-byte path was rejected");
    require(serialize_snapshot(input) == bytes, "4096-byte path encoding differs");

    path.back().push_back(u8'a');
    expect_invalid(put_entries(path_entry(path), 1), "relative path is too long");
    expect_error([&] { (void)serialize_snapshot(input); }, "relative path is too long");
}

void test_non_directory_descendants()
{
    for (const auto& [type, tag] : {
        std::pair{EntryType::regular_file, std::uint8_t{1}},
        std::pair{EntryType::symlink, std::uint8_t{3}},
        std::pair{EntryType::reparse_point, std::uint8_t{5}},
        std::pair{EntryType::other, std::uint8_t{4}}
    })
    {
        auto input = empty_snapshot;
        input.left.entries = {
            {{u8"parent"}, type, {}, {}},
            {{u8"parent", u8"intermediate", u8"descendant"}, EntryType::regular_file, {}, {}}
        };
        auto bytes = one_entry(u8"parent", tag);
        const auto descendant = path_entry(input.left.entries.back().relative_path);
        bytes.insert(bytes.end(), descendant.begin(), descendant.end());
        expect_invalid(put_entries(bytes, 2), "entry descends from a non-directory");
        expect_error([&] { (void)serialize_snapshot(input); }, "entry descends from a non-directory");
    }

    auto input = empty_snapshot;
    input.left.entries = {
        {{u8"a"}, EntryType::directory, {}, {}},
        {{u8"a", u8"file"}, EntryType::regular_file, {}, {}},
        {{u8"a", u8"file-sibling"}, EntryType::regular_file, {}, {}},
        {{u8"a-sibling", u8"file"}, EntryType::regular_file, {}, {}}
    };
    require(deserialize_snapshot(serialize_snapshot(input), pair) == input,
        "valid descendants or component-prefix siblings were rejected");
}

void test_shared_decoded_budget()
{
    // 256 short components per entry keep the wire buffer small. The final
    // component has five digits, and all other components have one byte.
    constexpr std::size_t entry_cost = 128 + 256 * 64 + 255 * 2 + 6;
    constexpr std::size_t root_cost = 30; // /left, left-id, /right, right-id plus four terminators
    constexpr std::uint32_t count = 3941;
    constexpr std::size_t identity_padding = 128 * 1024 * 1024 - 2 * count * entry_cost - root_cost;

    Bytes entries;
    std::vector<std::u8string> path(256, u8"a");
    for (std::uint32_t i = 0; i < count; ++i)
    {
        const auto name = std::to_string(10'000 + i);
        path.back().assign(name.begin(), name.end());
        const auto bytes = path_entry(path);
        entries.insert(entries.end(), bytes.begin(), bytes.end());
    }

    auto expected_pair = pair;
    expected_pair.right.identity.append(identity_padding, u8'x');
    auto snapshot = deserialize_snapshot(
        put_entries(entries, count, entries, count, identity_padding), expected_pair);
    require(snapshot.left.entries.size() == count && snapshot.right.entries.size() == count,
        "an exact-budget snapshot did not return both inventories");

    snapshot.pair.right.identity.push_back(u8'x');
    expect_error([&] { (void)serialize_snapshot(snapshot); }, "128 MiB decoded inventory budget");
    snapshot = {};

    // Extend only the right root identity so the combined cost rises by one byte.
    expected_pair.right.identity.push_back(u8'x');
    const auto over_budget = put_entries(entries, count, entries, count, identity_padding + 1);
    expect_error([&] { (void)deserialize_snapshot(over_budget, expected_pair); },
        "128 MiB decoded inventory budget");
}

} // namespace

int main()
{
    const std::pair<const char*, void (*)()> tests[]{
        {"empty snapshot wire format", test_empty_wire},
        {"pre-epoch timestamp wire format", test_pre_epoch_wire},
        {"populated snapshot round trip", test_round_trip},
        {"pair and generation validation", test_pair_and_generation},
        {"CRC, truncation and version", test_integrity},
        {"section structure and bounds", test_section_bounds},
        {"path and metadata validation", test_paths_and_metadata},
        {"exact path limits", test_path_boundaries},
        {"non-directory descendants", test_non_directory_descendants},
        {"shared decoded inventory budget", test_shared_decoded_budget}
    };
    bool success = true;
    for (const auto& [name, run] : tests)
    {
        try
        {
            run();
            std::cout << "PASS: " << name << '\n';
        }
        catch (const std::exception& error)
        {
            success = false;
            std::cerr << "FAIL: " << name << ": " << error.what() << '\n';
        }
    }
    return success ? 0 : 1;
}
