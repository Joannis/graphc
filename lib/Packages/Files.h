#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace graphc::packages::internal {
std::optional<std::string> readFile(const std::filesystem::path &, size_t limit);
// Cooperating workspace writers hold the workspace lock. Check the exact
// prior bytes again before switching a mutable file to its new contents.
void replaceFile(const std::filesystem::path &, const std::optional<std::string> &previous,
                 std::string_view contents);
} // namespace graphc::packages::internal
