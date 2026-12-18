#pragma once

#include "synctoy/snapshot.h"

#include <filesystem>

namespace synctoy
{

class SnapshotStore
{
public:
    explicit SnapshotStore(std::filesystem::path store_root);

    // Resolves the latest generation through CURRENT. Returns nullopt for an
    // uninitialized store and throws SnapshotFormatError for invalid data or I/O errors.
    [[nodiscard]] std::optional<PairSnapshot> load_latest(const SyncPair& expected_pair) const;

private:
    std::filesystem::path store_root_;
};

} // namespace synctoy
