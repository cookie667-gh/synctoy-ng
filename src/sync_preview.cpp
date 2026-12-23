#include "synctoy/sync_preview.h"

#include "execution_preview.h"
#include "snapshot_path.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <iterator>
#include <map>
#include <set>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace synctoy
{
namespace fs = std::filesystem;
namespace
{

constexpr auto left = SyncSide::left;
constexpr auto right = SyncSide::right;
constexpr std::array sides{left, right};

constexpr std::size_t index(SyncSide side) { return static_cast<std::size_t>(side); }
constexpr SyncSide opposite(SyncSide side) { return side == left ? right : left; }

struct WorkEntry
{
    std::array<const SnapshotEntry*, 2> previous{};
    std::array<const FileEntry*, 2> current{};
    PreviewEntry preview{};

    const SideChange& change(SyncSide side) const { return side == left ? preview.left : preview.right; }
};

using Entries = std::map<fs::path, WorkEntry>;
using Paths = std::set<fs::path>;

bool root_path(const fs::path& path) { return path.empty() || path == "."; }

struct ScanEvidence
{
    const ScanResult& scan;
    Paths inspection_errors;
    Paths metadata_errors;
    Paths incomplete;

    ScanEvidence(const ScanResult& result, Entries& entries, SyncSide side)
        : scan(result)
    {
        for (const auto& entry : scan.entries)
        {
            auto& observed = entries[entry.relative_path].current[index(side)];
            if (observed)
                inspection_errors.insert(entry.relative_path);
            observed = &entry;
        }
        for (const auto& issue : scan.issues)
        {
            switch (issue.operation)
            {
            case ScanOperation::inspect_entry: inspection_errors.insert(issue.relative_path); break;
            case ScanOperation::read_file_size:
            case ScanOperation::read_last_write_time: metadata_errors.insert(issue.relative_path); break;
            case ScanOperation::open_directory:
            case ScanOperation::enumerate_directory: incomplete.insert(issue.relative_path); break;
            }
            if (!root_path(issue.relative_path))
                entries.try_emplace(issue.relative_path);
        }
        for (const auto& directory : scan.incomplete_directories)
        {
            incomplete.insert(directory);
            if (!root_path(directory))
                entries.try_emplace(directory);
        }
    }

    bool root_incomplete() const { return incomplete.contains(".") || incomplete.contains(fs::path{}); }

    ScanEntryState state(const Entries& entries, const fs::path& path, SyncSide side,
                         const FileEntry* observed) const
    {
        if (scan.root_error || root_path(path) || path.has_root_path()
            || inspection_errors.contains(".") || inspection_errors.contains(fs::path{})
            || metadata_errors.contains(path)
            || std::ranges::any_of(path, [](const fs::path& part) { return root_path(part) || part == ".."; }))
            return ScanEntryState::unknown;

        bool missing_unknown = root_incomplete();
        for (auto part = path; !part.empty(); part = part.parent_path())
        {
            if (inspection_errors.contains(part))
                return ScanEntryState::unknown;
            if (part != path)
            {
                const auto parent = entries.find(part);
                const auto* entry = parent == entries.end() ? nullptr : parent->second.current[index(side)];
                if (!entry && observed)
                    return ScanEntryState::unknown;
                if (entry && entry->type != EntryType::directory)
                {
                    if (observed || entry->type == EntryType::symlink
                        || entry->type == EntryType::reparse_point || entry->type == EntryType::other)
                        return ScanEntryState::unknown;
                }
            }
            if (!observed && incomplete.contains(part))
                missing_unknown = true;
        }
        if (observed)
            return ScanEntryState::present;
        return missing_unknown ? ScanEntryState::unknown : ScanEntryState::absent;
    }
};

fs::path native_path(const SnapshotEntry& entry)
{
    fs::path path;
    for (const auto& component : entry.relative_path)
        path /= fs::path(component);
    return path;
}

bool portable_path(const fs::path& path)
{
    if (path.empty() || path.has_root_path())
        return false;
    try
    {
        std::vector<std::u8string> components;
        for (const auto& part : path)
            components.push_back(part.u8string());
        detail::validate_snapshot_path(components);
        return true;
    }
    catch (const SnapshotFormatError&)
    {
        return false;
    }
    catch (const fs::filesystem_error&)
    {
        return false;
    }
}

struct AliasOrder
{
    bool operator()(const fs::path& lhs, const fs::path& rhs) const
    {
#ifdef _WIN32
        const auto result = CompareStringOrdinal(lhs.c_str(), -1, rhs.c_str(), -1, TRUE);
        if (result != 0)
            return result == CSTR_LESS_THAN;
#endif
        const auto fold = [](auto c)
        {
            return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
        };
        return std::lexicographical_compare(lhs.native().begin(), lhs.native().end(),
            rhs.native().begin(), rhs.native().end(), [&](auto a, auto b) { return fold(a) < fold(b); });
    }
};

Paths find_aliases(const Entries& entries)
{
    std::set<fs::path, AliasOrder> names;
    Paths aliases;
    Paths visited;
    for (const auto& [path, entry] : entries)
    {
        auto part = path;
        part.make_preferred();
        for (; !part.empty() && visited.insert(part).second; part = part.parent_path())
        {
            const auto [it, inserted] = names.insert(part);
            if (!inserted && *it != part)
            {
                aliases.insert(*it);
                aliases.insert(part);
            }
            if (part == part.parent_path())
                break;
        }
    }
    return aliases;
}

bool supported_type(EntryType type)
{
    return type == EntryType::regular_file || type == EntryType::directory;
}

template<class Clock>
auto to_system_seconds(std::chrono::time_point<Clock, std::chrono::seconds> time)
{
    if constexpr (requires { Clock::to_sys(time); })
        return Clock::to_sys(time);
    else
    {
        const auto utc = Clock::to_utc(time);
        using UtcClock = typename decltype(utc)::clock;
        return UtcClock::to_sys(utc);
    }
}

std::optional<SnapshotTime> snapshot_time(const FileEntry& entry)
{
    using namespace std::chrono;
    if (!entry.last_write_time)
        return std::nullopt;
    const auto duration = entry.last_write_time->time_since_epoch();
    // Convert whole seconds separately. Converting a native subsecond count
    // directly can overflow when the file clock and Unix epochs differ.
    constexpr auto safe_seconds = std::numeric_limits<std::int64_t>::max() / 2;
    const auto approximate = std::chrono::duration<long double>(duration).count();
    if (approximate <= -safe_seconds || approximate >= safe_seconds)
        return std::nullopt;
    auto whole = duration_cast<seconds>(duration);
    const auto remainder = duration - whole;
    auto fraction = duration_cast<nanoseconds>(remainder);
    if (fraction != remainder)
        return std::nullopt;
    if (fraction.count() < 0)
    {
        --whole;
        fraction += seconds{1};
    }
    const auto sys = to_system_seconds(file_time<seconds>(whole));
    return SnapshotTime{duration_cast<seconds>(sys.time_since_epoch()).count(),
                        static_cast<std::uint32_t>(fraction.count())};
}

ChangeKind compare_entry(ScanEntryState state, const SnapshotEntry* before, const FileEntry* now)
{
    if (state == ScanEntryState::unknown)
        return ChangeKind::unknown;
    if (!now)
        return before ? ChangeKind::deleted : ChangeKind::unchanged;
    if (!before)
        return ChangeKind::added;
    if (before->type != now->type)
        return ChangeKind::modified;
    if (now->type == EntryType::directory)
        return ChangeKind::unchanged;
    if (now->type != EntryType::regular_file)
        return ChangeKind::unknown;

    const auto time = snapshot_time(*now);
    if ((before->size && now->size && *before->size != *now->size)
        || (before->last_write_time && time && *before->last_write_time != *time))
        return ChangeKind::modified;
    if (!before->size || !now->size || !before->last_write_time || !time)
        return ChangeKind::unknown;
    return ChangeKind::unchanged;
}

SideChange compare_side(const ScanEvidence& evidence, const Entries& entries, const fs::path& path,
    const WorkEntry& entry, SyncSide side)
{
    const auto* before = entry.previous[index(side)];
    const auto* now = entry.current[index(side)];
    const auto state = evidence.state(entries, path, side, now);
    return {state, compare_entry(state, before, now),
        before ? std::optional{before->type} : std::nullopt, now ? std::optional{now->type} : std::nullopt};
}

void block(PreviewEntry& entry, PreviewReason reason)
{
    entry.status = PreviewStatus::blocked;
    entry.reason = reason;
    entry.operation.reset();
}

bool proposes(const PreviewEntry& preview, PreviewOperation operation, SyncSide target)
{
    return preview.operation && preview.operation->operation == operation && preview.operation->target == target;
}

bool removes(const PreviewEntry& preview, SyncSide target)
{
    return proposes(preview, PreviewOperation::remove_file, target)
        || proposes(preview, PreviewOperation::remove_empty_directory, target);
}

void propose(PreviewEntry& entry, PreviewOperation operation, SyncSide target)
{
    entry.status = PreviewStatus::proposed;
    entry.reason = PreviewReason::none;
    entry.operation = ProposedOperation{operation, target};
}

bool changed(ChangeKind change) { return change != ChangeKind::unchanged && change != ChangeKind::unknown; }

void decide(WorkEntry& entry, SyncMode mode)
{
    auto& preview = entry.preview;
    const auto& l = preview.left;
    const auto& r = preview.right;
    if (l.observed == ScanEntryState::unknown || r.observed == ScanEntryState::unknown)
        return block(preview, PreviewReason::unknown_scan);
    if (l.change == ChangeKind::unknown || r.change == ChangeKind::unknown)
    {
        const auto unsupported = [](const SideChange& side)
        {
            return side.change == ChangeKind::unknown && side.current_type && !supported_type(*side.current_type);
        };
        return block(preview, unsupported(l) || unsupported(r)
            ? PreviewReason::unsupported_type : PreviewReason::insufficient_metadata);
    }
    const bool left_changed = changed(l.change);
    const bool right_changed = changed(r.change);
    if (!left_changed && !right_changed)
        return;
    if (left_changed && right_changed)
    {
        if ((l.change == ChangeKind::deleted && r.change == ChangeKind::deleted)
            || (l.change == ChangeKind::added && r.change == ChangeKind::added
                && l.current_type == EntryType::directory && r.current_type == EntryType::directory))
            return;
        preview.status = PreviewStatus::conflict;
        preview.reason = PreviewReason::both_changed;
        return;
    }
    if (!left_changed && mode != SyncMode::synchronize)
    {
        preview.reason = PreviewReason::right_only;
        return;
    }

    const auto source = left_changed ? left : right;
    const auto target = opposite(source);
    const auto& from = entry.change(source);
    const auto& to = entry.change(target);
    if (from.change == ChangeKind::deleted)
    {
        if (mode == SyncMode::contribute)
        {
            preview.reason = PreviewReason::deletion_disabled;
            return;
        }
        if (!to.current_type)
            return;
        if (!supported_type(*from.previous_type) || !supported_type(*to.current_type))
            return block(preview, PreviewReason::unsupported_type);
        if (from.previous_type != to.current_type)
            return block(preview, PreviewReason::type_mismatch);
        propose(preview, to.current_type == EntryType::directory ? PreviewOperation::remove_empty_directory
                                                                 : PreviewOperation::remove_file, target);
        return;
    }

    if (!supported_type(*from.current_type) || (to.current_type && !supported_type(*to.current_type)))
        return block(preview, PreviewReason::unsupported_type);
    if (to.current_type && to.current_type != from.current_type)
        return block(preview, PreviewReason::type_mismatch);
    if (from.current_type == EntryType::directory)
    {
        if (!to.current_type)
            propose(preview, PreviewOperation::create_directory, target);
        return;
    }
    if (mode == SyncMode::contribute && to.current_type == EntryType::regular_file)
    {
        preview.reason = PreviewReason::contribute_preserves_existing;
        return;
    }
    const auto& file = *entry.current[index(source)];
    if (!file.size || !snapshot_time(file))
        return block(preview, PreviewReason::insufficient_metadata);
    propose(preview, PreviewOperation::copy_file, target);
}

void propose_missing_parents(Entries& entries)
{
    for (const auto& [path, entry] : entries)
    {
        if (!entry.preview.operation)
            continue;
        const auto target = entry.preview.operation->target;
        if (entry.change(target).observed != ScanEntryState::absent)
            continue;

        // A later addition may need a directory that was intentionally present
        // on only one side of the previous snapshot. Only proven absence with
        // no historical target permits an explicit new parent proposal.
        std::vector<PreviewEntry*> required;
        auto parent = path.parent_path();
        for (; !parent.empty(); parent = parent.parent_path())
        {
            const auto found = entries.find(parent);
            if (found == entries.end())
                break;
            auto& ancestor = found->second;
            auto& proposal = ancestor.preview;
            const auto& to = ancestor.change(target);
            if (proposal.status == PreviewStatus::blocked || proposal.status == PreviewStatus::conflict
                || removes(proposal, target))
                break;
            if (to.current_type == EntryType::directory || proposes(proposal, PreviewOperation::create_directory, target))
                continue;
            const auto& from = ancestor.change(opposite(target));
            if (proposal.status != PreviewStatus::no_action || from.current_type != EntryType::directory
                || from.observed != ScanEntryState::present || to.observed != ScanEntryState::absent
                || to.change != ChangeKind::unchanged || to.previous_type)
                break;
            required.push_back(&proposal);
        }
        if (parent.empty())
            for (auto* proposal : required)
                propose(*proposal, PreviewOperation::create_directory, target);
    }
}

bool unsafe_parent(const Entries& entries, const fs::path& path, const PreviewEntry& child)
{
    const auto target = child.operation->target;
    for (auto parent = path.parent_path(); !parent.empty(); parent = parent.parent_path())
    {
        const auto found = entries.find(parent);
        if (found == entries.end())
            return true;
        const auto& ancestor = found->second;
        if (ancestor.preview.status == PreviewStatus::blocked || ancestor.preview.status == PreviewStatus::conflict
            || (!removes(child, target) && removes(ancestor.preview, target)))
            return true;
        if (ancestor.change(target).observed != ScanEntryState::present
            || ancestor.change(target).current_type != EntryType::directory)
        {
            if (!proposes(ancestor.preview, PreviewOperation::create_directory, target))
                return true;
        }
    }
    return false;
}

void check_directory_removals(Entries& entries, const std::array<ScanEvidence, 2>& evidence)
{
    // Component order places descendants after their ancestors. Propagate
    // every remaining or unknown target entry to candidate directory removals.
    for (auto it = entries.rbegin(); it != entries.rend(); ++it)
    {
        const auto& [path, entry] = *it;
        for (const auto side : sides)
        {
            const bool incomplete = evidence[index(side)].incomplete.contains(path);
            if (incomplete && proposes(entry.preview, PreviewOperation::remove_empty_directory, side))
                block(it->second.preview, PreviewReason::directory_contents);
            if (!incomplete && (entry.change(side).observed == ScanEntryState::absent || removes(entry.preview, side)))
                continue;
            for (auto parent = path.parent_path(); !parent.empty(); parent = parent.parent_path())
            {
                if (auto found = entries.find(parent); found != entries.end()
                    && proposes(found->second.preview, PreviewOperation::remove_empty_directory, side))
                    block(found->second.preview, PreviewReason::directory_contents);
                if (parent == parent.parent_path())
                    break;
            }
        }
    }
}

PreviewReason unavailable_reason(const Entries& entries, const Entries::const_iterator& position, PreviewBackend backend)
{
    if (backend == PreviewBackend::read_only)
        return PreviewReason::read_only_backend;
    const auto& [path, entry] = *position;
    const auto& operation = *entry.preview.operation;
    if (operation.operation == PreviewOperation::remove_file)
        return PreviewReason::file_removal_unavailable;
    if (operation.operation != PreviewOperation::remove_empty_directory)
        return PreviewReason::none;
    if (backend != PreviewBackend::local_ntfs)
        return PreviewReason::directory_removal_unavailable;

    // The executor only removes directories that are already empty, even
    // when the logical comparison also calls for removing descendants.
    for (auto child = std::next(position); child != entries.end(); ++child)
    {
        const auto relative = child->first.lexically_relative(path);
        if (relative.empty() || *relative.begin() == "..")
            break;
        if (child->second.change(operation.target).observed != ScanEntryState::absent)
            return PreviewReason::directory_contents;
    }

    const auto parent = path.parent_path();
    if (!parent.empty())
    {
        const auto source_parent = entries.find(parent);
        if (source_parent == entries.end()
            || source_parent->second.change(opposite(operation.target)).current_type != EntryType::directory)
            return PreviewReason::missing_source_parent;
    }
    return PreviewReason::none;
}

PreviewScanDiagnostics diagnostics(const ScanResult& scan)
{
    return {scan.root_error, scan.issues, scan.incomplete_directories};
}

} // namespace

std::optional<SnapshotTime> detail::preview_timestamp(const FileEntry& entry)
{
    return snapshot_time(entry);
}

bool detail::is_installation_preview(const SyncPreview& preview)
{
    const auto complete = [](const PreviewScanDiagnostics& scan)
    {
        return !scan.root_error && scan.issues.empty() && scan.incomplete_directories.empty();
    };
    return complete(preview.left_scan) && complete(preview.right_scan)
        && std::ranges::all_of(preview.entries, [](const PreviewEntry& entry)
        {
            if (entry.status == PreviewStatus::blocked || entry.status == PreviewStatus::conflict
                || entry.left.change == ChangeKind::unknown || entry.right.change == ChangeKind::unknown)
                return false;
            if (entry.status == PreviewStatus::no_action)
                return !entry.operation;
            if (!entry.operation)
                return false;
            const auto left_target = entry.operation->target == SyncSide::left;
            const auto& source = left_target ? entry.right : entry.left;
            const auto& destination = left_target ? entry.left : entry.right;
            if (entry.operation->operation == PreviewOperation::remove_empty_directory)
                return source.observed == ScanEntryState::absent && source.change == ChangeKind::deleted
                    && destination.observed == ScanEntryState::present && destination.current_type == EntryType::directory;
            if (entry.operation->operation == PreviewOperation::create_directory)
                return source.observed == ScanEntryState::present && source.current_type == EntryType::directory
                    && destination.observed == ScanEntryState::absent;
            return entry.operation->operation == PreviewOperation::copy_file
                && source.observed == ScanEntryState::present && source.current_type == EntryType::regular_file
                && (destination.observed == ScanEntryState::absent
                    || (destination.observed == ScanEntryState::present
                        && destination.current_type == EntryType::regular_file));
        });
}

SyncPreview make_sync_preview(SyncMode mode, const ScanResult& left_scan, const ScanResult& right_scan,
    const PairSnapshot* baseline, PreviewBackend backend)
{
    if (mode != SyncMode::synchronize && mode != SyncMode::echo && mode != SyncMode::contribute)
        throw std::invalid_argument("invalid synchronization mode");
    Entries entries;
    if (baseline)
    {
        for (const auto& entry : baseline->left.entries)
            entries[native_path(entry)].previous[index(left)] = &entry;
        for (const auto& entry : baseline->right.entries)
            entries[native_path(entry)].previous[index(right)] = &entry;
    }

    const std::array evidence{ScanEvidence(left_scan, entries, left), ScanEvidence(right_scan, entries, right)};
    const auto aliases = find_aliases(entries);
    for (auto& [path, entry] : entries)
    {
        auto& preview = entry.preview;
        preview.left = compare_side(evidence[index(left)], entries, path, entry, left);
        preview.right = compare_side(evidence[index(right)], entries, path, entry, right);
        if (!portable_path(path))
        {
            block(preview, PreviewReason::unsupported_path);
            continue;
        }
        auto part = path;
        while (!part.empty() && !aliases.contains(part))
            part = part.parent_path();
        if (!part.empty())
            block(preview, PreviewReason::name_collision);
        else
            decide(entry, mode);
    }

    propose_missing_parents(entries);
    for (auto& [path, entry] : entries)
        if (entry.preview.operation && unsafe_parent(entries, path, entry.preview))
            block(entry.preview, PreviewReason::unsafe_ancestor);

    check_directory_removals(entries, evidence);
    for (auto& [path, entry] : entries)
        if (entry.preview.operation && unsafe_parent(entries, path, entry.preview))
            block(entry.preview, PreviewReason::unsafe_ancestor);

    for (auto it = entries.begin(); it != entries.end(); ++it)
    {
        auto& entry = it->second.preview;
        if (!entry.operation)
            continue;
        const auto reason = unavailable_reason(entries, it, backend);
        if (reason != PreviewReason::none)
        {
            entry.unavailable_operation = entry.operation;
            block(entry, reason);
        }
    }

    SyncPreview preview{baseline ? std::optional{baseline->generation} : std::nullopt,
        diagnostics(left_scan), diagnostics(right_scan), {}};
    for (auto& [path, entry] : entries)
    {
        auto& item = entry.preview;
        // Unavailable ancestor operations must not leave runnable descendants.
        if (item.operation && unsafe_parent(entries, path, item))
            block(item, PreviewReason::unsafe_ancestor);
        if (item.status != PreviewStatus::no_action || item.left.change != ChangeKind::unchanged
            || item.right.change != ChangeKind::unchanged)
        {
            item.relative_path = path;
            preview.entries.push_back(std::move(item));
        }
    }
    return preview;
}

} // namespace synctoy
