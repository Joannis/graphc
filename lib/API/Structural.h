#pragma once

#include "../Graph/ExpressionTree.h"
#include "Internal.h"

namespace graphc::api::structural {
using detail::Expression;

// Structural requests run against a single immutable view. Only type checking
// enters the query engine. Matches always use that view's occurrence IDs.
void fields(const Value &, std::initializer_list<std::string_view> allowed);
void requireFunction(const Snapshot &, NodeID);
std::set<NodeID> references(const Value &, std::string_view key);
std::vector<NodeID> functions(const Snapshot &, const Value &,
                              std::optional<NodeID> target = {});
size_t bindings(const Expression &, size_t operand);
size_t bounded(const Value &args, std::string_view field, size_t fallback, size_t maximum);
Type resolveType(const Snapshot &, const Value &descriptor);

struct Shape {
  Digest key;
  size_t size;
};

class Tree {
public:
  Tree(Engine &, NodeID);
  Tree(const Tree &) = delete;
  const Node &node;
  Function function;
  Expression body;
  const Expr &typed(const Expression &source) const { return *types.at(source.id); }
  const Value &source(const Expression &site) const { return *raw.at(site.id); }
  bool sameCapture(const Expression &, const Expression &, size_t depth = 0) const;
  const Shape &shape(const Expression &);
  Object describe(const Expression &, bool verbose) const;

private:
  std::map<NodeID, const Expr *> types;
  std::map<NodeID, const Value *> raw;
  std::map<NodeID, std::pair<NodeID, size_t>> locals;
  std::map<NodeID, Shape> shapes;
};

struct Capture {
  const Expression *site;
  size_t depth;
  std::vector<const Expression *> repeated{};
};
using Captures = std::map<std::string, Capture, std::less<>>;

struct Filter {
  std::string operation, capability;
  std::optional<NodeID> target;
  std::optional<Type> type;
  Filter(const Snapshot &, const Value &);
  bool accepts(const Expr &) const;
};

class Selector {
public:
  Selector(const Snapshot &, const Value &);
  std::vector<NodeID> candidates(const Snapshot &, const Value &) const;
  bool matches(Tree &, const Expression &, Captures &) const;
  bool selectsTree() const { return group || pattern || occurrence; }
  std::set<std::string, std::less<>> names;

private:
  struct Hole {
    Filter filter;
    std::string bind;
  };
  struct Pattern {
    std::optional<Hole> hole;
    Value operation;
    std::vector<Pattern> children;
  };
  Pattern parse(const Snapshot &, const Expression &);
  bool match(const Pattern &, const Tree &, const Expression &, size_t depth,
             Captures &) const;
  Filter filter;
  std::optional<NodeID> occurrence;
  std::optional<Digest> group;
  std::optional<NodeID> reference;
  std::optional<Pattern> pattern;
};

// Non-declarations, obligations and launch policy roots remain live even
// when unreachable from an exported entry point.
struct Reachability {
  std::set<NodeID> reachable, unused;
  bool hasRoots = false;
  Reachability(const Snapshot &, const EvidencePolicy &, const Value &args);
};

Value find(Engine &, const EvidencePolicy &, const Value &);
std::set<NodeID> affectedFunctions(const Snapshot &before, const Snapshot &after,
                                   const std::set<NodeID> &touched);
Value affected(const Snapshot &before, const Snapshot &after, const Value &,
               const std::vector<NodeID> &changed, const std::set<NodeID> *units = nullptr);
} // namespace graphc::api::structural
