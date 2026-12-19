#include "../Library/Templates.h"
#include "ClosedProgram.h"
#include "Symbolic.h"

namespace graphc::library {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("generic", std::move(message));
}

// Check totality as well as equality. In particular two identical traps
// never count as a proof of a binary law. Share the result across all
// instantiations using this concrete callback, independent of shape.
std::string proveLaw(Context &ctx, NodeID id, const Value &law, SolverOptions options) try {
  using namespace detail::symbolic;
  // Inline the actual helper bodies. A callee contract or a successful
  // specialization of the outer template cannot assume the law under test.
  auto code = detail::closedProgram(ctx, id);
  const auto &fn = code.functions.at(id);
  const auto &t = fn.sig.result;
  require(fn.sig == Signature({t, t}, t),
          "laws require a pure binary operation on one discrete inline type");
  detail::discrete(t);
  require(law == "associative" || law == "commutative" || law == "idempotent",
          "unsupported algebraic law");
  auto count = law == "associative" ? 3 : law == "commutative" ? 2 : 1;
  Signature sig(std::vector<Type>(count, t), t);
  Inputs frame(sig);
  detail::Summaries none;
  Translation model(frame, none, &code.functions);
  auto live = frame.valid;
  auto apply = [&](const Term &x, const Term &y) {
    return model.eval(fn.body, {x, y}, nullptr, live);
  };
  auto &x = frame.args[0];
  auto left = x, right = x;
  if (law == "idempotent")
    left = apply(x, x);
  else {
    auto &y = frame.args[1];
    if (law == "commutative") {
      left = apply(x, y);
      right = apply(y, x);
    } else {
      auto &z = frame.args[2];
      left = apply(apply(x, y), z);
      right = apply(x, apply(y, z));
    }
  }
  z3::solver solver(frame.z, frame.logic(model.usesFloat(), false));
  configure(solver, options);
  solver.add(frame.valid && model.constraints() && (!live || left != right));
  ctx.event("solver_check");
  auto state = solver.check();
  Object result{{"law", law},
                {"subject", id.str()},
                {"revision", ctx.read(id).revision.hex()},
                {"closure", code.closures.at(id).digest.hex()}};
  if (state == z3::sat) {
    auto example = solver.get_model();
    bool canonical = selectWitness(ctx, solver, frame, {}, example, options);
    if (!canonical)
      ctx.nonReusable();
    auto witness = frame.witness(example, sig);
    witness["canonical"] = canonical;
    witness["reason"] = example.eval(live, true).is_true() ? "different_values" : "guard";
    result["counterexample"] = std::move(witness);
    result["status"] = "disproven";
  } else if (state == z3::unknown) {
    ctx.nonReusable();
    result["status"] = "unknown";
    result["reason"] = solver.reason_unknown();
  } else
    result["status"] = "proven";
  return encode(result);
} catch (const Error &error) {
  if (error.code != "unsupported")
    throw;
  return encode(Object{{"status", "unsupported"},
                       {"subject", id.str()},
                       {"law", law},
                       {"reason", error.what()}});
} catch (const z3::exception &error) {
  ctx.nonReusable();
  return encode(Object{
      {"status", "unknown"}, {"subject", id.str()}, {"law", law}, {"reason", error.msg()}});
}

std::string verifySpecialization(Context &ctx, NodeID id, const Value &) {
  auto node = ctx.read(id);
  auto &data = node.payload;
  require(node.kind == NodeKind::Environment && data.at("format") == Specialization,
          "expected a specialization manifest");
  auto source = NodeID::parse(data.at("template").string());
  auto declaration = ctx.read(source);
  auto plan = specialize(source, declaration, data.at("bindings"));
  require(plan.manifest.id == id && node.revision == plan.manifest.revision,
          "specialization does not match the template revision or bindings");
  require(ctx.read(plan.entry.id).revision == plan.entry.revision,
          "specialized function differs from its derivation");
  (void)ctx.query("type_check", plan.entry.id);
  Object result{{"status", "checked"},
                {"entry", plan.entry.id.str()},
                {"template", source.str()},
                {"revision", declaration.revision.hex()}};
  Array obligations;
  for (auto &[key, sig] : plan.signatures) {
    auto callback = NodeID::parse(data.at("callbacks").at(key).string());
    auto actual = Function::deserialize(ctx.query("type_check", callback));
    require(actual.sig == sig && !actual.taskGroup,
            "callback signature or effects mismatch for " + key);
    for (auto &law : declaration.payload.at("parameters").at(key).at("laws").array()) {
      auto proof = ctx.query("algebraic_law", callback, law);
      auto record = decode(proof).object();
      record["artifact"] = hash("blob", proof).hex();
      record["parameter"] = key;
      if (record.at("status") != "proven")
        result["status"] = record.at("status");
      obligations.emplace_back(std::move(record));
      if (result.at("status") != "checked")
        break;
    }
    if (result.at("status") != "checked")
      break;
  }
  result["laws"] = std::move(obligations);
  return encode(result);
}
} // namespace

void registerSpecializations(Engine &engine, SolverOptions options) {
  engine.define("algebraic_law", GRAPHC_ALGEBRA_VERSION, detail::solverIdentity(options),
                [options](Context &ctx, NodeID id, const Value &args) {
                  return proveLaw(ctx, id, args, options);
                });
  engine.define("specialization", GRAPHC_SPECIALIZATION_VERSION, {}, verifySpecialization);
}
} // namespace graphc::library
