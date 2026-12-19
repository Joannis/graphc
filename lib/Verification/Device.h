#pragma once
#include "LLVMExecution.h"

namespace graphc::detail::device {
using symbolic::LLVMResult;
using symbolic::Term;
using symbolic::Terms;
[[noreturn]] inline void unsupported(std::string message) {
  throw Error("unsupported", "device validation: " + std::move(message));
}
inline void require(bool test, std::string_view message) {
  if (!test)
    unsupported(std::string(message));
}

enum class Element { Bool, Unsigned, Signed, Float };
struct Linear {
  uint64_t stride, offset;
};
struct Cell {
  Element type;
  Term value;
  // A known unsigned constant or row-major address. Never accept data
  // as an address, or a lane-dependent expression as arbitrary data.
  std::optional<Linear> linear{};
  bool address() const { return linear && linear->stride != 0; }
};

struct Lane {
  const Signature &signature;
  z3::context &z;
  Type scalar;
  std::string stage;
  std::vector<Terms> columns;
  std::vector<std::optional<Term>> outputs;
  Term nanPath;
  size_t operations = 0;
  bool floating = false;
  Lane(symbolic::Inputs &, const Signature &, std::string stage);

  Cell literal(uint32_t value);
  Cell index();
  Cell cast(const Cell &, Element);
  Cell load(size_t column, const Cell &address);
  void store(size_t column, const Cell &address, const Cell &value);
  Cell select(const Cell &predicate, const Cell &yes, const Cell &no);
  Cell binary(std::string_view op, const Cell &x, const Cell &y, bool ordered = false);
  void count();
  LLVMResult finish();
};
LLVMResult evaluateGPU(symbolic::Inputs &, const Signature &, NodeID root, std::string_view);
LLVMResult evaluateShader(symbolic::Inputs &, const Signature &, std::string_view, bool web);
} // namespace graphc::detail::device
