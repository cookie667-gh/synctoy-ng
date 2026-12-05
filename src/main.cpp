#include "synctoy/directory_scanner.h"

#include <iostream>
#include <string>

namespace
{

const char* entry_type_name(synctoy::EntryType type)
{
    switch (type)
    {
    case synctoy::EntryType::regular_file:
        return "File";
    case synctoy::EntryType::directory:
        return "Directory";
    case synctoy::EntryType::symlink:
        return "Symlink";
    case synctoy::EntryType::other:
        return "Other";
    }

    return "Unknown";
}

}

int main(int argc, char* argv[])
{
    if (argc != 3 || std::string(argv[1]) != "scan")
    {
        std::cerr << "Usage: synctoy-ng scan <directory>\n";
        return 1;
    }

    const auto result = synctoy::scan_directory(argv[2]);

    if (result.root_error)
    {
        std::cerr << "Cannot scan root directory: "
                  << result.root_error.message() << '\n';
        return 2;
    }

    for (const auto& entry : result.entries)
    {
        std::cout << entry_type_name(entry.type)
                  << "  " << entry.relative_path.string();

        if (entry.size)
            std::cout << "  " << *entry.size << " bytes";

        if (entry.last_write_time)
            std::cout << "  [timestamp available]";

        std::cout << '\n';
    }

    for (const auto& issue : result.issues)
    {
        std::cerr << "Warning: "
                  << issue.relative_path.string()
                  << ": " << issue.error.message() << '\n';
    }

    for (const auto& directory : result.incomplete_directories)
    {
        std::cerr << "Incomplete directory: "
                  << (directory.empty() ? "." : directory.string())
                  << '\n';
    }

    std::cout << "\nEntries: " << result.entries.size()
              << "\nIssues: " << result.issues.size()
              << "\nScan complete: " << (result.complete() ? "yes" : "no")
              << '\n';

    return result.complete() ? 0 : 3;
}
