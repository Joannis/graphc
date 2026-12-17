#include "graphc/Verification/Equivalence.h"
#include "../Semantics/Sites.h"
#include "Relation.h"
#include <algorithm>

namespace graphc {
namespace {
using detail::Closure;

// A query context can only read one graph. Resolve both sides independently
// and pass the fingerprints of their complete typed inputs to a private query.
// At a contract boundary the observable input is the established theorem and
// signature. Revalidate its proof, including all dependencies, before lookup.
class Side {
public:
  Engine engine;
  detail::Program program;

  Side(Store &store, Snapshot view, const EquivalenceOptions &options,
       std::vector<NodeID> contracts)
      : engine(store, std::move(view), options.cache) {
    registerSemantics(engine);
    detail::registerContracts(engine, options.solver);
    if (contracts.size() > 256)
      throw Error("limit", "expected at most 256 contract IDs per side");
    std::sort(contracts.begin(), contracts.end());
    if (std::adjacent_find(contracts.begin(), contracts.end()) != contracts.end())
      throw Error("contract", "duplicate equivalence contract");
    for (auto id : contracts) {
      const auto &node = engine.view().at(id);
      if (node.kind != NodeKind::Contract)
        throw Error("contract", "expected a contract UUID", id.str());
      boundaries[NodeID::parse(node.payload.at("subject").string())].push_back(id);
    }
  }

  Closure prepare(NodeID root) {
    auto result = load(root, 0);
    if (!boundaries.empty()) {
      std::set<NodeID> visited;
      auto visit = [&](auto &self, NodeID id) -> void {
        if (!visited.insert(id).second || boundaries.contains(id))
          return;
        for (const auto &[callee, sig] : program.functions.at(id).callees)
          self(self, callee);
      };
      visit(visit, root);
      for (const auto &[id, claims] : boundaries)
        if (!visited.contains(id))
          throw Error("contract", "contract is outside the expanded call graph",
                      claims.front().str());
    }
    return result;
  }

  const Closure &closure(NodeID id) const { return program.closures.at(id); }

  // Site numbers are semantic. Resolve the current source path after cache
  // lookup so a metadata or occurrence edit never enters the proof identity.
  void locate(Object &example) const {
    auto it = example.find("site");
    if (it == example.end())
      return;
    auto id = NodeID::parse(example.at("node").string());
    const auto &node = engine.view().at(id);
    auto location =
        detail::sourceLocation("body", node.payload.at("body"), it->second.unsignedInteger());
    auto ids = expressionIDs(node);
    auto occurrence = ids.find(location.path);
    if (occurrence == ids.end())
      throw Error("encoding", "missing identity for guard site", id.str());
    example["location"] = describeLocation(location);
    example["expression_id"] = occurrence->second.str();
    example["revision"] = node.revision.hex();
  }

private:
  std::map<NodeID, std::vector<NodeID>> boundaries;
  std::set<NodeID> active;
  size_t remaining = 64 * 1024 * 1024;
  detail::SummaryBudget budget;

  Closure load(NodeID id, int64_t live) {
    if (live >= MaxCallDepth)
      throw Error("unsupported", "static call depth exceeds the execution limit", id.str());
    auto &ready = program.closures;
    if (auto found = ready.find(id); found != ready.end())
      return found->second;
    if (!active.insert(id).second)
      throw Error("unsupported", "recursive call graph", id.str());
    struct Frame {
      std::set<NodeID> &active;
      NodeID id;
      size_t &remaining;
      size_t reserved = 0;
      ~Frame() {
        active.erase(id);
        remaining += reserved;
      }
    } frame{active, id, remaining};
    if (active.size() + ready.size() > 4096)
      throw Error("unsupported", "comparison exceeds 4096 functions per side", id.str());
    auto checked = engine.run("type_check", id);
    if (checked.bytes.size() > remaining)
      throw Error("unsupported", "comparison exceeds 64 MiB of typed functions per side",
                  id.str());
    // Reserve room while descending. Keep only the charges for functions
    // we retain if a comparison fails and the checker is used again.
    frame.reserved = checked.bytes.size();
    remaining -= frame.reserved;
    auto fn = Function::deserialize(checked.bytes);
    bool storage = false;
    try {
      detail::requireModeledMemory(fn);
    } catch (const Error &error) {
      if (error.code != "unsupported" || !fn.sig.hasCollections() || !boundaries.empty())
        throw;
      storage = true;
    }
    if (!fn.sig.capabilities.empty())
      throw Error("unsupported", "external calls have no formal model", id.str());

    int64_t depth = 1;
    Array key{1, id.str()};
    if (auto cut = boundaries.find(id); cut != boundaries.end()) {
      key.emplace_back("guarantees");
      key.emplace_back(fn.sig.description());
      std::vector<detail::Specification> cases;
      auto available = budget;
      for (auto claim : cut->second) {
        auto proof = engine.run("verify_contract", claim);
        auto result = decode(proof.bytes);
        if (result.at("status").string() != "proven" ||
            result.at("subject").string() != id.str() || !proof.reusable)
          throw Error("unsupported", "unestablished equivalence contract", claim.str());
        const auto &payload = engine.view().at(claim).payload;
        const auto &details = result.at("details");
        if (detail::statementHash(payload).hex() != details.at("statement").string())
          throw Error("corrupt", "contract statement mismatch", claim.str());
        depth = std::max(depth, details.at("depth_bound").integer());
        key.emplace_back(Array{claim.str(), proof.output.hex()});
        cases.push_back(available.read(payload.at("contract"), fn.sig));
      }
      budget = available;
      program.summaries.emplace(id, std::move(cases));
    } else {
      key.emplace_back("body");
      key.emplace_back(checked.output.hex());
      for (const auto &[callee, sig] : fn.callees) {
        auto child = load(callee, live + 1);
        storage |= child.storage;
        depth = std::max(depth, child.depth + 1);
        key.emplace_back(Array{callee.str(), child.digest.hex()});
      }
    }
    if (depth > MaxCallDepth)
      throw Error("unsupported", "static call depth exceeds the execution limit", id.str());
    program.functions.emplace(id, std::move(fn));
    Closure closure{hash("equivalence-closure", encode(key)), checked.output, depth, storage};
    ready.emplace(id, closure);
    frame.reserved = 0;
    return closure;
  }
};
} // namespace

struct EquivalenceChecker::Impl {
  Side left, right;

  Object parameters(NodeID a, NodeID b, const Value &precondition) const {
    return {{"left", a.str()},
            {"left_closure", left.closure(a).digest.hex()},
            {"right_closure", right.closure(b).digest.hex()},
            {"requires", precondition}};
  }

  // Walk identical typed contexts to the first changed implementation on
  // each path. The whole program is depth checked in both views. Unchanged
  // folds need no unrolling when every changed application is substitutable.
  std::optional<detail::SolverResult> compose(Context &ctx, NodeID root) const {
    std::set<NodeID> visited, changes;
    std::vector<NodeID> work{root};
    while (!work.empty()) {
      auto id = work.back();
      work.pop_back();
      if (!visited.insert(id).second)
        continue;
      const auto &a = left.closure(id), &b = right.closure(id);
      if (a.digest == b.digest)
        continue;
      const auto &fn = left.program.functions.at(id);
      if (a.implementation == b.implementation) {
        for (const auto &[callee, signature] : fn.callees)
          work.push_back(callee);
        continue;
      }
      // A writer may fail after different discarded prefixes. Equivalence
      // on an empty buffer alone cannot justify substitution after a write.
      if (id == root || fn.sig.effects.output || changes.size() >= detail::MaxSubproofs ||
          fn.sig != right.program.functions.at(id).sig)
        return {};
      changes.insert(id);
    }

    Array premises;
    for (auto id : changes) {
      auto claim = decode(ctx.query("equivalence", id, parameters(id, id, true)));
      // A counterexample at a callee may never reach the caller. Try the
      // exact comparison instead of lifting any negative result.
      if (claim.at("status").string() != "proven")
        return {};
      premises.emplace_back(id.str());
    }
    return detail::SolverResult{Status::Proven,
                                {{"mode", changes.empty() ? "identity" : "congruence"},
                                 {"premises", std::move(premises)}}};
  }

  Impl(Store &store, Snapshot a, Snapshot b, EquivalenceOptions options)
      : left(store, std::move(a), options, std::move(options.leftContracts)),
        right(store, std::move(b), options, std::move(options.rightContracts)) {
    auto solver = options.solver;
    auto environment = detail::solverIdentity(solver).object();
    environment["max_subproofs"] = detail::MaxSubproofs;
    environment["max_shared_calls"] = detail::MaxSharedCalls;
    environment["shared_logic"] = "ALL";
    right.engine.define(
        "equivalence", GRAPHC_EQUIVALENCE_VERSION, std::move(environment),
        [this, solver](Context &ctx, NodeID id, const Value &request) {
          auto source = NodeID::parse(request.at("left").string());
          const auto &sig = left.program.functions.at(source).sig;
          auto pre = checkPredicate(request.at("requires"), sig, false, "requires");
          std::optional<detail::SolverResult> outcome;
          bool unconditional = pre.op == Op::Boolean && pre.number &&
                               left.program.summaries.empty() &&
                               right.program.summaries.empty();
          if (left.closure(source).storage || right.closure(id).storage) {
            if (!unconditional)
              throw Error("unsupported",
                          "storage congruence requires an unconditional comparison");
            auto proveCallee = [&](NodeID child) {
              auto result =
                  decode(ctx.query("equivalence", child, parameters(child, child, true)));
              return parseStatus(result.at("status").string());
            };
            outcome = detail::compareStorage(ctx, left.program, source, right.program, id,
                                             solver, proveCallee);
          } else if (source == id && unconditional)
            outcome = compose(ctx, id);
          if (!outcome)
            outcome = detail::comparePrograms(ctx, left.program, source, right.program, id,
                                              pre, solver);
          if (outcome->status != Status::Proven && outcome->status != Status::Disproven)
            ctx.nonReusable();
          return encode(Object{{"status", name(outcome->status)},
                               {"details", std::move(outcome->details)}});
        });
  }

  EquivalenceResult compare(NodeID a, NodeID b, const Value &precondition) {
    auto before = left.prepare(a), after = right.prepare(b);
    if (left.program.functions.at(a).sig != right.program.functions.at(b).sig)
      throw Error("unsupported", "function signatures or effects differ");
    auto answer = right.engine.run("equivalence", b, parameters(a, b, precondition));
    auto result = decode(answer.bytes);
    auto details = result.at("details").object();
    details["left_depth"] = before.depth;
    details["right_depth"] = after.depth;
    details.try_emplace("mode",
                        left.program.summaries.empty() && right.program.summaries.empty()
                            ? "exact"
                            : "contracts");
    if (auto it = details.find("counterexample"); it != details.end()) {
      auto &example = std::get<Object>(it->second.data);
      left.locate(std::get<Object>(example.at("left").data));
      right.locate(std::get<Object>(example.at("right").data));
    }
    return {a,
            b,
            parseStatus(result.at("status").string()),
            std::move(details),
            answer.identity,
            answer.reusable};
  }
};

Object EquivalenceResult::value() const {
  Object result{{"id", left.str()},       {"target", right.str()}, {"ok", proven()},
                {"status", name(status)}, {"reusable", reusable},  {"details", details}};
  if (key)
    result["key"] = key->hex();
  return result;
}

EquivalenceChecker::EquivalenceChecker(Store &store, Snapshot left, Snapshot right,
                                       EquivalenceOptions options)
    : impl(std::make_unique<Impl>(store, std::move(left), std::move(right),
                                  std::move(options))) {}
EquivalenceChecker::~EquivalenceChecker() = default;

EquivalenceResult EquivalenceChecker::compare(NodeID left, NodeID right,
                                              const Value &precondition) {
  try {
    return impl->compare(left, right, precondition);
  } catch (const Error &error) {
    if (error.code != "unsupported" && error.code != "query_cycle")
      throw;
    Object details{{"reason", error.what()}};
    if (!error.node.empty())
      details["node"] = error.node;
    return {left, right, Status::Unsupported, std::move(details)};
  }
}

Value EquivalenceChecker::statistics(bool verbose) const {
  auto total = graphc::statistics(impl->right.engine, verbose).object();
  auto source = graphc::statistics(impl->left.engine, verbose);
  for (const auto &[key, count] : source.object()) {
    if (key == "queries")
      total["left_queries"] = count;
    else
      total[key] = total.at(key).unsignedInteger() + count.unsignedInteger();
  }
  return total;
}
} // namespace graphc
