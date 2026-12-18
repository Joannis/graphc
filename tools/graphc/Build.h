#pragma once
#include "graphc/Graph/Value.h"
#include <filesystem>

namespace graphc {
class Input;
Input readInput();
void writeExclusive(const std::filesystem::path &path, std::string_view bytes);
Value buildCommand(int argc, char **argv, std::optional<std::string> &raw);
} // namespace graphc
