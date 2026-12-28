#include "../Semantics/Sites.h"
#include "../Verification/Analysis.h"
#include "ObligationSummary.h"
#include "graphc/Packages/Native.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <set>

namespace graphc::packages {
namespace {
using namespace obligations;
void require(bool ok, const std::string &message) {
  if (!ok)
    throw Error("obligation_policy", message);
}
void fields(const Value &v, std::initializer_list<std::string_view> names) {
  for (auto &[key, _] : v.object())
    require(std::ranges::find(names, key) != names.end(), "unknown policy field " + key);
}
std::string label(const Value &v, std::string_view key, std::string fallback = {}) {
  auto *item = v.find(key);
  if (!item)
    return fallback;
  require(Type::validLabel(item->string()), "invalid " + std::string(key));
  return item->string();
}
unsigned bound(const Value &v, std::string_view key, unsigned limit, unsigned fallback = 0) {
  auto *item = v.find(key);
  if (!item)
    return fallback;
  auto n = item->unsignedInteger();
  require(n && n <= limit, "out of range " + std::string(key));
  return static_cast<unsigned>(n);
}
Labels labels(const Value &v, std::string_view key) {
  Labels result;
  if (auto *list = v.find(key)) {
    require(list->array().size() <= 16, "too many labels");
    for (auto &item : list->array())
      require(Type::validLabel(item.string()) && result.insert(item.string()).second,
              "invalid or repeated classification");
  }
  return result;
}
void include(Labels &target, const Labels &source) {
  target.insert(source.begin(), source.end());
}
Mark mark(const Value &v, const Type &type) {
  fields(v, {"unit", "labels"});
  auto unit = label(v, "unit");
  require(unit.empty() || type.numeric(), "a unit requires a numeric scalar");
  return {unit, labels(v, "labels")};
}
struct SignatureMarks {
  std::vector<Mark> params;
  Mark result;
};
SignatureMarks signature(const Value &v, const CallInterface &sig) {
  SignatureMarks marks;
  marks.params.resize(sig.parameters.size());
  if (auto *params = v.find("params")) {
    require(params->array().size() == sig.parameters.size(), "wrong policy arity");
    for (size_t i = 0; i < marks.params.size(); ++i)
      marks.params[i] = mark(params->array()[i], sig.parameters[i]);
  }
  if (auto *out = v.find("result"))
    marks.result = mark(*out, sig.result);
  return marks;
}
struct Rule {
  SignatureMarks marks;
  std::string effect, retry, kind, role, lock, from, to, failure, finish, parent;
  unsigned capacity = 0, timeout = 0, attempts = 0, key = 0;
  bool check = false, start = false;
  Labels clears;
};
Rule parse(const Value &v, const CallInterface &sig) {
  bool sequence = v.at("format") == "graphc.operation/2";
  if (sequence)
    fields(v, {"format", "params", "result", "clears", "effect", "max_calls", "timeout_ms",
               "must_check", "use"});
  else {
    require(v.at("format") == "graphc.operation/1", "expected graphc.operation/1 or /2");
    fields(v, {"format", "params", "result", "clears", "effect", "retry", "max_attempts",
               "key", "timeout_ms", "must_check", "start", "use"});
  }
  Rule r;
  r.marks = signature(v, sig);
  r.clears = labels(v, "clears");
  r.effect = label(v, "effect");
  require(sequence ? r.effect == "protocol_write"
                   : r.effect == "read" || r.effect == "irreversible" ||
                         r.effect == "transactional" || r.effect == "lifecycle",
          "declare effect");
  r.retry = label(v, "retry", r.effect == "irreversible" ? "never" : "");
  r.attempts = bound(v, "max_attempts", 256, r.retry == "never" ? 1 : 256);
  require((r.retry.empty() || (r.retry == "never" && r.attempts == 1) ||
           ((r.retry == "idempotent" || r.retry == "keyed") && v.find("max_attempts"))) &&
              (bool(v.find("key")) == (r.retry == "keyed")),
          "invalid retry declaration");
  if (r.retry == "keyed") {
    auto key = v.at("key").unsignedInteger();
    require(key < sig.parameters.size() && sig.parameters[key].kind() == Type::Kind::Integer,
            "retry key must identify an integer argument");
    r.key = key;
  }
  r.timeout = bound(v, "timeout_ms", MaxDeadline);
  if (auto *check = v.find("must_check")) {
    require(check->boolean() && sig.result == Type::Bool,
            "must_check requires a Boolean status");
    r.check = true;
  }
  if (auto *s = v.find("start")) {
    fields(*s, {"kind", "state", "role", "exclusive", "parent", "capacity", "overflow"});
    r.start = true;
    r.kind = label(*s, "kind");
    r.to = label(*s, "state");
    r.role = label(*s, "role", "resource");
    r.lock = label(*s, "exclusive");
    r.parent = label(*s, "parent");
    require(r.parent.empty() || (r.role == "task" && !sig.parameters.empty()),
            "only tasks may borrow a parent ticket");
    r.capacity = bound(*s, "capacity", 64);
    require(!r.kind.empty() && !r.to.empty() &&
                (r.role == "task" || r.role == "resource" || r.role == "transaction" ||
                 r.role == "queue") &&
                r.capacity && s->at("overflow") == "reject" && !v.find("use") &&
                (sig.result.kind() == Type::Kind::Integer || sig.result == nativeHandle()) &&
                r.marks.result.unit.empty(),
            "invalid bounded start");
  }
  if (auto *use = v.find("use")) {
    fields(*use, {"kind", "from", "to", "failure", "finish"});
    r.kind = label(*use, "kind");
    r.from = label(*use, "from");
    r.to = label(*use, "to");
    r.failure = label(*use, "failure");
    r.finish = label(*use, "finish");
    require(!sig.parameters.empty() && !r.kind.empty() && !r.from.empty() &&
                (r.finish.empty() || (r.to.empty() && r.failure.empty() && !r.check &&
                                      sig.result.kind() != Type::Kind::Result)),
            "invalid protocol use");
    if (!r.failure.empty()) {
      require(!r.to.empty() &&
                  (sig.result == Type::Bool || sig.result.kind() == Type::Kind::Result),
              "conditional transition requires status");
      r.check = true;
    }
  }
  require(r.effect != "transactional" || v.find("use"),
          "transactional operations need a transaction ticket");
  if (sequence) {
    r.attempts = bound(v, "max_calls", protocol::MaxCalls);
    require(r.attempts && v.find("use") && !sig.parameters.empty() && r.finish.empty() &&
                sig.parameters.front() == nativeHandle(),
            "protocol_write needs a bounded native resource borrow");
  }
  return r;
}
// A role limits which operations may consume its ticket, even if a
// provider supplies a syntactically valid but inappropriate finish action.
Array finishes(const std::string &role) {
  if (role == "task")
    return {"join", "cancel_join"};
  if (role == "queue")
    return {"dequeue", "discard"};
  if (role == "transaction")
    return {"commit", "rollback"};
  return {};
}
bool accepts(const std::string &role, const std::string &action) {
  auto allowed = finishes(role);
  return allowed.empty() || std::ranges::find(allowed, Value(action)) != allowed.end();
}
struct Frame {
  const Function &fn;
  std::vector<Fact> args, locals;
};
struct Analysis : Flow {
  // A tracked query sees only its checked body and the summaries it calls.
  // The direct walk is retained for precise errors and cache-disabled runs.
  Engine *driver = nullptr;
  Context *context = nullptr;
  const Object &operations;
  const Value *boundaries;
  const bool direct;
  size_t edgeBytes = 0;
  std::map<std::string, Rule> rules;
  std::map<NodeID, Function> functions;
  std::set<NodeID> active;
  std::optional<State> thenFailure;
  unsigned visits = 0, visitLimit = MaxVisits;
  bool repeating = false;
  Analysis(Engine &e, const Value &policy, bool direct)
      : driver(&e), operations(policy.at("operations").object()),
        boundaries(policy.find("classifications")), direct(direct) {}
  Analysis(Context &ctx, const Value &params)
      : context(&ctx), operations(params.at("operations").object()),
        boundaries(params.find("classifications")), direct(false) {}
  [[noreturn]] void reject(std::string code, std::string why) const {
    throw Error(std::move(code), std::move(why));
  }
  void compatible(const Mark &fact, const Mark &expected, std::string_view where) {
    if (fact.unit != expected.unit)
      reject("semantic_unit", "unit mismatch at " + std::string(where));
    accepted(fact.tags, expected.tags, where);
  }
  void accepted(const Labels &actual, const Labels &allowed, std::string_view where) {
    for (auto &tag : actual)
      if (!allowed.contains(tag))
        reject("information_flow",
               "classification " + tag + " not accepted at " + std::string(where));
  }
  void valid(const Fact &f) {
    if (f.ticket && !state.live.contains(f.ticket))
      reject("obligation_lifetime", "ticket already consumed");
  }
  void ordinary(const Fact &f) {
    if (f.ticket)
      reject("obligation_escape", "expected ordinary data, got a ticket");
    if (f.status && state.pending.contains(f.status))
      reject("unchecked_result", "check status before consuming its value");
  }
  void pending(Fact &f, Pending value) {
    if (state.pending.size() >= 64)
      reject("obligation_limit", "too many outstanding results");
    f.status = ++next;
    state.pending.emplace(f.status, std::move(value));
  }
  void resolve(Id id, bool success) {
    if (!id || !state.pending.contains(id))
      return;
    auto &p = state.pending.at(id);
    if (p.ticket) {
      auto &owner = state.live.at(p.ticket);
      owner.state = success ? p.success : p.failure;
      owner.pending = 0;
    }
    state.pending.erase(id);
  }

  // Transfer a fresh plain Result obligation to a join or the next
  // iteration. A transition belongs to the original ticket and has
  // to be decided before it can cross a join under a new identity.
  void transferResult(Fact &f, Id before) {
    if (!f.status)
      return;
    auto it = state.pending.find(f.status);
    if (it != state.pending.end()) {
      if (f.status <= before || it->second.ticket)
        return;
      state.pending.erase(it);
    }
    f.status = 0;
  }
  Fact invoke(const Expr &expr, const std::vector<Fact> &args) {
    auto &name = expr.capability;
    auto &r = rules.at(name);
    Fact out;
    out.unit = r.marks.result.unit;
    out.tags = r.marks.result.tags;
    if (!pc.empty())
      reject("information_flow", "classified control flow at " + name);
    for (size_t i = 0; i < args.size(); ++i) {
      valid(args[i]);
      if (i || r.kind.empty() || (r.start && r.parent.empty()))
        ordinary(args[i]);
      if (args[i].ticket)
        for (auto &[_, child] : state.live)
          if (child.parent == args[i].ticket)
            reject("exclusive_access", "join child before using its borrowed ticket");
      compatible(args[i], r.marks.params[i], name);
      for (auto &tag : args[i].tags)
        if (!r.clears.contains(tag))
          out.tags.insert(tag);
    }
    if (++state.calls > protocol::MaxCalls)
      reject("obligation_limit", "native call budget exceeded");
    auto &usage = state.usage[name];
    if (++usage.count > r.attempts) {
      if (r.effect == "protocol_write")
        reject("obligation_limit", "protocol write limit for " + name);
      reject("retry_limit", "attempt limit for " + name);
    }
    if (r.retry == "keyed") {
      auto key = args.at(r.key).identity;
      if (!key || (usage.key && usage.key != key))
        reject("retry_key", "retry must reuse the same bound key at " + name);
      usage.key = key;
    }
    if (r.timeout > limit - state.elapsed)
      reject("deadline", "path exceeds deadline at " + name);
    state.elapsed += r.timeout;
    for (auto &[_, item] : state.live)
      if (item.role == "transaction" &&
          (r.effect == "irreversible" || r.effect == "protocol_write" ||
           (r.start && r.role == "task")))
        reject("transaction_effect", "defer " + name + " until after transaction resolution");
    if (r.start) {
      unsigned count = 0;
      for (auto &[_, item] : state.live) {
        count += item.kind == r.kind;
        if (!r.lock.empty() && r.lock == item.lock)
          reject("exclusive_access", "conflicting access to " + r.lock);
      }
      if (count >= r.capacity || state.live.size() >= 64)
        reject("backpressure", "capacity exhausted for " + r.kind);
      Id parent = 0;
      if (!r.parent.empty()) {
        parent = args.front().ticket;
        if (!parent || state.live.at(parent).kind != r.parent ||
            state.live.at(parent).pending)
          reject("obligation_kind", "task needs a live parent of kind " + r.parent);
      }
      out.ticket = ++next;
      state.live.emplace(out.ticket, Live{r.kind, r.role, r.to, r.lock, name, 0, parent});
      ++created;
      peak = std::max(peak, static_cast<unsigned>(state.live.size()));
    } else if (!r.kind.empty()) {
      auto id = args.front().ticket;
      if (!id || state.live.at(id).kind != r.kind)
        reject("obligation_kind", "expected a live " + r.kind + " for " + name);
      auto &owner = state.live.at(id);
      if (owner.pending || owner.state != r.from)
        reject("protocol_state",
               name + " requires " + r.from + " with no pending transition");
      if (r.effect == "transactional" && owner.role != "transaction")
        reject("transaction_effect", "transaction ticket required");
      if (r.effect == "protocol_write" && owner.role != "resource")
        reject("obligation_kind", "protocol write requires a resource ticket");
      if (!r.finish.empty()) {
        if (!accepts(owner.role, r.finish))
          reject("obligation_finish", "invalid " + owner.role + " discharge by " + name);
        state.live.erase(id);
      } else if (!r.failure.empty()) {
        pending(out, {name, id, r.to, r.failure});
        owner.pending = out.status;
      } else if (!r.to.empty())
        owner.state = r.to;
    }
    if (!out.status && (r.check || expr.type.kind() == Type::Kind::Result))
      pending(out, {name, 0, {}, {}});
    return out;
  }
  Fact call(NodeID id, const Signature &sig, std::vector<Fact> args, unsigned depth) {
    auto *pin = boundaries ? boundaries->find(id.str()) : nullptr;
    if (!pin)
      return evaluateCall(id, sig, std::move(args), depth);
    auto &source = pin->at("source").string();
    auto &rule = pin->at("classification");
    auto marks = signature(rule, sig);
    // Check both sides. A declared classification cannot erase a dependency
    // inferred from the body. Public arguments can acquire a classification
    // inside a package and a constant result can itself be restricted.
    for (size_t i = 0; i < args.size(); ++i) {
      accepted(args[i].tags, marks.params[i].tags, source + " argument " + std::to_string(i));
      include(args[i].tags, marks.params[i].tags);
    }
    if (sig.effects.input)
      accepted(input, labels(rule, "input_labels"), source + " input");
    auto result = evaluateCall(id, sig, std::move(args), depth);
    accepted(result.tags, marks.result.tags, source + " result");
    include(result.tags, marks.result.tags);
    return result;
  }

  Fact evaluateCall(NodeID id, const Signature &sig, std::vector<Fact> args, unsigned depth) {
    for (auto &arg : args)
      valid(arg);
    if (!direct) {
      Boundary boundary;
      auto request = boundary.request(*this, operations, sig, args);
      if (boundaries) {
        auto scope = decode(context ? context->query("classification_scope", id)
                                    : driver->run("classification_scope", id).bytes);
        Object pins;
        for (auto &target : scope.array())
          if (auto *pin = boundaries->find(target.string()))
            pins.emplace(target.string(), *pin);
        if (!pins.empty()) {
          auto fields = request.object();
          fields["classifications"] = std::move(pins);
          request = std::move(fields);
        }
      }
      // Keep parameterized traces small. A wide call sequence can always be
      // checked directly instead of materializing a very large cache record.
      edgeBytes += encode(request).size();
      if (edgeBytes > 1024 * 1024)
        throw Error("obligation_width", "obligation trace exceeds the summary budget");
      // The unparameterized shape already counts each first traversal
      // of this call. A repeated fold step must pay for it again.
      if (context && repeating)
        addRevisits(
            decode(context->query("obligation_shape", id)).at("visits").unsignedInteger());
      auto bytes = context ? context->query("obligation_summary", id, request)
                           : driver->run("obligation_summary", id, request).bytes;
      return boundary.resume(*this, decode(bytes));
    }
    if (!active.insert(id).second)
      reject("obligation_unknown", "recursive obligation flow needs a summary");
    if (!functions.contains(id))
      functions.emplace(id, Function::deserialize(driver->run("type_check", id).bytes));
    Frame scope{functions.at(id), std::move(args), {}};
    auto result = eval(scope.fn.body, scope, depth + 1);
    active.erase(id);
    return result;
  }

  // A branch reserves the larger cost of its alternatives. If their
  // retry keys differ a later call cannot establish one stable key.
  void mergeCosts(const State &other) {
    state.calls = std::max(state.calls, other.calls);
    state.elapsed = std::max(state.elapsed, other.elapsed);
    for (auto &[key, b] : other.usage) {
      auto &a = state.usage[key];
      a.count = std::max(a.count, b.count);
      if (a.key && b.key && a.key != b.key)
        a.key = ~Id(0);
      else if (!a.key)
        a.key = b.key;
    }
  }
  Fact branch(const Expr &expr, Frame &scope, unsigned depth) {
    auto cond = eval(expr.inputs[0], scope, depth + 1);
    if (cond.ticket)
      reject("obligation_escape", "ticket as guard");
    auto initial = state;
    auto oldpc = pc;
    include(pc, cond.tags);
    auto side = [&](bool success) {
      resolve(cond.status, success != cond.inverted);
      if (expr.op == Op::TryAllocate && success)
        scope.locals.push_back(cond);
      auto f = eval(expr.inputs[success ? 1 : 2], scope, depth + 1);
      if (expr.op == Op::TryAllocate && success)
        scope.locals.pop_back();
      // Forwarding a saved Result (e.g. after successful cleanup) is
      // valid if every other branch also transfers or handles it. The
      // state join below enforces this, and tickets keep their identity.
      if (expr.type.kind() == Type::Kind::Result)
        transferResult(f, 0);
      return f;
    };
    auto yes = side(true);
    auto accepted = std::exchange(state, std::move(initial));
    auto no = side(false);
    pc = std::move(oldpc);
    if (yes.unit != no.unit)
      reject("semantic_unit", "branch units disagree");
    if (state.live != accepted.live || state.pending != accepted.pending ||
        yes.ticket != no.ticket || yes.status != no.status || yes.test != no.test ||
        yes.inverted != no.inverted) {
      // The current state describes the else arm. Keep the then arm as
      // well, or a leak on the first path would yield an empty report.
      thenFailure = std::move(accepted);
      reject("obligation_join",
             "branches disagree on outstanding obligations, protocol state or result");
    }
    mergeCosts(accepted);
    include(yes.tags, no.tags);
    include(yes.tags, cond.tags);
    if (yes.identity != no.identity)
      yes.identity = 0;
    return yes;
  }

  // Ascend the finite set of possible accumulator classifications. Always
  // retain the seed and count (zero trips and implicit control). Re-run the
  // body when a later iteration could pass new labels across a boundary.
  Fact pureFold(const Expr &expr, Frame &scope, unsigned depth, const Fact &range,
                Fact seed) {
    auto entry = state;
    auto oldpc = pc;
    include(pc, range.tags);
    include(seed.tags, range.tags);
    for (unsigned iteration = 0; iteration < 17; ++iteration) {
      auto size = scope.locals.size();
      Fact index;
      index.tags = range.tags;
      scope.locals.push_back(index);
      scope.locals.push_back(seed);
      bool outer = repeating;
      repeating |= iteration != 0;
      auto step = eval(expr.inputs[2], scope, depth + 1);
      repeating = outer;
      scope.locals.resize(size);
      ordinary(step);
      if (state.live != entry.live || state.pending != entry.pending ||
          step.unit != seed.unit)
        reject("obligation_join", "loop changes obligations or units");
      if (std::ranges::includes(seed.tags, step.tags)) {
        pc = std::move(oldpc);
        seed.identity = ++next;
        return seed;
      }
      include(seed.tags, step.tags);
    }
    reject("obligation_unknown", "accumulator classification fixed point exceeded 17 passes");
  }

  Fact eval(const Expr &expr, Frame &scope, unsigned depth) try {
    if (++visits > visitLimit)
      reject("obligation_unknown", "analysis visit limit exceeded");
    if (depth > MaxDepth)
      reject("obligation_unknown", "analysis depth limit exceeded");
    if (!direct && repeating)
      addRevisits(1);
    auto child = [&](size_t i) { return eval(expr.inputs.at(i), scope, depth + 1); };
    auto op = expr.op;
    Fact f;
    if (op == Op::Local || op == Op::Argument) {
      f = op == Op::Argument ? scope.args.at(expr.number)
                             : scope.locals.at(scope.locals.size() - 1 - expr.number);
      valid(f);
      return f;
    }
    if (op == Op::Let) {
      auto value = child(0);
      scope.locals.push_back(value);
      f = child(1);
      scope.locals.pop_back();
      return f;
    }
    if (op == Op::If || op == Op::TryAllocate)
      f = branch(expr, scope, depth);
    else if (op == Op::Assert) {
      auto guard = child(0);
      if (guard.ticket)
        reject("obligation_escape", "ticket as guard");
      if (!guard.unit.empty())
        reject("semantic_unit", "unit on assertion condition");
      // Only a successful assertion has a continuation. A trap is never
      // evidence of cleanup, a failed operation or a successful response.
      resolve(guard.status, !guard.inverted);
      auto oldpc = pc;
      include(pc, guard.tags);
      f = child(1);
      pc = std::move(oldpc);
      include(f.tags, guard.tags);
    } else if (op == Op::IsOk) {
      f = child(0);
      f.test = true;
    } else if (op == Op::Not) {
      f = child(0);
      if (f.ticket)
        reject("obligation_escape", "ticket as guard");
      if (state.pending.contains(f.status)) {
        f.test = true;
        f.inverted = !f.inverted;
      }
      f.identity = 0;
    } else if (op == Op::Fold || op == Op::Each) {
      auto range = child(0);
      ordinary(range);
      auto before = next;
      f = child(1);
      bool carriesResult = expr.type.kind() == Type::Kind::Result;
      if (carriesResult)
        transferResult(f, before);
      ordinary(f);
      if (op == Op::Fold && !carriesResult && range.unit.empty() &&
          scope.fn.sig.effects == Effects{} && scope.fn.sig.capabilities.empty())
        return pureFold(expr, scope, depth, range, f);
      if (!range.unit.empty() || !range.tags.empty() || !f.tags.empty())
        reject("obligation_unknown", "classified or dimensional loop needs a summary");
      auto initial = state;
      auto size = scope.locals.size();
      scope.locals.resize(size + (op == Op::Each ? 2 : 1));
      // Check one arbitrary iteration, including the obligation carried
      // in from its predecessor. The loop expression itself gets a new
      // pending Result below, also covering the zero-iteration path.
      before = next;
      // Unlike an indexed read, the element enters an each body as a
      // local, with no expression that could create its Result check.
      Id elementStatus = 0;
      if (op == Op::Each && expr.inputs[0].type.element().kind() == Type::Kind::Result) {
        auto &element = scope.locals.back();
        pending(element, {"each", 0, {}, {}});
        elementStatus = element.status;
      }
      Fact accumulator = f;
      if (carriesResult)
        pending(accumulator, {"accumulator", 0, {}, {}});
      scope.locals.push_back(accumulator);
      auto step = child(2);
      if (carriesResult)
        transferResult(step, before);
      ordinary(step);
      scope.locals.resize(size);
      if (elementStatus && state.pending.contains(elementStatus))
        reject("unchecked_result", "check or propagate each element's Result");
      if (initial.live != state.live || initial.pending != state.pending ||
          step.unit != f.unit || step.tags != f.tags)
        reject("obligation_join", "loop changes obligations, units or labels");
      if (op == Op::Each && state.usage != initial.usage)
        reject("obligation_unknown", "use bounded fold for effectful iteration");
      if (op == Op::Fold) {
        auto n = static_cast<uint64_t>(std::max<int64_t>(1, expr.number));
        auto calls = initial.calls + (state.calls - initial.calls) * n;
        if (calls > protocol::MaxCalls)
          reject("obligation_limit", "loop exceeds native call budget");
        state.calls = calls;
        auto cost = initial.elapsed + (state.elapsed - initial.elapsed) * n;
        if (cost > limit)
          reject("deadline", "loop exceeds deadline");
        state.elapsed = cost;
        for (auto &[name, u] : state.usage) {
          auto before = initial.usage[name];
          if (u.count == before.count)
            continue;
          auto &rule = rules.at(name);
          auto count = before.count + (u.count - before.count) * n;
          if (count > rule.attempts && rule.effect == "protocol_write")
            reject("obligation_limit", "loop exceeds protocol write limit for " + name);
          if (count > rule.attempts)
            reject("retry_limit", "loop exceeds attempt bound for " + name);
          if (rule.retry == "keyed" && n > 1)
            reject("retry_key", "loop retry needs a stable key proof");
          u.count = count;
        }
      }
      f.identity = 0;
    } else if (expr.literal()) {
      // Inline data, including synthetic scalar lanes, has no effects.
    } else {
      std::vector<Fact> args;
      for (size_t i = 0; i < expr.inputs.size(); ++i) {
        if (op == Op::Mut && i == 1)
          scope.locals.push_back(args.front());
        args.push_back(child(i));
        if (op == Op::Mut && i == 1)
          scope.locals.pop_back();
      }
      if (op == Op::External)
        f = invoke(expr, args);
      else if (op == Op::Call)
        f = call(expr.target, scope.fn.callees.at(expr.target), std::move(args), depth);
      else if (op == Op::Mut) {
        ordinary(args.front());
        if (!args.front().tags.empty() || !pc.empty())
          reject("information_flow", "classified mutable borrow");
        f = args.back();
      } else {
        for (auto &arg : args) {
          // A conjunctive guard may share the same failure path as a
          // plain is_ok test. Keep it pending until the guard is used.
          // A false conjunction cannot decide a ticket transition.
          if (op == Op::And && arg.test && !arg.inverted && !f.status &&
              state.pending.contains(arg.status) && !state.pending.at(arg.status).ticket) {
            f.status = arg.status;
            f.test = true;
          } else
            ordinary(arg);
          include(f.tags, arg.tags);
        }
        if (op == Op::Byte || op == Op::InputView || op == Op::InputLength)
          include(f.tags, input);
        if (expr.writesOutput() && (!f.tags.empty() || !pc.empty()))
          reject("information_flow", "classified output");
        if ((op == Op::Put || op == Op::Reserve || op == Op::TryReserve ||
             op == Op::PutField || op == Op::Push || op == Op::TryPush || op == Op::Extend ||
             op == Op::TryExtend || op == Op::Base64DecodeInto || op == Op::Insert ||
             op == Op::TryInsert || op == Op::Remove || op == Op::Clear || op == Op::Sort ||
             op == Op::SortBy) &&
            (!f.tags.empty() || !pc.empty()))
          reject("information_flow", "classified mutable flow needs an explicit boundary");
        if (std::ranges::any_of(args, [](auto &a) { return !a.unit.empty(); })) {
          if (op == Op::Add || op == Op::Sub || op == Op::Eq || op == Op::Ne ||
              op == Op::Lt || op == Op::Le || op == Op::Gt || op == Op::Ge) {
            if (args[0].unit != args[1].unit)
              reject("semantic_unit", "arithmetic or comparison mixes units");
            if (op == Op::Add || op == Op::Sub)
              f.unit = args[0].unit;
          } else if (op == Op::Mul && (args[0].unit.empty() || args[1].unit.empty()))
            f.unit = args[0].unit + args[1].unit;
          else if (op == Op::Div && args[1].unit.empty())
            f.unit = args[0].unit;
          else
            reject("semantic_unit", "unsupported unit transformation");
        }
      }
    }
    if (!f.status && (expr.type.kind() == Type::Kind::Result || op == Op::TryPush ||
                      op == Op::TryExtend || op == Op::TryInsert || op == Op::TryReserve))
      pending(f, {std::string(name(op)), 0, {}, {}});
    if (!f.identity)
      f.identity = ++next;
    valid(f);
    return f;
  } catch (const Error &e) {
    if (!direct || !e.node.empty())
      throw;
    auto id = scope.fn.id;
    auto error = e.atNode(id.str());
    error.location = detail::sourceLocation("body", driver->view().at(id).payload.at("body"),
                                            detail::expressionSite(scope.fn.body, expr));
    throw error;
  }

  void appendOutstanding(Array &list, const State &path, std::string_view arm) const {
    auto add = [&](Object item) {
      if (!arm.empty())
        item["branch"] = arm;
      list.emplace_back(std::move(item));
    };
    for (auto &[id, item] : path.live) {
      Id waiting = item.pending;
      for (auto &[child, task] : path.live)
        if (task.parent == id)
          waiting = child;
      Array choices;
      for (auto &[name, r] : rules)
        if (!waiting && !r.start && r.kind == item.kind && r.from == item.state &&
            !r.finish.empty() && accepts(item.role, r.finish))
          choices.emplace_back(name);
      Object report{{"ticket", id},
                    {"kind", item.kind},
                    {"state", item.state},
                    {"required", finishes(item.role)},
                    {"acquired_by", item.origin},
                    {"discharge", std::move(choices)}};
      if (waiting)
        report["waiting_for"] = waiting;
      add(std::move(report));
    }
    for (auto &[id, item] : path.pending) {
      Object report{
          {"ticket", id},
          {"kind", "result"},
          {"acquired_by", item.origin},
          {"discharge", item.ticket ? Array{"branch"} : Array{"branch", "propagate"}}};
      if (item.ticket)
        report["transition"] = Object{
            {"ticket", item.ticket}, {"success", item.success}, {"failure", item.failure}};
      add(std::move(report));
    }
  }
  Array outstanding() const {
    Array list;
    if (thenFailure)
      appendOutstanding(list, *thenFailure, "then");
    appendOutstanding(list, state, thenFailure ? "else" : "");
    return list;
  }
  std::string summarize(NodeID id, const Value &params) {
    auto fn = Function::deserialize(context->query("type_check", id));
    Boundary boundary;
    Frame frame{fn, boundary.enter(*this, params), {}};
    require(frame.args.size() == fn.sig.parameters.size() &&
                operations.size() == fn.sig.capabilities.size(),
            "incompatible summary inputs");
    for (auto &[key, abi] : fn.sig.capabilities)
      rules.emplace(key, parse(params.at("operations").at(key), abi));
    auto result = eval(fn.body, frame, 1);
    return boundary.finish(*this, result);
  }

  Object run(NodeID entry, const Value &v) {
    fields(v, {"format", "params", "result", "operations", "deadline_ms", "input_labels",
               "classifications", "behavior", "analysis_visits"});
    require(v.at("format") == (boundaries ? ClassifiedObligations : Obligations),
            "wrong obligations format");
    auto sig = readSignature(driver->view(), entry);
    auto marks = signature(v, sig);
    limit = bound(v, "deadline_ms", MaxDeadline);
    visitLimit = bound(v, "analysis_visits", MaxVisits, DefaultVisits);
    input = labels(v, "input_labels");
    // All direct and transitive byte reads observe the same stream.
    if (boundaries)
      for (auto &[id, pin] : boundaries->object())
        include(input, labels(pin.at("classification"), "input_labels"));
    require(operations.size() == sig.capabilities.size(),
            "supply exactly the entry operations");
    require(!limit || !operations.empty(), "native deadline requires native operations");
    std::map<std::string, std::pair<std::string, unsigned>> domains;
    for (auto &[key, abi] : sig.capabilities) {
      require(operations.contains(key), "no policy for " + key);
      auto rule = parse(operations.at(key), abi);
      require(bool(rule.timeout) == bool(limit),
              "deadline and all operation timeouts must be specified together");
      if (rule.start) {
        auto domain = std::make_pair(rule.role, rule.capacity);
        require(domains.emplace(rule.kind, domain).second || domains.at(rule.kind) == domain,
                "conflicting capacity or role for " + rule.kind);
      }
      rules.emplace(key, std::move(rule));
    }
    std::vector<Fact> args;
    for (auto &m : marks.params) {
      Fact f;
      static_cast<Mark &>(f) = m;
      f.identity = ++next;
      if (sig.parameters[args.size()].kind() == Type::Kind::Result)
        pending(f, {"argument", 0, {}, {}});
      args.push_back(std::move(f));
    }
    if (!direct) {
      auto shape = decode(driver->run("obligation_shape", entry).bytes);
      visits = static_cast<unsigned>(shape.at("visits").unsignedInteger());
      if (visits > visitLimit)
        reject("obligation_unknown", "analysis visit limit exceeded");
    } else
      driver->event("obligation_walk");
    auto result = call(entry, sig, std::move(args), 0);
    if (revisits > visitLimit - visits)
      reject("obligation_unknown", "analysis visit limit exceeded");
    compatible(result, marks.result, "entry result");
    if (result.status && !result.test && state.pending.contains(result.status) &&
        !state.pending.at(result.status).ticket)
      state.pending.erase(result.status);
    if (result.ticket)
      valid(result);
    if (!state.live.empty()) {
      auto &owner = state.live.begin()->second;
      reject("outstanding_obligation", "resolve " + owner.kind + " acquired by " +
                                           owner.origin + " in state " + owner.state);
    }
    if (!state.pending.empty())
      reject("unchecked_result",
             "check or propagate result of " + state.pending.begin()->second.origin);
    Object counts;
    for (auto &[key, u] : state.usage)
      counts[key] = u.count;
    Object report{{"policy", obligationDigest(v).hex()},
                  {"peak_live", peak},
                  {"acquisition_sites", created},
                  {"reserved_ms", state.elapsed},
                  {"max_calls", std::move(counts)}};
    if (v.find("analysis_visits"))
      report["analysis_visits"] = visits + revisits;
    Object trusted;
    for (auto &[key, rule] : rules)
      if (!rule.clears.empty())
        trusted[key] = Array(rule.clears.begin(), rule.clears.end());
    if (boundaries || !result.tags.empty() || !input.empty() || !trusted.empty())
      report["information_flow"] =
          Object{{"input_labels", Array(input.begin(), input.end())},
                 {"result_labels", Array(result.tags.begin(), result.tags.end())},
                 {"classifications", boundaries ? *boundaries : Value(Object{})},
                 {"trusted_clears", std::move(trusted)}};
    return report;
  }
};

// Check the original expanded work and depth limits separately. A bigger
// body with identical flow can invalidate size checks without invalidating
// its callers' summaries. The unparameterized DAG also catches recursion
// before a recursive call could create unbounded distinct flow contexts.
std::string shape(Context &ctx, NodeID id, const Value &) {
  auto fn = Function::deserialize(ctx.query("type_check", id));
  uint64_t visits = 0, height = 0;
  std::vector<std::pair<const Expr *, uint64_t>> todo{{&fn.body, 1}};
  while (!todo.empty()) {
    auto [expr, depth] = todo.back();
    todo.pop_back();
    height = std::max(height, depth);
    ++visits;
    if (expr->op == Op::Call) {
      auto child = decode(ctx.query("obligation_shape", expr->target));
      visits += child.at("visits").unsignedInteger();
      height = std::max(height, depth + child.at("height").unsignedInteger());
    }
    if (visits > MaxVisits || height > MaxDepth)
      throw Error("obligation_unknown", "analysis budget exceeded");
    if (!expr->literal())
      for (auto &input : expr->inputs)
        todo.emplace_back(&input, depth + 1);
  }
  return encode(Object{{"visits", visits}, {"height", height}});
}
} // namespace

// The parent supplies only policies that can affect this subtree. A sibling
// export changing classification must not invalidate an unrelated helper.
static std::string classificationScope(Context &ctx, NodeID id, const Value &) {
  auto fn = Function::deserialize(ctx.query("type_check", id));
  std::set<std::string> visited;
  for (auto &[callee, sig] : fn.callees) {
    visited.insert(callee.str());
    auto nested = decode(ctx.query("classification_scope", callee));
    for (auto &target : nested.array())
      visited.insert(target.string());
    if (visited.size() > 4096)
      throw Error("obligation_width", "classification closure too large");
  }
  return encode(Array(visited.begin(), visited.end()));
}

void obligations::registerQueries(Engine &engine) {
  engine.define("classification_scope", GRAPHC_OBLIGATION_SUMMARY_VERSION, {},
                classificationScope);
  engine.define("obligation_shape", GRAPHC_OBLIGATION_SUMMARY_VERSION, {}, shape);
  engine.define("obligation_summary", GRAPHC_OBLIGATION_SUMMARY_VERSION,
                Object{{"handle", nativeHandle().value()}},
                [](Context &ctx, NodeID id, const Value &params) {
                  return Analysis(ctx, params).summarize(id, params);
                });
}

Digest obligationDigest(const Value &policy) {
  return hash(policy.at("format") == ClassifiedObligations ? "obligations/2"
                                                           : "obligations/1",
              encode(policy));
}
void validateOperation(const Value &rule, const CallInterface &sig) {
  (void)parse(rule, sig);
}
// A checked program can require proofs on its entry and the components
// reachable from that entry. A named component claim never covers an
// unchecked caller. The path is selection evidence, not proof it executes.
static Object behavior(Engine &engine, NodeID entry, const Value &claims,
                       Array &outstanding) {
  require(!claims.object().empty() && claims.object().size() <= 32 &&
              encode(claims).size() <= 256 * 1024,
          "expected 1..32 behavior requirements up to 256 KiB");
  std::map<NodeID, NodeID> parent{{entry, entry}};
  std::vector<NodeID> work{entry};
  for (size_t i = 0; i < work.size(); ++i) {
    auto from = work[i];
    for (auto edge : engine.view().at(from).dependencies)
      if (edge.kind == DependencyKind::Implementation &&
          parent.emplace(edge.target, from).second)
        work.push_back(edge.target);
  }
  Object checked;
  Report report{Policy::Default, 0, {}, {}, {}, {}};
  for (auto &[label, claim] : claims.object()) {
    require(Type::validLabel(label), "invalid behavior name " + label);
    auto fields = claim.object();
    fields.try_emplace("id", entry.str());
    fields.try_emplace("op", "graph.verify_behavior");
    auto rule = AnalysisRule::parse(fields);
    require(rule.operation == "graph.verify_behavior" ||
                rule.operation == "graph.verify_temporal" ||
                rule.operation == "graph.verify_transactions",
            "expected a behavior, temporal or transaction requirement");
    require(parent.contains(rule.id) && engine.view().at(rule.id).kind == NodeKind::Function,
            "behavior subject is outside the application call graph: " + label);
    Array path;
    for (auto id = rule.id; id != entry; id = parent.at(id))
      path.push_back(id.str());
    path.push_back(entry.str());
    std::ranges::reverse(path);
    detail::checkAnalysis(engine, report, rule);
    if (!report.diagnostics.empty()) {
      auto failure = report.diagnostics.back().object();
      failure["claim"] = label;
      failure["path"] = std::move(path);
      outstanding.emplace_back(std::move(failure));
      throw Error("behavior_failed", "undischarged application behavior: " + label,
                  rule.id.str());
    }
    auto item = report.analyses.back().object();
    item["path"] = std::move(path);
    item["scope"] = rule.id == entry ? "entry" : "component";
    checked[label] = std::move(item);
  }
  return checked;
}

Object checkObligations(Engine &engine, NodeID entry, const Value &request,
                        Array &outstanding, const Snapshot *source) {
  const auto &snapshot = source ? *source : engine.view();
  auto installation = installed(snapshot);
  auto policy =
      bindClassifications(snapshot, installation ? &*installation : nullptr, entry, request);
  auto walk = [&] {
    Analysis analysis(engine, policy, true);
    try {
      return analysis.run(entry, policy);
    } catch (const Error &e) {
      outstanding = analysis.outstanding();
      throw e.atNode(entry.str());
    }
  };
  auto check = [&]() -> Object {
    if (engine.cacheMode() == CacheMode::Disabled)
      return walk();
    try {
      return Analysis(engine, policy, false).run(entry, policy);
    } catch (const Error &error) {
      if (error.code == "corrupt" || error.code == "database" ||
          error.code == "missing_blob" || error.code == "nondeterminism" ||
          error.code == "cache_miss")
        throw;
      // Replay the complete path without renaming to recover original
      // locations, live tickets and discharge actions on both failing arms.
      auto result = walk();
      if (error.code != "obligation_width")
        throw;
      return result;
    }
  };
  auto report = check();
  if (auto *claims = policy.find("behavior"))
    report["behavior"] = behavior(engine, entry, *claims, outstanding);
  return report;
}
} // namespace graphc::packages
