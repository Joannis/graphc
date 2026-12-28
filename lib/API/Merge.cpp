#include "Merge.h"
#include "../Graph/ExpressionTree.h"
#include "Traversal.h"
#include "graphc/Semantics/Function.h"
#include <algorithm>
#include <set>

namespace graphc::api {
namespace {
using detail::Expression;

Expression tree(const Node &function) {
  return detail::split(function.payload.at("body"), expressionIDs(function), "");
}

// Paths in the result are determined by the assembled tree, never copied
// from a branch. A node moved into two places cannot silently become a copy.
bool assemble(Expression &expr, const std::string &path, ExpressionIDs &ids,
              std::set<NodeID> &seen, size_t depth = 0) {
  if (depth > MaxExpressionDepth || ids.size() >= MaxExpressionOperations)
    throw Error("limit", "merged body exceeds depth 48 or 4096 operations");
  if (!seen.insert(expr.id).second)
    return false;
  ids.emplace(path, expr.id);
  bool valid = true;
  size_t next = 0;
  detail::eachOperand(expr.operation, [&](Value &child, size_t index, std::string_view key) {
    if (!valid)
      return;
    auto &operand = expr.operands.at(next++);
    valid = assemble(operand, detail::childPath(path, index, key), ids, seen, depth + 1);
    child = std::move(operand.operation);
  });
  return valid;
}

// Match siblings by identity when one side reordered them. If no sibling
// moved, a replacement can acquire a new root ID and still occupies its old
// operand slot. Mixing a partial permutation with replacements is ambiguous.
using Order = std::vector<size_t>;
std::optional<Order> permutation(const Expression &base, const Expression &branch) {
  if (base.operands.size() < 128) {
    Order order;
    bool moved = false, missing = false;
    for (const auto &operand : branch.operands) {
      auto it = std::ranges::find(base.operands, operand.id, &Expression::id);
      if (it == base.operands.end()) {
        missing = true;
        order.push_back(order.size());
      } else {
        auto index = static_cast<size_t>(it - base.operands.begin());
        moved |= index != order.size();
        order.push_back(index);
      }
    }
    if (moved && missing)
      return std::nullopt;
    return order;
  }
  // Build a sorted vector of (id, index) pairs for binary-search lookup.
  // NodeID has operator<=> so std::sort and std::lower_bound work directly.
  // This avoids the need for std::hash<NodeID> which is not provided.
  std::vector<std::pair<NodeID, size_t>> sorted;
  sorted.reserve(base.operands.size());
  for (size_t i = 0; i < base.operands.size(); ++i)
    sorted.emplace_back(base.operands[i].id, i);
  std::sort(sorted.begin(), sorted.end());
  Order order;
  bool moved = false, missing = false;
  for (const auto &operand : branch.operands) {
    auto it = std::lower_bound(sorted.begin(), sorted.end(), std::pair{operand.id, size_t{}});
    if (it == sorted.end() || it->first != operand.id) {
      missing = true;
      order.push_back(order.size());
    } else {
      moved |= it->second != order.size();
      order.push_back(it->second);
    }
  }
  if (moved && missing)
    return std::nullopt;
  return order;
}

struct Merge {
  NodeID subject;
  Array &details;
  bool allowMoves;
  std::set<NodeID> &arithmeticMoves;

  // Only record operations actually crossed by the surviving occurrence.
  // Visiting a sibling while searching for the occurrence is insufficient.
  void crossed(const Expression &expr) const {
    if (expr.tag() == "add" || expr.tag() == "sub" || expr.tag() == "mul")
      arithmeticMoves.insert(expr.id);
  }

  // These operands run in the same scope on every active path. Do not follow
  // moves across a binder, guard, conditional, call or potentially writing code.
  bool movable(const Expression &expr) const {
    static constexpr std::string_view strict[]{"add", "sub",  "mul",     "eq",     "ne",
                                               "gt",  "ge",   "lt",      "le",     "not",
                                               "and", "or",   "bit_and", "bit_or", "bit_xor",
                                               "shl", "ashr", "lshr",    "array",  "vector"};
    return std::ranges::find(strict, expr.tag()) != std::end(strict);
  }

  template <class E> E *retained(E &wrapper, NodeID id) const {
    if (wrapper.id == id)
      return &wrapper;
    if (movable(wrapper))
      for (auto &child : wrapper.operands)
        if (auto *match = retained(child, id)) {
          crossed(wrapper);
          return match;
        }
    return nullptr;
  }

  // Compare two wrappers outside one retained occurrence. Require matching
  // identities as well as values everywhere that would be discarded. Only
  // strict operations may occur on the path from the wrapper to that site.
  template <class E>
  bool sameWrapper(E &left, Expression &right, NodeID id, E *&a, Expression *&b) const {
    if (left.id != right.id)
      return false;
    if (left.id == id) {
      a = &left;
      b = &right;
      return true;
    }
    if (!movable(left))
      return left == right;
    bool searching = !a;
    bool matched =
        left.operation == right.operation &&
        std::ranges::equal(left.operands, right.operands,
                           [&](E &x, Expression &y) { return sameWrapper(x, y, id, a, b); });
    if (matched && searching && a)
      crossed(left);
    return matched;
  }

  bool conflict(std::string_view reason, const Expression *base = nullptr,
                std::string_view label = {}) const {
    if (details.size() < 100) {
      Object row{{"id", subject.str()}, {"reason", reason}};
      if (base) {
        row["path"] = base->path;
        row["expression_id"] = base->id.str();
      }
      if (!label.empty())
        row["label"] = label;
      details.emplace_back(std::move(row));
    }
    return false;
  }

  // Align a record by field label, even if a field was added or removed.
  // Leave the entire candidate's type and layout checks to the staging gate.
  bool record(const Expression &base, Expression &ours, Expression &theirs) const {
    struct Field {
      const Expression *before = nullptr;
      Expression *left = nullptr, *right = nullptr;
    };
    std::map<std::string, Field> fields;
    auto collect = [&](auto &expr, auto member) {
      const auto &parts = expr.operation.array();
      if (parts.size() != 2 || parts[1].object().size() != expr.operands.size())
        throw Error("type", "expected record fields");
      size_t index = 0;
      for (const auto &[key, _] : parts[1].object())
        fields[key].*member = &expr.operands[index++];
    };
    collect(base, &Field::before);
    collect(ours, &Field::left);
    collect(theirs, &Field::right);

    Object labels;
    std::vector<Expression> operands;
    for (const auto &[key, field] : fields) {
      auto [before, left, right] = field;
      if (!before) {
        if (left && right && !left->sameValue(*right))
          return conflict("added_both", &base, key);
      } else if (!left || !right) {
        if (auto *survivor = left ? left : right; survivor && *before != *survivor)
          return conflict("delete_modify", before);
        continue;
      } else if (!combine(*before, *left, *right)) {
        return false;
      }
      labels.emplace(key, Value{});
      operands.push_back(std::move(left ? *left : *right));
    }
    ours.operation = Array{"record", std::move(labels)};
    ours.operands = std::move(operands);
    return true;
  }

  // A size change is transparent only if one sequence is an exact ordered
  // subsequence of the other. Check the occurrence IDs and also the source
  // values, so duplicate elements cannot suggest an arbitrary alignment.
  bool resize(const Expression &base, Expression &ours, Expression &theirs) const {
    if (ours.operation == base.operation)
      std::swap(ours, theirs);
    if (theirs.operation != base.operation)
      return conflict("array_resize", &base);
    if (base.tag() == "vector") {
      const auto &before = base.operation.array(), &after = ours.operation.array();
      // A new element type or capacity changes how every operand is used.
      if (before.at(1) != after.at(1) || before.at(2) != after.at(2))
        return conflict("structural_change", &base);
    }
    bool growing = ours.operands.size() > base.operands.size();
    const auto &small = growing ? base.operands : ours.operands;
    const auto &large = growing ? ours.operands : base.operands;
    std::vector<std::optional<size_t>> destination(base.operands.size());
    size_t cursor = 0;
    for (size_t i = 0; i < small.size(); ++i) {
      std::optional<size_t> match;
      for (size_t j = 0; j < large.size(); ++j)
        if (small[i].sameValue(large[j])) {
          if (match)
            return conflict("ambiguous_move", &base);
          match = j;
        }
      if (!match || *match < cursor || small[i] != large[*match])
        return conflict("ambiguous_move", &base);
      destination[growing ? i : *match] = growing ? *match : i;
      cursor = *match + 1;
    }
    for (size_t i = 0; i < destination.size(); ++i) {
      const auto &original = base.operands[i];
      auto &edit = theirs.operands[i];
      if (!destination[i]) {
        if (original != edit)
          return conflict("delete_modify", &original);
      } else {
        if (!retained(edit, original.id))
          return conflict("incompatible_move", &original);
        ours.operands[*destination[i]] = std::move(edit);
      }
    }
    return true;
  }

  // Accumulate into ours. Only the two private trees are modified.
  bool combine(const Expression &base, Expression &ours, Expression &theirs) const {
    // Restoring an old value after replacing a subtree need not restore its
    // occurrence IDs. Preserve those edits even when the code is unchanged.
    if (ours == theirs || base == theirs)
      return true;
    if (base == ours) {
      ours = std::move(theirs);
      return true;
    }
    // Independently inserted identical code may have fresh IDs on each
    // branch. Keep the target's occurrences for the agreed change.
    if (ours.sameValue(theirs) && !base.sameValue(ours))
      return true;

    if (base.id != ours.id || base.id != theirs.id) {
      if (!allowMoves)
        return conflict("replacement", &base);
      if (base.id == ours.id)
        std::swap(ours, theirs);
      if (base.id == theirs.id) {
        // One side inserted a strict wrapper around the original site.
        if (auto *inside = retained(ours, base.id))
          return combine(base, *inside, theirs);
        // Or it removed a wrapper. Keep edits to the surviving site only
        // when the other side left every discarded operation unchanged.
        const Expression *original = nullptr;
        Expression *edited = nullptr;
        if (sameWrapper(base, theirs, ours.id, original, edited) && original)
          return combine(*original, ours, *edited);
      } else if (ours.id == theirs.id) {
        // Both editors agreed on the wrapper insertion or removal and
        // subsequently edited different descendants.
        Expression *left = nullptr, *right = nullptr;
        if (sameWrapper(ours, theirs, base.id, left, right) && left)
          return combine(base, *left, *right);
        if (auto *original = retained(base, ours.id))
          return combine(*original, ours, theirs);
      }
      return conflict("replacement", &base);
    }
    if (base.operands.empty())
      return conflict("overlap", &base);
    if (base.operation != ours.operation || base.operation != theirs.operation) {
      auto op = base.tag();
      if (allowMoves && op == ours.tag() && op == theirs.tag()) {
        if (op == "record")
          return record(base, ours, theirs);
        if (op == "array" || op == "vector")
          return resize(base, ours, theirs);
      }
      return conflict("structural_change", &base);
    }

    auto left = permutation(base, ours), right = permutation(base, theirs);
    if (!left || !right)
      return conflict("ambiguous_move", &base);
    bool movedLeft = !std::ranges::is_sorted(*left);
    bool movedRight = !std::ranges::is_sorted(*right);
    if ((movedLeft || movedRight) &&
        (!allowMoves || !movable(base) || (movedLeft && movedRight && *left != *right)))
      return conflict("incompatible_move", &base);
    if (movedLeft || movedRight)
      crossed(base);
    if (!movedLeft && movedRight) {
      std::swap(ours, theirs);
      std::swap(left, right);
    }
    const bool sameOrder = *left == *right;
    bool valid = true;
    for (size_t i = 0; i < left->size(); ++i) {
      size_t original = (*left)[i];
      size_t other = sameOrder ? i : original;
      valid &= combine(base.operands[original], ours.operands[i], theirs.operands[other]);
    }
    return valid;
  }
};

bool equal(const Value *a, const Value *b) { return a == b || (a && b && *a == *b); }

// Merge top-level user metadata by key. Missing differs from an explicit null.
std::optional<Value> mergeMetadata(const Node &base, const Node &ours, const Node &theirs) {
  Object fields = ours.metadata.object();
  auto apply = [&](const std::string &key, const Value *next) {
    auto *old = base.metadata.find(key), *current = ours.metadata.find(key);
    if (equal(old, next) || equal(current, next))
      return true;
    if (!equal(old, current))
      return false;
    if (next)
      fields[key] = *next;
    else
      fields.erase(key);
    return true;
  };
  for (const auto &[key, value] : theirs.metadata.object())
    if (!apply(key, &value))
      return std::nullopt;
  for (const auto &[key, _] : base.metadata.object())
    if (!theirs.metadata.find(key) && !apply(key, nullptr))
      return std::nullopt;
  return Value(std::move(fields));
}
} // namespace

std::optional<Node> mergeFunction(const Node &base, const Node &ours, const Node &theirs,
                                  Array &details, std::set<NodeID> &arithmeticMoves) try {
  Merge merge{base.id, details,
              !Effects::parse(base.payload.at("effects")).output &&
                  !base.payload.find("capabilities"),
              arithmeticMoves};
  auto metadata = mergeMetadata(base, ours, theirs);
  if (!metadata || encode(*metadata).size() > 64 * 1024) {
    merge.conflict(metadata ? "metadata_limit" : "metadata");
    return std::nullopt;
  }
  auto unchanged = [&](const Node &node) {
    return node.revision == base.revision && node.expressionIDs == base.expressionIDs;
  };
  if (unchanged(ours) || unchanged(theirs) ||
      (ours.revision == theirs.revision && ours.revision != base.revision)) {
    const auto &selected = unchanged(ours) ? theirs : ours;
    return withExpressionIDs(functionNode(base.id, selected.payload, std::move(*metadata)),
                             expressionIDs(selected));
  }

  // A changed calling convention may give an unchanged argument reference
  // a different meaning. Never transplant edits across that boundary.
  for (auto key : {"interface", "effects", "capabilities", "failure", "inline"})
    if (!equal(ours.payload.find(key), base.payload.find(key)) ||
        !equal(theirs.payload.find(key), base.payload.find(key))) {
      merge.conflict(key);
      return std::nullopt;
    }
  auto original = tree(base), left = tree(ours), right = tree(theirs);
  if (!merge.combine(original, left, right))
    return std::nullopt;
  ExpressionIDs ids;
  std::set<NodeID> seen;
  if (!assemble(left, "", ids, seen)) {
    merge.conflict("duplicate_identity", &original);
    return std::nullopt;
  }
  auto payload = base.payload.object();
  payload["body"] = std::move(left.operation);
  return withExpressionIDs(functionNode(base.id, std::move(payload), std::move(*metadata)),
                           ids);
} catch (const Error &error) {
  throw error.atNode(base.id.str());
}

std::optional<Object> guardedMove(Engine &engine, NodeID subject,
                                  const std::set<NodeID> &arithmeticMoves) {
  const auto &node = engine.view().at(subject);
  auto ids = expressionIDs(node);
  auto fn = Function::deserialize(engine.run("type_check", subject).bytes);
  std::optional<Object> conflict;
  auto check = [&](const Site<const Value> &site) {
    auto op = site.expr.op;
    if (conflict || (op != Op::Add && op != Op::Sub && op != Op::Mul) ||
        site.expr.type.kind() != Type::Kind::Float)
      return;
    auto id = ids.at(std::string(site.path));
    if (arithmeticMoves.contains(id))
      conflict.emplace(Object{{"id", subject.str()},
                              {"reason", "guarded_move"},
                              {"expression_id", id.str()},
                              {"path", site.path}});
  };
  std::vector<Type> locals;
  visit(node.payload.at("body"), fn.body, "", 0, locals, check);
  return conflict;
}
std::optional<Object> semanticMergeConflict(const Snapshot &base, const Snapshot &ours,
                                            const Snapshot &theirs) {
  auto changed = [&](const Snapshot &view) {
    std::set<NodeID> ids;
    const auto changes = view.changesFrom(base);
    if (changes.size() > 256)
      throw Error("limit", "reviewed merge exceeds 256 changed bindings per side");
    for (auto id : changes)
      if (view.revisionOf(id) != base.revisionOf(id))
        ids.insert(id);
    return ids;
  };
  auto left = changed(ours), right = changed(theirs);
  if (left.empty() || right.empty())
    return {};
  size_t visits = 0;
  auto lookup = [&](const Snapshot &view, NodeID id) -> std::optional<NodeID> {
    const auto *node = view.find(id);
    if (!node)
      return {};
    if (node->kind == NodeKind::Proof)
      node = &view.at(NodeID::parse(node->payload.at("contract").string()));
    if (node->kind != NodeKind::Contract)
      return {};
    return NodeID::parse(node->payload.at("subject").string());
  };
  auto conflict = [](std::string_view reason, NodeID our, NodeID their, NodeID dependency) {
    return Object{{"id", their.str()},
                  {"against", our.str()},
                  {"reason", reason},
                  {"dependency", dependency.str()}};
  };
  for (const auto *view : {&base, &ours, &theirs}) {
    std::map<NodeID, std::set<NodeID>> requirements;
    for (auto id : left)
      if (auto subject = lookup(*view, id))
        requirements[*subject].insert(id);
    for (auto id : right)
      if (auto subject = lookup(*view, id))
        if (const auto existing = requirements.find(*subject); existing != requirements.end())
          for (auto other : existing->second)
            if (other != id)
              return conflict("shared_requirement", other, id, *subject);
    for (bool reverse : {false, true}) {
      const auto &starting = reverse ? right : left, &opposite = reverse ? left : right;
      for (auto start : starting) {
        std::vector<NodeID> work{start};
        std::set<NodeID> seen{start};
        while (!work.empty()) {
          auto next = work.back();
          work.pop_back();
          if (next != start && opposite.contains(next))
            return reverse ? conflict("changed_dependency", next, start, next)
                           : conflict("changed_dependency", start, next, next);
          if (auto *node = view->find(next))
            for (const auto &edge : node->dependencies) {
              if (++visits > 32768)
                throw Error("limit", "reviewed merge exceeds 32768 dependency visits");
              if (seen.insert(edge.target).second)
                work.push_back(edge.target);
            }
        }
      }
    }
  }
  return {};
}
} // namespace graphc::api
