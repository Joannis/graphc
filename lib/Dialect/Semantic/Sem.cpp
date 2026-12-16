#include "graphc/Dialect/Semantic/Sem.h"
#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <mlir/IR/Builders.h>
#include <mlir/IR/DialectImplementation.h>

#include "graphc/Dialect/Semantic/SemDialect.cpp.inc"
#define GET_OP_CLASSES
#include "graphc/Dialect/Semantic/Sem.cpp.inc"

namespace graphc::sem {
void SemDialect::initialize() {
  addOperations<
#define GET_OP_LIST
#include "graphc/Dialect/Semantic/Sem.cpp.inc"
      >();
}

mlir::LogicalResult GuardOp::verify() {
  if (getReason() != "division" && getReason() != "assertion" && getReason() != "depth" &&
      getReason() != "bounds" && getReason() != "variant")
    return emitOpError("unknown guard reason");
  try {
    NodeID::parse(getNode());
  } catch (const Error &) {
    return emitOpError("expected a canonical graph node UUID");
  }
  return mlir::success();
}
} // namespace graphc::sem
