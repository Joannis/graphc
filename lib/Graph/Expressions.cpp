#include "graphc/Graph/Expressions.h"
#include "Binding.h"
#include "ExpressionTree.h"
#include "Operands.h"
#include <algorithm>
#include <set>

namespace graphc {
// Bootstrap on demand. Old snapshots and untouched functions need no extra
// storage. An ordinal distinguishes identical occurrences in the birth revision.
NodeID detail::initialExpressionID(NodeID owner, Digest revision, size_t ordinal) {
  return NodeID::named(
      encode(Array{"graphc.expression/1", owner.str(), revision.hex(), ordinal}));
}

bool detail::isInitialSequence(NodeID owner, Digest revision, std::span<const NodeID> ids) {
  for (size_t i = 0; i < ids.size(); ++i)
    if (ids[i] != initialExpressionID(owner, revision, i))
      return false;
  return true;
}

namespace {
using detail::Expression;

template <class Visit> void eachSite(const Node &fn, Visit visit) {
  if (fn.kind != NodeKind::Function)
    throw Error("type", "expected a function", fn.id.str());
  size_t count = 0;
  auto walk = [&](auto &self, const Value &body, const std::string &path,
                  size_t depth) -> void {
    if (depth > MaxExpressionDepth || count == MaxExpressionOperations)
      throw Error("limit", "expression exceeds depth 48 or 4096 operations", fn.id.str());
    visit(path, count++);
    detail::eachOperand(body, [&](const Value &child, size_t index, std::string_view key) {
      self(self, child, detail::childPath(path, index, key), depth + 1);
    });
  };
  walk(walk, fn.payload.at("body"), "", 0);
}

Node annotated(const Node &node, std::vector<NodeID> sites) {
  return Node(node.id, node.kind, node.payload, node.dependencies, node.metadata,
              std::move(sites));
}

// Index exact subtrees, without copying or hashing each descendant at every
// level. A digest only locates a candidate. Confirm the whole source tree
// before carrying IDs, and never choose between multiple occurrences.
struct Index {
  std::map<Digest, const Expression *> unique;
  std::map<const Expression *, Digest> keys;

  Digest add(const Expression &tree) {
    Array children;
    for (const auto &operand : tree.operands)
      children.emplace_back(add(operand).hex());
    auto key =
        hash("expression-subtree", encode(Array{1, tree.operation, std::move(children)}));
    auto [it, inserted] = unique.emplace(key, &tree);
    if (!inserted)
      it->second = nullptr;
    keys.emplace(&tree, key);
    return key;
  }
};

struct Alignment {
  ExpressionIDs &out;
  std::set<NodeID> retained;
  Index before, after;

  void keep(const Expression &old, const Expression &now) {
    if (!retained.insert(old.id).second || !out.emplace(now.path, old.id).second)
      throw Error("conflict", "ambiguous expression identity");
  }

  void keepTree(const Expression &old, const Expression &now) {
    keep(old, now);
    for (size_t i = 0; i < old.operands.size(); ++i)
      keepTree(old.operands[i], now.operands[i]);
  }

  void matchExact(const Expression &old) {
    const auto &key = before.keys.at(&old);
    auto it = after.unique.find(key);
    if (before.unique.at(key) && it != after.unique.end() && it->second &&
        old.sameValue(*it->second)) {
      // A matched parent determines the identity of all its children,
      // including equal siblings that would be ambiguous in isolation.
      keepTree(old, *it->second);
      return;
    }
    for (const auto &child : old.operands)
      matchExact(child);
  }

  void matchSlots(const Expression &old, const Expression &now) {
    if (retained.contains(old.id) || out.contains(now.path))
      return;
    keep(old, now);
    if (old.operation == now.operation) {
      for (size_t i = 0; i < old.operands.size(); ++i)
        matchSlots(old.operands[i], now.operands[i]);
      return;
    }
    // Attribute-only changes (e.g. the limit of a fold) leave operand
    // slots intact, including identical subtrees. An operation change
    // still permits exact children at the same position. Record operands
    // are sorted by label, so skip added or removed fields in one pass.
    auto op = old.tag();
    if (op == "record" && now.tag() == op) {
      auto a = old.operands.begin(), b = now.operands.begin();
      while (a != old.operands.end() && b != now.operands.end()) {
        if (a->path == b->path)
          matchSlots(*a++, *b++);
        else if (a->path < b->path)
          ++a;
        else
          ++b;
      }
    } else if (old.operands.size() == now.operands.size()) {
      for (size_t i = 0; i < old.operands.size(); ++i) {
        const auto &a = old.operands[i], &b = now.operands[i];
        if (a.path == b.path && (op == now.tag() || a.sameValue(b)))
          matchSlots(a, b);
      }
    }
  }

  void align(const Expression &old, const Expression &now) {
    before.add(old);
    after.add(now);
    matchExact(old);
    matchSlots(old, now);
  }
};
} // namespace

ExpressionIDs expressionIDs(const Node &function) {
  ExpressionIDs result;
  eachSite(function, [&](const std::string &path, size_t index) {
    auto site = function.expressionIDs.empty()
                    ? detail::initialExpressionID(function.id, function.revision, index)
                    : function.expressionIDs.at(index);
    result.emplace(path, site);
  });
  return result;
}

Node withExpressionIDs(const Node &function, const ExpressionIDs &ids) {
  std::vector<NodeID> sites;
  eachSite(function, [&](const std::string &path, size_t) {
    auto it = ids.find(path);
    if (it == ids.end())
      throw Error("encoding", "missing expression ID", function.id.str());
    sites.push_back(it->second);
  });
  if (sites.size() != ids.size())
    throw Error("encoding", "unsolicited expression ID", function.id.str());
  if (detail::isInitialSequence(function.id, function.revision, sites))
    sites.clear();
  return annotated(function, std::move(sites));
}

Node trackExpressions(const Node &before, const Node &after,
                      std::span<const std::string> edits) try {
  if (before.id != after.id || before.kind != NodeKind::Function ||
      after.kind != NodeKind::Function)
    throw Error("type", "expected revisions of the same function", after.id.str());
  if (edits.empty() && before.revision == after.revision)
    return annotated(after, before.expressionIDs);

  auto ids = expressionIDs(before);
  auto old = detail::split(before.payload.at("body"), ids, "");
  auto now = detail::split(after.payload.at("body"), {}, "");
  ExpressionIDs result;
  std::set<std::string_view> roots(edits.begin(), edits.end());
  if (edits.empty())
    roots.emplace("");
  else if (roots.size() != edits.size())
    throw Error("path", "duplicate edit root", before.id.str());
  // An explicit patch may only move identities inside the same edited
  // subtree. In particular swapping the values of two individually selected
  // literals keeps their respective identities.
  auto apply = [&](auto &self, const Expression &a, const Expression &b) -> void {
    if (roots.erase(a.path)) {
      Alignment{result, {}, {}, {}}.align(a, b);
      return;
    }
    if (a.operation != b.operation)
      throw Error("path", "change outside edited expression", before.id.str());
    result.emplace(b.path, a.id);
    for (size_t i = 0; i < a.operands.size(); ++i)
      self(self, a.operands[i], b.operands[i]);
  };
  apply(apply, old, now);
  if (!roots.empty())
    throw Error("path", "overlapping or unknown edit root", before.id.str());

  // A replay of a reviewed batch must create the very same IDs. The input
  // includes the old binding's ordering and both semantic revisions so that
  // distinct branch insertions cannot acquire the same ID by slot alone.
  std::string seed;
  eachSite(after, [&](const std::string &path, size_t index) {
    if (result.contains(path))
      return;
    if (seed.empty()) {
      Array prior;
      for (const auto &site : before.expressionIDs)
        prior.emplace_back(site.str());
      seed = hash("expression-edit", encode(Array{1, before.id.str(), before.revision.hex(),
                                                  after.revision.hex(), std::move(prior)}))
                 .hex();
    }
    result.emplace(path,
                   NodeID::named(encode(Array{"graphc.expression-edit/1", seed, index})));
  });
  return withExpressionIDs(after, result);
} catch (const Error &error) {
  throw error.atNode(after.id.str());
}
} // namespace graphc
