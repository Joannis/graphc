#pragma once
#include "ByteEffects.h"
#include "CallEffects.h"
#include <functional>

namespace graphc::detail::symbolic {
// Execute the compiler's actual IR, starting at its public worker ABI.
// Only the immutable LLVM artifacts produced by the query engine reach here.
struct LLVMResult {
  Term output, returned, failure, unsafe, cutoff, nanPath;
  size_t instructions;
  bool floating;
  std::optional<ByteEffects> bytes{};
};
LLVMResult evaluateLLVM(Inputs &, const Signature &, const Target &, const CPUEntry &,
                        const std::map<NodeID, std::string> &modules, CallEffects &,
                        const std::function<bool(const Term &)> &unreachable);
} // namespace graphc::detail::symbolic
