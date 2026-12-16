#include "graphc/Verification/Verification.h"

namespace graphc {
namespace {
// Preserve each checked predicate and its syntactic control context. There
// is no attempt to decide semantic equivalence of rewritten predicates here.
void collect(const Value &expr, Array &path, std::set<Digest> &guards) {
  const auto *args = std::get_if<Array>(&expr.data);
  if (!args || args->empty())
    return;
  if (path.size() > MaxExpressionDepth)
    throw Error("limit", "expression nesting exceeds 48");
  const auto &op = args->front().string();
  if (op == "literal")
    return;
  if (op == "record" && args->size() == 2) {
    for (const auto &[field, element] : args->at(1).object()) {
      path.emplace_back(Array{"record", field});
      collect(element, path, guards);
      path.pop_back();
    }
    return;
  }
  if (op == "assert" && args->size() == 3)
    guards.insert(hash("assertion", encode(Array{path, (*args)[1]})));
  for (size_t i = 1; i < args->size(); ++i) {
    if (((op == "if" && args->size() == 4) || (op == "assert" && args->size() == 3)) &&
        i >= 2)
      path.emplace_back(Array{op, i, hash("predicate", encode((*args)[1])).hex()});
    else if (op == "let" && i == 2)
      path.emplace_back(Array{op, i, hash("initializer", encode((*args)[1])).hex()});
    else if (op == "fold" && i == 4)
      // The next check may observe the entire previous step. Protect its
      // recurrence and its reachability as well as the guard itself.
      path.emplace_back(Array{op, i, hash("recurrence", encode(expr)).hex()});
    else
      path.emplace_back(i);
    collect((*args)[i], path, guards);
    path.pop_back();
  }
}
std::set<Digest> assertions(const Value &body) {
  Array path;
  std::set<Digest> guards;
  collect(body, path, guards);
  return guards;
}
} // namespace

AssertionChanges assertionChanges(const Value &oldBody, const Value &newBody) {
  auto old = assertions(oldBody), now = assertions(newBody);
  AssertionChanges delta;
  for (auto id : old)
    delta.removed += !now.contains(id);
  for (auto id : now)
    delta.added += !old.contains(id);
  return delta;
}
} // namespace graphc
