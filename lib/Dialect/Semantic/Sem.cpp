#include "graphc/Dialect/Semantic/Sem.h"
#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include "graphc/Semantics/Function.h"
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
      getReason() != "bounds" && getReason() != "variant" && getReason() != "byte_range" &&
      getReason() != "output_limit")
    return emitOpError("unknown guard reason");
  if (static_cast<uint64_t>(getSite()) > MaxExpressionOperations ||
      (getReason() == "depth" && getSite() != 0))
    return emitOpError("invalid expression site");
  try {
    NodeID::parse(getNode());
  } catch (const Error &) {
    return emitOpError("expected a canonical graph node UUID");
  }
  return mlir::success();
}
} // namespace graphc::sem
