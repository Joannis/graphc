#include "graphc/Verification/SMT.h"
#include "Solver.h"
#include <algorithm>

namespace graphc {
namespace {
NodeID contractFor(const Snapshot &snapshot, NodeID id) {
  const auto &node = snapshot.at(id);
  if (node.kind == NodeKind::Contract)
    return id;
  if (node.kind != NodeKind::Proof)
    throw Error("contract", "expected a contract or proof UUID", id.str());
  auto target = NodeID::parse(node.payload.at("contract").string());
  if (node.payload.object().size() != 1 ||
      node.dependencies != std::vector<Dependency>{{target, DependencyKind::Contract}} ||
      snapshot.at(target).kind != NodeKind::Contract)
    throw Error("proof", "invalid contract reference", id.str());
  return target;
}

Object describe(std::string_view text, std::string_view required) {
  return Object{{"bytes", text.size()},
                {"digest", hash("smtlib2", text).hex()},
                {"required", required}};
}
} // namespace

Object SMTObligation::summary() const {
  Array ids;
  for (auto id : assumptions)
    ids.emplace_back(id.str());
  Object result{{"format", 1},
                {"contract", contract.str()},
                {"subject", subject.str()},
                {"revision", revision.hex()},
                {"implementation", implementation.hex()},
                {"statement", statement.hex()},
                {"assumptions", std::move(ids)},
                {"logic", logic},
                {"domain", describe(domain, "sat")},
                {"violation", describe(violation, "unsat")}};
  if (freshArena)
    result["memory_scope"] = "fresh_arena";
  if (projection)
    result["projection"] = "graphc.guarantee/1";
  if (!induction.isNull())
    result["induction"] = induction;
  return result;
}

SMTObligation smtObligation(Engine &engine, NodeID id) {
  const auto &view = engine.view();
  auto contract = contractFor(view, id);
  const auto &node = view.at(contract);
  auto result = decode(engine.run("smt", contract).bytes);
  auto subject = NodeID::parse(node.payload.at("subject").string());
  std::vector<NodeID> assumptions;
  for (const auto &ref : node.payload.at("contract").at("assumptions").array())
    assumptions.push_back(NodeID::parse(ref.string()));
  return {contract,
          subject,
          node.revision,
          view.at(subject).revision,
          detail::statementHash(node.payload),
          std::move(assumptions),
          result.at("logic").string(),
          result.at("domain").string(),
          result.at("violation").string(),
          result.at("fresh_arena").boolean(),
          node.payload.find("projection") != nullptr,
          result.find("induction") ? result.at("induction") : Value{}};
}

SMTPlan smtPlan(Engine &engine, std::optional<NodeID> root) {
  const auto &view = engine.view();
  auto ids =
      root ? std::vector<NodeID>{*root} : view.select({NodeKind::Contract, NodeKind::Proof});
  if (ids.empty())
    throw Error("contract", "no contracts to export");
  SMTPlan plan;
  std::map<NodeID, int64_t> depths;
  size_t remaining = 128 * 1024 * 1024;
  // A zero in depths marks an active obligation. Completed obligations can
  // be shared by multiple callers, including in cache-disabled mode.
  auto add = [&](auto &self, NodeID id, int64_t live) -> int64_t {
    if (live >= Engine::MaxActiveQueries)
      throw Error("unsupported", "SMT plan exceeds the proof nesting limit", id.str());
    auto [slot, fresh] = depths.emplace(id, 0);
    if (!fresh) {
      if (!slot->second)
        throw Error("unsupported", "recursive proof assumptions", id.str());
      return slot->second;
    }
    if (depths.size() > 4096)
      throw Error("limit", "SMT export exceeds 4096 contracts");
    auto item = smtObligation(engine, id);
    size_t bytes = item.domain.size() + item.violation.size() + item.assumptions.size() * 40;
    if (bytes > remaining)
      throw Error("limit", "SMT export exceeds 128 MiB");
    remaining -= bytes;
    int64_t depth = 1;
    for (auto child : item.assumptions)
      depth = std::max(depth, (item.projection ? 0 : 1) + self(self, child, live + 1));
    if (!item.induction.isNull())
      depth += item.induction.at("capacity").integer() - 1;
    if (depth > MaxCallDepth)
      throw Error("unsupported", "static call depth exceeds the execution limit", id.str());
    slot->second = depth;
    plan.obligations.push_back(std::move(item));
    return depth;
  };
  for (auto id : ids)
    plan.depthBound = std::max(plan.depthBound, add(add, contractFor(view, id), 0));
  return plan;
}
} // namespace graphc
