#include "../Library/Generics.h"
#include "../Library/Templates.h"
#include "Symbolic.h"
#include <algorithm>

namespace graphc::library {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("unsupported", std::move(message));
}

// Prove that evaluation commutes with an injective renaming of elements.
// Index arithmetic stays concrete. In particular an i64 constant can never
// stand for a T, even though the carrier happens to use that same type.
// A total order can use comparisons. A copy-only parameter can use equality.
class Parametric {
  const Family &family;
  std::vector<Role> locals;
  static Role agree(Role a, Role b) {
    require(a == b, "a generic operation mixes distinct parameter roles");
    return a;
  }

  Role check(const Expr &expr) {
    auto child = [&](size_t i) { return check(expr.inputs.at(i)); };
    switch (expr.op) {
    case Op::Argument:
      return family.inputs.at(expr.number);
    case Op::Result:
      return family.result;
    case Op::Local:
      return locals.at(locals.size() - 1 - expr.number);
    case Op::ProofIndex:
    case Op::Integer:
    case Op::Boolean:
    case Op::Literal:
      return Role::Fixed;
    case Op::Let: {
      auto value = child(0);
      locals.push_back(value);
      auto body = child(1);
      locals.pop_back();
      return body;
    }
    case Op::If:
      agree(child(0), Role::Fixed);
      return agree(child(1), child(2));
    case Op::Assert:
      agree(child(0), Role::Fixed);
      return child(1);
    case Op::Eq:
    case Op::Ne:
      agree(child(0), child(1));
      return Role::Fixed;
    case Op::Lt:
    case Op::Le:
    case Op::Gt:
    case Op::Ge: {
      auto role = agree(child(0), child(1));
      require(role == Role::Fixed || (role == Role::Element && family.ordered),
              "an ordered comparison requires the total_order constraint");
      return Role::Fixed;
    }
    case Op::And:
    case Op::Or:
    case Op::Not:
    case Op::Add:
    case Op::Sub:
    case Op::Mul:
    case Op::Div:
    case Op::Rem:
      for (const auto &operand : expr.inputs)
        agree(check(operand), Role::Fixed);
      return Role::Fixed;
    case Op::Array: {
      auto element = child(0);
      require(element == Role::Fixed || element == Role::Element,
              "only flat arrays of symbolic elements are supported");
      for (size_t i = 1; i < expr.inputs.size(); ++i)
        agree(child(i), element);
      return element == Role::Element ? Role::Array : Role::Fixed;
    }
    case Op::Length:
      (void)child(0);
      return Role::Fixed;
    case Op::At:
    case Op::Put: {
      auto source = child(0);
      auto element = source == Role::Fixed ? Role::Fixed : Role::Element;
      agree(child(1), Role::Fixed);
      if (expr.op == Op::At)
        return element;
      agree(child(2), element);
      return source;
    }
    case Op::Each:
    case Op::Fold: {
      bool each = expr.op == Op::Each;
      agree(child(0), each ? Role::View : Role::Fixed);
      auto initial = child(1);
      auto start = locals.size();
      locals.push_back(Role::Fixed);
      if (each)
        locals.push_back(Role::Element);
      locals.push_back(initial);
      auto result = agree(initial, child(2));
      locals.resize(start);
      return result;
    }
    default:
      throw Error("unsupported",
                  std::string(name(expr.op)) + " is outside the parametric proof fragment");
    }
  }

public:
  explicit Parametric(const Family &family) : family(family) {}
  void prove(const Function &fn, const Value &law) {
    require(fn.sig == family.representative() && fn.callees.empty(),
            "the representative must be a closed function with the carrier signature");
    auto &formula = law.at("contract");
    agree(check(fn.body), family.result);
    agree(check(checkPredicate(formula.at("requires"), fn.sig, false)), Role::Fixed);
    agree(check(checkPostcondition(formula.at("ensures"), fn.sig)), Role::Fixed);
    if (auto *inv = law.find("invariant")) {
      auto &loop = detail::inductionFold(fn.body);
      require(&loop == &fn.body, "an inductive generic must bind its outermost loop");
      locals = {Role::Fixed, family.result};
      agree(check(detail::checkInvariant(*inv, fn)), Role::Fixed);
    }
  }
};

NodeID ref(const Value &payload, std::string_view key) {
  return NodeID::parse(payload.at(key).string());
}

std::string theorem(Context &ctx, NodeID id, const Value &) {
  auto node = ctx.read(id);
  const auto &data = node.payload;
  require(node.kind == NodeKind::Operation && data.at("format") == Generic &&
              record(id, data).dependencies == node.dependencies,
          "expected a well-formed generic definition");
  auto subject = ref(data, "subject"), contract = ref(data, "contract");
  auto impl = ctx.read(ref(data, "implementation"));
  auto claim = ctx.read(contract);
  require(impl.kind == NodeKind::Operation && impl.payload.at("format") == Implementation &&
              ref(impl.payload, "subject") == subject && claim.kind == NodeKind::Contract &&
              ref(claim.payload, "subject") == subject && !claim.payload.find("instance"),
          "unrelated or recursive generic representative");
  auto fn = Function::deserialize(ctx.query("type_check", subject));
  Family family(data);
  Parametric(family).prove(fn, claim.payload);
  auto proof = ctx.query("verify_contract", contract);
  auto checked = decode(proof);
  auto &details = checked.at("details");
  if (checked.at("status") != "proven") {
    auto message = "generic representative contract is " + checked.at("status").string();
    if (auto *reason = details.find("reason"))
      message += " (" + reason->string() + ")";
    throw Error("unsupported", std::move(message), contract.str());
  }
  if (details.find("memory_scope"))
    throw Error("unsupported", "generic representative proof requires a fresh arena",
                contract.str());
  return encode(Object{{"status", "proven"},
                       {"generic", id.str()},
                       {"revision", node.revision.hex()},
                       {"method", family.ordered ? "order_embedding" : "value_embedding"},
                       {"subject", subject.str()},
                       {"body", ctx.read(subject).revision.hex()},
                       {"contract", contract.str()},
                       {"claim", claim.revision.hex()},
                       {"artifact", hash("blob", proof).hex()}});
}

// Restriction to a concrete type or length cannot falsify a universal law.
// It CAN empty the domain, so establish inhabitation independently.
void inhabited(Context &ctx, const Signature &sig, const Expr &pre, SolverOptions options) {
  if (pre.op == Op::Boolean && pre.number)
    return;
  using namespace detail::symbolic;
  try {
    Inputs frame(sig);
    detail::Summaries none;
    Translation model(frame, none);
    auto live = frame.valid;
    auto domain = model.eval(pre, frame.args, nullptr, live);
    z3::solver solver(frame.z, frame.logic(false, false));
    configure(solver, options);
    solver.add(live && domain && model.constraints());
    ctx.event("solver_check");
    auto state = solver.check();
    require(state == z3::sat, state == z3::unsat ? "empty instantiation domain"
                                                 : "instantiation domain unresolved");
  } catch (const z3::exception &) {
    throw Error("unsupported", "instantiation domain solver error");
  }
}
} // namespace

Object verifyInstance(Context &ctx, const SemanticRead &claim, const Function &fn,
                      const Expr &pre, SolverOptions options) {
  const auto &derivation = claim.payload.at("instance");
  auto family = instanceSource(derivation);
  auto declaration = ctx.read(family);
  require(declaration.kind == NodeKind::Operation &&
              declaration.payload.at("format") == Generic &&
              declaration.revision.hex() == derivation.at("revision"),
          "generic revision changed");
  auto &bindings = derivation.at("bindings");
  require(fn.id == instanceSubject(family, bindings) &&
              fn.sig == Family(declaration.payload).signature(bindings) && fn.callees.empty(),
          "generic instance does not have the requested identity and signature");
  auto proof = ctx.query("generic_theorem", family);
  auto original = ctx.read(ref(declaration.payload, "subject"));
  auto law = ctx.read(ref(declaration.payload, "contract")).payload.object();
  law["subject"] = fn.id.str();
  law["instance"] = derivation;
  require(encode(law) == encode(claim.payload) &&
              encode(ctx.read(fn.id).payload.at("body")) ==
                  encode(original.payload.at("body")),
          "instance body, formula or invariant differs from its representative");
  inhabited(ctx, fn.sig, pre, options);
  return {{"derivation", decode(proof)},
          {"theorem", hash("blob", proof).hex()},
          {"bindings", bindings},
          {"depth_bound", 1},
          {"statement", detail::statementHash(claim.payload).hex()}};
}

void registerGenericQuery(Engine &engine, SolverOptions options) {
  registerSpecializations(engine, options);
  engine.define("generic_theorem", GRAPHC_GENERIC_VERSION, detail::solverIdentity(options),
                theorem);
}
} // namespace graphc::library
