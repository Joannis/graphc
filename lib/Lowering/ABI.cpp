#include "graphc/Lowering/Compiler.h"
#include <algorithm>

namespace graphc {
std::string symbol(NodeID id) {
  auto s = id.str();
  std::erase(s, '-');
  return "graphc_fn_" + s;
}
std::string entrySymbol(NodeID id) { return "entry_" + symbol(id); }

std::string frameSymbol(NodeID id) { return "frame_" + symbol(id); }
std::string inputSymbol(NodeID id) { return "input_" + symbol(id); }
} // namespace graphc
