#pragma once

#include "graphc/Graph/Value.h"
#include <istream>

namespace graphc {
inline constexpr int WireVersion = 2;
std::string json(const Value &value);
Value parseJSON(std::string_view text);
// Local, bounded bulk files only. RPC frames retain their smaller limits.
Value parseDocument(std::string_view text);
bool readFrame(std::istream &input, std::string &line);
} // namespace graphc
