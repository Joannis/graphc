#pragma once
#include "Construction.h"

namespace graphc::api::construction {
struct Example {
  Array args;
  Value expected;
};
void scalarDomain(const Signature &);
std::vector<Value> models(const Signature &, const std::vector<Example> &);
std::vector<Example> observe(const Function &);
} // namespace graphc::api::construction
