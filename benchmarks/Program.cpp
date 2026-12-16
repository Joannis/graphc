#include "Program.h"

namespace graphc::benchmark {
namespace {
const Signature unary{{Type::I64}, Type::I64};
const Value x = Array{"arg", 0}, result = Array{"result"};
NodeID contractID(size_t index) {
  return NodeID::named("graphc/bench/contract/" + std::to_string(index));
}
} // namespace

Program::Program(size_t n, std::string topology, bool perFunction)
    : shape(std::move(topology)), perFunction(perFunction) {
  if (n < 10 || n > 1'000'000 || n % 2)
    throw Error("benchmark", "expected an even size from 10 to 1000000");
  if (perFunction) {
    if (n % 6 || (shape != "pairs" && shape != "fanout"))
      throw Error("benchmark", "evidence requires pairs or fanout and a multiple of six");
  } else if (shape != "chain" && shape != "tree" && shape != "shared" && shape != "fanout" &&
             shape != "recursive") {
    throw Error("benchmark", "unknown graph shape");
  }
  auto units = perFunction ? n / 3 : n - 4;
  functions.reserve(units);
  for (size_t i = 0; i < units; ++i)
    functions.push_back(NodeID::named("graphc/bench/" + shape + "/" + std::to_string(i)));
  leaf = functions.back();
  caller = functions[shape == "tree" ? (functions.size() - 2) / 2 : functions.size() - 2];
}

Value Program::body(size_t i) const {
  auto n = functions.size();
  auto call = [&](size_t index) { return Array{"call", functions.at(index).str(), x}; };
  if (functions[i] == leaf)
    return Array{"add", x, 1};
  if (functions[i] == caller)
    return Array{"add", call(n - 1), 1};
  if (perFunction) {
    if (shape == "pairs" && i % 2)
      return Array{"add", x, 1};
    return Array{"add", call(shape == "pairs" ? i + 1 : n - 1), i + 2};
  }
  if (shape == "chain")
    return call(i + 1);
  if (shape == "fanout")
    return call(n - 1);
  if (shape == "tree") {
    if (2 * i + 1 >= n)
      return Array{"sub", x, i};
    return Array{"if", Array{"lt", x, 0}, call(2 * i + 1), call(2 * i + 2)};
  }
  if (shape == "shared")
    return Array{"if", Array{"lt", x, 0}, call(i + 1), call(i + 2)};
  // Pairs of mutually recursive functions with a forward edge between pairs.
  if (i % 2 == 0)
    return call(i + 1);
  return Array{"if", Array{"lt", x, 0}, call(i - 1), call(i + 1)};
}

void Program::create(Transaction &tx, bool named) const {
  for (size_t i = 0; i < functions.size(); ++i) {
    Object metadata;
    if (named)
      metadata.emplace("name", "bench.fn." + std::to_string(i));
    tx.put(makeFunction(functions[i], unary, body(i), std::move(metadata)));
  }
  tx.put(makeTest(unit, leaf, {0}, 1));
  tx.put(makeTest(integration, caller, {0}, 2));
  tx.put(makeContract(guarantee, leaf, Array{"ge", x, 0},
                      Array{"eq", result, Array{"add", x, 1}}));
  tx.put(makeContract(downstream, caller, Array{"ge", x, 0},
                      Array{"eq", result, Array{"add", x, 2}}, {guarantee}));
  if (!perFunction)
    return;
  // The final pair already has the fixed identities used by all three edits.
  for (size_t i = 0; i + 2 < functions.size(); ++i) {
    bool single = shape == "pairs" && i % 2;
    std::vector<NodeID> assumptions;
    if (!single)
      assumptions.push_back(shape == "pairs" ? contractID(i + 1) : guarantee);
    auto expected = single ? 1 : i + 3;
    auto test = NodeID::named("graphc/bench/test/" + std::to_string(i));
    tx.put(makeTest(test, functions[i], {0}, expected));
    tx.put(makeContract(contractID(i), functions[i], Array{"ge", x, 0},
                        Array{"eq", result, Array{"add", x, expected}}, assumptions));
  }
}

void Program::mutate(Transaction &tx, std::string_view phase) const {
  if (phase == "test_only") {
    tx.put(makeTest(unit, leaf, {41}, 42));
    return;
  }
  // The first edit changes behavior on negative inputs outside the contract.
  // The second is an equivalent wrapping-arithmetic rewrite.
  Value positive = phase == "contract_preserving" ? Array{"sub", x, -1} : Array{"add", x, 1};
  tx.put(makeFunction(leaf, unary, Array{"if", Array{"lt", x, 0}, x, std::move(positive)}));
}

std::vector<QueryRequest> Program::requests(std::string_view name) const {
  std::vector<QueryRequest> result;
  result.reserve(functions.size());
  for (auto id : functions)
    result.push_back({std::string(name), id});
  return result;
}
} // namespace graphc::benchmark
