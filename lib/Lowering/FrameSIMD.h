#pragma once
#include <llvm/IR/PassManager.h>

namespace graphc::detail {
struct FrameSIMD {
  unsigned width = 0, lanes = 0, groups = 0, outputs = 0;
  void run(llvm::Function &frame, llvm::Function &scalar,
           llvm::FunctionAnalysisManager &analyses);
};
} // namespace graphc::detail
