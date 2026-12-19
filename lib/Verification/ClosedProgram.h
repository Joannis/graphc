#pragma once
#include "Relation.h"
#include <algorithm>
#include <set>

namespace graphc::detail {
// Check semantic fields. ABI lanes alone cannot distinguish floating
// payloads from other values that also travel as 64-bit words.
inline void discrete(const Type &type) {
  using Kind = Type::Kind;
  if (type.indirect())
    throw Error("unsupported", "finite analysis requires inline values");
  if (type.kind() == Kind::Float || type.kind() == Kind::Range)
    throw Error("unsupported", "finite analysis requires discrete values");
  if (!type.scalar() && type.kind() != Kind::Enum)
    for (size_t i = 0; i < type.length(); ++i)
      discrete(type.part(i));
}

// Read an acyclic typed program exclusively through tracked queries.
// Limit depth along every path, including a shared callee reached twice.
template <class Check> Program readProgram(Context &ctx, NodeID root, Check check) {
  Program program;
  std::set<NodeID> live;
  size_t remaining = 16 * 1024 * 1024;
  auto visit = [&](auto &self, NodeID id) -> Closure {
    if (auto it = program.closures.find(id); it != program.closures.end())
      return it->second;
    if (live.size() >= MaxCallDepth || !live.insert(id).second)
      throw Error("unsupported", "recursive or deep call graph", id.str());
    if (live.size() + program.functions.size() > 256)
      throw Error("limit", "expected at most 256 functions", id.str());
    auto bytes = ctx.query("type_check", id);
    if (bytes.size() > remaining)
      throw Error("limit", "typed program exceeds 16 MiB", id.str());
    remaining -= bytes.size();
    auto fn = Function::deserialize(bytes);
    check(fn);
    auto digest = hash("blob", bytes);
    Array key{1, id.str(), "body", digest.hex()};
    int64_t depth = 1;
    for (auto &[child, signature] : fn.callees) {
      auto closure = self(self, child);
      depth = std::max(depth, closure.depth + 1);
      key.emplace_back(Array{child.str(), closure.digest.hex()});
    }
    if (depth > MaxCallDepth)
      throw Error("unsupported", "call graph exceeds worker depth", id.str());
    live.erase(id);
    program.functions.emplace(id, std::move(fn));
    Closure closure{hash("equivalence-closure", encode(key)), digest, depth, false};
    program.closures.emplace(id, closure);
    return closure;
  };
  visit(visit, root);
  return program;
}

inline Program closedProgram(Context &ctx, NodeID root) {
  return readProgram(ctx, root, [](const Function &fn) {
    if (fn.taskGroup || fn.sig.effects != Effects{} || !fn.sig.capabilities.empty() ||
        fn.sig.hasCollections())
      throw Error("unsupported", "expected pure inline values without tasks or host calls",
                  fn.id.str());
  });
}
} // namespace graphc::detail
