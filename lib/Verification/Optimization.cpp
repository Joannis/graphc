#include "Optimization.h"
#include "../Graph/Operands.h"
#include "ClosedProgram.h"
#include "graphc/Runtime/Protocol.h"

namespace graphc::detail::pgo {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("profile", std::move(message));
}

NodeID ref(const Value &data, std::string_view key) {
  return NodeID::parse(data.at(key).string());
}

void fields(const Value &data, std::initializer_list<std::string_view> names) {
  require(data.object().size() == names.size(), "unexpected workload fields");
  for (auto k : names)
    data.at(k);
}

// Recurse only into expressions. Literal data and type descriptors are opaque.
// Prune statically decided branches, preserving the original in the cold arm.
void substitute(Value &expr, const Value &arg, const Value &literal) {
  if (expr == arg) {
    expr = literal;
    return;
  }
  eachOperand(
      expr, [&](Value &child, size_t, std::string_view) { substitute(child, arg, literal); });
  auto *args = std::get_if<Array>(&expr.data);
  if (!args || args->empty())
    return;
  auto &a = *args;
  if (a[0] == "if" && a.size() == 4 && std::holds_alternative<bool>(a[1].data)) {
    Value selected = std::move(a[a[1].boolean() ? 2 : 3]);
    expr = std::move(selected);
  } else if (a[0] == "eq" && a.size() == 3 && a[1] == literal && a[2] == literal) {
    expr = true;
  } else if (a[0] == "fold" && a.size() == 5 && a[2] == 0) {
    Value seed = std::move(a[3]);
    expr = std::move(seed);
  }
}

std::string binding(Context &ctx, NodeID id, const Value &) {
  auto program = closedProgram(ctx, id);
  Object objects;
  for (auto &[unit, fn] : program.functions)
    objects[unit.str()] = hash("blob", ctx.query("compile", unit)).hex();
  return encode(Object{{"closure", program.closures.at(id).digest.hex()},
                       {"objects", std::move(objects)}});
}

std::string compare(Context &ctx, NodeID id, NodeID candidate, SolverOptions options) {
  auto left = closedProgram(ctx, id);
  auto right = closedProgram(ctx, candidate);
  auto &sig = left.functions.at(id).sig;
  require(sig == right.functions.at(candidate).sig, "candidate signature differs");
  auto outcome = comparePrograms(ctx, left, id, right, candidate,
                                 checkPredicate(true, sig, false), options);
  if (outcome.status != Status::Proven && outcome.status != Status::Disproven)
    ctx.nonReusable();
  return encode(Object{{"status", name(outcome.status)},
                       {"details", std::move(outcome.details)},
                       {"left", left.closures.at(id).digest.hex()},
                       {"right", right.closures.at(candidate).digest.hex()}});
}

std::string validate(Context &ctx, NodeID id, const Value &env) {
  auto manifest = ctx.read(id);
  if (manifest.payload.find("format") && manifest.payload.at("format") == library::Tuning)
    return validateTuning(ctx, id, manifest, env);
  const auto &data = manifest.payload;
  const auto &profile = data.at("profile");
  const auto &row = select(profile, data.at("policy"));
  auto canonical = resolution(profile, data.at("policy"));
  require(manifest.kind == NodeKind::Environment && canonical.id == id &&
              canonical.revision == manifest.revision,
          "modified optimization or winner");
  require(profile.at("environment") == env, "target or worker differs from the profile");
  auto source = ref(data, "source"), chosen = ref(data, "chosen");
  auto entry = ref(data, "entry");
  auto original = ctx.read(chosen);
  auto sig = readSignature(ctx, chosen, true);
  auto expected = candidate(source, profile, row, original.payload, sig);
  require(expected.id == entry && expected.revision == ctx.read(entry).revision,
          "optimized body differs from its derivation");
  auto matches = [&](NodeID target, const Value &digest) {
    if (hash("blob", ctx.query("profile_binding", target)).hex() != digest)
      throw Error("stale_profile", "graph or compiled objects changed", target.str());
  };
  matches(source, profile.at("measurements").array().front().at("binding"));
  matches(chosen, row.at("source_binding"));
  matches(entry, row.at("binding"));
  auto proof = ctx.query("profile_equivalence", source, entry.str());
  require(decode(proof).at("status") == "proven" &&
              row.at("proof") == hash("blob", proof).hex(),
          "unestablished equivalence for selected implementation");
  return encode(Object{{"entry", entry.str()},
                       {"source", source.str()},
                       {"chosen", chosen.str()},
                       {"equivalence", row.at("proof")},
                       {"profile", hash("profile/1", encode(profile)).hex()},
                       {"status", "proven"}});
}
} // namespace

Value environment(const Target &target, const Runner &runner) {
  auto identity = runner.identity().object();
  identity.erase("timeout_ms");
  identity.erase("memory_bytes");
  return Object{{"target", target.identity()},
                {"processor", Runner::processor()},
                {"runtime", std::move(identity)},
                {"semantics", SemanticsVersion}};
}

Node candidate(NodeID subject, const Value &profile, const Value &row, const Value &payload,
               const Signature &sig) {
  auto source = ref(row, "source");
  auto &hot = row.at("hot");
  auto identity = hash("profile-candidate/1",
                       encode(Array{subject.str(), source.str(), row.at("source_binding"),
                                    profile.at("workload"), profile.at("environment"), hot}));
  auto id = NodeID::named("pgo/" + identity.hex());
  auto function = payload.object();
  auto &body = function.at("body");
  if (!hot.isNull()) {
    fields(hot, {"argument", "value", "count"});
    require(subject == source, "specialize only the requested function");
    auto index = hot.at("argument").unsignedInteger();
    require(index < sig.parameters.size(), "specialization argument outside signature");
    auto type = sig.parameters[index];
    require(type.kind() == Type::Kind::Integer || type == Type::Bool,
            "specialization requires an integer or Boolean");
    auto value = hot.at("value");
    type.validate(value);
    if (type != Type::Bool && type != Type::I64)
      value = Array{"literal", type.value(), value};
    Value arg = Array{"arg", index};
    auto fast = body;
    substitute(fast, arg, value);
    require(fast != body, "specialization has no effect");
    auto cold = std::move(body);
    body = Array{"if", Array{"eq", arg, value}, std::move(fast), std::move(cold)};
  }
  return functionNode(id, std::move(function));
}

const Value &select(const Value &profile, const Value &policy) {
  fields(policy, {"objective", "minimum_gain_percent"});
  auto threshold = policy.at("minimum_gain_percent").unsignedInteger();
  auto &objective = policy.at("objective");
  require(threshold <= 100 && (objective == "latency" || objective == "hot_path"),
          "expected latency or hot_path and a percentage from 0 to 100");
  require(objective == "latency" || threshold == 0, "hot_path cannot promise timing gains");
  fields(profile, {"format", "environment", "subject", "workload", "rows", "repetitions",
                   "measurements"});
  require(profile.at("format") == Format, "unsupported workload format");
  auto subject = ref(profile, "subject");
  Digest::parse(profile.at("workload").string());
  auto size = profile.at("rows").unsignedInteger();
  auto repetitions = profile.at("repetitions").unsignedInteger();
  require(size && size <= protocol::MaxCases && repetitions &&
              repetitions <= protocol::ProfileMaxCalls / size,
          "invalid sample dimensions");
  auto &measurements = profile.at("measurements").array();
  require(!measurements.empty() && measurements.size() <= MaxAlternatives + 2,
          "invalid number of measurements");
  auto &baseline = measurements.front();
  auto *best = &baseline;
  std::set<NodeID> seen;
  bool specialized = false;
  for (auto &row : measurements) {
    fields(row, {"id", "source", "hot", "source_binding", "binding", "proof", "samples_ns",
                 "median_ns", "result"});
    auto id = ref(row, "id"), source = ref(row, "source");
    require(seen.insert(id).second, "duplicate workload entry");
    Digest::parse(row.at("source_binding").string());
    Digest::parse(row.at("binding").string());
    Digest::parse(row.at("result").string());
    require(row.at("result") == baseline.at("result"), "workload outputs disagree");
    auto &hot = row.at("hot");
    if (!hot.isNull()) {
      fields(hot, {"argument", "value", "count"});
      auto count = hot.at("count").unsignedInteger();
      require(source == subject && !specialized && count && count <= size,
              "invalid hot path observation");
      specialized = true;
    }
    auto &samples = row.at("samples_ns").array();
    require(samples.size() == protocol::ProfileSamples, "incomplete timing sample");
    std::vector<uint64_t> times;
    for (auto &sample : samples) {
      auto t = sample.unsignedInteger();
      require(t > 0 && t <= 60000000000ULL, "invalid duration");
      times.push_back(t);
    }
    std::sort(times.begin(), times.end());
    auto median = times[times.size() / 2];
    require(median == row.at("median_ns"), "incorrect sample median");
    if (&row == &baseline) {
      require(id == subject && source == subject && hot.isNull() &&
                  row.at("proof").isNull() && row.at("source_binding") == row.at("binding"),
              "invalid baseline");
      continue;
    }
    Digest::parse(row.at("proof").string());
    if (objective == "hot_path") {
      if (!hot.isNull())
        best = &row;
    } else if (median < best->at("median_ns").unsignedInteger() &&
               median * 100 <= baseline.at("median_ns").unsignedInteger() * (100 - threshold))
      best = &row;
  }
  return *best;
}

Node resolution(const Value &profile, const Value &policy) {
  const auto &row = select(profile, policy);
  require(row.at("id") != profile.at("subject"), "baseline needs no optimization manifest");
  auto id = NodeID::named("pgo/resolution/" + row.at("id").string());
  return library::record(id, Object{{"format", library::Optimization},
                                    {"source", profile.at("subject")},
                                    {"entry", row.at("id")},
                                    {"chosen", row.at("source")},
                                    {"profile", profile},
                                    {"policy", policy}});
}

void registerQueries(Engine &engine, const Target &target, const Runner &runner,
                     SolverOptions options) {
  engine.define("profile_binding", GRAPHC_PGO_VERSION, target.identity(), binding);
  engine.define("profile_equivalence", GRAPHC_PGO_VERSION, solverIdentity(options),
                [options](Context &ctx, NodeID id, const Value &choice) {
                  return compare(ctx, id, NodeID::parse(choice.string()), options);
                });
  auto env = environment(target, runner);
  engine.define(
      "check_optimization", GRAPHC_PGO_VERSION, env,
      [env](Context &ctx, NodeID id, const Value &) { return validate(ctx, id, env); });
}
} // namespace graphc::detail::pgo
