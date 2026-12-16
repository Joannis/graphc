#pragma once
#include "../Semantics/Functions.h"
#include "graphc/Lowering/Compiler.h"

namespace graphc::detail {
std::vector<CompiledUnit> restoreCatalog(const FunctionPlan &plan, UnitOutput output);
void publishCatalog(const FunctionPlan &plan, std::span<const CompiledUnit> units);
} // namespace graphc::detail
