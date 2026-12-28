#include "../Semantics/Invariant.h"
#include "../Semantics/Sites.h"
#include "Analysis.h"
#include "Solver.h"
#include <algorithm>
#include <chrono>

namespace graphc::detail {
namespace {
constexpr int64_t MaxProbes = 32;
constexpr size_t MaxTermBytes = 16 * 1024;
const Value state = Array{"local", 0}, indexTerm = Array{"local", 1},
            result = Array{"result"};

bool is(const Value &expr, std::string_view op) {
  auto *a = std::get_if<Array>(&expr.data);
  return a && !a->empty() && (*a)[0] == Value(op);
}

bool contains(const Value &expr, std::string_view op) {
  if (is(expr, op))
    return true;
  bool found = false;
  eachOperand(expr, [&](auto &child, auto, auto) { found |= contains(child, op); });
  return found;
}

// Substitution is only used to generate a hypothesis, never as proof.
// Avoid crossing binders. Infer the postcondition separately at the exit.
Value substitute(Value expr, const Value &from, const Value &to, const Value &from2,
                 const Value &to2) {
  if (expr == from)
    return to;
  if (expr == from2)
    return to2;
  if (!is(expr, "let") && !is(expr, "fold") && !is(expr, "each"))
    eachOperand(expr, [&](Value &child, auto, auto) {
      child = substitute(std::move(child), from, to, from2, to2);
    });
  return expr;
}
Value conjunction(const Array &terms) {
  if (terms.empty())
    return true;
  auto acc = terms[0];
  for (size_t i = 1; i < terms.size(); ++i)
    acc = Array{"and", std::move(acc), terms[i]};
  return acc;
}
void append(Array &items, Value item) {
  if (items.size() < MaxProbes && item != Value(true) && item != Value(false) &&
      encode(item).size() <= MaxTermBytes && std::ranges::find(items, item) == items.end())
    items.emplace_back(std::move(item));
}

// Counts are always i64. Form recurrences in the accumulator's arithmetic
// so narrowing and wraparound happen at the same width as the loop step.
Value convertIndex(const Type &type, Value index) {
  if (type == Type::I64)
    return index;
  return Array{"cast", type.value(), std::move(index)};
}
Value numeral(const Type &type, int64_t value) {
  if (type == Type::I64)
    return value;
  return Array{"literal", type.value(), value};
}
bool constant(const Type &type, const Value &term, int64_t value) {
  return term == numeral(type, value) || term == convertIndex(type, value);
}

// Recover closed forms in the language's *modular* arithmetic. Bounds
// for conditional increments can overflow, so they also go through the
// checker. Fields are tried together to allow relations across a record.
void recurrences(Array &facts, const Type &type, const Value &slot, const Value &initial,
                 const Value &step, bool each) {
  if (facts.size() >= 8 || contains(initial, "local"))
    return;
  if (type.kind() == Type::Kind::Record && is(step, "record")) {
    size_t i = 0;
    for (auto &label : type.labels()) {
      auto seed = is(initial, "record") ? initial.array()[1].at(label)
                                        : Value(Array{"field", initial, label});
      recurrences(facts, type.part(i++), Array{"field", slot, label}, seed,
                  step.array()[1].at(label), each);
    }
    return;
  }
  if (step == slot || step == initial) {
    append(facts, Array{"eq", slot, initial});
    return;
  }
  if (type.kind() != Type::Kind::Integer)
    return;
  const Value position = Array{"local", each ? 2 : 1};
  const auto iteration = convertIndex(type, position);
  const auto completed = convertIndex(type, indexTerm);
  if (constant(type, initial, 0) && (step == convertIndex(type, Array{"add", position, 1}) ||
                                     step == Array{"add", iteration, numeral(type, 1)}))
    append(facts, Array{"eq", slot, completed});
  auto update = [&](const Value &expr, bool optional) {
    if (!is(expr, "add") && !is(expr, "sub"))
      return;
    auto &a = expr.array();
    const auto &delta = a[1] == slot ? a[2] : a[1];
    if (a[1] != slot && (!is(expr, "add") || a[2] != slot))
      return;
    bool add = is(expr, "add");
    Value total = completed;
    // The first n odd numbers sum to n*n, including modulo the lane width.
    // Propose this before generic bounds, subject to the same induction check.
    if (delta == Array{"add", Array{"mul", numeral(type, 2), iteration}, numeral(type, 1)}) {
      total = Array{"mul", completed, completed};
    } else if (delta == iteration) {
      // The maximum iteration count keeps this product within i64. Divide
      // before narrowing. Low bits lost before division cannot be recovered.
      total = convertIndex(
          type, Array{"div", Array{"mul", indexTerm, Array{"sub", indexTerm, 1}}, 2});
    } else if (contains(delta, "local"))
      return;
    else if (!constant(type, delta, 1))
      total = Array{"mul", completed, delta};
    if (!constant(type, initial, 0) || !add)
      total = Array{a[0], initial, total};
    if (!optional)
      append(facts, Array{"eq", slot, total});
    else
      append(facts, Array{"and", Array{add ? "ge" : "le", slot, initial},
                          Array{add ? "le" : "ge", slot, total}});
  };
  if (is(step, "if")) {
    auto &a = step.array();
    if (a[2] == slot || a[3] == slot)
      update(a[2] == slot ? a[3] : a[2], true);
  } else
    update(step, false);
}

void resultTemplates(Array &candidates, const Function &fn, const Value &root) {
  const auto &type = fn.sig.result;
  bool numeric = type.kind() == Type::Kind::Integer;
  if (is(root, "if")) {
    auto &a = root.array();
    append(candidates, Array{"or", Array{"eq", result, a[2]}, Array{"eq", result, a[3]}});
  }
  if (type == Type::Bool) {
    append(candidates, result);
    append(candidates, Array{"not", result});
  }
  if (numeric) {
    auto zero = numeral(type, 0);
    for (auto op : {"eq", "ge", "le", "ne"})
      if (type.isSigned() || op == std::string_view("eq") || op == std::string_view("ne"))
        append(candidates, Array{op, result, zero});
  }
  for (size_t i = 0; i < fn.sig.parameters.size(); ++i) {
    if (type != fn.sig.parameters[i])
      continue;
    auto arg = Array{"arg", i};
    append(candidates, Array{"eq", result, arg});
    if (numeric) {
      append(candidates, Array{"le", result, arg});
      append(candidates, Array{"ge", result, arg});
    }
  }
  if (!std::holds_alternative<Array>(root.data) || is(root, "literal"))
    append(candidates, Array{"eq", result, root});
}

Function subject(Context &ctx, NodeID id, size_t site) {
  auto fn = Function::deserialize(ctx.query("type_check", id));
  if (fn.taskGroup || !fn.callees.empty() || !fn.sig.capabilities.empty() ||
      fn.sig.effects.input || fn.sig.effects.output)
    throw Error("unsupported", "expected a closed function with at most read-only memory");
  requireModeledMemory(fn);
  if (site == 1)
    return fn;
  const Expr *target = nullptr;
  size_t cursor = 0;
  eachExpression(fn.body, [&](const Expr &expr) {
    if (++cursor == site)
      target = &expr;
  });
  if (!target)
    throw Error("site", "site outside body");
  // A subtree must be independently meaningful for every admitted input.
  // Never move a reference to a lexical binding out of scope.
  auto body = ctx.read(id).payload.at("body");
  if (target->type.indirect() || contains(sourceExpression(body, site), "local"))
    throw Error("unsupported", "site refers to a lexical local");
  Expr copy = *target;
  fn.sig.result = copy.type;
  fn.body = std::move(copy);
  return fn;
}

std::string probe(Context &ctx, NodeID id, const Value &args, SolverOptions options) try {
  auto fn = subject(ctx, id, args.at("site").unsignedInteger());
  Specification spec{checkPredicate(args.at("requires"), fn.sig, false, "requires"),
                     checkPostcondition(args.at("ensures"), fn.sig)};
  if (auto *inv = args.find("invariant"))
    spec.invariant = checkInvariant(*inv, fn);
  if (needsFreshArena(fn, spec))
    throw Error("unsupported", "cannot infer checkpoints over a mutable arena");
  auto proof = prove(ctx, std::nullopt, fn, spec, {}, options);
  if (proof.status == Status::Proven)
    return "proven";
  if (auto it = proof.details.find("solver");
      it != proof.details.end() && it->second == Value("sat"))
    return "rejected";
  if (proof.status == Status::Unsupported)
    return "empty_domain";
  ctx.nonReusable();
  return "unknown";
} catch (const Error &e) {
  if (e.code != "unsupported")
    throw;
  return "unsupported";
}

std::string discover(Context &ctx, NodeID id, const Value &args, SolverOptions options) try {
  using namespace std::chrono;
  bool attached = ctx.kind(id) == NodeKind::Contract;
  const Value request = args.isNull() ? Value(Object{}) : args;
  for (auto &[key, v] : request.object())
    if (key != "hints" && key != "limit" &&
        (attached || (key != "site" && key != "requires" && key != "ensures")))
      throw Error("field", "unexpected invariant discovery option: " + key);
  auto limit = request.find("limit") ? request.at("limit").integer() : 16;
  if (limit < 1 || limit > MaxProbes)
    throw Error("limit", "expected 1..32 probes");
  auto site = request.find("site") ? request.at("site").unsignedInteger() : 1;
  if (!site || site > MaxExpressionOperations)
    throw Error("site", "invalid expression site");
  auto claim = attached ? ctx.facet(id, DependencyKind::Contract) : Value{};
  auto target = attached ? NodeID::parse(claim.at("subject").string()) : id;
  auto fn = subject(ctx, target, site);
  const auto &contract = attached ? claim.at("contract") : request;
  if (attached && !contract.at("assumptions").array().empty())
    throw Error("unsupported", "assumption summaries require manual induction");
  Value pre = contract.find("requires") ? contract.at("requires") : Value(true);
  auto *goal = contract.find("ensures");
  checkPredicate(pre, fn.sig, false, "requires");
  if (goal)
    checkPostcondition(*goal, fn.sig);
  auto body = ctx.read(target).payload.at("body");
  auto &root = sourceExpression(body, site);
  if (encode(root).size() > 128 * 1024 || encode(contract).size() > 128 * 1024)
    throw Error("limit", "expected at most 128 KiB per body and request");
  bool hasLoop = false;
  eachExpression(fn.body, [&](const Expr &expr) {
    hasLoop |= expr.op == Op::Fold || expr.op == Op::Each;
  });
  const Expr *loop = hasLoop ? &inductionFold(fn.body) : nullptr;
  auto validate = [&](const Value &item) {
    if (loop)
      checkInvariant(item, fn);
    else
      checkPostcondition(item, fn.sig);
  };
  Array templates;
  if (auto *hints = request.find("hints")) {
    if (hints->array().size() > 8)
      throw Error("limit", "expected at most eight hints");
    for (auto &hint : hints->array()) {
      validate(hint);
      append(templates, hint);
    }
  }
  Value count;
  if (loop) {
    auto &raw = sourceExpression(root, expressionSite(fn.body, *loop)).array();
    bool each = loop->op == Op::Each;
    count = each ? Value(Array{"length", raw[1]}) : raw[2];
    Value seed = raw[each ? 2 : 3];
    Array facts;
    recurrences(facts, loop->type, state, seed, raw.back(), each);
    if (facts.size() > 1)
      append(templates, conjunction(facts));
    for (auto &fact : facts)
      append(templates, fact);
    if (loop == &fn.body && goal && !contains(count, "local") && contains(*goal, "result") &&
        is(count, "arg"))
      append(templates, substitute(*goal, result, state, count, indexTerm));
    if (loop->type.kind() == Type::Kind::Integer) {
      auto position = convertIndex(loop->type, indexTerm);
      append(templates, Array{"eq", state, position});
      auto upper = Array{"le", state, position};
      if (loop->type.isSigned()) {
        auto zero = numeral(loop->type, 0);
        append(templates, Array{"and", Array{"ge", state, zero}, upper});
        append(templates, Array{"ge", state, zero});
        append(templates, Array{"le", state, zero});
      } else
        append(templates, upper);
    }
    if (!contains(seed, "local"))
      append(templates, Array{"eq", state, seed});
  } else {
    if (goal)
      append(templates, *goal);
    resultTemplates(templates, fn, root);
  }
  Array facts;
  int64_t attempts = 0, rejected = 0, unknown = 0, skipped = 0;
  bool empty = false, incomplete = false, unsupported = false;
  auto deadline = steady_clock::now() + milliseconds(options.timeoutMs);
  auto check = [&](const Value &post, const Value &invariant) {
    if (attempts >= limit || empty)
      return false;
    if (steady_clock::now() >= deadline) {
      incomplete = true;
      ctx.nonReusable();
      return false;
    }
    Object hypothesis{{"site", site}, {"requires", pre}, {"ensures", post}};
    if (!invariant.isNull())
      hypothesis["invariant"] = invariant;
    ++attempts;
    auto outcome = ctx.query("invariant_candidate", target, hypothesis);
    empty |= outcome == "empty_domain";
    unsupported |= outcome == "unsupported";
    unknown += outcome == "unknown";
    rejected += outcome == "rejected";
    return outcome == "proven";
  };
  Value selected, exit;
  bool established = false;
  for (auto &candidate : templates) {
    if (empty || incomplete || attempts >= limit)
      break;
    try {
      validate(candidate);
    } catch (const Error &) {
      // Generated expressions may refer to a local or use a body-only
      // operation. Caller supplied hints have already been checked above.
      ++skipped;
      continue;
    }
    if (!loop) {
      if (check(candidate, {})) {
        append(facts, candidate);
        established |= !goal || candidate == *goal;
      }
      continue;
    }
    Value post = goal ? *goal : Value(true);
    if (!goal && loop == &fn.body && !contains(count, "local") &&
        encode(count).size() <= 512) {
      auto predicted = substitute(candidate, state, result, indexTerm, count);
      try {
        checkPostcondition(predicted, fn.sig);
        if (encode(predicted).size() <= MaxTermBytes)
          post = std::move(predicted);
      } catch (const Error &) {
      }
    }
    if (check(post, candidate)) {
      append(facts, candidate);
      selected = candidate;
      exit = post;
      established = true;
      break;
    }
    if (post != Value(true) && check(true, candidate))
      append(facts, candidate);
  }
  if (!loop && !facts.empty()) {
    exit = goal ? *goal : facts.front();
    // Export the joint fact only if it is itself a checked predicate.
    if (!goal && facts.size() > 1 && attempts < limit) {
      auto all = conjunction(facts);
      try {
        checkPostcondition(all, fn.sig);
        if (check(all, {}))
          exit = std::move(all);
      } catch (const Error &e) {
        if (e.code != "type" && e.code != "limit")
          throw;
      }
    }
  }
  Object answer{{"format", "graphc.invariants/1"},
                {"subject", target.str()},
                {"site", site},
                {"mode", loop ? "induction" : "result"},
                {"facts", facts},
                {"attempts", attempts},
                {"rejected", rejected},
                {"skipped", skipped},
                {"unknown", unknown},
                {"requested", goal != nullptr},
                {"established", established},
                {"status", established             ? "proven"
                           : empty                 ? "empty_domain"
                           : !facts.empty()        ? "partial"
                           : unknown || incomplete ? "unknown"
                           : unsupported           ? "unsupported"
                                                   : "unresolved"}};
  if (established) {
    answer["ensures"] = exit;
    Object payload{
        {"subject", target.str()},
        {"contract", Object{{"requires", pre}, {"ensures", exit}, {"assumptions", Array{}}}}};
    if (loop)
      answer["invariant"] = payload["invariant"] = selected;
    if (site == 1)
      answer["changes"] = Array{Object{{"op", "graph.create"},
                                       {"args", Object{{"kind", "contract"},
                                                       {"id", "$inferred"},
                                                       {"payload", std::move(payload)}}}}};
  }
  return encode(answer);
} catch (const Error &e) {
  if (e.code != "unsupported")
    throw;
  return encode(Object{{"format", "graphc.invariants/1"},
                       {"status", "unsupported"},
                       {"established", false},
                       {"reason", e.what()}});
}
} // namespace

void registerInvariants(Engine &engine, SolverOptions options) {
  auto env = solverIdentity(options);
  engine.define("invariant_candidate", GRAPHC_INVARIANTS_VERSION, env,
                [options](Context &ctx, NodeID id, const Value &args) {
                  return probe(ctx, id, args, options);
                });
  engine.define("discover_invariants", GRAPHC_INVARIANTS_VERSION, env,
                [options](Context &ctx, NodeID id, const Value &args) {
                  return discover(ctx, id, args, options);
                });
}
} // namespace graphc::detail
