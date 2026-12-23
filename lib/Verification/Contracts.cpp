#include "../Library/Generics.h"
#include "../Semantics/Invariant.h"
#include "Differentiation.h"
#include "Solver.h"
#include <algorithm>

namespace graphc {
static detail::Specification predicates(const Value &contract, const Signature &sig) {
  return {checkPredicate(contract.at("requires"), sig, false, "contract.requires"),
          checkPostcondition(contract.at("ensures"), sig), sig.effects.output};
}

detail::Specification detail::SummaryBudget::read(const Value &contract, const Signature &sig,
                                                  std::optional<Function> expansion) {
  auto checked = predicates(contract, sig);
  auto charge = [&](auto &self, const Expr &expr) -> void {
    if (!expansion && (expr.op == Op::MemoryLimit || expr.op == Op::MemoryUsed ||
                       expr.op == Op::MemoryPeak))
      throw Error("unsupported", "an entry-only memory contract cannot serve as a summary");
    if (expr.type.width() > remaining)
      throw Error("unsupported", "contract summaries exceed 65536 expression slots");
    remaining -= expr.type.width();
    for (const auto &operand : expr.inputs)
      self(self, operand);
  };
  charge(charge, checked.pre);
  charge(charge, checked.post);
  if (expansion) {
    charge(charge, expansion->body);
    checked.expansion = std::move(expansion);
  }
  return checked;
}

namespace {
using detail::Specification;
static_assert(MaxCallDepth + 2 <= Engine::MaxActiveQueries);

std::vector<NodeID> references(const Value &payload, NodeID contractId) {
  const auto &contract = payload.at("contract");
  if (payload.object().size() != 2u + size_t(payload.find("invariant") != nullptr) +
                                     size_t(payload.find("instance") != nullptr) +
                                     size_t(payload.find("projection") != nullptr) +
                                     size_t(payload.find("arena_calls") != nullptr) ||
      contract.object().size() != 3)
    throw Error("contract",
                "expected subject, contract with requires, ensures and "
                "assumptions, and optional invariant, projection, instance or arena_calls");
  contract.at("requires");
  contract.at("ensures");
  std::vector<NodeID> assumptions;
  const auto &items = contract.at("assumptions").array();
  for (size_t i = 0; i < items.size(); ++i) {
    try {
      assumptions.push_back(NodeID::parse(items[i].string()));
    } catch (const Error &e) {
      auto index = std::to_string(i);
      Error error(e.code,
                  "contract.assumptions[" + index +
                      "] must reference a contract UUID; put predicates in requires "
                      "or ensures: " +
                      e.what(),
                  contractId.str());
      error.location = DiagnosticLocation{"contract.assumptions", "/" + index, "reference"};
      throw error;
    }
  }
  if (auto *projection = payload.find("projection")) {
    if (*projection != "graphc.guarantee/1" || assumptions.empty() ||
        assumptions.size() > 16 || payload.object().size() != 3)
      throw Error("contract", "expected graphc.guarantee/1 with 1..16 source contracts "
                              "and no other proof annotation");
  }
  if (auto *calls = payload.find("arena_calls")) {
    if (calls->array().empty() || calls->array().size() > 8 || payload.find("instance") ||
        payload.find("invariant"))
      throw Error(
          "contract",
          "expected 1..8 explicit arena call obligations without induction or instantiation");
    std::optional<NodeID> prior;
    for (auto &ref : calls->array()) {
      auto id = NodeID::parse(ref.string());
      if ((prior && *prior >= id) || std::ranges::find(assumptions, id) == assumptions.end())
        throw Error("contract",
                    "arena_calls must be a sorted, distinct subset of assumptions");
      prior = id;
    }
  }
  return assumptions;
}
std::vector<Dependency> edges(NodeID subject, const std::vector<NodeID> &assumptions,
                              const Value *instance = nullptr) {
  std::vector<Dependency> result{{subject, DependencyKind::Implementation}};
  for (auto id : assumptions)
    result.push_back({id, DependencyKind::Contract});
  if (instance)
    result.push_back({library::instanceSource(*instance), DependencyKind::Environment});
  std::sort(result.begin(), result.end());
  return result;
}
std::string outcome(NodeID subject, Status status, Object details) {
  return encode(Object{
      {"status", name(status)}, {"subject", subject.str()}, {"details", std::move(details)}});
}

struct Claim {
  Function fn;
  Specification spec;
  detail::Summaries callees;
  std::vector<std::pair<NodeID, NodeID>> assumptions;
};

enum class Purpose { Verify, Export };

// Model one arbitrary call to the subject under its established contracts.
// Only the interface is an input to this implication. Reading the actual
// body here would unnecessarily bind the projection to an implementation.
Function projectionCall(Context &ctx, NodeID id, NodeID subject) {
  auto sig = readSignature(ctx, subject);
  if (sig.effects != Effects{} || sig.hasCollections() || !sig.capabilities.empty())
    throw Error("unsupported", "guarantee projection requires pure inline values", id.str());
  Expr call{Op::Call, sig.result, 0, subject};
  for (const auto &param : sig.parameters)
    call.inputs.push_back({Op::Argument, param, int64_t(call.inputs.size())});
  return {id, sig, std::move(call), {{subject, sig}}};
}

Claim prepare(Context &ctx, NodeID id, const SemanticRead &node, NodeID subject,
              Purpose purpose) {
  auto assumptions = references(node.payload, id);
  if (edges(subject, assumptions, node.payload.find("instance")) != node.dependencies ||
      !std::is_sorted(assumptions.begin(), assumptions.end()) ||
      std::adjacent_find(assumptions.begin(), assumptions.end()) != assumptions.end())
    throw Error("contract", "contract edges or assumption order mismatch", id.str());
  bool projecting = node.payload.find("projection");
  auto fn = projecting ? projectionCall(ctx, id, subject)
                       : Function::deserialize(ctx.query("type_check", subject));
  auto spec = predicates(node.payload.at("contract"), fn.sig);
  auto *calls = node.payload.find("arena_calls");
  if (calls && !fn.sig.effects.memory)
    throw Error("unsupported", "arena_calls requires the memory effect", id.str());
  spec.sharedArena = calls != nullptr;
  bool fresh = detail::needsFreshArena(fn, spec);
  detail::requireModeledMemory(fn, fresh, spec.sharedArena, spec.sharedArena);
  if (fresh && node.payload.find("invariant"))
    throw Error("unsupported", "inductive checkpoints do not capture mutable storage",
                subject.str());
  if (!fn.sig.capabilities.empty())
    throw Error("unsupported", "external calls have no formal model", subject.str());
  if (const auto *invariant = node.payload.find("invariant"))
    spec.invariant = detail::checkInvariant(*invariant, fn);
  Claim claim{std::move(fn), std::move(spec), {}, {}};
  if (assumptions.size() > MaxExpressionOperations)
    throw Error("unsupported", "more than 4096 contract assumptions", id.str());
  detail::SummaryBudget budget;
  for (auto assumed : assumptions) {
    if (assumed == id || ctx.kind(assumed) != NodeKind::Contract)
      throw Error("unsupported", "invalid or recursive proof assumption", id.str());
    auto projection = ctx.facet(assumed, DependencyKind::Contract);
    auto callee = NodeID::parse(projection.at("subject").string());
    if (projecting && callee != subject)
      throw Error("unsupported", "guarantee source must describe the same subject", id.str());
    if ((!projecting && callee == subject) || !claim.fn.callees.contains(callee))
      throw Error("unsupported",
                  "each assumption must describe a non-recursive direct callee", id.str());
    bool expand = calls && std::ranges::find(calls->array(), Value(assumed.str())) !=
                               calls->array().end();
    if (claim.spec.sharedArena && !expand && claim.fn.callees.at(callee).hasCollections())
      throw Error("unsupported",
                  "collection calls in a shared arena require explicit expansion",
                  callee.str());
    auto &cases = claim.callees[callee];
    if (!cases.empty() && (expand || cases.front().expansion))
      throw Error("unsupported", "expected exactly one contract for an expanded call",
                  assumed.str());
    std::optional<Function> expansion;
    if (expand) {
      // Read the actual checked implementation. A summary's postcondition
      // alone never justifies a call with an already-populated arena.
      auto child = Function::deserialize(ctx.query("type_check", callee));
      if (!child.sig.effects.memory || !child.sig.capabilities.empty() ||
          !child.callees.empty())
        throw Error("unsupported", "an expanded call must be a closed memory function",
                    callee.str());
      detail::requireModeledMemory(child, true);
      expansion = std::move(child);
    } else if (purpose == Purpose::Export && claim.fn.callees.at(callee).effects.memory &&
               cases.empty()) {
      // Export has no proof result to inspect. Verification instead depends
      // on the checked scope below for ordinary reusable summaries.
      if (ctx.read(assumed).payload.find("arena_calls"))
        throw Error("unsupported", "a shared arena entry cannot serve as a summary",
                    assumed.str());
      detail::requireModeledMemory(Function::deserialize(ctx.query("type_check", callee)));
    }
    cases.push_back(budget.read(projection.at("contract"), claim.fn.callees.at(callee),
                                std::move(expansion)));
    claim.assumptions.emplace_back(assumed, callee);
  }
  if (!projecting && claim.fn.callees.contains(subject)) {
    const auto &sig = claim.fn.sig;
    const auto &params = sig.parameters;
    auto rank = std::ranges::find_if(params, &Type::recursive);
    if (rank == params.end() || sig.effects != Effects{} || sig.hasCollections() ||
        claim.spec.invariant || node.payload.find("instance"))
      throw Error("unsupported",
                  "recursion requires a pure function with a decreasing recursive variant",
                  subject.str());
    // Strong induction, internal to this obligation. No recursive query
    // dependency, user assumption or freely reusable hypothesis.
    auto hypothesis = budget.read(node.payload.at("contract"), sig);
    hypothesis.descent = static_cast<size_t>(rank - params.begin());
    claim.callees[subject].push_back(std::move(hypothesis));
  }
  if (claim.callees.size() != claim.fn.callees.size())
    throw Error("unsupported", "supply a proved contract for each direct callee", id.str());
  return claim;
}

std::string exportFormula(Context &ctx, NodeID id, const Value &) {
  auto node = ctx.read(id);
  if (node.kind != NodeKind::Contract)
    throw Error("contract", "expected a contract", id.str());
  auto claim = prepare(ctx, id, node, NodeID::parse(node.payload.at("subject").string()),
                       Purpose::Export);
  // Only formulas are exported here. Rendering does not endorse assumptions.
  auto script = detail::renderSMT(claim.fn, claim.spec, claim.callees);
  if (auto it = claim.callees.find(claim.fn.id); it != claim.callees.end())
    if (auto pos = it->second.front().descent)
      script.emplace("induction",
                     Object{{"measure", "node_count"},
                            {"parameter", *pos},
                            {"capacity", claim.fn.sig.parameters[*pos].nodeCapacity()}});
  return encode(script);
}

std::string verifyContract(Context &ctx, NodeID id, SolverOptions options) {
  auto node = ctx.read(id);
  if (node.kind != NodeKind::Contract)
    throw Error("contract", "expected a contract", id.str());
  auto subject = NodeID::parse(node.payload.at("subject").string());
  try {
    auto claim = prepare(ctx, id, node, subject, Purpose::Verify);
    if (node.payload.find("instance"))
      return outcome(subject, Status::Proven,
                     library::verifyInstance(ctx, node, claim.fn, claim.spec.pre, options));
    int64_t depth = 1;
    for (auto [assumed, callee] : claim.assumptions) {
      // The child's output is the checked guarantee, not its implementation or
      // proof transcript. It can only be reused after validating the child's trace.
      auto guarantee = decode(ctx.query("verify_contract", assumed));
      if (guarantee.at("status").string() != "proven" ||
          guarantee.at("subject").string() != callee.str()) {
        ctx.nonReusable();
        return outcome(
            subject, Status::Unsupported,
            {{"reason", "unestablished assumption"}, {"obligation", assumed.str()}});
      }
      const auto &details = guarantee.at("details");
      if (details.find("memory_scope") && !claim.callees.at(callee).front().expansion)
        throw Error("unsupported", "an entry-only memory contract cannot serve as a summary",
                    assumed.str());
      // A projection is a logical step. It adds no runtime call frame.
      auto additional = node.payload.find("projection") ? 0 : 1;
      depth = std::max(depth, additional + details.at("depth_bound").integer());
    }
    std::optional<size_t> descent;
    if (auto it = claim.callees.find(subject); it != claim.callees.end()) {
      descent = it->second.front().descent;
      if (descent)
        depth += claim.fn.sig.parameters[*descent].nodeCapacity() - 1;
    }
    if (depth > MaxCallDepth)
      throw Error("unsupported", "static call depth exceeds the execution limit");
    auto result = detail::prove(ctx, id, claim.fn, claim.spec, claim.callees, options);
    if (result.status == Status::Timeout || result.status == Status::Unknown)
      ctx.nonReusable();
    result.details.emplace("depth_bound", depth);
    if (descent)
      result.details.emplace("induction",
                             Object{{"measure", "node_count"}, {"parameter", *descent}});
    if (auto *projection = node.payload.find("projection"))
      result.details.emplace("projection", *projection);
    if (detail::needsFreshArena(claim.fn, claim.spec))
      result.details.emplace("memory_scope", "fresh_arena");
    if (auto *calls = node.payload.find("arena_calls"))
      result.details.emplace("expanded_obligations", *calls);
    result.details.emplace("statement", detail::statementHash(node.payload).hex());
    return outcome(subject, result.status, std::move(result.details));
  } catch (const Error &error) {
    if (error.code != "unsupported" && error.code != "query_cycle")
      throw;
    ctx.nonReusable();
    return outcome(subject, Status::Unsupported, {{"reason", error.what()}});
  }
}

std::string verifyProof(Context &ctx, NodeID id, const Value &) {
  auto node = ctx.read(id);
  auto contract = NodeID::parse(node.payload.at("contract").string());
  if (node.kind != NodeKind::Proof || node.payload.object().size() != 1 ||
      node.dependencies != std::vector<Dependency>{{contract, DependencyKind::Contract}} ||
      ctx.kind(contract) != NodeKind::Contract)
    throw Error("proof", "expected a reference to a contract obligation", id.str());
  return ctx.query("verify_contract", contract);
}
} // namespace

// The proof annotation is a local dependency of the verification query.
// Callers consume the theorem only after validating the child's proof.
Digest detail::statementHash(const Value &payload) {
  return hash("statement", encode(Object{{"subject", payload.at("subject")},
                                         {"contract", payload.at("contract")}}));
}

Node makeContract(NodeID id, NodeID subject, Value pre, Value post,
                  std::vector<NodeID> assumptions, Value metadata,
                  std::optional<Value> invariant) {
  std::sort(assumptions.begin(), assumptions.end());
  if (std::adjacent_find(assumptions.begin(), assumptions.end()) != assumptions.end())
    throw Error("contract", "duplicate contract assumption", id.str());
  Array ids;
  for (auto assumption : assumptions)
    ids.emplace_back(assumption.str());
  Object formula{{"requires", std::move(pre)},
                 {"ensures", std::move(post)},
                 {"assumptions", std::move(ids)}};
  Object payload{{"subject", subject.str()}, {"contract", std::move(formula)}};
  if (invariant)
    payload.emplace("invariant", std::move(*invariant));
  return Node(id, NodeKind::Contract, std::move(payload), edges(subject, assumptions),
              std::move(metadata));
}
Node contractNode(NodeID id, Value payload, Value metadata) {
  const auto &contract = payload.at("contract");
  std::optional<Value> invariant;
  if (const auto *predicate = payload.find("invariant"))
    invariant = *predicate;
  auto claim =
      makeContract(id, NodeID::parse(payload.at("subject").string()), contract.at("requires"),
                   contract.at("ensures"), references(payload, id), std::move(metadata),
                   std::move(invariant));
  auto *instance = payload.find("instance");
  if (auto *projection = payload.find("projection")) {
    auto annotated = claim.payload.object();
    annotated["projection"] = *projection;
    return Node(id, NodeKind::Contract, std::move(annotated), claim.dependencies,
                claim.metadata);
  }
  if (auto *calls = payload.find("arena_calls")) {
    auto annotated = claim.payload.object();
    annotated["arena_calls"] = *calls;
    return Node(id, NodeKind::Contract, std::move(annotated), claim.dependencies,
                claim.metadata);
  }
  if (!instance)
    return claim;
  auto subject = NodeID::parse(payload.at("subject").string());
  return Node(id, NodeKind::Contract, payload,
              edges(subject, references(payload, id), instance), claim.metadata);
}
Node makeProof(NodeID id, NodeID contract, Value metadata) {
  return Node(id, NodeKind::Proof, Object{{"contract", contract.str()}},
              {{contract, DependencyKind::Contract}}, std::move(metadata));
}

void detail::registerContracts(Engine &engine, SolverOptions options) {
  registerDifferentiation(engine);
  library::registerGenericQuery(engine, options);
  engine.define("smt", GRAPHC_SMT_VERSION, smtIdentity(), exportFormula);
  auto environment = solverIdentity(options).object();
  environment["violation_bv_sort_ac"] = SortedViolationLogic;
  engine.define("verify_contract", GRAPHC_CONTRACT_VERSION, environment,
                [options](Context &ctx, NodeID id, const Value &) {
                  return verifyContract(ctx, id, options);
                });
  engine.define("verify_proof", GRAPHC_CONTRACT_VERSION, environment, verifyProof);
}
} // namespace graphc
