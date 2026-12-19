#include "Finite.h"

namespace graphc::detail::finite {
bool stepSignature(const Signature &sig) {
  if (sig.parameters.size() != 2)
    throw Error("type", "expected (Event, State) -> State or {action, state}");
  if (sig.result == sig.parameters[1])
    return false;
  if (sig.result.kind() != Type::Kind::Record ||
      sig.result.labels() != std::vector<std::string>{"action", "state"} ||
      sig.result.part(1) != sig.parameters[1])
    throw Error("type", "step must preserve the state type");
  return true;
}

namespace {
std::string explore(Context &ctx, NodeID id, const Value &args) {
  fields(args, {"initial", "events", "enabled", "max_states", "max_transitions", "depth"});
  auto stateLimit = bound(args, "max_states", 1024, MaxStates);
  auto edgeLimit = bound(args, "max_transitions", 16384, MaxTransitions);
  auto maxDepth = bound(args, "depth", MaxStates, MaxStates);
  Machine machine(ctx, id);
  const auto &sig = machine.signature();
  bool actions = stepSignature(sig);
  auto [events, exhaustive] = alphabet(sig.parameters[0], args.find("events"));
  if (encode(events).size() > 128 * 1024)
    throw Error("limit", "event alphabet exceeds 128 KiB");
  auto initial = normalize(sig.parameters[1], args.at("initial"));
  auto enabled = predicate(args.find("enabled") ? args.at("enabled") : Value(true), sig,
                           false, "enabled");
  Budget budget;
  Array states{initial}, edges;
  std::map<std::string, size_t> indices{{encode(initial), 0}};
  std::vector<size_t> depth{0};
  size_t bytes = encode(initial).size() + encode(events).size(), trials = 0;
  Object report{
      {"closure", machine.digest().hex()}, {"all_events", exhaustive}, {"actions", actions}};
  auto finish = [&](std::string cut = "", Value failure = {}) {
    report["complete"] = cut.empty() && failure.isNull();
    if (!cut.empty())
      report["cut"] = std::move(cut);
    if (!failure.isNull())
      report["failure"] = std::move(failure);
    report["events"] = std::move(events);
    report["states"] = std::move(states);
    report["edges"] = std::move(edges);
    report["trials"] = trials;
    report["depth"] = depth.back();
    return encode(report);
  };
  // Breadth first, with normalized logical state (never arena descriptors)
  // as the sole vertex key. Retain the output on every labeled edge.
  for (size_t from = 0; from < states.size(); ++from) {
    if (depth[from] >= maxDepth)
      return finish("depth");
    auto prior = states[from];
    bool progress = false;
    for (size_t label = 0; label < events.size(); ++label) {
      if (trials >= edgeLimit)
        return finish("max_transitions");
      ++trials;
      Array input{events[label], prior};
      std::string phase = "enabled";
      try {
        if (!budget.holds(enabled, input))
          continue;
        progress = true;
        phase = "transition";
        auto result = machine.run(budget, input);
        auto &next = actions ? result.at("state") : result;
        auto key = encode(next);
        auto [it, added] = indices.try_emplace(key, states.size());
        Array edge{from, it->second, label};
        if (actions)
          edge.push_back(result.at("action"));
        bytes += encode(edge).size() + (added ? key.size() : 0);
        if (bytes > MaxBytes)
          return finish("bytes");
        if (added) {
          if (states.size() >= stateLimit)
            return finish("max_states");
          states.push_back(next);
          depth.push_back(depth[from] + 1);
        }
        edges.emplace_back(std::move(edge));
      } catch (const Error &e) {
        if (e.code == "predicate_limit")
          return finish("evaluation_budget");
        return finish(
            "",
            Object{{"from", from}, {"event", label}, {"phase", phase}, {"guard", guard(e)}});
      }
    }
    if (!progress)
      return finish("", Object{{"from", from}, {"phase", "deadlock"}});
  }
  return finish();
}
} // namespace

void registerTransitions(Engine &engine) {
  engine.define("reachable_states", GRAPHC_STATES_VERSION,
                Object{{"semantics", SemanticsVersion}, {"version", 1}}, explore);
}
} // namespace graphc::detail::finite
