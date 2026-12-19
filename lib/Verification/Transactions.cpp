#include "Analysis.h"
#include "Evaluations.h"
#include <algorithm>
#include <deque>
#include <set>

namespace graphc::detail {
namespace {
using namespace finite;
constexpr std::string_view Format = "graphc.transactions/1";

// An operation is identified by its client workload position, never by
// equality of its arguments. The handler only sees the supplied request.
// Keep the original reply through retries even if no reply reached the client.
enum class Phase { Ready, Running, Pending, Done };
struct Operation {
  Phase phase = Phase::Ready;
  size_t attempts = 0, epoch = 0;
  bool committed = false;
  Value tentative, original;
  void interrupt() {
    tentative = {};
    epoch = 0;
    phase = Phase::Ready;
  }
};
struct World {
  Value state;
  size_t epoch = 0, faults = 0;
  std::vector<Operation> work;
  std::string key() const {
    Array key{state, epoch, faults};
    for (auto &op : work)
      key.emplace_back(Array{static_cast<size_t>(op.phase), op.attempts, op.epoch,
                             op.committed, op.tentative, op.original});
    return encode(key);
  }
};
struct Vertex {
  World world;
  size_t parent;
  Object event;
};
struct Failure {
  std::string reason;
  Object example;
};

struct Transactions {
  const Value &request;
  Evaluations evaluate;
  Machine handler;
  std::optional<Machine> specification;
  std::optional<Expr> invariant, transition, retry, covers;
  bool actions, completion = true, covered = false;
  std::string isolation = "serial";
  size_t maxStates, maxTransitions, attempts, maxFaults;
  Array requests, clients;
  World initial;
  std::deque<Vertex> vertices;
  std::set<std::string> seen;
  size_t current = 0, edges = 0, bytes = 0, completed = 0, exhausted = 0;
  size_t commits = 0, conflicts = 0, cancellations = 0, crashes = 0, losses = 0, repeats = 0;
  Object event, report;

  Transactions(Context &ctx, NodeID id, const Value &args)
      : request(args), evaluate(ctx), handler(ctx, id),
        actions(stepSignature(handler.signature())),
        maxStates(bound(args, "max_states", MaxStates, MaxStates)),
        maxTransitions(bound(args, "max_transitions", MaxTransitions, MaxTransitions)),
        attempts(bound(args, "attempts", 4, 8)),
        maxFaults(args.find("max_faults") ? args.at("max_faults").unsignedInteger() : 1) {
    auto &sig = handler.signature();
    auto &state = sig.parameters[1];
    if (auto *mode = args.find("isolation"))
      isolation = mode->string();
    if (isolation != "serial" && isolation != "optimistic" && isolation != "blind")
      throw Error("field", "expected serial, optimistic or blind isolation");
    if (auto *required = args.find("require_completion"))
      completion = required->boolean();
    if (maxFaults > 4)
      throw Error("limit", "expected at most four faults");
    if (auto *offset = args.find("trace_offset"))
      offset->unsignedInteger();
    initial.state = normalize(state, args.at("initial"));
    auto &work = args.at("requests").array();
    if (work.empty() || work.size() > 8)
      throw Error("limit", "expected 1..8 transaction requests");
    for (auto &item : work) {
      clients.emplace_back(requests.size());
      requests.push_back(normalize(sig.parameters[0], item));
    }
    if (auto *order = args.find("clients")) {
      clients = order->array();
      if (clients.size() != requests.size())
        throw Error("field", "each request needs a client number");
      for (auto &client : clients)
        (void)client.unsignedInteger();
    }
    if (encode(requests).size() + encode(initial.state).size() > 128 * 1024)
      throw Error("limit", "transaction workload exceeds 128 KiB");
    initial.work.resize(requests.size());
    if (auto *other = args.find("specification")) {
      specification.emplace(ctx, NodeID::parse(other->string()));
      auto &ref = specification->signature();
      if (ref.parameters != sig.parameters || ref.result != sig.result)
        throw Error("type", "transaction specification requires the same interface");
    }
    if (auto *expr = args.find("invariant"))
      invariant = predicate(*expr, Signature{{state}, Type::Bool}, false, "invariant");
    if (auto *expr = args.find("transition"))
      transition = predicate(*expr, sig, true, "transition");
    if (auto *expr = args.find("retry"))
      retry = predicate(*expr, sig, true, "retry");
    if (auto *expr = args.find("covers"))
      covers = predicate(*expr, sig, true, "covers");
    report = {{"format", Format},
              {"subject", id.str()},
              {"closure", handler.digest().hex()},
              {"boundary", "atomic_commit"},
              {"isolation", isolation},
              {"requests", requests.size()},
              {"clients", clients},
              {"attempts", attempts},
              {"max_faults", maxFaults},
              {"require_completion", completion},
              {"stable_reply", actions && !retry},
              {"statement", hash("transactions/1", encode(Array{id.str(), args})).hex()}};
    if (specification)
      report["specification"] = specification->digest().hex();
  }

  [[noreturn]] void fail(std::string reason, Object info = {}) const {
    Array path;
    for (size_t i = current; i; i = vertices.at(i).parent)
      path.emplace_back(vertices.at(i).event);
    std::ranges::reverse(path);
    if (!event.empty())
      path.emplace_back(event);
    auto example = tracePage(request, path);
    example["state"] = vertices.at(current).world.state;
    example.insert(info.begin(), info.end());
    throw Failure{std::move(reason), std::move(example)};
  }

  void enqueue(World next) {
    if (!vertices.empty() && ++edges > maxTransitions)
      throw Error("budget", "transaction transition limit reached");
    auto key = next.key();
    if (!seen.insert(key).second)
      return;
    bytes += key.size() + encode(event).size();
    if (bytes > MaxBytes || vertices.size() >= maxStates)
      throw Error("budget", "transaction state limit reached");
    vertices.push_back({std::move(next), current, event});
  }

  void begin(const World &source, size_t i) {
    if (source.work[i].attempts == attempts)
      return;
    for (size_t j = 0; j < source.work.size(); ++j) {
      auto phase = source.work[j].phase;
      if ((j < i && clients[i] == clients[j] && phase != Phase::Done) ||
          (isolation == "serial" && phase == Phase::Running))
        return;
    }
    World next = source;
    auto &op = next.work[i];
    event = {{"kind", "begin"},
             {"request", i},
             {"attempt", ++op.attempts},
             {"epoch", source.epoch}};
    op.phase = Phase::Running;
    op.epoch = source.epoch;
    op.tentative = evaluate(handler, {requests[i], source.state});
    enqueue(std::move(next));
  }

  void commit(const World &source, size_t i) {
    World next = source;
    auto &op = next.work[i];
    if (isolation == "optimistic" && op.epoch != source.epoch) {
      ++conflicts;
      event = {{"kind", "conflict"}, {"request", i}};
      op.interrupt();
      enqueue(std::move(next));
      return;
    }
    event = {{"kind", "commit"},
             {"request", i},
             {"retry", op.committed},
             {"snapshot", op.epoch},
             {"epoch", source.epoch}};
    // The atomic commit is the linearization point. Recompute the legal
    // transition *here*, including replies. An overlapping stale write is
    // permitted only if indistinguishable from the serial transition.
    Array inputs{requests[i], source.state};
    auto &out = op.tentative;
    const auto &state = actions ? out.at("state") : out;
    auto &model = !op.committed && specification ? *specification : handler;
    if (&model != &handler || op.epoch != source.epoch) {
      auto expected = evaluate(model, inputs);
      if (out != expected)
        fail("nonserial_commit", {{"expected", expected}, {"actual", out}});
    }
    if (op.committed) {
      ++repeats;
      if (state != source.state)
        fail("duplicate_effect", {{"actual", out}});
      if (retry ? !evaluate.budget.holds(*retry, inputs, out)
                : (actions && op.original != out.at("action")))
        fail("retry_reply", {{"original", op.original}, {"actual", out}});
    } else {
      ++commits;
      if (transition && !evaluate.budget.holds(*transition, inputs, out))
        fail("transition", {{"actual", out}});
      if (covers && evaluate.budget.holds(*covers, inputs, out))
        covered = true;
      op.committed = true;
      if (actions)
        op.original = out.at("action");
    }
    if (invariant && !evaluate.budget.holds(*invariant, {state}))
      fail("invariant", {{"actual", out}});
    next.epoch += source.state != state;
    next.state = state;
    op.interrupt();
    op.phase = Phase::Pending;
    enqueue(std::move(next));
  }

  void expand(const World &source) {
    size_t before = edges;
    bool active = false;
    bool done = true;
    for (size_t i = 0; i < source.work.size(); ++i) {
      auto &op = source.work[i];
      if (op.phase == Phase::Done)
        continue;
      done = false;
      if (op.phase == Phase::Ready) {
        begin(source, i);
        continue;
      }
      active = true;
      if (op.phase == Phase::Running)
        commit(source, i);
      else {
        World next = source;
        next.work[i].phase = Phase::Done;
        event = {{"kind", "ack"}, {"request", i}};
        enqueue(std::move(next));
      }
      if (source.faults < maxFaults) {
        World next = source;
        ++next.faults;
        next.work[i].interrupt();
        if (op.phase == Phase::Running)
          ++cancellations;
        else
          ++losses;
        event = {{"kind", op.phase == Phase::Running ? "rollback" : "lost_reply"},
                 {"request", i}};
        enqueue(std::move(next));
      }
    }
    if (active && source.faults < maxFaults) {
      ++crashes;
      World next = source;
      ++next.faults;
      for (auto &op : next.work)
        if (op.phase == Phase::Running || op.phase == Phase::Pending)
          op.interrupt();
      event = {{"kind", "crash"}};
      enqueue(std::move(next));
    }
    if (edges == before) {
      if (done)
        ++completed;
      else {
        ++exhausted;
        if (completion) {
          event.clear();
          fail("attempts_exhausted");
        }
      }
    }
  }

  Object check() {
    try {
      try {
        enqueue(std::move(initial));
        if (invariant && !evaluate.budget.holds(*invariant, {vertices.front().world.state}))
          fail("initial_invariant");
        for (current = 0; current < vertices.size(); ++current)
          expand(vertices[current].world);
        report["status"] = "proven";
        if (!completed) {
          report["status"] = "inconsistent";
          report["reason"] = "no complete schedule";
        } else if (covers && !covered) {
          report["status"] = "disproven";
          report["reason"] = "requested transition is unreachable";
        }
      } catch (const Error &e) {
        if (e.code == "budget" || e.code == "predicate_limit") {
          evaluate.ctx.nonReusable();
          report["status"] = "unknown";
          report["reason"] = e.code == "budget" ? e.what() : "evaluation budget reached";
        } else
          fail("guard", {{"guard", guard(e)}});
      }
    } catch (const Failure &issue) {
      report["status"] = "disproven";
      report["reason"] = issue.reason;
      report["counterexample"] = issue.example;
    }
    report["complete"] = current == vertices.size() && report.at("status") != "unknown";
    if (covers)
      report["covered"] = covered;
    report["states"] = vertices.size();
    report["transitions"] = edges;
    report["commit_edges"] = commits;
    report["retry_commits"] = repeats;
    report["conflicts"] = conflicts;
    report["rollbacks"] = cancellations;
    report["crashes"] = crashes;
    report["lost_replies"] = losses;
    report["completed_states"] = completed;
    report["exhausted_states"] = exhausted;
    return report;
  }
};

std::string verify(Context &ctx, NodeID id, const Value &args) try {
  fields(args, {"initial", "requests", "clients", "specification", "isolation", "max_faults",
                "attempts", "require_completion", "invariant", "transition", "retry",
                "covers", "max_states", "max_transitions", "trace_offset"});
  return encode(Transactions(ctx, id, args).check());
} catch (const Error &e) {
  if (e.code != "unsupported")
    throw;
  return encode(Object{{"format", Format}, {"status", "unsupported"}, {"reason", e.what()}});
}
} // namespace
void registerTransactions(Engine &engine) {
  engine.define("verify_transactions", GRAPHC_TRANSACTIONS_VERSION,
                Object{{"semantics", SemanticsVersion}, {"version", 1}}, verify);
}
} // namespace graphc::detail
