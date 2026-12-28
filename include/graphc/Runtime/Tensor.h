#pragma once

#include "graphc/Lowering/Tensor.h"
#include "graphc/Runtime/Runner.h"

namespace graphc::tensor {
struct Placement {
  Runner::ObjectPins units;
  std::map<std::pair<std::string, NodeID>, Digest> shaders;
  std::vector<std::string> devices;
};

// Arguments are row-major tensors. Materialize all inputs and check their
// types before dispatching any grid. Only return complete, checked results.
Object execute(Engine &, const Runner &, const Plan &, const Placement &, const Array &);
} // namespace graphc::tensor
