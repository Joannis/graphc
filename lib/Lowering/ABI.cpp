#include "graphc/Lowering/Compiler.h"

namespace graphc {
namespace {
constexpr std::string_view Hex = "0123456789abcdef";
constexpr std::string_view SymbolPrefix = "graphc_fn_";
} // namespace

std::string symbol(NodeID id) {
  std::string s(SymbolPrefix);
  s.reserve(SymbolPrefix.size() + 2 * id.bytes.size());
  for (uint8_t b : id.bytes) {
    s.push_back(Hex[b >> 4]);
    s.push_back(Hex[b & 15]);
  }
  return s;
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
