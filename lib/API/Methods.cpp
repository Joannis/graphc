#include "Analyses.h"
#include "Internal.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>

namespace graphc {
namespace api {
namespace {
using Fields = std::vector<std::string_view>;
Fields view(Fields more = {}, bool page = false) {
  more.insert(more.end(), {"tx", "branch", "snapshot"});
  if (page)
    more.insert(more.end(), {"limit", "offset"});
  return more;
}
const std::vector<Method> &steps() {
  static const Fields match{"pattern",     "group",  "operation", "type",   "target",
                            "capability",  "id",     "ids",       "module", "expression_id",
                            "if_revision", "expect", "overlap"};
  static const std::vector<Method> actions{
      {"replace",
       "Replace disjoint matches. Use {use: name} for a bound subtree.",
       {"replacement"},
       match},
      {"extract",
       "Create one shared helper and replace every match with a call.",
       {"name"},
       [] {
         auto fields = match;
         fields.push_back("helper_id");
         return fields;
       }()},
      {"inline",
       "Inline calls to target. Optionally select callers or a single occurrence.",
       {"target"},
       {"id", "ids", "module", "expression_id", "if_revision", "expect"}},
      {"signature",
       "Migrate a function, callers, tests, predicates and public bindings.",
       {"id"},
       {"params", "result", "body", "if_revision"}},
      {"prune",
       "Remove unused declarations. Explicit roots supplement exports.",
       {},
       {"roots", "ids", "expect"}}};
  return actions;
}
std::string_view fieldType(std::string_view key) {
  if (key == "payload" || key == "metadata" || key == "refs" || key == "replay" ||
      key == "stream" || key == "manifest" || key == "lock" || key == "request" ||
      key == "constraints" || key == "bindings" || key == "sizes" || key == "packages" ||
      key == "verify_build")
    return "object";
  if (key == "args" || key == "inputs" || key == "devices" || key == "shapes" ||
      key == "dependencies" || key == "changes" || key == "fields" || key == "edits" ||
      key == "ids" || key == "roots" || key == "params" || key == "steps" ||
      key == "left_contracts" || key == "right_contracts" || key == "requests" ||
      key == "properties" || key == "evidence" || key == "objectives" || key == "features" ||
      key == "required_effects" || key == "examples" || key == "claims" ||
      key == "candidates")
    return "array";
  if (key == "wait_ms" || key == "generation" || key == "sequence" || key == "limit" ||
      key == "offset" || key == "snapshot" || key == "from" || key == "seed" ||
      key == "cases" || key == "if_source" || key == "depth" || key == "site" ||
      key == "bytes" || key == "if_base" || key == "min_size" || key == "min_count" ||
      key == "expect" || key == "memory_bytes" || key == "budget" || key == "ttl_ms" ||
      key == "timeout_ms")
    return "integer";
  if (key == "rebind" || key == "webgpu" || key == "wasm" || key == "verbose" ||
      key == "preview" || key == "summary_only" || key == "live" || key == "verify" ||
      key == "include_lock" || key == "trust_external" || key == "locked" ||
      key == "checked" || key == "stage" || key == "mutation_testing" || key == "run" ||
      key == "include_bodies" || key == "observe" || key == "reproducible")
    return "boolean";
  if (key == "state" || key == "event" || key == "body" || key == "expected" ||
      key == "predicate" || key == "input" || key == "expected_output" || key == "data" ||
      key == "type" || key == "pattern" || key == "replacement" || key == "result" ||
      key == "requires" || key == "equivalence" || key == "output" || key == "ensures" ||
      key == "effects" || key == "evidence_policy")
    return "";
  return "string";
}
bool matches(const Value &v, std::string_view type) {
  return type.empty() || (type == "string" && std::holds_alternative<std::string>(v.data)) ||
         (type == "integer" && std::holds_alternative<int64_t>(v.data)) ||
         (type == "array" && std::holds_alternative<Array>(v.data)) ||
         (type == "object" && std::holds_alternative<Object>(v.data)) ||
         (type == "boolean" && std::holds_alternative<bool>(v.data));
}
Array expressionSelectors() {
  return {Object{{"required", Array{"path"}}}, Object{{"required", Array{"expression_id"}}}};
}
Object conflictingFields(std::string_view a, std::string_view b, std::string_view c) {
  return {
      {"anyOf", Array{Object{{"required", Array{a, b}}}, Object{{"required", Array{b, c}}},
                      Object{{"required", Array{a, c}}}}}};
}
Object property(std::string_view key, const ToolSelection &selection) {
  Object result;
  if (!fieldType(key).empty())
    result["type"] = fieldType(key);
  if (key == "request")
    result["description"] =
        "One semantic request. Use input or params, output, optional "
        "text, requires, ensures (predicate), properties (proved laws), effects (allowlist), "
        "constraints (bounds), evidence, target and objectives. Types may contain $T.";
  if (key == "requests") {
    result["items"] = property("request", selection);
    result["minItems"] = 1;
    result["maxItems"] = 8;
  }
  if (key == "id" || key == "subject" || key == "target" || key == "helper_id" ||
      key == "module" || key == "upload" || key == "expression_id" || key == "instance" ||
      key == "migration" || key == "state_check")
    result["format"] = "uuid";
  if (key == "limit" || key == "cases") {
    result["minimum"] = 1;
    result["maximum"] = key == "limit" ? 100 : 256;
  }
  if (key == "checkpoint" || key == "request_id")
    result["pattern"] = "^[a-zA-Z0-9._:-]{1,128}$";
  if (key == "if_head")
    result["pattern"] = "^[0-9a-f]{64}$";
  if (key == "generation")
    result["minimum"] = 1;
  if (key == "offset" || key == "sequence")
    result["minimum"] = 0;
  if (key == "bytes") {
    result["minimum"] = 0;
    result["maximum"] = MaxInputBytes;
  }
  if (key == "memory_bytes") {
    result["minimum"] = 0;
    result["maximum"] = MaxMemoryBytes;
    result["description"] = "Lower the per-case allocation budget for this execution. See "
                            "graph.describe topic memory for the session ceiling.";
  }
  if (key == "digest" || key == "expect_digest" || key == "input_digest" ||
      key == "output_digest" || key == "if_review" || key == "review" || key == "group" ||
      key == "revision" || key == "if_target")
    result["pattern"] = "^[a-f0-9]{64}$";
  if (key == "if_source" || key == "if_base")
    result["minimum"] = 1;
  if (key == "template")
    result["enum"] = Array{"command", "service", "tasks"};
  if (key == "packages") {
    result["minProperties"] = 1;
    result["maxProperties"] = 64;
    result["additionalProperties"] = Object{{"type", "string"}, {"maxLength", 256}};
  }
  if (key == "if_review")
    result["description"] = "Review digest from a batch, refactoring or package preview. "
                            "Reuse the reviewed request.";
  if (key == "manifest") {
    result["required"] = Array{"format", "name", "version", "dependencies"};
    result["additionalProperties"] = false;
    result["properties"] = Object{
        {"format",
         Object{{"enum", Array{"graphc.package/1", "graphc.package/2", "graphc.package/3"}}}},
        {"transport", Object{{"type", "object"}}},
        {"native", Object{{"type", "object"}}},
        {"name", Object{{"type", "string"}, {"maxLength", 96}}},
        {"version", Object{{"type", "string"}, {"maxLength", 128}}},
        {"module", property("module", selection)},
        {"dependencies",
         Object{{"type", "object"},
                {"maxProperties", 64},
                {"additionalProperties", Object{{"type", "string"}, {"maxLength", 256}}}}}};
  }
  if (key == "lock") {
    result["required"] = Array{"format", "root", "packages"};
    result["additionalProperties"] = false;
    result["properties"] = Object{
        {"format", Object{{"const", "graphc.lock/1"}}},
        {"root", property("manifest", selection)},
        {"packages", Object{{"type", "object"},
                            {"maxProperties", 256},
                            {"additionalProperties",
                             Object{{"type", "object"},
                                    {"required", Array{"manifest", "digest"}},
                                    {"additionalProperties", false},
                                    {"properties",
                                     Object{{"manifest", property("manifest", selection)},
                                            {"digest", property("digest", selection)}}}}}}}};
  }
  if (key == "summary_only")
    result["description"] =
        "Return change_count and assigned IDs without per-change revisions.";
  if (key == "refs") {
    result["description"] =
        "Batch names mapped to UUIDs. Use $name in a change. See graph.describe topic batch.";
    result["maxProperties"] = 256;
    result["propertyNames"] = Object{{"pattern", "^[A-Za-z][A-Za-z0-9_]{0,62}$"}};
    result["additionalProperties"] = property("id", selection);
  }
  if (key == "policy")
    result["enum"] = Array{"default", "tested", "critical", "release"};
  if (key == "topic")
    result["enum"] = topics();
  if (key == "mode")
    result["enum"] = Array{"expressions",       "duplicates",  "callers", "capability",
                           "unused_parameters", "unreachable", "unused",  "impact"};
  if (key == "pattern")
    result["description"] =
        "Source expression with {bind: name} or {any: true} in operand positions. Holes may "
        "filter by type, operation, target or capability.";
  if (key == "overlap")
    result["enum"] = Array{"reject", "outermost", "innermost"};
  if (key == "verify")
    result["description"] = "Verify the candidate under launch policy before staging. "
                            "Defaults to true. Commit always enforces the policy.";
  if (key == "requires") {
    result["description"] = "Total Boolean precondition on arguments and immutable input. "
                            "Defaults to true. Its domain must be nonempty.";
    result["type"] = Array{"boolean", "array"};
  }
  if (key == "left_contracts" || key == "right_contracts") {
    result["description"] = "Contract UUIDs to prove and use in place of function bodies "
                            "on this side. Include only reachable boundaries.";
    result["items"] = property("id", selection);
    result["minItems"] = 1;
    result["maxItems"] = 256;
    result["uniqueItems"] = true;
  }
  if (key == "equivalence") {
    result["description"] = "Require proof before review or staging, even with verify false. "
                            "True checks every affected existing function. An object checks "
                            "only the selected roots. Defaults to false.";
    auto roots = property("roots", selection);
    roots["maxItems"] = 256;
    Object fields{{"roots", std::move(roots)},
                  {"left_contracts", property("left_contracts", selection)},
                  {"right_contracts", property("right_contracts", selection)}};
    result["oneOf"] =
        Array{Object{{"type", "boolean"}}, Object{{"type", "object"},
                                                  {"required", Array{"roots"}},
                                                  {"properties", std::move(fields)},
                                                  {"additionalProperties", false}}};
  }
  if (key == "expect")
    result["minimum"] = 1;
  if (key == "params") {
    result["maxItems"] = MaxParameters;
    result["description"] = "New order of old indices, numeric conversions {from,type}, or "
                            "new parameters {type,default}.";
    Object index{{"type", "integer"}, {"minimum", 0}, {"maximum", MaxParameters - 1}};
    result["items"] = Object{
        {"oneOf",
         Array{index,
               Object{{"type", "object"},
                      {"required", Array{"from", "type"}},
                      {"properties", Object{{"from", index}, {"type", Object{}}}},
                      {"additionalProperties", false}},
               Object{{"type", "object"},
                      {"required", Array{"type", "default"}},
                      {"properties", Object{{"type", Object{}}, {"default", Object{}}}},
                      {"additionalProperties", false}}}}};
  }
  if (key == "steps") {
    Array alternatives;
    for (const auto &step : steps()) {
      if (!selection.includes(step.name == "prune" ? "graph.remove" : "graph.mutate") ||
          (step.name == "extract" && !selection.includes("graph.create")))
        continue;
      Array required{"action"};
      Object fields{{"action", Object{{"const", step.name}}}};
      for (auto item : step.required) {
        required.emplace_back(item);
        fields.emplace(item, property(item, selection));
      }
      for (auto item : step.optional)
        fields.emplace(item, property(item, selection));
      Object schema{{"type", "object"},
                    {"description", step.description},
                    {"properties", std::move(fields)},
                    {"required", std::move(required)},
                    {"additionalProperties", false}};
      if (step.name == "replace" || step.name == "extract" || step.name == "inline") {
        schema["not"] = conflictingFields("id", "ids", "module");
        Object requiredScope{{"expression_id", Array{"id"}}};
        if (step.name != "inline") {
          requiredScope["if_revision"] = Array{"id"};
          Array selectors;
          for (auto key :
               {"pattern", "group", "operation", "target", "capability", "expression_id"})
            selectors.emplace_back(Object{{"required", Array{key}}});
          schema["anyOf"] = std::move(selectors);
        }
        schema["dependentRequired"] = std::move(requiredScope);
      }
      if (step.name == "signature")
        schema["anyOf"] = Array{Object{{"required", Array{"params"}}},
                                Object{{"required", Array{"result"}}}};
      alternatives.emplace_back(std::move(schema));
    }
    result["minItems"] = 1;
    result["maxItems"] = 32;
    result["items"] = Object{{"oneOf", std::move(alternatives)}};
  }
  if (key == "ids" || key == "roots") {
    result["items"] = property("id", selection);
    result["uniqueItems"] = true;
    result["minItems"] = 1;
    result["maxItems"] = 16384;
  }
  if (key == "min_count" || key == "min_size") {
    result["minimum"] = key == "min_size" ? 1 : 2;
    result["maximum"] = key == "min_size" ? MaxExpressionOperations : 1'000'000'000u;
  }
  if (key == "match")
    result["enum"] = Array{"text", "name", "id"};
  if (key == "suite")
    result["enum"] = Array{"unit", "integration", "property", "fuzz"};
  if (key == "predicate")
    result["description"] = "Boolean postcondition over [\"arg\",n] and [\"result\"].";
  if (key == "part")
    result["enum"] = Array{"domain", "violation"};
  if (key == "entry")
    result["description"] = "Protected public name from graph.exports, exclusive with id.";
  if (key == "live")
    result["description"] =
        "Allow real I/O using explicit launcher grants. Defaults to false.";
  if (key == "replay") {
    result["description"] = "Complete graphc.replay/1 or buffered graphc.replay/2 recording. "
                            "Never invokes a provider.";
    Object entry{{"type", "object"},
                 {"required", Array{"case", "name", "args", "result"}},
                 {"additionalProperties", false},
                 {"properties",
                  Object{{"case", Object{{"type", "integer"},
                                         {"minimum", 0},
                                         {"maximum", protocol::MaxCases - 1}}},
                         {"name", Object{{"type", "string"}, {"maxLength", 127}}},
                         {"args", Object{{"type", "array"}, {"maxItems", MaxParameters}}},
                         {"result", property("expected", selection)}}}};
    result["required"] = Array{"format", "capabilities", "calls"};
    result["additionalProperties"] = false;
    result["properties"] =
        Object{{"format", Object{{"enum", Array{ReplayFormat, BufferedReplayFormat}}}},
               {"capabilities", Object{{"type", "object"},
                                       {"minProperties", 1},
                                       {"maxProperties", MaxCapabilities}}},
               {"calls", Object{{"type", "array"},
                                {"maxItems", protocol::MaxCalls},
                                {"items", std::move(entry)}}}};
  }
  if (key == "expect_interface") {
    result["pattern"] = "^[a-f0-9]{64}$";
    result["description"] = "Pin public_interface from graph.exports when using entry.";
  }
  if (key == "emit")
    result["enum"] =
        Array{"object", "mlir",   "simd",   "llvm_ir", "gpu_mlir", "metal", "wgsl",
              "wasm",   "webgpu", "adreno", "cuda",    "rocm",     "qnn"};
  if (key == "device")
    result["enum"] =
        Array{"cpu", "metal", "metal_checked", "auto", "adreno", "cuda", "rocm", "qnn"};
  if (key == "if_plan")
    result["pattern"] = "^[a-f0-9]{64}$";
  if (key == "devices")
    result["items"] = Object{{"enum", Array{"host", "cpu", "metal", "metal_checked", "auto",
                                            "adreno", "cuda", "rocm", "qnn"}}};
  if (key == "triple") {
    result["enum"] = Target::triples();
    result["description"] = "Compilation target. Defaults to the session target.";
  }
  if (key == "query")
    result["enum"] = Array{"type_check",
                           "mlir",
                           "llvm_ir",
                           "compile",
                           "reproduce",
                           "run_test",
                           "verify_contract",
                           "verify_proof",
                           "smt",
                           "check_module",
                           "fixture",
                           "type_layout",
                           "tensor_layout",
                           "constant_value",
                           "gpu_mlir",
                           "metal",
                           "wgsl",
                           "adreno",
                           "cuda",
                           "rocm",
                           "qnn",
                           "specialization",
                           "check_optimization",
                           "profile_binding",
                           "check_derivative",
                           "wasm_object",
                           "wasm_bridge",
                           "wasm_link"};
  if (key == "query")
    for (auto analysis : Analyses)
      std::get<Array>(result.at("enum").data).emplace_back(analysis.query);
  if (key == "expected" || key == "state" || key == "event")
    result["type"] = Array{"boolean", "number", "array", "object", "string"};
  if (key == "data" || key == "input" || key == "expected_output") {
    result["description"] =
        key == "input"
            ? "Read-only byte snapshot, UTF-8 text, hex or graph.fixture reference."
            : "Exact bytes for a writer test. UTF-8 text, hex or graph.fixture reference.";
    if (key == "data")
      result["description"] = "At most 262144 decoded bytes, UTF-8 text or a hex object.";
    Array formats{
        Object{{"type", "string"}},
        Object{{"type", "object"},
               {"required", Array{"hex"}},
               {"additionalProperties", false},
               {"properties", Object{{"hex", Object{{"type", "string"},
                                                    {"pattern", "^([0-9a-fA-F]{2})*$"}}}}}}};
    if (key != "data")
      formats.emplace_back(
          Object{{"type", "object"},
                 {"required", Array{"fixture", "digest"}},
                 {"additionalProperties", false},
                 {"properties", Object{{"fixture", property("id", selection)},
                                       {"digest", property("digest", selection)}}}});
    result["oneOf"] = std::move(formats);
  }
  if (key == "stream") {
    Object limit{{"type", "integer"}, {"minimum", 0}, {"maximum", protocol::MaxStreamBytes}};
    result["properties"] = Object{
        {"chunk_bytes",
         Object{{"type", "integer"}, {"minimum", 1}, {"maximum", MaxInputBytes}}},
        {"input_limit", limit},
        {"output_limit", limit},
        {"lines", Object{{"type", "boolean"}}},
        {"fixtures",
         Object{{"type", "array"},
                {"maxItems", protocol::MaxStreamPages},
                {"items",
                 Object{{"type", "object"},
                        {"required", Array{"fixture", "digest"}},
                        {"properties", Object{{"fixture", property("id", selection)},
                                              {"digest", property("digest", selection)}}},
                        {"additionalProperties", false}}}}}};
    result["additionalProperties"] = false;
    result["description"] =
        "One worker across chunks. With lines=true split only after LF. Supply input, "
        "input_digest or ordered fixtures. See graph.describe topic memory.";
  }
  if (key == "inputs") {
    result["minItems"] = 1;
    result["maxItems"] = 256;
    result["items"] = Object{{"type", "array"}, {"maxItems", MaxParameters}};
  }
  if (key == "path")
    result["description"] = "Expression path within this revision, e.g. /1/2 or empty for "
                            "root. Use paths from graph.expressions.";
  if (key == "expression_id")
    result["description"] = "Stable UUID from graph.expressions in this function. "
                            "Use instead of path.";
  if (key == "site") {
    result["minimum"] = 1;
    result["maximum"] = MaxExpressionOperations;
    result["description"] =
        "One-based guard site from a native diagnostic for this revision.";
  }
  if (key == "depth") {
    result["minimum"] = 0;
    result["maximum"] = MaxExpressionDepth;
  }
  if (key == "edits") {
    result["minItems"] = 1;
    result["maxItems"] = 256;
    result["items"] =
        Object{{"type", "object"},
               {"required", Array{"body"}},
               {"oneOf", expressionSelectors()},
               {"additionalProperties", false},
               {"properties", Object{{"path", property("path", selection)},
                                     {"expression_id", property("expression_id", selection)},
                                     {"body", property("body", selection)}}}};
  }
  if (key == "body")
    result["description"] =
        "Number, Boolean or prefix operation such as [\"add\",[\"arg\",0],1].";
  if (key == "changes") {
    Array actions;
    for (auto action : BatchActions)
      if (selection.includes(action))
        actions.emplace_back(action);
    result["minItems"] = 1;
    result["maxItems"] = 256;
    result["items"] =
        Object{{"type", "object"},
               {"required", Array{"op", "args"}},
               {"properties", Object{{"op", Object{{"enum", std::move(actions)}}},
                                     {"args", Object{{"type", "object"}}}}},
               {"additionalProperties", false}};
  }
  return result;
}
} // namespace

const std::vector<Method> &methods() {
  static const Fields semantic = view(
      {"id",         "request",        "requests",        "verbose",     "text",
       "capability", "input",          "params",          "output",      "requires",
       "ensures",    "properties",     "effects",         "constraints", "target",
       "features",   "evidence",       "evidence_policy", "objectives",  "required_effects",
       "external",   "trust_external", "memory_bytes",    "generic",     "bindings",
       "sizes"},
      true);
  static const std::vector<Method> methods{
      {"stdlib.coverage",
       "Audit public export contracts, current proof gaps, tests and external assumptions.",
       {},
       view({"id", "capability", "request", "requests", "verbose"}, true)},
      {"stdlib.search",
       "Rank capabilities using terms or descriptions. Text only guides retrieval.",
       {},
       semantic},
      {"stdlib.find",
       "Discover implementations by type, formal guarantees, effects, resources and target.",
       {},
       semantic},
      {"stdlib.describe",
       "Inspect the five independent semantic graph identities for an implementation.",
       {},
       semantic},
      {"stdlib.get_contract",
       "Read a typed precondition and postcondition. Null denotes an unproved result.",
       {},
       semantic},
      {"stdlib.get_implementations",
       "List strategies, targets and limitations for a capability or a semantic query.",
       {},
       semantic},
      {"stdlib.get_generics",
       "List direct generic declarations and the checked theorem behind each one.",
       {},
       semantic},
      {"stdlib.generalize",
       "Propose a checked generic declaration for an existing local implementation.",
       {},
       semantic},
      {"stdlib.get_evidence",
       "Inspect ordinary cached verification artifacts. Set request.verify to run missing "
       "checks.",
       {},
       semantic},
      {"stdlib.get_assumptions",
       "Read domain restrictions, permission requirements and external trust assumptions.",
       {},
       semantic},
      {"stdlib.get_counterexamples",
       "Inspect reusable counterexamples or test a law. Set request.retain to propose "
       "a local challenge record for a refuted law.",
       {},
       semantic},
      {"stdlib.check_compatibility",
       "Check precondition coverage and postcondition implication with precise "
       "incompatibilities.",
       {},
       semantic},
      {"stdlib.plan",
       "Resolve a checked contract, then attempt proof-guided synthesis only for missing "
       "pure scalar steps. Requires an example to synthesize. Set request.construction."
       "max_generated to zero for reuse only.",
       {},
       semantic},
      {"stdlib.compose",
       "Plan a bounded typed pipeline and return proposed graph.batch inputs and unresolved "
       "obligations.",
       {},
       semantic},
      {"stdlib.specialize",
       "Instantiate a typed request for a target or replay a pinned resolution without "
       "reselection.",
       {},
       semantic},
      {"stdlib.select_implementation",
       "Select only a compatible implementation under mandatory constraints and preferences.",
       {},
       semantic},
      {"stdlib.estimate_resources",
       "Distinguish static bounds from estimates, measurements and unknown costs.",
       {},
       semantic},
      {"stdlib.explain_selection",
       "Explain selection costs, eligibility checks and unsatisfied requirements.",
       {},
       semantic},
      {"stdlib.compare_implementations",
       "Compare two implementation IDs in request.ids, including contract subsumption in "
       "both directions.",
       {},
       semantic},
      {"stdlib.find_missing_capabilities",
       "Identify unresolved requirements and repeated graph patterns for possible "
       "generalization.",
       {},
       semantic},
      {"stdlib.propose",
       "Verify a proposed local binding and prepare registration under specification "
       "authority.",
       {},
       semantic},
      {"graph.describe",
       "Discover node payloads, expression grammar, policy or a ready-to-stage example.",
       {},
       {"topic"}},
      {"graph.workflow",
       "Choose a pinned workflow for discovery, specification, implementation, repair, "
       "change impact, verification, optimization or release planning. Authoring returns "
       "a draft preview.",
       {"intent"},
       {"tx", "snapshot", "revision", "id", "request", "examples", "changes", "refs",
        "limit"}},
      {"graph.context",
       "Page through a pinned task context under an inclusive MCP response budget.",
       {"snapshot", "task", "budget", "tokenizer"},
       {"ids", "include_bodies", "cursor", "attempt"}},
      {"graph.requirements",
       "Read the trusted publication policy and page through subject requirements, "
       "pinned obligations and analysis rules. Use id for the rules on a single UUID.",
       {},
       {"id", "limit", "offset"}},
      {"graph.begin",
       "Open an isolated transaction. Use its tx until commit, abort or server exit.",
       {},
       {"branch", "claims"}},
      {"graph.claim",
       "Claim a bounded function assignment on a pinned branch head.",
       {"id", "owner", "if_base", "request_id", "ttl_ms"},
       {"branch"}},
      {"graph.claim_renew",
       "Renew an unexpired claim with its existing fence.",
       {"id", "owner", "claim", "request_id", "ttl_ms"},
       {"branch"}},
      {"graph.claim_release",
       "Release an assignment using its current fence.",
       {"id", "owner", "claim"},
       {"branch"}},
      {"graph.work",
       "Find independent work and current assignments for pinned function IDs.",
       {"snapshot", "ids"},
       {"work_branch"}},
      {"graph.abort", "Discard a draft.", {"tx"}, {}},
      {"graph.packages",
       "List installed packages and exported function UUIDs. Use verbose for interfaces "
       "and imports, include_lock for the exact portable lock.",
       {},
       view({"name", "verbose", "include_lock"}, true)},
      {"graph.package_catalog",
       "Page through releases trusted by the launcher. Filter by package name.",
       {},
       {"name", "limit", "offset"}},
      {"graph.app_init",
       "Create a command, service or checked tasks project in the launcher directory. Set "
       "checked for "
       "graphc.app/2 obligation checks. Requires specification access. Existing project "
       "sources are preserved.",
       {"template"},
       {"name", "checked"}},
      {"graph.app_add",
       "Review adding package name to version range pairs to this application. Repeat with "
       "if_review and specification access to install the verified solution.",
       {"packages"},
       {"preview", "if_review", "include_lock", "verbose"}},
      {"graph.app_obligations",
       "Inspect checked application obligations and outstanding discharge operations without "
       "installing or linking.",
       {},
       {"locked", "verbose"}},
      {"graph.app_preview",
       "Resolve source imports, test the application and preview installation or build. "
       "Inspect operations, release pins and native assumptions before applying. Use "
       "wasm=true or webgpu=true for a browser review.",
       {},
       {"locked", "include_lock", "verbose", "wasm", "webgpu", "mutation_testing"}},
      {"graph.app_install",
       "Verify and install the application sources and exact dependencies into the project "
       "store. Requires specification access.",
       {},
       {"if_review", "locked", "include_lock", "verbose", "mutation_testing"}},
      {"graph.app_test",
       "Check an application in a detached graph. Never loads a native adapter or opens a "
       "listener.",
       {},
       {"locked", "include_lock", "verbose", "mutation_testing"}},
      {"graph.app_build",
       "Verify, install and build a standalone executable in a private directory. Requires "
       "specification access. Only the launcher may supply native objects. Set wasm=true for "
       "a browser directory or webgpu=true for a checked browser kernel. Set reproducible "
       "for a locked, cache-disabled native build receipt, or verify_build to compare a "
       "receipt.",
       {},
       {"if_review", "locked", "include_lock", "verbose", "wasm", "webgpu",
        "mutation_testing", "reproducible", "verify_build"}},
      {"graph.app_run",
       "Verify, then run a command or one service step in the worker. Use args, input and "
       "replay for deterministic execution. No native adapters or listeners.",
       {},
       {"args", "input", "replay", "locked", "if_review", "verbose"}},
      {"graph.package_init",
       "Scaffold a new member with a tested function and contract in the launcher workspace. "
       "Requires specification access. Existing files are preserved.",
       {"name"},
       {"version"}},
      {"graph.package_preview",
       "Verify local packages and preview a build without selecting a release. Omit member "
       "to obtain the review for graph.package_build.",
       {},
       {"member", "include_lock", "verbose", "mutation_testing"}},
      {"graph.package_build",
       "Verify workspace members and produce a local catalog and portable lock. "
       "Use locked for exact reproduction or if_review for a full preview digest. "
       "Requires specification access. Does not install or publish.",
       {},
       {"if_review", "locked", "include_lock", "verbose", "mutation_testing"}},
      {"graph.package_test",
       "Verify the workspace or one member and its dependency closure. No catalog changes.",
       {},
       {"member", "include_lock", "verbose", "mutation_testing"}},
      {"graph.package_add",
       "Preview adding a dependency to a member or the workspace root. Range defaults to *. "
       "Repeat with if_review and specification access to apply.",
       {"dependency"},
       {"member", "range", "if_review", "include_lock", "verbose", "mutation_testing"}},
      {"graph.package_upgrade",
       "Preview updated workspace pins from the launcher's local catalog. Optionally edit "
       "a dependency range. Repeat with if_review and specification access to apply.",
       {},
       {"dependency", "member", "range", "if_review", "include_lock", "verbose",
        "mutation_testing"}},
      {"graph.package_audit",
       "Reverify source, lock, adapter pins and selected catalog. Inspect declared trust "
       "boundaries without running adapters.",
       {},
       {"include_lock", "verbose", "mutation_testing"}},
      {"graph.package_resolve",
       "Resolve a manifest against trusted releases, or validate an exact lock.",
       {},
       {"manifest", "lock"}},
      {"graph.package_install",
       "Preview installation from a manifest or exact lock. To stage supply tx and "
       "preview=false. "
       "Requires specification access. Existing pins stay fixed.",
       {},
       {"tx", "branch", "manifest", "lock", "if_base", "if_review", "preview"}},
      {"graph.package_update",
       "Preview a checked dependency upgrade. Optionally replace the root manifest or supply "
       "a lock. To stage supply tx and preview=false. Requires specification access.",
       {},
       {"tx", "branch", "manifest", "lock", "if_base", "if_review", "preview"}},
      {"graph.query",
       "Inspect one node. Optional fields include body, tasks, interface, "
       "resolved_interface, "
       "layout, resolved_layout, effects, capabilities, resolved_capabilities, replay, "
       "payload, "
       "dependencies, obligations, metadata and fingerprints.",
       {"id"},
       view({"fields"}),
       SnapshotAccess::Single},
      {"graph.exports",
       "List protected public names and function IDs. Filter by module UUID or exact name. "
       "Use verbose for signatures, effects and contract pins.",
       {},
       view({"module", "name", "verbose"}, true)},
      {"graph.component",
       "Preview the functions and attached obligations that travel with one export module. "
       "Optional kind filter. The component digest covers the entire selection.",
       {"module"},
       view({"kind"}, true)},
      {"graph.expressions",
       "List typed expressions with stable IDs and current paths. Filter by operation or "
       "call or const target. Select a subtree by expression_id, path or native site. "
       "Use verbose for its body and scope.",
       {"id"},
       view({"operation", "target", "path", "expression_id", "site", "depth", "verbose"},
            true)},
      {"graph.find",
       "Find typed expressions across functions using patterns, operation or call target. "
       "Group duplicates, trace callers or capability use, inspect impact and locate unused "
       "declarations.",
       {},
       view({"mode", "pattern", "operation", "target", "type", "capability", "group", "ids",
             "id", "module", "expression_id", "min_size", "min_count", "roots", "verbose"},
            true)},
      {"graph.search",
       "Find a name substring or UUID prefix in text. Use match name for exact names, "
       "match id for UUID prefixes only. Optional kind filter.",
       {},
       view({"text", "kind", "match"}, true),
       SnapshotAccess::Single},
      {"graph.dependencies", "List direct typed dependencies.", {"id"}, view({}, true)},
      {"graph.dependents",
       "List reverse dependencies and attached obligations.",
       {"id"},
       view({}, true)},
      {"graph.impact",
       "Preview transitive dependents of a potential change, conservatively.",
       {"id"},
       view({}, true)},
      {"graph.create",
       "Stage a node. Function payload has interface {params,result}, effects and body. "
       "Pure entry points can declare tasks in place of body. Declare external calls in "
       "capabilities. See graph.describe topics types, tasks, capabilities and constant. "
       "Omit id to generate one.",
       {"tx", "kind", "payload"},
       {"id", "name", "metadata", "dependencies"}},
      {"graph.mutate",
       "Replace body, payload or metadata. For local changes supply if_revision and edits "
       "with body and either expression_id or path from graph.expressions.",
       {"tx", "id"},
       {"if_revision", "body", "payload", "metadata", "name", "dependencies", "edits"}},
      {"graph.extract",
       "Move an expression selected by expression_id or path into a new function, "
       "capturing parameters and locals. "
       "Use preview to check the change without staging it. Adds a call and may require "
       "revised contract assumptions.",
       {"tx", "id", "if_revision", "name"},
       {"path", "expression_id", "helper_id", "preview"}},
      {"graph.remove",
       "Stage removal. Protected specifications require server permission.",
       {"tx", "id"},
       {"if_revision"}},
      {"graph.add_test",
       "Unit (default) and integration tests take args and expected. Property and fuzz "
       "tests take seed and cases. A property also requires a predicate. Include input for "
       "the input effect. Writers require expected_output for unit and integration tests. "
       "External calls require replay.",
       {"tx", "subject"},
       {"id", "name", "metadata", "suite", "args", "expected", "seed", "cases", "predicate",
        "input", "expected_output", "replay"}},
      {"graph.preview",
       "Check a batch against a draft or branch without staging it. Returns a semantic diff, "
       "compilation candidates and changes to known evidence. Use graph.stage_review or "
       "send the changes again with if_review in graph.batch.",
       {"changes"},
       {"tx", "branch", "if_base", "if_review", "refs", "limit", "offset"}},
      {"graph.refactor",
       "Preview and verify ordered graph refactorings, with a paged diff and transitive "
       "impact. "
       "Use graph.stage_review or replay with tx, preview false and if_review. Commit "
       "separately.",
       {"steps"},
       {"tx", "branch", "if_base", "if_review", "preview", "verify", "equivalence",
        "summary_only", "limit", "offset"}},
      {"graph.batch",
       "Stage up to 256 changes atomically. Use an array of {op,args} and omit tx in each "
       "entry. A create or add_test ID $name declares a batch reference. If the launcher "
       "requires proofs at staging, inspect proof_gate.failure on rejection.",
       {"tx", "changes"},
       {"if_review", "refs", "summary_only"}},
      {"graph.stage_review",
       "Stage the latest preview in this session using its review digest. Requires a "
       "matching draft. Rechecks the batch, refactoring or package plan. Commit separately.",
       {"tx", "review"},
       {}},
      {"graph.verify",
       "Resolve a policy on the whole view or on one module. Use id to check a single "
       "function, type, typed constant or obligation. "
       "On ok:false, inspect results for failed or unproved obligations (details includes "
       "test arguments and expected/actual or a counterexample where available). "
       "Diagnostics are separate. Use verbose to include successful results. Set "
       "mutation_testing=false to skip automatic mutation testing.",
       {},
       view({"id", "module", "policy", "verbose", "mutation_testing"}, true)},
      {"graph.verify_stage",
       "Check or inspect a stage of verification pinned to an exact revision.",
       {"stage", "revision"},
       {"tx", "snapshot", "id", "run", "verbose", "limit", "offset"}},
      {"graph.budget",
       "Inspect engineering budgets and their revision-bound observations.",
       {"id"},
       view({"request", "verbose", "observe"})},
      {"graph.experiment",
       "Advance or inspect an operator-enabled, bounded optimization experiment.",
       {"action"},
       {"id", "snapshot", "budget_id", "attempt", "candidate", "timeout_ms"}},
      {"graph.discover_invariants",
       "Discover and prove loop checkpoints or result facts for a function or contract. "
       "Inspect proposals before staging them. See topic invariants.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.validate_translation",
       "Compare graph semantics against LLVM IR by default. Use request.stage backend to "
       "check the CPU object too, program to validate all reachable CPU entries, wasm for "
       "linked browser code, metal_checked or webgpu for guarded device source. "
       "See topic translation.",
       {"id"},
       view({"request", "triple", "verbose"}, true)},
      {"graph.verify_temporal",
       "Check invariants, responses and recurring progress over typed event transitions. "
       "Return replayable safety failures or a repeating event cycle. See topic temporal.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.release_plan",
       "Review an immutable program, operator policy, evidence and executable object set. "
       "No signing or deployment authority. See topic release.",
       {"id"},
       {"branch", "snapshot", "verbose"}},
      {"graph.adapter_plan",
       "Pin a checked replay test for a supervised native command probe. No live execution. "
       "See topic adapter_conformance.",
       {"id"},
       view({"verbose"})},
      {"graph.information_flow",
       "Check an entry policy against helper calls and pinned classified package exports. "
       "See topic information_flow.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.verify_crash_consistency",
       "Check executable write and recovery plans against an atomic, durable update under "
       "power loss and torn writes.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.verify_transactions",
       "Explore concurrent snapshots, commits, aborts, crashes and lost replies. Check "
       "serializability at commit and at-most-once effects. See topic transactions.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.verify_distributed",
       "Explore retries, packet reordering, losses and duplicate delivery against an "
       "exactly-once reference transition and optional replica agreement.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.check_certificate",
       "Check a portable proof against the contract and implementation closure in this "
       "snapshot without solving.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.certificate",
       "Pin or derive a portable proof for a contract. The standalone checker validates "
       "local decision steps without a solver.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.verify_behavior",
       "Prove a typed postcondition across calls, byte streams and arbitrary inline host "
       "replies. See topic behavior for observable call order, counts, arguments and "
       "results.",
       {"id", "request"},
       view({"verbose"})},
      {"graph.adequacy",
       "Check a contract for empty domains, missing or ambiguous outputs and unmet intent. "
       "Or use a function id with request.ensures. See topic adequacy.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.tensor_plan",
       "Specialize a committed tensor graph to input shapes. Review placement, strides, "
       "grids and object pins before graph.execute. See topic tensor.",
       {"id"},
       {"branch", "snapshot", "shapes", "device", "devices", "if_plan", "verbose"}},
      {"graph.async_start",
       "Start a committed, checked graphc.async/1 task tree on isolated workers. "
       "Supply the environment node id and typed initial state. See topic async.",
       {"id", "state"},
       {"branch", "snapshot", "verbose"}},
      {"graph.async_status",
       "Inspect a running task group without consuming messages.",
       {"instance"},
       {}},
      {"graph.async_send",
       "Enqueue a typed external event at the root, returning accepted=false when full.",
       {"instance", "sequence", "event"},
       {}},
      {"graph.async_poll",
       "Drain emitted messages and inspect completion. Optional wait_ms (0..10000) and "
       "limit.",
       {"instance", "sequence"},
       {"wait_ms", "limit"}},
      {"graph.async_close",
       "Cancel outstanding work, reap workers and close one instance.",
       {"instance", "sequence"},
       {}},
      {"graph.live_start",
       "Activate a verified committed (Event, State) -> {action, state} function. Provide "
       "typed state and optionally a pure state_check UUID. See topic live.",
       {"id", "state"},
       {"state_check", "branch", "snapshot", "verbose", "checkpoint"}},
      {"graph.live_checkpoint",
       "Attach a new durable journal name to an active session. Requires --live-store.",
       {"instance", "generation", "sequence", "checkpoint"},
       {}},
      {"graph.live_resume",
       "Reverify and recover the last committed checkpoint. Explicit rebind requires "
       "if_head.",
       {"checkpoint"},
       {"if_head", "snapshot", "rebind", "verbose"}},
      {"graph.live_history",
       "Read checkpoint metadata newest first, optionally starting at serial from.",
       {"checkpoint"},
       {"from", "limit"}},
      {"graph.live_receipt",
       "Recover a committed response without executing it. Optionally compare event and "
       "input.",
       {"instance", "request_id"},
       {"event", "input"}},
      {"graph.live_status",
       "Inspect the current generation, state and next sequence for one live instance.",
       {"instance"},
       {}},
      {"graph.live_step",
       "Run one event in a worker. Supply the returned generation and sequence. A guard or "
       "failed post-state check discards all changes.",
       {"instance", "generation", "sequence", "event"},
       {"input", "verbose", "request_id"}},
      {"graph.reload",
       "Verify and activate a committed generation between events. Preserve the state or use "
       "a pure migration UUID. Use preview and if_review for an explicit handoff.",
       {"instance", "generation", "sequence"},
       {"id", "state_check", "migration", "branch", "snapshot", "preview", "if_review",
        "verbose"}},
      {"graph.live_stop",
       "Close an instance and return the final state.",
       {"instance", "generation", "sequence"},
       {"verbose"}},
      {"graph.profile",
       "Measure pure inputs in a worker. Optional request.discover, candidates, argument, "
       "specialize, "
       "minimum_percent and repetitions. See topic pgo. Returns empirical samples.",
       {"id", "inputs"},
       view({"request", "verbose"})},
      {"graph.tune",
       "Propose a verified optimization. An id alone profiles two batches from direct "
       "pure-function tests. Discovers alternatives unless measure.candidates is set or "
       "measure.discover is false. Or provide request.windows, profiles or rollback. Pin "
       "if_revision after adoption.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.optimize",
       "Resolve a profile without remeasuring. Supply request.profile and optional digest, "
       "objective and minimum_gain_percent. Only proven replacements produce changes.",
       {"id", "request"},
       view({"verbose"})},
      {"graph.synthesize_spec",
       "Infer and verify a total relation for an implementation, optionally constrained by "
       "request.intent. Returns a separate contract for review.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.generalize",
       "Lift different literals of tested request.subjects to parameters. Prove a common "
       "contract and equivalence at every binding. Optional replace, bind_contracts and "
       "intent.",
       {"request"},
       view({"verbose"})},
      {"graph.repair",
       "Propose a verified implementation edit from concrete contract counterexamples. "
       "Optional request.path or expression_id, candidates, attempts, edits (1 or 2).",
       {"id"},
       view({"request", "verbose"})},
      {"graph.mutation_test",
       "Run existing tests against bounded mutations of a pure function. Set "
       "request.generate to propose regression tests, or stage with tx to add them to a "
       "draft. See graph.describe topic test.",
       {"id"},
       view({"request", "stage", "verbose"})},
      {"graph.differentiate",
       "Derive forward or reverse gradients, partials and Jacobian products (JVP or VJP). "
       "Returns ordinary graph changes. See graph.describe topic differentiation.",
       {"id"},
       view({"request", "verbose"})},
      {"graph.instantiate",
       "Check a template and concrete semantic bindings. Returns graph changes only when all "
       "required callback laws are proven. See graph.describe topic generics.",
       {"id", "bindings"},
       view({"verbose"})},
      {"graph.equivalence",
       "Compare a function id to target in the selected view. Supply from for a historical "
       "left side. Omit target to compare the same UUID from that commit or the draft base. "
       "Checks returns, first guard and output bytes. Only proven sets ok.",
       {"id"},
       view({"target", "from", "requires", "left_contracts", "right_contracts", "verbose"})},
      {"graph.smt",
       "Render one contract or proof request as SMT-LIB. Select part domain or violation "
       "and a byte offset for text. Rendering never verifies the contract or assumptions.",
       {"id"},
       view({"part", "offset", "verbose"})},
      {"graph.evidence",
       "Inspect cached evidence for a function or obligation without running checks. "
       "Compare with from or the draft base to see stale evidence.",
       {"id"},
       view({"from", "verbose"}, true)},
      {"graph.explain",
       "Inspect cached inputs, origin and the first unmatched read. Defaults to compilation "
       "or the node's obligation. Runs no query bodies.",
       {"id"},
       view({"query", "triple", "verbose", "request"}, true)},
      {"graph.counterexamples",
       "List failed observations and solver witnesses, optionally for one subject or "
       "obligation.",
       {},
       view({"id"}, true)},
      {"graph.compile",
       "Compile one function and its dependencies or all functions. Return object hashes "
       "and task schedule identities. Use emit=simd for automatic CPU packing diagnostics. "
       "For one id or public entry also accept mlir, llvm_ir, "
       "gpu_mlir, metal, wgsl, wasm, webgpu, adreno, cuda, rocm or qnn. Tensor ids accept "
       "wasm "
       "or webgpu with concrete shapes.",
       {},
       view({"id", "entry", "expect_interface", "emit", "triple", "verbose", "shapes"},
            true)},
      {"graph.input",
       "Stage a session input from bytes (total size) and data (first chunk). Continue with "
       "upload, offset and data. Or reuse output_digest from graph.execute. Optionally pin "
       "expect_digest at the start. Only a completed input replaces the prior input.",
       {},
       {"bytes", "data", "upload", "offset", "expect_digest", "output_digest"}},
      {"graph.fixture",
       "Persist a completed graph.input in a draft. Use its reference as input or "
       "expected_output. Archives and signed test caches can contain the bytes.",
       {"tx", "input_digest"},
       {"id", "name", "metadata"}},
      {"graph.execute",
       "Run one args array or 1..256 inputs (arrays of arguments) in one bounded worker. "
       "Choose id or a public entry. Writers include output or outputs. Use graph.output for "
       "further bytes. Supply input inline or input_digest from graph.input. External calls "
       "require replay or live=true with host grants. Live calls can have side effects. "
       "Use stream with one initial state and input or ordered stream.fixtures for chunked "
       "I/O. For pure row kernels choose metal, metal_checked, adreno, cuda, rocm or qnn. "
       "For a tensor id use "
       "args with dense shapes and values. Pin with if_plan. See topics gpu and tensor.",
       {},
       view({"id", "entry", "expect_interface", "args", "inputs", "input", "input_digest",
             "live", "replay", "memory_bytes", "stream", "verbose", "device", "devices",
             "if_plan"})},
      {"graph.output",
       "Retrieve up to 32768 bytes by digest from the latest execution or successful live "
       "step. Data is UTF-8 or a hex object.",
       {"digest"},
       {"offset"}},
      {"graph.diff",
       "Compare a draft with its base or a view with a from snapshot. Probe cached evidence "
       "without executing work. Supply a function id for a page of changed expression "
       "occurrences instead of the graph summary.",
       {},
       view({"from", "id"}, true),
       SnapshotAccess::ExpressionDiff},
      {"graph.commit",
       "Verify and publish the draft if the branch head is unchanged. Failed checks keep the "
       "draft open. On ok:false, inspect results for failed or unproved obligations and "
       "diagnostics for separate errors; an empty diagnostics array does not imply success. "
       "Repair the implementation and retry without weakening the obligations. Set "
       "mutation_testing=false to skip automatic mutation testing.",
       {"tx"},
       {"mutation_testing"}},
      {"graph.branch",
       "Create a branch from a committed branch or snapshot.",
       {"name"},
       {"branch", "snapshot"}},
      {"graph.branches",
       "List branch names, current commit numbers and snapshot digests in name order.",
       {},
       {"limit", "offset"}},
      {"graph.history",
       "List first-parent commits newest first. Supply id for its changed bindings only. "
       "Use verbose for the selected head's merge parents. Pin a snapshot for paging.",
       {},
       {"id", "branch", "snapshot", "limit", "offset", "verbose"}},
      {"graph.merge",
       "Stage a three-way merge, combining independent expression edits within functions. "
       "Use if_source to pin a source commit. Conflicts leave the draft unchanged.",
       {"tx", "source"},
       {"if_source"}},
      {"graph.merge_preview",
       "Compute the pinned reviewed merge without changing the target draft.",
       {"tx", "source", "if_source", "if_base", "if_target"},
       {}},
      {"graph.merge_reviewed",
       "Stage a reviewed, exactly pinned merge into a draft.",
       {"tx", "source", "if_source", "if_base", "if_target", "if_review"},
       {}}};
  return methods;
}

static void checkFields(const Method &entry, const Value &args, bool step) {
  for (auto key : entry.required)
    args.at(key);
  for (const auto &[key, value] : args.object()) {
    if (step && key == "action")
      continue;
    if (std::ranges::find(entry.required, key) == entry.required.end() &&
        std::ranges::find(entry.optional, key) == entry.optional.end()) {
      std::string fields = step ? "action" : "";
      for (const auto *group : {&entry.required, &entry.optional})
        for (auto field : *group) {
          if (!fields.empty())
            fields += ", ";
          fields += field;
        }
      throw Error("field", "unexpected argument '" + key +
                               "'; valid fields: " + (fields.empty() ? "(none)" : fields));
    }
    if (!matches(value, entry.name == "graph.verify_stage" && key == "stage"
                            ? "string"
                            : fieldType(key)))
      throw Error("type", "invalid argument '" + key + "'");
  }
}

void validateStep(const Value &step) {
  const auto &action = step.at("action").string();
  auto entry = std::ranges::find(steps(), action, &Method::name);
  if (entry == steps().end())
    throw Error("operation", "unknown refactoring '" + action + "'");
  checkFields(*entry, step, true);
  if (step.find("if_revision") && action != "inline" && !step.find("id"))
    throw Error("field", "if_revision requires a function id");
  if (auto *expect = step.find("expect"); expect && expect->integer() < 1)
    throw Error("range", "expect must be positive");
}

void validate(std::string_view op, const Value &args) {
  auto entry = std::ranges::find(methods(), op, &Method::name);
  if (entry == methods().end())
    throw Error("operation", "unknown graph operation '" + std::string(op) + "'");
  checkFields(*entry, args, false);
  if ((op == "graph.package_resolve" || op == "graph.package_install") &&
      !args.find("manifest") && !args.find("lock"))
    throw Error("field", "supply a package manifest or a lockfile");
  if (op == "graph.equivalence") {
    if (!args.find("target") && !args.find("from") && !args.find("tx"))
      throw Error("field", "supply target, from or tx for comparison");
    if (auto *from = args.find("from"); from && from->integer() < 1)
      throw Error("range", "expected a positive from commit");
  }
  if (const auto *gate = args.find("equivalence");
      gate && !std::holds_alternative<bool>(gate->data)) {
    checkFields({"equivalence", "", {"roots"}, {"left_contracts", "right_contracts"}}, *gate,
                false);
  }
  if (args.find("module") && args.find("id"))
    throw Error("field", "module and id are exclusive");
  if (args.find("entry") && args.find("id"))
    throw Error("field", "entry and id are exclusive");
  if (args.find("input") && args.find("input_digest"))
    throw Error("field", "input and input_digest are exclusive");
  if (args.find("replay") && flag(args, "live"))
    throw Error("field", "live calls and replay are exclusive");
  if (args.find("expect_interface") && !args.find("entry"))
    throw Error("field", "expect_interface requires entry");
  if (op == "graph.execute" && !args.find("entry") && !args.find("id"))
    throw Error("field", "choose id or entry");
  if (op == "graph.extract" || op == "graph.expressions") {
    auto selectors =
        int(args.find("path") != nullptr) + int(args.find("expression_id") != nullptr);
    if (op == "graph.extract" && selectors != 1)
      throw Error("field", "choose exactly one of path and expression_id");
    if (selectors + int(args.find("site") != nullptr) > 1)
      throw Error("field", "choose at most one of path, expression_id and site");
  }
  if (int(args.find("branch") != nullptr) + int(args.find("snapshot") != nullptr) +
          int(args.find("tx") != nullptr) >
      1)
    throw Error("view", "choose exactly one of tx, branch and snapshot");
  if (auto *limit = args.find("limit");
      limit && (limit->integer() < 1 || limit->integer() > 100))
    throw Error("range", "limit must be 1..100");
  if (auto *offset = args.find("offset"); offset && offset->integer() < 0)
    throw Error("range", "negative offset");
  if (auto *base = args.find("if_base"); base && base->integer() < 1)
    throw Error("range", "expected a positive base commit");
  if (auto *source = args.find("if_source"); source && source->integer() < 1)
    throw Error("range", "expected a positive source commit");
}

// A few field names are shared with execution and signature migration.
// Their semantic search schemas describe type patterns and assumptions.
static void semanticFields(Object &fields, std::string_view op) {
  Object uuid{{"type", "string"}, {"format", "uuid"}};
  if (op == "stdlib.coverage") {
    Object extra;
    extra["root"] = uuid;
    extra["package"] = Object{{"type", "string"}};
    extra["include_transitive"] = Object{{"type", "boolean"}};
    extra["verify"] = Object{{"type", "boolean"},
                             {"description", "Check contracts only. Tests stay read-only."}};
    extra["gap"] = Object{{"enum", Array{"contract", "proof", "tests", "external", "index"}}};
    extra["id"] = uuid;
    extra["capability"] = Object{{"type", "string"}};
    fields["request"] = Object{{"type", "object"},
                               {"additionalProperties", false},
                               {"properties", std::move(extra)}};
    fields["requests"] = Object{{"type", "array"},
                                {"minItems", 1},
                                {"maxItems", 8},
                                {"items", Object{{"$ref", "#/properties/request"}}}};
    return;
  }
  Object terms{{"type", "array"}, {"items", Object{{"type", "string"}}}, {"maxItems", 32}};
  for (auto name : {"properties", "features", "evidence", "objectives"})
    fields[name] = terms;
  auto sites = terms;
  sites["description"] =
      "Require these operation sites in the typed closure. Execution may be conditional.";
  fields["required_effects"] = std::move(sites);
  fields["external"] =
      Object{{"enum", Array{"live", "native", "replay"}},
             {"description", "Choose a granted worker provider, a standalone native binding "
                             "or a deterministic recording."}};
  fields["generic"] = uuid;
  fields["bindings"] =
      Object{{"type", "object"},
             {"description", "Concrete T and optional N for a selected generic UUID."}};
  fields["input"] = Object{{"description", "A single GraphC type. Exclusive with params."}};
  fields["params"] = Object{
      {"type", "array"},
      {"maxItems", MaxParameters},
      {"description", "Ordered GraphC input type patterns. Repeated $T binds one type."}};
  fields["output"] = Object{{"description", "GraphC result type pattern."}};
  fields["target"] =
      Object{{"type", "string"},
             {"description", "native, arm64, x86_64 or a supported target triple"}};
  fields["requires"] = Object{{"type", Array{"boolean", "array"}},
                              {"description", "Typed precondition over arguments."}};
  fields["ensures"] = Object{{"type", Array{"boolean", "array"}},
                             {"description", "Typed postcondition or list of named laws."}};
  auto allowed = terms;
  allowed["maxItems"] = 64;
  fields["effects"] =
      Object{{"oneOf", Array{allowed, Object{{"enum", Array{"pure", "none"}}}}},
             {"description", "Allowlist of effects. Use [] for purity."}};
  fields["constraints"] =
      Object{{"type", "object"},
             {"maxProperties", 32},
             {"description", "Mandatory bounds and numerical requirements."}};
  fields["sizes"] = Object{
      {"type", "object"},
      {"minProperties", 1},
      {"additionalProperties", false},
      {"description", "Invocation domain. Limit input_bytes and argument lengths or "
                      "nonnegative i64 values. Use null for unconstrained parameters."},
      {"properties",
       Object{{"input_bytes",
               Object{{"type", "integer"}, {"minimum", 0}, {"maximum", MaxInputBytes}}},
              {"arguments", Object{{"type", "array"},
                                   {"maxItems", MaxParameters},
                                   {"items", Object{{"type", Array{"integer", "null"}},
                                                    {"minimum", 0},
                                                    {"maximum", MaxIterations}}}}}}}};
  fields["memory_bytes"] = Object{
      {"type", "integer"},
      {"minimum", 0},
      {"maximum", MaxMemoryBytes},
      {"description",
       "Assume at least this many fresh arena bytes. Use constraints for upper bounds."}};
  Object extra;
  if (op == "stdlib.compose" || op == "stdlib.specialize" || op == "stdlib.plan") {
    if (op == "stdlib.plan")
      extra["construction"] = Object{
          {"type", "object"},
          {"additionalProperties", false},
          {"properties",
           Object{
               {"max_generated",
                Object{{"type", "integer"}, {"minimum", 0}, {"maximum", 6}, {"default", 3}}},
               {"attempts",
                Object{
                    {"type", "integer"}, {"minimum", 1}, {"maximum", 64}, {"default", 12}}},
               {"candidates", Object{{"type", "integer"},
                                     {"minimum", 1},
                                     {"maximum", 512},
                                     {"default", 96}}}}}};
    if (op == "stdlib.compose" || op == "stdlib.plan") {
      extra["goals"] =
          Object{{"type", "object"},
                 {"minProperties", 1},
                 {"maxProperties", 12},
                 {"description", "Local subgoals keyed by label. Use goal in a step. Each "
                                 "subgoal needs a result guarantee and a unit test."}};
      extra["partition"] =
          Object{{"type", "integer"},
                 {"enum", Array{1, 2}},
                 {"description", "Split an i64 or Boolean equality into checked subgoals at "
                                 "this many operator levels. Include a root example."}};
      extra["steps"] = Object{
          {"type", "array"},
          {"minItems", 1},
          {"maxItems", 8},
          {"description", "Ordered calls. Wire args from [arg,i], [step,i], inline fields or "
                          "literals. A when reference requires an otherwise value."},
          {"items", Object{{"type", "object"}, {"required", Array{"args"}}}}};
      extra["result_step"] =
          Object{{"type", "integer"},
                 {"minimum", 0},
                 {"maximum", 7},
                 {"description", "Zero-based step to return after all scheduled calls. "
                                 "Defaults to the last step."}};
      extra["recovery"] = Object{
          {"type", "object"},
          {"required", Array{"format", "operations"}},
          {"description", "graphc.obligations/1 for a Result plan. Branch on Result, "
                          "integer expect or Boolean error. Attach defer to register a "
                          "cleanup call. Propagate the first failure."}};
    }
    extra["entry"] = uuid;
    extra["depth"] = Object{{"type", "integer"}, {"minimum", 1}, {"maximum", 8}};
    extra["via"] = Object{{"type", "array"},
                          {"maxItems", 7},
                          {"description", "Intermediate result type patterns."}};
    extra["test"] =
        Object{{"type", "object"}, {"description", "Wrapper test payload without subject."}};
    extra["resolution"] = Object{
        {"type", "object"},
        {"required", Array{"id", "revision"}},
        {"description", "Replay only this resolution. Exclusive with other request fields."}};
  } else if (op == "stdlib.get_evidence") {
    extra["obligation"] = uuid;
    extra["verify"] = Object{{"type", "boolean"}, {"default", false}};
  } else if (op == "stdlib.get_counterexamples") {
    extra["retain"] = Object{{"type", "boolean"},
                             {"default", false},
                             {"description", "Propose a local record for a refuted law. "
                                             "Requires a unique id and a predicate."}};
  } else if (op == "stdlib.compare_implementations") {
    extra["ids"] = Object{{"type", "array"},
                          {"items", uuid},
                          {"minItems", 2},
                          {"maxItems", 2},
                          {"description", "Previous and proposed implementation UUIDs."}};
    extra["from"] =
        Object{{"type", "integer"}, {"minimum", 1}, {"description", "Previous commit."}};
  } else if (op == "stdlib.generalize") {
    extra["declaration"] =
        Object{{"type", "object"},
               {"required", Array{"version", "interface", "parameters", "example"}}};
  } else if (op == "stdlib.propose") {
    extra["subject"] = uuid;
    extra["contract"] = uuid;
    extra["replace"] = uuid;
    extra["tests"] = Object{{"type", "array"}, {"items", uuid}};
    extra["description"] =
        Object{{"type", "object"}, {"required", Array{"key", "description"}}};
  }
  auto schema = fields.at("request").object();
  if (!extra.empty())
    schema["properties"] = std::move(extra);
  fields["request"] = std::move(schema);
  fields["requests"] = Object{{"type", "array"},
                              {"minItems", 1},
                              {"maxItems", 8},
                              {"items", Object{{"$ref", "#/properties/request"}}}};
}

Array toolList(const ToolSelection &selection) {
  Array tools;
  for (const auto &method : methods()) {
    if (!selection.includes(method.name))
      continue;
    Object fields;
    Array required;
    for (auto key : method.required) {
      fields.emplace(key, property(key, selection));
      required.emplace_back(key);
    }
    for (auto key : method.optional)
      fields.emplace(key, property(key, selection));
    if (method.name.starts_with("stdlib."))
      semanticFields(fields, method.name);
    else if (method.name == "graph.workflow") {
      fields["intent"] =
          Object{{"enum", Array{"overview", "discover", "specify", "implement", "modify",
                                "repair", "impact", "verify", "optimize", "release"}}};
      fields["request"] = Object{
          {"type", "object"},
          {"description",
           "Reuse {capability, input|params, output, effects?} with examples or a checked "
           "contract. Pure by default. Effects \"memory\" permits graph memory. "
           "Use reply \"selection/1\" for id, Base64url revision and evidence on reuse. "
           "Discovery also accepts {name, interface:{params,result}, effects, target?, "
           "memory_bytes?} or {semantic:stdlib.find request}. Implement previews "
           "{install:{lock or manifest}}. Pinned draft repair takes id and "
           "{expression_id,attempts,candidates,edits}, {expression_id,body}, or {review} "
           "without id. Verify takes {policy}. Specify and optimize follow "
           "graph.synthesize_spec and graph.optimize."}};
      fields["examples"] =
          Object{{"type", "array"},
                 {"minItems", 1},
                 {"maxItems", 8},
                 {"items", Object{{"type", "object"},
                                  {"additionalProperties", false},
                                  {"required", Array{"args", "expected"}},
                                  {"properties", Object{{"args", Object{{"type", "array"}}},
                                                        {"expected", Object{}},
                                                        {"input", Object{}},
                                                        {"expected_output", Object{}}}}}}};
    } else if (method.name == "graph.context") {
      fields["budget"] = Object{{"type", "integer"}, {"minimum", 768}, {"maximum", 12000}};
      fields["tokenizer"] = Object{{"type", "string"}, {"maxLength", 48}};
      fields["ids"] = Object{{"type", "array"},
                             {"maxItems", 6},
                             {"items", Object{{"type", "string"}, {"format", "uuid"}}}};
    } else if (method.name == "graph.begin") {
      Object uuid{{"type", "string"}, {"format", "uuid"}};
      fields["claims"] = Object{
          {"type", "array"},
          {"minItems", 1},
          {"maxItems", 16},
          {"items", Object{{"type", "object"},
                           {"additionalProperties", false},
                           {"required", Array{"id", "owner", "claim"}},
                           {"properties", Object{{"id", uuid},
                                                 {"claim", uuid},
                                                 {"owner", Object{{"type", "string"},
                                                                  {"maxLength", 128}}}}}}}};
    } else if (method.name == "graph.work") {
      fields["ids"] = Object{{"type", "array"},
                             {"minItems", 1},
                             {"maxItems", 64},
                             {"uniqueItems", true},
                             {"items", Object{{"type", "string"}, {"format", "uuid"}}}};
    } else if (method.name.starts_with("graph.claim")) {
      if (fields.contains("ttl_ms"))
        fields["ttl_ms"] = Object{{"type", "integer"}, {"minimum", 1}, {"maximum", 300000}};
      if (fields.contains("claim"))
        fields["claim"] = Object{{"type", "string"}, {"format", "uuid"}};
      fields["owner"] = Object{{"type", "string"}, {"pattern", "^[a-zA-Z0-9._:-]{1,128}$"}};
    } else if (method.name == "graph.verify_stage") {
      fields["stage"] = Object{
          {"enum", Array{"structural", "affected", "integration", "adversarial", "release"}}};
    } else if (method.name == "graph.experiment") {
      fields["action"] =
          Object{{"enum", Array{"start", "advance", "status", "pause", "resume", "cancel"}}};
      fields["timeout_ms"] =
          Object{{"type", "integer"}, {"minimum", 100}, {"maximum", 10000}};
    } else if (!analysisQuery(method.name).empty() ||
               method.name == "graph.information_flow" || method.name == "graph.explain")
      fields["request"] =
          Object{{"type", "object"},
                 {"description",
                  "Typed analysis parameters. Use the same values for graph.explain."}};
    else if (method.name == "graph.profile")
      fields["request"] = Object{
          {"type", "object"},
          {"additionalProperties", false},
          {"properties",
           Object{
               {"discover",
                Object{{"type", "boolean"},
                       {"default", false},
                       {"description", "Try up to four same-signature alternatives when "
                                       "candidates is omitted. Tuning defaults to true."}}},
               {"candidates",
                Object{{"type", "array"},
                       {"maxItems", 4},
                       {"items", Object{{"type", "string"}, {"format", "uuid"}}}}},
               {"argument", Object{{"type", "integer"}, {"minimum", 0}}},
               {"specialize", Object{{"type", "boolean"}, {"default", true}}},
               {"minimum_percent",
                Object{
                    {"type", "integer"}, {"minimum", 1}, {"maximum", 100}, {"default", 60}}},
               {"repetitions",
                Object{{"type", "integer"}, {"minimum", 1}, {"maximum", 1048576}}}}}};
    else if (method.name == "graph.tune")
      fields["request"] =
          Object{{"type", "object"},
                 {"additionalProperties", false},
                 {"properties",
                  Object{{"windows", Object{{"type", "array"},
                                            {"minItems", 2},
                                            {"maxItems", 4},
                                            {"items", Object{{"type", "array"}}}}},
                         {"profiles", Object{{"type", "array"},
                                             {"minItems", 2},
                                             {"maxItems", 4},
                                             {"items", Object{{"type", "object"}}}}},
                         {"rollback", Object{{"type", "boolean"}}},
                         {"if_revision", Object{{"type", "string"}}},
                         {"objective", Object{{"enum", Array{"latency", "hot_path"}}}},
                         {"minimum_gain_percent",
                          Object{{"type", "integer"}, {"minimum", 0}, {"maximum", 100}}},
                         {"measure",
                          Object{{"type", "object"},
                                 {"description", "Options accepted by graph.profile."}}}}}};
    else if (method.name == "graph.optimize")
      fields["request"] =
          Object{{"type", "object"},
                 {"additionalProperties", false},
                 {"required", Array{"profile"}},
                 {"properties",
                  Object{{"profile",
                          Object{{"type", "object"},
                                 {"description", "The complete graph.profile observation."}}},
                         {"digest", Object{{"type", "string"}}},
                         {"objective", Object{{"enum", Array{"latency", "hot_path"}}}},
                         {"minimum_gain_percent",
                          Object{{"type", "integer"}, {"minimum", 0}, {"maximum", 100}}}}}};
    else if (method.name == "graph.synthesize_spec" || method.name == "graph.generalize") {
      Object properties{
          {"intent",
           Object{{"description",
                   "Typed postcondition that must follow from the proposed contract."}}}};
      Array requiredOptions;
      if (method.name == "graph.generalize") {
        properties["subjects"] =
            Object{{"type", "array"},
                   {"minItems", 2},
                   {"maxItems", 8},
                   {"items", Object{{"type", "string"}, {"format", "uuid"}}}};
        properties["replace"] = Object{{"type", "boolean"}, {"default", false}};
        properties["bind_contracts"] = Object{{"type", "boolean"}, {"default", false}};
        requiredOptions.emplace_back("subjects");
      }
      fields["request"] = Object{{"type", "object"},
                                 {"properties", std::move(properties)},
                                 {"required", std::move(requiredOptions)},
                                 {"additionalProperties", false}};
    } else if (method.name == "graph.repair")
      fields["request"] =
          Object{{"type", "object"},
                 {"additionalProperties", false},
                 {"properties",
                  Object{{"path", Object{{"type", "string"}}},
                         {"expression_id", Object{{"type", "string"}, {"format", "uuid"}}},
                         {"edits", Object{{"enum", Array{1, 2}}, {"default", 1}}},
                         {"candidates", Object{{"type", "integer"},
                                               {"minimum", 1},
                                               {"maximum", 512},
                                               {"default", 96}}},
                         {"attempts", Object{{"type", "integer"},
                                             {"minimum", 1},
                                             {"maximum", 64},
                                             {"default", 12}}}}}};
    else if (method.name == "graph.mutation_test")
      fields["request"] = Object{
          {"type", "object"},
          {"additionalProperties", false},
          {"properties",
           Object{
               {"path", Object{{"type", "string"}}},
               {"expression_id", Object{{"type", "string"}, {"format", "uuid"}}},
               {"offset", Object{{"type", "integer"}, {"minimum", 0}, {"maximum", 511}}},
               {"candidates",
                Object{
                    {"type", "integer"}, {"minimum", 1}, {"maximum", 64}, {"default", 16}}},
               {"max_tests",
                Object{{"type", "integer"}, {"minimum", 1}, {"maximum", 8}, {"default", 4}}},
               {"generate", Object{{"type", "boolean"}, {"default", false}}},
               {"requires",
                Object{{"description", "Typed domain for mutant comparison."}}}}}};
    else if (method.name == "graph.differentiate")
      fields["request"] =
          Object{{"type", "object"},
                 {"description", "Mode gradient, reverse, partial (with coordinate), jvp or "
                                 "vjp. Optional stable boolean for refreshable entries. "
                                 "See topic differentiation."}};
    Object schema{{"type", "object"},
                  {"properties", std::move(fields)},
                  {"required", std::move(required)},
                  {"additionalProperties", false}};
    if (method.name == "graph.extract")
      schema["oneOf"] = expressionSelectors();
    if (method.name == "graph.expressions")
      schema["not"] = conflictingFields("path", "expression_id", "site");
    if (method.name == "graph.find") {
      schema["not"] = conflictingFields("id", "ids", "module");
      schema["dependentRequired"] = Object{{"expression_id", Array{"id"}}};
    }
    if (method.name == "graph.equivalence") {
      schema["anyOf"] =
          Array{Object{{"required", Array{"target"}}}, Object{{"required", Array{"from"}}},
                Object{{"required", Array{"tx"}}}};
      schema["not"] = conflictingFields("tx", "branch", "snapshot");
    }
    if (method.name == "graph.package_resolve" || method.name == "graph.package_install")
      schema["anyOf"] =
          Array{Object{{"required", Array{"manifest"}}}, Object{{"required", Array{"lock"}}}};
    if (method.name == "graph.refactor" || method.name == "graph.package_install" ||
        method.name == "graph.package_update") {
      schema["not"] = Object{{"required", Array{"tx", "branch"}}};
      schema["if"] = Object{{"required", Array{"preview"}},
                            {"properties", Object{{"preview", Object{{"const", false}}}}}};
      schema["then"] = Object{{"required", Array{"tx"}}};
    }
    if (method.name == "graph.execute")
      schema["not"] = Object{{"required", Array{"live", "replay"}},
                             {"properties", Object{{"live", Object{{"const", true}}}}}};
    if (method.name == "graph.mutate") {
      schema["not"] = conflictingFields("body", "payload", "edits");
      schema["dependentRequired"] = Object{{"edits", Array{"if_revision"}}};
    }
    tools.emplace_back(Object{{"name", method.name},
                              {"description", method.description},
                              {"inputSchema", std::move(schema)}});
  }
  return tools;
}
} // namespace api
ToolSelection::ToolSelection(std::string_view text) {
  while (true) {
    auto end = text.find(',');
    auto name = text.substr(0, end);
    if (!Session::supports(name) || !names.emplace(name).second)
      throw Error("usage", "expected unique graph tool names in --tools");
    if (end == text.npos)
      break;
    text.remove_prefix(end + 1);
  }
  if ((includes("graph.batch") || includes("graph.preview")) &&
      std::ranges::none_of(api::BatchActions, [&](auto action) { return includes(action); }))
    throw Error("usage", "select at least one batch change operation");
  if (includes("graph.stage_review") && !includes("graph.refactor") &&
      !includes("graph.package_install") && !includes("graph.package_update") &&
      (!includes("graph.preview") || !includes("graph.batch")))
    throw Error("usage", "graph.stage_review requires a package transition, graph.refactor, "
                         "or both graph.preview and graph.batch");
  if (includes("graph.refactor") && !includes("graph.mutate") && !includes("graph.remove"))
    throw Error("usage", "graph.refactor requires graph.mutate or graph.remove");
  if (includes("graph.extract") && (!includes("graph.create") || !includes("graph.mutate")))
    throw Error("usage", "graph.extract requires graph.create and graph.mutate");
}

bool ToolSelection::includes(std::string_view operation) const {
  return all() ? Session::supports(operation) : names.contains(operation);
}
Array ToolSelection::catalog() const { return api::toolList(*this); }
Array Session::tools() { return ToolSelection{}.catalog(); }
bool Session::supports(std::string_view op) {
  return std::ranges::find(api::methods(), op, &api::Method::name) != api::methods().end();
}
std::optional<Session::SnapshotPins> Session::pinnedSnapshots(std::string_view op,
                                                              const Value &args) {
  auto method = std::ranges::find(api::methods(), op, &api::Method::name);
  auto *snapshot = args.find("snapshot");
  if (method == api::methods().end() ||
      method->snapshotAccess == api::SnapshotAccess::Ordered || !snapshot ||
      !std::holds_alternative<int64_t>(snapshot->data) || args.find("tx") ||
      args.find("branch"))
    return {};
  SnapshotPins pins{snapshot->integer(), {}};
  if (method->snapshotAccess == api::SnapshotAccess::ExpressionDiff) {
    auto *from = args.find("from");
    if (!args.find("id") || !from || !std::holds_alternative<int64_t>(from->data))
      return {};
    pins.from = from->integer();
  }
  try {
    api::validate(op, args);
  } catch (const Error &) {
    return {};
  }
  return pins;
}
std::optional<SnapshotID> Session::pinnedRead(std::string_view op, const Value &args) {
  auto pins = pinnedSnapshots(op, args);
  if (!pins || pins->from)
    return {};
  return pins->snapshot;
}
} // namespace graphc
