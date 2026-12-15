#include "synctoy/directory_scanner.h"

#include "directory_scanner_test_access.h"

#include <algorithm>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace
{
namespace fs = std::filesystem;
using synctoy::ScanEntryState;
using synctoy::ScanOperation;
using synctoy::ScanResult;

bool check(bool success, const char* message)
{
    std::cout << (success ? "PASS: " : "FAIL: ") << message << '\n';
    return success;
}

bool has_issue(const ScanResult& result, ScanOperation operation,
               const fs::path& path, std::errc error)
{
    return std::ranges::any_of(result.issues, [&](const auto& issue)
    {
        return issue.operation == operation && issue.relative_path == path
            && issue.error == error;
    });
}

class TemporaryDirectory
{
public:
    TemporaryDirectory()
    {
        const auto id =
            std::chrono::steady_clock::now()
                .time_since_epoch()
                .count();

        path_ = fs::canonical(fs::temp_directory_path())
            / ("synctoy-ng-test-" + std::to_string(id));

        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory()
    {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path& path() const
    {
        return path_;
    }

private:
    std::filesystem::path path_;
};

bool test_empty_directory()
{
    TemporaryDirectory directory;

    const auto result =
        synctoy::scan_directory(directory.path());

    if (result.root_error || !result.complete()
        || !result.entries.empty()
        || result.entry_state("missing") != ScanEntryState::absent
        || result.entry_state(directory.path()) != ScanEntryState::unknown
        || result.entry_state("../missing") != ScanEntryState::unknown
        || result.entry_state(".") != ScanEntryState::unknown)
    {
        std::cerr << "FAIL: empty directory scan\n";
        return false;
    }

    std::cout << "PASS: empty directory scan\n";
    return true;
}

bool test_missing_root()
{
    TemporaryDirectory directory;

    const auto missing = directory.path() / "missing";

    const auto result =
        synctoy::scan_directory(missing);

    if (!result.root_error || !result.entries.empty()
        || result.entry_state("missing") != ScanEntryState::unknown)
    {
        std::cerr << "FAIL: missing root directory\n";
        return false;
    }

    std::cout << "PASS: missing root directory\n";
    return true;
}

bool test_file_as_root()
{
    TemporaryDirectory directory;

    const auto file_path = directory.path() / "Datei.txt";

    {
        std::ofstream file(file_path);
        file << "Test";
    }

    const auto result =
        synctoy::scan_directory(file_path);

    if (!result.root_error || !result.entries.empty())
    {
        std::cerr << "FAIL: file used as root directory\n";
        return false;
    }

    std::cout << "PASS: file used as root directory\n";
    return true;
}
bool test_file_symlink()
{
    TemporaryDirectory directory;

    const auto target = directory.path() / "Zieldatei.txt";
    const auto link = directory.path() / "Datei_Link.txt";

    {
        std::ofstream file(target);
        file << "Symlink-Test";
    }

    std::error_code ec;
    std::filesystem::create_symlink(target.filename(), link, ec);

    if (ec)
    {
        std::cout << "SKIP: file symlink test ("
                  << ec.message() << ")\n";
        return true;
    }

    const auto result =
        synctoy::scan_directory(directory.path());

    if (result.root_error || !result.complete())
    {
        std::cerr << "FAIL: file symlink scan incomplete\n";
        return false;
    }

    if (result.entries.size() != 2)
    {
        std::cerr << "FAIL: unexpected number of entries in symlink test\n";
        return false;
    }

    const synctoy::FileEntry* target_entry = nullptr;
    const synctoy::FileEntry* link_entry = nullptr;

    for (const auto& entry : result.entries)
    {
        if (entry.relative_path == "Zieldatei.txt")
            target_entry = &entry;

        if (entry.relative_path == "Datei_Link.txt")
            link_entry = &entry;
    }

    if (!target_entry
        || target_entry->type != synctoy::EntryType::regular_file)
    {
        std::cerr << "FAIL: symlink target not found as regular file\n";
        return false;
    }

    if (!link_entry
        || link_entry->type != synctoy::EntryType::symlink
        || link_entry->size
        || link_entry->last_write_time)
    {
        std::cerr << "FAIL: symlink not handled as independent entry\n";
        return false;
    }

    std::cout << "PASS: file symlink is not followed\n";
    return true;
}
bool test_directory_symlink()
{
    TemporaryDirectory directory;

    const auto target = directory.path() / "Zielverzeichnis";
    const auto link = directory.path() / "Verzeichnis_Link";

    std::filesystem::create_directories(target);

    {
        std::ofstream file(target / "Daten.txt");
        file << "Testdaten";
    }

    std::error_code ec;
    std::filesystem::create_directory_symlink(
        target.filename(), link, ec);

    if (ec)
    {
        std::cout << "SKIP: directory symlink test ("
                  << ec.message() << ")\n";
        return true;
    }

    const auto result =
        synctoy::scan_directory(directory.path());

    if (result.root_error || !result.complete())
    {
        std::cerr << "FAIL: directory symlink scan incomplete\n";
        return false;
    }

    if (result.entries.size() != 3)
    {
        std::cerr << "FAIL: unexpected number of entries in directory symlink test\n";
        return false;
    }

    const synctoy::FileEntry* link_entry = nullptr;

    for (const auto& entry : result.entries)
    {
        if (entry.relative_path == "Verzeichnis_Link")
            link_entry = &entry;

        if (entry.relative_path ==
            std::filesystem::path("Verzeichnis_Link") / "Daten.txt")
        {
            std::cerr << "FAIL: directory symlink target was followed\n";
            return false;
        }
    }

    if (!link_entry
        || link_entry->type != synctoy::EntryType::symlink
        || result.entry_state(link.filename()) != ScanEntryState::present
        || result.entry_state(link.filename() / "Daten.txt") != ScanEntryState::unknown)
    {
        std::cerr << "FAIL: directory symlink not recognized\n";
        return false;
    }

    std::cout << "PASS: directory symlink is not followed\n";
    return true;
}
bool test_directory_tree()
{
    TemporaryDirectory directory;

    const auto nested = directory.path() / "Unterordner";
    std::filesystem::create_directories(nested);

    {
        std::ofstream file(directory.path() / "Datei.txt");
        file << "Testdaten";
    }

    {
        std::ofstream file(nested / "Unterdatei.txt");
        file << "Inhalt";
    }

    const auto result =
        synctoy::scan_directory(directory.path());

    if (result.root_error || !result.complete())
    {
        std::cerr << "FAIL: directory tree scan incomplete\n";
        return false;
    }

    if (result.entries.size() != 3)
    {
        std::cerr << "FAIL: unexpected number of entries: "
                  << result.entries.size() << '\n';
        return false;
    }

    const auto find_entry = [&](const std::filesystem::path& path)
    {
        for (const auto& entry : result.entries)
        {
            if (entry.relative_path == path)
                return &entry;
        }

        return static_cast<const synctoy::FileEntry*>(nullptr);
    };

    const auto* file = find_entry("Datei.txt");
    const auto* subdirectory = find_entry("Unterordner");
    const auto* nested_file =
        find_entry(std::filesystem::path("Unterordner") / "Unterdatei.txt");

    if (!file || file->type != synctoy::EntryType::regular_file
        || file->size != 9 || !file->last_write_time)
    {
        std::cerr << "FAIL: metadata for Datei.txt\n";
        return false;
    }

    if (!subdirectory
        || subdirectory->type != synctoy::EntryType::directory)
    {
        std::cerr << "FAIL: metadata for Unterordner\n";
        return false;
    }

    if (!nested_file
        || nested_file->type != synctoy::EntryType::regular_file
        || nested_file->size != 6
        || !nested_file->last_write_time)
    {
        std::cerr << "FAIL: metadata for Unterdatei.txt\n";
        return false;
    }

    std::cout << "PASS: directory tree scan\n";
    return true;
}

bool test_unreadable_root()
{
    TemporaryDirectory directory;
    std::ofstream(directory.path() / "hidden.txt") << "data";

    const auto result = synctoy::detail::scan_directory(
        directory.path(), [](ScanOperation operation, const fs::path& path)
        {
            return operation == ScanOperation::open_directory && path == "."
                ? std::make_error_code(std::errc::permission_denied) : std::error_code{};
        });
    return check(result.root_error == std::errc::permission_denied
        && !result.complete() && result.entries.empty()
        && result.incomplete_directories == std::vector<fs::path>{"."}
        && has_issue(result, ScanOperation::open_directory, ".", std::errc::permission_denied)
        && result.entry_state("hidden.txt") == ScanEntryState::unknown
        && result.entry_state("missing.txt") == ScanEntryState::unknown,
        "an unreadable root leaves all paths unknown");
}

bool test_unreadable_subdirectory()
{
    TemporaryDirectory directory;
    const auto blocked = directory.path() / "blocked";
    const auto sibling = directory.path() / "blocked-sibling";
    fs::create_directory(blocked);
    fs::create_directory(sibling);
    std::ofstream(blocked / "hidden.txt") << "data";
    std::ofstream(sibling / "visible.txt") << "data";

    const auto result = synctoy::detail::scan_directory(
        directory.path(), [](ScanOperation operation, const fs::path& path)
        {
            return operation == ScanOperation::open_directory && path == "blocked"
                ? std::make_error_code(std::errc::permission_denied) : std::error_code{};
        });
    return check(!result.root_error && !result.complete()
        && result.incomplete_directories == std::vector<fs::path>{"blocked"}
        && has_issue(result, ScanOperation::open_directory, "blocked", std::errc::permission_denied)
        && result.entry_state("blocked") == ScanEntryState::present
        && result.entry_state("blocked/hidden.txt") == ScanEntryState::unknown
        && result.entry_state("blocked/deeper/missing.txt") == ScanEntryState::unknown
        && result.entry_state("blocked-sibling/visible.txt") == ScanEntryState::present
        && result.entry_state("blocked-sibling/missing.txt") == ScanEntryState::absent,
        "an unreadable child leaves its readable sibling fully inventoried");
}

bool test_interrupted_enumeration()
{
    TemporaryDirectory directory;
    std::ofstream(directory.path() / "first.txt") << "data";
    std::ofstream(directory.path() / "second.txt") << "data";

    const auto result = synctoy::detail::scan_directory(
        directory.path(), [](ScanOperation operation, const fs::path&)
        {
            return operation == ScanOperation::enumerate_directory
                ? std::make_error_code(std::errc::io_error) : std::error_code{};
        });
    if (!check(!result.root_error && !result.complete() && result.entries.size() == 1
        && result.incomplete_directories == std::vector<fs::path>{"."}
        && has_issue(result, ScanOperation::enumerate_directory, ".", std::errc::io_error),
        "a root enumeration error preserves the partial inventory"))
    {
        return false;
    }

    const auto& listed = result.entries.front().relative_path;
    const auto* unlisted = listed == "first.txt" ? "second.txt" : "first.txt";
    return check(result.entry_state(listed) == ScanEntryState::present
        && result.entry_state(unlisted) == ScanEntryState::unknown,
        "an interrupted listing does not prove absence");
}

bool test_metadata_errors()
{
    TemporaryDirectory directory;
    std::ofstream(directory.path() / "size.txt") << "data";
    std::ofstream(directory.path() / "time.txt") << "data";
    std::ofstream(directory.path() / "good.txt") << "data";
    fs::create_directory(directory.path() / "uninspectable");
    std::ofstream(directory.path() / "uninspectable" / "hidden.txt") << "data";

    const auto result = synctoy::detail::scan_directory(
        directory.path(), [](ScanOperation operation, const fs::path& path)
        {
            if ((operation == ScanOperation::read_file_size && path == "size.txt")
                || (operation == ScanOperation::read_last_write_time && path == "time.txt")
                || (operation == ScanOperation::inspect_entry && path == "uninspectable"))
            {
                return std::make_error_code(std::errc::io_error);
            }
            return std::error_code{};
        });

    const auto size = std::ranges::find(result.entries, fs::path("size.txt"),
        &synctoy::FileEntry::relative_path);
    const auto time = std::ranges::find(result.entries, fs::path("time.txt"),
        &synctoy::FileEntry::relative_path);
    return check(!result.root_error && !result.complete() && result.incomplete_directories.empty()
        && result.issues.size() == 3 && result.entries.size() == 3
        && has_issue(result, ScanOperation::read_file_size, "size.txt", std::errc::io_error)
        && has_issue(result, ScanOperation::read_last_write_time, "time.txt", std::errc::io_error)
        && has_issue(result, ScanOperation::inspect_entry, "uninspectable", std::errc::io_error)
        && size != result.entries.end() && !size->size && size->last_write_time.has_value()
        && time != result.entries.end() && time->size == 4 && !time->last_write_time
        && result.entry_state("size.txt") == ScanEntryState::unknown
        && result.entry_state("time.txt") == ScanEntryState::unknown
        && result.entry_state("uninspectable") == ScanEntryState::unknown
        && result.entry_state("uninspectable/hidden.txt") == ScanEntryState::unknown
        && result.entry_state("good.txt") == ScanEntryState::present
        && result.entry_state("missing.txt") == ScanEntryState::absent,
        "metadata failures are local and preserve observations of other entries");
}

bool test_symlink_root()
{
    TemporaryDirectory directory;
    const auto target = directory.path() / "target";
    const auto link = directory.path() / "link";
    fs::create_directories(target / "child");
    std::ofstream(target / "visible.txt") << "data";

    std::error_code ec;
    fs::create_directory_symlink(target.filename(), link, ec);
    if (ec)
    {
        std::cout << "SKIP: root symlink test (" << ec.message() << ")\n";
        return true;
    }

    for (const auto& root : {link, link / "", link / ".", link / "child"})
    {
        const auto result = synctoy::scan_directory(root);
        if (result.root_error != std::errc::too_many_symbolic_link_levels
            || result.complete() || !result.entries.empty()
            || result.entry_state("visible.txt") != ScanEntryState::unknown)
        {
            std::cerr << "FAIL: followed a symlink in the root path " << root << '\n';
            return false;
        }
    }

    return check(true, "a link in the root path is rejected");
}

}

int main()
{
    const auto tests = {
        test_empty_directory,
        test_missing_root,
        test_file_as_root,
        test_file_symlink,
        test_directory_symlink,
        test_directory_tree,
        test_unreadable_root,
        test_unreadable_subdirectory,
        test_interrupted_enumeration,
        test_metadata_errors,
        test_symlink_root
    };

    bool success = true;
    for (const auto test : tests)
    {
        if (!test())
            success = false;
    }
    return success ? 0 : 1;
}
