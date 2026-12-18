#pragma once
#include "graphc/API/Session.h"

namespace graphc {
bool applicationCommand(int argc, char **argv);
Value runApplication(int argc, char **argv, std::optional<int> &childStatus);
void approveAdapters(ApplicationHost &, const std::filesystem::path &file,
                     std::vector<std::string> includes, Array libraries);
} // namespace graphc
