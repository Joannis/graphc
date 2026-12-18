#include "graphc/Lowering/Compiler.h"
#include <algorithm>

namespace graphc {
std::string symbol(NodeID id) {
  auto s = id.str();
  std::erase(s, '-');
  return "graphc_fn_" + s;
}
std::string entrySymbol(NodeID id) { return "entry_" + symbol(id); }

std::string taskSymbol(NodeID group, NodeID target) {
  return "task_" + symbol(group) + "_" + symbol(target);
}
std::string frameSymbol(NodeID id) { return "frame_" + symbol(id); }
std::string inputSymbol(NodeID id) { return "input_" + symbol(id); }
std::string hostSymbol(NodeID id, bool framed, Effects effects) {
  if (effects.memory)
    return "memory_" + symbol(id);
  if (effects.output)
    return (effects.input ? "io_" : "output_") + symbol(id);
  if (effects.input)
    return inputSymbol(id);
  return framed ? frameSymbol(id) : entrySymbol(id);
}
} // namespace graphc
