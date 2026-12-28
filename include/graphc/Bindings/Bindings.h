#pragma once

#include "graphc/Graph/Value.h"

// Opt-in host language bindings. A generator reads the library manifest and
// returns text and archives. It has no access to the graph or the compiler.
namespace graphc::bindings {
inline constexpr std::string_view Format = "graphc.binding/1";
// Relative paths with '/' separators, and their complete contents.
using Files = std::map<std::string, std::string>;

// Parse a comma-separated selection. Reject unknown and repeated languages.
std::vector<std::string> languages(std::string_view list);

// Supply the manifest records of a library build, header first, and the files
// of its package. The header carries the `binding` object of RFC 0151.
Files generate(std::string_view language, const Array &manifest, const Files &package);
} // namespace graphc::bindings
