#pragma once
#include "graphc/Dialect/Semantic/Sem.h"
#include "graphc/Lowering/Compiler.h"
#include <mlir/Dialect/Arith/IR/Arith.h>
#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <mlir/Dialect/SCF/IR/SCF.h>
#include <mlir/IR/BuiltinOps.h>
#include <mlir/IR/Verifier.h>

namespace graphc::detail {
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
