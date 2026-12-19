#include "Library.h"
#include <algorithm>

namespace graphc::api::stdlib {
Value creation(const Node &node) {
  return Object{{"op", "graph.create"},
                {"args", Object{{"id", node.id.str()},
                                {"kind", name(node.kind)},
                                {"payload", node.payload},
                                {"metadata", node.metadata}}}};
}

namespace {
// Repeated templates are leads, never evidence of equivalence. Abstract
// integer and Boolean literals. Argument indices, types and callees stay fixed.
void abstract(Expr &expr, Array &values) {
  if (expr.op == Op::Constant ||
      (expr.op == Op::Literal && expr.type != Type::I64 && expr.type != Type::Bool))
    return;
  if (expr.op == Op::Integer || expr.op == Op::Boolean) {
    values.emplace_back(Object{{"type", expr.type.value()}, {"value", expr.number}});
    expr.number = 0;
  }
  for (auto &input : expr.inputs)
    abstract(input, values);
}

struct Pattern {
  Array ids;
  Array initial;
  std::set<size_t> different;
  void add(NodeID id, Array values) {
    if (ids.empty())
      initial = values;
    else
      for (size_t i = 0; i < values.size(); ++i)
        if (initial.at(i) != values[i])
          different.insert(i);
    ids.emplace_back(id.str());
  }
  Value describe(Digest identity) const {
    Array parameters;
    for (auto i : different)
      parameters.emplace_back(Object{{"literal", i}, {"type", initial[i].at("type")}});
    return Object{{"template", identity.hex()},
                  {"occurrences", ids.size()},
                  {"subjects", ids},
                  {"generalize", parameters},
                  {"obligations", Array{"shared_specification", "verify_instantiations",
                                        "registration_authority"}}};
  }
};

Object failed(std::string code, Value detail = {}) {
  return {{"accepted", false},
          {"changes", Array{}},
          {"obligations",
           Array{Object{{"code", std::move(code)}, {"detail", std::move(detail)}}}}};
}
} // namespace

Value Catalog::missing(const Value &request, const Value &args) {
  auto matches = find(request);
  bool found = !matches.empty() && matches.front().accepted();
  Array blockers;
  if (!found)
    for (auto &candidate : matches) {
      if (blockers.size() == 4)
        break;
      blockers.emplace_back(Object{{"id", candidate.entry->implementation->id.str()},
                                   {"status", candidate.status},
                                   {"reasons", candidate.reasons}});
    }
  std::map<Digest, Pattern> groups;
  size_t examined = 0;
  bool truncated = false;
  for (auto id : engine.view().select({NodeKind::Function})) {
    if ((index->installation && index->installation->owners.contains(id)) ||
        index->byID.contains(id))
      continue;
    if (examined == 512) {
      truncated = true;
      break;
    }
    ++examined;
    auto fn = Function::deserialize(engine.run("type_check", id).bytes);
    Array literals;
    abstract(fn.body, literals);
    auto key = hash("library/pattern/2", encode(Array{fn.sig.description(), fn.body.pack()}));
    groups[key].add(id, std::move(literals));
  }
  Page patterns(args);
  for (auto &[key, pattern] : groups)
    if (pattern.ids.size() > 1)
      patterns.append([&] { return pattern.describe(key); });
  return std::move(patterns).finish(
      {{"missing_direct_match", !found},
       {"examined", examined},
       {"truncated", truncated},
       {"excluded", std::move(blockers)},
       {"suggested_operation", found ? "select_implementation" : "compose"}});
}

Value Catalog::propose(const Value &request) {
  if (!draft)
    throw Error("view", "registration requires a branch or transaction");
  auto subject = id(request, "subject");
  if (index->installation && index->installation->owners.contains(subject))
    return failed("package_binding_immutable");
  auto &description = request.at("description");
  auto &snapshot = engine.view();
  auto sig = readSignature(snapshot, subject);
  const Node *contract = nullptr;
  std::vector<NodeID> tests;
  for (auto obligation : obligationsFor(snapshot, subject)) {
    const auto &node = snapshot.at(obligation);
    if (node.kind == NodeKind::Contract) {
      if (request.find("contract") && id(request, "contract") != obligation)
        continue;
      if (contract)
        return failed("choose_contract");
      contract = &node;
    }
    if (node.kind == NodeKind::Test) {
      if (auto *selected = request.find("tests");
          selected && std::ranges::find(selected->array(), Value(obligation.str())) ==
                          selected->array().end())
        continue;
      tests.push_back(obligation);
    }
  }
  if (!contract)
    return failed("formal_contract_required");
  if (auto *selected = request.find("tests");
      selected && selected->array().size() != tests.size())
    return failed("unrelated_test");
  if (!std::ranges::any_of(tests, [&](auto t) { return method(snapshot.at(t)) == "unit"; }))
    return failed("unit_test_required");
  auto proof = checkObligation(engine, contract->id);
  if (proof.status != Status::Proven)
    return failed("contract_not_proven", proof.value());
  for (auto test : tests) {
    auto evidence = checkObligation(engine, test);
    if (evidence.status != Status::Passed)
      return failed("test_failed", evidence.value());
  }
  auto nodes = library::bindings(subject, sig, description, tests, contract);
  auto scratch = draft->fork();
  Array changes;
  for (auto &binding : nodes) {
    if (auto *existing = snapshot.find(binding.id)) {
      if (existing->revision != binding.revision)
        return failed("protected_binding_conflict", binding.id.str());
      continue;
    }
    scratch.putExact(binding);
    changes.emplace_back(creation(binding));
  }
  Catalog next(store, options, scratch.preview(), &scratch);
  auto candidates = next.lookup(Object{{"id", nodes.back().id.str()}});
  if (candidates.size() != 1)
    return failed("ambiguous_implementation");
  const auto &entry = *candidates.at(0);
  const auto &declared = entry.specification->payload.at("properties");
  if (!declared.array().empty()) {
    auto established =
        evaluateClaim(next.engine, entry,
                      Object{{"requires", entry.specification->payload.at("requires")},
                             {"properties", declared}});
    if (established.at("status") != "compatible")
      return failed("declared_properties_not_established", established);
  }
  auto requirements = request.object();
  for (auto key : {"description", "contract", "subject", "tests", "replace"})
    requirements.erase(key);
  if (!requirements.contains("requires"))
    requirements["requires"] = contract->payload.at("contract").at("requires");
  requirements["id"] = nodes.back().id.str();
  if (!requirements.contains("capability"))
    requirements["capability"] = entry.key();
  auto matches = next.find(requirements);
  if (matches.empty() || !matches.front().accepted())
    return failed("request_not_satisfied",
                  matches.empty() ? Value{} : Value(matches.front().value(true)));
  Object result;
  if (auto *replacement = request.find("replace")) {
    auto old = lookup(Object{{"id", *replacement}});
    if (old.size() != 1 || old.front()->capability->id != entry.capability->id)
      return failed("different_capability");
    auto comparison =
        compare(next, Object{{"ids", Array{*replacement, nodes.back().id.str()}}});
    if (comparison.at("replacement").at("status") != "compatible")
      return failed("weakened_contract", comparison);
    result["comparison"] = comparison;
  }
  auto checked = verify(next.engine, options.policy, options.jobs);
  engine.includeStatistics(next.engine);
  if (!checked.ok())
    return failed("publication_policy", checked.value(next.engine));
  result["accepted"] = true;
  result["authority"] = "specification";
  result["authorized"] = options.access == Access::Specification;
  result["implementation"] = entry.summary();
  result["proof"] = proof.value();
  result["policy_check"] = checked.value(next.engine);
  result["changes"] = std::move(changes);
  result["obligations"] = Array{};
  return result;
}
} // namespace graphc::api::stdlib
