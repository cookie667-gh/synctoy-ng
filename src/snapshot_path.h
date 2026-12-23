#pragma once

#include <span>
#include <string>

namespace synctoy::detail
{
void validate_snapshot_path(std::span<const std::u8string> path);
}
