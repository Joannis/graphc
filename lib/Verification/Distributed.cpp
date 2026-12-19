#include "Analysis.h"
#include "Evaluations.h"
#include <algorithm>
#include <deque>
#include <set>

namespace graphc::detail {
namespace {
using namespace finite;
constexpr std::string_view Format = "graphc.distributed/1";

// An operation ID is its position in the finite client workload. It is
// independent of message equality and never implicitly passed to a handler.
struct Channel {
  size_t sent = 0, pending = 0, replies = 0;
  bool acknowledged = false;
  Value originalReply;
};

struct Replica {
  Value state, logical;
  size_t applied = 0;
  std::vector<Channel> mail;
};

struct World {
  std::vector<Replica> replicas;
  size_t losses = 0;

  // Replies on the same channel are interchangeable only *after* comparing
  // their values. Retain the first reply even when every copy is lost.
  std::string key() const {
    Array result{losses};
    for (auto &peer : replicas) {
      Array channels;
      for (auto &box : peer.mail)
        channels.emplace_back(
            Array{box.sent, box.pending, box.replies, box.acknowledged, box.originalReply});
      result.emplace_back(Array{peer.state, peer.applied, std::move(channels)});
    }
    return encode(result);
  }

  bool all(size_t message, bool delivered) const {
    return std::ranges::all_of(replicas, [&](auto &peer) {
      auto &box = peer.mail[message];
      return delivered ? box.acknowledged : box.sent != 0;
    });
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
struct Observation {
  Value value;
  size_t origin, replica;
};

struct Search {
  const Value &args;
  Evaluations eval;
  Machine handler, spec;
  std::optional<Machine> observer;
  bool accepted = false, replies = false, requireDelivery = true;
  std::string consistency = "ordered", loss = "both", phase;
  size_t maxStates, maxTransitions, attempts, copies, window, maxLosses;
  Array messages, initial;
  std::deque<Vertex> vertices;
  std::set<std::string> seen;
  std::map<size_t, Observation> subsets;
  size_t current = 0, transitions = 0, bytes = 0, retries = 0, duplicates = 0, late = 0,
         droppedRequests = 0, droppedReplies = 0, successful = 0, exhausted = 0;
  Object event, report;

  Search(Context &ctx, NodeID id, const Value &args)
      : args(args), eval(ctx), handler(ctx, id),
        spec(ctx, NodeID::parse(args.at("specification").string())),
        maxStates(bound(args, "max_states", 4096, MaxStates)),
        maxTransitions(bound(args, "max_transitions", MaxTransitions, MaxTransitions)),
        attempts(bound(args, "attempts", 2, 4)), copies(bound(args, "copies", 1, 4)),
        window(bound(args, "window", args.at("messages").array().size(), 8)),
        maxLosses(args.find("max_losses") ? args.at("max_losses").unsignedInteger() : 0) {
    if (args.find("require_delivery"))
      requireDelivery = args.at("require_delivery").boolean();
    if (args.find("consistency"))
      consistency = args.at("consistency").string();
    if (consistency != "ordered" && consistency != "unordered" && consistency != "convergent")
      throw Error("field", "expected ordered, unordered or convergent consistency");
    if (args.find("loss"))
      loss = args.at("loss").string();
    if (loss != "request" && loss != "reply" && loss != "both")
      throw Error("field", "expected request, reply or both for loss");
    if (maxLosses > 8)
      throw Error("limit", "expected at most eight losses");
    if (auto *offset = args.find("trace_offset"))
      offset->unsignedInteger();
    auto &sig = handler.signature();
    if (sig.parameters.size() != 2)
      throw Error("type", "expected (Message, State) handler");
    auto &message = sig.parameters[0], &state = sig.parameters[1], &out = sig.result;
    if (state != out) {
      accepted = true;
      auto withReply = std::vector<std::string>{"accepted", "reply", "state"};
      if (out.kind() != Type::Kind::Record ||
          (out.labels() != withReply &&
           out.labels() != std::vector<std::string>{"accepted", "state"}) ||
          out.part(0) != Type::Bool || out.part(out.length() - 1) != state)
        throw Error(
            "type",
            "handler result must be State or {accepted:bool, state:State, optional reply}");
      replies = out.labels() == withReply;
    }
    Type logical = state;
    if (auto *ref = args.find("observe")) {
      observer.emplace(ctx, NodeID::parse(ref->string()));
      if (observer->signature().parameters != std::vector<Type>{state})
        throw Error("type", "expected observe(State) -> Logical");
      logical = observer->signature().result;
    }
    auto expected =
        replies ? Type::record({{"reply", out.part(1)}, {"state", logical}}) : logical;
    if (spec.signature().parameters != std::vector<Type>{message, logical} ||
        spec.signature().result != expected)
      throw Error("type",
                  "expected a reference transition on the observed state and matching reply");
    if (args.at("messages").array().empty() || args.at("messages").array().size() > 8)
      throw Error("limit", "expected 1..8 messages in issue order");
    for (auto &raw : args.at("messages").array())
      messages.push_back(normalize(message, raw));
    initial.push_back(normalize(state, args.at("initial")));
    if (auto *peers = args.find("peers")) {
      if (peers->array().size() > 2)
        throw Error("limit", "expected at most two additional replicas");
      for (auto &raw : peers->array())
        initial.push_back(normalize(state, raw));
    }
    if (encode(messages).size() + encode(initial).size() > 128 * 1024)
      throw Error("limit", "workload exceeds 128 KiB");
    report = {{"format", Format},
              {"handler", handler.digest().hex()},
              {"specification", spec.digest().hex()},
              {"observe", observer ? Value(observer->digest().hex()) : Value{}},
              {"consistency", consistency},
              {"require_delivery", requireDelivery},
              {"window", window},
              {"attempts", attempts},
              {"copies", copies},
              {"max_losses", maxLosses},
              {"loss", loss},
              {"replies_checked", replies},
              {"messages", messages.size()},
              {"replicas", initial.size()}};
  }

  Array path(size_t vertex) const {
    Array result;
    for (size_t i = vertex; i; i = vertices[i].parent)
      result.emplace_back(vertices[i].event);
    std::ranges::reverse(result);
    return result;
  }

  [[noreturn]] void fail(std::string reason, Object info = {}) const {
    auto trace = path(current);
    if (!event.empty())
      trace.emplace_back(event);
    auto example = tracePage(args, trace);
    example["initial"] = initial;
    example["messages"] = messages;
    example["phase"] = phase;
    example.merge(info);
    throw Failure{std::move(reason), std::move(example)};
  }

  void enqueue(World next) {
    if (!vertices.empty()) {
      if (transitions == maxTransitions)
        throw Error("budget", "max_transitions");
      ++transitions;
    }
    auto key = next.key();
    auto cost = key.size();
    if (!seen.insert(std::move(key)).second)
      return;
    if (vertices.size() == maxStates)
      throw Error("budget", "max_states");
    bytes += cost + encode(event).size();
    for (auto &peer : next.replicas)
      bytes += encode(peer.logical).size();
    if (bytes > MaxBytes)
      throw Error("budget", "bytes");
    vertices.push_back({std::move(next), current, event});
  }

  Value observe(const Value &state) {
    phase = "observe";
    return observer ? eval(*observer, {state}) : state;
  }

  void deliver(World next, size_t r, size_t i) {
    auto &peer = next.replicas[r];
    auto &box = peer.mail[i];
    --box.pending;
    auto bit = size_t(1) << i;
    bool duplicate = (peer.applied & bit) != 0;
    duplicates += duplicate;
    late += box.acknowledged;
    phase = "handler";
    auto out = eval(handler, {messages[i], peer.state});
    bool ok = !accepted || out.at("accepted").boolean();
    event["accepted"] = ok;
    peer.state = accepted ? out.at("state") : out;
    auto actual = observe(peer.state);
    phase = "delivery";
    if (ok && !duplicate) {
      if (consistency == "ordered" && peer.applied != bit - 1)
        fail("out_of_order", {{"applied_mask", peer.applied}});
      phase = "specification";
      auto reference = eval(spec, {messages[i], peer.logical});
      peer.logical = replies ? reference.at("state") : reference;
      if (replies)
        box.originalReply = reference.at("reply");
      peer.applied |= bit;
    }
    phase = "delivery";
    if (actual != peer.logical)
      fail(!ok         ? "rejected_effect"
           : duplicate ? "duplicate_effect"
                       : "incorrect_effect",
           {{"expected", peer.logical}, {"observed", actual}});
    if (ok) {
      if (replies && out.at("reply") != box.originalReply)
        fail(duplicate ? "unstable_reply" : "incorrect_reply",
             {{"expected", box.originalReply}, {"observed", out.at("reply")}});
      if (replies)
        for (size_t other = 0; other < next.replicas.size(); ++other) {
          auto &p = next.replicas[other];
          if (other != r && (p.applied & bit) && p.mail[i].originalReply != box.originalReply)
            fail("replica_reply", {{"other_replica", other},
                                   {"expected", p.mail[i].originalReply},
                                   {"observed", box.originalReply}});
        }
      if (!box.acknowledged)
        ++box.replies;
    }
    enqueue(std::move(next));
  }

  // Compare across schedules as well as across the replicas of one run.
  // This checks every common subset, including quiescent prefixes.
  void agree(const World &world) {
    if (consistency != "convergent")
      return;
    phase = "convergence";
    for (size_t r = 0; r < world.replicas.size(); ++r) {
      auto &peer = world.replicas[r];
      auto [it, fresh] =
          subsets.try_emplace(peer.applied, Observation{peer.logical, current, r});
      if (!fresh && it->second.value != peer.logical)
        fail("divergent_observation", {{"applied_mask", peer.applied},
                                       {"replica", r},
                                       {"observed", peer.logical},
                                       {"other_replica", it->second.replica},
                                       {"other_trace", path(it->second.origin)},
                                       {"expected", it->second.value}});
    }
  }

  void expand(const World &source) {
    event.clear();
    agree(source);
    size_t base = 0;
    while (base < messages.size() && source.all(base, true))
      ++base;
    auto before = transitions;
    for (size_t r = 0; r < source.replicas.size(); ++r)
      for (size_t i = 0; i < messages.size(); ++i) {
        auto &box = source.replicas[r].mail[i];
        auto start = [&](std::string_view kind) {
          phase = "network";
          event = {{"op", kind}, {"replica", r}, {"message", i}};
        };
        // Issue in order, slide the window after every peer has acknowledged
        // the oldest operation. A timeout can precede request or reply delivery.
        if (!box.acknowledged && box.sent < attempts && i < base + window &&
            (i == 0 || source.all(i - 1, false))) {
          for (size_t n = 1; n <= copies; ++n) {
            start(box.sent ? "retry" : "send");
            event["copies"] = n;
            World next = source;
            auto &ch = next.replicas[r].mail[i];
            retries += ch.sent != 0;
            event["attempt"] = ++ch.sent;
            ch.pending += n;
            enqueue(std::move(next));
          }
        }
        // Already acknowledged channels can still contain stale requests.
        if (box.pending) {
          start("deliver");
          deliver(source, r, i);
          if (source.losses < maxLosses && loss != "reply") {
            start("lose_request");
            ++droppedRequests;
            World next = source;
            --next.replicas[r].mail[i].pending;
            ++next.losses;
            enqueue(std::move(next));
          }
        }
        if (box.replies) {
          start("ack");
          World next = source;
          auto &ch = next.replicas[r].mail[i];
          ch.acknowledged = true;
          // All additional replies are identical and unobservable to the
          // sender once this operation is acknowledged.
          ch.replies = 0;
          enqueue(std::move(next));
          if (source.losses < maxLosses && loss != "request") {
            start("lose_reply");
            ++droppedReplies;
            next = source;
            --next.replicas[r].mail[i].replies;
            ++next.losses;
            enqueue(std::move(next));
          }
        }
      }
    if (transitions == before) {
      if (base == messages.size())
        ++successful;
      else {
        ++exhausted;
        if (requireDelivery) {
          event.clear();
          phase = "delivery";
          fail("delivery_exhausted", {{"unacknowledged", base}, {"losses", source.losses}});
        }
      }
    }
  }

  void explore() {
    try {
      World start;
      for (auto &value : initial) {
        auto logical = observe(value);
        if (!start.replicas.empty() && logical != start.replicas.front().logical)
          throw Error("domain", "initial replicas must have the same logical observation");
        start.replicas.push_back(
            {value, std::move(logical), 0, std::vector<Channel>(messages.size())});
      }
      enqueue(std::move(start));
      for (current = 0; current < vertices.size(); ++current)
        expand(vertices[current].world);
      if (successful)
        report["status"] = "proven";
      else {
        report["status"] = "inconsistent";
        report["reason"] = "no acknowledged run";
      }
    } catch (const Error &e) {
      if (e.code == "budget" || e.code == "predicate_limit") {
        eval.ctx.nonReusable();
        report["status"] = "unknown";
        report["reason"] = e.code == "budget" ? e.what() : "evaluation budget reached";
      } else
        fail("guard", {{"guard", guard(e)}});
    }
  }

  Object check() {
    try {
      explore();
    } catch (const Failure &issue) {
      report["status"] = "disproven";
      report["reason"] = issue.reason;
      report["counterexample"] = issue.example;
    }
    auto &status = report.at("status").string();
    report["complete"] = status == "proven" || status == "inconsistent";
    report["states"] = vertices.size();
    report["transitions"] = transitions;
    report["retry_edges"] = retries;
    report["duplicate_deliveries"] = duplicates;
    report["late_deliveries"] = late;
    report["request_losses"] = droppedRequests;
    report["reply_losses"] = droppedReplies;
    report["completed_states"] = successful;
    report["exhausted_states"] = exhausted;
    report["compared_subsets"] = subsets.size();
    return report;
  }
};

std::string verify(Context &ctx, NodeID id, const Value &args) try {
  fields(args, {"initial", "messages", "peers", "observe", "specification", "consistency",
                "attempts", "copies", "loss", "max_losses", "require_delivery", "window",
                "trace_offset", "max_states", "max_transitions"});
  return encode(Search(ctx, id, args).check());
} catch (const Error &e) {
  if (e.code != "unsupported")
    throw;
  return encode(Object{{"format", Format}, {"status", "unsupported"}, {"reason", e.what()}});
}
} // namespace
void registerDistributed(Engine &engine) {
  engine.define("verify_distributed", GRAPHC_DISTRIBUTED_VERSION,
                Object{{"semantics", SemanticsVersion}, {"version", 1}}, verify);
}
} // namespace graphc::detail
