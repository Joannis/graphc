#include "ScalarFP.h"
#include "WasmProgram.h"
#include "graphc/Lowering/GuardCodes.h"
#include <algorithm>
#include <map>

namespace graphc::detail::wasm {
namespace {
using symbolic::LLVMResult;
using symbolic::Term;
using symbolic::Terms;
unsigned bits(const Term &x) { return x.get_sort().bv_size(); }
Term resize(const Term &x, unsigned n, bool sign = false) {
  auto size = bits(x);
  if (size == n)
    return x;
  if (size > n)
    return x.extract(n - 1, 0);
  return sign ? z3::sext(x, n - size) : z3::zext(x, n - size);
}
uint32_t concrete(const Term &x) {
  uint64_t value = 0;
  require(bits(x) == 32 && x.simplify().is_numeral_u64(value),
          "symbolic linear memory offset");
  return uint32_t(value);
}

struct Frame {
  const Function &body;
  Terms locals;
  Terms stack{};
  size_t pc = 0;
  std::map<size_t, unsigned> iterations{};
  Term pop() {
    require(!stack.empty(), "operand underflow");
    auto x = stack.back();
    stack.pop_back();
    return x;
  }
  void discard(size_t height) {
    require(height <= stack.size(), "invalid stack height");
    stack.erase(stack.begin() + height, stack.end());
  }
};
struct State {
  Term path;
  uint32_t sp = Module::Stack;
  std::vector<Frame> calls{};
  std::map<uint32_t, Term> bytes{};
  bool done = false;
};
struct Execution {
  const Module &module;
  const Signature &signature;
  z3::context &z;
  const uint32_t output = Module::Heap + uint32_t(signature.inputWidth() * 8);
  const uint32_t written = output + uint32_t(signature.result.width() * 8);
  std::vector<State> work{};
  size_t peak = 0, transfers = 0, splits = 0, copyWork = 0, locals = 0;
  LLVMResult result{z.bv_val(0, signature.result.width() * 64),
                    z.bool_val(false),
                    z.bv_val(0, 8),
                    z.bool_val(false),
                    z.bool_val(false),
                    z.bool_val(false),
                    0,
                    false};
};

// One invocation of graphc_run in a fresh, import-free instance. The
// GraphC browser adapter supplies no input/output stream to pure programs.
struct Interpreter {
  Execution &run;
  State &s;
  z3::context &z = run.z;
  LLVMResult &result = run.result;
  Term word(uint64_t value, unsigned n = 32) { return z.bv_val(value, n); }
  Term boolean(const Term &test) { return z3::ite(test, word(1), word(0)); }
  void unsafe(const Term &test) { result.unsafe = result.unsafe || (s.path && test); }
  void region(uint64_t address, size_t count) {
    require(count <= 65536 && address + count <= run.written + 8, "out-of-frame access");
    run.transfers += count;
    require(run.transfers <= 2 * 1024 * 1024, "memory work limit");
    if (address < Module::Stack)
      run.peak = std::max<size_t>(run.peak, Module::Stack - address);
  }
  Term byte(uint32_t address) {
    auto found = s.bytes.find(address);
    return found == s.bytes.end() ? word(0, 8) : found->second;
  }
  Term load(uint64_t address, unsigned count) {
    region(address, count);
    auto value = byte(address + count - 1);
    while (--count)
      value = z3::concat(value, byte(address + count - 1));
    return value;
  }
  void store(uint64_t address, const Term &value, unsigned count, bool initialize = false) {
    region(address, count);
    require(initialize || address >= run.output || address + count <= Module::Heap,
            "write into browser input");
    for (unsigned j = 0; j < count; ++j)
      s.bytes.insert_or_assign(address + j, value.extract(j * 8 + 7, j * 8));
    require(s.bytes.size() <= 65536, "linear memory model limit");
  }
  void bulk(Frame &f, bool copy) {
    auto count = concrete(f.pop());
    auto value = f.pop();
    auto dst = concrete(f.pop());
    uint32_t start = copy ? concrete(value) : 0;
    region(dst, count);
    require(dst >= run.output || dst + count <= Module::Heap, "bulk write into input");
    if (copy)
      region(start, count);
    for (uint32_t j = 0; j < count; ++j) {
      auto offset = copy && dst > start ? count - j - 1 : j;
      s.bytes.insert_or_assign(dst + offset, copy ? byte(start + offset) : resize(value, 8));
    }
    require(s.bytes.size() <= 65536, "linear memory model limit");
  }
  void enter(const Function &fn, Terms args) {
    require(s.calls.size() < MaxCallDepth + 4 && fn.parameters == args.size(),
            "call depth or arity");
    run.locals += fn.locals.size();
    require(run.locals <= 1024 * 1024, "local expansion limit");
    while (args.size() < fn.locals.size())
      args.push_back(word(0, width(fn.locals[args.size()])));
    s.calls.push_back(Frame{fn, std::move(args)});
  }
  void leave() {
    auto &frame = s.calls.back();
    std::optional<Term> returned;
    if (frame.body.result != Void)
      returned = frame.pop();
    require(frame.stack.empty(), "unbalanced return");
    s.calls.pop_back();
    if (!s.calls.empty()) {
      if (returned)
        s.calls.back().stack.push_back(*returned);
      return;
    }
    require(!returned && s.sp == Module::Stack, "entry did not restore browser stack");
    unsafe(load(run.written, 8) != 0 || load(Module::Status, 8) != 0);
    auto value = load(run.output, 8);
    for (unsigned j = 1; j < run.signature.result.width(); ++j)
      value = z3::concat(value, load(run.output + j * 8, 8));
    result.output = z3::ite(s.path, value, result.output);
    result.returned = result.returned || s.path;
    s.done = true;
  }
  void trap() {
    auto reason = load(Module::Status, 8);
    unsafe(reason == 0 || z3::uge(reason, word(std::size(GuardReasons), 64)));
    result.failure = z3::ite(s.path, resize(reason, 8), result.failure);
    s.done = true;
  }
  void branch(Frame &f, const Instruction &inst, const Term &test) {
    auto simple = test.simplify();
    if (simple.is_false())
      return;
    if (!simple.is_true()) {
      require(++run.splits <= 4096 && run.work.size() < 96, "branch expansion limit");
      run.copyWork += s.bytes.size();
      for (auto &frame : s.calls)
        run.copyWork += frame.locals.size() + frame.stack.size();
      require(run.copyWork <= 2 * 1024 * 1024, "state expansion limit");
      auto &skip = run.work.emplace_back(s);
      skip.path = s.path && !test;
      s.path = s.path && test;
    }
    if (inst.op != If && inst.op != Else) {
      std::optional<Term> top;
      if (inst.keep)
        top = f.pop();
      f.discard(inst.height);
      if (top)
        f.stack.push_back(*top);
    }
    if (inst.target < f.pc && ++f.iterations[inst.target] > MaxProofIterations) {
      result.cutoff = result.cutoff || s.path;
      s.done = true;
      return;
    }
    require(inst.target <= f.body.code.size(), "invalid continuation");
    f.pc = inst.target;
  }

  Term integer(unsigned op, const Term &x, const Term &y) {
    auto n = bits(x);
    auto shift = y & word(n - 1, n);
    switch (op) {
    case 0:
      return x + y;
    case 1:
      return x - y;
    case 2:
      return x * y;
    case 3:
      unsafe(y == 0 || (x == word(uint64_t(1) << (n - 1), n) && y == -1));
      return x / y;
    case 4:
      unsafe(y == 0);
      return z3::udiv(x, y);
    case 5:
      unsafe(y == 0);
      return z3::srem(x, y);
    case 6:
      unsafe(y == 0);
      return z3::urem(x, y);
    case 7:
      return x & y;
    case 8:
      return x | y;
    case 9:
      return x ^ y;
    case 10:
      return z3::shl(x, shift);
    case 11:
      return z3::ashr(x, shift);
    case 12:
      return z3::lshr(x, shift);
    case 13:
      return z3::shl(x, shift) | z3::lshr(x, word(n, n) - shift);
    case 14:
      return z3::lshr(x, shift) | z3::shl(x, word(n, n) - shift);
    }
    unsupported("integer opcode");
  }
  Term compare(unsigned op, const Term &x, const Term &y) {
    switch (op) {
    case 1:
      return x == y;
    case 2:
      return x != y;
    case 3:
      return x < y;
    case 4:
      return z3::ult(x, y);
    case 5:
      return x > y;
    case 6:
      return z3::ugt(x, y);
    case 7:
      return x <= y;
    case 8:
      return z3::ule(x, y);
    case 9:
      return x >= y;
    case 10:
      return z3::uge(x, y);
    }
    unsupported("integer comparison");
  }
  Term count(unsigned op, const Term &x) {
    auto n = bits(x);
    auto value = word(op == 2 ? 0 : n, n);
    for (unsigned j = 0; j < n; ++j) {
      auto set = x.extract(j, j) != 0;
      if (op == 2)
        value = value + resize(x.extract(j, j), n);
      else {
        unsigned k = op ? n - 1 - j : j;
        if (op)
          set = x.extract(k, k) != 0;
        value = z3::ite(set, word(op ? k : n - 1 - k, n), value);
      }
    }
    return value;
  }

  z3::sort fpSort(unsigned n) {
    result.floating = true;
    return n == 32 ? z.fpa_sort(8, 24) : z.fpa_sort(11, 53);
  }
  Term fp(const Term &x) { return x.mk_from_ieee_bv(fpSort(bits(x))); }
  Term raw(const Term &value) {
    return symbolic::floatBits(value, s.path, result.nanPath,
                               "wasm_nan_" + std::to_string(result.instructions));
  }
  Term fpCompare(unsigned op, const Term &x, const Term &y) {
    switch (op) {
    case 0:
      return z3::fp_eq(x, y);
    case 1:
      return !z3::fp_eq(x, y);
    case 2:
      return x < y;
    case 3:
      return x > y;
    case 4:
      return x <= y;
    case 5:
      return x >= y;
    }
    unsupported("floating comparison");
  }
  Term unary(unsigned op, const Term &x) {
    auto mask = word(uint64_t(1) << (bits(x) - 1), bits(x));
    if (op == 0)
      return x & ~mask;
    if (op == 1)
      return x ^ mask;
    if (op == 6)
      return raw(z3::sqrt(fp(x), z.fpa_rounding_mode()));
    auto mode = z3::to_expr(z, op == 2   ? Z3_mk_fpa_rtp(z)
                               : op == 3 ? Z3_mk_fpa_rtn(z)
                               : op == 4 ? Z3_mk_fpa_rtz(z)
                                         : Z3_mk_fpa_rne(z));
    return raw(z3::to_expr(z, Z3_mk_fpa_round_to_integral(z, mode, fp(x))));
  }
  Term arithmetic(unsigned op, const Term &left, const Term &right) {
    auto x = fp(left), y = fp(right);
    switch (op) {
    case 0:
      return raw(x + y);
    case 1:
      return raw(x - y);
    case 2:
      return raw(x * y);
    case 3:
      return raw(x / y);
    case 4:
    case 5: {
      bool minimum = op == 4;
      auto equal = minimum ? left | right : left & right;
      auto ordered =
          z3::ite(z3::fp_eq(x, y), equal, z3::ite(minimum ? x < y : x > y, left, right));
      // Compute a NaN on the unordered path only. Ordinary min/max do not
      // expose an intermediate arithmetic overflow or rounding decision.
      auto value = z3::ite(x.mk_is_nan() || y.mk_is_nan(), x + y, fp(ordered));
      return raw(value);
    }
    case 6: {
      auto sign = word(uint64_t(1) << (bits(left) - 1), bits(left));
      return (left & ~sign) | (right & sign);
    }
    }
    unsupported("floating arithmetic");
  }
  Term numeric(Frame &f, unsigned op) {
    auto y = f.pop();
    if (op < EqF32) {
      auto index = op - (op < Eqz64 ? Eqz32 : Eqz64);
      return boolean(index ? compare(index, f.pop(), y) : y == 0);
    }
    if (op < Clz32)
      return boolean(fpCompare(op - (op < EqF64 ? EqF32 : EqF64), fp(f.pop()), fp(y)));
    if (op < Abs32) {
      auto base = op < Clz64 ? Clz32 : Clz64;
      return op < base + 3 ? count(op - base, y) : integer(op - base - 3, f.pop(), y);
    }
    if (op < Wrap64) {
      auto base = op < Abs64 ? Abs32 : Abs64;
      return op < base + 7 ? unary(op - base, y) : arithmetic(op - base - 7, f.pop(), y);
    }
    if (op == Wrap64)
      return resize(y, 32);
    if (op == Extend32 || op == Extend32 + 1)
      return resize(y, 64, op == Extend32);
    if (op < Convert32 || op >= Saturate) {
      bool saturate = op >= Saturate;
      unsigned index = saturate       ? op - Saturate
                       : op < Trunc64 ? op - Trunc32
                                      : 4 + op - Trunc64;
      auto conversion =
          symbolic::truncateInteger(fp(y), index < 4 ? 32 : 64, !(index & 1), true);
      if (!saturate)
        unsafe(conversion.invalid);
      return conversion.word;
    }
    if (op == Demote || op == Promote)
      return raw(z3::fpa_to_fpa(fp(y), fpSort(op == Demote ? 32 : 64)));
    if (op < Reinterpret) {
      auto sort = fpSort(op < Demote ? 32 : 64);
      bool sign = !((op - (op < Demote ? Convert32 : Convert64)) & 1);
      return raw(sign ? z3::sbv_to_fpa(y, sort) : z3::ubv_to_fpa(y, sort));
    }
    if (op < Extend8)
      return y;
    constexpr unsigned widths[] = {8, 16, 8, 16, 32};
    require(op - Extend8 < std::size(widths), "unmodeled sign extension");
    return resize(resize(y, widths[op - Extend8]), bits(y), true);
  }
  void step() {
    auto &frame = s.calls.back();
    if (frame.pc == frame.body.code.size())
      return leave();
    require(++result.instructions <= 65536, "instruction expansion limit");
    auto &inst = frame.body.code[frame.pc++];
    auto op = inst.op;
    auto i = inst.immediate;
    auto &stack = frame.stack;
    switch (op) {
    case Nop:
    case Block:
    case Loop:
    case End:
      return;
    case Trap:
      return trap();
    case If:
      return branch(frame, inst, frame.pop() == 0);
    case Else:
    case Branch:
    case Return:
      return branch(frame, inst, z.bool_val(true));
    case BranchIf:
      return branch(frame, inst, frame.pop() != 0);
    case Call: {
      auto &target = run.module.functions.at(i);
      require(target.parameters <= stack.size(), "call argument underflow");
      auto first = stack.end() - target.parameters;
      Terms args(first, stack.end());
      stack.erase(first, stack.end());
      return enter(target, std::move(args));
    }
    case Drop:
      (void)frame.pop();
      return;
    case Select: {
      auto test = frame.pop(), y = frame.pop(), x = frame.pop();
      stack.push_back(z3::ite(test != 0, x, y));
      return;
    }
    case LocalGet:
      stack.push_back(frame.locals.at(i));
      return;
    case LocalSet:
      frame.locals.at(i) = frame.pop();
      return;
    case LocalTee:
      require(!stack.empty(), "missing local.tee value");
      frame.locals.at(i) = stack.back();
      return;
    case GlobalGet:
      stack.push_back(word(i == 0 ? s.sp : i == 1 ? Module::Status : Module::Heap));
      return;
    case GlobalSet:
      s.sp = concrete(frame.pop());
      require(s.sp <= Module::Stack, "stack pointer out of bounds");
      run.peak = std::max<size_t>(run.peak, Module::Stack - s.sp);
      return;
    case Const32:
    case ConstF32:
      stack.push_back(word(i));
      return;
    case Const64:
    case ConstF64:
      stack.push_back(word(i, 64));
      return;
    case Copy:
    case Fill:
      return bulk(frame, op == Copy);
    default:
      break;
    }
    if (op >= Load32 && op <= Store64_32) {
      auto form = access(op);
      if (op >= Store32) {
        auto value = frame.pop();
        store(concrete(frame.pop()) + i, value, form.bytes);
      } else {
        auto value = load(concrete(frame.pop()) + i, form.bytes);
        stack.push_back(resize(value, width(form.type), form.sign));
      }
    } else {
      auto value = numeric(frame, op);
      stack.push_back(std::move(value));
    }
  }
};
} // namespace

symbolic::LLVMResult evaluate(symbolic::Inputs &frame, const Signature &signature,
                              std::string_view bytes, size_t &peak) {
  auto module = parse(bytes);
  Execution run{module, signature, frame.z};
  auto &entry = run.work.emplace_back(State{frame.z.bool_val(true)});
  Interpreter init{run, entry};
  uint32_t first = Module::Heap;
  for (size_t j = 0; j < frame.args.size(); ++j) {
    auto packed = slots::pack(frame.args[j]);
    for (size_t k = 0; k < signature.parameters[j].width(); ++k) {
      init.store(first, slots::slice(packed, k, 1), 8, true);
      first += 8;
    }
  }
  require(first == run.output && run.written + 8 <= 65 * 65536, "invalid browser layout");
  auto stream = init.word(run.written + 8);
  init.enter(module.functions.at(module.entry),
             {init.word(Module::Heap), init.word(run.output), stream, init.word(0, 64),
              stream, init.word(0, 64), init.word(run.written)});
  while (!run.work.empty()) {
    auto state = std::move(run.work.back());
    run.work.pop_back();
    Interpreter interpreter{run, state};
    while (!state.done)
      interpreter.step();
  }
  peak = run.peak;
  return run.result;
}
} // namespace graphc::detail::wasm
