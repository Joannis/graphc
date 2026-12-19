#include "Failures.h"
#include "Sites.h"
#include <algorithm>
#include <bitset>
#include <utility>

namespace graphc::detail {
namespace {
// A binding and all its aliases denote one observation. In particular two
// executions of the same call do not share an outcome.
using Id = size_t;
enum class Verdict { Pending, Success, Failure, Handled };
using State = std::map<Id, Verdict>;
struct Origin {
  const Expr *site;
  std::string_view tag; // empty for Result
  bool parameter;
};
struct Test {
  Id id;
  Verdict yes = Verdict::Success;
  Verdict no = Verdict::Failure;
  bool operator==(const Test &) const = default;
};
struct Fact {
  Id value = 0; // the original Result, tagged record or fallible boolean
  Id code = 0;  // projection of the record's status
  std::vector<Test> tests;
  bool operator==(const Fact &) const = default;
};

class Failures {
  const Function &fn;
  const Value &source;
  std::vector<Origin> origins{{}};
  std::vector<Fact> args, locals;
  std::map<std::pair<Id, Verdict>, Id> projections;
  State state;
  size_t visits = 0;
  size_t savedFacts = 0;

  State save(const Expr &expr) {
    savedFacts += state.size();
    if (savedFacts > 1024 * MaxExpressionOperations)
      reject(expr, "failure analysis has too many live branches");
    return state;
  }

  [[noreturn]] void reject(const Expr &site, std::string message) const {
    Error error("unchecked_result", std::move(message), fn.id.str());
    error.location = sourceLocation("body", source, expressionSite(fn.body, site));
    throw error;
  }

  Fact track(const Expr &expr, std::string_view tag = {}, bool parameter = false) {
    auto id = origins.size();
    origins.push_back({&expr, tag, parameter});
    state.emplace(id, Verdict::Pending);
    Fact fact{id, 0, {}};
    if (tag == "false")
      fact.tests.push_back({id});
    return fact;
  }

  void requirePayload(const Expr &site, const Fact &fact) const {
    // An ordinary parameter, comparison or container has no failure tag.
    // Losing the tag must never make a failed record's payload accessible.
    if (!fact.value)
      return;
    auto tag = origins.at(fact.value).tag;
    if ((tag == "status" || tag == "error") && state.at(fact.value) != Verdict::Success)
      reject(site, "check the status for success before removing the failure annotation");
  }

  void finish(const State &outer = {}) const {
    for (auto [id, verdict] : state) {
      if (verdict != Verdict::Pending || outer.contains(id))
        continue;
      const auto &origin = origins.at(id);
      reject(
          *origin.site,
          origin.tag.empty()
              ? "handle the Result on every path or propagate it to a Result boundary"
              : "check the fallible status on every path or forward its failure annotation");
    }
  }

  // A transfer satisfies the handling obligation, but proves neither variant
  // of a surviving alias. Keep any more precise knowledge already established.
  static bool transfer(State &path, Id id) {
    if (!id || path.at(id) != Verdict::Pending)
      return false;
    path.at(id) = Verdict::Handled;
    return true;
  }

  void assume(const Fact &guard, bool yes) {
    for (auto test : guard.tests) {
      auto verdict = yes ? test.yes : test.no;
      auto &current = state.at(test.id);
      if (verdict != Verdict::Handled || current == Verdict::Pending)
        current = verdict;
    }
  }

  static void invert(Fact &fact) {
    fact.value = 0;
    for (auto &test : fact.tests)
      std::swap(test.yes, test.no);
  }

  Fact predicate(const Expr &expr) {
    auto a = eval(expr.inputs[0]);
    if (expr.op == Op::Not) {
      invert(a);
      return a;
    }
    auto b = eval(expr.inputs[1]);
    requirePayload(expr.inputs[0], a);
    requirePayload(expr.inputs[1], b);
    if (expr.op == Op::And || expr.op == Op::Or) {
      // Both operands are evaluated eagerly. A successful conjunction
      // establishes both predicates. Its failure identifies neither one.
      a.tests.insert(a.tests.end(), b.tests.begin(), b.tests.end());
      if (a.tests.size() > MaxExpressionOperations)
        reject(expr, "too many status predicates");
      for (auto &test : a.tests)
        (expr.op == Op::And ? test.no : test.yes) = Verdict::Handled;
      a.value = 0;
      return a;
    }
    const Expr *constant = &expr.inputs[1];
    if (a.tests.empty() && !a.code) {
      std::swap(a, b);
      constant = &expr.inputs[0];
    }
    bool negate = expr.op == Op::Ne;
    if (a.code && constant->op == Op::Integer && constant->number == 0) {
      a.tests.push_back({a.code});
      a.code = 0;
    } else if (constant->op == Op::Boolean && !a.tests.empty()) {
      negate ^= !constant->number;
    } else {
      return {};
    }
    a.value = 0;
    if (negate)
      invert(a);
    return a;
  }

  Fact branch(const Expr &expr) {
    auto cond = eval(expr.inputs[0]);
    auto entry = save(expr);
    auto first = origins.size();
    assume(cond, true);
    if (expr.op == Op::TryAllocate)
      locals.emplace_back();
    auto yes = eval(expr.inputs[1]);
    if (expr.op == Op::TryAllocate)
      locals.pop_back();
    auto accepted = std::exchange(state, std::move(entry));
    assume(cond, false);
    auto no = eval(expr.inputs[2]);

    // A branch may forward different calls, or a call and a constructed
    // value. Only a value reaching the join can carry an obligation out.
    bool merged = yes.value != no.value;
    Id carried = yes.value ? yes.value : no.value;
    bool pending = false;
    if (merged) {
      if (yes.value && no.value && origins[yes.value].tag != origins[no.value].tag)
        reject(expr, "branches have different failure fields");
      pending = transfer(accepted, yes.value);
      pending |= transfer(state, no.value);
    }
    // A boolean branch may itself carry a status test to the next
    // iteration. Only collapse branch-local observations. An outer alias
    // must still be handled on paths that did not propagate its test.
    bool successOnTrue = true;
    if (expr.type == Type::Bool && yes != no) {
      auto forward = [&](State &path, const Fact &fact) {
        for (auto test : fact.tests)
          if (test.id >= first || test.id == fact.value) {
            pending |= transfer(path, test.id);
            successOnTrue &= test.yes == Verdict::Success;
          }
      };
      forward(accepted, yes);
      forward(state, no);
    }
    // A nested projection can be looked up again after this join. Its
    // guard is usable only if the projection was checked on both paths.
    // Keep outstanding work from either path, even for one-sided reads.
    std::erase_if(state, [&](const auto &item) {
      return item.second != Verdict::Pending && !accepted.contains(item.first);
    });
    for (auto [id, verdict] : accepted) {
      if (verdict == Verdict::Pending)
        state[id] = Verdict::Pending;
      else if (auto it = state.find(id);
               it != state.end() && it->second != Verdict::Pending && it->second != verdict)
        it->second = Verdict::Handled;
    }
    if (pending && expr.type == Type::Bool) {
      auto result = track(expr, "false");
      if (!successOnTrue)
        result.tests.front().yes = result.tests.front().no = Verdict::Handled;
      return result;
    }
    if (!merged)
      return yes == no ? yes : Fact{};
    auto result = track(expr, origins[carried].tag);
    if (!pending)
      state.at(result.value) = Verdict::Handled;
    return result;
  }

  // A Boolean produced by joining tests may require a decision without
  // implying success when true. Rebinding it must preserve that distinction.
  static bool positive(const Fact &value) {
    return std::ranges::all_of(value.tests,
                               [](auto &test) { return test.yes == Verdict::Success; });
  }

  Fact carry(const Expr &expr, Id id, bool successOnTrue) {
    auto result = track(expr, origins.at(id).tag);
    if (!successOnTrue && !result.tests.empty())
      result.tests.front().yes = result.tests.front().no = Verdict::Handled;
    return result;
  }

  Fact loop(const Expr &expr) {
    eval(expr.inputs[0]);
    auto seed = eval(expr.inputs[1]);
    auto entry = save(expr);
    // Model an arbitrary iteration, including a previous call's result on
    // the backedge. A constructor seed may only become fallible on step 1.
    Id carried = seed.value;
    bool successOnTrue = positive(seed);
    for (int pass = 0; pass < 2; ++pass) {
      state = entry;
      auto size = locals.size();
      locals.resize(size + (expr.op == Op::Each ? 2 : 1));
      locals.push_back(carried ? carry(expr, carried, successOnTrue) : Fact{});
      auto next = eval(expr.inputs[2]);
      locals.resize(size);
      successOnTrue &= positive(next);
      bool pending = transfer(state, next.value);
      // A repeated nested projection can reuse an earlier identifier.
      // Compare live entries rather than the order of origin allocation.
      finish(entry);
      if (carried && next.value && origins[carried].tag != origins[next.value].tag)
        reject(expr, "loop changes the accumulator failure field");
      if (!carried && next.value) {
        carried = next.value;
        continue;
      }
      // A zero-trip loop cannot discharge any outer obligations.
      state = std::move(entry);
      if (!carried)
        return {};
      pending |= transfer(state, seed.value);
      auto result = carry(expr, carried, successOnTrue);
      if (!pending)
        state.at(result.value) = Verdict::Handled;
      return result;
    }
    reject(expr, "cannot establish loop failure state");
  }

  // A raw provider has no GraphC error tag. For checked inline wrappers,
  // walk backwards from decisions, propagation and returned error fields.
  // A set bit means the corresponding local contributes on every path.
  // Each nesting level binds at most three locals (each).
  using Uses = std::bitset<3 * (MaxExpressionDepth + 1)>;
  Uses replies(const Expr &expr, bool observed) const {
    auto child = [&](size_t i, bool check) { return replies(expr.inputs.at(i), check); };
    if (expr.literal())
      return {};
    switch (expr.op) {
    case Op::Local:
      return observed ? Uses(1) << expr.number : Uses{};
    case Op::Let:
    case Op::Mut: {
      auto body = child(1, observed);
      return (body >> 1) | child(0, body[0]);
    }
    case Op::If:
      return child(0, observed) | (child(1, observed) & child(2, observed));
    case Op::Assert:
      return child(0, true) | child(1, observed);
    case Op::TryAllocate: {
      auto success = child(1, observed);
      return child(0, success[0]) | ((success >> 1) & child(2, observed));
    }
    case Op::Fold:
    case Op::Each:
      // A check in the step cannot discharge a reply on a zero-trip path.
      (void)child(2, observed);
      return child(0, false) | child(1, observed);
    case Op::Ok:
    case Op::Drop:
      // A raw code in a success payload is not a checked outcome.
      return child(0, false);
    case Op::Record:
      if (!fn.sig.failure.empty() && expr.type == fn.sig.result) {
        Uses uses;
        auto tag = expr.type.index(fn.sig.failure);
        for (size_t i = 0; i < expr.inputs.size(); ++i)
          uses |= child(i, observed && i == tag);
        return uses;
      }
      break;
    case Op::External:
      if (!observed && expr.type.kind() != Type::Kind::Result)
        reject(expr, "check the raw provider reply on every path before reporting success");
      // Forwarding to a second raw provider is not a GraphC check.
      observed = false;
      break;
    default:
      break;
    }
    Uses uses;
    for (auto &input : expr.inputs)
      uses |= replies(input, observed);
    return uses;
  }

  Fact eval(const Expr &expr) {
    if (++visits > 8 * MaxExpressionOperations)
      reject(expr, "failure analysis budget exceeded");
    auto child = [&](size_t i) { return eval(expr.inputs.at(i)); };
    switch (expr.op) {
    case Op::Argument:
      return args.at(expr.number);
    case Op::Local:
      return locals.at(locals.size() - 1 - expr.number);
    case Op::Let:
    case Op::Mut: {
      auto value = child(0);
      if (expr.op == Op::Mut && value.value)
        reject(expr,
               "cannot mutate a tagged outcome; construct a new value after checking it");
      locals.push_back(std::move(value));
      auto result = child(1);
      locals.pop_back();
      return result;
    }
    case Op::Borrow:
    case Op::Move:
      return child(0);
    case Op::If:
    case Op::TryAllocate:
      return branch(expr);
    case Op::Assert:
      assume(child(0), true);
      return child(1);
    case Op::Fold:
    case Op::Each:
      return loop(expr);
    case Op::IsOk: {
      auto value = child(0);
      if (!value.value)
        return {};
      return {0, 0, {{value.value}}};
    }
    case Op::Unwrap:
    case Op::UnwrapError: {
      auto value = child(0);
      if (!value.value)
        return {};
      auto wanted = expr.op == Op::Unwrap ? Verdict::Success : Verdict::Failure;
      auto &known = state.at(value.value);
      // A direct projection of a raw input is an explicit checked force,
      // with its existing worker variant trap. A call needs a real guard.
      if (origins[value.value].parameter && known == Verdict::Pending)
        known = wanted;
      if (known != wanted)
        reject(expr, "guard the projection with is_ok on the same Result");
      if (expr.type.kind() == Type::Kind::Result) {
        // Repeated projections through aliases refer to the same nested
        // reply. A projection first evaluated in a sibling branch still
        // creates a new obligation on this path.
        auto &id = projections[{value.value, wanted}];
        if (!id)
          id = track(expr).value;
        else
          state.try_emplace(id, Verdict::Pending);
        return {id, 0, {}};
      }
      return {};
    }
    case Op::Field: {
      auto record = child(0);
      if (!record.value)
        return {};
      const auto &field = expr.inputs[0].type.storage().labels().at(expr.number);
      if (field == origins[record.value].tag)
        return {0, record.value, {}};
      if (state.at(record.value) != Verdict::Success)
        reject(expr, "check the status field for zero before reading payload fields");
      return {};
    }
    case Op::Not:
    case Op::And:
    case Op::Or:
    case Op::Eq:
    case Op::Ne:
      return predicate(expr);
    case Op::Call:
    case Op::External: {
      for (auto &input : expr.inputs) {
        auto fact = eval(input);
        requirePayload(input, fact);
        // Every GraphC Result parameter is itself subject to this check.
        if (expr.op == Op::Call && input.type.kind() == Type::Kind::Result)
          transfer(state, fact.value);
        else if (fact.value && state.at(fact.value) == Verdict::Pending)
          reject(input, "handle the failure before passing this value to another operation");
      }
      if (expr.type.kind() == Type::Kind::Result)
        return track(expr);
      if (expr.op == Op::Call) {
        auto &tag = fn.callees.at(expr.target).failure;
        if (!tag.empty())
          return track(expr, tag);
      }
      return {};
    }
    default:
      if (!expr.literal())
        for (auto &input : expr.inputs) {
          auto value = eval(input);
          if (expr.op != Op::Drop)
            requirePayload(input, value);
          if (value.value && state.at(value.value) == Verdict::Pending)
            reject(input,
                   "a pending failure cannot be discarded or hidden inside another value");
        }
      return {};
    }
  }

public:
  Failures(const Function &fn, const Value &source) : fn(fn), source(source) {}
  void run(bool wrapper) {
    if (wrapper && (fn.sig.result.kind() == Type::Kind::Result ||
                    fn.sig.failure == "status" || fn.sig.failure == "error"))
      (void)replies(fn.body, true);
    for (auto &type : fn.sig.parameters)
      args.push_back(type.kind() == Type::Kind::Result ? track(fn.body, {}, true) : Fact{});
    auto result = eval(fn.body);
    if (fn.sig.failure == "false") {
      // A caller may infer success from true. Negation and disjunction
      // cannot convert failure into success through this convention.
      for (auto test : result.tests)
        if (test.yes == Verdict::Success)
          transfer(state, test.id);
    } else if (result.value && fn.sig.failure == origins[result.value].tag)
      transfer(state, result.value);
    else
      requirePayload(fn.body, result);
    finish();
  }
};
} // namespace

void checkFailures(const Function &fn, const Value &source, bool wrapper) {
  auto result = [](const Type &t) { return t.kind() == Type::Kind::Result; };
  if (wrapper || std::ranges::any_of(fn.sig.parameters, result) ||
      std::ranges::any_of(fn.callees,
                          [&](auto &item) {
                            return result(item.second.result) || !item.second.failure.empty();
                          }) ||
      std::ranges::any_of(fn.sig.capabilities,
                          [&](auto &item) { return result(item.second.result); }))
    Failures(fn, source).run(wrapper);
}
} // namespace graphc::detail
