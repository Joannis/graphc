#include "../Library/Dataflow.h"
#include "../Library/Templates.h"
#include "Application.h"
#include "Internal.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Native.h"
#include "graphc/Packages/Sources.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Runtime/Service.h"
#include "graphc/Semantics/Flow.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Semantics/Storage.h"
#include "graphc/Semantics/Tasks.h"
#include "graphc/Verification/Library.h"

namespace graphc::api {
namespace {
Array operations(std::initializer_list<Op> ops) {
  Array result;
  for (auto op : ops)
    result.emplace_back(name(op));
  return result;
}

Value create(const Node &node, std::string label) {
  return Object{{"op", "graph.create"},
                {"args", Object{{"id", node.id.str()},
                                {"kind", name(node.kind)},
                                {"name", std::move(label)},
                                {"payload", node.payload}}}};
}
Object taskHelp() {
  return Object{{"format", TaskFormat},
                {"max_workers", MaxWorkers},
                {"max_channels", MaxChannels},
                {"max_channel_bytes", MaxChannelBytes},
                {"max_deadline_ms", MaxTaskDeadline},
                {"max_batch_launches", protocol::MaxTaskLaunches},
                {"syntax",
                 "On a pure entry use tasks instead of body. Set format, workers, "
                 "deadline_ms, optional channel_bytes, spawn and join. Each spawn item "
                 "names a channel, call UUID and args of [arg,index] or [channel,name]. "
                 "Set cancel_on_error:true on a Result to propagate the first declared "
                 "error. Join takes call and args. Use the tasks template for an "
                 "example."}};
}
} // namespace

Array topics() {
  return {"overview",
          "function",
          "types",
          "expressions",
          "contract",
          "test",
          "policy",
          "module",
          "example",
          "input",
          "constant",
          "batch",
          "layout",
          "capabilities",
          "refactor",
          "equivalence",
          "memory",
          "packages",
          "stdlib",
          "service",
          "native",
          "adapter_conformance",
          "release",
          "flow",
          "tasks",
          "async",
          "tensor",
          "callbacks",
          "generics",
          "differentiation",
          "gpu",
          "wasm",
          "construction",
          "pgo",
          "live",
          "behavior",
          "adequacy",
          "invariants",
          "translation",
          "temporal",
          "information_flow",
          "crash_consistency",
          "transactions",
          "distributed",
          "certificates"};
}

Value describe(const SessionOptions &options, const Value &args) {
  auto topic = text(args, "topic", "overview");
  if (topic == "tensor")
    return tensorHelp();
  if (topic == "async")
    return asyncHelp();
  if (topic == "tasks") {
    auto help = taskHelp();
    help["changes"] = app::taskExample();
    help["example"] = "Apply changes via graph.batch. Run the returned main binding "
                      "with args:[] to get 42. Or use graph.app_init template=tasks.";
    help["limits"] = "Pure inline values only. One immutable value per channel, sent to "
                     "one or more later jobs. Every job feeds join. No nested task groups. "
                     "The deadline covers all jobs and join for one invocation.";
    help["evidence"] = "Contracts address returned values. Timing and actual parallelism "
                       "are runtime observations. Query fields:[tasks] for the declaration.";
    return help;
  }
  if (topic == "wasm")
    return Object{
        {"format", "graphc.wasm/1"},
        {"target", "wasm32-unknown-unknown"},
        {"workflow",
         "Use graph.compile with emit=wasm and an id or public entry for a base64 module, "
         "manifest and ES module adapter. For a project use graph.app_build with wasm=true "
         "or graphc build --wasm --locked. Use webgpu in place of wasm for checked GPU "
         "batches. Serve the resulting directory on localhost or "
         "HTTPS."},
        {"host", "No imports. Use await createGraphC(bytes,manifest) from the adapter. "
                 "Call the returned function with args, optional input Uint8Array and output "
                 "capacity. "
                 "Read result and output or catch a guard with code, node and site."},
        {"limits", "Inline types and byte input/output only. No native handles, tasks or "
                   "dynamic storage. "
                   "Use BigInt or decimal strings for large integer arguments."}};
  if (topic == "invariants")
    return Object{
        {"format", "graphc.invariants/1"},
        {"request", Object{{"requires", Array{"and", Array{"ge", Array{"arg", 0}, 0},
                                              Array{"le", Array{"arg", 0}, 10000}}},
                           {"ensures", Array{"eq", Array{"result"}, Array{"arg", 0}}}}},
        {"workflow",
         "Call graph.discover_invariants on a function or contract. Supply optional hints "
         "and limit. For a function optionally provide requires, ensures or a closed "
         "expression site. Review changes, then preview and verify separately."},
        {"scope", "One unconditional outer fold or each. At a checkpoint local 0 is state "
                  "and local 1 is the completed i64 iteration count. Recurrences respect "
                  "each field's integer width. A proven checkpoint may still leave the "
                  "requested exit property unresolved."}};
  if (topic == "translation") {
    Array stages;
    for (auto part : TranslationStages)
      stages.emplace_back(part);
    return Object{
        {"format", "graphc.translation/1"},
        {"workflow", "Call graph.validate_translation with a function ID to check its "
                     "emitted LLVM IR. Select a CPU triple as for graph.compile. "
                     "Supply optional request.candidate to check the "
                     "lowering of a replacement implementation against the original, or "
                     "request.requires to restrict valid inputs."},
        {"scope",
         "CPU functions including byte input, output, storage and static text. Supported "
         "instructions and bounded loop expansion. Checks every result lane, output byte "
         "and guard reason through the LLVM entry wrapper. "
         "Use request.stage backend to also check relocatable object instructions and "
         "callee-saved registers. The CPU linker and worker remain trusted. "
         "Stage wasm validates the linked pure browser module and its graphc_run ABI."},
        {"program", "Use stage program alone for unrestricted CPU validation of every "
                    "reachable function. Review coverage and gaps. Page items with limit and "
                    "offset, unresolved entries first. Request verbose for all object pins."},
        {"induction", "For a single each or large fold, CPU proofs check the seed, "
                      "an arbitrary iteration, the carried state and every exit. "
                      "Inspect induction and its limit. A failed inductive step is "
                      "unresolved until a reachable example is established."},
        {"tasks", "For a group validate all worker entries and their channel schedule. "
                  "Use the original group with no precondition. Inspect task_group, "
                  "wrappers and scheduler_checked. The scheduler itself remains trusted."},
        {"storage", "CPU stages check the storage call sequence including implicit "
                    "releases, scratch frames and literal transfers. Tickets are opaque. "
                    "Check runtime_checked. Validate matching sites on the same function "
                    "with inline preconditions. Use graph.verify_behavior for arena facts."},
        {"external",
         "CPU stages compare ordered inline or buffered adapter operations, arguments "
         "and arbitrary typed replies. A proof does not check or authorize "
         "the provider. Only inline mismatches can supply a replay."},
        {"device",
         "gpu_mlir checks row addresses and results. metal and wgsl also check "
         "unconditional shader source. metal_checked and webgpu check the CPU or "
         "wasm preflight and shader on successful rows. Binary32 assumes RNE, no "
         "contraction and preserved subnormals. Device binaries remain unverified."},
        {"stages", std::move(stages)}};
  }
  if (topic == "temporal")
    return Object{
        {"format", "graphc.temporal/1"},
        {"request", Object{{"initial", false},
                           {"eventually", Array{"arg", 0}},
                           {"fair_events", Array{true}}}},
        {"workflow",
         "Use graph.verify_temporal with a pure (Event, State) -> State or (Event, State) -> "
         "{action, state} function. Provide initial and optionally events, enabled, "
         "invariant, transition, eventually, recurrently, response {when,then}, fair_events, "
         "max_states, max_transitions and depth. Omit events to enumerate small domains."},
        {"scope",
         "State predicates refer to arg 0. Transition predicates see event, prior state and "
         "result. Fair events must recur infinitely. A repeat_from offset starts the "
         "repeating suffix. Use method=induction for an invariant over all inputs."}};
  if (topic == "information_flow") {
    Value secret = Object{{"labels", Array{"Private"}}};
    return Object{
        {"format", "graphc.information-flow/1"},
        {"classification", Object{{"format", Module::Classification},
                                  {"params", Array{secret}},
                                  {"result", secret}}},
        {"request", Object{{"params", Array{secret}}, {"result", secret}}},
        {"workflow",
         "Provide classification next to target in exports.json. Checked applications "
         "inherit reachable pins. Use graph.information_flow with an id and optional "
         "obligations fields or graph.app_obligations on a project."},
        {"scope", "Labels propagate through helper bodies, branches and package boundaries. "
                  "Only a declared native clears rule may remove a label. Native "
                  "declarations and the receiving environment are trusted."}};
  }
  if (topic == "crash_consistency")
    return Object{
        {"format", "graphc.crash/1"},
        {"writer", "graph.verify_crash_consistency takes id of (Request, Disk) -> Plan. Disk "
                   "is a fixed array of integer cells. Plan is an array or bounded vector of "
                   "the action type below. Substitute the cell type for write.value."},
        {"action",
         Object{{"variant", Object{{"write", Object{{"index", "i64"}, {"value", "i64"}}},
                                   {"flush", Object{{"index", "i64"}}},
                                   {"sync", Object{}},
                                   {"ack", Object{}},
                                   {"nop", Object{}}}}}},
        {"request",
         "initial Disk, observe UUID (Disk)->Logical, specification UUID (Request, "
         "Logical)->Logical, optional recover UUID (Disk)->Plan, requests array or full "
         "small domain, atomic_bytes (default one cell), repeat (default false), max_states, "
         "max_transitions, max_images, trace_offset."},
        {"scope", "Any prefix may crash including during repeated recovery. Acknowledgment "
                  "at ack or normal return requires lasting new state. Before that, restart "
                  "may reveal only old or new. repeat closes over further transactions. "
                  "Assumes independent, coherent chunks and successful barriers."},
        {"results", "proven within this model, disproven with a trace, unknown at a limit, "
                    "or unsupported."}};
  if (topic == "transactions")
    return Object{
        {"format", "graphc.transactions/1"},
        {"workflow",
         "Call graph.verify_transactions on a pure (Request, State) -> State or "
         "{action, state} handler. Give initial and 1..8 requests. Each index is a "
         "logical operation. Use clients for per-client ordered sequences, otherwise "
         "all requests are concurrent."},
        {"isolation",
         "serial (one writer, default), optimistic (validate epoch before commit), "
         "blind (commit a snapshot without conflict detection). Commit must match "
         "the current sequential result or an optional specification UUID."},
        {"properties",
         "invariant on state, transition and covers on first commits. After lost "
         "replies every retry must leave state unchanged. Actions must also agree "
         "unless a retry predicate replaces reply equality."},
        {"bounds",
         "attempts per request (4), max_faults (1, across rollback, lost reply and "
         "crash), require_completion (true), max_states, max_transitions, trace_offset. "
         "A proof assumes atomic durable commit within this finite workload. Limits "
         "yield unknown."}};
  if (topic == "distributed")
    return Object{
        {"format", "graphc.distributed/1"},
        {"workflow", "Call graph.verify_distributed with id of (Message, State) -> State or "
                     "{accepted:bool, state:State, [reply:R]}. Use observe UUID (State) -> "
                     "Logical or identity. The specification UUID implements (Message, "
                     "Logical) -> Logical or {reply:R, state:Logical}."},
        {"request",
         "Supply initial, messages in issue order and specification. Optional peers are "
         "other initial states with the same observation. Each message index identifies a "
         "distinct operation. Repeated deliveries reuse that index."},
        {"network",
         "window (default all), attempts (2), copies per attempt (1), max_losses (0), loss "
         "(both, request or reply), require_delivery (true). The scheduler allows early "
         "timeouts, lost replies and delayed copies even after acknowledgment."},
        {"consistency",
         "ordered (default) checks prefix order, unordered checks first acceptance order, "
         "convergent also checks equal observations for each identical applied set across "
         "schedules. Optional replies must be stable on retry and agree across peers."},
        {"bounds", "max_states, max_transitions, trace_offset. Exhausted search budgets "
                   "yield unknown. Failure traces include replica and message indices. The "
                   "model covers the supplied finite workload and transport bounds."}};
  if (topic == "certificates")
    return Object{
        {"format", "graphc.certificate/1"},
        {"workflow",
         "Call graph.certificate on a contract id, optionally with request.mode pin (theorem "
         "only) or export (include a small certificate). The default summary derives and "
         "checks the proof. graph.check_certificate takes request.certificate and compares "
         "against the current pinned theorem."},
        {"cli", "graphc certificate DB CONTRACT NEW_FILE [view]. Verify with graph-proof "
                "FILE --expect THEOREM_DIGEST using an independently trusted theorem pin. No "
                "database or solver search is needed for checking."},
        {"scope",
         "Pure discrete computations including bounded recursive variants. Small structural "
         "self-calls are unfolded. All "
         "reachable callees and their assumed contracts are included. Empty domains, "
         "unsupported operations and exhausted proof budgets never produce certificates."}};
  if (topic == "behavior")
    return Object{
        {"format", "graphc.behavior/1"},
        {"request",
         Object{
             {"requires", true},
             {"ensures", Array{"if", Array{"eq", Array{"result"}, 303},
                               Array{"eq", Array{"call_count", "store.commit"}, 1}, true}}}},
        {"workflow",
         "Use graph.verify_behavior on a function. Optional covers requires a reachable "
         "scenario. In graphc.app/2 set obligations.behavior "
         "to a map of names to {request, id?, op?}. Defaults are the entry and "
         "graph.verify_behavior. A reachable component id or $alias scopes the claim to that "
         "function. graph.verify_temporal is also supported."},
        {"trace", "Call projections in ensures use a capability name. [call_count,name] "
                  "counts active calls. [call_arg,name,i,j], [call_result,name,i] and "
                  "[call_order,name,i] select argument j, result or global order of "
                  "occurrence i. Indices start at zero. Guard missing calls with if."},
        {"scope",
         "Checks actual acyclic bodies, guard safety, stream effects and every well-typed "
         "inline adapter reply. A failed universal claim can include a replay. It does not "
         "establish that any particular adapter can supply that reply."}};
  if (topic == "adequacy")
    return Object{
        {"format", "graphc.adequacy/1"},
        {"request", Object{{"requires", true},
                           {"ensures", Array{"ge", Array{"result"}, 0}},
                           {"intent", Array{"eq", Array{"result"}, Array{"arg", 0}}},
                           {"influence", true}}},
        {"workflow",
         "Call graph.adequacy on a committed or draft contract with optional intent and "
         "influence. For a function ID also supply ensures and optionally requires. Use "
         "graph.explain with query spec_adequacy and the same request."},
        {"scope", "Pure inline relation only. The body and its correctness are separate. "
                  "Determinacy alone cannot establish unstated intent."}};
  if (topic == "live") {
    Value sum = Array{"add", Array{"arg", 0}, Array{"arg", 1}};
    return Object{
        {"format", "graphc.live/1"},
        {"payload",
         Object{{"interface",
                 Object{{"params", Array{"i64", "i64"}},
                        {"result",
                         Object{{"record", Object{{"action", "i64"}, {"state", "i64"}}}}}}},
                {"effects", Array{}},
                {"body", Array{"record", Object{{"action", sum}, {"state", sum}}}}}},
        {"state", 0},
        {"event", 42},
        {"workflow",
         "Call graph.live_start with a committed ID and state, then graph.live_step with "
         "event. Return instance, generation and sequence on steps, graph.reload and "
         "graph.live_stop. Use graph.live_status to resynchronize."},
        {"reload",
         "Use preview=true and pass review as if_review on activation. State changes need an "
         "explicit migration. An existing state_check must be restated when migrating."},
        {"persistence",
         "With --live-store DB, set checkpoint on start or attach with "
         "graph.live_checkpoint. "
         "Pass request_id with every event. Recover committed responses with "
         "graph.live_receipt. "
         "Reopen with graph.live_resume. Inspect generations with graph.live_history."},
        {"scope",
         "Inline state and byte input and output only. No native handles or task entries. "
         "A failed operation retains the active generation."}};
  }
  if (topic == "construction")
    return Object{
        {"plan", "Use stdlib.plan with a typed composition request and example. "
                 "Inspect planning, changes and obligations. Set construction.max_generated "
                 "to 0 for reuse only."},
        {"synthesize_spec", "Infer a total bool/i64 contract with graph.synthesize_spec. "
                            "Supply request.intent for an independent postcondition check."},
        {"generalize",
         "Pass 2..8 tested subjects from stdlib.find_missing_capabilities in "
         "graph.generalize request.subjects. Request replace only for proven rewrites."},
        {"repair",
         Object{{"path", "/1"}, {"edits", 1}, {"candidates", 96}, {"attempts", 12}}},
        {"workflow",
         "Call graph.repair on a local pure function with a failing contract. "
         "Optional request.path or expression_id focuses search on a subtree. "
         "Inspect witness keys and proposed edits. Use graph.preview with the "
         "same tx and changes, inspect its diff and review, then graph.stage_review "
         "with tx and review in the same session (or replay graph.batch with "
         "if_review). Call graph.commit separately."},
        {"scope", "Concrete witnesses prune only. The reviewed contracts, tests, protected "
                  "assertions and launch policy must hold for the proposal."}};
  if (topic == "pgo")
    return Object{
        {"format", "graphc.profile/1"},
        {"tune",
         "Call graph.tune with just id for 2-64 direct pure test cases, or supply "
         "request.windows. Tuning discovers up to four same-signature alternatives among "
         "the first 512 nodes and proves equivalence before timing. Use measure.discover "
         "false to disable or pass measure.candidates to choose the list. "
         "Pass profile options in measure. Replay using profiles instead. After adoption "
         "pin the current manifest in request.if_revision. Set rollback to restore "
         "baseline."},
        {"payload",
         Object{{"interface", Object{{"params", Array{"i64", "i64"}}, {"result", "i64"}}},
                {"effects", Array{}},
                {"body", Array{"mul", Array{"arg", 0}, Array{"arg", 1}}}}},
        {"inputs", Array{Array{9, 3}, Array{7, 3}, Array{8, 3}, Array{4, -2}}},
        {"request", Object{{"argument", 1},
                           {"discover", true},
                           {"minimum_percent", 60},
                           {"repetitions", 4096}}},
        {"workflow",
         "Call graph.profile with id, inputs and optional request. Pass its profile and "
         "digest in graph.optimize request. Preview returned changes before committing."},
        {"selection",
         "Latency requires 5 percent lower median by default. Choose objective hot_path to "
         "specialize the most frequent integer or Boolean without a speed claim."},
        {"scope", "Native, acyclic, pure, inline values. Up to four equivalent alternative "
                  "function UUIDs. Seven post-link samples including supervisor "
                  "synchronization. Observed hot literals may be retained."}};
  if (topic == "gpu")
    return Object{
        {"payload",
         Object{{"interface", Object{{"params", Array{"i32", "i32"}}, {"result", "i32"}}},
                {"effects", Array{}},
                {"body", Array{"mul", Array{"arg", 0}, Array{"arg", 1}}}}},
        {"emit",
         Array{"gpu_mlir", "metal", "wgsl", "webgpu", "adreno", "cuda", "rocm", "qnn"}},
        {"webgpu",
         "Use await createGraphCGPU(bytes,manifest) from the adapter, then await the "
         "returned function on 1..256 rows. Every output is checked against WebAssembly."},
        {"device", Array{"cpu", "metal", "metal_checked", "adreno", "cuda", "rocm", "qnn"}},
        {"inputs", Array{Array{6, 7}, Array{-3, 4}}},
        {"contract",
         "One independent lane per row. Homogeneous i32, u32 or f32 scalars, "
         "arrays and records. Pure arithmetic, bits, comparisons, selection, lets, "
         "static indexing, bounded static folds and acyclic calls. "
         "CPU agreement mandatory for f32. No device performance "
         "or numeric proof is inferred from host evidence."},
        {"qnn",
         "QNN HTP accepts scalar f32 arguments and add, sub and mul with f32 constants. "
         "The result must agree with the CPU for every row."},
        {"workflow", "Select emit in graph.compile and device in graph.execute. Metal works "
                     "on macOS. Adreno, CUDA, ROCm and QNN use optional SDK workers and "
                     "compare every result against CPU, as does metal_checked. Read layout "
                     "for the word count of each row in each buffer."}};
  if (topic == "differentiation")
    return Object{
        {"payload",
         Object{{"interface", Object{{"params", Array{"f64", "f64"}}, {"result", "f64"}}},
                {"effects", Array{}},
                {"body", Array{"mul", Array{"arg", 0}, Array{"arg", 1}}}}},
        {"requests",
         Array{Object{{"mode", "gradient"}}, Object{{"mode", "partial"}, {"coordinate", 0}},
               Object{{"mode", "jvp"}}, Object{{"mode", "reverse"}},
               Object{{"mode", "vjp"}}}},
        {"workflow",
         "Call graph.differentiate with a pure function ID and optional request. "
         "Preview the changes, stage with specification access, verify and commit. "
         "Gradient returns value and d0, d1, ... for active argument indices. "
         "Partial takes a zero-based flattened floating coordinate. JVP replaces "
         "each floating scalar in the interface with {primal,tangent}. Reverse computes all "
         "derivatives in one backward sweep. VJP adds a final seed argument with the output "
         "shape and returns value plus input cotangents. Add stable: true to the request "
         "to retain the entry UUID across compatible source edits. Repeat that request "
         "in the source draft to propose a revision-checked refresh."},
        {"semantics",
         "Differentiation of real arithmetic along the executed path, "
         "rounded and guarded at source precision. No boundary smoothness claim."}};
  if (topic == "generics")
    return Object{
        {"kind", "operation"},
        {"payload", library::templateExample()},
        {"bindings",
         Object{{"T", "i64"}, {"N", 3}, {"E", Array{}}, {"F", "<binary operation UUID>"}}},
        {"syntax", "Use {$param: name} in the definition and constraints. A type accepts "
                   "optional ownership. A dimension has min and max. Precision and ownership "
                   "have one_of, respectively f32/f64 and copy/owner/view/mut. Use "
                   "{$qualify: ownershipName, type: storageType}. Effects have allow. "
                   "Functions require interface, effects and laws."},
        {"laws", Array{"associative", "commutative", "idempotent"}},
        {"workflow",
         "Create the operation and callback. Supply id and bindings to "
         "graph.instantiate. Preview and stage changes with specification access. "
         "Commit rechecks the manifest. Laws cover binary operations on discrete "
         "inline values and bind the complete pure, acyclic callback closure. "
         "Use stdlib.get_generics for families supporting theorem transfer."}};
  if (topic == "callbacks") {
    Object sequence{{"array", "i64"}, {"length", 3}};
    return Object{
        {"format", FlowFormat},
        {"payload",
         Object{
             {"interface", Object{{"params", Array{sequence, "i64"}}, {"result", sequence}}},
             {"body", Array{"map",
                            Array{"lambda", Array{"x"},
                                  Array{"add", Array{"ref", "x"}, Array{"arg", 1}}},
                            Array{"arg", 0}}}}},
        {"forms",
         Array{"[apply, fn, ...args]", "[map, fn, sequence]", "[filter, fn, vectorOrString]",
               "[map_into, fn, sequence, initialVectorOrString]",
               "[reduce, fn, sequence, initial]", "[reduce_each, fn, collection, initial]"}},
        {"fn",
         "Function UUID, [partial, uuid, ...leadingArgs], [lambda, [names...], body] or "
         "[callback, variant, {tag: [uuid, ...fieldNames]}]. Include every tag. Captured "
         "fields precede arguments. Use ref for lexical variables, arg for enclosing "
         "inputs."},
        {"rules",
         "Nest these forms in any expression operand. Evaluation is strict, "
         "left to right. map preserves element type, map_into appends transformed values. "
         "Reductions pass accumulator then element. reduce_each borrows runtime collections. "
         "All possible targets must type check and contribute effects."}};
  }
  if (topic == "flow") {
    Object result{{"ok", "i64"}, {"error", "bool"}};
    return Object{
        {"format", FlowFormat},
        {"payload",
         Object{{"interface", Object{{"params", Array{result}}, {"result", result}}},
                {"effects", "infer"},
                {"body", Array{"block", Array{"try", "n", Array{"arg", 0}},
                               Array{"return", Array{"ok", "bool",
                                                     Array{"add", Array{"ref", "n"}, 1}}}}}}},
        {"syntax", "Use [block, ...statements, [return, value]] or "
                   "[match, result, name, {ok: expr, error: expr}] at any expression "
                   "position. Use [ref, name] for "
                   "the active payload. Enum match uses an enum descriptor instead of name "
                   "and requires exactly one branch per label. For a variant use "
                   "[match, value, {variant: name}, cases] and [payload, name, field]. "
                   "See topics types and callbacks."},
        {"failures",
         "Check every Result from a call, external or parameter along every path. Use "
         "match or try, return it, or guard unwrap and unwrap_error with is_ok on that "
         "same value. Check a failure:false Boolean directly. For a record annotated "
         "failure:status or failure:error, check the selected field for zero before "
         "reading a payload. Forward a status only under the same annotation."},
        {"statements",
         Array{"[bind, name, value]", "[do, value]", "[ignore_result, result, justification]",
               "[require, test, failure]", "[return_if, test, value]",
               "[try, name, result, failure?]",
               "[using, name, acquire, cleanup, cleanupFailure?]", "[defer, cleanup]",
               "[lease, name, acquire, reusable, release, discard, cleanupFailure?]",
               "[transaction, beginOK, commitOK, rollback, failure, successTest?, "
               "rollbackFailure?]"}},
        {"scope", "Bindings are lexical. try propagates the error or evaluates failure with "
                  "the error bound. Cleanups run in reverse order on normal and early exits. "
                  "using and lease check boolean cleanup. False returns cleanupFailure or "
                  "traps if omitted. In cleanupFailure, [outcome] names the saved return. "
                  "An owner is moved into the handler if referenced. With rollbackFailure "
                  "a transaction checks the boolean rollback result before returning. "
                  "A trap or forced cancellation can skip graph cleanup."},
        {"lease", "Use [outcome] in reusable to decide whether to release or discard after "
                  "each checked exit. Both finalizers must return bool. Applications "
                  "require checked native lifetimes. For standalone DB builds use "
                  "graphc.resource-links/1 to check ownership at native build time."},
        {"transaction", "Evaluate the continuation once after a successful begin. By default "
                        "commit an ok result. A custom successTest can inspect [outcome]. "
                        "Rollback on a failed body or failed commit. Begin and commit errors "
                        "return failure."},
        {"inference", "Omit effects for structured payloads or set effects to infer to "
                      "derive memory, input, output and inherited call requirements. Declare "
                      "direct external interfaces. Inspect inferred in graph.preview."}};
  }
  if (topic == "release")
    return Object{
        {"format", "graphc.release-plan/1"},
        {"workflow",
         "Call graph.release_plan with a committed function id under the launch policy. "
         "Pin review, snapshot, artifact and evidence. Only the operator CLI can sign, "
         "transfer and activate a release. Treat the producer as trusted for executable "
         "objects and evidence unless independently checked."},
        {"scope",
         "Native worker programs without provider grants. The policy covers the graph. "
         "Source application policies and native service adapters require separate checks."}};
  if (topic == "adapter_conformance")
    return Object{
        {"format", "graphc.adapter-plan/1"},
        {"workflow", "Call graph.adapter_plan on a replay unit or integration test. Review "
                     "the entry, grants and fixture. The command must return a typed result "
                     "without emitting stdout. A plan executes no native calls."},
        {"probe", "An operator can run graphc build DB --root ENTRY --native LINKS --exe NEW "
                  "--probe FILE. Supply graphc.adapter-probes/1 with a public environment "
                  "label, options, exact sorted grants and tests containing the reviewed "
                  "test pins. The live child receives those options and may cause effects."},
        {"gate",
         "Supply graphc.adapter-policy/1 with environment, require (operation names) and "
         "observations (passed conformance objects) via --adapter-policy or MCP launcher "
         "--app-adapter-policy. The launcher vouches for the observations. Builds recheck "
         "the test pins, adapter identities, target and actual covered operations."},
        {"scope", "Inspect adapter_trust on native builds. Command samples do not establish "
                  "transport, durability, cleanup inside a provider or future behavior. "
                  "Replays never count as live executions."}};
  if (topic == "native") {
    Object operation{{"interface", CallInterface{{Type::U32}, Type::F64}.value()},
                     {"effects", Array{"device.read"}},
                     {"ownership", "value"}};
    Object binding{{"package", "example.sensor"},
                   {"digest", "<installed release digest>"},
                   {"object", "<absolute path to adapter.o>"},
                   {"sha256", "<adapter SHA-256>"},
                   {"libraries", Array{}},
                   {"grants", Object{{"sensors.temperature", 1}}}};
    Object transport{{"package", "example.stream"},
                     {"digest", "<installed release digest>"},
                     {"object", "<absolute path to adapter.o>"},
                     {"sha256", "<adapter SHA-256>"},
                     {"libraries", Array{}},
                     {"library_dirs", Array{}}};
    return Object{
        {"abi", packages::NativeABI},
        {"wrapper", Object{{"format", "graphc.wrapper/1"},
                           {"function", "sys.clock.wall_ms"},
                           {"inline", true},
                           {"calls", Array{"clock_gettime"}},
                           {"outcome", "result"}}},
        {"wrapper_rules",
         "Annotate every operation, listing C calls in sorted order. Only the named "
         "GraphC function with inline:true may issue the external. Use outcome result, "
         "status (failure=status or error), handle for create, release (failure=false) "
         "or infallible with a reason. Check the GraphC function's outcome on every path. "
         "A transport can declare graphc.transport-wrappers/1 with calls and failure "
         "for each callback. Native behavior remains trusted."},
        {"buffered_abi", packages::BufferedNativeABI},
        {"buffered_symbol", "graphc_native_2_ID"},
        {"buffers", "Use graphc.native/2 for bounded transfers. See topic capabilities. "
                    "Read GCNativeCallV2.inputs by parameter index. Fill output and set "
                    "written. All transfer pointers expire at callback return."},
        {"package_format", packages::Manifest::NativeFormat},
        {"typed_options_package_format", packages::Manifest::TypedOptionsFormat},
        {"forwarding_package_format", packages::Manifest::ForwardingFormat},
        {"forwarding",
         "A graph-only package may declare one direct native_dependency. "
         "The launcher links that provider. Local external sites are forbidden."},
        {"typed_options_resolution", packages::TypedOptionsResolution},
        {"resource_links", packages::ResourceLinks},
        {"obligation_links", packages::ObligationLinks},
        {"approved_resolution", packages::ApprovedResolution},
        {"resource_policy",
         "Use protocols keyed by operation. Creators declare lifetime "
         "owned, shared or lease and optional initial state to. Borrow and release "
         "can require from. Borrow may transition to. Use retain:true for a shared "
         "reference and discard:true for a failed lease."},
        {"links_format", packages::NativeLinks},
        {"resolution_format", packages::NativeResolution},
        {"handle", packages::nativeHandle().value()},
        {"targets", packages::adapterTargets()},
        {"max_resources", packages::MaxNativeResources},
        {"max_calls", protocol::MaxCalls},
        {"header", "graphc/Runtime/NativeBinding.h"},
        {"contract_example",
         Object{{"abi", packages::NativeABI},
                {"library", "probe"},
                {"version", "1"},
                {"targets", packages::adapterTargets()},
                {"assumptions", Array{"Trust the adapter to return Celsius."}},
                {"operations", Object{{"sensors.temperature", std::move(operation)}}}}},
        {"links_template", Object{{"format", packages::NativeLinks},
                                  {"target", Target::native().triple},
                                  {"max_resources", 0},
                                  {"bindings", Object{{"probe", std::move(binding)}}}}},
        {"transport",
         Object{{"abi", packages::TransportABI},
                {"package_format", packages::Manifest::TransportFormat},
                {"resolution_format", packages::ServiceResolution},
                {"header", "graphc/Runtime/Transport.h"},
                {"contract_example",
                 Object{{"abi", packages::TransportABI},
                        {"library", "stream"},
                        {"version", "1"},
                        {"capability", "stream.accept"},
                        {"options", Array{"config"}},
                        {"effects",
                         Array{"filesystem.read", "network.receive", "network.transmit"}},
                        {"targets", packages::adapterTargets()},
                        {"assumptions", Array{"Trust the operator's stream adapter."}}}},
                {"links_template", Object{{"format", packages::ServiceLinks},
                                          {"target", Target::native().triple},
                                          {"max_resources", 0},
                                          {"bindings", Object{}},
                                          {"transport", std::move(transport)}}},
                {"execution",
                 "Use --service with a pinned transport. Pass its --grant NAME and "
                 "all --option NAME /absolute/path entries at launch. The supervisor "
                 "negotiates before accepted and owns one stream per peer."}}},
        {"options", "Plain option labels require absolute paths. graphc.package/4 also "
                    "accepts {name,kind} for environment, hostname, address and port. Use "
                    "graphc.native-links/2 with library_dirs on every binding and transport "
                    "set to null for an ordinary command or plain TCP. The launcher must "
                    "supply each --option NAME VALUE exactly once. See "
                    "graphc/Runtime/NativeOptions.h."},
        {"discovery",
         "Use stdlib.find with external=native and trust_external=true to plan "
         "a linked call. Inspect graph.packages with verbose=true. Read manifest.native "
         "for operations, ownership, targets, effects and trusted assumptions. "
         "Call the exported functions and propagate their capabilities."},
        {"ownership", "value passes data. create returns a handle. borrow takes "
                      "one as its first argument. release takes one handle and returns bool. "
                      "The host checks adapter, resource kind and lifetime per invocation."},
        {"execution", "Use graphc build [DB] [--service] --native FILE --exe NEW_FILE. "
                      "The operator pins the package digest, target, adapter object SHA-256, "
                      "allowed system libraries and call limits. Launch with one --grant "
                      "NAME for each required operation. No automatic native grants."},
        {"trust", "The v1 binding key selects graphc_native_ID. For a local unpackaged call, "
                  "replace package and digest with contract. Review adapters and system "
                  "libraries separately. They run with the executable's OS permissions."},
        {"testing", "Use --record NEW_FILE on a linked command, then pass the recording "
                    "to graph.execute or a test. Use graphc.replay/2 for a capability "
                    "table containing buffers, graphc.replay/1 otherwise. Verification "
                    "never loads adapters. Replay only checks recorded behavior."}};
  }
  if (topic == "service") {
    auto signature = serviceSignature();
    Object empty{{"generation", 0}, {"nonce", 0}};
    return Object{
        {"format", ServiceFormat},
        {"entry", signature.description()},
        {"collection_entry", serviceSignature(Type::mut(Type::bytes())).description()},
        {"start", Object{{"kind", "start"},
                         {"listener", empty},
                         {"peer", empty},
                         {"port", 0},
                         {"size", 0}}},
        {"state", "Replace both i64 state positions with the same inline type of at most "
                  "57 slots. Zero initially or pass --state JSON. Only state and buffered "
                  "input survive a step. Omit memory if unused."},
        {"collection_state", "For mut<State> supply --state JSON. The handler mutates "
                             "the collection and returns only the action. Each validated "
                             "step saves checked contents. Capacity resets on import."},
        {"limits",
         Object{{"max_input_bytes", MaxInputBytes},
                {"max_output_bytes", MaxOutputBytes},
                {"max_state_bytes", MaxCollectionBytes},
                {"max_seed_json_bytes", MaxServiceSeedJSON},
                {"max_inline_state_slots", MaxSlots - signature.parameters[0].width()},
                {"max_connection_steps", MaxConnectionSteps},
                {"max_backlog", MaxServiceBacklog},
                {"max_timeout_ms", MaxServiceTimeoutMs},
                {"max_connections", MaxServiceConnections},
                {"max_concurrency", MaxConcurrentPeers},
                {"max_workers", MaxServiceWorkers},
                {"max_buffer_bytes", MaxServiceBufferBytes},
                {"default_buffer_bytes", DefaultServiceBufferBytes},
                {"default_shutdown_ms", DefaultShutdownMs},
                {"default_step_ms", DefaultStepMs},
                {"default_handshake_ms", DefaultHandshakeMs},
                {"default_connection_ms", DefaultConnectionMs}}},
        {"seed", "Use --state - to read a single bounded JSON seed from stdin through EOF "
                 "before the listener opens. Keep private state out of command arguments."},
        {"transport", "TCP by default. Use --native with graphc.native-links/2 to pin a "
                      "package transport. Set --handshake-ms at launch. Negotiating peers "
                      "occupy admission slots. See topic native for grants and ABI."},
        {"http", "Use http.read_request(max_body_bytes). Status 0 needs more input, "
                 "200 can be routed with http.route, otherwise emit the error status. "
                 "http.respond writes a binary body and handles HEAD."},
        {"steps",
         "Find net.advance for default transitions. On received, inspect input "
         "and return net.receive for more bytes or emit the response and return "
         "net.send. Both use the event peer. Copy handles intact. Stop on shutdown."},
        {"scheduling",
         "One peer by default. --concurrency N opens an accept window. "
         "Shared state serializes graph steps while sockets progress together. "
         "--state-scope peer starts each task with a private copy of --state "
         "and permits --workers N parallel steps. No shared writes or retries."},
        {"backpressure", "Pause accepts at capacity. Bound each input and response with "
                         "--peer-bytes and total retained payloads with --buffer-bytes. "
                         "An over-budget peer disconnects. --shutdown-ms bounds draining."},
        {"runtime", "Receive appends to input until send "
                    "or close. Only send accepts output and requires nonempty bytes. "
                    "Size counts bytes in the last operation. Timeout and disconnected "
                    "retire the peer. State commits before I/O. Count sends on sent."},
        {"supervisor_effects", Array{"network.bind", "network.listen", "network.accept",
                                     "network.receive", "network.transmit", "network.close"}},
        {"grant", "Require one --listen IPv4:PORT or [IPv6]:PORT at launch. Port 0 selects "
                  "a free port. Read the listening event on stdout. No outbound connect."},
        {"shutdown", "Use SIGINT, SIGTERM, --max-connections N or net.stop. Bound steps with "
                     "--step-ms and the entire peer lifetime with --connection-ms."},
        {"testing", "Use graph.execute with args [event,state] and input bytes to test a "
                    "single step without I/O. Unit tests require expected_output and replay "
                    "for external calls. See topic native for standalone bindings."},
        {"build", "graphc build --service --entry main --policy tested --exe server"},
        {"launch", "./server --listen 127.0.0.1:0"}};
  }
  if (topic == "stdlib") {
    Array tools;
    for (auto &tool : methods())
      if (tool.name.starts_with("stdlib.") && options.tools.includes(tool.name))
        tools.emplace_back(tool.name);
    Object triple{{"array", "i32"}, {"length", 3}};
    return Object{
        {"operations", tools},
        {"records",
         Array{library::Capability, library::Specification, library::Implementation,
               library::Evidence, library::Applicability, library::Resolution,
               library::Dataflow, library::Bounded, library::SelectedResult,
               library::CheckedFlow, library::Hierarchy, library::Generic}},
        {"catalog", "Install a launcher-selected package set. Only direct exports and local "
                    "bindings are selectable."},
        {"hierarchy", "In stdlib.compose use goals and step.goal for a pure hierarchy, "
                      "or partition=2 and a root test for automatic decomposition. "
                      "Checks and pins every subplan before proposing one batch."},
        {"coverage", "Use stdlib.coverage to count current proofs, tests and missing "
                     "contracts per export. Filter by package or root. verify checks only "
                     "contracts. No assumption about adequacy or live adapters."},
        {"discovery", "Use stdlib.search for lexical hints. stdlib.find checks typed "
                      "requirements. Pass a request object or up to eight requests. Use "
                      "offset, limit, verbose and a pinned snapshot."},
        {"example", Object{{"input", triple},
                           {"output", triple},
                           {"properties", Array{"sorted", "permutation"}},
                           {"effects", Array{}},
                           {"constraints", Object{{"allocations", 0}}},
                           {"evidence", Array{"formal_proof"}}}},
        {"types", "Use input for one argument or params for a list. A repeated $T must have "
                  "one binding. Use {var:T,requires:integer} or {var:N,min:1,max:4} for "
                  "constrained variables."},
        {"generics", "stdlib.get_generics lists checked families. Use concrete params for "
                     "automatic inference or generic with bindings {T,N} for a specific "
                     "family. stdlib.specialize returns changes for selected instances. "
                     "stdlib.generalize checks a local representative and declaration."},
        {"status", Array{"compatible", "conditional", "incompatible", "unknown"}},
        {"contracts", "Use typed requires and ensures predicates from topic contract. Named "
                      "properties expand to typed predicates. Only proved implications "
                      "discharge formal requirements."},
        {"properties",
         Array{"sorted", "permutation", "stable", "length_preserved", "identity",
               "nonnegative", "positive", "total", "modular_sum", "big_endian_u16"}},
        {"evidence",
         Array{"type_check", "effect_analysis", "memory_analysis", "execution_analysis",
               "complexity_analysis", "resource_analysis", "formal_proof", "unit", "property",
               "fuzz", "integration", "target_validation"}},
        {"targets", Target::triples()},
        {"target_validation",
         "LLVM object emission only. Worker tests require a matching native target."},
        {"counterexamples", "Use stdlib.get_counterexamples with id and a proposed law. "
                            "Set retain to propose a local challenge after a refutation. "
                            "Apply its changes with specification authority."},
        {"effects",
         "effects permits operations. [] requires purity. required_effects requires actual "
         "operation sites, which may be conditional. Choose external live, native or replay "
         "and trust_external for declared assumptions. Native plans need a separate "
         "operator link. Only the launcher grants live access."},
        {"resources",
         "Use stdlib.estimate_resources by implementation or program id. sizes.arguments "
         "bounds lengths or nonnegative i64 values. sizes.input_bytes bounds input. "
         "Constraints include allocations, auxiliary_memory, temporary_memory, "
         "input_storage, "
         "output_bytes, "
         "execution_steps, loop_iterations, calls, call_depth, comparisons, complexity and "
         "memory_complexity. "
         "Complexity classes are constant, logarithmic, linear, n_log_n, quadratic or cubic. "
         "Steps count typed expressions and loop trips, separate from CPU instructions."},
        {"constraints",
         "Resource maxima accept verified upper bounds. Measurements remain observations. "
         "Numeric filters include numeric, precision_bits, width_bits and rounding. Latency "
         "ranking uses static graph size as a proxy."},
        {"composition",
         "stdlib.compose plans up to eight calls. For dataflow supply params, output and "
         "steps with args from [arg,i], [step,i], [literal,type,value] or "
         "[field,source,key]. "
         "Use when and otherwise for a conditional call. Set result_step to return an "
         "earlier value after all calls, including cleanup. For a Result output set "
         "recovery to graphc.obligations/1. Steps accept expect for integer success, "
         "error for the failure value and defer for a cleanup step. Result sources "
         "supply their checked success values. Use via for pipeline "
         "intermediates "
         "and test for a wrapper test. Plans and replay report compatibility_scope. "
         "Request ensures or a named law for a checked_contract. A safety proof alone "
         "leaves end_to_end_behavior_unproved. Inspect obligations and review changes with "
         "graph.preview before graph.batch or graph.stage_review."},
        {"resolution", "stdlib.specialize accepts a request or a resolution with a pinned id "
                       "and revision. Inspect domain and obligations on replay. "
                       "Compile the returned entry with the selected triple. A "
                       "changed pin requires explicit reselection."},
        {"promotion", "stdlib.propose requires subject and description {key,description}. "
                      "Supply a contract UUID if ambiguous and replace to require "
                      "compatibility. Staging requires specification access."}};
  }
  if (topic == "packages")
    return Object{
        {"manifest", Object{{"format", packages::Manifest::Format},
                            {"name", "demo.app"},
                            {"version", "1.0.0"},
                            {"dependencies", Object{{"demo.math", "^1.0.0"}}}}},
        {"lock_format", packages::Lockfile::Format},
        {"application",
         Object{{"enabled", options.application.has_value()},
                {"write",
                 options.application.has_value() && options.access == Access::Specification},
                {"format", ApplicationHost::Format},
                {"checked_format", ApplicationHost::CheckedFormat},
                {"checked_adapters", ApplicationHost::CheckedAdapters},
                {"obligations", Object{{"format", packages::Obligations},
                                       {"operations", Object{}},
                                       {"params", Array{}},
                                       {"result", Object{}}}},
                {"policy_help",
                 "In graphc.app/2 declare obligations. Use graph.app_obligations "
                 "for unmatched tickets and errors. Each graphc.operation/1 "
                 "declares effect, optional start/use, must_check, retry, "
                 "timeout_ms, params and result with unit and labels. For a bounded "
                 "sequence of writes on a borrowed native resource, graphc.operation/2 "
                 "declares protocol_write, use and max_calls. A supplemental package rule "
                 "requires separate operator approval of the merged policy. "
                 "Inspect stats.obligation_summary_executions and obligation_summary_reused. "
                 "A reused summary still counts against all path budgets. Optional "
                 "obligations.analysis_visits sets the traversal budget from 1 to 250000 "
                 "(default 100000) and reports the count."},
                {"manifest", "graphc.app.json"},
                {"lock", "graphc.lock"},
                {"templates", Array{"command", "service", "tasks"}},
                {"task_group", taskHelp()},
                {"source",
                 "Edit graph.json, tests.json and optional contracts.json. The application "
                 "entry is a local UUID or $alias. Map imports to [package, export]."},
                {"workflow",
                 "Preview graph.app_add with packages mapping names to ranges. Repeat with "
                 "if_review. Run graph.app_test, graph.app_preview and graph.app_build. Use "
                 "graph.app_run for a command or a service step in the worker."}}},
        {"workspace",
         Object{{"enabled", options.workspace.has_value()},
                {"write",
                 options.workspace.has_value() && options.access == Access::Specification},
                {"format", PackageWorkspace::Format},
                {"manifest", "graphc.workspace.json"},
                {"lock", "graphc.workspace.lock"},
                {"adapter", PackageWorkspace::AdapterFormat},
                {"test_bytes", PackageWorkspace::BytesFormat},
                {"byte_parts",
                 "Use {graphc.bytes/1:[text,0,255]} in test args, expected, input, "
                 "expected_output or replay. Text contributes its UTF-8 bytes."},
                {"author",
                 "Use graph.package_init with name to scaffold a tested member. "
                 "Edit graph.json, tests.json, optional contracts.json and exports.json."},
                {"build",
                 "Use graph.package_test or graph.package_preview with optional member. "
                 "Use a full review with graph.package_build if_review. "
                 "Use locked=true for reproducibility. Check graph.package_audit."},
                {"edit",
                 "Preview graph.package_add or graph.package_upgrade. Supply dependency, "
                 "optional range and consuming member. Repeat with if_review to apply. "
                 "A local catalog does not change installed packages."}}},
        {"native",
         "graphc.package/2 declares typed native imports. graphc.package/3 declares a "
         "supervisor transport. See topic native."},
        {"trusted_releases", options.sources ? options.sources->catalog().size() : 0},
        {"standard_library",
         "Use graphc stdlib list for public symbols and graphc stdlib "
         "build DIR --config FILE to verify a local catalog. Launch "
         "with --packages FILE and resolve std.* like other dependencies."},
        {"versions", "Use full semantic versions, *, ^, ~ or space-separated comparators. "
                     "Use || between alternatives. Releases can be pinned with a lock."},
        {"trust",
         "Only the launcher configures local index digests. No request can fetch a URL, "
         "install a provider or change an execution grant."},
        {"workflow", "Inspect graph.package_catalog, then graph.package_resolve. Preview "
                     "graph.package_install or graph.package_update. Use graph.stage_review, "
                     "or repeat the request with tx, preview=false and if_review. Publish "
                     "with graph.commit."},
        {"calls", "Use graph.packages for function UUIDs. Call direct dependencies' exported "
                  "functions by UUID. Installed bindings are immutable."},
        {"upgrade", "Specification access required. Preserve exports, verify the full graph "
                    "and prove equivalence of affected existing exports before staging."}};
  if (topic == "memory")
    return Object{
        {"effect", "Declare memory in the sorted effects list for collection types and "
                   "operations. Use input for input_view and output for emit_bytes as well."},
        {"owners", Array{Object{{"vector", "i64"}}, "string", "bytes",
                         Object{{"map", Array{"i64", "u64"}}}, Object{{"set", "i64"}}}},
        {"parameters", Array{Object{{"view", "bytes"}}, Object{{"mut", "string"}}}},
        {"values", "Pass a JSON array for a vector or set, key/value records for a map, a "
                   "UTF-8 string for string or {\"hex\":\"00ff\"} for bytes. Keys are "
                   "unique and either inline or owned strings. Vectors, map values and "
                   "records may own other collections."},
        {"nested", "Use move when inserting an existing child. Lookup accepts a string "
                   "owner or view. At, field and get lend owned children. Mut may reborrow "
                   "a child of an exclusive parent. Map keys are always read-only. "
                   "Replace record fields with put_field. Extend only copies inline items."},
        {"stream", "Use graph.execute with args [state], stream {chunk_bytes, lines} and "
                   "input, input_digest or stream.fixtures. The entry takes mut<State>, "
                   "i64 page and bool draining, with input, memory and output effects. "
                   "Return true until the last drain. Use graph.output for the result."},
        {"ownership", "Bind an owner with let. Use move to transfer it once. Unmoved owners "
                      "are released at scope exit. Drop releases early. Borrow and slice "
                      "create immutable views for a lexical scope. Mut binds an exclusive "
                      "local 0 for its body. Views cannot escape or overlap writes."},
        {"example",
         Array{"let", Array{"alloc", "bytes", 16},
               Array{"let",
                     Array{"mut", Array{"local", 0}, Array{"push", Array{"local", 0}, 65}},
                     Array{"move", Array{"local", 1}}}}},
        {"allocation",
         Array{Array{"alloc", "type", "reserve"},
               Array{"text_literal", "static UTF-8 string"},
               Array{"bytes_literal", "static UTF-8 string"},
               Array{"try_alloc", "alloc, utf8, owned literal or owned record",
                     "success with local 0", "fallback"},
               Array{"reserve", "mut", "capacity"}, Array{"try_reserve", "mut", "capacity"},
               Array{"try_push", "mut", "item"}}},
        {"iteration", Array{Array{"range", "start", "exclusive end"},
                            Array{"each", "collection or range", "initial",
                                  "step with accumulator 0, item 1, index 2"}}},
        {"access",
         operations({Op::InputView, Op::Borrow, Op::Length, Op::Capacity, Op::At, Op::Slice,
                     Op::Contains, Op::Get, Op::GetOr, Op::EmitBytes, Op::Utf8})},
        {"exclusive",
         operations({Op::Push, Op::Extend, Op::TryExtend, Op::Put, Op::PutField, Op::Insert,
                     Op::TryInsert, Op::Remove, Op::Sort, Op::SortBy, Op::Clear})},
        {"accounting", operations({Op::MemoryUsed, Op::MemoryPeak, Op::MemoryLimit})},
        {"memory_bytes", options.runner.memoryBytes},
        {"default_memory_bytes", DefaultMemoryBytes},
        {"max_memory_bytes", MaxMemoryBytes},
        {"descriptor_bytes", static_cast<size_t>(GC_DESCRIPTOR_BYTES)},
        {"cost", "Each owner costs one descriptor plus reserved capacity times the "
                 "element size. A byte costs 1 byte, a Unicode scalar 4, and an inline "
                 "word 8. Add 8 bytes per reserved map or set entry for the index. "
                 "Input views and slices consume no arena bytes."},
        {"proofs", "Contracts and equivalence support read-only sequences, ranges, slices, "
                   "maps and sets. Contracts on call-free entries with inline parameters and "
                   "results can also check local sequence and table mutations, allocation "
                   "recovery, and sorting up to 32 statically bounded rows. For nested "
                   "ownership see storage congruence in topic equivalence. Use memory_limit "
                   "in requires or ensures "
                   "and memory_used or memory_peak in ensures. A fresh_arena proof "
                   "cannot be used as a callee assumption."},
        {"max_collection_bytes", MaxCollectionBytes},
        {"execution",
         "graph.execute may lower memory_bytes per case. The memory report includes "
         "budget_bytes, peak_bytes and allocations. Try operations recover from a failed "
         "allocation. Other allocation failures abort the batch."}};
  if (topic == "capabilities") {
    Object caps{{"sensors.temperature", Object{{"params", Array{"u32"}}, {"result", "f64"}}}};
    return Object{
        {"capabilities", caps},
        {"buffered_example", Object{{"params", Array{Object{{"view", "bytes"}}, "i64"}},
                                    {"result", "string"},
                                    {"buffers", Object{{"lifetime", "call"},
                                                       {"inputs", Array{4096, 0}},
                                                       {"result", 8192}}}}},
        {"buffers", "Declare memory. Borrow immutable views for one call. Return a new "
                    "owner. Use bytes, string or vector<i64>. Provide byte limits per "
                    "parameter and result, zero for inline values only. UTF-8 counts "
                    "bytes. Vector limits are multiples of eight."},
        {"max_input_bytes", MaxExternalBytes},
        {"max_result_bytes", MaxExternalBytes},
        {"buffered_replay_format", BufferedReplayFormat},
        {"expression", Array{"external", "sensors.temperature", Array{"literal", "u32", 42}}},
        {"declare", "Optional function payload field. Declare the same name and resolved "
                    "interface in every caller and export. Use dot-separated labels."},
        {"grants", options.grants ? options.grants->describe() : Object{}},
        {"standalone", "See topic native for operator-selected, linked adapters."},
        {"live", "Only graph.execute with live=true and matching host grants can perform "
                 "real I/O. Calls may have lasting effects even if a later call fails."},
        {"testing", "Supply the replay field returned by live execution to graph.execute "
                    "or graph.add_test. Case, order, operation, arguments and types must "
                    "match exactly. Verification never invokes a provider."},
        {"replay", Object{{"format", ReplayFormat},
                          {"capabilities", caps},
                          {"calls", Array{Object{{"case", 0},
                                                 {"name", "sensors.temperature"},
                                                 {"args", Array{42}},
                                                 {"result", 18.5}}}}}},
        {"max_capabilities", MaxCapabilities},
        {"max_calls", protocol::MaxCalls},
        {"max_replay_bytes", MaxReplayBytes}};
  }
  if (topic == "overview") {
    Array kinds, edges;
    for (int i = 0; i <= static_cast<int>(NodeKind::Environment); ++i)
      kinds.emplace_back(name(static_cast<NodeKind>(i)));
    for (int i = 0; i <= static_cast<int>(DependencyKind::Environment); ++i)
      edges.emplace_back(name(static_cast<DependencyKind>(i)));
    return Object{
        {"topics", topics()},
        {"wire", WireVersion},
        {"semantics", SemanticsVersion},
        {"node_kinds", std::move(kinds)},
        {"edge_kinds", std::move(edges)},
        {"workflow", Array{"graph.begin", "graph.batch", "graph.verify", "graph.commit"}},
        {"draft", "Pass tx to every draft operation in the same process."},
        {"review", "Inspect graph.preview or graph.refactor, then send tx and review to "
                   "graph.stage_review in this session. Use if_review across sessions."},
        {"example", "Use the example topic's changes with graph.batch on an empty store."}};
  }
  if (topic == "equivalence") {
    return Object{
        {"compare", "Call graph.equivalence with id and target in one view. Supply from "
                    "to resolve id at a prior commit. Omit target for the same UUID "
                    "relative to from or the draft base."},
        {"observations", "Equal resolved signatures, first guard reason, successful return "
                         "and output bytes for every canonical argument and byte input. "
                         "Failure locations and discarded partial output may differ."},
        {"requires", "Optional total precondition with a nonempty domain. Only the "
                     "standalone comparison accepts a restricted domain."},
        {"contracts", "Optional left_contracts and right_contracts name contracts proved "
                      "in each view. Replace the corresponding root or reachable callee "
                      "with its guarantees. Cover each reachable application."},
        {"storage_congruence",
         "An unconditional comparison can preserve nested ownership, "
         "writes and allocation behavior by matching their typed "
         "operations in order. Changed pure helpers and scalar fragments "
         "need full-domain proofs. Contract cuts are excluded."},
        {"limits", "Exact expansion supports acyclic calls and folds up to 64 iterations. "
                   "For larger helpers, the checker can share unchanged non-writers or "
                   "use supplied contracts. External capabilities have no formal model."},
        {"results", "Only proven succeeds. Disproven includes a concrete counterexample in "
                    "details. An abstract counterexample indicates unknown. Timeout and "
                    "unsupported also block staging."},
        {"refactor", "Set equivalence to true in graph.refactor to check all affected "
                     "existing functions and callers. An object with roots checks only "
                     "those functions and can include left_contracts and right_contracts."}};
  }
  if (topic == "refactor") {
    auto x = Object{{"bind", "x"}, {"type", "i64"}};
    Array pattern{"mul", x, 2};
    return Object{
        {"find", Object{{"pattern", pattern}, {"limit", 5}}},
        {"scope", "Choose id, ids or export module. An expression_id also needs id. "
                  "Use a branch, snapshot or tx. Results are paged by limit and offset."},
        {"patterns",
         "Use a prefix expression. Operand objects accept bind, any, operation, "
         "type, target and capability. Repeated names require equal subtrees "
         "with the same free locals. Literal data and type descriptors stay opaque."},
        {"modes",
         Object{
             {"expressions",
              "Default. Filter by pattern, operation, type, target, capability or group."},
             {"duplicates", "Group typed subtrees. Pass group to expressions or a step. "
                            "Defaults to min_size 3, min_count 2."},
             {"callers", "Transitive callers of target."},
             {"capability",
              "Direct external uses and their transitive callers. Supply capability."},
             {"unused_parameters", "Parameter indices absent from the implementation."},
             {"unreachable", "Functions outside exports and optional roots."},
             {"unused",
              "Declarations also unneeded by obligations, other retained nodes and policy."},
             {"impact",
              "Reverse dependencies of id or ids, including obligations and exports."}}},
        {"preview", Object{{"steps", Array{Object{{"action", "extract"},
                                                  {"name", "double"},
                                                  {"pattern", pattern}}}}}},
        {"replace",
         Object{{"action", "replace"},
                {"pattern", pattern},
                {"replacement", Array{"add", Object{{"use", "x"}}, Object{{"use", "x"}}}}}},
        {"safety",
         "Replacement templates control evaluation and may change behavior. "
         "Prefer explicit expect counts. Nested matches need overlap outermost "
         "or innermost. Set equivalence to true to require a proof of unchanged behavior. "
         "See topic equivalence."},
        {"inline", "Set target to the callee UUID. The optional scope selects callers. "
                   "Each argument is evaluated once in order. The declaration remains."},
        {"signature", "Supply id and params in new order. Use old indices, {type,default} "
                      "for additions or {from,type} for numeric conversions. Optional result "
                      "changes use numeric casts. An explicit body uses the new signature."},
        {"prune", "Remove unused declarations. Supply ids to restrict deletion, or roots "
                  "to supplement exports. Signature changes and removal require "
                  "specification access."},
        {"workflow",
         "graph.refactor previews 1..32 steps in order. Review affected and "
         "impact. Send tx and review to graph.stage_review, then graph.commit. "
         "For cross-session replay supply the same steps, tx, preview false and if_review."},
        {"verify",
         "Defaults to true. A failed check leaves the draft untouched. Set false "
         "to defer full verification to commit. Type and permission checks still run."}};
  }
  if (topic == "layout") {
    auto layout = NodeID::named("graphc.api.example.point");
    auto shape = Type::record({{"x", Type::I64}, {"y", Type::I64}});
    auto ref = typeRef(layout);
    return Object{
        {"change", create(makeType(layout, shape), "point")},
        {"composite",
         create(typeNode(NodeID::named("graphc.api.example.segment"),
                         Object{{"format", TypeDefinition::Composite},
                                {"layout", Object{{"array", ref}, {"length", 2}}}}),
                "segment")},
        {"reference", ref},
        {"interface", Object{{"params", Array{ref}}, {"result", ref}}},
        {"literal", Array{"literal", ref, Object{{"x", 3}, {"y", 4}}}},
        {"scope",
         "Use a reference anywhere in function signatures and in literal, vector, cast, ok "
         "or error "
         "type slots. Query resolved_interface or resolved_layout for the concrete shape."},
        {"constraints",
         "Use graphc.type/2 for composites containing refs. Exports and predicates "
         "require concrete types. Layout edits require specification access."}};
  }
  if (topic == "constant") {
    auto id = NodeID::named("graphc.api.example.table");
    auto table = makeConstant(id, Type::array(Type::I64, 3), Array{2, 3, 5});
    return Object{
        {"change", create(table, "primes")},
        {"read", Array{"const", id.str()}},
        {"lookup", Array{"at", Array{"const", id.str()}, Array{"arg", 0}}},
        {"static_text",
         "Write long templates with [\"emit_text\",\"<h1>Title</h1>\"] "
         "in a function with the output effect. Text occupies no inline slots."},
        {"types", "Use a descriptor from topic types. Value must match the descriptor."},
        {"access",
         "For types containing ref use graphc.constant/2. Layout edges are derived "
         "from resources.type. Changes to existing data require specification access."},
        {"scope",
         "Function bodies only. Contracts and test predicates use independent literals."}};
  }
  if (topic == "input")
    return Object{
        {"max_bytes", MaxInputBytes},
        {"max_chunk_bytes", MaxChunkBytes},
        {"persist",
         "Use graph.fixture with tx and input_digest to stage graph constants. "
         "Use the returned reference as input or expected_output. "
         "Stored fixture bytes travel with graph archives and related signed test caches."},
        {"start", Object{{"bytes", 3}, {"data", Object{{"hex", "ff00"}}}}},
        {"continue", Object{{"upload", "handle from start"}, {"offset", 2}, {"data", "a"}}},
        {"complete",
         "Pass digest as input_digest on graph.execute. Reuse it within this session."},
        {"replace", "One pending upload and one complete input. A new start cancels the "
                    "pending upload."},
        {"copy",
         "Use graph.input with output_digest from the last execution to reuse the bytes."},
        {"pin", "Optional expect_digest on start or copy checks the input-bytes digest."}};
  if (topic == "policy") {
    Object result{
        {"access",
         options.access == Access::Specification ? "specification" : "implementation"},
        {"protected",
         "Existing obligations, signatures, effects, assertions, constants, export modules "
         "and node removal."},
        {"default", "Check types and effects. Satisfy every attached obligation."},
        {"tested", "Default plus a unit test for each function."},
        {"critical", "Default plus a proven contract for each function."},
        {"release", "Default plus an integration test and reproducible native objects."},
        {"worker_timeout_ms", options.runner.timeout.count()},
        {"memory_bytes", options.runner.memoryBytes},
        {"worker_isolation", Runner::isolation()},
        {"solver_timeout_ms", options.solver.timeoutMs},
        {"solver_resource_limit", options.solver.resourceLimit},
        {"proof_gated_edits", options.proofGatedEdits},
        {"jobs", options.jobs},
        {"target", options.target.triple},
        {"targets", Target::triples()},
        {"optimization", options.target.optimization},
        {"cpu", options.target.cpu},
        {"runtime_profile", options.target.optimization == 6   ? "host-local-byte-buffers"
                            : options.target.optimization == 5 ? "portable-local-byte-buffers"
                            : options.target.optimization == 4 ? "host"
                            : options.target.optimization == 3 ? "portable"
                                                               : "baseline"},
        {"cache", options.cache == CacheMode::Persistent}};
    options.policy.identify(result, "publication");
    result["require"] = describeRequirements(options.policy.global());
    result["subjects"] = options.policy.subjects().size();
    if (!options.policy.analyses().empty()) {
      result["format"] = options.policy.format();
      result["analyses"] = options.policy.analyses().size();
    }
    result["pins"] = options.policy.pins().size();
    if (auto digest = options.policy.publicInterface())
      result["public_interface"] = digest->hex();
    return result;
  }
  const auto fn = NodeID::named("graphc.api.example.increment");
  const auto claim = NodeID::named("graphc.api.example.contract");
  const auto test = NodeID::named("graphc.api.example.test");
  const auto proof = NodeID::named("graphc.api.example.proof");
  const Signature sig{{Type::I64}, Type::I64};
  Value body = Array{"add", Array{"arg", 0}, 1};
  Value post = Array{"eq", Array{"result"}, body};
  if (topic == "function") {
    return Object{
        {"payload", makeFunction(fn, sig, body).payload},
        {"tasks", "For a pure parallel entry use tasks in place of body. See topic tasks."},
        {"types", Array{"i8",     "i16",  "i32",    "i64",     "u8",    "u16",    "u32",
                        "u64",    "f32",  "f64",    "bool",    "array", "vector", "string",
                        "record", "enum", "result", "variant", "ref",   "bytes",  "map",
                        "set",    "view", "mut",    "range"}},
        {"max_parameters", MaxParameters},
        {"max_call_depth", MaxCallDepth},
        {"max_expression_depth", MaxExpressionDepth},
        {"max_expression_operations", MaxExpressionOperations},
        {"max_expression_slots", MaxExpressionSlots},
        {"max_descriptor_cost", MaxDescriptorCost},
        {"max_iterations", MaxIterations},
        {"max_proof_iterations", MaxProofIterations},
        {"effects",
         "Use a sorted subset of [\"input\",\"memory\",\"output\"]. Use [] for pure "
         "functions. Use infer to derive effects and inherited capabilities. See topic flow "
         "for named blocks, early returns, matching and scoped cleanup."},
        {"capabilities",
         "Optional map from operation name to interface. See topic capabilities."},
        {"max_input_bytes", MaxInputBytes},
        {"max_output_bytes", MaxOutputBytes},
        {"max_static_text_bytes", MaxStaticTextBytes},
        {"output",
         "[\"emit\",byte] appends one unsigned byte 0..255 and returns that i64. "
         "[\"emit_text\",\"<h1>Title</h1>\"] writes static UTF-8 verbatim, returning its "
         "byte count as i64. No memory effect or inline string capacity is needed. "
         "Execution returns output or outputs with digest, bytes, data and optional next. "
         "Read the rest with graph.output before executing again."},
        {"input", "With the input effect pass input as UTF-8 text or {\"hex\":\"00ff\"} to "
                  "execute and add_test. For large execution inputs see topic input. "
                  "Index bytes from zero, result 0..255."},
        {"expression",
         "Bare numbers infer i64, u64 above INT64_MAX, or f64 for decimal and exponent "
         "forms. Use literal for other types. Booleans are bare. Index arguments from zero. "
         "Example i32 comparison: [\"eq\",[\"arg\",0],[\"literal\",\"i32\",1]]. "
         "In graph.add_test args and graph.execute inputs pass plain numbers such as [1]."},
        {"forms",
         Array{Array{"arg", 0}, Array{"input_length"}, Array{"byte", "index"},
               Array{"emit", "byte"}, Array{"emit_text", "static UTF-8 string"},
               Array{"text_literal", "static UTF-8 string"},
               Array{"bytes_literal", "static UTF-8 string"},
               Array{"if", "condition", "yes", "no"}, Array{"assert", "condition", "value"},
               Array{"let", "initializer", "body"}, Array{"local", 0},
               Array{"fold", "static maximum", "count", "initial", "step"},
               Array{"call", "function UUID", "arguments..."},
               Array{"external", "capability name", "arguments..."},
               Array{"const", "constant UUID"}, Array{"literal", "type", "value"},
               Array{"cast", "numeric type", "expression"}}},
        {"locals", "Index from the innermost binding. A fold step binds local 0 to the "
                   "accumulator and local 1 to the zero-based iteration index."},
        {"loop", "Count must be between zero and the declared maximum, inclusive."},
        {"numeric",
         operations({Op::Add, Op::Sub, Op::Mul, Op::Div, Op::Lt, Op::Le, Op::Gt, Op::Ge})},
        {"integer_only", operations({Op::Rem, Op::BitAnd, Op::BitOr, Op::BitXor, Op::Shl,
                                     Op::LShr, Op::AShr})},
        {"integers", "Add, sub and mul wrap at the declared width. Div truncates toward "
                     "zero. Div and rem reject zero divisors and signed minimum with -1."},
        {"floats", "Round to nearest, ties to even. Zero divisors and nonfinite results "
                   "fail. Both signs of zero become positive zero."},
        {"cast", "Integer casts wrap. Float to integer truncates toward zero and checks "
                 "range. Other numeric casts round to nearest, ties to even."},
        {"equality", operations({Op::Eq, Op::Ne})},
        {"boolean", operations({Op::And, Op::Or, Op::Not})},
        {"bitwise",
         operations({Op::BitAnd, Op::BitOr, Op::BitXor, Op::Shl, Op::LShr, Op::AShr})},
        {"shifts", "Shift modulo the integer width. lshr fills with zeros, ashr "
                   "copies the high bit."},
        {"evaluation",
         "Strict left to right with lazy if and assert. Binary numeric operands require "
         "matching types. See topics types and memory for collection operations."}};
  }
  if (topic == "types") {
    Value tree =
        Object{{"variant", Object{{"leaf", Object{{"n", "i64"}}},
                                  {"pair", Object{{"left", "self"}, {"right", "self"}}}}},
               {"capacity", 7}};
    return Object{
        {"variant",
         Object{
             {"type", tree},
             {"value", Object{{"leaf", Object{{"n", 42}}}}},
             {"constructor", Array{"variant", tree, "leaf", Object{{"n", 42}}}},
             {"match", Array{"match", Array{"arg", 0}, Object{{"variant", "node"}},
                             Object{{"leaf", Array{"payload", "node", "n"}}, {"pair", 0}}}},
             {"rules", "Case labels map to fields. Use {} for an empty case. All cases "
                       "must be covered. Use self for recursive children and set capacity "
                       "in nodes only for recursive variants. A row is tag, subtree length "
                       "if recursive, and all nonrecursive fields. 64 slots total."}}},

        {"descriptors",
         Array{"i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "f32", "f64", "bool",
               Object{{"array", "i64"}, {"length", 3}},
               Object{{"vector", "u8"}, {"capacity", 16}}, Object{{"string", 8}},
               Object{{"record", Object{{"valid", "bool"}, {"value", "i64"}}}},
               Object{{"enum", Array{"missing", "disabled"}}},
               Object{{"ok", "i64"}, {"error", "bool"}}}},
        {"max_slots", MaxSlots},
        {"static_text", "Use emit_text for large output literals. Nested arrays share "
                        "the same flat slot limit. See topic function."},
        {"max_type_depth", MaxTypeDepth},
        {"limits",
         "Up to 64 inline slots per input list or result, 1..64 members. A result "
         "occupies its tag and both variants. Labels match [A-Za-z][A-Za-z0-9_]{0,62}."},
        {"values", "Use JSON numbers, arrays, Unicode strings, exact record fields, quoted "
                   "enum labels and objects with "
                   "a single ok or error field. Indices start at zero."},
        {"memory", "For runtime-sized collections with the memory effect, see topic memory. "
                   "An owner uses one slot and a view uses three."},
        {"sequences",
         "Bounded vectors and strings reserve one length slot and 1..63 elements. Strings "
         "index "
         "Unicode scalar values as i64. Length counts active elements. Append and concat "
         "fail if the result exceeds the left capacity. Slice preserves the source "
         "capacity and requires a valid start and count. Length, at and put also work "
         "on fixed arrays."},
        {"forms", Array{Array{"literal", "type", "value"},
                        Array{"array", "element..."},
                        Array{"vector", "element type", "capacity", "elements..."},
                        Array{"string", "capacity", "code points..."},
                        Array{"record", Object{{"field", "expression"}}},
                        Array{"length", "collection"},
                        Array{"at", "collection", "index"},
                        Array{"put", "collection", "index", "replacement"},
                        Array{"capacity", "sequence"},
                        Array{"append", "sequence", "element"},
                        Array{"concat", "left", "right"},
                        Array{"slice", "sequence", "start", "count"},
                        Array{"field", "record", "name"},
                        Array{"with", "record", "name", "replacement"},
                        Array{"ok", "error type", "value"},
                        Array{"error", "success type", "value"},
                        Array{"variant", "type", "case", Object{{"field", "expression"}}},
                        Array{"is_case", "variant", "case"},
                        Array{"case_field", "variant", "case", "field"},
                        Array{"node_count", "recursive variant"},
                        Array{"case_index", "variant", "sorted case labels"},
                        Array{"is_ok", "result"},
                        Array{"unwrap", "result"},
                        Array{"unwrap_error", "result"}}},
        {"semantics",
         "Updates produce new values. Record operands evaluate in field name order. "
         "Out-of-bounds indices and incorrect unwraps fail. Equality is structural."}};
  }
  if (topic == "expressions") {
    return Object{
        {"inspect", "Use graph.expressions with id, optionally filtered by operation or "
                    "call or const target UUID."},
        {"expression_id", "Each row includes a stable expression UUID. Pass expression_id "
                          "with the function id to find its current path after edits. "
                          "An ID absent from this view cannot select a replacement."},
        {"diff", "Pass a function id to graph.diff for added, removed, moved or changed "
                 "expressions. Inspect each side by expression_id in its own view."},
        {"merge", "Use graph.merge to combine disjoint edits. Expression conflicts include "
                  "the base expression_id and path in conflict_details."},
        {"paths", "Relative to the function body. Empty string selects the root. /1/2 "
                  "selects the second operand of the first operand in a binary tree. Only "
                  "expressions are selectable. Paths apply to a single revision."},
        {"scope",
         "Select by expression_id, path or site. Set verbose to retrieve a subtree, full "
         "type, parameters, effects and locals from innermost to outermost. depth limits "
         "rows relative to the selection."},
        {"example_body", body},
        {"extract",
         "Use graph.extract with tx, id, if_revision, name and either expression_id "
         "or path to make a new function. Inspect captures and contracts_to_review "
         "with preview, then supply helper_id to reuse the previewed UUID."},
        {"edits", Array{Object{{"path", "/2"}, {"body", 2}}}},
        {"mutate", "Pass tx, id, the current revision as if_revision and 1..256 disjoint "
                   "edits to graph.mutate. Each edit supplies body and either expression_id "
                   "or path. All selectors address the unmodified body."},
        {"diagnostics",
         "location gives the field, path and operation of an invalid "
         "expression when available. Resolve a positive site from a standalone error "
         "with graph.expressions at the same revision."}};
  }
  if (topic == "module") {
    auto revision = makeContract(claim, fn, true, post).revision;
    Module module{{{"increment", Export{fn, sig, {{claim, revision}}}}}, "increment"};
    return Object{
        {"change",
         create(module.node(NodeID::named("graphc.api.example.module")), "example_api")},
        {"use", "Append change to topic example's changes under specification authority."},
        {"exports",
         "1..256 unique names per module. Match target interface, effects and capabilities. "
         "Optional contracts pin contract UUIDs to local revision digests."},
        {"entry",
         "Optional default public name, at most one per snapshot. CLI name selection "
         "then ignores metadata. Use graph.exports and pass entry to graph.execute."},
        {"policy", "Only specification access can add or change an export module. "
                   "Checking its interface does not discharge contracts."}};
  }
  if (topic == "contract") {
    return Object{
        {"external", "A function declaring capabilities has no formal model. Its contracts "
                     "are unsupported even if a recording exists."},
        {"payload", makeContract(claim, fn, true, post).payload},
        {"proof_payload", makeProof(proof, claim).payload},
        {"smt",
         "Use graph.smt with the obligation id. Check every assumption first. Domain "
         "requires sat and violation requires unsat. Rendering never records a proof."},
        {"predicate", "Boolean expressions without calls, const, writes or assertions. Only "
                      "ensures can use [\"result\"]."},
        {"proof_index", "Use [\"proof_index\"] in ensures or invariant to prove a property "
                        "for every i64. All occurrences denote the same arbitrary value. "
                        "Guard reads with if and an explicit range."},
        {"output",
         "Writers may use [\"output_length\"] and [\"output_byte\",index] "
         "in ensures or invariant. Each claim observes only that call's bytes. Omit emit "
         "from predicates."},
        {"invariant", "Optional Boolean beside contract for one unconditional outer fold. "
                      "[\"local\",0] is the accumulator and [\"local\",1] the completed "
                      "iteration count. Prove initiation, preservation and the exit claim. "
                      "SAT may describe an unreachable state and yields unknown."},
        {"arena_calls",
         "Sorted subset of 1..8 assumption UUIDs. Check each closed memory "
         "body in the caller's arena. Expand all calls passing flat sequences. "
         "Its fresh-entry postcondition is never assumed at the call."},
        {"fresh_arena",
         "With flat collection arguments and memory effects, use memory_limit for imports "
         "and reservations. Argument expressions in ensures see the original data. Returned "
         "owners and borrowed inputs remain charged at memory_used."},
        {"projection", "Set projection to graphc.guarantee/1 beside contract. List 1..16 "
                       "proved assumptions for the same pure inline subject. Only the "
                       "requested domain and postcondition flow to downstream proofs."},
        {"assumptions",
         "Proved contract UUID references, not predicates. Use [] if none; "
         "put predicates in requires or ensures. Use one or more proved contracts "
         "per direct callee; preconditions must cover each reachable call. All applicable "
         "guarantees hold together."},
        {"structural_induction",
         "Omit self assumptions. Pure self-calls must meet the precondition and decrease "
         "[node_count,tree] on the first recursive variant parameter. Use the same measure "
         "in ensures."},
        {"scope",
         "Requires restricts the theorem. Runtime calls do not automatically check it."}};
  }
  if (topic == "test") {
    return Object{
        {"unit", makeTest(test, fn, {41}, 42).payload},
        {"integration",
         "Unit fields plus suite integration on a function calling another function."},
        {"property", makePropertyTest(test, fn, 42, 64, post).payload},
        {"fuzz", makeFuzzTest(test, fn, 42, 64).payload},
        {"mutation_test",
         "Verification and commit report bounded mutation checks by default. Set "
         "mutation_testing=false to opt out. Call graph.mutation_test on a local pure "
         "function for a focused run. Set request.generate to propose regression tests or "
         "use stage with tx to add them to a draft. Review expected results before commit."},
        {"replay", "Every suite for an external function requires a complete recording. "
                   "See topic capabilities. Tests never invoke live providers."},
        {"output", "Writers require expected_output in unit and integration tests. "
                   "Use UTF-8 or a hex object. Property predicates can inspect output_length "
                   "and output_byte."},
        {"max_cases", protocol::MaxCases},
        {"scope", "Examples and generated inputs provide empirical evidence. Fuzz checks for "
                  "guard failures."}};
  }
  if (topic == "batch") {
    Object function{{"kind", "function"},
                    {"id", "$inc"},
                    {"name", "increment"},
                    {"payload", makeFunction(fn, sig, body).payload}};
    Object example{
        {"id", "$sample"}, {"subject", "$inc"}, {"args", Array{41}}, {"expected", 42}};
    return Object{
        {"changes", Array{Object{{"op", "graph.create"}, {"args", std::move(function)}},
                          Object{{"op", "graph.add_test"}, {"args", std::move(example)}}}},
        {"declarations", "Use $name as a graph.create or graph.add_test id. Names match "
                         "[A-Za-z][A-Za-z0-9_]{0,62}. Up to 256 names per batch."},
        {"references", "Use $name for node UUIDs, including call and const targets. Forward "
                       "references are allowed. Names are local to the batch. Supply "
                       "expression_id as a literal UUID from graph.expressions."},
        {"refs", "Optional name to UUID map without the $ prefix. Supply existing or "
                 "predetermined IDs. Missing declarations receive fresh UUIDs."},
        {"review",
         "Send changes to graph.preview. Use its review and tx with graph.stage_review. "
         "Across sessions, repeat the changes with refs and if_review in graph.batch."}};
  }
  if (topic == "example") {
    return Object{{"changes", Array{create(makeFunction(fn, sig, body), "increment"),
                                    create(makeTest(test, fn, {41}, 42), "example"),
                                    create(makeContract(claim, fn, true, post), "successor"),
                                    create(makeProof(proof, claim), "prove_successor")}}};
  }
  std::string validTopics;
  for (const auto &entry : topics()) {
    if (!validTopics.empty())
      validTopics += ", ";
    validTopics += entry.string();
  }
  throw Error("topic",
              "unknown graph.describe topic '" + topic + "'; valid topics: " + validTopics);
}
} // namespace graphc::api
