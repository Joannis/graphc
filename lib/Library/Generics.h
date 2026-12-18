#pragma once

#include "Matching.h"

namespace graphc::library {

enum class Role { Fixed, Element, Array, Window, View };

// A symbolic element, a fixed array of elements, a sequence with a
// bounded size parameter, or an immutable runtime vector view. Concrete
// index words are not element variables even on an i64 representative.
struct Family {
  explicit Family(const Value &payload);
  Signature representative() const;
  Signature signature(const Value &bindings) const;
  Value sample(const Value &bindings) const;
  std::optional<Object> infer(const Value &request) const;
  std::vector<Role> inputs;
  Role result;
  bool ordered, sized;
  Value pattern, parameters, example;

private:
  Signature specialize(const Type &, size_t n, bool representative) const;
};

NodeID instanceSubject(NodeID family, const Value &bindings);
NodeID instanceSource(const Value &instance);
std::vector<Node> instantiate(const Snapshot &, const Node &family, const Value &bindings);
void registerGenericQuery(Engine &, SolverOptions);
Object verifyInstance(Context &, const SemanticRead &claim, const Function &, const Expr &pre,
                      SolverOptions);
} // namespace graphc::library
