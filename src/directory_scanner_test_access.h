#pragma once

#include "synctoy/directory_scanner.h"

namespace synctoy::detail
{

// Inject an error immediately before an operation. Paths are relative to the
// scan root. For directory operations, "." denotes the root.
using ScanFault = std::error_code (*)(
    ScanOperation operation, const std::filesystem::path& relative_path);

ScanResult scan_directory(const std::filesystem::path& root, ScanFault fault);

} // namespace synctoy::detail
