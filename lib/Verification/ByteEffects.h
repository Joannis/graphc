#pragma once
#include "Symbolic.h"
#include "graphc/Lowering/Compiler.h"

namespace graphc::detail::symbolic {
// Follow one arbitrary output index through all stores, including overwrites.
// It is fresh on both sides of the comparison and never a program input.
// Guarded updates operate on disjoint paths of the same invocation.
struct ByteEffects {
  Term index, value, written, length, initialized;
  size_t work = 0;
  static Term arbitraryIndex(z3::context &z) {
    return z.bv_const("translation_output_index", 64);
  }
  explicit ByteEffects(z3::context &z)
      : index(arbitraryIndex(z)), value(z.bv_val(0, 8)), written(z.bool_val(false)),
        length(z.bv_val(0, 64)), initialized(z.bool_val(false)) {}

  static Term capacity(z3::context &z) {
    return z.bv_val(static_cast<uint64_t>(MaxOutputBytes), 64);
  }
  static Term fits(const Term &address, unsigned bytes, const Term &limit) {
    return z3::ule(address, limit) &&
           z3::ule(address.ctx().bv_val(bytes, 64), limit - address);
  }
  void setLength(const Term &path, const Term &next) {
    length = z3::ite(path, next, length);
    initialized = initialized || path;
  }
  void store(const Term &path, const Term &address, const Term &bits) {
    auto count = bits.get_sort().bv_size() / 8;
    if ((work += count) > 128 * 1024)
      throw Error("unsupported", "expanded output write budget exceeded");
    for (unsigned i = 0; i < count; ++i) {
      auto hit = path && (index == address + index.ctx().bv_val(i, 64));
      value = z3::ite(hit, bits.extract(i * 8 + 7, i * 8), value);
      written = written || hit;
    }
  }
  Term invalid() const {
    return !initialized || z3::ugt(length, capacity(index.ctx())) ||
           (z3::ult(index, length) && !written);
  }
};

// Only bounded, positive little-endian transfers are admitted by the
// interpreters. Prove the requested range in the enclosing path condition.
inline Term readBytes(const SymbolicInput &input, const Term &offset, unsigned bytes) {
  auto load = [&](unsigned i) {
    return z3::select(input.bytes, offset + offset.ctx().bv_val(i, 64));
  };
  auto word = load(bytes - 1);
  while (--bytes)
    word = z3::concat(word, load(bytes - 1));
  return word;
}

inline Term literalBytes(z3::context &z, std::string_view text, uint64_t start,
                         unsigned bytes) {
  if (!bytes || start > text.size() || bytes > text.size() - start)
    throw Error("unsupported", "constant read outside literal");
  auto byte = [&](unsigned i) {
    return z.bv_val(static_cast<unsigned char>(text[start + i]), 8);
  };
  auto word = byte(bytes - 1);
  while (--bytes)
    word = z3::concat(word, byte(bytes - 1));
  return word;
}

inline bool cpuHelper(std::string_view name) {
  return name == "graphc_external" || name == "graphc_buffered" || name == "graphc_memory" ||
         name == "graphc_own_buffer";
}

// The scheduler calls one framed thunk per distinct target in the
// group module, including scalar tasks. Ordinary functions have exactly
// one public host entry in addition to the implementation symbol.
struct CPUEntry {
  const std::map<NodeID, Function> &functions;
  NodeID unit;
  bool framed;
  std::string name;
  CPUEntry(const std::map<NodeID, Function> &functions, NodeID id,
           std::optional<NodeID> group)
      : functions(functions), unit(group.value_or(id)),
        framed(group || functions.at(id).sig.framed()),
        name(group ? taskSymbol(*group, id)
                   : hostSymbol(id, framed, functions.at(id).sig.effects)) {}

  size_t definitions(NodeID id) const {
    auto &fn = functions.at(id);
    return 1 + (fn.taskGroup ? fn.callees.size() : 1);
  }
  // A wrapper module contains references belonging to the other jobs.
  // They may be absent from this worker's slice. An actual call into
  // an absent procedure still fails at execution of the instruction.
  bool sibling(std::string_view label) const {
    auto &fn = functions.at(unit);
    if (fn.taskGroup)
      for (auto &[id, sig] : fn.callees)
        if (!functions.contains(id) && label == symbol(id))
          return true;
    return false;
  }
  bool allows(NodeID id, std::string_view label) const {
    if (label == symbol(id))
      return true;
    auto &fn = functions.at(id);
    if (!fn.taskGroup)
      return label == hostSymbol(id, fn.sig.framed(), fn.sig.effects);
    for (auto &[target, sig] : fn.callees)
      if (label == taskSymbol(id, target))
        return true;
    return false;
  }
};
} // namespace graphc::detail::symbolic
