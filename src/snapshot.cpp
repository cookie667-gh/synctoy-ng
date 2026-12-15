#include "synctoy/snapshot.h"

#include <algorithm>
#include <concepts>
#include <string_view>
#include <utility>

namespace synctoy
{
namespace
{

constexpr std::array<std::uint8_t, 8> magic{'S', 'T', 'N', 'G', 'S', 'N', 'A', 'P'};
constexpr std::uint32_t format_version = 1;
constexpr std::size_t max_snapshot_bytes = 64 * 1024 * 1024;
constexpr std::size_t max_decoded_bytes = 128 * 1024 * 1024;
// Fixed charges keep the accepted data independent of the standard library.
constexpr std::size_t entry_charge = 128;
constexpr std::size_t component_charge = 64;
static_assert(sizeof(SnapshotEntry) <= entry_charge);
static_assert(sizeof(std::u8string) <= component_charge);
constexpr std::size_t max_entries = 1'000'000; // per inventory
constexpr std::size_t min_entry_bytes = 7;
constexpr std::size_t max_components = 256;
constexpr std::size_t max_component_bytes = 1024;
constexpr std::size_t max_path_bytes = 4096; // including implicit separators
constexpr std::size_t max_binding_field_bytes = 4096;
constexpr std::size_t crc_bytes = sizeof(std::uint32_t);
constexpr std::uint8_t left_tag = 'L';
constexpr std::uint8_t right_tag = 'R';
constexpr std::uint8_t has_size = 1;
constexpr std::uint8_t has_time = 2;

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

std::uint32_t crc32c(std::span<const std::uint8_t> bytes)
{
    static constexpr auto table = make_crc32c_table();
    std::uint32_t crc = 0xffffffffu;
    for (const auto byte : bytes)
        crc = (crc >> 8) ^ table[(crc ^ byte) & 0xffu];
    return crc ^ 0xffffffffu;
}

class Writer
{
public:
    template<std::unsigned_integral T>
    void integer(T value)
    {
        const auto offset = bytes_.size();
        ensure_room(sizeof(T));
        bytes_.resize(offset + sizeof(T));
        write_integer(offset, value);
    }

    void bytes(std::span<const std::uint8_t> value)
    {
        ensure_room(value.size());
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }

    void text(std::u8string_view value)
    {
        integer(static_cast<std::uint16_t>(value.size()));
        ensure_room(value.size());
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }

    std::size_t size() const { return bytes_.size(); }

    void finish_section(std::size_t length_offset)
    {
        const auto length = size() - length_offset - sizeof(std::uint32_t);
        write_integer(length_offset, static_cast<std::uint32_t>(length));
    }

    std::vector<std::uint8_t> finish()
    {
        integer(crc32c(bytes_));
        return std::move(bytes_);
    }

private:
    void ensure_room(std::size_t count) const
    {
        if (count > max_snapshot_bytes - bytes_.size())
            throw SnapshotFormatError("snapshot exceeds the 64 MiB limit");
    }

    template<std::unsigned_integral T>
    void write_integer(std::size_t offset, T value)
    {
        for (std::size_t i = 0; i < sizeof(T); ++i)
            bytes_[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
    }

    std::vector<std::uint8_t> bytes_;
};

class DecodedBudget
{
public:
    void charge(std::size_t bytes)
    {
        if (bytes > remaining_)
            throw SnapshotFormatError("snapshot exceeds the 128 MiB decoded inventory budget");
        remaining_ -= bytes;
    }

    void charge_text(std::size_t length) { charge(length + 1); }

private:
    std::size_t remaining_ = max_decoded_bytes;
};

class Reader
{
public:
    explicit Reader(std::span<const std::uint8_t> bytes) : remaining_(bytes) {}

    std::size_t remaining() const { return remaining_.size(); }

    std::span<const std::uint8_t> take(std::size_t count)
    {
        if (count > remaining())
            throw SnapshotFormatError("truncated snapshot or invalid length");
        const auto bytes = remaining_.first(count);
        remaining_ = remaining_.subspan(count);
        return bytes;
    }

    template<std::unsigned_integral T>
    T integer()
    {
        std::uint64_t result = 0;
        std::size_t shift = 0;
        for (const auto byte : take(sizeof(T)))
        {
            result |= static_cast<std::uint64_t>(byte) << shift;
            shift += 8;
        }
        return static_cast<T>(result);
    }

    std::span<const std::uint8_t> text(std::size_t max_bytes)
    {
        const auto length = integer<std::uint16_t>();
        if (length == 0 || length > max_bytes)
            throw SnapshotFormatError("invalid UTF-8 field length");
        return take(length);
    }

private:
    std::span<const std::uint8_t> remaining_;
};

bool valid_utf8(std::u8string_view text)
{
    std::size_t offset = 0;
    while (offset < text.size())
    {
        const auto lead = static_cast<std::uint32_t>(text[offset++]);
        if (lead == 0)
            return false;
        if (lead < 0x80)
            continue;

        int continuation;
        std::uint32_t minimum;
        std::uint32_t scalar;
        if (lead >= 0xc2 && lead <= 0xdf)
        {
            continuation = 1;
            minimum = 0x80;
            scalar = lead & 0x1f;
        }
        else if (lead >= 0xe0 && lead <= 0xef)
        {
            continuation = 2;
            minimum = 0x800;
            scalar = lead & 0x0f;
        }
        else if (lead >= 0xf0 && lead <= 0xf4)
        {
            continuation = 3;
            minimum = 0x10000;
            scalar = lead & 0x07;
        }
        else
        {
            return false;
        }

        for (int i = 0; i < continuation; ++i)
        {
            if (offset == text.size())
                return false;
            const auto byte = static_cast<std::uint32_t>(text[offset++]);
            if ((byte & 0xc0) != 0x80)
                return false;
            scalar = (scalar << 6) | (byte & 0x3f);
        }
        if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff))
            return false;
    }
    return true;
}

bool reserved_device_name(std::u8string_view component)
{
    auto stem = component.substr(0, component.find(u8'.'));
    const auto end = stem.find_last_not_of(u8' ');
    if (end == std::u8string_view::npos || end >= 7)
        return false;
    stem = stem.substr(0, end + 1);

    // COM/LPT followed by a superscript digit use two UTF-8 bytes for the digit.
    std::array<char8_t, 7> uppercase{};
    std::ranges::transform(stem, uppercase.begin(), [](char8_t ch)
    {
        return ch >= u8'a' && ch <= u8'z' ? static_cast<char8_t>(ch - u8'a' + u8'A') : ch;
    });
    const std::u8string_view name(uppercase.data(), stem.size());
    if (name == u8"CON" || name == u8"PRN" || name == u8"AUX" || name == u8"NUL"
        || name == u8"CONIN$" || name == u8"CONOUT$")
    {
        return true;
    }
    if (!name.starts_with(u8"COM") && !name.starts_with(u8"LPT"))
        return false;
    const auto digit = name.substr(3);
    return (digit.size() == 1 && digit[0] >= u8'1' && digit[0] <= u8'9')
        || digit == u8"\u00b9" || digit == u8"\u00b2" || digit == u8"\u00b3";
}

void validate_path_component(std::u8string_view component)
{
    if (component.empty() || component.size() > max_component_bytes || !valid_utf8(component))
        throw SnapshotFormatError("invalid UTF-8 path component or component length");

    if (component.back() == u8'.' || component.back() == u8' '
        || component.find_first_of(u8"<>:\"/\\|?*") != std::u8string_view::npos
        || std::ranges::any_of(component, [](char8_t ch) { return ch < 0x20 || ch == 0x7f; })
        || reserved_device_name(component))
    {
        throw SnapshotFormatError("path component is invalid or reserved on Windows or Linux");
    }
}

void validate_header(const PairId& id, std::uint64_t generation)
{
    if (std::ranges::all_of(id, [](std::uint8_t byte) { return byte == 0; }))
        throw SnapshotFormatError("pair ID must be nonzero");
    if (generation == 0)
        throw SnapshotFormatError("generation must be at least one");
}

void validate_binding(const RootBinding& binding)
{
    if (binding.location.empty() || binding.location.size() > max_binding_field_bytes
        || !valid_utf8(binding.location))
    {
        throw SnapshotFormatError("invalid root location");
    }
    if (binding.identity.empty() || binding.identity.size() > max_binding_field_bytes
        || !valid_utf8(binding.identity))
    {
        throw SnapshotFormatError("invalid root identity");
    }
}

std::uint8_t encode_type(EntryType type)
{
    switch (type)
    {
    case EntryType::regular_file: return 1;
    case EntryType::directory: return 2;
    case EntryType::symlink: return 3;
    case EntryType::other: return 4;
    case EntryType::reparse_point: return 5;
    }
    throw SnapshotFormatError("unknown entry type");
}

EntryType decode_type(std::uint8_t tag)
{
    switch (tag)
    {
    case 1: return EntryType::regular_file;
    case 2: return EntryType::directory;
    case 3: return EntryType::symlink;
    case 4: return EntryType::other;
    case 5: return EntryType::reparse_point;
    default: throw SnapshotFormatError("unknown entry type");
    }
}

void validate_entry(const SnapshotEntry& entry, const SnapshotEntry* previous)
{
    const auto& path = entry.relative_path;
    if (path.empty() || path.size() > max_components)
        throw SnapshotFormatError("invalid path component count");

    auto bytes = path.size() - 1;
    for (const auto& component : path)
    {
        validate_path_component(component);
        bytes += component.size();
    }
    if (bytes > max_path_bytes)
        throw SnapshotFormatError("relative path is too long");
    if (previous)
    {
        const auto& preceding_path = previous->relative_path;
        if (preceding_path >= path)
            throw SnapshotFormatError("duplicate or out-of-order relative path");

        // A path's descendants are contiguous in component order. If any
        // exist, the entry immediately following that path is a descendant.
        if (previous->type != EntryType::directory && preceding_path.size() < path.size()
            && std::equal(preceding_path.begin(), preceding_path.end(), path.begin()))
        {
            throw SnapshotFormatError("entry descends from a non-directory");
        }
    }

    if (entry.size && entry.type != EntryType::regular_file)
        throw SnapshotFormatError("file size is only valid for a regular file");
    if (entry.last_write_time)
    {
        if (entry.type == EntryType::symlink || entry.type == EntryType::reparse_point)
            throw SnapshotFormatError("modification time is invalid for an opaque link");
        if (entry.last_write_time->nanoseconds >= 1'000'000'000)
            throw SnapshotFormatError("timestamp fraction is out of range");
    }
}

void write_entry(Writer& writer, const SnapshotEntry& entry)
{
    writer.integer(static_cast<std::uint16_t>(entry.relative_path.size()));
    for (const auto& component : entry.relative_path)
        writer.text(component);

    writer.integer(encode_type(entry.type));
    const auto flags = (entry.size ? has_size : 0) | (entry.last_write_time ? has_time : 0);
    writer.integer(static_cast<std::uint8_t>(flags));
    if (entry.size)
        writer.integer(*entry.size);
    if (entry.last_write_time)
    {
        writer.integer(static_cast<std::uint64_t>(entry.last_write_time->seconds));
        writer.integer(entry.last_write_time->nanoseconds);
    }
}

SnapshotEntry read_entry(Reader& reader, DecodedBudget& budget)
{
    SnapshotEntry entry;
    const auto count = reader.integer<std::uint16_t>();
    if (count == 0 || count > max_components || count > reader.remaining() / 3)
        throw SnapshotFormatError("invalid path component count");

    budget.charge(count * component_charge);
    entry.relative_path.reserve(count);
    auto path_bytes = static_cast<std::size_t>(count - 1);
    for (std::uint16_t i = 0; i < count; ++i)
    {
        const auto component = reader.text(max_component_bytes);
        path_bytes += component.size();
        if (path_bytes > max_path_bytes)
            throw SnapshotFormatError("relative path is too long");
        budget.charge_text(component.size());
        entry.relative_path.emplace_back(component.begin(), component.end());
    }

    entry.type = decode_type(reader.integer<std::uint8_t>());
    const auto flags = reader.integer<std::uint8_t>();
    if ((flags & ~(has_size | has_time)) != 0)
        throw SnapshotFormatError("unknown metadata flag");
    if ((flags & has_size) != 0)
        entry.size = reader.integer<std::uint64_t>();
    if ((flags & has_time) != 0)
    {
        entry.last_write_time = SnapshotTime{
            static_cast<std::int64_t>(reader.integer<std::uint64_t>()),
            reader.integer<std::uint32_t>()
        };
    }
    return entry;
}

[[noreturn]] void entry_error(std::uint8_t side, std::size_t index, const SnapshotFormatError& error)
{
    const auto* label = side == left_tag ? "left" : "right";
    throw SnapshotFormatError(std::string(label) + " inventory entry "
        + std::to_string(index + 1) + ": " + error.what());
}

void write_section(Writer& writer, std::uint8_t side, const RootBinding& binding,
                   const Inventory& inventory, DecodedBudget& budget)
{
    validate_binding(binding);
    if (inventory.entries.size() > max_entries)
        throw SnapshotFormatError("too many inventory entries");

    budget.charge_text(binding.location.size());
    budget.charge_text(binding.identity.size());
    budget.charge(inventory.entries.size() * entry_charge);

    writer.integer(side);
    const auto length_offset = writer.size();
    writer.integer(std::uint32_t{0});
    writer.text(binding.location);
    writer.text(binding.identity);
    writer.integer(static_cast<std::uint32_t>(inventory.entries.size()));

    const SnapshotEntry* previous = nullptr;
    for (std::size_t i = 0; i < inventory.entries.size(); ++i)
    {
        const auto& entry = inventory.entries[i];
        try
        {
            validate_entry(entry, previous);
            budget.charge(entry.relative_path.size() * component_charge);
            for (const auto& component : entry.relative_path)
                budget.charge_text(component.size());
            write_entry(writer, entry);
        }
        catch (const SnapshotFormatError& error)
        {
            entry_error(side, i, error);
        }
        previous = &entry;
    }
    writer.finish_section(length_offset);
}

Inventory read_section(Reader& reader, std::uint8_t side, const RootBinding& expected_binding,
                       DecodedBudget& budget)
{
    if (reader.integer<std::uint8_t>() != side)
        throw SnapshotFormatError("unexpected snapshot section marker");
    const auto length = reader.integer<std::uint32_t>();
    Reader section(reader.take(length));

    const auto location = section.text(max_binding_field_bytes);
    const auto identity = section.text(max_binding_field_bytes);
    validate_binding(expected_binding);
    if (!std::ranges::equal(location, expected_binding.location)
        || !std::ranges::equal(identity, expected_binding.identity))
        throw SnapshotFormatError(side == left_tag ? "left root binding mismatch"
                                                   : "right root binding mismatch");

    const auto count = section.integer<std::uint32_t>();
    if (count > max_entries || count > section.remaining() / min_entry_bytes)
        throw SnapshotFormatError("invalid inventory entry count");

    // The verified binding will be copied into the returned snapshot.
    budget.charge_text(location.size());
    budget.charge_text(identity.size());
    budget.charge(count * entry_charge);
    Inventory inventory;
    inventory.entries.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        try
        {
            auto entry = read_entry(section, budget);
            validate_entry(entry, inventory.entries.empty() ? nullptr : &inventory.entries.back());
            inventory.entries.push_back(std::move(entry));
        }
        catch (const SnapshotFormatError& error)
        {
            entry_error(side, i, error);
        }
    }
    if (section.remaining() != 0)
        throw SnapshotFormatError("unexpected data at end of inventory section");
    return inventory;
}

} // namespace

std::vector<std::uint8_t> serialize_snapshot(const PairSnapshot& snapshot)
{
    validate_header(snapshot.pair.id, snapshot.generation);
    if (snapshot.pair.left.location == snapshot.pair.right.location)
        throw SnapshotFormatError("left and right root locations must differ");

    Writer writer;
    writer.bytes(magic);
    writer.integer(format_version);
    writer.bytes(snapshot.pair.id);
    writer.integer(snapshot.generation);
    DecodedBudget budget;
    write_section(writer, left_tag, snapshot.pair.left, snapshot.left, budget);
    write_section(writer, right_tag, snapshot.pair.right, snapshot.right, budget);
    return writer.finish();
}

PairSnapshot deserialize_snapshot(std::span<const std::uint8_t> bytes, const SyncPair& expected_pair,
                                  std::optional<std::uint64_t> expected_generation)
{
    if (bytes.size() > max_snapshot_bytes)
        throw SnapshotFormatError("snapshot exceeds the 64 MiB limit");
    if (bytes.size() < magic.size() + sizeof(format_version) + crc_bytes)
        throw SnapshotFormatError("truncated snapshot header or checksum");

    const auto payload = bytes.first(bytes.size() - crc_bytes);
    Reader reader(payload);
    if (!std::ranges::equal(reader.take(magic.size()), magic))
        throw SnapshotFormatError("invalid snapshot magic");
    if (reader.integer<std::uint32_t>() != format_version)
        throw SnapshotFormatError("unsupported snapshot format version");

    Reader trailer(bytes.last(crc_bytes));
    if (trailer.integer<std::uint32_t>() != crc32c(payload))
        throw SnapshotFormatError("snapshot CRC32C mismatch");

    PairId id;
    std::ranges::copy(reader.take(id.size()), id.begin());
    const auto generation = reader.integer<std::uint64_t>();
    validate_header(id, generation);
    if (id != expected_pair.id)
        throw SnapshotFormatError("snapshot belongs to a different pair");
    if (expected_generation && generation != *expected_generation)
        throw SnapshotFormatError("snapshot generation mismatch");
    if (expected_pair.left.location == expected_pair.right.location)
        throw SnapshotFormatError("left and right root locations must differ");

    DecodedBudget budget;
    auto left = read_section(reader, left_tag, expected_pair.left, budget);
    auto right = read_section(reader, right_tag, expected_pair.right, budget);
    if (reader.remaining() != 0)
        throw SnapshotFormatError("unexpected data after snapshot sections");
    return {expected_pair, generation, std::move(left), std::move(right)};
}

} // namespace synctoy
