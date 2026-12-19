#include "ObligationSummary.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <limits>

namespace graphc::packages::obligations {
namespace {
Array tags(const Labels &set) { return {set.begin(), set.end()}; }
Labels tags(const Value &list) {
  Labels result;
  for (auto &tag : list.array())
    result.insert(tag.string());
  return result;
}

unsigned count(const Value &item) {
  auto n = item.unsignedInteger();
  if (n > std::numeric_limits<unsigned>::max())
    throw Error("corrupt", "invalid obligation counter");
  return n;
}
const Array &row(const Value &record, size_t width) {
  if (record.array().size() != width)
    throw Error("corrupt", "invalid obligation summary");
  return record.array();
}
} // namespace

Id Boundary::reference(Id id) {
  if (!id || id == ~Id(0))
    return id;
  auto [it, fresh] = names.emplace(id, bindings.size());
  if (fresh)
    bindings.push_back(id);
  return it->second;
}

Id Boundary::bind(Flow &flow, const Value &ref) {
  auto id = count(ref);
  // Zero means absent. All-ones denotes conflicting retry keys after a join.
  if (!id || id == ~Id(0))
    return id;
  if (id > bindings.size())
    throw Error("corrupt", "unbound obligation identity");
  if (id == bindings.size())
    reference(++flow.next);
  return bindings[id];
}

// Visit identifiers in the same order in both directions. The input
// includes all live and pending state. A callee can affect a parent loan,
// change a protocol state or exhaust a shared capacity without returning it.
Value Boundary::write(const State &state, std::span<const Fact> values,
                      const Object *operations) {
  Array facts, live, pending, usage;
  for (const auto &f : values)
    facts.emplace_back(Array{f.unit, tags(f.tags), reference(f.identity), reference(f.ticket),
                             reference(f.status), f.test, f.inverted});
  for (const auto &[id, item] : state.live)
    live.emplace_back(Array{reference(id), item.kind, item.role, item.state, item.lock,
                            item.origin, reference(item.pending), reference(item.parent)});
  for (const auto &[id, item] : state.pending)
    pending.emplace_back(Array{reference(id), item.origin, reference(item.ticket),
                               item.success, item.failure});
  for (const auto &[name, item] : state.usage)
    if (!operations || operations->contains(name))
      usage.emplace_back(Array{name, item.count, reference(item.key)});
  return Object{{"facts", std::move(facts)},
                {"live", std::move(live)},
                {"pending", std::move(pending)},
                {"usage", std::move(usage)}};
}

std::vector<Fact> Boundary::read(Flow &flow, const Value &encoded) {
  std::vector<Fact> facts;
  for (auto &value : encoded.at("facts").array()) {
    auto &r = row(value, 7);
    facts.push_back({{r[0].string(), tags(r[1])},
                     bind(flow, r[2]),
                     bind(flow, r[3]),
                     bind(flow, r[4]),
                     r[5].boolean(),
                     r[6].boolean()});
  }
  auto &state = flow.state;
  state.live.clear();
  for (auto &item : encoded.at("live").array()) {
    auto &r = row(item, 8);
    auto id = bind(flow, r[0]);
    state.live.emplace(id, Live{r[1].string(), r[2].string(), r[3].string(), r[4].string(),
                                r[5].string(), bind(flow, r[6]), bind(flow, r[7])});
  }
  state.pending.clear();
  for (auto &item : encoded.at("pending").array()) {
    auto &r = row(item, 5);
    auto id = bind(flow, r[0]);
    state.pending.emplace(
        id, Pending{r[1].string(), bind(flow, r[2]), r[3].string(), r[4].string()});
  }
  // The callee cannot observe or modify usage of other operations.
  for (auto &item : encoded.at("usage").array()) {
    auto &r = row(item, 3);
    state.usage[r[0].string()] = {count(r[1]), bind(flow, r[2])};
  }
  return facts;
}

Value Boundary::request(const Flow &caller, const Object &operations, const Signature &sig,
                        std::span<const Fact> args) {
  Object selected;
  for (auto &[key, _] : sig.capabilities) {
    auto it = operations.find(key);
    if (it == operations.end())
      throw Error("obligation_policy", "no policy for " + key);
    selected.emplace(*it);
  }
  return Object{{"flow", write(caller.state, args, &selected)},
                {"pc", tags(caller.pc)},
                {"input", sig.effects.input ? tags(caller.input) : Array{}},
                {"operations", std::move(selected)}};
}

std::vector<Fact> Boundary::enter(Flow &callee, const Value &params) {
  callee.pc = tags(params.at("pc"));
  callee.input = tags(params.at("input"));
  return read(callee, params.at("flow"));
}

void Flow::addRevisits(uint64_t n) {
  if (n > MaxVisits - revisits)
    throw Error("obligation_unknown", "analysis visit limit exceeded");
  revisits += static_cast<unsigned>(n);
}

std::string Boundary::finish(const Flow &callee, const Fact &result) {
  return encode(Object{{"flow", write(callee.state, {&result, 1}, nullptr)},
                       {"peak", callee.peak},
                       {"revisits", callee.revisits},
                       {"created", callee.created},
                       {"elapsed", callee.state.elapsed},
                       {"calls", callee.state.calls}});
}

Fact Boundary::resume(Flow &caller, const Value &transfer) {
  auto calls = count(transfer.at("calls")), elapsed = count(transfer.at("elapsed"));
  if (calls > protocol::MaxCalls - caller.state.calls)
    throw Error("obligation_limit", "native call budget exceeded");
  if (elapsed > caller.limit - caller.state.elapsed)
    throw Error("deadline", "path exceeds deadline");
  caller.addRevisits(transfer.at("revisits").unsignedInteger());
  caller.state.calls += calls;
  caller.state.elapsed += elapsed;
  caller.peak = std::max(caller.peak, count(transfer.at("peak")));
  caller.created += count(transfer.at("created"));
  auto values = read(caller, transfer.at("flow"));
  if (values.size() != 1)
    throw Error("corrupt", "expected one obligation summary result");
  return std::move(values.front());
}
} // namespace graphc::packages::obligations
