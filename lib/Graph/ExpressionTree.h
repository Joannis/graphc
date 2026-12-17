#pragma once
#include "Operands.h"
#include "graphc/Graph/Expressions.h"

namespace graphc::detail {
// Separate each operation from its operands using the source grammar. The
// operation retains all attributes, including literal data, call targets,
// record keys and type descriptors. Only operand positions become holes.
struct Expression {
  NodeID id;
  std::string path;
  Value operation;
  std::vector<Expression> operands;

  std::string_view tag() const {
    auto *args = std::get_if<Array>(&operation.data);
    if (!args || args->empty())
      return {};
    return args->front().string();
  }

  // Location belongs to one view only. An occurrence that moves with its
  // subtree still has the same binding as before.
  bool operator==(const Expression &other) const {
    return id == other.id && operation == other.operation && operands == other.operands;
  }

  bool sameValue(const Expression &other) const {
    return operation == other.operation &&
           std::ranges::equal(
               operands, other.operands,
               [](const Expression &a, const Expression &b) { return a.sameValue(b); });
  }
};

// An empty map builds a tree whose occurrences still need identities.
inline Expression split(Value body, const ExpressionIDs &ids, std::string path,
                        size_t depth = 0) {
  size_t remaining = MaxExpressionOperations;
  auto visit = [&](auto &self, Value value, std::string location,
                   size_t level) -> Expression {
    if (level > MaxExpressionDepth || !remaining)
      throw Error("limit", "expression exceeds depth 48 or 4096 operations");
    --remaining;
    NodeID id;
    if (!ids.empty()) {
      auto found = ids.find(location);
      if (found == ids.end())
        throw Error("encoding", "missing expression identity");
      id = found->second;
    }
    Expression result{id, std::move(location), std::move(value), {}};
    eachOperand(result.operation, [&](Value &child, size_t index, std::string_view key) {
      result.operands.push_back(
          self(self, std::move(child), childPath(result.path, index, key), level + 1));
      child = Value{};
    });
    return result;
  };
  return visit(visit, std::move(body), std::move(path), depth);
}
} // namespace graphc::detail
