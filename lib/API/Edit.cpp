#include "../Semantics/Invariant.h"
#include "../Verification/Assertions.h"
#include "Internal.h"
#include "Merge.h"
#include "Refactor.h"
#include "References.h"
#include "graphc/API/JSON.h"
#include "graphc/Graph/Expressions.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Semantics/Flow.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Library.h"
#include <algorithm>
#include <array>

namespace graphc {
namespace {
using namespace api;

Value metadata(const Value &args, const Node *old) {
  Object data;
  if (auto *v = args.find("metadata"))
    data = v->object();
  else if (old)
    data = old->metadata.object();
  if (auto *v = args.find("name"))
    data["name"] = *v;
  if (auto it = data.find("name"); it != data.end() && it->second.string().size() > 256)
    throw Error("limit", "node name exceeds 256 bytes");
  if (encode(data).size() > 64 * 1024)
    throw Error("limit", "metadata exceeds 64 KiB");
  return data;
}

Node buildNode(NodeID uuid, NodeKind kind, Value payload, Value meta, const Value &args,
               const Node *old) {
  const auto *edges = args.find("dependencies");
  if (library::reserved(payload)) {
    auto node = library::record(uuid, payload, std::move(meta));
    if (edges || kind != node.kind)
      throw Error("library", "semantic records require their declared kind and derived edges",
                  uuid.str());
    return node;
  }
  if (kind == NodeKind::Type && TypeDefinition::reserved(payload)) {
    if (edges)
      throw Error("field", "layout edges are derived from descriptors", uuid.str());
    try {
      return typeNode(uuid, std::move(payload), std::move(meta));
    } catch (const Error &error) {
      throw error.atNode(uuid.str());
    }
  }
  if (kind == NodeKind::Constant && Constant::reserved(payload)) {
    if (edges)
      throw Error("field", "constant edges are derived from descriptors", uuid.str());
    try {
      return constantNode(uuid, std::move(payload), std::move(meta));
    } catch (const Error &error) {
      throw error.atNode(uuid.str());
    }
  }
  if (kind == NodeKind::Module && Module::reserved(payload)) {
    if (edges)
      throw Error("field", "export edges are derived from bindings", uuid.str());
    try {
      auto module = Module::parse(payload);
      return Node(uuid, kind, std::move(payload), module.dependencies(), std::move(meta));
    } catch (const Error &error) {
      throw error.atNode(uuid.str());
    }
  }
  if (edges && (kind == NodeKind::Function || obligation(kind)))
    throw Error("field", "executable and verification edges are derived from payloads",
                uuid.str());
  switch (kind) {
  case NodeKind::Function:
    return functionNode(uuid, std::move(payload), std::move(meta));
  case NodeKind::Test:
    return testNode(uuid, std::move(payload), std::move(meta));
  case NodeKind::Contract:
    return contractNode(uuid, std::move(payload), std::move(meta));
  case NodeKind::Proof: {
    if (payload.object().size() != 1)
      throw Error("proof", "expected a contract reference", uuid.str());
    NodeID contractId;
    try {
      contractId = id(payload, "contract");
    } catch (const Error &e) {
      if (e.code == "identity")
        throw Error("identity", "payload.contract: expected a contract UUID or $name",
                    uuid.str());
      throw;
    }
    return makeProof(uuid, std::move(contractId), std::move(meta));
  }
  default:
    break;
  }
  std::vector<Dependency> dependencies;
  if (edges) {
    for (const auto &edge : edges->array()) {
      if (edge.object().size() != 2)
        throw Error("edge", "expected target and kind", uuid.str());
      dependencies.push_back({id(edge, "target"), dependencyKind(edge.at("kind").string())});
    }
  } else if (old) {
    dependencies = old->dependencies;
  }
  return Node(uuid, kind, std::move(payload), std::move(dependencies), std::move(meta));
}

NodeID applyOne(Transaction &tx, std::string_view op, const Value &args) {
  bool create = op == "graph.create" || op == "graph.add_test";
  auto uuid = args.find("id") ? id(args) : NodeID::random();
  if (uuid == packages::lockID())
    throw Error("protected", "the installation record is managed by package transactions");
  const auto *old = tx.find(uuid);
  if (create && old)
    throw Error("exists", "node already exists", uuid.str());
  if (!create && !old)
    throw Error("missing_node", "unknown node", uuid.str());
  if (auto *rev = args.find("if_revision");
      rev && (!old || old->revision != Digest::parse(rev->string())))
    throw Error("conflict", "node revision changed", uuid.str());
  if (op == "graph.remove") {
    tx.erase(uuid);
    return uuid;
  }
  auto meta = metadata(args, old);
  if (op == "graph.add_test") {
    Object payload{{"subject", id(args, "subject").str()}};
    for (auto key : {"suite", "args", "expected", "seed", "cases", "predicate", "input",
                     "expected_output", "replay"})
      if (auto *value = args.find(key))
        payload.emplace(key, *value);
    tx.put(testNode(uuid, std::move(payload), std::move(meta)));
    return uuid;
  }
  auto kind = create ? nodeKind(args.at("kind").string()) : old->kind;
  Value payload = args.find("payload") ? args.at("payload") : old->payload;
  std::vector<std::string> paths;
  if (auto *edits = args.find("edits")) {
    if (kind != NodeKind::Function || args.find("body") || args.find("payload") ||
        !args.find("if_revision"))
      throw Error("field",
                  "edits require a function and if_revision, excluding body and payload",
                  uuid.str());
    (void)payload.at("body");
    paths = api::patchBody(std::get<Object>(payload.data).at("body"), edits->array(), *old);
  }
  if (auto *body = args.find("body")) {
    if (args.find("payload") || kind != NodeKind::Function)
      throw Error("field", "body is exclusive to a function edit without payload",
                  uuid.str());
    std::get<Object>(payload.data)["body"] = *body;
  }
  auto node = buildNode(uuid, kind, std::move(payload), std::move(meta), args, old);
  if (old && kind == NodeKind::Function)
    tx.putExact(trackExpressions(*old, node, paths));
  else
    tx.putExact(node);
  return uuid;
}

// Pin semantic state, the ordered operations and metadata on the bindings
// they touch. Review is an optimistic consistency check, never authority.
Digest reviewDigest(const Transaction &tx, const Snapshot &after,
                    const std::set<NodeID> &changed, Array operations) {
  auto before = tx.preview();
  auto notes = [](const Node *node) -> Value {
    return node ? Value(hash("edit-metadata", encode(node->bindingData())).hex()) : Value{};
  };
  Array metadata;
  for (auto id : changed)
    metadata.emplace_back(Array{id.str(), notes(before.find(id)), notes(after.find(id))});
  return hash("edit-review", encode(Array{1, tx.branchName(), tx.base().id(),
                                          before.digest().hex(), after.digest().hex(),
                                          std::move(operations), std::move(metadata)}));
}

void validateStaged(Store &store, const SessionOptions &options, const Snapshot &before,
                    Engine &engine, const std::set<NodeID> &changed,
                    bool implementationOnly = false) {
  const auto &candidate = engine.view();
  if (before.revisionOf(packages::lockID()) != candidate.revisionOf(packages::lockID()))
    throw Error("protected", "use a package transaction to change the dependency lock");
  (void)packages::installed(candidate);
  detail::authorizeEdit(before, candidate,
                        implementationOnly ? Access::Implementation : options.access,
                        options.cache == CacheMode::Persistent ? &store : nullptr);
  library::validate(candidate);
  registerSemantics(engine);
  for (auto uuid : changed) {
    auto *node = candidate.find(uuid);
    if (!node)
      continue;
    try {
      if (TypeDefinition::accepts(*node))
        engine.run("type_layout", uuid);
      if (Constant::accepts(*node))
        engine.run("constant_value", uuid);
      if (node->kind == NodeKind::Function)
        engine.run("type_check", uuid);
      if (node->kind == NodeKind::Test || node->kind == NodeKind::Contract) {
        const auto &subject = candidate.at(id(node->payload, "subject"));
        if (subject.kind != NodeKind::Function)
          throw Error("type", "obligation requires a function subject");
        auto sig = readSignature(candidate, subject.id);
        if (node->kind == NodeKind::Test) {
          checkTest(uuid, node->payload, sig);
          for (auto key : {"input", "expected_output"}) {
            const auto *value = node->payload.find(key);
            if (!value)
              continue;
            auto ref = FixtureRef::parse(*value);
            if (ref && *ref != FixtureRef::fromRoot(candidate.at(ref->id)))
              throw Error("fixture_digest", "fixture digest does not match the test pin",
                          ref->id.str());
          }
        } else {
          const auto &contract = node->payload.at("contract");
          checkPredicate(contract.at("requires"), sig, false, "contract.requires");
          checkPostcondition(contract.at("ensures"), sig);
          if (auto *invariant = node->payload.find("invariant")) {
            auto checked = engine.run("type_check", subject.id);
            detail::checkInvariant(*invariant, Function::deserialize(checked.bytes));
          }
        }
      }
      if (node->kind == NodeKind::Proof &&
          candidate.at(id(node->payload, "contract")).kind != NodeKind::Contract)
        throw Error("proof", "proof requires a contract");
    } catch (const Error &e) {
      throw e.atNode(uuid.str());
    }
  }
  (void)publicExports(engine);
}
} // namespace

void api::stageProposal(Transaction &tx, const Array &changes) {
  if (!tx.branchName().empty() || changes.empty() || changes.size() > 256)
    throw Error("proposal", "expected a bounded detached proposal");
  for (const auto &step : changes) {
    auto &op = step.at("op").string();
    auto fields = step.at("args").object();
    if (step.object().size() != 2 || (op != "graph.create" && op != "graph.mutate") ||
        !fields.contains("id") || !fields.emplace("tx", "").second)
      throw Error("proposal", "expected a concrete creation or mutation");
    Value args = std::move(fields);
    api::validate(op, args);
    applyOne(tx, op, args);
  }
}

std::vector<NodeID> api::stageSources(Transaction &source, const Value &batch) {
  if (!source.branchName().empty())
    throw Error("package_transaction", "expected a detached source graph");
  auto refs = api::bindReferences(batch);
  if (refs != batch.at("refs").object())
    throw Error("reference", "workspace sources must pin all declared aliases");
  std::vector<NodeID> nodes;
  for (const auto &change : batch.at("changes").array()) {
    const auto &action = change.at("op").string();
    if (change.object().size() != 2 ||
        (action != "graph.create" && action != "graph.add_test"))
      throw Error("operation", "package sources accept only graph.create and graph.add_test");
    auto fields = change.at("args").object();
    if (!fields.contains("id") || !fields.emplace("tx", "").second)
      throw Error("field", "expected a stable source id and no transaction");
    Value values = std::move(fields);
    api::validate(action, values);
    api::resolveReferences(refs, source, action, values);
    nodes.push_back(applyOne(source, action, values));
  }
  auto inferred = inferDeclarations(source.preview(), {nodes.begin(), nodes.end()});
  for (const auto &node : inferred)
    source.putExact(node);
  return nodes;
}

Value Session::stageEdit(std::unique_ptr<Transaction> &current,
                         std::unique_ptr<Transaction> next, Value result,
                         const InvocationControl &control, bool verified) {
  if (options.proofGatedEdits) {
    control.check();
    if (!verified) {
      auto before = current->preview().digest();
      Engine engine(store, next->preview(), options.cache);
      auto candidate = engine.view().digest();
      Value failure;
      size_t checked = 0;
      if (before != candidate) {
        registerVerification(engine, options.target, options.runner, options.solver);
        // The ordinary proof queries validate all recorded reads, including
        // transitive and dynamic ones. An edit list alone cannot select them.
        for (auto id : engine.view().select({NodeKind::Contract, NodeKind::Proof})) {
          control.check();
          ++checked;
          try {
            auto evidence = checkObligation(engine, id);
            if (evidence.status == Status::Proven)
              continue;
            failure = evidence.value();
          } catch (const Error &error) {
            failure = Object{{"obligation", id.str()},
                             {"diagnostic", diagnostic(error.atNode(id.str()))}};
          }
          break;
        }
      }
      Object gate{{"checked", checked}, {"stats", statistics(engine)}};
      if (!failure.isNull()) {
        control.check();
        gate["failure"] = std::move(failure);
        return Object{{"ok", false},
                      {"staged", false},
                      {"snapshot", before.hex()},
                      {"candidate", candidate.hex()},
                      {"proof_gate", std::move(gate)}};
      }
      std::get<Object>(result.data)["proof_gate"] = std::move(gate);
      if (json(result).size() > 1024 * 1024)
        throw Error("limit", "staging response exceeds 1 MiB, use a smaller batch");
    }
  }
  next->checkClaims();
  if (options.proofGatedEdits)
    control.check();
  current = std::move(next);
  return result;
}

Value Session::stageReview(const Value &args, const InvocationControl &control) {
  auto &token = args.at("tx").string();
  auto pin = Digest::parse(args.at("review").string());
  if (!lastReview || lastReview->digest != pin ||
      (!lastReview->sourceTransaction.empty() && lastReview->sourceTransaction != token))
    throw Error("review", "no matching preview for this session and transaction");
  // Replay the operations against the current draft on a new fork. Never
  // substitute the preview snapshot or use the digest as authorization.
  auto request = lastReview->arguments;
  request["tx"] = token;
  request["if_review"] = pin.hex();
  if (lastReview->operation == "graph.batch" || lastReview->operation == "graph.refactor")
    request["summary_only"] = true;
  auto result =
      call(lastReview->operation, std::move(request), control.cancel, control.deadline);
  if (auto *ok = result.find("ok"); ok && !ok->boolean())
    return result;
  lastReview.reset();
  auto &fields = std::get<Object>(result.data);
  fields.erase("refs"); // Already returned with the preview.
  fields["staged"] = true;
  return result;
}

Value Session::edit(std::string_view op, const Value &args, const InvocationControl &control,
                    const PreparedPreview *prepared) {
  const bool previewBatch = op == "graph.preview";
  const bool summaryOnly = api::flag(args, "summary_only");
  const auto *expected = args.find("if_review");
  std::unique_ptr<Transaction> transient;
  if (previewBatch && !args.find("tx"))
    transient = std::make_unique<Transaction>(store.begin(api::text(args, "branch", "main")));
  auto &current = transient ? transient : draft(args);
  if (auto *base = args.find("if_base"); base && base->integer() != current->base().id())
    throw Error("conflict", "branch base changed");
  auto next = std::make_unique<Transaction>(current->fork());
  std::set<NodeID> changed;
  Array results, operations, generated, replay;
  Object refs;
  auto apply = [&](std::string_view action, const Value &values) {
    if (!options.tools.all() && !options.tools.includes(action))
      throw Error("operation", "change unavailable in this session");
    auto uuid = applyOne(*next, action, values);
    changed.insert(uuid);
    if (previewBatch || summaryOnly)
      return uuid;
    if (auto *node = next->find(uuid))
      results.push_back(api::summary(*node));
    else
      results.emplace_back(Object{{"id", uuid.str()}, {"removed", true}});
    return uuid;
  };
  std::optional<api::Extraction> extraction;
  if (op == "graph.fixture") {
    const auto &input = requireInput(args.at("input_digest"));
    auto uuid = args.find("id") ? api::id(args) : NodeID::random();
    auto nodes = makeFixture(uuid, input.snapshot, metadata(args, nullptr));
    for (auto &node : nodes) {
      if (next->find(node.id))
        throw Error("exists", "fixture or chunk UUID already exists", node.id.str());
      next->put(node);
      changed.insert(node.id);
    }
    auto result = api::summary(nodes.front()).object();
    result["reference"] = FixtureRef::fromRoot(nodes.front()).value();
    result["bytes"] = input.snapshot.bytes().size();
    result["chunks"] = nodes.size() - 1;
    results.emplace_back(std::move(result));
  } else if (op == "graph.extract") {
    Engine engine(store, current->preview(), options.cache);
    registerSemantics(engine);
    extraction = api::planExtraction(engine, args);
    apply("graph.create", std::move(extraction->create));
    apply("graph.mutate", Object{{"id", args.at("id")},
                                 {"if_revision", args.at("if_revision")},
                                 {"edits", std::move(extraction->edits)}});
  } else if (op == "graph.batch" || previewBatch) {
    const auto &changes = args.at("changes").array();
    if (changes.empty() || changes.size() > 256)
      throw Error("limit", "expected 1..256 batch changes");
    refs = api::bindReferences(args);
    for (size_t index = 0; index < changes.size(); ++index) {
      const auto &change = changes[index];
      const auto &action = change.at("op").string();
      if (change.object().size() != 2 ||
          std::ranges::find(api::BatchActions, action) == api::BatchActions.end())
        throw Error("operation", "invalid batch change");
      auto fields = change.at("args").object();
      // Nested operations are checked against the ordinary schema. They
      // always use this fork, including branch previews without a handle.
      if (!fields.emplace("tx", "").second)
        throw Error("field", "nested transaction handle");
      Value values = std::move(fields);
      api::validate(action, values);
      api::resolveReferences(refs, *next, action, values);
      auto uuid = apply(action, values);
      if ((previewBatch || summaryOnly || expected) && !values.find("id")) {
        if (expected)
          throw Error("review", "supply the generated IDs from graph.preview");
        generated.emplace_back(Object{{"index", index}, {"id", uuid.str()}});
        std::get<Object>(values.data).emplace("id", uuid.str());
      }
      if (previewBatch || expected) {
        std::get<Object>(values.data).erase("tx");
        operations.emplace_back(hash("edit-operation", encode(Array{action, values})).hex());
        if (previewBatch)
          replay.emplace_back(Object{{"op", action}, {"args", std::move(values)}});
      }
    }
  } else {
    apply(op, args);
  }
  auto snapshot = next->preview();
  auto inferred = inferDeclarations(snapshot, changed);
  if (!inferred.empty()) {
    for (auto &node : inferred) {
      next->putExact(node);
      for (auto &row : results)
        if (row.at("id") == node.id.str())
          row = api::summary(node);
    }
    snapshot = next->preview();
  }
  if (!previewBatch)
    next->checkClaims();
  Value stats;
  {
    Engine staging(store, snapshot, options.cache, prepared ? control : InvocationControl{});
    validateStaged(store, options, current->preview(), staging, changed, prepared != nullptr);
    stats = statistics(staging);
  }
  if (previewBatch || expected) {
    auto review = reviewDigest(*current, snapshot, changed, std::move(operations));
    // Pin the complete name map, including aliases for existing UUIDs.
    // Alias-free requests keep their original review identity.
    if (!refs.empty())
      review = hash("edit-review", encode(Array{2, review.hex(), refs}));
    if (expected && review != Digest::parse(expected->string()))
      throw Error("conflict", "reviewed batch or source view changed");
    if (previewBatch) {
      auto source = current->preview();
      auto report =
          api::diff(store, options, source, snapshot, args, DiffDetail::Impact).object();
      report.erase("commit");
      report["branch"] = current->branchName();
      report["base"] = current->base().id();
      report["before"] = source.digest().hex();
      report["review"] = review.hex();
      report["staged"] = false;
      if (!refs.empty())
        report["refs"] = refs;
      if (!generated.empty())
        report["generated"] = std::move(generated);
      report["staging_stats"] = std::move(stats);
      if (!inferred.empty()) {
        Object declarations;
        for (auto &node : inferred) {
          Object declaration{{"effects", node.payload.at("effects")}};
          if (auto *caps = node.payload.find("capabilities"))
            declaration["capabilities"] = *caps;
          declarations[node.id.str()] = std::move(declaration);
        }
        report["inferred"] = std::move(declarations);
      }
      options.policy.identify(report);
      Value details;
      if (prepared) {
        if (prepared->repair) {
          if (prepared->repair->at("candidate") != report.at("snapshot"))
            throw Error("conflict", "preview differs from the verified repair");
          report["verification"] =
              Object{{"ok", true}, {"stats", prepared->repair->at("stats")}};
        } else {
          Engine engine(store, snapshot, options.cache, control);
          registerVerification(engine, options.target, options.runner, options.solver);
          auto checked = verify(engine, options.policy, options.jobs);
          auto evidence = checked.value(engine, checked.ok()).object();
          api::boundReport(evidence, args);
          report["verification"] = std::move(evidence);
          control.check();
          if (!checked.ok()) {
            report.erase("review");
            return report;
          }
        }
        details = Object{{"preview", report}, {"changes", replay}};
        if (prepared->repair)
          std::get<Object>(details.data).emplace("repair", *prepared->repair);
        control.check();
      }
      Object request;
      request["changes"] = std::move(replay);
      request["refs"] = std::move(refs);
      lastReview.emplace(ReviewedEdit{review, text(args, "tx"), "graph.batch",
                                      std::move(request), std::move(details)});
      return report;
    }
  }
  if (extraction) {
    auto info = std::move(extraction->info);
    bool preview = api::flag(args, "preview");
    info.emplace("staged", !preview);
    info.emplace("helper", std::move(results.at(0)));
    info.emplace("caller", std::move(results.at(1)));
    info.emplace("snapshot", snapshot.digest().hex());
    info.emplace("staging_stats", std::move(stats));
    if (preview)
      return info;
    return stageEdit(current, std::move(next), std::move(info), control);
  }
  if (op == "graph.batch") {
    Object result{{"snapshot", snapshot.digest().hex()}, {"staging_stats", std::move(stats)}};
    if (summaryOnly) {
      result["change_count"] = args.at("changes").array().size();
      if (!generated.empty())
        result["generated"] = std::move(generated);
    } else {
      result["changes"] = std::move(results);
    }
    if (!refs.empty())
      result["refs"] = std::move(refs);
    return stageEdit(current, std::move(next), std::move(result), control);
  }
  return stageEdit(current, std::move(next), std::move(results.front()), control);
}

Value Session::refactor(const Value &args, const InvocationControl &control) {
  const bool preview = !args.find("preview") || flag(args, "preview");
  const bool check = !args.find("verify") || flag(args, "verify");
  const auto &steps = args.at("steps").array();
  if (steps.empty() || steps.size() > 32)
    throw Error("limit", "expected 1..32 refactoring steps");
  if (!preview && !args.find("tx"))
    throw Error("transaction", "staging a refactoring requires a transaction");
  std::unique_ptr<Transaction> transient;
  if (!args.find("tx"))
    transient = std::make_unique<Transaction>(store.begin(text(args, "branch", "main")));
  auto &current = transient ? transient : draft(args);
  if (auto *base = args.find("if_base"); base && base->integer() != current->base().id())
    throw Error("conflict", "branch base changed");
  auto before = current->preview();
  auto next = std::make_unique<Transaction>(current->fork());
  api::structural::Plan plan{*next, options};
  Array results;
  for (const auto &step : steps) {
    Engine engine(store, next->preview(), options.cache);
    registerSemantics(engine);
    results.emplace_back(plan.run(engine, step));
  }
  auto snapshot = next->preview();
  Engine staging(store, snapshot, options.cache);
  validateStaged(store, options, before, staging, plan.touched);
  Object replay{{"steps", steps}, {"verify", check}};
  if (auto *gate = args.find("equivalence"))
    replay["equivalence"] = *gate;
  auto identity = hash("refactor-plan", encode(Array{1, replay}));
  auto review = reviewDigest(*current, snapshot, plan.touched, Array{identity.hex()});
  if (auto *expected = args.find("if_review");
      expected && review != Digest::parse(expected->string()))
    throw Error("conflict", "reviewed refactoring or source view changed");

  // Capture the cache and invalidation state before verification can produce
  // evidence or artifacts for the candidate.
  Object result;
  if (!flag(args, "summary_only")) {
    result = api::diff(store, options, before, snapshot, args, DiffDetail::Refactor).object();
    result.erase("commit");
  } else
    result["change_count"] = snapshot.changesFrom(before).size();
  result["steps"] = std::move(results);
  result["branch"] = current->branchName();
  result["base"] = current->base().id();
  result["before"] = before.digest().hex();
  result["snapshot"] = snapshot.digest().hex();
  result["staging_stats"] = statistics(staging);
  options.policy.identify(result);
  bool ok = true;
  if (auto *gate = args.find("equivalence"); gate && *gate != Value(false)) {
    auto proof = api::checkRefactoring(store, options, before, snapshot, plan.touched, args);
    ok = proof.at("ok").boolean();
    result["equivalence"] = std::move(proof);
  }
  if (ok && check) {
    Engine engine(store, snapshot, options.cache);
    registerVerification(engine, options.target, options.runner, options.solver);
    auto report = verify(engine, options.policy, options.jobs);
    ok = report.ok();
    auto verification = report.value(engine).object();
    api::boundReport(verification, args);
    result["verification"] = std::move(verification);
  }
  result["ok"] = ok;
  result["verified"] = check && ok;
  result["staged"] = ok && !preview;
  if (ok)
    result["review"] = review.hex();
  // Do not change the draft or consume a review if the transport must
  // replace the response with a size diagnostic.
  Value response(std::move(result));
  if (json(response).size() > 1024 * 1024)
    throw Error("limit",
                "refactoring response exceeds 1 MiB, use summary_only or a smaller page");
  if (ok && preview) {
    replay["preview"] = false;
    lastReview.emplace(
        ReviewedEdit{review, text(args, "tx"), "graph.refactor", std::move(replay)});
  }
  if (ok && !preview)
    return stageEdit(current, std::move(next), std::move(response), control, check);
  return response;
}

Value Session::merge(std::string_view op, const Value &args,
                     const InvocationControl &control) {
  auto &current = draft(args);
  const auto &sourceBranch = args.at("source").string();
  const bool reviewed = op != "graph.merge";
  const bool preview = op == "graph.merge_preview";
  const auto target = current->preview();
  if (reviewed) {
    current->checkReviewedMerge();
    if (sourceBranch == current->branchName())
      throw Error("conflict", "reviewed merge requires an independent source branch");
    if (args.at("if_base").integer() != current->base().id() ||
        store.headID(current->branchName()) != current->base().id() ||
        Digest::parse(args.at("if_target").string()) != target.digest())
      throw Error("conflict", "reviewed merge target advanced or changed");
  }
  auto selected = store.headID(sourceBranch);
  if (auto *expected = args.find("if_source"); expected && expected->integer() != selected)
    throw Error("conflict", "source branch advanced, review its current head");
  auto source = store.snapshot(selected);
  auto base = current->mergeBase(source.id());
  auto next = std::make_unique<Transaction>(current->fork());
  std::set<NodeID> changed;
  std::map<NodeID, std::set<NodeID>> moves;
  Array conflicts, details;
  size_t count = 0;
  if (reviewed)
    if (auto conflict = api::semanticMergeConflict(base, target, source))
      return Object{{"ok", false},
                    {"base", base.id()},
                    {"source_commit", selected},
                    {"conflicts", Array{conflict->at("id")}},
                    {"count", 1},
                    {"conflict_details", Array{std::move(*conflict)}}};
  for (auto uuid : source.changesFrom(base)) {
    auto *ancestor = base.find(uuid), *theirs = source.find(uuid), *ours = target.find(uuid);
    if (api::same(ancestor, theirs) || api::same(theirs, ours))
      continue;
    if (!api::same(ancestor, ours)) {
      if (ancestor && ours && theirs && ancestor->kind == NodeKind::Function &&
          ours->kind == NodeKind::Function && theirs->kind == NodeKind::Function) {
        std::set<NodeID> crossed;
        auto combined = api::mergeFunction(*ancestor, *ours, *theirs, details, crossed);
        if (combined) {
          if (!crossed.empty())
            moves.emplace(uuid, std::move(crossed));
          if (!api::same(&*combined, ours)) {
            next->putExact(*combined);
            changed.insert(uuid);
          }
          continue;
        }
      } else if (details.size() < 100) {
        const char *reason = !ancestor            ? "added_both"
                             : (!ours || !theirs) ? "delete_modify"
                                                  : "node";
        details.emplace_back(Object{{"id", uuid.str()}, {"reason", reason}});
      }
      if (++count <= 100)
        conflicts.emplace_back(uuid.str());
      continue;
    }
    changed.insert(uuid);
    if (theirs)
      next->putExact(*theirs);
    else
      next->erase(uuid);
  }
  auto rejected = [&]() -> Value {
    return Object{{"ok", false},
                  {"base", base.id()},
                  {"conflict_details", std::move(details)},
                  {"source_commit", selected},
                  {"conflicts", std::move(conflicts)},
                  {"count", count}};
  };
  if (!conflicts.empty())
    return rejected();
  // A move across add/sub/mul requires wrapping integer semantics in
  // every version. Separate layout edits can introduce a floating-point
  // guard for the first time in the assembled candidate.
  auto checkMoves = [&](Engine &engine) {
    for (auto it = moves.begin(); it != moves.end();) {
      auto failure = api::guardedMove(engine, it->first, it->second);
      if (!failure) {
        ++it;
        continue;
      }
      if (++count <= 100) {
        conflicts.emplace_back(it->first.str());
        details.emplace_back(std::move(*failure));
      }
      it = moves.erase(it);
    }
  };
  Object stats;
  {
    Engine staging(store, next->preview(), options.cache);
    validateStaged(store, options, target, staging, changed);
    checkMoves(staging);
    stats = statistics(staging).object();
  }
  for (const auto *view : std::array<const Snapshot *, 3>{&base, &target, &source}) {
    if (moves.empty())
      break;
    Engine engine(store, *view, options.cache);
    registerSemantics(engine);
    checkMoves(engine);
    auto counters = statistics(engine);
    for (const auto &[name, value] : counters.object()) {
      auto &total = stats.try_emplace(name, 0).first->second;
      total = total.unsignedInteger() + value.unsignedInteger();
    }
  }
  if (!conflicts.empty())
    return rejected();
  Object result{{"ok", true},
                {"base", base.id()},
                {"source_commit", selected},
                {"source", source.id()},
                {"staged", changed.size()},
                {"staging_stats", std::move(stats)}};
  if (reviewed) {
    const auto candidate = next->preview();
    Array inputs{"graphc.merge-review/1",
                 sourceBranch,
                 selected,
                 base.id(),
                 options.policy.value(),
                 static_cast<int64_t>(options.access),
                 options.target.identity()};
    Array priorParents;
    for (auto parent : current->pendingMergeParents())
      priorParents.emplace_back(parent);
    inputs.emplace_back(std::move(priorParents));
    Object priorSources;
    for (const auto &[branch, commit] : current->reviewedMergeSources())
      priorSources[branch] = commit;
    inputs.emplace_back(std::move(priorSources));
    auto draftChanges = target.changesFrom(current->base());
    if (draftChanges.size() > 256)
      throw Error("limit", "reviewed merge target exceeds 256 draft changes");
    for (auto uuid : draftChanges) {
      const auto *changedBinding = target.find(uuid);
      auto metadata =
          changedBinding
              ? Value(hash("edit-metadata", encode(changedBinding->bindingData())).hex())
              : Value{};
      inputs.emplace_back(Array{uuid.str(), std::move(metadata)});
    }
    const auto review = reviewDigest(*current, candidate, changed, std::move(inputs));
    result["format"] = "graphc.merge-review/1";
    result["review"] = review.hex();
    result["candidate"] = candidate.digest().hex();
    result["staged"] = 0;
    if (!preview && Digest::parse(args.at("if_review").string()) != review)
      throw Error("conflict", "reviewed merge or target draft changed");
    if (preview) {
      result["diff"] =
          api::diff(store, options, target, candidate, Object{}, DiffDetail::Impact);
      return result;
    }
    next->checkClaims();
    Engine engine(store, candidate, options.cache);
    registerVerification(engine, options.target, options.runner, options.solver);
    auto report = verify(engine, options.policy, options.jobs);
    auto verification = report.value(engine).object();
    api::boundReport(verification, Object{});
    result["verification"] = std::move(verification);
    if (!report.ok()) {
      result["ok"] = false;
      return result;
    }
    if (store.headID(sourceBranch) != source.id() ||
        store.headID(current->branchName()) != current->base().id())
      throw Error("conflict", "reviewed merge heads changed during verification");
    next->recordReviewedMerge(sourceBranch, source.id(), source.id() != base.id());
    result["staged"] = changed.size();
  } else if (source.id() != base.id()) {
    next->recordMerge(source.id());
  }
  return stageEdit(current, std::move(next), std::move(result), control, reviewed);
}

Value Session::publish(const Value &args) {
  auto &current = draft(args);
  current->checkReviewedMerge();
  current->checkClaims();
  auto snapshot = current->preview();
  detail::authorizeEdit(current->base(), snapshot, options.access,
                        options.cache == CacheMode::Persistent ? &store : nullptr);
  Engine engine(store, snapshot, options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report = verify(engine, options.policy, options.jobs);
  auto result = report.value(engine).object();
  if (!report.ok()) {
    api::boundReport(result, args);
    return result;
  }
  reportMutationTests(result, snapshot, &current->base(), options, args);
  auto committed = current->commit();
  closeDraft(args.at("tx").string());
  result["committed"] = committed.id();
  return result;
}
} // namespace graphc
