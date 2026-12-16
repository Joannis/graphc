#pragma once

#include "graphc/Graph/Value.h"
#include <istream>

namespace graphc {
std::string json(const Value &value);
Value parseJSON(std::string_view text);
bool readFrame(std::istream &input, std::string &line);
} // namespace graphc
