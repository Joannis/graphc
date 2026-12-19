#pragma once
#include "graphc/Lowering/Compiler.h"
namespace graphc::detail {
void registerWebAssembly(Engine &, unsigned optimization);
std::string lowerForLayout(std::string_view text, NodeID, std::string_view triple,
                           std::string_view layout, bool printLLVMDialect);
} // namespace graphc::detail
