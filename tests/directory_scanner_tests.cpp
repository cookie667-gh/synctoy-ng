#include "synctoy/directory_scanner.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <system_error>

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

}

int main()
{
    const bool success =
        test_empty_directory()
        && test_missing_root();

    return success ? 0 : 1;
}
