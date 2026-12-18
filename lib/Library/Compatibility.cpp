#include "Bounds.h"
#include <algorithm>

namespace graphc::library {
namespace {
const Value Input = Array{"arg", 0}, Output = Array{"result"};

Value at(const Value &xs, int i) { return Array{"at", xs, i}; }
Value both(Value a, Value b) {
  if (a == Value(true))
    return b;
  if (b == Value(true))
    return a;
  return Array{"and", std::move(a), std::move(b)};
}

Object unknown(std::string reason) {
  return {{"status", "unknown"}, {"reason", std::move(reason)}};
}
} // namespace

bool proofRequested(const Value &request) {
  if (request.find("ensures") || request.find("properties"))
    return true;
  if (auto *methods = request.find("evidence"))
    return std::ranges::find(methods->array(), Value("formal_proof")) !=
           methods->array().end();
  return false;
}

// Translate supported vocabulary into ordinary predicate syntax. Descriptive
// tags are neither assumptions in the solver nor substitutes for this step.
std::optional<Value> propertyPredicate(const Signature &sig, std::string_view property) {
  if ((property == "nonnegative" || property == "positive") && sig.result.numeric())
    return Array{property == "nonnegative" ? "ge" : "gt", Output,
                 Array{"literal", sig.result.value(), 0}};
  if (property == "total")
    return true; // verify_contract also proves guard safety.
  if (sig.parameters.size() != 1)
    return {};
  const auto &param = sig.parameters[0];
  if (property == "big_endian_u16" && param == Type::U16 && sig.result == Type::I64 &&
      sig.effects.output) {
    Value word = Array{"cast", "i64", Input};
    return both(
        Array{"eq", Output, 2},
        both(Array{"eq", Array{"output_length"}, 2},
             both(Array{"eq", Array{"output_byte", 0}, Array{"lshr", word, 8}},
                  Array{"eq", Array{"output_byte", 1}, Array{"bit_and", word, 255}})));
  }
  if (property == "modular_sum" && param == Type::array(Type::I32, 4) &&
      sig.result == Type::I32) {
    auto sum = at(Input, 0);
    for (int i = 1; i < 4; i++)
      sum = Array{"add", sum, at(Input, i)};
    return Array{"eq", Output, sum};
  }
  if (property == "identity" && param == sig.result)
    return Array{"eq", Output, Input};
  if (property == "length_preserved")
    return Array{"eq", Array{"length", Input}, Array{"length", Output}};
  if (param.kind() != Type::Kind::Array || param.length() != 3 || param != sig.result)
    return {};
  auto element = param.element();
  auto tagged = element == Type::record({{"key", Type::I32}, {"tag", Type::I32}});
  if (!tagged && element.kind() != Type::Kind::Integer)
    return {};
  auto key = [&](Value x) -> Value { return tagged ? Value(Array{"field", x, "key"}) : x; };
  auto sorted = both(Array{"le", key(at(Output, 0)), key(at(Output, 1))},
                     Array{"le", key(at(Output, 1)), key(at(Output, 2))});
  if (property == "sorted")
    return sorted;
  if (property != "stable" && property != "permutation")
    return {};
  std::array<int, 3> order{0, 1, 2};
  Value any;
  do {
    Array reordered{"array"};
    for (int i : order)
      reordered.push_back(at(Input, i));
    Value same = Array{"eq", Output, reordered};
    if (property == "stable")
      for (int n = 0; n < 2; ++n)
        if (order[n] > order[n + 1])
          same =
              both(same, Array{"lt", key(at(Input, order[n])), key(at(Input, order[n + 1]))});
    any = any.isNull() ? same : Value(Array{"or", same, any});
  } while (std::next_permutation(order.begin(), order.end()));
  return property == "stable" ? both(sorted, any) : any;
}

// Rebind the input of a unary successor to the result of its predecessor.
Value substituteResult(const Value &predicate, const Value &replacement) {
  if (predicate == Input)
    return replacement;
  if (auto *array = std::get_if<Array>(&predicate.data)) {
    Array out;
    for (auto &elem : *array)
      out.emplace_back(substituteResult(elem, replacement));
    return out;
  }
  if (auto *obj = std::get_if<Object>(&predicate.data)) {
    Object out;
    for (auto &[key, elem] : *obj)
      out[key] = substituteResult(elem, replacement);
    return out;
  }
  return predicate;
}

std::optional<Value> postcondition(const Signature &sig, const Value &request) {
  auto post = request.find("ensures") ? request.at("ensures") : Value(true);
  if (auto *laws = request.find("properties"))
    for (auto &property : laws->array()) {
      auto law = propertyPredicate(sig, property.string());
      if (!law)
        return {};
      post = both(std::move(post), *law);
    }
  return post;
}

Object evaluateClaim(Engine &engine, const Entry &e, const Value &request) {
  const auto &spec = e.specification->payload;
  auto contract = e.contract(engine.view());
  if (auto *pre = request.find("requires"); pre && *pre != true) {
    try {
      checkPredicate(*pre, e.sig, false);
    } catch (const Error &error) {
      auto result = unknown("ill_typed_precondition");
      result["diagnostic"] = diagnostic(error);
      return result;
    }
    if (*pre == false)
      return unknown("empty_precondition");
  }
  if (!contract && proofRequested(request))
    return unknown("no_matching_formal_contract");
  auto pre = request.find("requires") ? request.at("requires") : Value(true);
  // A specialization always has to justify transfer from its representative,
  // even when a client relies only on the signature.
  if (!e.instance && !proofRequested(request) && spec.at("requires") == true) {
    if (pre == true)
      return {{"status", "compatible"}, {"reason", "no_guarantee_requested"}};
    // Check an explicit input restriction for totality and nonemptiness even
    // when the consumer only asks about structural applicability.
    contract.reset();
  }
  auto *terms = std::get_if<Array>(&spec.at("requires").data);
  if (auto *budget = request.find("memory_bytes");
      budget && e.sig.effects.memory && pre == true && terms && terms->size() == 3 &&
      (*terms)[0] == "ge" && (*terms)[1] == Value(Array{"memory_limit"}))
    pre = Array{"ge", Array{"memory_limit"}, *budget};
  if (auto *sizes = request.find("sizes"))
    pre = both(std::move(pre), sizeGuard(e.sig, *sizes));
  auto formula = postcondition(e.sig, request);
  if (!formula)
    return unknown("unmodeled_property");
  auto &post = *formula;
  if (auto *laws = request.find("properties"))
    for (auto &property : laws->array()) {
      if (property == Value("stable")) {
        // For untagged scalars, equal values are observationally identical.
        // Require an explicit stable variant in addition to the proof.
        auto &names = spec.at("properties").array();
        if (std::ranges::find(names, property) == names.end())
          return {{"status", "incompatible"}, {"reason", "stability_not_offered"}};
      }
    }
  std::optional<graphc::Evidence> proof;
  if (contract)
    proof = checkObligation(engine, *contract);
  if (proof && proof->status != Status::Proven)
    return {{"status", proof->status == Status::Disproven ? "incompatible" : "unknown"},
            {"reason", "contract_not_proven"},
            {"result", name(proof->status)},
            {"obligation", contract->str()},
            {"artifact", proof->output.hex()}};
  Object result;
  // Exact agreement is sufficient even outside the implication fragment.
  if (proof && pre == spec.at("requires") &&
      (post == spec.at("ensures") || post == Value(true))) {
    result = {{"status", "compatible"}, {"reason", "matching_contract"}};
  } else {
    try {
      auto implication = engine.run(
          "contract_implication", e.specification->id,
          Object{{"requires", pre}, {"ensures", post}, {"domain_only", !contract}});
      result = decode(implication.bytes).object();
      result["implication"] = implication.output.hex();
    } catch (const Error &error) {
      if (error.code == "cache_miss")
        throw;
      result = unknown("ill_typed_or_unsupported_predicate");
      result["diagnostic"] = diagnostic(error);
    }
  }
  if (!proof)
    return result;
  result["obligation"] = contract->str();
  result["artifact"] = proof->output.hex();
  result["key"] = proof->key.hex();
  if (e.instance) {
    result["theorem"] = proof->details.at("theorem");
    result["derivation"] = proof->details.at("derivation");
  }
  if (auto *scope = proof->details.find("memory_scope"))
    result["scope"] = *scope;
  return result;
}

} // namespace graphc::library
