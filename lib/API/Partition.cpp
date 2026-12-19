#include "../Verification/Sampling.h"
#include "Composition.h"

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
