#include "synctoy/directory_scanner.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace
{

class TemporaryDirectory
{
public:
    TemporaryDirectory()
    {
        const auto id =
            std::chrono::steady_clock::now()
                .time_since_epoch()
                .count();

        path_ = std::filesystem::temp_directory_path()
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
        || !result.entries.empty())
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

    if (!result.root_error || !result.entries.empty())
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
        || link_entry->type != synctoy::EntryType::symlink)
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

}

int main()
{
    const bool success =
        test_empty_directory()
        && test_missing_root()
        && test_file_as_root()
        && test_file_symlink()
        && test_directory_symlink()
        && test_directory_tree();

    return success ? 0 : 1;
}



