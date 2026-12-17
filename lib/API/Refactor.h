#pragma once
#include "Structural.h"

namespace graphc::api::structural {
// Every step reads a fixed snapshot. Only the transaction fork receives writes.
// The caller publishes this fork to the draft after all steps and gates succeed.
struct Plan {
  Transaction &draft;
  const SessionOptions &options;
  std::set<NodeID> touched{};
  size_t bytes = 0;

  void require(std::string_view action) const;
  void put(const Node &node);
  void erase(NodeID subject);
  Object run(Engine &, const Value &step);
};

// An operand template can refer to the same large subtree more than once.
// Charge before copying, in addition to the ordinary final function limits.
struct Expansion {
  size_t operations = 0, bytes = 0;
  void charge(const Value &operation);
  void charge(const Expression &source);
};

Expression generated(Value operation, std::vector<Expression> operands = {});
void inherit(Expression &site, const Expression &from);
Value assemble(const Expression &body);
Node rebuild(const Node &old, const Expression &body, Object payload);

// Move a subtree between scopes within a function. Locals bound inside the
// subtree are untouched. A reference to a binder left behind is an error.
void rebase(Expression &, size_t from, size_t to, size_t depth = 0);
Expression bindArguments(std::vector<Expression> args, Expression body);

Object transform(Plan &, Engine &, const Value &, bool extract);
Object changeSignature(Plan &, Engine &, const Value &);
} // namespace graphc::api::structural
