#include "Internal.h"
#include "Library.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/Input.h"
#include "llvm/Support/Base64.h"
#include <algorithm>

namespace graphc {
namespace {
constexpr std::array Intents{"overview", "discover", "specify", "implement", "modify",
                             "repair",   "impact",   "verify",  "optimize",  "release"};
constexpr size_t CandidateLimit = 12;
constexpr size_t ExampleLimit = 8;

void fields(const Value &value, std::initializer_list<std::string_view> allowed) {
  for (const auto &[key, ignored] : value.object())
    if (std::ranges::find(allowed, key) == allowed.end())
      throw Error("field", "unexpected workflow field '" + key + "'");
}

Array missing(std::initializer_list<std::string_view> keys) {
  Array result;
  for (auto key : keys)
    result.emplace_back(key);
  return result;
}

int candidateTier(std::string_view package) {
  return package.empty() ? 0 : package.starts_with("std.") ? 1 : 2;
}

struct Candidate {
  NodeID id;
  int tier;
  Value reason;
  bool checkedContract = false;
};

Array examplesFor(const Value &args) {
  auto *examples = args.find("examples");
  if (!examples)
    return {};
  if (examples->array().empty() || examples->array().size() > ExampleLimit)
    throw Error("limit", "expected 1..8 known answers");
  Array result;
  for (const auto &example : examples->array()) {
    fields(example, {"args", "input", "expected", "expected_output"});
    (void)example.at("args").array();
    (void)example.at("expected");
    auto canonical = example.object();
    for (auto key : {"input", "expected_output"})
      if (auto *value = example.find(key)) {
        auto bytes = Input::parse(*value);
        if (bytes.bytes().size() > 4096)
          throw Error("limit", "known-answer buffer exceeds 4096 bytes");
        canonical[key] = bytes.value();
      }
    if (encode(canonical).size() > 16384)
      throw Error("limit", "known answer exceeds 16 KiB");
    result.emplace_back(std::move(canonical));
  }
  return result;
}

bool sameExample(const Node &node, const Object &test) {
  if (node.kind != NodeKind::Test)
    return false;
  for (auto key : {"subject", "args", "expected", "input", "expected_output"}) {
    auto have = node.payload.find(key);
    auto want = test.find(key);
    if ((have != nullptr) != (want != test.end()))
      return false;
    if (have && *have != want->second)
      return false;
  }
  return api::text(node.payload, "suite", "unit") == "unit";
}
Object repairWork(const Value &stats) {
  Object work;
  for (auto key : {"query_executions", "query_reused", "solver_checks", "test_executions",
                   "test_reused"})
    work[key] = stats.at(key);
  return work;
}

void boundedDetail(Object &result, std::string key, Value detail) {
  if (json(detail).size() <= 1536)
    result[std::move(key)] = std::move(detail);
  else
    result[key + "_omitted"] = true;
}

std::string selectionRevision(const Digest &revision) {
  auto encoded = llvm::encodeBase64(revision.bytes);
  std::ranges::replace(encoded, '+', '-');
  std::ranges::replace(encoded, '/', '_');
  std::erase(encoded, '=');
  return encoded;
}
} // namespace

Value Session::repairWorkflow(const Snapshot &source, const Value &args, Object result,
                              InvocationControl control) {
  const auto &tx = args.at("tx");
  const Value empty = Object{};
  const auto &request = args.find("request") ? args.at("request") : empty;
  fields(request, {"expression_id", "attempts", "candidates", "edits", "body", "review"});
  control.check();
  if (auto *pin = request.find("review")) {
    if (request.object().size() != 1 || args.find("id"))
      throw Error("field", "inspect a repair review separately from proposing an edit");
    if (!lastReview || lastReview->digest != Digest::parse(pin->string()) ||
        lastReview->sourceTransaction != tx.string() || lastReview->details.isNull())
      throw Error("review", "no matching prepared repair on this draft");
    if (lastReview->details.at("preview").at("before") != result.at("snapshot"))
      throw Error("conflict", "prepared repair source changed");
    result["status"] = "details";
    result["details"] = lastReview->details;
    return result;
  }
  if (!args.find("id")) {
    result["status"] = "needs_input";
    result["missing"] = Array{"id"};
    return result;
  }
  auto subject = api::id(args);
  const auto &node = source.at(subject);
  if (node.kind != NodeKind::Function || !node.payload.find("body"))
    throw Error("kind", "repair needs a function with an inline body", subject.str());
  result["id"] = subject.str();
  auto *expression = request.find("expression_id");
  if (expression)
    (void)api::expressionPath(node, request);

  Value repair;
  Array changes;
  if (auto *body = request.find("body")) {
    if (!expression || request.object().size() != 2)
      throw Error("field", "a replacement requires only body and expression_id");
    if (json(*body).size() > 32768)
      throw Error("limit", "replacement exceeds 32 KiB", subject.str());
    if (!options.tools.includes("graph.verify"))
      throw Error("operation", "checking a replacement requires graph.verify");
    Object replacement{{"expression_id", *expression}, {"body", *body}};
    Object mutation{{"id", subject.str()},
                    {"if_revision", node.revision.hex()},
                    {"edits", Array{std::move(replacement)}}};
    changes.emplace_back(Object{{"op", "graph.mutate"}, {"args", std::move(mutation)}});
  } else {
    repair =
        call("graph.repair", Object{{"tx", tx}, {"id", subject.str()}, {"request", request}},
             control.cancel, control.deadline);
    if (repair.at("status") != "verified") {
      result["status"] = repair.at("status");
      result["work"] = repairWork(repair.at("stats"));
      if (repair.at("search").at("limit_reached").boolean())
        result["limit_reached"] = true;
      if (auto *reason = repair.find("policy_rejection"))
        boundedDetail(result, "diagnostic", *reason);
      const auto &witnesses = repair.at("witnesses").array();
      if (!witnesses.empty()) {
        const auto &first = witnesses.front();
        boundedDetail(result, "witness",
                      Object{{"contract", first.at("contract")},
                             {"args", first.at("args")},
                             {"reason", first.at("reason")}});
      }
      if (repair.at("status") != "already_proven" &&
          options.tools.includes("graph.expressions")) {
        Object focus{{"tx", tx}, {"id", subject.str()}, {"depth", 0}, {"verbose", true}};
        if (expression)
          focus["expression_id"] = *expression;
        control.check();
        auto site = call("graph.expressions", focus, control.cancel, control.deadline);
        const auto &entry = site.at("items").array().front();
        result["expression_id"] = entry.at("expression_id");
        boundedDetail(result, "focus",
                      Object{{"body", site.at("body")},
                             {"type", site.at("type")},
                             {"scope", site.at("scope")}});
      }
      control.check();
      return result;
    }
    changes = repair.at("changes").array();
  }

  if (!options.tools.includes("graph.preview"))
    throw Error("operation", "preparing a repair requires graph.preview");
  PreparedPreview prepared{repair.isNull() ? nullptr : &repair};
  control.check();
  auto preview = edit("graph.preview",
                      Object{{"tx", tx},
                             {"changes", std::move(changes)},
                             {"limit", args.find("limit") ? args.at("limit") : 8}},
                      control, &prepared);
  const auto &verification = preview.at("verification");
  result["work"] = repairWork(verification.at("stats"));
  result["candidate"] = preview.at("snapshot");
  if (auto *review = preview.find("review")) {
    result["status"] = "preview";
    result["review"] = *review;
  } else {
    result["status"] = "failed";
    for (auto key : {"diagnostics", "results"}) {
      const auto &rows = verification.at(key).array();
      if (!rows.empty()) {
        boundedDetail(result, "diagnostic", rows.front());
        break;
      }
    }
  }
  return result;
}

Value Session::workflow(const Value &args, const std::atomic<bool> *cancel,
                        std::chrono::steady_clock::time_point deadline) {
  auto intent = api::text(args, "intent");
  if (std::ranges::find(Intents, intent) == Intents.end())
    throw Error("field", "unknown workflow intent");
  Object result{{"format", "graphc.workflow/1"}, {"intent", intent}};
  auto finish = [&](std::string status, Array needs = {}) {
    result["status"] = std::move(status);
    if (!needs.empty())
      result["missing"] = std::move(needs);
    return result;
  };
  const InvocationControl control{cancel, deadline};
  auto dispatch = [&](std::string_view op, Object request = {}) {
    control.check();
    return call(op, request, cancel, deadline);
  };
  if (intent == "overview") {
    Array names;
    for (auto name : Intents)
      names.emplace_back(name);
    result["intents"] = std::move(names);
    result["next"] = Array{"graph.requirements", "graph.branches", "graph.workflow"};
    options.policy.identify(result, "launch_policy");
    return finish("ready");
  }
  auto *tx = args.find("tx");
  auto *pin = args.find("snapshot");
  if (intent == "repair" && !tx)
    return finish("needs_input", missing({"tx", "revision"}));
  if (!tx && !pin)
    return finish("needs_input", missing({"snapshot or tx"}));
  if (tx && !args.find("revision"))
    return finish("needs_input", missing({"revision"}));
  const auto snapshot = view(args);
  if (auto *revision = args.find("revision");
      revision && Digest::parse(revision->string()) != snapshot.digest())
    throw Error("conflict", "workflow revision changed");
  Object scope;
  if (tx)
    scope["tx"] = *tx;
  else
    scope["snapshot"] = *pin;
  result["snapshot"] = snapshot.digest().hex();
  result["commit"] = snapshot.id();
  options.policy.identify(result, "launch_policy");

  auto *selected = args.find("id");
  auto *request = args.find("request");
  if (intent == "repair") {
    if (args.find("changes") || args.find("refs") || args.find("examples"))
      throw Error("field", "repair uses a contract or a single replacement body");
    return repairWorkflow(snapshot, args, std::move(result), {cancel, deadline});
  }
  if (intent == "impact" || intent == "verify" || intent == "optimize" ||
      intent == "release") {
    if (!selected && intent != "verify")
      return finish("needs_input", missing({"id"}));
    if (selected)
      scope["id"] = *selected;
    if (intent == "release") {
      if (tx)
        return finish("needs_input", missing({"committed snapshot"}));
      result["verification"] =
          dispatch("graph.verify_stage", {{"snapshot", *pin},
                                          {"revision", snapshot.digest().hex()},
                                          {"stage", "release"},
                                          {"run", true},
                                          {"limit", 5}});
      const auto &verified = result.at("verification").at("status").string();
      if (verified != "executed" && verified != "reused")
        return finish(verified);
    }
    if (intent == "optimize" && request)
      scope["request"] = *request;
    auto op = intent == "release"    ? "graph.release_plan"
              : intent == "optimize" ? (request ? "graph.optimize" : "graph.tune")
              : intent == "impact"   ? "graph.impact"
                                     : "graph.verify";
    if (intent == "impact" || intent == "verify")
      scope["limit"] = args.find("limit") ? args.at("limit") : 8;
    if (intent == "verify" && request) {
      fields(*request, {"policy"});
      if (auto *policy = request->find("policy"))
        scope["policy"] = *policy;
    }
    result["report"] = dispatch(op, std::move(scope));
    const auto &report = result.at("report");
    return finish(report.find("ok") && report.at("ok") == false ? "failed" : "review");
  }

  bool compact = request && request->find("capability") &&
                 (intent == "discover" || intent == "implement");
  auto preview = [&](const Value &changes) {
    Object review{{"changes", changes}, {"limit", args.find("limit") ? args.at("limit") : 8}};
    if (tx)
      review["tx"] = *tx;
    else
      review["if_base"] = *pin;
    if (auto *refs = args.find("refs"))
      review["refs"] = *refs;
    auto proposed = dispatch("graph.preview", std::move(review));
    if (compact) {
      // The structural preview either supplies a review or returns an error.
      Array tests;
      for (const auto &change : changes.array())
        tests.push_back(change.at("args").at("id"));
      Object summary{{"review", proposed.at("review")},
                     {"snapshot", proposed.at("snapshot")},
                     {"tests", std::move(tests)}};
      boundedDetail(summary, "impact", proposed.at("impact"));
      result["preview"] = std::move(summary);
      result["next"] = Array{"graph.stage_review"};
    } else {
      result["preview"] = std::move(proposed);
      result["next"] = Array{"graph.stage_review", "graph.verify", "graph.commit"};
    }
    return finish("preview");
  };
  if (const auto *changes = args.find("changes")) {
    if (intent == "discover")
      throw Error("field", "discover does not accept changes");
    // A caller-supplied proposal is checked as a batch, independently of any
    // behavioral request. Publication still requires normal policy evidence.
    if (request || args.find("examples"))
      throw Error("field", "preview supplied changes separately from capability selection");
    return preview(*changes);
  }
  if (intent == "modify")
    return finish("needs_input", missing({"changes"}));
  if (intent == "specify") {
    if (!selected)
      return finish("needs_input", missing({"id or explicit contract changes"}));
    scope["id"] = *selected;
    if (request)
      scope["request"] = *request;
    result["proposal"] = dispatch("graph.synthesize_spec", std::move(scope));
    return finish("review");
  }

  if (!request)
    return finish("needs_input", missing({"request"}));
  const auto *reply = compact ? request->find("reply") : nullptr;
  if (compact) {
    if (json(*request).size() > 4096)
      throw Error("limit", "compact capability request exceeds 4 KiB");
    fields(*request,
           {"capability", "input", "params", "output", "effects", "target", "memory_bytes",
            "requires", "ensures", "properties", "evidence", "evidence_policy", "features",
            "sizes", "constraints", "required_effects", "reply"});
    if (reply && *reply != "selection/1")
      throw Error("field", "compact workflow reply must be selection/1");
    if (args.find("refs"))
      throw Error("field", "preview aliases separately from capability selection");
  } else
    fields(*request,
           {"name", "interface", "effects", "target", "memory_bytes", "semantic", "install"});
  if (const auto *install = request->find("install")) {
    if (intent != "implement" || request->object().size() != 1 || selected ||
        args.find("examples"))
      throw Error("field",
                  "preview package installation separately from capability selection");
    if (!tx)
      return finish("needs_input", missing({"tx", "revision"}));
    fields(*install, {"manifest", "lock"});
    auto package = install->object();
    package["tx"] = *tx;
    package["preview"] = true;
    result["preview"] = dispatch("graph.package_install", std::move(package));
    result["next"] = Array{"graph.stage_review", "graph.workflow"};
    return finish("preview");
  }
  const auto examples = examplesFor(args);
  std::vector<Candidate> candidates;
  Array near;
  bool truncated = false;
  if (compact) {
    Array needed;
    if (!request->find("input") && !request->find("params"))
      needed.emplace_back("input or params");
    if (!request->find("output"))
      needed.emplace_back("output");
    if (!needed.empty())
      return finish("needs_input", std::move(needed));
    auto criteria = request->object();
    criteria.erase("reply");
    const auto &key = request->at("capability").string();
    if (key.empty() || key.size() > 128)
      throw Error("range", "capability key must contain 1..128 bytes");
    if (auto *effects = request->find("effects"); effects && *effects == "memory")
      criteria["effects"] = Array{"memory.read", "memory.write", "heap.allocate"};
    else if (!effects)
      criteria["effects"] = Array{};
    if (selected)
      criteria["id"] = api::id(args).str();
    criteria = api::stdlib::normalize(criteria, "find").object();
    auto types = CallInterface::parse(
        Object{{"params", criteria.at("params")}, {"result", criteria.at("output")}},
        [&](NodeID id) { return readLayout(snapshot, id); });
    auto canonical = types.value();
    criteria["params"] = canonical.at("params");
    criteria["output"] = canonical.at("result");
    if (examples.empty() && !api::stdlib::proofRequested(criteria))
      return finish("needs_input", missing({"examples or checked contract"}));
    auto target = api::stdlib::targetFor(options.target, criteria);
    if (!target || (!examples.empty() && (!target->isNative() || *target != options.target)))
      return finish("unsupported_target");
    if (!options.tools.includes("stdlib.find"))
      throw Error("operation", "capability discovery requires stdlib.find");

    // Use the ordinary semantic matcher without rendering a general-purpose
    // search page. A different result limit must not change the local-first
    // ordering or hide same-tier alternatives.
    control.check();
    api::stdlib::Catalog catalog(store, options, snapshot, nullptr, &libraryIndex, control);
    for (auto &match : catalog.find(criteria)) {
      const auto &entry = *match.entry;
      if (!entry.direct || (selected && *selected != entry.subject.str() &&
                            *selected != entry.implementation->id.str()))
        continue;
      bool checked = match.checks.contains("contract");
      Value why;
      if (!match.accepted()) {
        Array codes;
        for (const auto &reason : match.reasons) {
          if (codes.size() == 4)
            break;
          codes.push_back(reason.at("code"));
        }
        why = std::move(codes);
      } else if (!checked && examples.empty())
        why = "missing behavioral evidence";
      candidates.push_back(
          {entry.subject, candidateTier(entry.package), std::move(why), checked});
    }
    control.check();
  } else if (const auto *semantic = request->find("semantic")) {
    if (request->object().size() != 1)
      throw Error("field", "semantic discovery carries its own constraints");
    if (!examples.empty()) {
      auto target = api::stdlib::targetFor(options.target, *semantic);
      if (!target || !target->isNative())
        return finish("unsupported_target");
    }
    auto discovery = scope;
    discovery["request"] = *semantic;
    if (selected)
      discovery["id"] = *selected;
    discovery["limit"] = CandidateLimit;
    auto matches = dispatch("stdlib.find", std::move(discovery));
    truncated = matches.find("next") != nullptr;
    if (const auto *excluded = matches.find("excluded"))
      for (const auto &item : excluded->array()) {
        if (near.size() == 4)
          break;
        near.push_back(item);
      }
    for (const auto &item : matches.at("items").array()) {
      if (selected && item.at("subject") != *selected && item.at("id") != *selected)
        continue;
      auto tier = candidateTier(item.at("package").string());
      bool checked = api::text(item, "compatibility_scope") == "checked_contract";
      Value why;
      if (item.at("status") != "compatible")
        why = item.find("reasons") ? item.at("reasons") : item.at("status");
      else if (!checked && examples.empty())
        why = "missing behavioral evidence";
      candidates.push_back({api::id(item, "subject"), tier, std::move(why), checked});
    }
  } else {
    Array needed;
    if (!selected && !request->find("name"))
      needed.emplace_back("name or id");
    for (auto key : {"interface", "effects"})
      if (!request->find(key))
        needed.emplace_back(key);
    if (examples.empty())
      needed.emplace_back("examples");
    if (!needed.empty())
      return finish("needs_input", std::move(needed));
    auto wanted = CallInterface::parse(request->at("interface"));
    auto effects = Effects::parse(request->at("effects"));
    if (auto *target = request->find("target");
        target && target->string() != options.target.triple)
      return finish("unsupported_target");
    auto installed = packages::installed(snapshot);
    SearchPage page;
    if (selected)
      page.ids.push_back(api::id(args));
    else
      page = snapshot.search(request->at("name").string(),
                             {SearchMode::Name, NodeKind::Function, 0, CandidateLimit});
    truncated = page.total > CandidateLimit;
    for (auto id : page.ids) {
      const auto &node = snapshot.at(id);
      Value why;
      if (node.kind != NodeKind::Function)
        why = "expected a function";
      else if (selected && request->find("name") &&
               api::text(node.metadata, "name") != request->at("name").string())
        why = "name mismatch";
      else if (installed && installed->owners.contains(id))
        why = "installed package candidates require semantic discovery";
      else {
        auto sig = readSignature(snapshot, id);
        if (static_cast<const CallInterface &>(sig) != wanted)
          why = "interface mismatch";
        else if (sig.effects != effects)
          why = "effects mismatch";
      }
      candidates.push_back({id, 0, std::move(why)});
    }
  }

  auto checkExamples = [&](NodeID id) -> Value {
    if (examples.empty())
      return {};
    if (!readSignature(snapshot, id).capabilities.empty())
      return "examples require an implementation without external grants";
    if (options.target.triple != Target::native().triple)
      return "native examples require a matching host target";
    for (size_t index = 0; index < examples.size(); ++index) {
      auto input = scope;
      const auto &example = examples[index];
      input["id"] = id.str();
      input["args"] = example.at("args");
      if (auto *bytes = example.find("input"))
        input["input"] = *bytes;
      if (auto *max = request->find("memory_bytes"))
        input["memory_bytes"] = *max;
      Value observation;
      try {
        observation = dispatch("graph.execute", std::move(input));
      } catch (const Error &error) {
        if (error.code == "cancelled" || error.code == "timeout" || error.code == "operation")
          throw;
        return Object{{"example", index}, {"error", error.code}};
      }
      auto *want = example.find("expected_output");
      auto *got = observation.find("output");
      if (observation.at("result") != example.at("expected") ||
          (want && (!got || got->at("digest") !=
                                hash("output-bytes", Input::parse(*want).bytes()).hex())) ||
          (got && !want))
        return Object{{"example", index}, {"error", "known_answer_mismatch"}};
    }
    return {};
  };

  std::ranges::sort(candidates, {}, [](const Candidate &candidate) {
    return std::tuple(candidate.tier, candidate.id, !candidate.checkedContract);
  });
  std::set<NodeID> attempted;
  Array found;
  int tier = 3;
  bool formal = false;
  for (auto &candidate : candidates) {
    if (candidate.tier > tier)
      break;
    if (!candidate.reason.isNull()) {
      if (near.size() < 4)
        near.emplace_back(Object{{"id", candidate.id.str()}, {"reason", candidate.reason}});
      continue;
    }
    if (!attempted.insert(candidate.id).second)
      continue;
    if (compact && attempted.size() > CandidateLimit) {
      truncated = true;
      break;
    }
    if (auto why = checkExamples(candidate.id); !why.isNull()) {
      if (near.size() < 4)
        near.emplace_back(Object{{"id", candidate.id.str()}, {"reason", std::move(why)}});
    } else {
      tier = candidate.tier;
      formal = candidate.checkedContract;
      found.emplace_back(candidate.id.str());
    }
  }
  if (!near.empty())
    result["near_misses"] = std::move(near);
  if (truncated || found.size() > 1) {
    result["candidates"] = std::move(found);
    return finish("ambiguous", missing({"select a candidate id or narrow the request"}));
  }
  if (found.empty())
    return finish("no_match",
                  missing({"compatible pinned implementation or reviewed changes"}));
  result["id"] = found.front();
  auto subject = api::id(result);
  const auto &subjectRevision = snapshot.at(subject).revision;
  result["revision"] = subjectRevision.hex();
  result["evidence"] = examples.empty() ? "checked_contract"
                       : formal         ? "library_match_and_examples"
                                        : "known_answers";
  auto reused = [&]() -> Value {
    if (!reply)
      return finish("reused");
    Object selection{{"status", "reused"},
                     {"id", result.at("id")},
                     {"revision", selectionRevision(subjectRevision)},
                     {"evidence", result.at("evidence")}};
    if (result.at("launch_policy") != "default")
      options.policy.identify(selection, "launch_policy");
    return selection;
  };
  if (intent != "implement" || examples.empty())
    return reused();
  Array tests;
  for (const auto &example : examples) {
    auto test = example.object();
    test["subject"] = subject.str();
    auto id = NodeID::named("graphc.workflow.example/1/" + encode(test));
    if (auto *existing = snapshot.find(id)) {
      if (!sameExample(*existing, test))
        throw Error("conflict", "existing test does not match the known answer", id.str());
      continue;
    }
    if (compact && std::ranges::any_of(snapshot.incoming(subject), [&](const auto &edge) {
          return sameExample(snapshot.at(edge.target), test);
        }))
      continue;
    test["id"] = id.str();
    if (std::ranges::none_of(
            tests, [&](const Value &prior) { return prior.at("args").at("id") == id.str(); }))
      tests.emplace_back(Object{{"op", "graph.add_test"}, {"args", std::move(test)}});
  }
  return tests.empty() ? reused() : preview(tests);
}
} // namespace graphc
