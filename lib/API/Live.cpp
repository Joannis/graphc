#include "Internal.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/Input.h"
#include "graphc/Verification/Library.h"
#include <limits>

// The supervisor owns portable value state, never a pointer into an executable
// or arena. A generation is immutable. Workers live for one invocation.
namespace graphc::api {
struct LiveCode {
  Snapshot graph;
  NodeID entry;
  Signature sig;
  std::string branch;
  std::optional<NodeID> checker;
  std::optional<Digest> checkerBinding;
  Runner::ObjectPins pins;
  Digest digest;
};

struct LiveInstance {
  std::shared_ptr<const LiveCode> code;
  Value state;
  uint64_t generation, sequence;
};

namespace {
constexpr size_t MaxInstances = 16;

Object describeLive(std::string_view handle, const LiveInstance &live, bool verbose) {
  auto &code = *live.code;
  Object result{{"format", "graphc.live/1"},
                {"instance", handle},
                {"id", code.entry.str()},
                {"generation", live.generation},
                {"sequence", live.sequence},
                {"commit", code.graph.id()},
                {"snapshot", code.graph.digest().hex()},
                {"code", code.digest.hex()},
                {"state", live.state}};
  if (code.checker)
    result["state_check"] = code.checker->str();
  if (verbose) {
    result["signature"] = code.sig.description();
    result["branch"] = code.branch;
    result["units"] = code.pins.size();
  }
  return result;
}

void checkStep(const Signature &sig) {
  if (sig.parameters.size() != 2 || sig.hasCollections() || sig.effects.memory ||
      !sig.capabilities.empty() || sig.result.kind() != Type::Kind::Record ||
      sig.result.labels() != std::vector<std::string>{"action", "state"} ||
      sig.result.part(1) != sig.parameters[1])
    throw Error("live_signature", "expected (Event, State) -> {action: A, state: State} with "
                                  "inline values and optional byte I/O");
}

void requireHelper(const Snapshot &snapshot, NodeID id, const Type &from, const Type &to) {
  if (readSignature(snapshot, id, true) != Signature{{from}, to})
    throw Error("live_signature",
                "expected a pure state helper with matching input and output types",
                id.str());
}

void checkState(Engine &engine, const Runner &runner, const LiveCode &code,
                const Value &state) {
  code.sig.parameters[1].validate(state);
  if (!code.checker)
    return;
  auto ok = runner.execute(engine, *code.checker, Array{state}, nullptr, nullptr, nullptr,
                           &code.pins);
  engine.event("jit_link");
  if (!ok.boolean())
    throw Error("state_invariant", "state predicate rejected the proposed value",
                code.checker->str());
}

// A full policy check precedes activation. Match every object on the live
// closure to its reproduction evidence when the launcher requires it.
std::shared_ptr<const LiveCode> prepare(Engine &engine, const SessionOptions &options,
                                        const Report &report, NodeID entry,
                                        const Signature &sig, std::string branch,
                                        std::optional<NodeID> checker,
                                        std::optional<NodeID> migration) {
  Runner::ObjectPins checked, pins;
  for (auto &item : report.artifacts)
    checked.emplace(id(item, "subject"), Digest::parse(item.at("object").string()));
  bool reproduce = options.policy.global().contains(Requirement::Reproduce);
  auto link = [&](NodeID root) {
    for (auto &unit : compileUnits(engine, root, options.jobs, UnitOutput::DigestOnly)) {
      if (reproduce && (!checked.contains(unit.id) || checked.at(unit.id) != unit.digest))
        throw Error("nonreproducible", "object differs from release evidence", unit.id.str());
      pins.emplace(unit.id, unit.digest);
    }
  };
  link(entry);
  if (checker)
    link(*checker);
  if (migration)
    link(*migration);
  auto &snapshot = engine.view();
  std::optional<Digest> binding;
  if (checker)
    binding = snapshot.resolved().at(*checker);
  Object objects;
  for (const auto &[node, digest] : pins)
    objects[node.str()] = digest.hex();
  Array proofs;
  for (auto &e : report.evidence)
    proofs.emplace_back(Array{e.obligation.str(), e.key.hex(), e.output.hex()});
  for (auto &check : report.analyses)
    proofs.emplace_back(Array{check.at("rule"), check.at("key"), check.at("evidence")});
  auto digest =
      hash("live-code/1",
           encode(Array{snapshot.digest().hex(), entry.str(), sig.description(),
                        checker ? Value(checker->str()) : Value{},
                        migration ? Value(migration->str()) : Value{},
                        options.target.identity(), options.runner.identity(),
                        options.policy.value(), std::move(objects), std::move(proofs)}));
  return std::make_shared<const LiveCode>(LiveCode{
      snapshot, entry, sig, std::move(branch), checker, binding, std::move(pins), digest});
}

uint64_t next(uint64_t n) {
  if (n >= std::numeric_limits<int64_t>::max())
    throw Error("limit", "live generation or event counter exhausted");
  return n + 1;
}
} // namespace
} // namespace graphc::api

namespace graphc {
Value Session::live(std::string_view op, const Value &args) {
  using namespace api;
  bool start = op == "graph.live_start", verbose = flag(args, "verbose");
  if (!options.target.isNative())
    throw Error("target", "live steps require the native target");
  if (start && instances.size() >= MaxInstances)
    throw Error("limit", "close a live instance before starting another");
  std::string handle = start ? NodeID::random().str() : text(args, "instance");
  auto slot = instances.find(handle);
  std::shared_ptr<const LiveInstance> before;
  if (!start) {
    if (slot == instances.end())
      throw Error("instance", "unknown or closed live instance");
    before = slot->second;
    if (op == "graph.live_status")
      return describeLive(handle, *before, true);
    if (args.at("generation").unsignedInteger() != before->generation ||
        args.at("sequence").unsignedInteger() != before->sequence)
      throw Error("conflict", "stale generation or sequence, inspect graph.live_status");
    if (op == "graph.live_stop") {
      auto result = describeLive(handle, *before, verbose);
      result["closed"] = true;
      instances.erase(slot);
      return result;
    }
  }

  if (op == "graph.live_step") {
    const auto &code = *before->code;
    Engine engine(store, code.graph, options.cache);
    registerVerification(engine, options.target, options.runner, options.solver);
    std::optional<Input> input;
    if (auto *bytes = args.find("input"))
      input = Input::parse(*bytes);
    std::string bytes;
    auto answer = options.runner.execute(
        engine, code.entry, Array{args.at("event"), before->state}, nullptr,
        input ? &*input : nullptr, code.sig.effects.output ? &bytes : nullptr, &code.pins);
    engine.event("jit_link");
    auto &state = answer.at("state");
    checkState(engine, options.runner, code, state);
    auto after = std::make_shared<const LiveInstance>(
        LiveInstance{before->code, state, before->generation, next(before->sequence)});
    auto result = describeLive(handle, *after, verbose);
    result["action"] = answer.at("action");
    result["stats"] = statistics(engine, verbose);
    if (input)
      result["input"] = input->identity();
    std::map<Digest, Output> staged;
    if (code.sig.effects.output) {
      Output output(std::move(bytes));
      result["output"] = output.page(0, 4096);
      auto digest = output.digest();
      staged.emplace(digest, std::move(output));
    }
    // No action, bytes or new state is published on a guard, timeout or
    // failed post-state check. Stale retries cannot execute a second time.
    outputs.swap(staged);
    streamOutput.reset();
    slot->second = std::move(after);
    return result;
  }

  if (!start && op != "graph.reload")
    throw Error("operation", "unknown live operation");
  if (args.find("if_review") && flag(args, "preview"))
    throw Error("field", "choose preview or if_review");
  auto branch = text(args, "branch", start ? "main" : before->code->branch);
  auto graph = args.find("snapshot") ? store.snapshot(args.at("snapshot").integer())
                                     : store.head(branch);
  (void)packages::installed(graph);
  auto entry = args.find("id") ? id(args) : before->code->entry;
  auto sig = readSignature(graph, entry, true);
  checkStep(sig);
  auto &stateType = sig.parameters[1];
  std::optional<NodeID> migration, checker;
  if (args.find("state_check"))
    checker = id(args, "state_check");
  else if (before)
    checker = before->code->checker;
  if (before) {
    auto &old = before->code->sig;
    if (old.parameters[0] != sig.parameters[0] || old.result.part(0) != sig.result.part(0) ||
        old.effects != sig.effects)
      throw Error("incompatible_reload", "event, action or effects changed", entry.str());
    if (args.find("migration")) {
      migration = id(args, "migration");
      requireHelper(graph, *migration, old.parameters[1], stateType);
      if (before->code->checker && !args.find("state_check"))
        throw Error("incompatible_reload",
                    "a migration must explicitly retain or replace the state check",
                    entry.str());
    } else {
      if (old.parameters[1] != stateType)
        throw Error("incompatible_reload", "state type changed without an explicit migration",
                    entry.str());
      if (before->code->checker && before->code->checker != checker)
        throw Error("incompatible_reload",
                    "cannot change state check without an explicit migration", entry.str());
    }
  }
  if (checker)
    requireHelper(graph, *checker, stateType, Type::Bool);
  Engine engine(store, graph, options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report = verify(engine, options.policy, options.jobs);
  if (!report.ok()) {
    auto failure = report.value(engine, false).object();
    boundReport(failure, Object{});
    failure["status"] = "rejected";
    if (before)
      failure["active"] = describeLive(handle, *before, false);
    return failure;
  }
  auto code = prepare(engine, options, report, entry, sig, branch, checker, migration);
  if (before && !migration && before->code->checker &&
      before->code->checkerBinding != code->checkerBinding)
    throw Error("incompatible_reload", "state check implementation or dependencies changed",
                checker->str());
  Value state = start ? args.at("state") : before->state;
  if (migration) {
    state = options.runner.execute(engine, *migration, Array{state}, nullptr, nullptr,
                                   nullptr, &code->pins);
    engine.event("jit_link");
  }
  checkState(engine, options.runner, *code, state);
  auto after = std::make_shared<const LiveInstance>(
      LiveInstance{code, std::move(state), start ? 1 : next(before->generation),
                   start ? 0 : before->sequence});
  bool preview = flag(args, "preview");
  auto result = describeLive(handle, *after, true);
  result["ok"] = true;
  result["status"] = start ? "started" : preview ? "preview" : "reloaded";
  result["stats"] = statistics(engine, verbose);
  result["obligations"] = report.evidence.size() + report.analyses.size();
  if (!report.analyses.empty())
    result["analysis_checks"] = report.analyses.size();
  if (before) {
    auto review =
        hash("live-review/1",
             encode(Array{handle, before->generation, before->sequence,
                          before->code->digest.hex(), before->state, code->digest.hex(),
                          code->branch, graph.id(), after->state}));
    if (auto *pin = args.find("if_review"); pin && Digest::parse(pin->string()) != review)
      throw Error("conflict", "live generation, state or candidate changed since preview");
    result["review"] = review.hex();
    result["migrated"] = bool(migration);
    result["previous"] = before->code->digest.hex();
    if (preview) {
      result["active"] = describeLive(handle, *before, false);
      return result;
    }
    slot->second = std::move(after);
  } else if (!instances.emplace(handle, std::move(after)).second)
    throw Error("instance", "live instance collision");
  return result;
}
} // namespace graphc
