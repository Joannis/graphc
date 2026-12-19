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
  explicit ByteEffects(z3::context &z)
      : index(z.bv_const("translation_output_index", 64)), value(z.bv_val(0, 8)),
        written(z.bool_val(false)), length(z.bv_val(0, 64)), initialized(z.bool_val(false)) {}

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

// Defined implementation and entry names in the GraphC CPU ABI. The exact
// entry for the requested signature is checked again at invocation.
inline bool cpuSymbol(NodeID id, std::string_view name) {
  return name == symbol(id) || name == entrySymbol(id) || name == frameSymbol(id) ||
         name == inputSymbol(id) || name == hostSymbol(id, true, {false, true}) ||
         name == hostSymbol(id, true, {true, true}) ||
         name == hostSymbol(id, true, {false, false, true});
}
} // namespace graphc::detail::symbolic
