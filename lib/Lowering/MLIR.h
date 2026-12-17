#pragma once
#include "graphc/Dialect/Semantic/Sem.h"
#include "graphc/Lowering/Compiler.h"
#include <bit>
#include <mlir/Dialect/Arith/IR/Arith.h>
#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <mlir/Dialect/SCF/IR/SCF.h>
#include <mlir/IR/BuiltinOps.h>
#include <mlir/IR/Verifier.h>

namespace graphc::detail {
// Fixed big-endian words in guard and external-call frames.
inline int64_t identityWord(const auto &id, size_t offset) {
  uint64_t bits = 0;
  for (size_t i = 0; i < 8; ++i)
    bits = (bits << 8) | id.bytes[offset + i];
  return std::bit_cast<int64_t>(bits);
}

struct Session {
  mlir::MLIRContext context{mlir::MLIRContext::Threading::DISABLED};
  std::string diagnostics;
  mlir::ScopedDiagnosticHandler handler{&context, [this](mlir::Diagnostic &d) {
                                          diagnostics += d.str() + "\n";
                                          return mlir::success();
                                        }};
  Session() {
    context.loadDialect<mlir::func::FuncDialect, mlir::arith::ArithDialect,
                        mlir::scf::SCFDialect, sem::SemDialect>();
  }
  std::string checkedText(mlir::ModuleOp module, NodeID id) {
    if (mlir::failed(mlir::verify(module)))
      throw Error("mlir", diagnostics, id.str());
    std::string text;
    llvm::raw_string_ostream os(text);
    module.print(os, mlir::OpPrintingFlags().enableDebugInfo());
    return text;
  }
};
} // namespace graphc::detail
