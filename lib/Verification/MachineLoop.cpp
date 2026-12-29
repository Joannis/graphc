#include "MachineLoop.h"
#include <algorithm>

namespace graphc::detail::machine {
using symbolic::LoopValidation;
namespace {
// Exclude successors of the non-returning failure helper. Instruction
// semantics and branch destinations are still checked in the ordinary CPU.
std::vector<int64_t> successors(const Instruction &i) {
  auto &name = i.op;
  if (name == "RET" || name == "RET64" || i.target == "graphc_fail")
    return {};
  if (name == "B")
    return {i.pc + 4 * i.imm(0)};
  if (name == "Bcc" || name.starts_with("CBNZ") || name.starts_with("CBZ"))
    return {i.next, i.pc + 4 * i.imm(1)};
  if (name.starts_with("TBNZ") || name.starts_with("TBZ"))
    return {i.next, i.pc + 4 * i.imm(2)};
  if (name.starts_with("JMP_"))
    return {i.next + i.imm(0)};
  if (name.starts_with("JCC_"))
    return {i.next, i.next + i.imm(0)};
  return {i.next};
}

// Interpret a candidate first step to suggest register and spill locations.
// This copy cannot contribute to the verified trace or prove anything.
// Every guessed relation must hold for the real initial edge and all real
// backedges, including branches missed by this bounded search.
std::vector<State> suggest(Execution &run, const State &entry) {
  auto calls = run.calls;
  std::function<bool(const Term &)> keep = [](const Term &) { return false; };
  Execution trial{run.image, run.signature, run.arm,    run.darwin, run.framed, run.z,
                  calls,     keep,          run.source, run.inputs, {entry},    run.nextLink};
  trial.result = run.result;
  auto start = trial.result.instructions;
  std::vector<State> samples;
  bool first = true;
  while (!trial.work.empty() && samples.size() < 8) {
    auto state = std::move(trial.work.back());
    trial.work.pop_back();
    CPU cpu{trial, state};
    while (!state.done && state.frames.size() >= entry.frames.size()) {
      if (!first && state.function == entry.function && state.pc == entry.pc) {
        samples.push_back(std::move(state));
        break;
      }
      first = false;
      if (++trial.result.instructions - start > 4096)
        return samples;
      auto &body = trial.image.at(state.function);
      auto it = body.instructions.find(state.pc);
      require(it != body.instructions.end(), "invalid loop instruction");
      auto &inst = it->second;
      state.pc = inst.next;
      if (run.arm)
        cpu.arm64(inst);
      else
        cpu.x86(inst);
    }
  }
  return samples;
}

bool same(const Term &a, const Term &b) {
  return z3::eq(a, b) || z3::eq(a.simplify(), b.simplify());
}

struct Cell {
  Term head, successor;
};

// Only three families of relations are guessed: unchanged values, unit
// stride induction variables, and projections of source accumulator lanes.
// The seed check applies even to narrowly spilled fields.
std::optional<Cell> relation(LoopValidation &loop, const Term &seed, const Terms &after,
                             const Terms &probes = {}) {
  if (after.empty())
    return {};
  auto n = width(seed);
  if (n > 64)
    return {};
  std::optional<Cell> stride;
  if (std::all_of(after.begin(), after.end(),
                  [&](const Term &value) { return same(value, seed + 1); })) {
    auto head = seed + narrow(loop.index, n);
    stride = Cell{head, head + 1};
  }
  // An accumulator beginning at -1 and conditionally updated to the
  // index also produces zero on the first step. Prefer an actual state
  // lane over a non-zero affine counter in that ambiguous case.
  if (stride && same(seed, narrow(loop.zero, n)))
    return stride;
  std::optional<Cell> candidate;
  for (size_t j = 0; j < loop.expr.type.width(); ++j) {
    auto initial = narrow(slots::slice(loop.initial, j, 1), n);
    if (!same(seed, initial))
      continue;
    auto carried = narrow(slots::slice(loop.carried, j, 1), n);
    auto next = narrow(slots::slice(loop.next, j, 1), n);
    if (!candidate)
      candidate = Cell{carried, next};
    z3::expr_vector from(seed.ctx()), to(seed.ctx());
    from.push_back(loop.carried);
    to.push_back(loop.initial);
    if (!probes.empty()) {
      auto probe = Term(next).substitute(from, to);
      for (auto &value : probes)
        if (same(probe, value))
          return Cell{carried, next};
    } else {
      from.push_back(loop.index);
      to.push_back(loop.zero);
      auto first = Term(next).substitute(from, to);
      for (auto &value : after)
        if (same(first, value))
          return Cell{carried, next};
    }
  }
  return candidate ? candidate : stride;
}

std::optional<Term> spill(const State &state, int64_t address, unsigned bytes) {
  std::optional<Term> bits;
  for (unsigned i = 0; i < bytes; ++i) {
    auto it = state.stack.find(address + i);
    if (it == state.stack.end())
      return {};
    auto *part = std::get_if<Term>(&it->second);
    if (!part)
      return {};
    bits = bits ? z3::concat(*part, *bits) : *part;
  }
  return bits;
}

struct Spill {
  int64_t base;
  unsigned bytes;
  Term seed;
  Terms after;
  std::optional<Cell> row;
};

// Several state lanes may share a zero seed and even an identical first
// successor. An unoptimized object often spills the entire phi vector in
// order after the index. Use that order only to break ties. Require the
// actual initial value and prove preservation for every live byte.
void identifySpills(LoopValidation &loop, std::vector<Spill> &spills, const Term &path) {
  auto size = loop.expr.type.width();
  for (size_t i = 0; i + size < spills.size(); ++i) {
    auto &index = spills[i];
    if (index.bytes != 8 || !same(index.seed, loop.zero) || index.after.empty() ||
        !std::all_of(index.after.begin(), index.after.end(),
                     [&](const Term &v) { return same(v, loop.zero + 1); }))
      continue;
    auto matches = [&](size_t j) {
      auto &previous = spills[i + j], &field = spills[i + j + 1];
      auto bits = field.bytes * 8;
      auto initial = narrow(slots::slice(loop.initial, j, 1), bits);
      // The backend may split an initial select into distinct paths to
      // the header. Constants on those edges are only suggestions here.
      return field.base >= previous.base + previous.bytes &&
             field.base - (previous.base + previous.bytes) < 8 &&
             (same(field.seed, initial) ||
              (field.seed.simplify().is_numeral() && !initial.simplify().is_numeral()));
    };
    size_t matched = 0;
    while (matched < size && matches(matched))
      ++matched;
    if (matched != size)
      continue;
    index.row = Cell{loop.index, loop.index + 1};
    for (size_t j = 0; j < size; ++j) {
      auto &field = spills[i + j + 1];
      auto bits = field.bytes * 8;
      loop.bad =
          loop.bad || (path && field.seed != narrow(slots::slice(loop.initial, j, 1), bits));
      field.row = Cell{narrow(slots::slice(loop.carried, j, 1), bits),
                       narrow(slots::slice(loop.next, j, 1), bits)};
    }
    return;
  }
}

// With the complete path retained, conjuncts of the path may be used
// as rewrites in the per-edge postcondition. This removes unselected
// source arms and redundant operations on reconstructed spill lanes.
Term edgeMismatch(const Term &path, const Term &changed) {
  auto condition = path.simplify();
  auto difference = changed.simplify();
  if (difference.is_false() || condition.is_false())
    return condition.ctx().bool_val(false);
  z3::expr_vector from(path.ctx()), to(path.ctx());
  std::vector<std::pair<Term, bool>> terms{{condition, true}};
  std::set<unsigned> seen;
  while (!terms.empty() && seen.size() < 256) {
    auto [t, truth] = terms.back();
    terms.pop_back();
    if (!seen.insert(t.id()).second)
      continue;
    if (t.is_not()) {
      terms.emplace_back(t.arg(0), !truth);
      continue;
    }
    if (((truth && t.is_and()) || (!truth && t.is_or())) && t.num_args() <= 256) {
      for (unsigned j = 0; j < t.num_args(); ++j)
        terms.emplace_back(t.arg(j), truth);
      continue;
    }
    if (t.is_true() || t.is_false())
      continue;
    from.push_back(t);
    to.push_back(path.ctx().bool_val(truth));
    if (truth && t.is_eq() && t.arg(0).is_bv()) {
      auto x = t.arg(0), y = t.arg(1);
      if (x.is_numeral() && !y.is_numeral())
        std::swap(x, y);
      if (!x.is_numeral() && y.is_numeral() && seen.insert(x.id()).second) {
        from.push_back(x);
        to.push_back(y);
      }
    }
  }
  if (!from.empty())
    difference = difference.substitute(from, to).simplify();
  return condition && difference;
}

Term changed(const Word &expected, const Word &observed, z3::context &z) {
  if (auto *p = std::get_if<Address>(&expected)) {
    auto *other = std::get_if<Address>(&observed);
    return z.bool_val(!other || !(*p == *other));
  }
  auto *x = std::get_if<Term>(&expected), *y = std::get_if<Term>(&observed);
  if (!x || !y || width(*x) != width(*y))
    return z.bool_val(true);
  if (z3::eq(*x, *y))
    return z.bool_val(false);
  return *x != *y;
}
} // namespace

void locateLoop(LoopValidation &loop, const Procedure &function) {
  auto &code = function.instructions;
  std::map<int64_t, unsigned> color;
  std::set<int64_t> conditionalTargets;
  std::vector<std::pair<int64_t, bool>> todo{{function.start, false}};
  while (!todo.empty()) {
    auto [pc, exit] = todo.back();
    todo.pop_back();
    if (exit) {
      color[pc] = 2;
      continue;
    }
    if (color[pc] == 1) {
      require(loop.pc == -1 || loop.pc == pc, "multiple machine loops");
      loop.pc = pc;
      continue;
    }
    if (color[pc])
      continue;
    color[pc] = 1;
    auto it = code.find(pc);
    require(it != code.end(), "loop branch outside code");
    todo.emplace_back(pc, true);
    auto targets = successors(it->second);
    if (targets.size() == 2)
      conditionalTargets.insert(targets.begin(), targets.end());
    for (auto target : targets)
      todo.emplace_back(target, false);
  }
  require(loop.pc != -1, "missing machine loop");
  // A rotated loop admits a zero-trip return bypassing the header.
  // Ignore independent conditionals bypassing an unrotated traversal.
  if (!conditionalTargets.contains(loop.pc))
    return;
  std::vector<int64_t> prefix{function.start};
  while (!prefix.empty()) {
    auto pc = prefix.back();
    prefix.pop_back();
    if (pc == loop.pc || !color.at(pc))
      continue;
    color[pc] = 0;
    auto &i = code.at(pc);
    if (i.op == "RET" || i.op == "RET64") {
      loop.rotated = true;
      return;
    }
    for (auto target : successors(i))
      prefix.push_back(target);
  }
}

void LoopFrame::start(Execution &run, State &state) {
  require(state.conditionalStack.empty(),
          "conditional stack initialization at induction entry");
  auto &loop = *run.calls.loop;
  require(state.frames.size() == 2 && state.output.empty(),
          "expected a direct loop before the result");
  for (auto &frame : state.frames)
    links.push_back(frame.link);
  auto samples = suggest(run, state);
  // Two equal seeds can produce equal first successors but differ at
  // nonzero indices. Perturb likely register counters in a second trial
  // to distinguish those recurrences without constraining the proof.
  auto changes = [](const std::vector<State> &steps, const std::string &key,
                    const Term &seed) {
    Terms after;
    for (auto &sample : steps) {
      auto it = sample.registers.find(key);
      if (it != sample.registers.end())
        if (auto *v = std::get_if<Term>(&it->second); v && !z3::eq(*v, seed))
          after.push_back(*v);
    }
    return after;
  };
  std::vector<State> probes;
  if (loop.expr.type.width() > 1) {
    auto shifted = state;
    bool changed = false;
    for (auto &[key, word] : shifted.registers) {
      auto *seed = std::get_if<Term>(&word);
      if (!seed || width(*seed) != 64 || !same(*seed, loop.zero))
        continue;
      auto after = changes(samples, key, *seed);
      if (!after.empty() && std::all_of(after.begin(), after.end(), [&](const Term &v) {
            return same(v, loop.zero + 1);
          })) {
        word = loop.index;
        changed = true;
      }
    }
    if (changed)
      probes = suggest(run, shifted);
  }
  loop.arrive(state.path, false, run.calls.position(), run.result.bytes);
  registers = state.registers;
  stack = state.stack;
  for (auto &[key, word] : state.registers) {
    auto *seed = std::get_if<Term>(&word);
    if (!seed)
      continue;
    auto after = changes(samples, key, *seed);
    if (after.empty())
      continue;
    auto row = relation(loop, *seed, after, changes(probes, key, *seed));
    // A target can implement a conditional counter with a bit extraction
    // or a constant on one incoming edge. Establish that base under the
    // incoming path before replacing the register with an arbitrary lane.
    if (!row && width(*seed) <= 64)
      for (size_t j = 0; j < loop.expr.type.width(); ++j) {
        auto initial = narrow(slots::slice(loop.initial, j, 1), width(*seed));
        if (initial.simplify().is_numeral() ||
            !run.unreachable(state.path && *seed != initial))
          continue;
        row = Cell{narrow(slots::slice(loop.carried, j, 1), width(*seed)),
                   narrow(slots::slice(loop.next, j, 1), width(*seed))};
        break;
      }
    if (row) {
      word = row->head;
      registers.at(key) = row->successor;
    } else {
      auto name = "iteration_register_" + std::to_string(run.result.instructions) + "_" + key;
      word = run.z.bv_const(name.c_str(), width(*seed));
      arbitrary.insert(key);
    }
  }

  std::vector<Spill> spills;
  for (auto it = state.stack.begin(); it != state.stack.end(); ++it) {
    auto base = it->first;
    auto *part = std::get_if<Term>(&it->second);
    if (!part || !part->is_app() || part->decl().decl_kind() != Z3_OP_EXTRACT)
      continue;
    auto seed = part->arg(0);
    unsigned bytes = width(seed) / 8;
    if (!bytes || bytes > 8 || !z3::eq(*part, seed.extract(7, 0)))
      continue;
    auto current = spill(state, base, bytes);
    if (!current || !same(*current, seed))
      continue;
    Terms after;
    for (auto &sample : samples)
      if (auto value = spill(sample, base, bytes); value && !z3::eq(*value, *current))
        after.push_back(*value);
    spills.push_back({base, bytes, seed, std::move(after), {}});
    it = state.stack.find(base + bytes - 1);
  }
  identifySpills(loop, spills, state.path);
  for (auto &[base, bytes, seed, after, row] : spills) {
    if (!row)
      row = relation(loop, seed, after);
    if (row)
      for (unsigned j = 0; j < bytes; ++j) {
        state.stack.at(base + j) = row->head.extract(j * 8 + 7, j * 8);
        stack.at(base + j) = row->successor.extract(j * 8 + 7, j * 8);
      }
  }
  state.iteration = this;
  state.flags = {};
  state.division.reset();
}

void LoopFrame::finish(LoopValidation &loop) {
  for (auto &end : edges) {
    auto mismatch = loop.z.bool_val(false);
    require(end.frames.size() == links.size() && end.output.empty(), "loop frame changed");
    for (size_t i = 0; i < links.size(); ++i)
      require(end.frames[i].link == links[i], "different call stack at loop edge");
    for (auto &name : inputRegisters) {
      auto it = end.registers.find(name);
      require(it != end.registers.end() && registers.contains(name),
              "uninitialized loop register");
      if (arbitrary.contains(name)) {
        require(std::holds_alternative<Term>(it->second),
                "arbitrary loop register changed representation");
        continue;
      }
      auto change = changed(registers.at(name), it->second, loop.z);
      if (!change.is_false())
        mismatch = mismatch || change;
    }
    for (auto offset : inputStack) {
      auto it = end.stack.find(offset);
      require(it != end.stack.end() && stack.contains(offset), "uninitialized loop spill");
      auto change = changed(stack.at(offset), it->second, loop.z);
      if (!change.is_false())
        mismatch = mismatch || change;
    }
    loop.updates.push_back(edgeMismatch(end.path, mismatch));
  }
}
} // namespace graphc::detail::machine
