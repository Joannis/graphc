#include "Library.h"
#include "../Library/Bounds.h"
#include "Composition.h"
#include "graphc/Packages/Native.h"
#include <algorithm>

namespace graphc::api::stdlib {
namespace {
Object reference(const Node &node) {
  return {{"id", node.id.str()}, {"revision", node.revision.hex()}};
}

Object resourceEvidence(Engine &inspect, Engine &engine, NodeID subject, const Value &request,
                        bool verbose) {
  auto *sizes = request.find("sizes");
  auto info = inspect.explain("library_bounds", subject, sizes ? *sizes : Value{});
  Object record{{"verifier", "library_bounds"},
                {"version", info.version},
                {"query", info.identity.hex()},
                {"basis", "static_analysis"},
                {"environment", hash("environment/1", encode(info.environment)).hex()},
                {"subject", subject.str()},
                {"status", "not_evaluated"}};
  if (sizes)
    record["sizes"] = *sizes;
  if (verbose)
    record["environment_details"] = info.environment;
  try {
    auto analysis = library::analyze(engine, subject, request);
    Array missing;
    for (auto &[key, bound] : analysis.resources)
      if (!bound.find("upper"))
        missing.emplace_back(key);
    record["status"] = analysis.pin.find("unresolved") ? "unknown"
                       : missing.empty()               ? "derived"
                                                       : "partial";
    if (!missing.empty())
      record["unknown"] = std::move(missing);
    record.insert(analysis.pin.object().begin(), analysis.pin.object().end());
    if (verbose)
      record["resources"] = std::move(analysis.resources);
  } catch (const Error &error) {
    if (error.code != "cache_miss")
      throw;
  }
  return record;
}

Object grantStatus(const SessionOptions &options, const Entry &entry) {
  Object permissions;
  const auto &external = entry.applicability->payload.at("external");
  bool native = !external.isNull() && packages::isNativeABI(external.at("abi"));
  for (auto &[name, abi] : entry.sig.capabilities) {
    bool granted = !native && options.grants.has_value();
    if (granted) {
      try {
        options.grants->require(name, abi);
      } catch (const Error &) {
        granted = false;
      }
    }
    permissions[name] = Object{{"granted", granted}, {"interface", abi.value()}};
  }
  return permissions;
}

std::string owner(const std::optional<packages::Installation> &installation, NodeID id) {
  if (installation) {
    auto it = installation->owners.find(id);
    if (it != installation->owners.end())
      return it->second;
  }
  return {};
}

// Use only current worker observations. Test samples have no role in
// satisfying mandatory resource limits.
Object observations(Store &store, const SessionOptions &options, const Snapshot &view,
                    const Entry &entry, const Value &request) {
  auto target = targetFor(options.target, request);
  if (!target || !entry.sig.effects.memory)
    return {};
  Engine inspect(store, view, CacheMode::Inspect);
  registerVerification(inspect, *target, options.runner, options.solver);
  std::map<std::string, std::vector<int64_t>> samples;
  Array keys;
  for (auto &ref : entry.evidence->payload.at("obligations").array()) {
    auto uuid = NodeID::parse(ref.string());
    if (view.at(uuid).kind != NodeKind::Test)
      continue;
    auto evidence = cachedEvidence(inspect, uuid);
    if (!evidence || evidence->status != Status::Passed)
      continue;
    if (auto *measurements = evidence->details.find("memory")) {
      keys.emplace_back(evidence->key.hex());
      for (auto &sample : measurements->array())
        for (auto metric : {"allocations", "peak_bytes"})
          samples[metric].push_back(sample.at(metric).integer());
    }
  }
  if (samples.empty())
    return {};
  Object fields{{"scope", "test_inputs"},
                {"evidence", std::move(keys)},
                {"target", target->triple},
                {"budget_bytes", options.runner.memoryBytes}};
  for (auto &[key, values] : samples) {
    if (values.empty())
      continue;
    std::ranges::sort(values);
    auto n = values.size();
    fields[key] = Object{{"basis", n == 1 ? "measured" : "empirical_distribution"},
                         {"count", n},
                         {"min", values.front()},
                         {"p50", values[(n - 1) / 2]},
                         {"p99", values[(99 * n - 1) / 100]},
                         {"max", values.back()}};
  }
  return fields;
}
} // namespace

Catalog::Catalog(Store &store, const SessionOptions &options, Snapshot snapshot,
                 Transaction *scratch, std::shared_ptr<const Index> *previous,
                 InvocationControl control)
    : store(store), options(options), engine(store, snapshot, options.cache, control),
      draft(scratch) {
  if (previous && *previous && snapshot.id() != 0 &&
      (*previous)->view.id() == snapshot.id() &&
      (*previous)->view.digest() == snapshot.digest()) {
    index = *previous;
  } else {
    index = std::make_shared<Index>(std::move(snapshot));
    if (previous && index->view.id() != 0)
      *previous = index;
  }
  registerVerification(engine, options.target, options.runner, options.solver);
}

Index::Index(Snapshot snapshot)
    : view(std::move(snapshot)), installation(packages::installed(view)) {
  library::validate(view);
  std::set<NodeID> direct, contracts;
  if (installation)
    for (const auto &[name, range] : installation->lock.root.dependencies)
      for (const auto &[key, exp] : installation->libraries.at(name).api.exports) {
        direct.insert(exp.target);
        for (auto &[claim, revision] : exp.contracts)
          contracts.insert(claim);
      }
  for (auto item : view.select({NodeKind::Operation})) {
    const auto &node = view.at(item);
    if (!library::is(node, library::Implementation))
      continue;
    auto index = entries.size();
    auto &e = entries.emplace_back(Entry::read(view, node));
    auto subject = e.subject;
    e.package = owner(installation, subject);
    e.direct = e.package.empty() || direct.contains(subject);
    if (e.direct) {
      for (auto edge : view.incoming(item)) {
        const auto &family = view.at(edge.target);
        if (library::is(family, library::Generic) &&
            (e.package.empty() || (owner(installation, family.id) == e.package &&
                                   contracts.contains(id(family.payload, "contract")))))
          families.emplace(family.id, index);
      }
      visible.push_back(index);
      if (e.sig.parameters.size() == 1)
        unary[encode(e.sig.parameters.front().value())].push_back(index);
    }
    byKey[e.key()].push_back(index);
    for (auto ref : {item, subject, e.capability->id, e.specification->id,
                     e.applicability->id, e.evidence->id})
      byID[ref].push_back(index);
    for (auto &ref : e.evidence->payload.at("obligations").array())
      byID[NodeID::parse(ref.string())].push_back(index);
  }
  for (auto &[key, refs] : byKey)
    std::ranges::sort(refs, [&](size_t a, size_t b) {
      return entries[a].implementation->id < entries[b].implementation->id;
    });
  for (auto item : view.select({NodeKind::Environment})) {
    const auto &node = view.at(item);
    if (!library::is(node, library::Evidence) ||
        !node.payload.at("obligations").array().empty())
      continue;
    auto subject = id(node.payload, "subject");
    retained[subject].push_back(&node);
  }
}

std::vector<size_t> Index::continuations(const Type &source) const {
  std::vector<size_t> result;
  auto append = [&](const Type &t) {
    if (auto it = unary.find(encode(t.value())); it != unary.end())
      result.insert(result.end(), it->second.begin(), it->second.end());
  };
  append(source);
  if (source.owner()) {
    append(source.readType());
    std::ranges::sort(result);
  }
  return result;
}

std::vector<const Entry *> Catalog::lookup(const Value &request) const {
  auto &byKey = index->byKey;
  auto &byID = index->byID;
  std::vector<const Entry *> result;
  auto append = [&](const auto &indices) {
    for (auto offset : indices) {
      auto &e = index->entries[offset];
      if (auto *family = request.find("generic");
          family && (!e.instance || e.instance->at("generic") != *family))
        continue;
      if (auto *key = request.find("capability");
          key && key->string() != e.key() && key->string() != e.capability->id.str())
        continue;
      result.push_back(&e);
    }
  };
  if (request.find("id")) {
    if (auto it = byID.find(id(request)); it != byID.end())
      append(it->second);
  } else if (auto *key = request.find("capability")) {
    if (auto it = byKey.find(key->string()); it != byKey.end())
      append(it->second);
    else if (key->string().size() == 36) {
      auto it = byID.find(NodeID::parse(key->string()));
      if (it != byID.end())
        append(it->second);
    }
  } else {
    for (const auto &[key, indices] : byKey)
      append(indices);
  }
  return result;
}

Engine &Catalog::onTarget(const Target &target) {
  if (target == options.target)
    return engine;
  auto &slot = cross[target.triple];
  if (!slot) {
    slot = std::make_unique<Engine>(store, engine.view(), options.cache, engine.invocation());
    registerVerification(*slot, target, options.runner, options.solver);
  }
  return *slot;
}

static Array evidenceRecords(Engine &inspect, Engine &engine, const Array &obligations,
                             const Value &request, bool verbose, bool host) {
  Array items;
  for (const auto &ref : obligations) {
    const auto &node = engine.view().at(NodeID::parse(ref.string()));
    if (request.find("id") && obligation(engine.view().at(id(request)).kind) &&
        id(request) != node.id)
      continue;
    if (auto *filter = request.find("obligation"); filter && *filter != ref)
      continue;
    bool empirical = node.kind == NodeKind::Test;
    auto query = empirical ? "run_test" : "verify_contract";
    bool canRun = !empirical || host;
    auto evidence = flag(request, "verify") && canRun
                        ? std::optional(checkObligation(engine, node.id))
                        : cachedEvidence(inspect, node.id);
    auto info = inspect.explain(query, node.id);
    Object row{{"obligation", ref},
               {"revision", node.revision.hex()},
               {"method", method(node)},
               {"verifier", query},
               {"version", info.version},
               {"query", info.identity.hex()},
               {"environment", hash("environment/1", encode(info.environment)).hex()},
               {"status", evidence ? name(evidence->status) : name(Status::NotEvaluated)}};
    if (evidence) {
      row["key"] = evidence->key.hex();
      row["artifact"] = evidence->output.hex();
      row["reusable"] = evidence->reusable;
      if (verbose)
        row["details"] = evidence->details;
      if (info.record && info.record->current() && info.record->worker)
        row["worker"] = info.record->worker->hex();
    }
    if (verbose) {
      row["statement"] = node.payload;
      row["environment_details"] = info.environment;
    }
    items.emplace_back(std::move(row));
  }
  return items;
}

Value Catalog::evidence(const Entry &e, const Value &request, bool verbose) {
  auto target = targetFor(options.target, request);
  if (!target)
    throw Error("target", "unsupported verification environment");
  Engine inspect(store, engine.view(), CacheMode::Inspect);
  registerVerification(inspect, *target, options.runner, options.solver);
  auto items = evidenceRecords(inspect, onTarget(*target),
                               e.evidence->payload.at("obligations").array(), request,
                               verbose, *target == options.target && target->isNative());
  Object result{
      {"id", e.implementation->id.str()},
      {"subject", e.subject.str()},
      {"revision", engine.view().at(e.subject).revision.hex()},
      {"applicability", reference(*e.applicability)},
      {"specification", reference(*e.specification)},
      {"provenance", e.package.empty()
                         ? Value("local")
                         : index->installation->lock.packages.at(e.package).value()},
      {"records", std::move(items)}};
  if (!request.find("obligation") && (request.find("id") || verbose))
    result["resource_evidence"] =
        resourceEvidence(inspect, flag(request, "verify") ? onTarget(*target) : inspect,
                         e.subject, request, verbose);
  return result;
}

Value Catalog::challenges(const Entry &e, const Value &request) {
  if (!draft)
    throw Error("view", "checking a proposed law requires a branch or draft");
  const auto &builtins = e.evidence->payload.at("challenges").array();
  Array proposed = builtins;
  Array changes;
  bool retain = flag(request, "retain");
  auto locals = index->retained.find(e.subject);
  if (request.find("ensures") || request.find("requires") || request.find("properties")) {
    auto post = postcondition(e.sig, request);
    if (!post)
      return Object{{"id", e.implementation->id.str()},
                    {"status", "unknown"},
                    {"reason", "unmodeled_property"}};
    proposed = {
        Object{{"requires", request.find("requires") ? request.at("requires") : Value(true)},
               {"ensures", *post}}};
  } else if (retain) {
    throw Error("field", "retention requires a proposed law");
  } else if (locals != index->retained.end()) {
    for (auto *local : locals->second) {
      auto &law = local->payload.at("challenges").array().front();
      if (request.find("id") && local->id == id(request)) {
        proposed = {law};
        break;
      }
      if (std::ranges::find(proposed, law) == proposed.end())
        proposed.push_back(law);
    }
  }
  // Reuse the registered proof context for functions with callees or a
  // loop invariant. The ordinary verifier checks each premise again and
  // never reports an abstract countermodel as a concrete refutation.
  std::vector<NodeID> premises;
  std::optional<Value> invariant;
  if (auto existing = e.contract(engine.view())) {
    auto &source = engine.view().at(*existing).payload;
    for (auto &ref : source.at("contract").at("assumptions").array())
      premises.push_back(NodeID::parse(ref.string()));
    if (auto *inv = source.find("invariant"))
      invariant = *inv;
  }
  Array items;
  for (const auto &law : proposed) {
    auto scratch = draft->fork();
    auto claimID = NodeID::named("library/challenge/" + e.subject.str() + "/" +
                                 hash("challenge/1", encode(law)).hex());
    auto claim = makeContract(claimID, e.subject, law.at("requires"), law.at("ensures"),
                              premises, Object{}, invariant);
    if (auto *prev = scratch.find(claimID); prev && prev->revision != claim.revision)
      throw Error("conflict", "challenge UUID already bound", claimID.str());
    scratch.putExact(claim);
    Engine probe(store, scratch.preview(), options.cache);
    registerVerification(probe, options.target, options.runner, options.solver);
    auto result = checkObligation(probe, claimID);
    auto item = result.value().object();
    item["statement"] = law;
    if (!premises.empty())
      item["premises"] = claim.payload.at("contract").at("assumptions");
    item["stats"] = statistics(probe);
    // Persist only the typed question. The normal contract query supplies
    // a current answer even if the body, premises or solver later change.
    auto note = library::retainedChallenge(e.subject, law);
    if (std::ranges::find(builtins, law) != builtins.end())
      item["record"] = reference(*e.evidence);
    else if (auto *existing = engine.view().find(note.id)) {
      if (existing->revision != note.revision)
        throw Error("conflict", "challenge record UUID already bound", note.id.str());
      item["record"] = reference(*existing);
    } else if (retain && result.status == Status::Disproven) {
      if (!e.direct)
        throw Error("package_private", "retention requires a direct export");
      if (locals != index->retained.end() &&
          locals->second.size() >= library::MaxRetainedChallenges)
        throw Error("limit", "too many retained challenges for one subject");
      changes.emplace_back(creation(note));
      item["proposed_record"] = reference(note);
    }
    items.emplace_back(std::move(item));
  }
  Array retained;
  Engine inspect(store, engine.view(), CacheMode::Inspect);
  registerVerification(inspect, options.target, options.runner, options.solver);
  for (auto &ref : e.evidence->payload.at("obligations").array()) {
    auto old = cachedEvidence(inspect, NodeID::parse(ref.string()));
    if (old && (old->status == Status::Failed || old->status == Status::Disproven))
      retained.emplace_back(old->value());
  }
  return Object{{"id", e.implementation->id.str()},
                {"subject", e.subject.str()},
                {"changes", std::move(changes)},
                {"requires", e.specification->payload.at("requires")},
                {"retained_failures", std::move(retained)},
                {"challenges", std::move(items)}};
}

Value Catalog::inspect(std::string_view op, const Value &args, const Value &request) {
  bool verbose = flag(args, "verbose");
  if (op == "compare_implementations")
    return compare(*this, request);
  Page page(args);
  Object header;
  if ((op == "estimate_resources" || op == "get_evidence") && request.find("id") &&
      !index->byID.contains(id(request))) {
    // Composed entries and local functions can be inspected without
    // publishing a capability or exposing private package bindings.
    auto subject = id(request);
    auto *node = engine.view().find(subject);
    if (node && node->kind == NodeKind::Function &&
        owner(index->installation, subject).empty()) {
      auto target = targetFor(options.target, request);
      if (!target)
        throw Error("target", "unsupported verification environment");
      auto input = request.object();
      auto *manifest =
          engine.view().find(NodeID::named("library/resolution/" + subject.str()));
      if (manifest && library::isResolution(*manifest))
        if (auto *limits = manifest->payload.at("request").find("sizes"))
          input.try_emplace("sizes", *limits);
      page.append([&]() -> Value {
        Object row{{"id", subject.str()},
                   {"subject", subject.str()},
                   {"revision", node->revision.hex()}};
        if (input.contains("sizes"))
          row["sizes"] = input.at("sizes");
        if (op == "get_evidence") {
          Engine inspect(store, engine.view(), CacheMode::Inspect);
          registerVerification(inspect, *target, options.runner, options.solver);
          Array obligations;
          auto *filter = request.find("obligation");
          for (auto ref : obligationsFor(engine.view(), subject)) {
            const auto &item = engine.view().at(ref);
            if (item.kind == NodeKind::Proof || (filter && *filter != ref.str()) ||
                item.payload.at("subject") != subject.str())
              continue;
            if (obligations.size() == 256)
              throw Error("limit", "select an obligation or page with graph.evidence");
            obligations.emplace_back(ref.str());
          }
          auto &checked = onTarget(*target);
          if (!filter)
            row["resource_evidence"] =
                resourceEvidence(inspect, flag(request, "verify") ? checked : inspect,
                                 subject, input, verbose);
          row["records"] = evidenceRecords(inspect, checked, obligations, request, verbose,
                                           *target == options.target && target->isNative());
        } else {
          auto analysis = library::analyze(engine, subject, input);
          auto failure = library::checkBounds(analysis.resources, input);
          // A local subject has no applicability record. Never silently
          // satisfy a request for a platform measurement or a formal law.
          for (auto &[key, value] : input) {
            if (key == "id" || key == "sizes" || key == "target")
              continue;
            if (key == "constraints") {
              for (auto &[name, bound] : value.object())
                if (!library::aggregateMetric(name) && failure.empty())
                  failure = {{"code", "resource_bound_unknown"},
                             {"detail", name},
                             {"status", "unknown"}};
            } else if (key == "evidence") {
              for (auto &name : value.array())
                if (!library::boundEvidence(name.string()) && failure.empty())
                  failure = {
                      {"code", "missing_evidence"}, {"detail", name}, {"status", "unknown"}};
            } else
              throw Error("field", "unsupported local resource requirement: " + key);
          }
          row["obligations"] = failure.empty() ? Array{} : Array{failure};
          row["resources"] = std::move(analysis.resources);
          row["resource_evidence"] = std::move(analysis.pin);
        }
        return row;
      });
      return std::move(page).finish();
    }
  }
  bool declarationsOnly =
      (op == "search" || op == "get_contract" || op == "get_evidence" ||
       op == "get_counterexamples") &&
      std::ranges::all_of(request.object(), [op](const auto &field) {
        auto &k = field.first;
        return k == "text" || k == "capability" || k == "id" ||
               (op == "get_evidence" &&
                (k == "target" || k == "verify" || k == "obligation" || k == "sizes")) ||
               (op == "get_counterexamples" &&
                (k == "ensures" || k == "requires" || k == "properties" || k == "retain"));
      });
  // A local challenge is a lookup handle for a question only. It cannot
  // stand in for an implementation or authorize a named resolution.
  auto criteria = request.object();
  if (op == "get_counterexamples" && request.find("id")) {
    auto *node = engine.view().find(id(request));
    if (node && library::is(*node, library::Evidence) &&
        node->payload.at("obligations").array().empty())
      criteria["id"] = node->payload.at("subject");
  }
  auto candidates = find(criteria, declarationsOnly);
  if (op == "get_counterexamples" && flag(request, "retain") &&
      (!request.find("id") || candidates.size() != 1))
    throw Error("field", "retention requires one explicit implementation id");
  bool filtering = op == "find" || op == "select_implementation";
  bool selection = op == "select_implementation" || op == "explain_selection";
  Array excluded;
  Object counts;
  const Match *best = nullptr;
  std::set<NodeID> seen;
  for (const auto &candidate : candidates) {
    auto &e = *candidate.entry;
    if (!candidate.typeMatches && !filtering && op != "check_compatibility" &&
        op != "explain_selection")
      continue;
    if (candidate.accepted()) {
      if (!best)
        best = &candidate;
    } else {
      auto &number = counts[candidate.status];
      number = number.isNull() ? 1 : number.integer() + 1;
      if (excluded.size() < 8)
        excluded.emplace_back(Object{{"id", e.implementation->id.str()},
                                     {"key", e.key()},
                                     {"status", candidate.status},
                                     {"reasons", candidate.reasons}});
      if (filtering)
        continue;
    }
    if (op == "search" &&
        (candidate.status == "incompatible" || !seen.insert(e.capability->id).second))
      continue;
    page.append([&]() -> Value {
      if (op == "search")
        return Object{{"id", e.capability->id.str()},
                      {"key", e.key()},
                      {"description", e.capability->payload.at("description")},
                      {"status", candidate.status},
                      {"version", e.capability->payload.at("version")},
                      {"score", candidate.score}};
      if (op == "get_contract")
        return Object{{"id", e.specification->id.str()},
                      {"revision", e.specification->revision.hex()},
                      {"subject", e.subject.str()},
                      {"contract", e.specification->payload}};
      if (op == "get_assumptions")
        return Object{{"id", e.implementation->id.str()},
                      {"requires", e.specification->payload.at("requires")},
                      {"applicability", e.applicability->payload},
                      {"permissions", grantStatus(options, e)},
                      {"operation_sites", candidate.sites},
                      {"machine", candidate.machine},
                      {"effects", candidate.effects},
                      {"obligations", candidate.reasons}};
      if (op == "get_evidence")
        return evidence(e, request, verbose);
      if (op == "get_counterexamples")
        return challenges(e, request);
      if (op == "estimate_resources")
        return Object{
            {"id", e.implementation->id.str()},
            {"resources", candidate.resources},
            {"resource_evidence", candidate.bounds},
            {"observations", observations(store, options, engine.view(), e, request)},
            {"estimates", e.applicability->payload.at("estimates")},
            {"obligations", candidate.reasons}};
      if (op == "describe") {
        auto row = e.summary();
        row["description"] = e.capability->payload.at("description");
        row["effects"] = candidate.effects;
        row["requires"] = e.specification->payload.at("requires");
        row["direct"] = e.direct;
        size_t challenges = e.evidence->payload.at("challenges").array().size();
        if (auto it = index->retained.find(e.subject); it != index->retained.end())
          challenges += it->second.size();
        row["challenges"] = challenges;
        row["status"] = candidate.status;
        if (verbose) {
          Array records;
          for (auto *node : {e.capability, e.specification, e.implementation, e.applicability,
                             e.evidence}) {
            auto record = reference(*node);
            record["payload"] = node->payload;
            records.emplace_back(std::move(record));
          }
          row["records"] = std::move(records);
        }
        return row;
      }
      return candidate.value(verbose || op == "explain_selection" ||
                             op == "get_implementations");
    });
  }
  if (filtering || selection || op == "check_compatibility") {
    header["rejected"] = std::move(counts);
    if (!best)
      header["obligations"] = Array{Object{
          {"code", candidates.empty() ? "no_candidates" : "no_compatible_implementation"}}};
    if (filtering)
      header["excluded"] = std::move(excluded);
    if (selection)
      header["selected"] = best ? Value(best->value(true)) : Value{};
  }
  return std::move(page).finish(std::move(header));
}

Value Catalog::dispatch(std::string_view op, const Value &args, const Value &request) {
  if (op == "compose" || op == "specialize")
    return compose(op, request);
  if (op == "find_missing_capabilities")
    return missing(request, args);
  return inspect(op, args, request);
}

Value Catalog::run(std::string_view op, const Value &args) {
  op.remove_prefix(std::string_view("stdlib.").size());
  auto one = [&](const Value &raw) -> Value {
    if (op == "compose" && (raw.find("goals") || raw.find("partition")))
      return hierarchy(*this, raw);
    if (op == "coverage")
      return coverage(raw, args);
    if (op == "plan")
      return plan(raw);
    Value request = normalize(raw, op);
    if (op == "propose")
      return propose(request);
    if (op == "get_generics")
      return generics(request, args);
    if (op == "generalize")
      return generalize(request);
    return specialize(op, args, request);
  };
  Object fields;
  for (auto &[key, value] : args.object())
    if (key != "verbose" && key != "offset" && key != "limit" && key != "branch" &&
        key != "tx" && key != "snapshot" && key != "requests" && key != "request")
      fields.emplace(key, value);
  Object result;
  if (auto *batch = args.find("requests")) {
    if (args.find("request") || !fields.empty() || batch->array().empty() ||
        batch->array().size() > 8)
      throw Error("field", "use requests for 1..8 independent semantic requests");
    Array replies;
    for (const auto &raw : batch->array())
      replies.emplace_back(one(raw));
    result["results"] = std::move(replies);
  } else {
    if (auto *raw = args.find("request"))
      for (auto &[k, v] : raw->object())
        if (!fields.emplace(k, v).second)
          throw Error("field", "duplicate request field: " + k);
    result = one(std::move(fields)).object();
  }
  result["snapshot"] = engine.view().digest().hex();
  result["stats"] = statistics(engine, flag(args, "verbose"));
  if (!cross.empty()) {
    Object reports;
    for (auto &[triple, worker] : cross)
      reports[triple] = statistics(*worker, flag(args, "verbose"));
    result["target_stats"] = std::move(reports);
  }
  return result;
}
} // namespace graphc::api::stdlib
