#pragma once
#include "graphc/Semantics/Function.h"
#include <set>

namespace graphc::tensor {
inline constexpr std::string_view Format = "graphc.tensor/1";
inline constexpr std::string_view Layout = "graphc.tensor-layout/1";
inline constexpr size_t Tile = 8192, MaxRank = 6, MaxElements = 65536, MaxOutputs = 32768,
                        MaxValues = 262144, MaxCalls = 262144, MaxGrids = 256, MaxSteps = 32;

using Shape = std::vector<size_t>;
struct Buffer {
  Type type;
  Shape shape;
  size_t elements() const;
};
struct Stage {
  std::string op, order;
  std::vector<size_t> args;
  // Each source address is the dot product of its strides with the
  // row-major iteration point. A contraction iterates the reduced axis last.
  Shape iteration;
  std::vector<Shape> strides;
  std::optional<NodeID> kernel, product;
  size_t lanes = 0, calls = 0, grids = 0;
};
struct Plan {
  size_t inputs = 0, elements = 0, calls = 0, grids = 0;
  std::vector<Buffer> buffers;
  std::vector<Stage> stages;
  std::vector<size_t> outputs;
  Object bindings;
  Value value() const;
};

std::set<NodeID> kernels(const Value &);
void check(const Snapshot &, const Value &);
Plan specialize(const Snapshot &, const Value &, const Array &shapes);
void registerLayout(Engine &);
} // namespace graphc::tensor
