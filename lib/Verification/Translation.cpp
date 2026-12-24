#include "../Semantics/Sites.h"
#include "Analysis.h"
#include "ClosedProgram.h"
#include "Device.h"
#include "LLVMExecution.h"
#include "LoopValidation.h"
#include "Machine.h"
#include "MachineLoop.h"
#include "TaskValidation.h"
#include "WasmProgram.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Lowering/GuardCodes.h"
#include <bit>
#include <llvm/ADT/APInt.h>
#include <unordered_map>
#include <unordered_set>
#ifdef GRAPHC_PRUNE_DIAGNOSTIC
#include "../../tests/Diagnostics/PruneCapture.h"
#endif
#ifdef GRAPHC_PRUNE_REPEAT_DIAGNOSTIC
#include "../../tests/Diagnostics/PruneRepeat.h"
#endif

namespace graphc::detail {
namespace {
using namespace symbolic;

// For unsigned n-bit x and positive d, let M = ceil(2^k/d). The
// nonnegative error x*(M*d-2^k)/(d*2^k) must be strictly below 1/d.
// Then floor(x*M/2^k) is exactly floor(x/d) even at a quotient boundary.
// Check the inequality in a wider integer before using the alternate form.
std::optional<Term> constantDivision(const Term &x, const Term &y) {
  uint64_t d;
  if (!y.simplify().is_numeral_u64(d) || !d)
    return {};
  if (std::has_single_bit(d))
    return z3::lshr(x, std::countr_zero(d));
  unsigned n = x.get_sort().bv_size();
  unsigned k = n + std::bit_width(d) - 1;
  llvm::APInt unit(3 * n + 2, 1), divisor(3 * n + 2, d);
  auto scale = unit.shl(k);
  auto m = (scale + divisor - unit).udiv(divisor);
  if (m.getActiveBits() > n || ((m * divisor - scale) * (unit.shl(n) - unit)).uge(scale))
    return {};
  auto product = z3::zext(x, n) * x.ctx().bv_val(m.getZExtValue(), 2 * n);
  return z3::lshr(product, k).extract(n - 1, 0);
}

// Congruence often suffices when comparing a software guard with a
// machine divide. This relaxation adds possible disagreement, never
// removes it. Only UNSAT is conclusive. Build bottom-up so nested calls
// share the relaxed operands as well as the final operation.
std::optional<Term> relaxedArithmetic(const Term &query, bool bounds) {
  auto &z = query.ctx();
  bool changed = false;
  std::unordered_map<unsigned, Term> done;
  Terms stack{query};
  while (!stack.empty()) {
    auto term = stack.back();
    if (done.contains(term.id())) {
      stack.pop_back();
      continue;
    }
    if (!term.is_app() || done.size() > 100000 || stack.size() > 16384)
      return {};
    z3::expr_vector args(z);
    bool different = false, pending = false;
    for (unsigned i = 0; i < term.num_args(); ++i) {
      auto arg = term.arg(i);
      if (!done.contains(arg.id())) {
        stack.push_back(arg);
        pending = true;
        break;
      }
      auto &rewritten = done.at(arg.id());
      args.push_back(rewritten);
      different |= !z3::eq(rewritten, arg);
    }
    if (pending)
      continue;
    // Only applications reach here. Reapplying the original declaration
    // preserves operator parameters and also works with Z3 4.8.
    auto decl = term.decl();
    auto op = decl.decl_kind();
    auto result = different ? decl(args) : term;
    if (op == Z3_OP_BSDIV || op == Z3_OP_BUDIV || op == Z3_OP_BSREM || op == Z3_OP_BUREM) {
      auto bits = term.get_sort().bv_size();
      if (bits <= 64) {
        // Truncating signed quotient is unsigned quotient of magnitudes
        // followed by modular sign correction. Zero extension and low
        // extraction let a guarded 32-bit fast path share the 64-bit model.
        bool sign = op == Z3_OP_BSDIV || op == Z3_OP_BSREM;
        bool rem = op == Z3_OP_BSREM || op == Z3_OP_BUREM;
        auto x = args[0], y = args[1];
        auto nx = sign ? x < 0 : z.bool_val(false), ny = sign ? y < 0 : z.bool_val(false);
        auto wide = z.bv_sort(64);
        // A separate remainder symbol avoids nonlinear terms. For constant
        // divisors with an exact quotient, expand x - (x/y)*y instead.
        auto alternative = sign ? std::optional<Term>{} : constantDivision(x, y);
        bool separate = rem && !alternative;
        auto arbitrary =
            z.function(separate ? "relaxed_urem" : "relaxed_udiv", wide, wide, wide);
        auto numerator = z3::zext(z3::ite(nx, -x, x), 64 - bits);
        auto denominator = z3::zext(z3::ite(ny, -y, y), 64 - bits);
        auto q = arbitrary(numerator, denominator);
        // Keep the range consequence needed when the processor divides
        // narrow operands in a wider register, including a zero high half.
        if (bounds) {
          auto inRange = z3::ule(q, numerator);
          if (separate)
            inRange = inRange && z3::ult(q, denominator);
          q = z3::ite(denominator == 0 || inRange, q, z.bv_val(0, 64));
        }
        auto mag = q.extract(bits - 1, 0);
        auto quotient = alternative ? *alternative : z3::ite(nx != ny, -mag, mag);
        result = separate ? z3::ite(nx, -mag, mag) : rem ? x - quotient * y : quotient;
        changed = true;
      }
    }
    if ((op == Z3_OP_FPA_TO_SBV || op == Z3_OP_FPA_TO_UBV) &&
        term.arg(0).decl().decl_kind() == Z3_OP_FPA_RM_TOWARD_ZERO) {
      // Preserve the actual range checks, guards and exceptional results.
      // Equal operands give equal conversions with the same signedness,
      // source precision, rounding mode and result width.
      auto sort = term.get_sort();
      auto name = "rtz_" + std::to_string(op) + "_" +
                  std::to_string(args[1].get_sort().fpa_sbits()) + "_" +
                  std::to_string(sort.bv_size());
      result = z.function(name.c_str(), args[1].get_sort(), sort)(args[1]);
      changed = true;
    }
    if ((op == Z3_OP_FPA_DIV || op == Z3_OP_FPA_ADD || op == Z3_OP_FPA_SUB ||
         op == Z3_OP_FPA_MUL) &&
        term.arg(0).decl().decl_kind() == Z3_OP_FPA_RM_NEAREST_TIES_TO_EVEN) {
      auto sort = term.get_sort();
      auto name = "ieee_rne_" + std::to_string(op) + "_" + std::to_string(sort.fpa_sbits());
      auto arbitrary = z.function(name.c_str(), sort, sort, sort);
      auto x = args[1].simplify(), y = args[2].simplify();
      // The SMT floating-point sort has one NaN value. Payload bits are
      // already unconstrained separately at every machine operation.
      if (op == Z3_OP_FPA_ADD || op == Z3_OP_FPA_MUL) {
        // Make a syntactic swap share one comparison in this solver context.
        // Keep the symbolic ordering for distinct terms with equal values.
        if (x.id() > y.id())
          std::swap(x, y);
        auto order = z3::ule(x.mk_to_ieee_bv(), y.mk_to_ieee_bv());
        result = arbitrary(z3::ite(order, x, y), z3::ite(order, y, x));
      } else
        result = arbitrary(x, y);
      changed = true;
    }
    done.emplace(term.id(), std::move(result));
    stack.pop_back();
  }
  if (changed)
    return done.at(query.id());
  return {};
}

bool hasConjunct(const Term &query, const Term &predicate) {
  for (unsigned i = 0; i < query.num_args(); ++i)
    if (z3::eq(query.arg(i), predicate))
      return true;
  return false;
}

// A proof of impossibility for even a subset of a path's conjuncts
// suffices to discard it. Keep loop bounds cheap when other conditions
// describe many earlier worker interactions. The full path still guards
// the final proof, including every call and every possible reply.
Term smallConjuncts(const Term &path) {
  auto result = path.ctx().bool_val(true);
  Terms pending{path.simplify()};
  unsigned budget = 256;
  while (!pending.empty() && budget--) {
    auto term = pending.back();
    pending.pop_back();
    if (term.is_and() && term.num_args() <= 64) {
      for (unsigned i = 0; i < term.num_args(); ++i)
        pending.push_back(term.arg(i));
      continue;
    }
    Terms work{term};
    std::unordered_set<unsigned> visited;
    while (!work.empty() && visited.size() < 64) {
      auto part = work.back();
      if (!part.is_app() || part.num_args() > 64)
        break;
      work.pop_back();
      if (!visited.insert(part.id()).second)
        continue;
      for (unsigned i = 0; i < part.num_args(); ++i)
        work.push_back(part.arg(i));
    }
    if (work.empty())
      result = result && term;
  }
  return result;
}

// Compare the independently interpreted ABI outcome with the semantics of
// the typed call graph. No runner output or candidate contract is assumed.
std::string validate(Context &ctx, NodeID id, const Value &request, const Target &target,
                     SolverOptions options, std::optional<NodeID> group = {}) {
  const auto args = request.isNull() ? Value(Object{}) : request;
  for (auto &[key, value] : args.object())
    if (key != "candidate" && key != "requires" && key != "stage")
      throw Error("field", "unexpected translation option: " + key);
  auto stage = args.find("stage") ? args.at("stage").string() : "llvm_ir";
  if (stage == "program") {
    if (args.object().size() != 1)
      throw Error("field", "program validation requires the original unrestricted entries");
    return validateProgram(ctx, id, target);
  }
  if (stage == "backend") {
    // Each stage checks the graph independently. A later pass may mask a
    // bad earlier translation, and a valid IR may have a bad object.
    auto parameters = args.object();
    parameters.erase("stage");
    Array checks;
    Object result;
    for (auto part : {"llvm_ir", "object"}) {
      if (std::string_view(part) == "object")
        parameters["stage"] = "object";
      auto bytes = ctx.query("validate_translation", id,
                             parameters.empty() ? Value{} : Value(parameters));
      result = decode(bytes).object();
      checks.emplace_back(Object{{"stage", part},
                                 {"artifact", hash("blob", bytes).hex()},
                                 {"status", result.at("status")}});
      if (result.at("status") != "proven") {
        result["failed_stage"] = part;
        break;
      }
    }
    result["stage"] = "backend";
    result["checks"] = std::move(checks);
    return encode(result);
  }
  bool object = stage == "object", browser = stage == "wasm";
  auto kernel = deviceTranslation(stage);
  bool checked = stage == "metal_checked" || stage == "webgpu";
  if (kernel.empty() && !object && !browser && stage != "llvm_ir")
    throw Error("field", "unknown translation stage, see graph.describe topic translation");
  auto candidate = args.find("candidate") ? NodeID::parse(args.at("candidate").string()) : id;
  Object report{{"format", "graphc.translation/1"},
                {"candidate", candidate.str()},
                {"target", target.identity()},
                {"stage", stage},
                {"machine_code_checked", false}};
  if (browser) {
    report["target"] =
        Object{{"triple", "wasm32-unknown-unknown"}, {"optimization", target.optimization}};
    report["linked_module_checked"] = false;
  }
  if (!kernel.empty()) {
    report["target"] = Object{{"device", stage}};
    report["device_binary_checked"] = false;
    report["boundary"] =
        checked ? "verified reference preflight and device source on successful rows"
                : "device source without a reference preflight";
    report["dispatch"] = kernel == "wgsl" ? "padded to 64 lanes" : "one lane per row";
    if (checked) {
      auto parameters = args.object();
      parameters["stage"] = stage == "webgpu" ? "wasm" : "backend";
      auto bytes = ctx.query("validate_translation", id, parameters);
      auto reference = decode(bytes).object();
      auto status = reference.at("status").string();
      reference["artifact"] = hash("blob", bytes).hex();
      report["reference"] = std::move(reference);
      if (status != "proven") {
        report["status"] = status;
        report["reason"] = "reference validation failed";
        report["failed_stage"] = "reference";
        if (status == "unknown")
          ctx.nonReusable();
        return encode(report);
      }
    }
  }
  auto answer = [&](std::string status, std::string reason = "") {
    report["status"] = status;
    if (!reason.empty())
      report["reason"] = std::move(reason);
    if (status == "unknown")
      ctx.nonReusable();
    return encode(report);
  };
  try {
    auto read = [&](NodeID root) {
      if (browser || !kernel.empty())
        return closedProgram(ctx, root);
      return readProgram(ctx, root, [&](const Function &fn) {
        if (fn.taskGroup && fn.id != root)
          throw Error("unsupported", "nested task group", fn.id.str());
      });
    };
    auto left = read(id);
    if (group) {
      // Only a task's own callees and its containing wrapper module
      // determine its proof. The group query below checks the union.
      auto owner = Function::deserialize(ctx.query("type_check", *group));
      if (!owner.taskGroup || !owner.callees.contains(id) ||
          owner.callees.at(id) != left.functions.at(id).sig ||
          !left.functions.emplace(*group, std::move(owner)).second)
        return answer("unsupported", "missing or inconsistent task entry");
    }
    auto right = candidate == id ? std::optional<Program>{} : std::optional{read(candidate)};
    auto &source = left.functions.at(id);
    auto &sig = source.sig;
    auto &translated = right ? *right : left;
    if (translated.functions.at(candidate).sig != sig)
      return answer("incompatible", "different signatures");
    report["graph"] = left.closures.at(id).digest.hex();
    report["implementation"] = translated.closures.at(candidate).digest.hex();
    if (source.taskGroup || translated.functions.at(candidate).taskGroup) {
      if (candidate != id || (args.find("requires") && args.at("requires") != Value(true)))
        return answer("unsupported", "task entries require the original, unrestricted group");
      auto declaration = ctx.read(id).payload.at("tasks");
      auto schedule = TaskGroup::parse(declaration).lower(sig, [&](NodeID task) {
        return source.callees.at(task);
      });
      validateTaskSchedule(source, declaration, schedule);
      report["task_group"] = describeTasks(schedule);
      report["scheduler_checked"] = false;
      report["boundary"] = "typed channel schedule and all worker entries in commit order";
      // Independent, universal checks also cover jobs executed speculatively
      // before a preceding error cancels their delivery.
      Array wrappers;
      std::map<NodeID, Value> checked;
      uint64_t peak = 0, instructions = 0;
      for (auto &[worker, signature] : source.callees) {
        auto bytes = ctx.query("validate_task_entry", id,
                               Object{{"worker", worker.str()}, {"stage", stage}});
        auto proof = decode(bytes);
        auto &status = proof.at("status").string();
        if (status != "proven") {
          report["failed_task"] = worker.str();
          report["task_evidence"] = hash("blob", bytes).hex();
          if (auto *witness = proof.find("counterexample"))
            report["task_counterexample"] = *witness;
          return answer(status, proof.find("reason") ? proof.at("reason").string()
                                                     : "unresolved task entry");
        }
        wrappers.emplace_back(
            Object{{"id", worker.str()}, {"evidence", hash("blob", bytes).hex()}});
        for (auto &unit : proof.at("modules").array()) {
          auto member = NodeID::parse(unit.at("id").string());
          auto [it, fresh] = checked.emplace(member, unit);
          if ((!fresh && it->second != unit) || !left.functions.contains(member))
            return answer("unknown", "inconsistent task artifacts");
        }
        instructions += proof.at("expanded_instructions").unsignedInteger();
        if (object)
          peak = std::max(peak, proof.at("modeled_stack_bytes").unsignedInteger());
      }
      if (checked.size() != left.functions.size())
        return answer("unknown", "incomplete task artifact coverage");
      Array modules;
      for (auto &[member, unit] : checked)
        modules.push_back(std::move(unit));
      report["modules"] = std::move(modules);
      report["checked_wrappers"] = wrappers.size();
      report["wrappers"] = std::move(wrappers);
      report["expanded_instructions"] = instructions;
      if (object) {
        report["machine_code_checked"] = true;
        report["modeled_stack_bytes"] = peak;
      }
      return answer("proven");
    }
    if (group)
      report["task_entry"] = taskSymbol(*group, id);
    auto pre = checkPredicate(args.find("requires") ? args.at("requires") : Value(true), sig,
                              false, "requires");
    Signature domainSig = sig;
    if (sig.effects.memory) {
      if (candidate != id)
        return answer("unsupported", "storage validation requires identical operation sites");
      eachExpression(pre, [](const Expr &expr) {
        if (expr.type.collection() || expr.memoryOperation())
          throw Error("unsupported", "storage precondition needs a functional arena proof");
      });
      // Opaque import descriptors cover all valid storage states. Avoid
      // substituting the functional verifier's synthetic arena positions.
      for (auto &type : domainSig.parameters)
        if (type.collection())
          type = type.width() == 1 ? Type::I64 : Type::array(Type::I64, type.width());
    }
    Inputs frame(domainSig);
    auto &z = frame.z;
    Summaries none;
    Translation predicate(frame, none);
    auto live = frame.valid;
    auto allowed = predicate.eval(pre, frame.args, nullptr, live);
    auto domain = live && allowed && predicate.constraints();
    auto probe = [&](const Term &query) {
      z3::solver solver(z);
      configure(solver, options);
      solver.add(query);
      ctx.event("solver_check");
      return solver.check();
    };
    if (!z3::eq(live, frame.valid)) {
      auto safe = probe(frame.valid && predicate.constraints() && !live);
      if (safe == z3::unknown)
        return answer("unknown", "precondition definedness");
      if (safe == z3::sat)
        return answer("unsupported", "undefined precondition");
    }
    auto inhabited = probe(domain);
    if (inhabited == z3::unknown)
      return answer("unknown", "input domain");
    if (inhabited == z3::unsat)
      return answer("unsupported", "empty precondition domain");

    Translation graph(frame, none, &left.functions);
    ExternalTrace trace;
    graph.observe(trace);
    live = domain;
    RuntimeReference runtime(graph);
    std::optional<LoopValidation> loop;
    CPUEntry abi(translated.functions, candidate, group);
    machine::Objects modules;
    machine::Image image;
    auto loadModules = [&]() {
      if (!modules.empty())
        return;
      Array units;
      size_t remaining = 32 * 1024 * 1024;
      for (auto &[node, fn] : translated.functions) {
        auto text = ctx.query(object ? "compile" : "llvm_ir", node);
        if (text.size() > remaining)
          throw Error("unsupported", "more than 32 MiB of compiler artifacts");
        remaining -= text.size();
        units.emplace_back(
            Object{{"id", node.str()}, {"artifact", hash("blob", text).hex()}});
        modules.emplace(node, std::move(text));
      }
      report["modules"] = std::move(units);
      if (object)
        image = machine::readImage(target, modules, abi);
    };
    if (!browser && kernel.empty() && !group && candidate == id)
      if (auto *expr = LoopValidation::select(source)) {
        runtime.loop = &loop.emplace(id, *expr, z);
        if (object) {
          loadModules();
          machine::locateLoop(*loop, image.at(symbol(id)));
        }
        report["induction"] = Object{{"limit", loop->limit()},
                                     {"rotated", loop->rotated},
                                     {"state_words", expr->type.width()},
                                     {"kind", expr->op == Op::Each ? "each" : "fold"}};
      }
    auto value = slots::pack((sig.effects.memory || loop)
                                 ? runtime.invoke(source, frame.args, live)
                                 : graph.eval(source.body, frame.args, nullptr, live));
    auto guard = graph.failureCode();
    CallEffects calls(z, sig, trace, translated.functions, runtime);
    bool interactions = sig.effects.memory || !sig.capabilities.empty();
    auto commands = runtime.dispatches.size() + runtime.literals;
    if (sig.effects.memory) {
      report["memory_model"] = "ordered worker commands with opaque descriptors";
      report["memory_commands"] = commands;
      report["runtime_checked"] = false;
    }
    if (!sig.capabilities.empty()) {
      report["external_sites"] = trace.size() - commands;
      report["external_model"] =
          sig.effects.memory ? "ordered calls with arbitrary valid replies and opaque buffers"
                             : "ordered inline calls with arbitrary valid replies";
      report["provider_checked"] = false;
    }
    auto evaluate = [&]() -> LLVMResult {
      if (!kernel.empty()) {
        report["failed_stage"] = "gpu_mlir";
        auto text = ctx.query("gpu_mlir", candidate);
        report["gpu_mlir"] = hash("blob", text).hex();
        report["numeric_semantics"] =
            acceleratorScalar(sig) == Type::F32
                ? "binary32 RNE, no contraction or subnormal flushing"
                : "wrapping 32-bit words";
        return device::evaluateGPU(frame, sig, candidate, text);
      }
      size_t peak = 0;
      if (browser) {
        auto bytes = ctx.query("wasm_link", candidate);
        report["linked_module"] = hash("blob", bytes).hex();
        report["module_bytes"] = bytes.size();
        auto bridge = ctx.query("wasm_bridge", candidate);
        report["bridge"] = hash("blob", bridge).hex();
        Array units;
        for (auto &[node, fn] : translated.functions) {
          auto unit = ctx.query("wasm_object", node);
          units.emplace_back(
              Object{{"id", node.str()}, {"artifact", hash("blob", unit).hex()}});
        }
        report["modules"] = std::move(units);
        auto result = wasm::evaluate(frame, sig, bytes, peak);
        report["linked_module_checked"] = true;
        report["modeled_stack_bytes"] = peak;
        report["boundary"] = "linked WebAssembly graphc_run in a fresh browser instance";
        return result;
      }
      loadModules();
      // Pruning only discards paths proven unreachable in the input domain.
      // An inconclusive solver leaves the ordinary expansion limits in force.
      unsigned allowance =
          (sig.effects.input || sig.effects.output || interactions || loop) ? 256 : 0;
#ifdef GRAPHC_PRUNE_REPEAT_DIAGNOSTIC
      diagnostic::PruneRepeat repeats(object);
#endif
      auto unreachable = [&](const Term &path) {
        if (!allowance)
          return false;
        auto simplified = (sig.effects.memory ? smallConjuncts(path) : path).simplify();
        if (simplified.is_false())
          return true;
        if (simplified.is_true())
          return false;
        --allowance;
        z3::solver solver(z);
        configure(solver, {std::min(options.timeoutMs, 25u),
                           std::min(options.resourceLimit, 50000u)});
#ifdef GRAPHC_PRUNE_REPEAT_DIAGNOSTIC
        auto formula = domain && simplified;
        solver.add(formula);
#else
        solver.add(domain && simplified);
#endif
        ctx.event("solver_check");
#ifdef GRAPHC_PRUNE_REPEAT_DIAGNOSTIC
        auto started = std::chrono::steady_clock::now();
#endif
        auto status = solver.check();
#ifdef GRAPHC_PRUNE_REPEAT_DIAGNOSTIC
        auto solveNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count();
        bool timedOut = false;
#endif
        if (status == z3::unknown) {
          ctx.nonReusable();
          // Diagnostic events are not part of the proof artifact or its acceptance.
          // Keep the unresolved path and all existing proof limits unchanged.
          std::string prefix = object ? "translation_prune_unknown_object"
                                      : "translation_prune_unknown_llvm_ir";
          ctx.event(prefix);
          const auto reason = solver.reason_unknown();
          if (reason.find("timeout") != std::string::npos) {
            ctx.event(prefix + "_timeout");
#ifdef GRAPHC_PRUNE_REPEAT_DIAGNOSTIC
            timedOut = true;
#endif
#ifdef GRAPHC_PRUNE_DIAGNOSTIC
            diagnostic::capturePrune(solver, object, std::min(options.timeoutMs, 25u),
                                     std::min(options.resourceLimit, 50000u));
#endif
          } else if (reason.find("resource") != std::string::npos ||
                   reason.find("rlimit") != std::string::npos)
            ctx.event(prefix + "_resource");
          else if (reason.find("cancel") != std::string::npos)
            ctx.event(prefix + "_canceled");
          else
            ctx.event(prefix + "_other");
        }
#ifdef GRAPHC_PRUNE_REPEAT_DIAGNOSTIC
        repeats.record(formula, status, timedOut, solveNs);
#endif
        return status == z3::unsat;
      };
      auto ir =
          object ? machine::evaluate(frame, sig, target, abi, image, peak, calls, unreachable)
                 : evaluateLLVM(frame, sig, target, abi, modules, calls, unreachable);
      if (object) {
        report["machine_code_checked"] = true;
        report["modeled_stack_bytes"] = peak;
        report["boundary"] = "relocatable object with direct symbol resolution";
      }
      return ir;
    };
    auto ir = evaluate();
    if (interactions)
      ir.unsafe = ir.unsafe || calls.invalid();
    std::optional<Term> expectedByte;
    if (sig.effects.input || sig.effects.output || sig.effects.memory)
      report["effects"] = sig.effects.value();
    if (sig.effects.output) {
      if (!ir.bytes)
        return answer("unsupported", "missing byte output model");
      if (!loop)
        ir.unsafe = ir.unsafe || (ir.returned && ir.bytes->invalid());
      expectedByte = graph.outputAt(ir.bytes->index);
      if (loop)
        expectedByte = z3::ite(z3::ult(ir.bytes->index, loop->before),
                               z3::zext(loop->previous, 56), *expectedByte);
    }
    report["expanded_instructions"] = ir.instructions;
    z3::solver solver(z, frame.logic(predicate.usesFloat() || graph.usesFloat() ||
                                         ir.floating || !kernel.empty(),
                                     sig.effects.output));
    auto mismatch = [&](const Term &difference) {
      auto violation = domain && graph.constraints() && difference;
      if (auto relaxed = relaxedArithmetic(violation, false)) {
        auto excluded = [&](const Term &term) {
          auto query = term.simplify();
          if (object && !ir.floating && query.is_and()) {
            // An integer divide may use a narrow fast path or a full-width
            // operation. Split only if the relaxed query itself requires
            // this disjunction. An exact floating guard could reintroduce
            // the entire floating operation into a relaxed query.
            auto paths = ir.returned.simplify();
            if (paths.is_or() && paths.num_args() <= 4 && hasConjunct(query, paths)) {
              for (unsigned i = 0; i < paths.num_args(); ++i)
                if (probe(query && paths.arg(i)) != z3::unsat)
                  return false;
              return true;
            }
          }
          return probe(query) == z3::unsat;
        };
        if (excluded(*relaxed))
          return z3::unsat;
        if (auto bounded = relaxedArithmetic(violation, true);
            bounded && !z3::eq(*bounded, *relaxed) && excluded(*bounded))
          return z3::unsat;
      }
      solver.reset();
      configure(solver, options);
      solver.add(loop ? violation.simplify() : violation);
      ctx.event("solver_check");
      return solver.check();
    };
    auto compare = [&]() {
      // Only a proven reference can prevent dispatch of a failing row.
      // Raw shaders must implement the full domain, including every guard.
      if (checked) {
        ir.returned = live;
        ir.failure = guard;
      }
      auto mismatchControl =
          (live != ir.returned) || (guard != ir.failure) || ir.unsafe || ir.cutoff;
      if (loop)
        mismatchControl = mismatchControl || loop->difference();
      if (interactions)
        mismatchControl = mismatchControl || calls.difference();
      report["obligation"] = "control";
      auto status = mismatch(mismatchControl);
      // Check the union of control paths once, then prove the relation
      // on each individual return to the head. Conjoining proofs over
      // paths is equivalent to refuting their disjunction. No edge may
      // be skipped on the way to a successful answer.
      if (loop && status == z3::unsat) {
        report["obligation"] = "induction";
        size_t ordinal = 0;
        for (auto &update : loop->updates) {
          status = mismatch(update);
          if (status != z3::unsat) {
            report["update"] = ordinal;
            break;
          }
          ++ordinal;
        }
      }
      if (status == z3::unsat) {
        report["obligation"] = "result";
        if (sig.result.width() > 2 && sig.effects.memory) {
          for (size_t j = 0; j < sig.result.width(); ++j) {
            status = mismatch(live && ir.returned &&
                              slots::slice(value, j, 1) != slots::slice(ir.output, j, 1));
            if (status != z3::unsat) {
              report["lane"] = j;
              break;
            }
          }
        } else
          status = mismatch(live && ir.returned && value != ir.output);
      }
      if (status == z3::unsat && expectedByte) {
        report["obligation"] = "output";
        auto &out = *ir.bytes;
        auto finish = live && ir.returned;
        if (loop)
          finish = finish || (loop->back && loop->observedBack);
        auto different = *expectedByte != z3::zext(out.value, 56);
        if (loop) {
          report["obligation"] = "cursor";
          status = mismatch(finish && (!out.initialized ||
                                       z3::ugt(out.length, ByteEffects::capacity(z)) ||
                                       graph.outputLength() != out.length));
          different = !out.written || different;
          auto path = finish && z3::ult(out.index, out.length);
          if (status == z3::unsat) {
            report["obligation"] = "output";
            for (auto &emit : loop->outputCases) {
              status = mismatch(path && emit && different);
              if (status != z3::unsat)
                break;
              path = path && !emit;
            }
            if (status == z3::unsat)
              status = mismatch(path && different);
          }
        } else
          status = mismatch(finish && (graph.outputLength() != out.length ||
                                       (z3::ult(out.index, out.length) && different)));
      }
      if (status == z3::unsat)
        report.erase("obligation");
      return status;
    };
    auto status = compare();
    if (status == z3::unsat && !kernel.empty() && kernel != "gpu_mlir") {
      report["gpu_mlir_checked"] = true;
      report["failed_stage"] = std::string(kernel);
      auto text = ctx.query(kernel, candidate);
      report["shader_format"] = std::string(kernel);
      report["kernel"] = hash("blob", text).hex();
      ir = device::evaluateShader(frame, sig, text, kernel == "wgsl");
      report["shader_instructions"] = ir.instructions;
      status = compare();
    }
    if (status == z3::unknown)
      return answer("unknown", solver.reason_unknown());
    if (status == z3::unsat) {
      if (!kernel.empty()) {
        report["gpu_mlir_checked"] = true;
        report.erase("failed_stage");
      }
      return answer("proven");
    }

    if (loop)
      return answer("unknown", "possible loop entry, step or exit mismatch");
    // An abstract reply can be unrealizable by the concrete arena. Never
    // manufacture a transcript, emit opaque handles or report a concrete
    // counterexample from this overapproximation.
    if (sig.effects.memory)
      return answer("unknown", "possible storage interaction, ABI or result mismatch");
    auto model = solver.get_model();
    std::optional<Term> offset;
    if (expectedByte)
      offset = ir.bytes->index;
    bool canonical = false;
    if (trace.empty())
      canonical = selectWitness(ctx, solver, frame, offset, model, options);
    else if (!frame.input) {
      auto variables = frame.args;
      for (auto &event : trace)
        variables.push_back(event.result);
      if (offset)
        variables.push_back(*offset);
      canonical = canonicalize(ctx, solver, variables, model, options);
    }
    if (!canonical)
      ctx.nonReusable();
    auto example = frame.witness(model, sig);
    example["canonical"] = canonical;
    if (!sig.capabilities.empty())
      example["replay"] = transcript(sig, trace, model);
    auto selected = [&](const Term &flag) { return model.eval(flag, true).is_true(); };
    if (selected(ir.cutoff) || selected(ir.unsafe) || selected(ir.nanPath)) {
      report["unresolved_input"] = std::move(example);
      if (!kernel.empty())
        return answer("unknown", "possible unconstrained device NaN");
      if (browser)
        return answer("unknown",
                      selected(ir.cutoff)
                          ? "WebAssembly loop expansion limit"
                          : "possible WebAssembly trap, ABI violation or unconstrained NaN");
      if (object && selected(ir.cutoff))
        return answer("unknown", "machine loop expansion limit");
      if (object)
        return answer("unknown",
                      "possible machine fault, ABI violation or unconstrained NaN");
      return answer("unknown",
                    selected(ir.cutoff)
                        ? "LLVM loop budget reached"
                        : "potential poison, undefined arithmetic or unconstrained NaN");
    }
    if (!sig.capabilities.empty() && selected(calls.difference())) {
      calls.describe(example, model);
      report["counterexample"] = std::move(example);
      return answer("disproven", "external_call");
    }
    auto describe = [&](const Term &returned, const Term &code, const Term &word) -> Value {
      if (!selected(returned))
        return Object{{"guard", guardReason(model.eval(code, true).get_numeral_uint64())}};
      if (!selected(slots::valid(sig.result == Type::Bool ? word == z.bv_val(1, 64) : word,
                                 sig.result)) ||
          (sig.result == Type::Bool && !selected(z3::ule(word, z.bv_val(1, 64)))))
        return Object{{"invalid_slot_encoding", true}};
      return Object{
          {"result",
           slots::concrete(model, sig.result == Type::Bool ? word == z.bv_val(1, 64) : word,
                           sig.result)}};
    };
    example["source"] = describe(live, guard, value);
    example["lowered"] = describe(ir.returned, ir.failure, ir.output);
    std::string reason = "result";
    if (selected(live != ir.returned || guard != ir.failure))
      reason = "guard";
    else if (expectedByte && selected(live && ir.returned && value == ir.output)) {
      auto &out = *ir.bytes;
      auto number = [&](const Term &item) {
        return model.eval(item, true).get_numeral_uint64();
      };
      example["source_output_length"] = number(graph.outputLength());
      example["lowered_output_length"] = number(out.length);
      reason = "output_length";
      if (selected(graph.outputLength() == out.length)) {
        reason = "output_byte";
        example["offset"] = number(out.index);
        example["source_byte"] = number(*expectedByte);
        example["lowered_byte"] = number(out.value);
      }
    }
    report["counterexample"] = std::move(example);
    return answer("disproven", reason);
  } catch (const Error &e) {
    if (e.code != "unsupported" && !(browser && e.code == "wasm") &&
        !(!kernel.empty() && (e.code == "accelerator" || e.code == "mlir")))
      throw;
    return answer("unsupported", e.what());
  } catch (const z3::exception &e) {
    return answer("unknown", e.msg());
  }
}
} // namespace

void registerTranslation(Engine &engine, const Target &target, SolverOptions options) {
  engine.define("validate_task_entry", GRAPHC_TRANSLATION_VERSION,
                Object{{"target", target.identity()}, {"verifier", solverIdentity(options)}},
                [options, target](Context &ctx, NodeID id, const Value &args) {
                  auto &stage = args.at("stage");
                  if (args.object().size() != 2 || (stage != "llvm_ir" && stage != "object"))
                    throw Error("field", "expected a single CPU task translation stage");
                  return validate(ctx, NodeID::parse(args.at("worker").string()),
                                  Object{{"stage", stage}}, target, options, id);
                });
  engine.define("validate_translation", GRAPHC_TRANSLATION_VERSION,
                Object{{"target", target.identity()}, {"verifier", solverIdentity(options)}},
                [options, target](Context &ctx, NodeID id, const Value &args) {
                  return validate(ctx, id, args, target, options);
                });
}
} // namespace graphc::detail
