#pragma once
#include "graphc/Verification/Library.h"

namespace graphc::library {
void validateTemplate(const Value &);
struct SpecializationPlan {
  Node entry, manifest;
  std::map<std::string, Signature> signatures;
};
SpecializationPlan specialize(NodeID source, SemanticRead declaration, const Value &bindings);
void registerSpecializations(Engine &, SolverOptions);
Value templateExample();
} // namespace graphc::library
