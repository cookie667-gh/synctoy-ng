#pragma once

#include "synctoy/snapshot.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <system_error>
#include <variant>

namespace synctoy
{

struct Published
{
    std::uint64_t generation;
};

struct GenerationConflict
{
    std::optional<std::uint64_t> actual_generation;
};

struct PublicationUncertain
{
    std::error_code cause;
};

using PublishResult = std::variant<Published, GenerationConflict, PublicationUncertain>;

class SnapshotStore
{
public:
    explicit SnapshotStore(std::filesystem::path store_root);

    // Resolves the latest generation through CURRENT. Returns nullopt for an
    // uninitialized store and throws SnapshotFormatError for invalid data or I/O errors.
    [[nodiscard]] std::optional<PairSnapshot> load_latest(const SyncPair& expected_pair) const;

    // A missing expected generation requires an absent CURRENT. The candidate
    // must be generation 1 or the expected generation plus one.
    // Publication requires an existing local store (NTFS on Windows).
    // Other platforms only validate and report operation_not_supported on a match.
    [[nodiscard]] PublishResult publish(
        const PairSnapshot& snapshot,
        std::optional<std::uint64_t> expected_previous_generation) const;

private:
    std::filesystem::path store_root_;
};

} // namespace synctoy
