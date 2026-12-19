#include "Inference.h"
#include "../Graph/ExpressionTree.h"
#include "Library.h"
#include "graphc/Verification/Equivalence.h"
#include <algorithm>

namespace graphc::api {
namespace {
using namespace construction;
using detail::Expression;

// Abstract literal leaves, never attributes or control structure. Identical
// columns indicate a shared parameter, including repeated uses of one value.
struct Family {
  Signature sig;
  std::map<std::string, size_t> columns;
  std::vector<Array> bindings;
  Array replacements;

  explicit Family(Signature sig, size_t count) : sig(std::move(sig)), bindings(count) {}

  void match(const std::vector<const Expression *> &sites) {
    auto &first = *sites.front();
    bool same = std::ranges::all_of(sites, [&](auto *expr) {
      return expr->operation == first.operation &&
             expr->operands.size() == first.operands.size();
    });
    if (same) {
      for (size_t i = 0; i < first.operands.size(); ++i) {
        std::vector<const Expression *> nested;
        for (auto *expr : sites)
          nested.push_back(&expr->operands[i]);
        match(nested);
      }
      return;
    }
    Array values;
    std::optional<Type> type;
    for (auto *expr : sites) {
      if (!expr->operands.empty())
        throw Error("pattern", "operation mismatch at " + first.path);
      const Value *value = &expr->operation;
      if (expr->tag() == "literal") {
        auto &a = value->array();
        if (a[1] != "i64" && a[1] != "bool")
          throw Error("pattern", "only bool and i64 literals can be generalized");
        value = &a[2];
      }
      if (!std::holds_alternative<bool>(value->data) &&
          !std::holds_alternative<int64_t>(value->data))
        throw Error("pattern", "expected literal differences at " + first.path);
      auto current = std::holds_alternative<bool>(value->data) ? Type::Bool : Type::I64;
      if (type && *type != current)
        throw Error("pattern", "parameter types differ at " + first.path);
      type = current;
      values.push_back(*value);
    }
    auto [column, added] = columns.emplace(encode(values), sig.parameters.size());
    if (added) {
      sig.parameters.push_back(*type);
      scalarDomain(sig);
      for (size_t i = 0; i < sites.size(); ++i)
        bindings[i].push_back(values[i]);
    }
    if (replacements.size() >= 64)
      throw Error("limit", "at most 64 generalized sites");
    replacements.emplace_back(
        Object{{"path", first.path}, {"body", Array{"arg", column->second}}});
  }
};

struct Proposal {
  Store &store;
  const SessionOptions &options;
  Engine base;
  const Snapshot &view;
  std::optional<packages::Installation> installed;
  Array additions, rewrites;
  NodeID entry;
  Object report{{"status", "unresolved"}, {"changes", Array{}}, {"review_required", true}};

  Proposal(Store &store, const SessionOptions &options, const Snapshot &view)
      : store(store), options(options), base(store, view, options.cache), view(view),
        installed(packages::installed(view)) {
    registerVerification(base, options.target, options.runner, options.solver);
    report["snapshot"] = view.digest().hex();
  }

  Function load(NodeID subject) {
    if (installed && installed->owners.contains(subject))
      throw Error("package", "inference requires a local subject", subject.str());
    (void)library::checkResolutions(base, options.policy, subject);
    auto fn = Function::deserialize(base.run("type_check", subject).bytes);
    scalarDomain(fn.sig);
    if (!fn.callees.empty() || fn.taskGroup)
      throw Error("unsupported", "inference requires call-free implementations",
                  subject.str());
    return fn;
  }

  void create(const Node &node) {
    if (auto *old = view.find(node.id)) {
      if (old->revision != node.revision)
        throw Error("conflict", "inferred identity already bound", node.id.str());
    } else
      additions.emplace_back(stdlib::creation(node));
  }

  void generalize(const Value &request) {
    auto &subjects = request.at("subjects").array();
    if (subjects.size() < 2 || subjects.size() > 8)
      throw Error("range", "expected 2..8 subjects");
    std::set<NodeID> unique;
    for (auto &ref : subjects)
      if (!unique.insert(NodeID::parse(ref.string())).second)
        throw Error("field", "duplicate generalization subject");
    std::vector<NodeID> ids(unique.begin(), unique.end());
    std::vector<Expression> trees;
    std::optional<Signature> signature;
    for (auto subject : ids) {
      auto fn = load(subject);
      if (signature && *signature != fn.sig)
        throw Error("pattern", "signature mismatch", subject.str());
      signature = fn.sig;
      trees.push_back(detail::split(view.at(subject).payload.at("body"), {}, ""));
    }
    Family family(*signature, ids.size());
    std::vector<const Expression *> sites;
    for (auto &tree : trees)
      sites.push_back(&tree);
    family.match(sites);
    if (family.columns.empty())
      throw Error("pattern", "no varying literal columns");
    auto &first = view.at(ids.front());
    auto body = first.payload.at("body");
    patchBody(body, family.replacements, first);
    entry =
        NodeID::named("generalization/1/" + encode(Array{family.sig.description(), body}));
    create(makeFunction(entry, family.sig, body));
    Object bindings;
    for (size_t i = 0; i < ids.size(); ++i) {
      auto subject = ids[i];
      auto &values = family.bindings[i];
      Array call{"call", entry.str()};
      for (size_t arg = 0; arg < signature->parameters.size(); ++arg)
        call.emplace_back(Array{"arg", arg});
      call.insert(call.end(), values.begin(), values.end());
      auto &original = view.at(subject);
      rewrites.emplace_back(
          Object{{"op", "graph.mutate"},
                 {"args", Object{{"id", subject.str()},
                                 {"body", call},
                                 {"if_revision", original.revision.hex()}}}});
      bool tested = false;
      for (auto obligation : obligationsFor(view, subject)) {
        auto &node = view.at(obligation);
        auto &test = node.payload;
        if (node.kind != NodeKind::Test || !test.find("expected") || !test.find("args") ||
            id(test, "subject") != subject)
          continue;
        auto arguments = test.at("args").array();
        arguments.insert(arguments.end(), values.begin(), values.end());
        auto sample = NodeID::named("generalized/test/1/" + entry.str() + "/" +
                                    node.revision.hex() + encode(values));
        create(makeTest(sample, entry, std::move(arguments), test.at("expected")));
        bindings.emplace(subject.str(), Object{{"args", values},
                                               {"original", original.revision.hex()},
                                               {"fixture", node.id.str()},
                                               {"test", sample.str()}});
        tested = true;
        break;
      }
      if (!tested)
        throw Error("missing_test", "each abstraction source needs an example",
                    subject.str());
    }
    report["bindings"] = std::move(bindings);
    report["parameters"] = family.columns.size();
    report["sites"] = family.replacements.size();
    // Check an actual call at the lifted binding even for extract-only mode.
    auto scratch = store.scratch(view);
    if (!additions.empty())
      stageProposal(scratch, additions);
    stageProposal(scratch, rewrites);
    auto changed = scratch.preview();
    EquivalenceChecker checker(store, view, changed, {options.solver, options.cache});
    Array proofs;
    for (auto subject : ids) {
      auto proof = checker.compare(subject, subject);
      proofs.emplace_back(proof.value());
      if (!proof.proven()) {
        report["equivalences"] = std::move(proofs);
        report["equivalence_stats"] = checker.statistics();
        throw Error("equivalence", "unproven concrete binding", subject.str());
      }
    }
    report["equivalences"] = std::move(proofs);
    report["equivalence_stats"] = checker.statistics();
    report["replace"] = flag(request, "replace");
    if (flag(request, "replace"))
      additions.insert(additions.end(), rewrites.begin(), rewrites.end());
  }

  void infer(const Value &request) {
    report["entry"] = entry.str();
    auto scratch = store.scratch(view);
    if (!additions.empty())
      stageProposal(scratch, additions);
    Engine probe(store, scratch.preview(), options.cache);
    registerVerification(probe, options.target, options.runner, options.solver);
    auto fn = Function::deserialize(probe.run("type_check", entry).bytes);
    if (auto *intent = request.find("intent"))
      (void)checkPostcondition(*intent, fn.sig);
    auto table = observe(fn);
    auto fits = models(fn.sig, table);
    report["observations"] = table.size();
    report["hypotheses"] = fits.size();
    size_t attempted = 0;
    for (auto &formula : fits) {
      if (++attempted > 8)
        break;
      Value post = Array{"eq", Array{"result"}, formula};
      Object relation{{"requires", true}, {"ensures", post}};
      if (auto *intent = request.find("intent"))
        relation.emplace("intent", *intent);
      auto check = probe.run("spec_adequacy", entry, relation);
      auto analysis = decode(check.bytes);
      auto &status = analysis.at("status");
      report["adequacy"] = Object{
          {"status", status},
          {"artifact", check.output.hex()},
          {"key", hash("verification", check.identity.hex() + check.inputs.hex()).hex()},
          {"reusable", check.reusable}};
      if (status != "determinate") {
        report["rejection"] = status;
        if (status == "violates_intent")
          report["intent_counterexample"] =
              analysis.at("checks").at("implies_intent").at("counterexample");
        continue;
      }
      auto contract = NodeID::named("inferred/specification/1/" + entry.str() + encode(post));
      auto spec = makeContract(contract, entry, true, post);
      auto changes = additions;
      if (auto *old = view.find(contract)) {
        if (old->revision != spec.revision)
          throw Error("conflict", "inferred contract identity already bound", contract.str());
      } else
        changes.emplace_back(stdlib::creation(spec));
      if (changes.empty()) {
        auto e = checkObligation(base, contract);
        if (e.status != Status::Proven)
          continue;
        report["status"] = "already_proven";
        report["evidence"] = Array{e.value()};
      } else {
        Search gate(store, base, options, entry, Object{});
        bool link = flag(request, "bind_contracts");
        auto verified =
            gate.propose(changes, link ? std::optional<NodeID>(contract) : std::nullopt);
        auto result = gate.response("unresolved");
        if (!verified) {
          report["rejection"] = result.contains("policy_rejection")
                                    ? result.at("policy_rejection")
                                    : result.at("last_rejection");
          report["witnesses"] = result.at("witnesses");
          continue;
        }
        report["status"] = "verified";
        auto count = result.at("changes").array().size() - changes.size();
        if (count) {
          report["bound_contracts"] = count;
          report["authority"] = "specification";
          report["authorized"] = options.access == Access::Specification;
        }
        report["changes"] = std::move(result.at("changes"));
        report["candidate"] = result.at("candidate");
        report["evidence"] = result.at("evidence");
      }
      report.erase("rejection");
      report.erase("intent_counterexample");
      report.erase("witnesses");
      report["contract"] = contract.str();
      report["ensures"] = post;
      break;
    }
    base.includeStatistics(probe);
    if (fits.empty())
      report["rejection"] = "no_matching_hypothesis";
  }
};
} // namespace

Value inference(Store &store, const Snapshot &snapshot, const SessionOptions &options,
                const Value &args, bool generalize) {
  const auto &request = args.find("request") ? args.at("request") : Value(Object{});
  for (auto &[key, value] : request.object())
    if (key != "intent" &&
        (!generalize || (key != "subjects" && key != "replace" && key != "bind_contracts")))
      throw Error("field", "unknown inference field: " + key);
  if (flag(request, "bind_contracts") && !flag(request, "replace"))
    throw Error("field", "bind_contracts requires replace");
  Proposal proposal(store, options, snapshot);
  try {
    if (generalize)
      proposal.generalize(request);
    else {
      proposal.entry = id(args);
      (void)proposal.load(proposal.entry);
    }
    proposal.infer(request);
  } catch (const Error &e) {
    if (e.code != "pattern" && e.code != "missing_test" && e.code != "equivalence" &&
        e.code != "unsupported" && e.code != "predicate" && !e.code.starts_with("predicate_"))
      throw;
    proposal.report["rejection"] = diagnostic(e);
  }
  proposal.report["stats"] = statistics(proposal.base, flag(args, "verbose"));
  return std::move(proposal.report);
}
} // namespace graphc::api
