#pragma once
#include <mlir/Bytecode/BytecodeOpInterface.h>
#include <mlir/IR/Builders.h>
#include <mlir/IR/BuiltinTypes.h>
#include <mlir/IR/Dialect.h>
#include <mlir/IR/OpDefinition.h>
#include <mlir/IR/OpImplementation.h>

#include "graphc/Dialect/Semantic/SemDialect.h.inc"
#define GET_OP_CLASSES
#include "graphc/Dialect/Semantic/Sem.h.inc"
