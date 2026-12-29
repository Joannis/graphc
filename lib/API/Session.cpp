#include "../Library/Templates.h"
#include "Analyses.h"
#include "Coordination.h"
#include "Internal.h"
#include "Library.h"
#include "Structural.h"
#include "graphc/API/JSON.h"
#include "graphc/API/Release.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Packages/Native.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/WebAssembly.h"
#include "graphc/Semantics/Tasks.h"
#include "graphc/Verification/Component.h"
#include "graphc/Verification/SMT.h"
#include <algorithm>
#include <llvm/Support/Base64.h>

namespace graphc {
namespace api {
namespace {
Target selectedTarget(const SessionOptions &options, const Value &args) {
  if (auto *triple = args.find("triple"))
    return Target::forTriple(triple->string(), options.target.optimization);
  return options.target;
}

// A proof about a concrete body can survive the invalidation of the
// resolution that authorized it. Check the latter independently on every
// request, including model helpers outside the source's ordinary call graph.
Object analysisResolutions(Engine &engine, const EvidencePolicy &policy,
                           std::string_view query, NodeID subject, const Value &request) {
  Object selected;
  bool translation = query == "validate_translation";
  bool model = query == "verify_crash_consistency" || query == "verify_distributed" ||
               query == "verify_transactions";
  if (!translation && !model && query != "verify_temporal" && query != "verify_behavior" &&
      query != "discover_invariants")
    return {};
  std::optional<std::string_view> backend;
  if (translation && !request.isNull() && request.find("stage")) {
    auto &stage = request.at("stage").string();
    if (stage == "wasm")
      backend = "wasm32-unknown-unknown";
    else if (!deviceTranslation(stage).empty())
      backend = stage == "webgpu" ? "webgpu" : deviceTranslation(stage);
  }
  auto check = [&](std::string role, NodeID root) {
    auto resolutions = library::checkResolutions(engine, policy, root, false, {}, backend);
    if (!resolutions.empty() || translation)
      selected.emplace(std::move(role), std::move(resolutions));
  };
  check("source", subject);
  if (!request.isNull()) {
    if (translation) {
      if (auto *replacement = request.find("candidate")) {
        auto other = NodeID::parse(replacement->string());
        if (other != subject)
          check("candidate", other);
      }
    } else if (model) {
      for (auto role : {"specification", "observe", "recover"})
        if (auto *ref = request.find(role))
          check(role, NodeID::parse(ref->string()));
    }
  }
  return selected;
}

Value compile(Engine &engine, const Target &target, const SessionOptions &options,
              const Value &args) {
  (void)packages::installed(engine.view());
  registerVerification(engine, target, options.runner, options.solver);
  std::optional<NodeID> root;
  auto emit = text(args, "emit", "object");
  bool tensors = args.find("id") && library::is(engine.view().at(id(args)), tensor::Format);
  if (tensors) {
    if ((emit != "webgpu" && emit != "wasm") || args.find("tx"))
      throw Error("emit",
                  "tensor bundles require a committed tensor id and emit wasm or webgpu");
    root = id(args);
  } else {
    if (args.find("shapes"))
      throw Error("field", "shapes require a tensor environment");
    if (args.find("id") || args.find("entry") || emit != "object")
      root = selectedFunction(engine, args);
  }
  std::optional<std::string_view> backend;
  bool webgpu = emit == "webgpu";
  if (webgpu)
    backend = "webgpu";
  else if (emit == "wasm")
    backend = "wasm32-unknown-unknown";
  else if (acceleratorFormat(emit))
    backend = emit;
  ObjectReview review;
  BrowserReview browserReview;
  bool browser = webgpu || emit == "wasm";
  std::optional<Digest> approvedKernel;
  if (tensors || (options.policy.requiresTranslation() &&
                  (browser || acceleratorFormat(emit) || emit == "object"))) {
    auto report = verify(engine, options.policy, options.jobs);
    if (!report.ok()) {
      auto failure = report.value(engine).object();
      boundReport(failure, Object{});
      failure["status"] = "rejected";
      return failure;
    }
    if (browser)
      browserReview = report.reviewedBrowser(webgpu);
    else if (acceleratorFormat(emit))
      approvedKernel = report.reviewedShader(emit, *root);
    else
      review = report.reviewedObjects();
  }
  auto selected = library::checkResolutions(engine, options.policy, root, false, {}, backend);
  bool verbose = flag(args, "verbose");
  auto describeUnit = [&](NodeID id, Object unit) {
    if (acceleratorFormat(emit)) {
      auto layout = acceleratorLayout(readSignature(engine.view(), id));
      if (vendorAccelerator(emit))
        layout["requires_cpu_check"] = true;
      unit["layout"] = std::move(layout);
    }
    if (auto schedule = taskSchedule(engine.view(), id); !schedule.isNull())
      unit["tasks"] = describeTasks(schedule);
    return unit;
  };
  if (emit == "wasm" || webgpu) {
    if (args.find("triple"))
      throw Error("target", "browser outputs cannot select a CPU triple");
    auto subject = root ? *root : selectedFunction(engine, args);
    auto module = tensors  ? linkBrowserTensor(engine, subject, args.find("shapes"), webgpu)
                  : webgpu ? linkWebGPU(engine, subject)
                           : linkWebAssembly(engine, subject);
    browserReview.check(module);
    auto links = tensors ? module.manifest.at("kernels").unsignedInteger() : 1;
    if (module.bytes.size() > 512 * 1024 || json(module.manifest).size() > 128 * 1024)
      throw Error("limit", "use graphc build --" + std::string(emit) + " for large modules");
    return Object{{"id", subject.str()},
                  {"format", emit},
                  {"target", webgpu ? "webgpu" : "wasm32-unknown-unknown"},
                  {"manifest", std::move(module.manifest)},
                  {"encoding", "base64"},
                  {"module", llvm::encodeBase64(module.bytes)},
                  {"adapter", browserAdapter()},
                  {"link_executions", links},
                  {"resolutions", std::move(selected)},
                  {"stats", statistics(engine, verbose)}};
  }
  if (emit == "simd") {
    auto subject = *root;
    Object report = decode(engine.run("simd", subject).bytes).object();
    report["id"] = subject.str();
    report["target"] = target.triple;
    report["resolutions"] = std::move(selected);
    report["stats"] = statistics(engine, verbose);
    return report;
  }
  if (emit != "object") {
    bool gpu = acceleratorFormat(emit);
    if (gpu && args.find("triple"))
      throw Error("target", "CPU triple does not select a GPU architecture");
    if (emit != "mlir" && emit != "llvm_ir" && !gpu)
      throw Error("emit", "expected object, mlir, llvm_ir, simd, gpu_mlir, metal, wgsl, wasm, "
                          "webgpu, adreno, cuda, rocm or qnn");
    auto subject = root ? *root : selectedFunction(engine, args);
    auto result = engine.run(emit, subject);
    if (approvedKernel && *approvedKernel != result.output)
      throw Error("nonreproducible", "device code differs from translation proof",
                  subject.str());
    if (result.bytes.size() > 512 * 1024)
      throw Error("limit", "IR exceeds the response limit");
    return describeUnit(subject, {{"id", subject.str()},
                                  {"target", gpu ? emit : target.triple},
                                  {"format", emit},
                                  {"ir", std::move(result.bytes)},
                                  {"resolutions", std::move(selected)},
                                  {"digest", result.output.hex()},
                                  {"stats", statistics(engine, verbose)}});
  }
  Page results(args);
  for (const auto &unit : compileUnits(engine, root, options.jobs, UnitOutput::DigestOnly)) {
    review.check(unit.id, unit.digest);
    results.append([&] {
      return describeUnit(
          unit.id,
          {{"id", unit.id.str()}, {"object", unit.digest.hex()}, {"size", unit.size}});
    });
  }
  return std::move(results).finish(
      {{"target", target.triple},
       {"resolutions", std::move(selected)},
       {"snapshot", engine.view().digest().hex()},
       {"stats", statistics(engine, verbose)},
       {"persisted", engine.cacheMode() == CacheMode::Persistent}});
}
} // namespace

void boundReport(Object &result, const Value &args) {
  for (std::string key : {"results", "diagnostics"}) {
    auto &list = std::get<Array>(result.at(key).data);
    auto page = paginate(std::move(list), args);
    result[key] = page.at("items");
    if (auto *next = page.find("next"))
      result["next_" + key] = *next;
  }
}

Value run(Engine &engine, const SessionOptions &options, std::string_view op,
          const Value &args) {
  if (op == "graph.compile")
    return compile(engine, selectedTarget(options, args), options, args);
  registerVerification(engine,
                       op == "graph.validate_translation" ? selectedTarget(options, args)
                                                          : options.target,
                       options.runner, options.solver);
  if (op == "graph.release_plan")
    return release::plan(engine, options, id(args)).describe(engine, flag(args, "verbose"));
  if (op == "graph.adapter_plan") {
    (void)packages::installed(engine.view());
    auto plan = packages::adapterPlan(engine, id(args));
    auto subject = NodeID::parse(plan.at("entry").string());
    auto selections = library::checkResolutions(engine, options.policy, subject);
    if (!selections.empty())
      plan["resolutions"] = std::move(selections);
    plan["stats"] = statistics(engine, flag(args, "verbose"));
    return plan;
  }
  if (op == "graph.information_flow") {
    auto entry = id(args);
    auto installation = packages::installed(engine.view());
    auto request = args.find("request") ? args.at("request").object() : Object{};
    request.try_emplace("format", packages::Obligations);
    Object operations =
        request.contains("operations") ? request.at("operations").object() : Object{};
    if (installation)
      packages::checkApplicationResources(engine.view(), *installation, entry, false,
                                          &operations);
    request["operations"] = std::move(operations);
    auto policy = packages::bindClassifications(
        engine.view(), installation ? &*installation : nullptr, entry, request);
    Object answer{{"format", "graphc.information-flow/1"},
                  {"id", entry.str()},
                  {"policy", packages::obligationDigest(policy).hex()}};
    auto resolutions = library::checkResolutions(engine, options.policy, entry);
    if (!resolutions.empty())
      answer["resolutions"] = Object{{"source", std::move(resolutions)}};
    Array outstanding;
    try {
      auto report = packages::checkObligations(engine, entry, policy, outstanding);
      answer["status"] = "compatible";
      if (report.contains("information_flow"))
        answer["information_flow"] = report.at("information_flow");
    } catch (const Error &e) {
      if (e.code != "information_flow" && e.code != "obligation_unknown" &&
          e.code != "obligation_width")
        throw;
      answer["status"] = e.code == "information_flow" ? "incompatible" : "unknown";
      answer["diagnostic"] = diagnostic(e);
      if (auto *pins = policy.find("classifications"))
        answer["classifications"] = *pins;
    }
    answer["stats"] = statistics(engine, flag(args, "verbose"));
    return answer;
  }
  if (auto query = analysisQuery(op); !query.empty()) {
    (void)packages::installed(engine.view());
    auto subject = id(args);
    if (!supportsAnalysis(query, engine.view().at(subject).kind))
      throw Error("type", "unexpected subject for " + std::string(op), subject.str());
    auto parameters = analysisParameters(args);
    bool program = query == "validate_translation" && !parameters.isNull() &&
                   parameters.find("stage") && parameters.at("stage") == "program";
    if (!program && query == "validate_translation" &&
        (args.find("limit") || args.find("offset")))
      throw Error("field", "only program translation results have pages");
    if (query == "validate_translation" && args.find("triple") && !parameters.isNull() &&
        parameters.find("stage")) {
      auto &stage = parameters.at("stage").string();
      if (stage == "wasm" || !deviceTranslation(stage).empty())
        throw Error("target", "browser and device validation cannot select a CPU triple");
    }
    auto resolutions =
        analysisResolutions(engine, options.policy, query, subject, parameters);
    auto artifact = engine.run(query, subject, parameters);
    auto result = decode(artifact.bytes).object();
    if (!resolutions.empty())
      result["resolutions"] = std::move(resolutions);
    result["id"] = subject.str();
    result["artifact"] = artifact.output.hex();
    result["key"] =
        hash("verification", artifact.identity.hex() + artifact.inputs.hex()).hex();
    result["reusable"] = artifact.reusable;
    result["stats"] = statistics(engine, flag(args, "verbose"));
    if (program && result.contains("entries")) {
      auto rows = std::move(std::get<Array>(result.at("entries").data));
      result.erase("entries");
      if (!flag(args, "verbose"))
        result.erase("modules");
      return paginate(std::move(rows), args, std::move(result));
    }
    return result;
  }
  if (op == "graph.smt") {
    (void)packages::installed(engine.view());
    auto part = text(args, "part");
    if (args.find("part") && part != "domain" && part != "violation")
      throw Error("field", "select domain or violation");
    if (part.empty() && args.find("offset"))
      throw Error("field", "offset requires part");
    auto item = smtObligation(engine, id(args));
    auto result = item.summary();
    result["snapshot"] = engine.view().digest().hex();
    if (!part.empty()) {
      // Only fixed ASCII identifiers enter the SMT scripts.
      const auto &script = part == "domain" ? item.domain : item.violation;
      auto start = args.find("offset") ? static_cast<size_t>(args.at("offset").integer()) : 0;
      if (start > script.size())
        throw Error("range", "offset past the end of the script");
      auto size = std::min<size_t>(32768, script.size() - start);
      result["part"] = part;
      result["offset"] = start;
      result["text"] = script.substr(start, size);
      if (start + size < script.size())
        result["next"] = start + size;
    }
    result["stats"] = statistics(engine, flag(args, "verbose"));
    return result;
  }
  auto filter = args.find("id") ? std::optional<NodeID>(id(args)) : std::nullopt;
  if (options.policy.digest() && args.find("policy"))
    throw Error("policy", "a custom launch policy cannot be overridden by a request");
  if (filter && args.find("policy"))
    throw Error("policy", "a snapshot policy cannot be checked on a single target");
  auto required = args.find("policy") ? EvidencePolicy(policy(args.at("policy").string()))
                                      : options.policy;
  auto report = filter ? verifyTarget(engine, *filter, options.jobs, options.policy)
                       : verify(engine, required, options.jobs);
  if (op == "graph.verify") {
    auto result = report.value(engine, flag(args, "verbose")).object();
    boundReport(result, args);
    return result;
  }
  Array failures;
  for (const auto &entry : report.evidence) {
    if (entry.status == Status::Failed || entry.details.find("counterexample"))
      failures.push_back(entry.value());
  }
  Object fields{{"verified", report.ok()}, {"stats", statistics(engine)}};
  if (filter)
    fields["target"] = filter->str();
  return paginate(std::move(failures), args, std::move(fields));
}
} // namespace api

std::unique_ptr<Transaction> &Session::draft(const Value &args) {
  auto it = drafts.find(args.at("tx").string());
  if (it == drafts.end())
    throw Error("transaction", "unknown or expired transaction");
  return it->second;
}

void Session::closeDraft(const std::string &token) {
  drafts.erase(token);
  if (lastReview && lastReview->sourceTransaction == token)
    lastReview.reset();
}

Snapshot Session::view(const Value &args) {
  if (args.find("tx"))
    return draft(args)->preview();
  if (auto *number = args.find("snapshot"))
    return store.snapshot(number->integer());
  return store.head(api::text(args, "branch", "main"));
}

Value Session::call(std::string_view op, const Value &args, const std::atomic<bool> *cancel,
                    std::chrono::steady_clock::time_point deadline) {
  if (!options.tools.all() && !options.tools.includes(op))
    throw Error("operation", "graph operation unavailable in this session");
  api::validate(op, args);
  if (op == "graph.workflow")
    return workflow(args, cancel, deadline);
  if (op == "graph.context")
    return context(args);
  const InvocationControl editRequest{cancel, deadline};
  if (op.starts_with("graph.app_")) {
    if (op == "graph.app_run") {
      outputs.clear();
      streamOutput.reset();
    }
    return api::application(op, options, args, outputs, editRequest);
  }
  if (op.starts_with("stdlib.")) {
    if (args.find("snapshot"))
      return api::stdlib::Catalog(store, options, view(args), nullptr, &libraryIndex)
          .run(op, args);
    auto scratch = args.find("tx") ? draft(args)->fork()
                                   : store.begin(api::text(args, "branch", "main"));
    auto snapshot = args.find("tx") ? scratch.preview() : scratch.base();
    return api::stdlib::Catalog(store, options, std::move(snapshot), &scratch, &libraryIndex)
        .run(op, args);
  }
  if (op == "graph.packages" || op.starts_with("graph.package_"))
    return package(op, args, editRequest);
  if (op == "graph.input")
    return receive(args);
  if (op.starts_with("graph.async_"))
    return async(op, args);
  if (op.starts_with("graph.live_") || op == "graph.reload")
    return live(op, args);
  if (op == "graph.tensor_plan")
    return api::runTensor(store, view(args), options, args, false);
  if (op == "graph.execute")
    return execute(args, cancel, deadline);
  if (op == "graph.output") {
    auto digest = Digest::parse(args.at("digest").string());
    if (streamOutput && streamOutput->outputDigest == digest)
      return streamOutput->page(args.find("offset") ? args.at("offset").unsignedInteger()
                                                    : 0);
    auto output = outputs.find(digest);
    if (output == outputs.end())
      throw Error("output", "digest not present in the last execution of this session");
    return output->second.page(args.find("offset") ? args.at("offset").integer() : 0);
  }
  if (op == "graph.experiment")
    return api::engineeringExperiment(store, options, args, cancel, deadline);
  if (op == "graph.claim" || op == "graph.claim_renew" || op == "graph.claim_release" ||
      op == "graph.work")
    return api::coordinate(store, op, args);
  if (op == "graph.describe")
    return api::describe(options, args);
  if (op == "graph.requirements") {
    const auto &policy = options.policy;
    Object header{{"format", policy.format()},
                  {"require", describeRequirements(policy.global())}};
    policy.identify(header);
    if (auto digest = policy.publicInterface())
      header["public_interface"] = digest->hex();
    auto filter = args.find("id") ? std::optional<NodeID>(api::id(args)) : std::nullopt;
    api::Page page(args);
    for (const auto &[id, checks] : policy.subjects())
      if (!filter || *filter == id)
        page.append([&] {
          return Object{{"id", id.str()}, {"require", describeRequirements(checks)}};
        });
    for (const auto &[id, pin] : policy.pins())
      if (!filter || *filter == id)
        page.append([&] { return Object{{"id", id.str()}, {"revision", pin.hex()}}; });
    for (const auto &rule : policy.analyses())
      if (!filter || *filter == rule.id)
        page.append([&] { return rule.value(); });
    for (const auto &rule : policy.budgets())
      if (!filter || *filter == rule.id)
        page.append([&] { return rule.document; });
    return std::move(page).finish(std::move(header));
  }
  if (op == "graph.begin") {
    if (drafts.size() >= 16)
      throw Error("limit", "at most 16 open transactions");
    auto branch = api::text(args, "branch", "main");
    auto tx = std::make_unique<Transaction>(store.begin(branch));
    api::attachClaims(*tx, args);
    auto token = NodeID::random().str();
    Object result{{"tx", token},
                  {"branch", branch},
                  {"base", tx->base().id()},
                  {"snapshot", tx->base().digest().hex()}};
    options.policy.identify(result);
    drafts.emplace(token, std::move(tx));
    return result;
  }
  if (op == "graph.abort") {
    draft(args);
    closeDraft(args.at("tx").string());
    return Object{{"aborted", true}};
  }
  if (op == "graph.create" || op == "graph.mutate" || op == "graph.add_test" ||
      op == "graph.remove" || op == "graph.batch" || op == "graph.extract" ||
      op == "graph.fixture" || op == "graph.preview")
    return edit(op, args, editRequest);
  if (op == "graph.stage_review")
    return stageReview(args, editRequest);
  if (op == "graph.refactor")
    return refactor(args, editRequest);
  if (op == "graph.commit")
    return publish(args);
  if (op == "graph.merge" || op == "graph.merge_preview" || op == "graph.merge_reviewed")
    return merge(op, args, editRequest);
  if (op == "graph.branches") {
    api::Page entries(args);
    for (const auto &head : store.branches()) {
      entries.append([&] {
        return Object{
            {"branch", head.name}, {"commit", head.commit}, {"snapshot", head.digest.hex()}};
      });
    }
    return std::move(entries).finish();
  }
  if (op == "graph.history") {
    api::Page entries(args);
    auto head = args.find("snapshot") ? args.at("snapshot").integer()
                                      : store.headID(api::text(args, "branch", "main"));
    Object header{{"head", head}};
    if (api::flag(args, "verbose")) {
      Array parents;
      for (auto number : store.mergeParents(head))
        parents.emplace_back(number);
      header["merge_parents"] = std::move(parents);
    }
    if (args.find("id")) {
      auto id = api::id(args);
      header["id"] = id.str();
      for (const auto &event : store.nodeHistory(head, id)) {
        entries.append([&] {
          Object item{{"commit", event.snapshot}};
          if (event.previous)
            item["previous"] = event.previous->hex();
          if (event.revision)
            item["revision"] = event.revision->hex();
          Array changes;
          if (!event.previous)
            changes.emplace_back("added");
          else if (!event.revision)
            changes.emplace_back("removed");
          else if (event.previous != event.revision)
            changes.emplace_back("revision");
          if (event.metadataChanged)
            changes.emplace_back("metadata");
          if (event.expressionsChanged)
            changes.emplace_back("expression_ids");
          item["changes"] = std::move(changes);
          return item;
        });
      }
    } else {
      for (auto number : store.history(head))
        entries.append([&] { return number; });
    }
    return std::move(entries).finish(std::move(header));
  }
  auto snapshot = view(args);
  if (op == "graph.verify_stage")
    return api::verificationStage(store, snapshot, options, args, cancel, deadline);
  if (op == "graph.budget")
    return api::engineeringBudget(store, snapshot, options, args, {cancel, deadline});
  if (op == "graph.synthesize_spec" || op == "graph.generalize")
    return api::inference(store, snapshot, options, args, op == "graph.generalize");
  if (op == "graph.repair")
    return api::repair(store, snapshot, options, args, {cancel, deadline});
  if (op == "graph.mutation_test") {
    const bool stage = api::flag(args, "stage");
    if (stage && !args.find("tx"))
      throw Error("field", "staging mutation tests requires a transaction");
    if (stage && !options.tools.all() && !options.tools.includes("graph.batch"))
      throw Error("operation", "staging mutation tests requires graph.batch");
    auto result = api::mutationTest(store, snapshot, options, args).object();
    if (stage && !result.at("changes").array().empty()) {
      auto staged = call("graph.batch",
                         Object{{"tx", args.at("tx")}, {"changes", result.at("changes")}},
                         cancel, deadline);
      if (auto *ok = staged.find("ok"); ok && !ok->boolean())
        return staged;
      result["staged"] = true;
    }
    return result;
  }
  if (op == "graph.tune")
    return api::tuning(store, snapshot, options, args);
  if (op == "graph.profile" || op == "graph.optimize")
    return api::optimization(store, snapshot, options, args, op == "graph.profile");
  if (op == "graph.differentiate")
    return api::differentiation(store, snapshot, options, args);
  if (op == "graph.instantiate") {
    (void)packages::installed(snapshot);
    const auto &source = snapshot.at(api::id(args));
    auto plan = library::specialize(
        source.id, {source.kind, source.payload, source.dependencies, source.revision},
        args.at("bindings"));
    auto staging = store.scratch(snapshot);
    Array changes;
    for (auto *node : {&plan.entry, &plan.manifest}) {
      if (auto *existing = staging.find(node->id)) {
        if (existing->revision != node->revision)
          throw Error("conflict", "specialization identity is already in use",
                      node->id.str());
        continue;
      }
      staging.putExact(*node);
      changes.emplace_back(api::stdlib::creation(*node));
    }
    Engine engine(store, staging.preview(), options.cache);
    registerVerification(engine, options.target, options.runner, options.solver);
    auto proof = engine.run("specialization", plan.manifest.id);
    auto result = decode(proof.bytes).object();
    // The prospective manifest was just checked. Validate any independently
    // resolved dependencies without solving the same laws twice in fresh mode.
    if (result.at("status") == "checked")
      for (auto edge : plan.entry.dependencies)
        (void)library::checkResolutions(engine, options.policy, edge.target);
    result["manifest"] = plan.manifest.id.str();
    result["artifact"] = proof.output.hex();
    result["snapshot"] = snapshot.digest().hex();
    result["changes"] = result.at("status") == "checked" ? std::move(changes) : Array{};
    result["stats"] = statistics(engine, api::flag(args, "verbose"));
    return result;
  }
  if (op == "graph.equivalence") {
    (void)packages::installed(snapshot);
    auto before = snapshot;
    if (args.find("from") || !args.find("target")) {
      before =
          args.find("from") ? store.snapshot(args.at("from").integer()) : draft(args)->base();
      // Separate commits can share a semantic digest and differ in
      // metadata covered by the artifact digest. Check both snapshots.
      (void)packages::installed(before);
    }
    return api::equivalence(store, options, before, snapshot, args);
  }
  if (op == "graph.component") {
    auto root = api::id(args, "module");
    auto component = moduleSnapshot(snapshot, root);
    auto requested =
        args.find("kind") ? std::optional(nodeKind(api::text(args, "kind"))) : std::nullopt;
    api::Page page(args);
    Object counts;
    std::map<NodeKind, size_t> byKind;
    for (const auto &[id, node] : component.nodes()) {
      ++byKind[node->kind];
      if (!requested || *requested == node->kind)
        page.append([&] { return api::summary(*node); });
    }
    for (auto [kind, count] : byKind)
      counts.emplace(name(kind), count);
    return std::move(page).finish({{"snapshot", snapshot.digest().hex()},
                                   {"commit", snapshot.id()},
                                   {"module", root.str()},
                                   {"component", component.digest().hex()},
                                   {"counts", std::move(counts)}});
  }
  if (op == "graph.verify" && args.find("module")) {
    auto root = api::id(args, "module");
    Engine engine(store, moduleSnapshot(snapshot, root), options.cache, {cancel, deadline});
    auto report = api::run(engine, options, op, args).object();
    auto baseline = store.predecessor(snapshot);
    reportMutationTests(report, engine.view(), baseline ? &*baseline : nullptr, options,
                        args);
    report["source_snapshot"] = snapshot.digest().hex();
    report["module"] = root.str();
    return report;
  }
  if (op == "graph.branch") {
    auto &branch = args.at("name").string();
    store.branch(branch, snapshot.id());
    return Object{
        {"branch", branch}, {"commit", snapshot.id()}, {"snapshot", snapshot.digest().hex()}};
  }
  if (op == "graph.expressions" || op == "graph.exports" || op == "graph.find") {
    Engine engine(store, snapshot, options.cache);
    registerSemantics(engine);
    if (op == "graph.find")
      return api::structural::find(engine, options.policy, args);
    return op == "graph.expressions" ? api::expressions(engine, args)
                                     : api::exports(engine, args);
  }
  if (op == "graph.explain") {
    Engine engine(store, snapshot, CacheMode::Inspect);
    registerVerification(engine, api::selectedTarget(options, args), options.runner,
                         options.solver);
    return api::explain(engine, args);
  }
  if (op == "graph.evidence") {
    std::optional<Snapshot> base;
    if (args.find("from"))
      base = store.snapshot(args.at("from").integer());
    else if (args.find("tx"))
      base = draft(args)->base();
    return api::evidence(store, options, snapshot, base, args);
  }
  if (op == "graph.diff") {
    if (!args.find("from") && !args.find("tx"))
      throw Error("diff", "specify a from snapshot or a transaction");
    auto base =
        args.find("from") ? store.snapshot(args.at("from").integer()) : draft(args)->base();
    if (args.find("id"))
      return api::expressionDiff(base, snapshot, args);
    return api::diff(store, options, base, snapshot, args);
  }
  if (!api::analysisQuery(op).empty() || op == "graph.information_flow" ||
      op == "graph.adapter_plan" || op == "graph.compile" || op == "graph.verify" ||
      op == "graph.release_plan" || op == "graph.counterexamples" || op == "graph.smt") {
    Engine engine(store, snapshot, options.cache, {cancel, deadline});
    auto result = api::run(engine, options, op, args);
    if (op == "graph.verify") {
      auto baseline = store.predecessor(snapshot);
      reportMutationTests(std::get<Object>(result.data), snapshot,
                          baseline ? &*baseline : nullptr, options, args);
    }
    return result;
  }
  return api::inspect(op, snapshot, args);
}
} // namespace graphc
