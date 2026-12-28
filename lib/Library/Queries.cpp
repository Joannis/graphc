#include "../Verification/Symbolic.h"
#include "Bounds.h"
#include "Dataflow.h"
#include "graphc/Packages/Native.h"
#include "graphc/Verification/Library.h"
#include <set>

namespace graphc::library {
namespace {
using namespace detail::symbolic;

// A single typed function can be profiled for different trust boundaries.
// Only native profiles need an applicability dependency. Keep the original
// key and output bytes for worker and pure functions.
Value profileParameters(NodeID id, const Value &app) {
  const auto &external = app.at("external");
  return !external.isNull() && packages::isNativeABI(external.at("abi")) ? Value(id.str())
                                                                         : Value{};
}

// Count distinct static operations, not loop iterations or CPU instructions.
// Only the absence of an operation in the whole closure proves a zero bound.
struct Profile {
  std::set<std::string> effects;
  std::set<std::string> sites;
  std::set<std::string> scalars;
  std::set<NodeID> visited;
  size_t operations = 0;
  bool external = false;
  bool importsStorage = false;
  const Value *native = nullptr;

  void inspect(const Expr &e) {
    if (++operations > 262144)
      throw Error("limit", "library profile exceeds 262144 operations");
    if (e.type.numeric())
      scalars.emplace(name(e.type));
    if (e.op == Op::Borrow || e.op == Op::MemoryPeak || e.op == Op::MemoryUsed ||
        e.op == Op::MemoryLimit ||
        ((e.op == Op::At || e.op == Op::Length || e.op == Op::Capacity || e.op == Op::Slice ||
          e.op == Op::Field || e.op == Op::Each || e.op == Op::Get || e.op == Op::GetOr ||
          e.op == Op::Contains) &&
         !e.inputs.empty() && e.inputs.front().type.indirect()))
      sites.insert("memory.read");
    switch (e.op) {
    case Op::External:
      if (!native)
        sites.insert("process.spawn");
      sites.insert(externalEffect(e.capability));
      for (auto &arg : e.inputs)
        if (arg.type.collection())
          sites.insert("memory.read");
      if (e.type.owner()) {
        sites.insert("heap.allocate");
        sites.insert("memory.write");
      }
      break;
    case Op::InputLength:
    case Op::Byte:
    case Op::InputView:
      sites.insert("input.read");
      break;
    case Op::Emit:
    case Op::EmitText:
    case Op::EmitBytes:
      sites.insert("output.write");
      break;
    case Op::TextLiteral:
    case Op::BytesLiteral:
    case Op::Allocate:
    case Op::TryAllocate:
    case Op::Base64Encode:
    case Op::Base64Decode:
    case Op::Base64DecodeInto:
    case Op::Utf8:
    case Op::Push:
    case Op::TryPush:
    case Op::Extend:
    case Op::TryExtend:
    case Op::Insert:
    case Op::TryInsert:
    case Op::Reserve:
    case Op::TryReserve:
      sites.insert("heap.allocate");
      sites.insert("memory.write");
      break;
    case Op::Record:
      if (e.type.boxed()) {
        sites.insert("heap.allocate");
        sites.insert("memory.write");
      }
      break;
    case Op::Remove:
    case Op::Sort:
    case Op::SortBy:
    case Op::Clear:
    case Op::PutField:
    case Op::Drop:
      sites.insert("memory.write");
      break;
    case Op::Put:
      if (e.inputs[0].type.indirect())
        sites.insert("memory.write");
      break;
    default:
      break;
    }
    for (auto &input : e.inputs)
      inspect(input);
  }

  static std::string externalEffect(const std::string &name) {
    if (name == "io.read_at")
      return "filesystem.read";
    if (name == "io.write_at")
      return "filesystem.write";
    if (name == "time.unix_ns")
      return "clock.read";
    for (auto category :
         {"filesystem.read", "filesystem.write", "network.connect", "network.transmit",
          "clock.read", "random.read", "process.spawn", "device.read", "device.write"})
      if (name == category)
        return name;
    return "external." + name;
  }

  void permission(const std::string &name) {
    external = true;
    effects.insert(externalEffect(name));
    if (!native) {
      effects.insert("process.spawn");
      return;
    }
    // The adapter's declared effects are permissions, never operation
    // sites. Include automatic cleanup even if release is not granted.
    auto include = [&](const Value &op) {
      for (auto &effect : op.at("effects").array())
        effects.insert(effect.string());
    };
    const auto &op = native->at(name);
    include(op);
    const auto &use = op.at("ownership");
    if (use == "value" || use.at("mode") != "create")
      return;
    effects.insert("random.read");
    for (auto &[key, other] : native->object()) {
      const auto &cleanup = other.at("ownership");
      if (cleanup != "value" && cleanup.at("mode") == "release" &&
          cleanup.at("resource") == use.at("resource"))
        include(other);
    }
  }

  void read(Context &ctx, NodeID root) {
    std::vector<NodeID> work{root};
    while (!work.empty()) {
      auto id = work.back();
      work.pop_back();
      if (!visited.insert(id).second)
        continue;
      if (visited.size() > 4096)
        throw Error("limit", "library profile exceeds 4096 functions");
      auto fn = Function::deserialize(ctx.query("type_check", id));
      if (id == root)
        for (auto &arg : fn.sig.parameters)
          importsStorage |= arg.collection();
      if (fn.sig.effects.memory)
        effects.insert("memory.read");
      if (fn.sig.effects.input)
        effects.insert("input.read");
      if (fn.sig.effects.output)
        effects.insert("output.write");
      for (auto &[name, abi] : fn.sig.capabilities)
        permission(name);
      inspect(fn.body);
      for (auto &[callee, sig] : fn.callees)
        work.push_back(callee);
    }
    effects.insert(sites.begin(), sites.end());
  }

  Value describe() const {
    Object resources;
    for (const char *name : {"allocations", "auxiliary_memory", "stack", "latency", "energy",
                             "instruction_count", "network_traffic", "storage",
                             "device_memory", "synchronization"})
      resources[name] = Object{{"basis", "unknown"}};
    Object zero{{"basis", "static_analysis"}, {"upper", 0}, {"scope", "graph_execution"}};
    if (!effects.contains("heap.allocate") && !external && !importsStorage) {
      resources["allocations"] = zero;
      resources["auxiliary_memory"] = zero;
    }
    if (importsStorage)
      resources["input_storage"] = Object{{"basis", "unknown"}, {"scope", "argument_import"}};
    if (!external)
      for (auto name : {"network_traffic", "storage", "device_memory", "synchronization"})
        resources[name] = zero;
    resources["graph_operations"] = Object{{"basis", "static_count"}, {"value", operations}};
    bool floating = scalars.contains("f32") || scalars.contains("f64");
    Object arithmetic{
        {"formats", Array(scalars.begin(), scalars.end())},
        {"integer_add_sub_mul", "modular_by_width"},
        {"floating_rounding", floating ? "nearest_ties_even" : "not_applicable"},
        {"absolute_error_bound", "unknown"}};
    Object machine{{"arithmetic", arithmetic},
                   {"alignment", "graphc_value_abi"},
                   {"execution", "sequential_cpu"},
                   {"device_transfer_bytes", external ? Value{} : Value(0)},
                   {"synchronization", external ? "provider_dependent" : "none"}};
    return Object{{"effects", Array(effects.begin(), effects.end())},
                  {"machine", std::move(machine)},
                  {"sites", Array(sites.begin(), sites.end())},
                  {"resources", std::move(resources)},
                  {"functions", visited.size()}};
  }
};

// Only project a bound from an unconditional, positive conjunct. A bound
// under an implication, conditional expression or quantifier is not enough.
std::optional<int64_t> peakBound(const Expr &formula) {
  if (formula.op == Op::And) {
    auto a = peakBound(formula.inputs[0]), b = peakBound(formula.inputs[1]);
    if (a && b)
      return std::min(*a, *b);
    return a ? a : b;
  }
  if ((formula.op == Op::Eq || formula.op == Op::Le) &&
      formula.inputs[0].op == Op::MemoryPeak && formula.inputs[1].op == Op::Integer &&
      formula.inputs[1].number >= 0)
    return formula.inputs[1].number;
  return {};
}

std::string resourceBound(Context &ctx, NodeID id, const Value &) {
  auto node = ctx.read(id);
  if (node.kind != NodeKind::Contract)
    throw Error("library", "expected a contract", id.str());
  auto subject = NodeID::parse(node.payload.at("subject").string());
  auto &formula = node.payload.at("contract");
  auto post = checkPostcondition(formula.at("ensures"), readSignature(ctx, subject));
  auto bound = peakBound(post);
  if (!bound)
    return encode(Object{});
  auto proof = decode(ctx.query("verify_contract", id));
  if (proof.at("status") != "proven" || !proof.at("details").find("memory_scope") ||
      proof.at("details").at("memory_scope") != "fresh_arena")
    return encode(Object{});
  return encode(Object{{"basis", "proven"},
                       {"upper", *bound},
                       {"scope", "fresh_arena"},
                       {"requires", formula.at("requires")},
                       {"obligation", id.str()}});
}

// For entry-only memory/output theorems use only conjunction elimination
// and monotone *literal* budget preconditions. Never model the contents of
// mutable storage as a pure return value.
// Compare typed leaves. Graph syntax allows both 0 and ["literal","i64",0].
// Unwrap only matching scalar lanes. An i32, a float, a typed constant or
// a single-element aggregate cannot become an untyped machine word here.
const Expr &scalarLiteral(const Expr &term) {
  if (term.op == Op::Literal && term.type.scalar() && term.inputs.size() == 1 &&
      term.inputs[0].type == term.type && (term.type == Type::I64 || term.type == Type::Bool))
    return term.inputs[0];
  return term;
}

bool sameTerm(const Expr &left, const Expr &right) {
  const auto &a = scalarLiteral(left);
  const auto &b = scalarLiteral(right);
  if (a.op != b.op || a.type != b.type || a.number != b.number || a.target != b.target ||
      a.capability != b.capability || a.inputs.size() != b.inputs.size())
    return false;
  for (size_t i = 0; i < a.inputs.size(); ++i)
    if (!sameTerm(a.inputs[i], b.inputs[i]))
      return false;
  return true;
}

bool projects(const Expr &source, const Expr &wanted) {
  const auto &term = scalarLiteral(wanted);
  if ((term.op == Op::Boolean && term.number) || sameTerm(source, term))
    return true;
  if (term.op == Op::And)
    return projects(source, term.inputs[0]) && projects(source, term.inputs[1]);
  return source.op == Op::And &&
         (projects(source.inputs[0], term) || projects(source.inputs[1], term));
}

std::optional<int64_t> budget(const Expr &term) {
  if (term.op == Op::Boolean && term.number)
    return 0;
  if (term.op == Op::Ge && term.inputs[0].op == Op::MemoryLimit &&
      term.inputs[1].op == Op::Integer && term.inputs[1].number >= 0 &&
      term.inputs[1].number <= int64_t(MaxMemoryBytes))
    return term.inputs[1].number;
  return {};
}

// A domain can restrict the inputs to a tested or external operation. Check
// the restriction without constructing any symbolic value for its result or
// attributing a theorem to an unmodeled function. Only immutable lengths
// and pure expressions are supported in these input restrictions.
bool domainExpression(const Expr &term) {
  if ((term.memoryOperation() && term.op != Op::Length) || term.op == Op::External ||
      term.op == Op::Call || term.op == Op::ProofIndex)
    return false;
  for (const auto &input : term.inputs)
    if (!domainExpression(input))
      return false;
  return true;
}

// Check logical inclusion of two contracts over arbitrary arguments and an
// arbitrary valid result. A model here refutes implication, not the program.
Object subsumption(Context &ctx, const Value &spec, const Value &request,
                   SolverOptions options) {
  auto sig = Signature::fromPayload(spec.at("signature"));
  auto rp = checkPredicate(request.at("requires"), sig, false);
  auto cp = checkPredicate(spec.at("requires"), sig, false);
  auto rq = checkPostcondition(request.at("ensures"), sig);
  bool domainOnly = spec.at("ensures").isNull() ||
                    (request.find("domain_only") && request.at("domain_only").boolean());
  if (domainOnly) {
    if (request.at("ensures") != true || !domainExpression(rp) || !domainExpression(cp))
      throw Error("unsupported", "no_established_postcondition");
    for (const auto &type : sig.parameters)
      if (type.indirect() && (type.kind() != Type::Kind::View || type.nested() ||
                              type.storage().kind() == Type::Kind::Map ||
                              type.storage().kind() == Type::Kind::Set))
        throw Error("unsupported", "unmodeled_input_domain");
  }
  auto cq = domainOnly ? rq : checkPostcondition(spec.at("ensures"), sig);
  if (!domainOnly &&
      (sig.hasCollections() || sig.effects != Effects{} || !sig.capabilities.empty())) {
    if (!projects(cq, rq))
      throw Error("unsupported", "entry_contract_not_projectable");
    if (sameTerm(rp, cp))
      return {{"status", "compatible"}, {"reason", "conjunct_projection"}};
    auto offered = budget(rp), required = budget(cp);
    if (!offered || !required)
      throw Error("unsupported", "entry_precondition_not_projectable");
    if (*offered < *required)
      return {{"status", "conditional"},
              {"reason", "additional_precondition"},
              {"requires", spec.at("requires")}};
    return {{"status", "compatible"}, {"reason", "budget_subsumption"}};
  }
  Signature variables = sig;
  if (!domainOnly)
    variables.parameters.push_back(sig.result);
  if (variables.parameters.size() > MaxParameters || variables.inputWidth() > MaxSlots)
    throw Error("unsupported", "combined implication frame is too wide");
  Inputs frame(variables);
  detail::Summaries none;
  Translation model(frame, none);
  auto valid = frame.valid;
  auto &z = frame.z;
  auto holds = [&](const Term &query) {
    z3::solver solver(z, model.usesFloat() ? "ALL" : frame.logic(false, false));
    configure(solver, options);
    solver.add(model.constraints() && query);
    ctx.event("solver_check");
    auto status = solver.check();
    if (status == z3::unknown)
      throw Error("unsupported", "solver left implication unresolved");
    return status == z3::sat;
  };
  auto live = valid;
  auto requested = model.eval(rp, frame.args, nullptr, live);
  if (holds(valid && !live) || !holds(live && requested))
    throw Error("unsupported", "requested precondition is partial or empty");
  auto domain = live && requested;
  live = domain;
  auto required = model.eval(cp, frame.args, nullptr, live);
  if (domainOnly && holds(domain && !live))
    throw Error("unsupported", "partial_input_domain");
  bool covered = !holds(domain && (!live || !required));
  auto shared = live && required;
  if (!covered && !holds(shared))
    return {{"status", "incompatible"}, {"reason", "disjoint_preconditions"}};
  if (domainOnly)
    return covered ? Object{{"status", "compatible"}, {"reason", "domain_coverage"}}
                   : Object{{"status", "conditional"},
                            {"reason", "additional_precondition"},
                            {"requires", spec.at("requires")}};
  auto &out = frame.args.back();
  live = shared;
  auto guaranteed = model.eval(cq, frame.args, &out, live);
  auto assumed = live && guaranteed;
  live = assumed;
  auto wanted = model.eval(rq, frame.args, &out, live);
  if (holds(assumed && (!live || !wanted)))
    return {{"status", "incompatible"}, {"reason", "postcondition_not_implied"}};
  if (!covered)
    return {{"status", "conditional"},
            {"reason", "additional_precondition"},
            {"requires", spec.at("requires")}};
  return {{"status", "compatible"}, {"reason", "contract_implication"}};
}
} // namespace

QueryResult Entry::profile(Engine &engine) const {
  return engine.run("library_profile", subject,
                    profileParameters(applicability->id, applicability->payload));
}

void registerQueries(Engine &engine, const Target &target, SolverOptions options) {
  registerBounds(engine);
  engine.define("library_resource", GRAPHC_LIBRARY_RESOURCE_VERSION,
                Object{{"semantics", SemanticsVersion}}, resourceBound);
  // The chosen strategy depends on this implementation closure and its
  // own contract and applicability. New unrelated entries and unrequested
  // tests do not participate. Selected evidence is pinned separately.
  engine.define(
      "library_binding", GRAPHC_LIBRARY_BINDING_VERSION,
      Object{{"semantics", SemanticsVersion}}, [](Context &ctx, NodeID id, const Value &) {
        auto node = ctx.read(id);
        if (node.kind != NodeKind::Operation || node.payload.at("format") != Implementation)
          throw Error("library", "expected an implementation", id.str());
        auto ref = [&](std::string_view key) {
          return NodeID::parse(node.payload.at(key).string());
        };
        auto subject = ref("subject");
        auto cap = ctx.read(ref("capability"));
        auto appID = ref("applicability");
        auto app = ctx.read(appID);
        auto profile =
            ctx.query("library_profile", subject, profileParameters(appID, app.payload));
        return encode(Array{1, node.revision.hex(), cap.payload.at("key"),
                            cap.payload.at("version"), ctx.resolved(subject).hex(),
                            ctx.read(ref("specification")).revision.hex(), app.revision.hex(),
                            hash("profile/1", profile).hex()});
      });
  engine.define(
      "library_resolution", GRAPHC_LIBRARY_RESOLUTION_VERSION,
      Object{{"target", target.identity()}},
      [target](Context &ctx, NodeID id, const Value &) {
        auto node = ctx.read(id);
        if (node.kind != NodeKind::Environment ||
            !resolutionFormat(node.payload.at("format").string()))
          throw Error("library", "expected a resolution", id.str());
        if (node.payload.at("target") != target.identity())
          throw Error("stale_resolution", "target differs from pinned selection", id.str());
        if (node.payload.at("request").find("steps") &&
            node.payload.at("steps").array().size() !=
                node.payload.at("request").at("steps").array().size())
          throw Error("library", "inconsistent call wiring", id.str());
        Array selected;
        for (auto &step : node.payload.at("steps").array()) {
          auto impl = NodeID::parse(step.at("implementation").string());
          auto wrapped = ctx.read(impl);
          auto fingerprint = hash("blob", ctx.query("library_binding", impl));
          if (step.at("fingerprint") != fingerprint.hex())
            throw Error("stale_resolution", "selected implementation or contract changed",
                        id.str());
          auto spec = NodeID::parse(wrapped.payload.at("specification").string());
          selected.emplace_back(
              Object{{"implementation", impl.str()},
                     {"capability", wrapped.payload.at("capability")},
                     {"subject", wrapped.payload.at("subject")},
                     {"specification", spec.str()},
                     {"specification_revision", ctx.read(spec).revision.hex()},
                     {"fingerprint", fingerprint.hex()}});
          if (node.payload.at("request").find("steps")) {
            auto &wiring =
                node.payload.at("request").at("steps").array().at(selected.size() - 1);
            if (auto *pin = wiring.find("subplan")) {
              auto child = ctx.read(NodeID::parse(pin->at("id").string()));
              if (child.revision.hex() != pin->at("revision") ||
                  child.payload.at("entry") != wrapped.payload.at("subject"))
                throw Error("stale_resolution", "subplan changed", id.str());
            }
            std::get<Object>(selected.back().data)["wiring"] = wiring;
          }
        }
        return encode(selected);
      });
  engine.define("library_profile", GRAPHC_LIBRARY_PROFILE_VERSION,
                Object{{"semantics", SemanticsVersion}},
                [](Context &ctx, NodeID id, const Value &boundary) {
                  Profile profile;
                  if (!boundary.isNull()) {
                    auto ref = NodeID::parse(boundary.string());
                    auto app = ctx.read(ref);
                    if (app.kind != NodeKind::Effect ||
                        app.payload.at("format") != Applicability ||
                        profileParameters(ref, app.payload) != boundary)
                      throw Error("library", "expected native applicability", id.str());
                    profile.native = &app.payload.at("external").at("operations");
                  }
                  profile.read(ctx, id);
                  return encode(profile.describe());
                });
  engine.define("contract_implication", GRAPHC_IMPLICATION_VERSION,
                detail::solverIdentity(options),
                [options](Context &ctx, NodeID id, const Value &request) {
                  auto declaration = ctx.read(id);
                  if (declaration.kind != NodeKind::Interface ||
                      declaration.payload.at("format") != Specification)
                    throw Error("library", "expected a semantic specification", id.str());
                  try {
                    return encode(subsumption(ctx, declaration.payload, request, options));
                  } catch (const Error &error) {
                    if (error.code != "unsupported")
                      throw;
                    ctx.nonReusable();
                    return encode(Object{{"status", "unknown"}, {"reason", error.what()}});
                  } catch (const z3::exception &) {
                    ctx.nonReusable();
                    return encode(Object{{"status", "unknown"}, {"reason", "solver error"}});
                  }
                });
}
} // namespace graphc::library
