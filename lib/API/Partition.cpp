#include "../Verification/Sampling.h"
#include "Composition.h"
#include "Coordination.h"
#include "graphc/Packages/Package.h"
#include <algorithm>
#include <numeric>

namespace graphc::api::stdlib {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("partition", std::move(message));
}

// The expression is a specification. It contributes typed intermediate
// requirements and oracles for the example, never an executable body.
struct Split {
  const Value &request;
  const Array &sample;
  unsigned levels;
  size_t operations = 0, budget = 8192;
  Array arguments;
  Object goals;
  std::map<std::string, std::string> names;

  struct Schedule {
    Array steps;
    std::map<std::string, size_t> common;
  };

  explicit Split(const Value &request)
      : request(request), sample(request.at("test").at("args").array()), levels(0) {
    auto limit = request.at("partition").unsignedInteger();
    require(limit == 1 || limit == 2, "partition must be one or two operator levels");
    levels = limit;
    require(request.at("test").object().size() == 2 && request.at("test").find("expected"),
            "provide one root example with args and expected");
    require(request.at("params").array().size() == sample.size(), "one sample per parameter");
    for (size_t i = 0; i < sample.size(); ++i)
      arguments.emplace_back(Array{"arg", i});
  }

  static bool supported(const Value &op) {
    for (auto name : {"add", "sub", "mul", "div", "rem", "lt", "gt", "ge", "le", "eq", "ne",
                      "and", "or", "bit_and", "bit_or", "bit_xor"})
      if (op == name)
        return true;
    return false;
  }

  Value lower(Schedule &current, const Value &source, const Expr &typed, unsigned remaining) {
    if (std::holds_alternative<bool>(source.data) ||
        std::holds_alternative<int64_t>(source.data))
      return Array{"literal", typed.type.value(), source};
    auto &parts = source.array();
    require(!parts.empty(), "empty expression");
    if (parts[0] == "arg" || parts[0] == "literal")
      return source;
    require(parts.size() == 3 && supported(parts[0]) && typed.inputs.size() == 2,
            "partition requires a pure binary term over arguments and literals");
    auto identity = encode(source);
    if (auto it = current.common.find(identity); it != current.common.end())
      return Array{"step", it->second};
    Object step;
    if (remaining == 0) {
      auto [it, added] = names.try_emplace(identity, "goal" + std::to_string(names.size()));
      require(names.size() <= 12, "partition exceeds 12 subgoals");
      if (added) {
        auto body = schedule(source, typed);
        auto expected = graphc::detail::evaluateGround(typed, sample, Value{}, {}, budget);
        typed.type.validate(expected);
        Object task{{"params", request.at("params")},
                    {"output", typed.type.value()},
                    {"ensures", Array{"eq", Array{"result"}, source}},
                    {"steps", std::move(body)},
                    {"test", Object{{"args", sample}, {"expected", std::move(expected)}}}};
        if (auto *pre = request.find("requires"))
          task["requires"] = *pre;
        goals[it->second] = std::move(task);
      }
      step = {{"goal", it->second}, {"args", arguments}};
    } else {
      require(++operations <= 32, "partition exceeds 32 operator applications");
      auto left = lower(current, parts[1], typed.inputs[0], remaining - 1);
      auto right = lower(current, parts[2], typed.inputs[1], remaining - 1);
      step = {{"args", Array{std::move(left), std::move(right)}},
              {"output", typed.type.value()},
              {"ensures", Array{"eq", Array{"result"},
                                Array{parts[0], Array{"arg", 0}, Array{"arg", 1}}}}};
    }
    auto index = current.steps.size();
    current.common.emplace(std::move(identity), index);
    current.steps.emplace_back(std::move(step));
    return Array{"step", index};
  }

  Array schedule(const Value &source, const Expr &typed) {
    Schedule result;
    lower(result, source, typed, levels);
    require(!result.steps.empty(), "a partition must contain an operation");
    return std::move(result.steps);
  }

  Value run() {
    auto &relation = request.at("ensures").array();
    require(relation.size() == 3 && relation[0] == "eq" &&
                relation[1] == Value(Array{"result"}),
            "expected result equal to a binary expression");
    std::vector<Type> params;
    for (auto &value : request.at("params").array()) {
      auto type = Type::parse(value);
      require(type == Type::I64 || type == Type::Bool, "expected i64 or bool input");
      type.validate(sample[params.size()]);
      params.emplace_back(type);
    }
    Signature sig{std::move(params), Type::parse(request.at("output"))};
    require(sig.result == Type::I64 || sig.result == Type::Bool,
            "expected i64 or bool output");
    sig.result.validate(request.at("test").at("expected"));
    if (auto *pre = request.find("requires")) {
      auto predicate = checkPredicate(*pre, sig, false);
      require(graphc::detail::evaluateProperty(predicate, *pre, sample, {}),
              "the root example is outside the domain");
    }
    auto typed = checkPostcondition(relation, sig);
    require(typed.inputs.size() == 2, "expected binary result relation");
    auto fields = request.object();
    fields["steps"] = schedule(relation[2], typed.inputs[1]);
    fields["goals"] = std::move(goals);
    return fields;
  }
};
} // namespace

Value partition(const Value &request) {
  for (auto key : {"goals", "steps", "id", "generic", "capability", "via", "resolution",
                   "result_step", "recovery"})
    if (request.find(key))
      throw Error("field", "partition is exclusive with explicit scheduling");
  auto fields = request.object();
  fields.erase("partition");
  auto checked = normalize(fields, "compose").object();
  auto &effects = checked.try_emplace("effects", Array{}).first->second;
  require(effects.array().empty(), "automatic partition requires pure calls");
  checked["partition"] = request.at("partition");
  Value source = std::move(checked);
  auto plan = Split(source).run().object();
  plan.erase("partition");
  return plan;
}
} // namespace graphc::api::stdlib

namespace graphc::api {
namespace {
ClaimFence fence(const Value &args) {
  return {NodeID::parse(args.at("id").string()), args.at("owner").string(),
          NodeID::parse(args.at("claim").string())};
}

void requireLocalFunction(const Snapshot &snapshot,
                          const std::optional<packages::Installation> &installed, NodeID id) {
  if ((installed && installed->owners.contains(id)) ||
      snapshot.at(id).kind != NodeKind::Function)
    throw Error("claim_scope", "expected a local function", id.str());
}

Value work(Store &store, const Value &args) {
  auto number = args.at("snapshot").integer();
  auto branch = args.find("work_branch") ? args.at("work_branch").string() : "main";
  const auto &selected = args.at("ids").array();
  if (selected.empty() || selected.size() > 64)
    throw Error("limit", "expected 1..64 function IDs");
  auto snapshot = store.snapshot(number);
  auto installation = packages::installed(snapshot);
  std::map<NodeID, size_t> indexed;
  for (const auto &id : selected) {
    auto node = NodeID::parse(id.string());
    requireLocalFunction(snapshot, installation, node);
    if (!indexed.emplace(node, 0).second)
      throw Error("field", "duplicate function in work request", node.str());
  }
  size_t position = 0;
  for (auto &[id, index] : indexed)
    index = position++;
  std::vector<size_t> parent(indexed.size());
  std::iota(parent.begin(), parent.end(), 0);
  auto root = [&](size_t index) {
    while (parent[index] != index)
      index = parent[index];
    return index;
  };
  std::map<NodeID, size_t> visited;
  size_t edges = 0;
  for (const auto &[id, index] : indexed) {
    std::vector<NodeID> remaining{id};
    while (!remaining.empty()) {
      auto next = remaining.back();
      remaining.pop_back();
      auto [it, inserted] = visited.try_emplace(next, index);
      if (!inserted) {
        auto first = root(index), second = root(it->second);
        parent[std::max(first, second)] = std::min(first, second);
        continue;
      }
      if (visited.size() > 8192)
        throw Error("limit", "work reachability exceeds 8192 bindings");
      for (const auto &dependency : snapshot.at(next).dependencies) {
        if (++edges > 32768)
          throw Error("limit", "work reachability exceeds 32768 dependency edges");
        remaining.push_back(dependency.target);
      }
    }
  }
  std::map<size_t, size_t> groups;
  Array items, partition;
  auto claims = store.workClaims(branch, number);
  for (const auto &[id, index] : indexed) {
    auto [groupNumber, inserted] = groups.try_emplace(root(index), partition.size());
    if (inserted)
      partition.emplace_back(Array{});
    auto group = groupNumber->second;
    std::get<Array>(partition[group].data).emplace_back(id.str());
    Object item{
        {"id", id.str()}, {"revision", snapshot.at(id).revision.hex()}, {"group", group}};
    auto claim =
        std::ranges::find(claims, id, [](const auto &entry) { return entry.fence.id; });
    if (claim != claims.end()) {
      item["owner"] = claim->fence.owner;
      item["claim_base"] = claim->base;
      item["expires_at_ms"] = claim->expiresAt;
    }
    items.emplace_back(std::move(item));
  }
  return Object{{"format", "graphc.work/1"},         {"snapshot", number},
                {"digest", snapshot.digest().hex()}, {"branch", branch},
                {"items", std::move(items)},         {"groups", std::move(partition)}};
}
} // namespace

void attachClaims(Transaction &tx, const Value &args) {
  if (const auto *claims = args.find("claims")) {
    std::vector<ClaimFence> requested;
    for (const auto &row : claims->array()) {
      if (row.object().size() != 3)
        throw Error("field", "each claim requires id, owner and claim");
      requested.push_back(fence(row));
    }
    tx.attachClaims(std::move(requested));
  }
}

Value coordinate(Store &store, std::string_view op, const Value &args) {
  if (op == "graph.work")
    return work(store, args);
  const auto branch = args.find("branch") ? args.at("branch").string() : "main";
  if (op == "graph.claim") {
    const auto id = NodeID::parse(args.at("id").string());
    const auto base = args.at("if_base").integer();
    auto snapshot = store.snapshot(base);
    requireLocalFunction(snapshot, packages::installed(snapshot), id);
    return store.acquireClaim(branch, id, args.at("owner").string(), base,
                              args.at("request_id").string(), args.at("ttl_ms").integer());
  }
  auto claim = fence(args);
  if (op == "graph.claim_renew")
    return store.renewClaim(branch, claim, args.at("request_id").string(),
                            args.at("ttl_ms").integer());
  return store.releaseClaim(branch, claim);
}
} // namespace graphc::api
