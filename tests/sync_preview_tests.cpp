#include "synctoy/sync_preview.h"
#include "synctoy/snapshot_store.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <ranges>
#include <string_view>
#include <utility>

namespace
{
namespace fs = std::filesystem;
using namespace synctoy;
using namespace std::chrono;

constexpr auto sync = SyncMode::synchronize;
constexpr auto echo = SyncMode::echo;
constexpr auto contribute = SyncMode::contribute;
constexpr auto left = SyncSide::left;
constexpr auto right = SyncSide::right;
constexpr auto regular = EntryType::regular_file;
constexpr auto directory = EntryType::directory;
constexpr auto link = EntryType::symlink;
const auto denied = std::make_error_code(std::errc::permission_denied);
const SyncPair pair{{1}, {u8"/left", u8"left-id"}, {u8"/right", u8"right-id"}};

void check(bool condition, std::string_view message)
{
    if (!condition)
        throw std::runtime_error(std::string(message));
}

template<class Clock = file_clock>
fs::file_time_type native_time(std::int64_t sec, unsigned millis = 0)
{
    const auto sys = sys_time<milliseconds>{seconds{sec} + milliseconds{millis}};
    if constexpr (requires { Clock::from_sys(sys); })
        return time_point_cast<fs::file_time_type::duration>(Clock::from_sys(sys));
#ifdef _MSC_VER
    else
        return time_point_cast<fs::file_time_type::duration>(Clock::from_utc(utc_clock::from_sys(sys)));
#endif
}

FileEntry observed(fs::path path, EntryType type = regular, std::uint64_t size = 10,
                   std::int64_t sec = 5, unsigned millis = 0)
{
    return {std::move(path), type, type == regular ? std::optional<std::uintmax_t>{size} : std::nullopt,
        type == regular || type == directory ? std::optional{native_time(sec, millis)} : std::nullopt};
}

SnapshotEntry saved(const fs::path& path, EntryType type = regular, std::uint64_t size = 10,
                    std::int64_t sec = 5, unsigned millis = 0)
{
    SnapshotEntry entry;
    for (const auto& part : path)
        entry.relative_path.push_back(part.u8string());
    entry.type = type;
    if (type == regular)
        entry.size = size;
    if (type == regular || type == directory)
        entry.last_write_time = SnapshotTime{sec, millis * 1'000'000};
    return entry;
}

PairSnapshot history(std::initializer_list<SnapshotEntry> l, std::initializer_list<SnapshotEntry> r)
{
    PairSnapshot snapshot{pair, 7, {{l}}, {{r}}};
    std::ranges::sort(snapshot.left.entries, {}, &SnapshotEntry::relative_path);
    std::ranges::sort(snapshot.right.entries, {}, &SnapshotEntry::relative_path);
    return snapshot;
}

ScanResult scan(std::initializer_list<FileEntry> entries) { return {{entries}, {}, {}, {}}; }

const PreviewEntry& row(const SyncPreview& preview, const fs::path& path)
{
    const auto found = std::ranges::find(preview.entries, path, &PreviewEntry::relative_path);
    if (found == preview.entries.end())
        throw std::runtime_error("missing preview entry: " + path.string());
    return *found;
}

void operation(const SyncPreview& preview, const fs::path& path, PreviewOperation action, SyncSide target)
{
    const auto& entry = row(preview, path);
    check(entry.status == PreviewStatus::proposed && entry.operation
        && entry.operation->operation == action && entry.operation->target == target,
        "unexpected operation for " + path.string());
}

void result(const SyncPreview& preview, const fs::path& path, PreviewStatus status, PreviewReason reason)
{
    const auto& entry = row(preview, path);
    check(entry.status == status && entry.reason == reason && !entry.operation,
        "unexpected status or reason for " + path.string());
}

void unavailable(const SyncPreview& preview, const fs::path& path, PreviewOperation action, SyncSide target,
    PreviewReason reason)
{
    result(preview, path, PreviewStatus::blocked, reason);
    const auto& entry = row(preview, path);
    check(entry.unavailable_operation && entry.unavailable_operation->operation == action
        && entry.unavailable_operation->target == target, "unavailable action lost its intended direction");
}

void test_change_modes()
{
    const auto baseline = history(
        {saved("changed"), saved("left-deleted"), saved("right-deleted"), saved("right-modified")},
        {saved("changed"), saved("left-deleted"), saved("right-deleted"), saved("right-modified")});
    const auto l = scan({observed("changed", regular, 11), observed("right-deleted"), observed("left-new"),
        observed("right-modified")});
    const auto r = scan({observed("changed"), observed("left-deleted"), observed("right-new"),
        observed("right-modified", regular, 12)});
    for (const auto mode : {sync, echo, contribute})
    {
        const auto preview = make_sync_preview(mode, l, r, &baseline);
        check(preview.baseline_generation == 7, "generation missing");
        check(row(preview, "changed").left.change == ChangeKind::modified
            && row(preview, "changed").right.change == ChangeKind::unchanged, "wrong modification");
        check(row(preview, "left-deleted").left.change == ChangeKind::deleted
            && row(preview, "right-deleted").right.change == ChangeKind::deleted, "wrong deletion");
        check(row(preview, "left-new").left.change == ChangeKind::added
            && row(preview, "right-new").right.change == ChangeKind::added, "wrong additions");
        if (mode == contribute)
            result(preview, "changed", PreviewStatus::no_action, PreviewReason::contribute_preserves_existing);
        else
            operation(preview, "changed", PreviewOperation::copy_file, right);
        operation(preview, "left-new", PreviewOperation::copy_file, right);
        if (mode == contribute)
            result(preview, "left-deleted", PreviewStatus::no_action, PreviewReason::deletion_disabled);
        else
            unavailable(preview, "left-deleted", PreviewOperation::remove_file, right, PreviewReason::file_removal_unavailable);
        if (mode == sync)
        {
            operation(preview, "right-new", PreviewOperation::copy_file, left);
            unavailable(preview, "right-deleted", PreviewOperation::remove_file, left, PreviewReason::file_removal_unavailable);
            operation(preview, "right-modified", PreviewOperation::copy_file, left);
        }
        else
        {
            result(preview, "right-deleted", PreviewStatus::no_action, PreviewReason::right_only);
            result(preview, "right-new", PreviewStatus::no_action, PreviewReason::right_only);
            result(preview, "right-modified", PreviewStatus::no_action, PreviewReason::right_only);
        }
    }
}

void test_both_changed()
{
    const auto baseline = history({saved("edit"), saved("edit-delete"), saved("deleted")},
        {saved("edit"), saved("edit-delete"), saved("deleted")});
    const auto l = scan({observed("edit", regular, 15), observed("edit-delete", regular, 16), observed("added")});
    const auto r = scan({observed("edit", regular, 15), observed("added")});
    for (const auto mode : {sync, echo, contribute})
    {
        const auto preview = make_sync_preview(mode, l, r, &baseline);
        for (const auto path : {"edit", "edit-delete", "added"})
            result(preview, path, PreviewStatus::conflict, PreviewReason::both_changed);
        check(row(preview, "edit-delete").right.change == ChangeKind::deleted, "delete side missing");
        check(row(preview, "deleted").left.change == ChangeKind::deleted
            && row(preview, "deleted").right.change == ChangeKind::deleted, "both deletions were lost");
        result(preview, "deleted", PreviewStatus::no_action, PreviewReason::none);
    }
}

void test_first_run()
{
    const auto l = scan({observed("left-only"), observed("shared"), observed("dir", directory),
        observed("dir/child")});
    const auto r = scan({observed("right-only"), observed("shared"), observed("dir", directory)});
    for (const auto mode : {sync, echo, contribute})
    {
        const auto preview = make_sync_preview(mode, l, r);
        check(!preview.baseline_generation, "first run obtained historical generation");
        for (const auto& entry : preview.entries)
            check(entry.left.change != ChangeKind::deleted && entry.right.change != ChangeKind::deleted,
                "first run inferred a deletion");
        operation(preview, "left-only", PreviewOperation::copy_file, right);
        operation(preview, "dir/child", PreviewOperation::copy_file, right);
        result(preview, "dir", PreviewStatus::no_action, PreviewReason::none);
        result(preview, "shared", PreviewStatus::conflict, PreviewReason::both_changed);
        if (mode == sync)
            operation(preview, "right-only", PreviewOperation::copy_file, left);
        else
            result(preview, "right-only", PreviewStatus::no_action, PreviewReason::right_only);
    }
}

void test_scan_failures()
{
    const auto baseline = history({saved("bad", directory), saved("bad/old"), saved("ok"),
        saved("meta"), saved("invisible"), saved("linkdir", directory), saved("linkdir/child")},
        {saved("bad", directory), saved("bad/old"), saved("ok"), saved("meta"), saved("invisible"),
         saved("linkdir", directory), saved("linkdir/child")});
    auto l = scan({observed("bad", directory), observed("bad/new"), observed("meta"),
        observed("linkdir", link)});
    l.issues = {{"bad", ScanOperation::enumerate_directory, denied},
        {"meta", ScanOperation::read_file_size, denied},
        {"invisible", ScanOperation::inspect_entry, denied},
        {"omitted", ScanOperation::inspect_entry, denied}};
    l.incomplete_directories = {"bad"};
    const auto r = scan({observed("bad", directory), observed("bad/old"), observed("ok"), observed("meta"),
        observed("invisible"), observed("linkdir", directory), observed("linkdir/child")});
    const auto preview = make_sync_preview(sync, l, r, &baseline);
    check(preview.left_scan.issues.size() == 4 && preview.left_scan.incomplete_directories == l.incomplete_directories,
        "scan diagnostics lost");
    for (const auto path : {"bad/old", "meta", "invisible", "omitted", "linkdir/child"})
    {
        check(row(preview, path).left.change == ChangeKind::unknown
            && row(preview, path).left.observed == l.entry_state(path), "unknown evidence was misclassified");
        result(preview, path, PreviewStatus::blocked, PreviewReason::unknown_scan);
    }
    unavailable(preview, "ok", PreviewOperation::remove_file, right, PreviewReason::file_removal_unavailable);
    operation(preview, "bad/new", PreviewOperation::copy_file, right);
    result(preview, "linkdir", PreviewStatus::blocked, PreviewReason::unsupported_type);

    ScanResult root_failure;
    root_failure.root_error = denied;
    const auto failed = make_sync_preview(echo, root_failure, r, &baseline);
    check(failed.left_scan.root_error == denied, "root failure not exposed");
    for (const auto& entry : failed.entries)
        check(entry.left.change == ChangeKind::unknown && !entry.operation, "root failure produced an action");
    const auto empty_failed = make_sync_preview(sync, scan({}), root_failure);
    check(empty_failed.entries.empty() && empty_failed.right_scan.root_error == denied, "empty root failure was lost");

    auto target_incomplete = scan({});
    target_incomplete.incomplete_directories = {"."};
    const auto uncertain_target = make_sync_preview(contribute, scan({observed("new")}), target_incomplete);
    result(uncertain_target, "new", PreviewStatus::blocked, PreviewReason::unknown_scan);

    auto duplicates = scan({observed("ok"), observed("ok", regular, 12)});
    const auto repeated = make_sync_preview(sync, duplicates, r, &baseline);
    result(repeated, "ok", PreviewStatus::blocked, PreviewReason::unknown_scan);

    const auto missing_parent = make_sync_preview(sync, scan({observed("omitted/new")}),
        scan({observed("omitted", directory)}));
    result(missing_parent, "omitted/new", PreviewStatus::blocked, PreviewReason::unknown_scan);
}

void test_metadata_and_types()
{
    auto missing = saved("limited");
    missing.last_write_time.reset();
    const auto baseline = history({saved("time", regular, 10, -1, 750), missing,
        saved("dir", directory)}, {saved("time", regular, 10, -1, 750), missing, saved("dir", directory)});
    const auto r = scan({observed("time", regular, 10, -1, 750), observed("limited"), observed("dir", directory)});
    const auto l = scan({observed("time", regular, 10, -1, 751), observed("limited"),
        observed("dir", directory, 0, 100)});
    const auto preview = make_sync_preview(sync, l, r, &baseline);
    check(row(preview, "time").right.change == ChangeKind::unchanged, "pre-epoch time comparison failed");
    operation(preview, "time", PreviewOperation::copy_file, right);
    result(preview, "limited", PreviewStatus::blocked, PreviewReason::insufficient_metadata);
    check(preview.entries.size() == 2, "directory timestamp caused a modification");

    const auto before = history({saved("switch", directory), saved("switch/child")},
        {saved("switch", directory), saved("switch/child")});
    const auto type_changed = make_sync_preview(echo, scan({observed("switch")}),
        scan({observed("switch", directory), observed("switch/child")}), &before);
    check(row(type_changed, "switch").left.change == ChangeKind::modified, "type change hidden");
    result(type_changed, "switch", PreviewStatus::blocked, PreviewReason::type_mismatch);
    result(type_changed, "switch/child", PreviewStatus::blocked, PreviewReason::unsafe_ancestor);

    const auto special = make_sync_preview(echo, scan({observed("link", link)}), scan({}));
    check(row(special, "link").left.change == ChangeKind::added, "opaque entry was not inventoried");
    result(special, "link", PreviewStatus::blocked, PreviewReason::unsupported_type);
}

void test_directory_operations()
{
    const auto tree = {observed("tree", directory), observed("tree/child"), observed("tree/sub", directory),
        observed("tree/sub/leaf")};
    const auto created = make_sync_preview(contribute, scan(tree), scan({}));
    operation(created, "tree", PreviewOperation::create_directory, right);
    operation(created, "tree/sub", PreviewOperation::create_directory, right);
    operation(created, "tree/sub/leaf", PreviewOperation::copy_file, right);

    const auto old = {saved("tree", directory), saved("tree/child"), saved("tree/sub", directory),
        saved("tree/sub/leaf")};
    const auto baseline = history(old, old);
    const auto deleted = make_sync_preview(echo, scan({}), scan(tree), &baseline, PreviewBackend::local_ntfs);
    unavailable(deleted, "tree", PreviewOperation::remove_empty_directory, right, PreviewReason::directory_contents);
    unavailable(deleted, "tree/sub", PreviewOperation::remove_empty_directory, right, PreviewReason::directory_contents);
    unavailable(deleted, "tree/child", PreviewOperation::remove_file, right, PreviewReason::file_removal_unavailable);
    unavailable(deleted, "tree/sub/leaf", PreviewOperation::remove_file, right, PreviewReason::file_removal_unavailable);

    auto incomplete = scan(tree);
    incomplete.incomplete_directories = {"tree/sub"};
    const auto blocked = make_sync_preview(echo, scan({}), incomplete, &baseline);
    result(blocked, "tree", PreviewStatus::blocked, PreviewReason::directory_contents);
    result(blocked, "tree/child", PreviewStatus::blocked, PreviewReason::unsafe_ancestor);

    auto with_addition = scan(tree);
    with_addition.entries.push_back(observed("tree/retained"));
    const auto retained = make_sync_preview(echo, scan({}), with_addition, &baseline);
    result(retained, "tree", PreviewStatus::blocked, PreviewReason::directory_contents);
    result(retained, "tree/sub/leaf", PreviewStatus::blocked, PreviewReason::unsafe_ancestor);
    result(retained, "tree/retained", PreviewStatus::no_action, PreviewReason::right_only);

    auto edited = scan(tree);
    edited.entries[1].size = 20;
    const auto concurrent = make_sync_preview(echo, scan({}), edited, &baseline);
    result(concurrent, "tree", PreviewStatus::blocked, PreviewReason::directory_contents);
    result(concurrent, "tree/child", PreviewStatus::conflict, PreviewReason::both_changed);
    result(concurrent, "tree/sub/leaf", PreviewStatus::blocked, PreviewReason::unsafe_ancestor);

    const auto different_baselines = history(old, {saved("tree", directory), saved("tree/right-only")});
    const auto drift = make_sync_preview(echo, scan({}), scan({observed("tree", directory),
        observed("tree/right-only")}), &different_baselines);
    result(drift, "tree", PreviewStatus::blocked, PreviewReason::directory_contents);
}

void test_execution_capabilities_and_required_parents()
{
    const auto empty = history({saved("empty", directory)}, {saved("empty", directory)});
    const auto present = scan({observed("empty", directory)});
    const auto gone = scan({});
    auto ntfs = make_sync_preview(echo, gone, present, &empty, PreviewBackend::local_ntfs);
    operation(ntfs, "empty", PreviewOperation::remove_empty_directory, right);
    ntfs = make_sync_preview(sync, present, gone, &empty, PreviewBackend::local_ntfs);
    operation(ntfs, "empty", PreviewOperation::remove_empty_directory, left);
    const auto linux_preview = make_sync_preview(echo, gone, present, &empty, PreviewBackend::local_linux);
    unavailable(linux_preview, "empty", PreviewOperation::remove_empty_directory, right, PreviewReason::directory_removal_unavailable);

    const auto remote = make_sync_preview(echo, scan({observed("new")}), gone, nullptr, PreviewBackend::read_only);
    unavailable(remote, "new", PreviewOperation::copy_file, right, PreviewReason::read_only_backend);

    // Directories known to be one-sided in the previous generation become
    // explicit parents for a newly proposed descendant.
    const auto previously_one_sided = history({saved("modified")}, {});
    const auto contribute_modified = make_sync_preview(contribute, scan({observed("modified", regular, 11)}),
        gone, &previously_one_sided);
    operation(contribute_modified, "modified", PreviewOperation::copy_file, right);

    const auto old = history({saved("parent", directory), saved("parent/child", directory)}, {});
    const auto added = scan({observed("parent", directory), observed("parent/child", directory),
        observed("parent/child/new")});
    for (const auto mode : {sync, echo, contribute})
    {
        const auto plan = make_sync_preview(mode, added, gone, &old);
        operation(plan, "parent", PreviewOperation::create_directory, right);
        operation(plan, "parent/child", PreviewOperation::create_directory, right);
        operation(plan, "parent/child/new", PreviewOperation::copy_file, right);
    }
    const auto past_target = history({saved("parent", directory)}, {saved("parent", directory)});
    const auto deleted = make_sync_preview(contribute, added, gone, &past_target);
    result(deleted, "parent", PreviewStatus::no_action, PreviewReason::right_only);
    result(deleted, "parent/child/new", PreviewStatus::blocked, PreviewReason::unsafe_ancestor);

    const auto old_nested = history({saved("parent", directory), saved("parent/empty", directory)},
        {saved("parent", directory), saved("parent/empty", directory)});
    const auto nested = make_sync_preview(echo, gone, scan({observed("parent", directory),
        observed("parent/empty", directory)}), &old_nested, PreviewBackend::local_ntfs);
    unavailable(nested, "parent", PreviewOperation::remove_empty_directory, right, PreviewReason::directory_contents);
    unavailable(nested, "parent/empty", PreviewOperation::remove_empty_directory, right, PreviewReason::missing_source_parent);
}

void test_path_safety()
{
    const auto baseline = history({saved("Name")}, {saved("Name")});
    const auto preview = make_sync_preview(echo, scan({observed("name"), observed("CON")}),
        scan({observed("Name")}), &baseline);
    result(preview, "Name", PreviewStatus::blocked, PreviewReason::name_collision);
    result(preview, "name", PreviewStatus::blocked, PreviewReason::name_collision);
    result(preview, "CON", PreviewStatus::blocked, PreviewReason::unsupported_path);

    const auto implicit = history({saved("Root/old")}, {saved("Root/old")});
    const auto implicit_alias = make_sync_preview(sync, scan({observed("root", directory), observed("root/new")}),
        scan({observed("Root", directory), observed("Root/old")}), &implicit);
    result(implicit_alias, "root/new", PreviewStatus::blocked, PreviewReason::name_collision);
    result(implicit_alias, "Root/old", PreviewStatus::blocked, PreviewReason::name_collision);

    const fs::path unicode(u8"\u00dcberblick.txt");
    const auto unicode_baseline = history({saved(unicode)}, {saved(unicode)});
    const auto unicode_edit = make_sync_preview(echo, scan({observed(unicode, regular, 11)}),
        scan({observed(unicode)}), &unicode_baseline);
    operation(unicode_edit, unicode, PreviewOperation::copy_file, right);
}

void test_real_scans_and_loaded_snapshot()
{
    const auto path = fs::temp_directory_path() / ("synctoy-preview-test-"
        + std::to_string(steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(path), "could not claim fixture directory");
    struct Cleanup
    {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{path};

    for (const auto side : {"left", "right", "store"})
        fs::create_directory(path / side);
    const auto snapshot = history({saved("file")}, {saved("file")});
    const SnapshotStore store(path / "store");
#if defined(__linux__) || defined(_WIN32)
    const auto published = store.publish({pair, 1, snapshot.left, snapshot.right}, std::nullopt);
    check(std::holds_alternative<Published>(published), "could not publish fixture snapshot");
    const auto baseline = store.load_latest(pair);
#else
    const auto baseline = std::optional{deserialize_snapshot(serialize_snapshot(snapshot), pair)};
#endif
    check(baseline.has_value(), "could not load fixture snapshot");
    const auto left_file = path / "left" / "file";
    const auto right_file = path / "right" / "file";
    std::ofstream(left_file) << "longer than saved";
    std::ofstream(right_file) << "0123456789";
    fs::last_write_time(left_file, native_time(5));
    fs::last_write_time(right_file, native_time(5));

    const auto preview = make_sync_preview(sync, scan_directory(path / "left"),
        scan_directory(path / "right"), &*baseline);
    operation(preview, "file", PreviewOperation::copy_file, right);
    check(fs::file_size(left_file) > 10 && fs::file_size(right_file) == 10, "preview wrote to the fixture");
#if defined(__linux__) || defined(_WIN32)
    check(store.load_latest(pair) == baseline, "preview published a new baseline");
#endif
}

void make_cli_fixture()
{
    const SyncPair cli_pair{{0xaa}, {u8"left root", u8"left:stable"}, {u8"right root", u8"right:stable"}};
    for (const auto* root : {"left root", "right root", "store"})
        check(fs::create_directory(root), "could not create CLI fixture directory");
    fs::create_directory("left root/denied");
    fs::create_directory("right root/denied");

    const auto write = [](const fs::path& path, std::string_view contents)
    {
        std::ofstream out(path);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << contents;
        out.close();
        fs::last_write_time(path, native_time(5));
    };
    write("left root/conflict.txt", "left changed");
    write("right root/conflict.txt", "right changed");
    write("left root/new left.txt", "proposal");
    write("right root/new right.txt", "proposal");
    write("right root/old.txt", "0123456789");
    write("left root/denied/old.txt", "0123456789");
    write("right root/denied/old.txt", "0123456789");

    const auto entries = {saved("conflict.txt"), saved("denied", directory), saved("denied/old.txt"), saved("old.txt")};
    const auto before = history(entries, entries);
    const auto result = SnapshotStore("store").publish({cli_pair, 1, before.left, before.right}, std::nullopt);
    check(std::holds_alternative<Published>(result), "could not publish CLI fixture");
}

} // namespace

int main(int argc, char* argv[])
{
    if (argc == 2 && std::string_view(argv[1]) == "--cli-fixture")
    {
        try
        {
            make_cli_fixture();
            return 0;
        }
        catch (const std::exception& error)
        {
            std::cerr << "Cannot prepare CLI fixture: " << error.what() << '\n';
            return 1;
        }
    }

    const std::pair<const char*, void (*)()> tests[]{
        {"change classification and modes", test_change_modes},
        {"concurrent changes", test_both_changed},
        {"first run", test_first_run},
        {"scan failures and known siblings", test_scan_failures},
        {"metadata and type changes", test_metadata_and_types},
        {"directory operations and blocked subtrees", test_directory_operations},
        {"execution capabilities and required parents", test_execution_capabilities_and_required_parents},
        {"unsafe paths and aliases", test_path_safety},
        {"real scans and persisted baseline", test_real_scans_and_loaded_snapshot},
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
