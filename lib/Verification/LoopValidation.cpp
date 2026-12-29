#include "LoopValidation.h"
#include "../Semantics/Sites.h"
#include "RuntimeReference.h"
#include "graphc/Semantics/Storage.h"

namespace graphc::detail::symbolic {
const Expr *LoopValidation::select(const Function &fn) {
  const Expr *selected = nullptr;
  size_t traversals = 0;
  eachExpression(fn.body, [&](const Expr &expr) {
    if (expr.op == Op::Each || expr.op == Op::Fold) {
      ++traversals;
      size_t cost = 0;
      eachExpression(expr.inputs[2], [&](const Expr &) { ++cost; });
      // Inlining even a short branch-heavy recurrence can be much more
      // expensive than checking one arbitrary step.
      if (expr.op == Op::Each || expr.number > MaxProofIterations ||
          (expr.number >= 6 && cost >= 8))
        selected = &expr;
    }
  });
  return traversals == 1 ? selected : nullptr;
}

void LoopValidation::arrive(const Term &path, bool again, const Term &position,
                            std::optional<ByteEffects> &output) {
  if (again) {
    observedBack = observedBack || path;
    return;
  }
  entered = entered || path;
  bad = bad || (path && position != prefix);
  if (output) {
    auto &out = *output;
    // Establish the concrete prefix before generalizing the cursor.
    // Bytes beyond that cursor need to be written before being reported.
    bad = bad || (path && (out.invalid() || out.length != initialLength ||
                           (z3::ult(out.index, initialLength) && out.value != initialByte)));
    out.length = z3::ite(path, before, out.length);
    out.written = z3::ite(path, z3::ult(out.index, before), out.written);
    out.value = z3::ite(path, previous, out.value);
  }
}

Term RuntimeReference::iterate(const Expr &expr, const Terms &args, Term &live) {
  auto &cut = *loop;
  if (cut.modeled || &expr != &cut.expr)
    throw Error("unsupported", "non-unique loop induction point");
  cut.modeled = true;
  auto child = [&](size_t i, Term &path) {
    return graph.eval(expr.inputs.at(i), args, nullptr, path);
  };
  auto source = child(0, live);
  const auto &type = expr.inputs.front().type;
  bool each = expr.op == Op::Each;
  Terms words;
  if (each && type.collection()) {
    words = {word(type.storageFormat()), slots::slice(source, 0, 1)};
    if (type.width() == 1) {
      words.push_back(word(0));
      words.push_back(word(UINT64_MAX));
    } else if (type.width() == 3) {
      words.push_back(slots::slice(source, 1, 1));
      words.push_back(slots::slice(source, 2, 1));
    } else
      throw Error("unsupported", "invalid loop descriptor");
    cut.count = command(&expr, GC_LENGTH, words, Type::I64, live);
  } else
    cut.count = each ? slots::slice(source, 1, 1) : source;
  auto n = cut.count, i = cut.index;
  graph.require(live, z3::ule(n, word(cut.limit())), "bounds", true, expr);
  auto seed = child(1, live);
  if (!frame->buffers.empty())
    eachExpression(expr.inputs[2], [&](const Expr &use) {
      if (use.op != Op::Push && use.op != Op::Put && use.op != Op::Clear)
        return;
      auto owner = frame->plan.owners.find(&use);
      if (owner != frame->plan.owners.end() && frame->buffers.contains(owner->second))
        throw Error("unsupported", "mutable byte buffer crosses a loop induction boundary");
    });
  cut.initial = slots::pack(seed);
  for (auto &event : *graph.trace)
    cut.prefix = cut.prefix + z3::ite(event.active, z.bv_val(1, 16), z.bv_val(0, 16));

  // At i=0 the induction hypothesis must follow from the seed. At all
  // later positions the incoming value may be any canonical state.
  auto arbitrary = z.constant("iteration_state", seed.get_sort());
  auto state = z3::ite(i == 0, seed, arbitrary);
  cut.carried = slots::pack(state);
  auto valid = [&](const Term &value) {
    return expr.type.collection() ? z.bool_val(true) : slots::valid(value, expr.type);
  };
  cut.bad = live && !valid(seed);
  auto more = z3::ult(i, n);
  auto step = live && more;
  cut.enter = cut.rotated ? live && n != 0 : live;
  auto range = cut.rotated ? (more || (n == 0 && i == 0)) : z3::ule(i, n);
  graph.assumptions = graph.assumptions && z3::implies(live, range && valid(arbitrary));
  auto prefixSegments = graph.emitted.segments.size();
  if (function->sig.effects.output) {
    auto offset = ByteEffects::arbitraryIndex(z);
    cut.initialLength = graph.emitted.length;
    cut.initialByte = graph.outputAt(offset).extract(7, 0);
    auto prior = slots::boundedWord<MaxOutputBytes>(z, "iteration_prior_length");
    graph.assumptions = graph.assumptions && z3::ule(prior, graph.emitted.maximum());
    cut.bad = cut.bad || (cut.enter && z3::ugt(cut.initialLength, graph.emitted.maximum()));
    auto later = cut.enter && i != 0 && z3::uge(prior, cut.initialLength);
    cut.before = z3::ite(later, prior, cut.initialLength);
    cut.previous = z3::ite(z3::ult(offset, cut.initialLength), cut.initialByte, cut.previous);
    graph.emitted.length = cut.before;
  }

  graph.locals.push_back(i);
  if (each) {
    if (type.collection()) {
      words.push_back(i);
      graph.locals.push_back(
          command(&expr, GC_AT, std::move(words), type.element().readType(), step));
    } else
      graph.locals.push_back(slots::slice(source, 0, 1) + i);
  }
  graph.locals.push_back(state);
  auto result = child(2, step);
  releaseLocal(expr, expr.type, state, step);
  graph.locals.resize(graph.locals.size() - (each ? 3 : 2), word(0));
  for (size_t j = prefixSegments;
       j < graph.emitted.segments.size() && cut.outputCases.size() < 16; ++j) {
    const auto &segment = graph.emitted.segments[j];
    cut.outputCases.push_back(segment.end.is_ite() ? segment.end.arg(0)
                                                   : segment.end != segment.begin);
  }
  cut.next = slots::pack(result);
  cut.back = cut.rotated ? step && z3::ult(i + 1, n) : step;
  cut.bad = cut.bad || (step && !valid(result));
  // Instruction selection may share a counter with the accumulator or
  // keep an unchanged seed in a live-in. Prove these stronger invariants
  // whenever the source recurrence suggests one.
  if (cut.pc >= 0)
    for (size_t j = 0; j < expr.type.width(); ++j) {
      auto lane = slots::slice(cut.carried, j, 1), next = slots::slice(cut.next, j, 1);
      auto initial = slots::slice(cut.initial, j, 1);
      for (int stride : {0, 1}) {
        if (!z3::eq(next.simplify(), (lane + stride).simplify()))
          continue;
        auto atHead = stride ? initial + i : initial;
        graph.assumptions = graph.assumptions && z3::implies(cut.enter, lane == atHead);
        cut.bad = cut.bad || (cut.back && next != atHead + stride);
        break;
      }
    }
  // Only an exit runs the surrounding cleanup and worker epilogue.
  if (cut.rotated) {
    live = (live && n == 0) || (step && i + 1 == n);
    return z3::ite(n == 0, seed, result);
  }
  live = live && i == n;
  return state;
}
} // namespace graphc::detail::symbolic
