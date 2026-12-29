#include "Machine.h"
#include "../Semantics/LocalBytes.h"
#include "MachineLoop.h"
#include "ScalarFP.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Semantics/Storage.h"
#include <algorithm>
#include <deque>
#include <iterator>

namespace graphc::detail::machine {
using symbolic::ByteEffects;
namespace {
constexpr int64_t StackBudget = 32768, OffsetLimit = 1 << 20;
constexpr size_t MaxPaths = 4096, MaxPending = 96, MaxVisits = 65536;
void scalarSize(unsigned n) {
  require(n == 8 || n == 16 || n == 32 || n == 64 || n == 128, "unsupported access width");
}
template <typename Byte> Term little(unsigned count, Byte read) {
  // Keep the original term for an unmodified, full-width spill. Do
  // not identify reassembled partial overwrites with their old source.
  auto low = read(0);
  if (low.is_app() && low.decl().decl_kind() == Z3_OP_EXTRACT) {
    auto parent = low.arg(0);
    if (width(parent) == count * 8) {
      bool complete = true;
      for (unsigned i = 0; i < count; ++i)
        if (!z3::eq(read(i), parent.extract(i * 8 + 7, i * 8))) {
          complete = false;
          break;
        }
      if (complete)
        return parent;
    }
  }
  auto value = read(count - 1);
  while (--count)
    value = z3::concat(value, read(count - 1));
  return value;
}
template <typename Sink> void split(const Term &bits, Sink write) {
  for (unsigned i = 0; i < width(bits); i += 8)
    write(i / 8, bits.extract(i + 7, i));
}
void setup(CPU &cpu) {
  auto &run = cpu.run;
  auto &signature = run.signature;
  auto x86 = [](size_t i) -> std::string {
    constexpr const char *names[] = {"RDI", "RSI", "RDX", "RCX", "R8", "R9"};
    return names[i];
  };
  auto argument = [&](size_t i, Word value) {
    if (run.arm)
      cpu.write("X" + std::to_string(i), std::move(value));
    else if (i < 6)
      cpu.write(x86(i), std::move(value));
    else
      cpu.store({Region::Stack, static_cast<int64_t>((i - 6) * 8)}, 64, value);
  };
  cpu.write("SP", Address{Region::Stack, 0});
  if (run.framed) {
    argument(0, Address{Region::Input, 0});
    argument(1, Address{Region::Output, 0});
    size_t i = 2;
    if (signature.effects.input || signature.effects.memory) {
      require(run.source || !signature.effects.input, "missing byte input");
      argument(i++, Address{Region::Source, 0});
      argument(i++, run.source ? run.source->length : cpu.immediate(0));
    }
    if (signature.effects.output || signature.effects.memory) {
      if (signature.effects.output)
        run.result.bytes.emplace(run.z);
      argument(i++, Address{Region::Sink, 0});
      argument(i++, run.result.bytes ? ByteEffects::capacity(run.z) : cpu.immediate(0));
      argument(i++, Address{Region::Cursor, 0});
    }
    if (signature.effects.memory)
      argument(i, Address{Region::Memory, 0});
  } else {
    require(signature.result.width() == 1 && run.inputs.size() <= MaxParameters,
            "invalid register entry");
    for (size_t i = 0; i < MaxParameters; ++i)
      argument(i, i < run.inputs.size() ? run.inputs[i] : cpu.immediate(0));
  }
}
} // namespace

Address CPU::offset(const Word &base, int64_t delta) const {
  auto a = pointer(base);
  require(a.region != Region::Link && a.region != Region::Page && delta >= -OffsetLimit &&
              delta <= OffsetLimit,
          "invalid address computation");
  a.offset += delta;
  require(a.offset >= -OffsetLimit && a.offset <= OffsetLimit, "unsupported address range");
  return a;
}
Address CPU::indexed(const Word &base, const Term &delta) const {
  auto a = pointer(base);
  require(width(delta) == 64, "invalid index width");
  if (a.region == Region::Stack) {
    int64_t n = 0;
    if (delta.simplify().is_numeral_i64(n))
      return offset(base, n);
    a.region = Region::StackByte;
    a.index = delta;
    return a;
  }
  if (a.region != Region::Source && a.region != Region::Sink) {
    int64_t n = 0;
    require(delta.simplify().is_numeral_i64(n), "variable index outside byte storage");
    return offset(base, n);
  }
  a.index = a.index ? *a.index + delta : delta;
  return a;
}
Word CPU::read(const std::string &name, unsigned n) {
  if (name == "XZR")
    return immediate(0);
  auto it = s.registers.find(name);
  if (s.iteration && !s.definedRegisters.contains(name))
    s.iteration->inputRegisters.insert(name);
  if (it == s.registers.end()) {
    // Unspecified incoming registers are independent universally quantified
    // words. A proof must hold for every possible initial register state.
    auto sym = "entry_" + name;
    it = s.registers.emplace(name, z.bv_const(sym.c_str(), n)).first;
  }
  if (auto *x = std::get_if<Term>(&it->second))
    require(width(*x) == n, "inconsistent physical register width");
  return it->second;
}
Term CPU::bits(const std::string &name, unsigned n) {
  return lowBits(read(name, name.starts_with("XMM") ? 128 : 64), n);
}
int64_t CPU::sp() const {
  auto it = s.registers.find("SP");
  require(it != s.registers.end(), "missing stack");
  return pointer(it->second).offset;
}
void CPU::write(const std::string &name, Word value) {
  if (name == "XZR")
    return;
  if (name == "SP") {
    auto a = pointer(value);
    require(a.region == Region::Stack && a.offset >= -StackBudget && a.offset <= 0 &&
                !(a.offset % (run.arm ? 16 : 8)),
            "stack bounds or alignment");
    if (s.registers.contains("SP") && a.offset > sp()) {
      s.stack.erase(s.stack.begin(), s.stack.lower_bound(a.offset));
      s.conditionalStack.erase(s.conditionalStack.begin(),
                               s.conditionalStack.lower_bound(a.offset));
    }
    run.peak = std::max(run.peak, static_cast<size_t>(-a.offset));
  }
  if (auto *v = std::get_if<Term>(&value))
    require(width(*v) == (name.starts_with("XMM") ? 128 : 64), "invalid register assignment");
  // A scalar write to an AArch64 vector register clears unused upper
  // bits. A full-width Q load supplies the high half immediately after it.
  if (run.arm && name.starts_with('V'))
    s.registers.insert_or_assign("high_" + name, immediate(0));
  if (s.iteration)
    s.definedRegisters.insert(name);
  s.registers.insert_or_assign(name, std::move(value));
}
Term CPU::stackByte(const Address &address, unsigned n, const std::optional<Term> &value) {
  require(n == 8 && address.index && !s.iteration, "unsupported indexed stack byte access");
  require((run.memoryWork += MaxLocalByteCapacity) <= 2 * 1024 * 1024,
          "machine memory work limit");
  auto end = s.frames.empty() ? int64_t(0) : s.frames.back().sp - (run.arm ? 0 : 8);
  auto begin = std::max(sp(), address.offset);
  end = std::min(end, address.offset + MaxLocalByteCapacity);
  auto valid = z.bool_val(false);
  auto result = immediate(0, 8);
  // A saved pointer and its remaining bytes are indivisible. A conditional
  // write to an empty byte initializes it only when its index is selected.
  for (auto slot = begin; slot < end; ++slot) {
    auto it = s.stack.upper_bound(slot);
    if (it != s.stack.begin()) {
      auto prior = std::prev(it);
      if (slot - prior->first < 8 && std::holds_alternative<Address>(prior->second))
        continue;
    }
    auto old = s.stack.find(slot);
    auto selected = *address.index == immediate(slot - address.offset);
    if (old == s.stack.end()) {
      if (value) {
        s.stack.emplace(slot, *value);
        s.conditionalStack.emplace(slot, selected);
        valid = valid || selected;
      }
      continue;
    }
    auto byte = number(old->second);
    auto condition = s.conditionalStack.find(slot);
    auto defined =
        condition == s.conditionalStack.end() ? z.bool_val(true) : condition->second;
    valid = valid || (selected && (value ? z.bool_val(true) : defined));
    if (value) {
      old->second = choose(selected, *value, byte);
      if (condition != s.conditionalStack.end())
        condition->second = selected || defined;
    } else
      result = choose(selected, byte, result);
  }
  unsafe(!valid);
  return result;
}

Word CPU::load(Address where, unsigned n) {
  scalarSize(n);
  if (where.region == Region::StackByte)
    return stackByte(where, n, std::nullopt);
  auto base = where.offset, bytes = int64_t(n / 8);
  require((run.memoryWork += bytes) <= 2 * 1024 * 1024, "machine memory work limit");
  if (where.region == Region::Literal) {
    require(base >= 0, "invalid literal offset");
    return symbolic::literalBytes(z, where.data, base, bytes);
  }
  if (where.region == Region::Source) {
    require(run.source, "missing input frame");
    auto index = where.index.value_or(immediate(0)) + immediate(base);
    unsafe(!ByteEffects::fits(index, bytes, run.source->length));
    return symbolic::readBytes(*run.source, index, bytes);
  }
  if (where.region == Region::Cursor) {
    require(!base && n == 64 && run.result.bytes, "invalid output cursor read");
    unsafe(!run.result.bytes->initialized);
    return run.result.bytes->length;
  }
  if (where.region == Region::Input) {
    require(base >= 0 && base + bytes <= int64_t(run.inputs.size() * 8),
            "load outside input frame");
    return little(bytes, [&](int64_t i) {
      unsigned low = ((base + i) % 8) * 8;
      return run.inputs.at((base + i) / 8).extract(low + 7, low);
    });
  }
  require(where.region == Region::Stack && base >= sp() && base + bytes <= 16,
          "load outside stack");
  if (s.iteration) {
    // A saved pointer is one indivisible cell. Other spills are byte-addressed.
    auto it = s.stack.find(base);
    bool pointerCell = it != s.stack.end() && std::holds_alternative<Address>(it->second);
    for (int64_t at = base; at < base + (pointerCell ? 1 : bytes); ++at)
      if (!s.definedStack.contains(at))
        s.iteration->inputStack.insert(at);
  }
  if (auto it = s.stack.find(base);
      it != s.stack.end() && std::holds_alternative<Address>(it->second)) {
    require(n == 64, "partial read of saved address");
    return it->second;
  }
  return little(bytes, [&](int64_t i) {
    auto it = s.stack.find(base + i);
    require(it != s.stack.end(), "uninitialized stack read");
    if (auto condition = s.conditionalStack.find(base + i);
        condition != s.conditionalStack.end())
      unsafe(!condition->second);
    return number(it->second);
  });
}
void CPU::store(Address where, unsigned n, const Word &value) {
  scalarSize(n);
  if (where.region == Region::StackByte) {
    (void)stackByte(where, n, lowBits(value, n));
    return;
  }
  auto base = where.offset, bytes = int64_t(n / 8);
  require((run.memoryWork += bytes) <= 2 * 1024 * 1024, "machine memory work limit");
  if (where.region == Region::Cursor) {
    require(!base && n == 64 && run.result.bytes, "invalid output cursor store");
    run.result.bytes->setLength(s.path, number(value));
    return;
  }
  if (where.region == Region::Sink) {
    require(run.result.bytes.has_value(), "missing output buffer");
    auto index = where.index.value_or(immediate(0)) + immediate(base);
    unsafe(!ByteEffects::fits(index, bytes, ByteEffects::capacity(z)));
    run.result.bytes->store(s.path, index, lowBits(value, n));
    return;
  }
  if (where.region == Region::Output) {
    require(base >= 0 && base + bytes <= int64_t(run.signature.result.width() * 8),
            "store outside output frame");
    split(lowBits(value, n), [&](unsigned i, Term data) {
      s.output.insert_or_assign(base + i, std::move(data));
    });
    return;
  }
  require(where.region == Region::Stack && base >= sp() &&
              base + bytes <= (s.frames.empty() ? 16 : 0),
          "store outside stack");
  if (s.iteration)
    for (int64_t at = base; at < base + bytes; ++at)
      s.definedStack.insert(at);
  s.conditionalStack.erase(s.conditionalStack.lower_bound(base),
                           s.conditionalStack.lower_bound(base + bytes));
  // A partial overwrite invalidates an entire spilled pointer.
  for (auto it = s.stack.lower_bound(base - 7);
       it != s.stack.end() && it->first < base + bytes;) {
    if (it->first >= base || std::holds_alternative<Address>(it->second))
      it = s.stack.erase(it);
    else
      ++it;
  }
  if (auto *a = std::get_if<Address>(&value)) {
    require(n == 64, "partial store of an address");
    s.stack.emplace(base, *a);
  } else {
    split(lowBits(value, n),
          [&](unsigned i, Term data) { s.stack.emplace(base + i, std::move(data)); });
  }
}

void CPU::helper(const std::string &name) {
  constexpr const char *x86Args[] = {"RDI", "RSI", "RDX", "RCX", "R8", "R9"};
  auto arg = [&](unsigned i) {
    if (i < (run.arm ? 8u : 6u))
      return read(run.arm ? "X" + std::to_string(i) : x86Args[i]);
    return load({Region::Stack, sp() + 8 * (i - (run.arm ? 8 : 6))}, 64);
  };
  auto word = [&](unsigned i) { return number(arg(i)); };
  bool literal = name == "graphc_own_buffer", memory = name == "graphc_memory";
  bool buffered = name == "graphc_buffered";
  if (literal || memory || buffered)
    require(pointer(arg(buffered ? 6 : 0)) == Address{Region::Memory, 0},
            "invalid worker memory context");
  auto frame = pointer(arg(literal ? 4 : 5));
  auto stackArgs = buffered ? (run.arm ? 8 : 24) : 0;
  auto checkFrame = [&](int64_t extent) {
    require(!s.frames.empty() && frame.region == Region::Stack && frame.offset % 8 == 0 &&
                frame.offset >= sp() + stackArgs &&
                frame.offset + extent <= s.frames.back().sp - (run.arm ? 0 : 8),
            "worker call frame outside the current stack");
  };
  std::optional<Term> status;
  if (literal) {
    checkFrame(8);
    auto count = symbolic::CallEffects::constant(word(3));
    std::string_view data;
    if (count) {
      auto source = pointer(arg(2));
      require(source.region == Region::Literal && source.offset >= 0 &&
                  uint64_t(source.offset) <= source.data.size() &&
                  count <= source.data.size() - source.offset,
              "invalid static buffer");
      data = source.data.substr(source.offset, count);
    } else
      require(symbolic::CallEffects::constant(word(2)) == 0, "invalid empty buffer");
    auto owner = run.calls.transfer(s.path, word(1), data, number(load(frame, 64)));
    store(frame, 64, owner);
    status = symbolic::CallEffects::status(owner);
  } else {
    Terms metadata;
    for (unsigned j = memory ? 1 : 0; j < 5; ++j)
      metadata.push_back(word(j));
    if (buffered) {
      metadata.push_back(word(7));
      metadata.push_back(word(8));
    }
    auto &ep = memory ? run.calls.memory(metadata) : run.calls.resolve(metadata);
    checkFrame(8 * (memory ? size_t(GC_FRAME_WORDS) : std::max(ep.words(), ep.outputs)));
    Terms args;
    for (size_t j = 0; j < ep.words(); ++j)
      args.push_back(number(load(offset(frame, 8 * j), 64)));
    auto results = run.calls.exchange(s.path, ep, args, run.result.bytes);
    if (memory) {
      // Only result words are specified after a storage command.
      s.stack.erase(s.stack.lower_bound(frame.offset),
                    s.stack.lower_bound(frame.offset + 8 * GC_FRAME_WORDS));
      s.conditionalStack.erase(
          s.conditionalStack.lower_bound(frame.offset),
          s.conditionalStack.lower_bound(frame.offset + 8 * GC_FRAME_WORDS));
    }
    for (size_t j = 0; j < ep.outputs; ++j)
      store(offset(frame, 8 * j), 64, results[j]);
  }

  // Even a deterministic replay does not specify the volatile registers
  // left behind by a real C call. Preserve only the platform ABI.
  s.flags = {};
  s.division.reset();
  auto clobber = [&](std::string reg, unsigned width = 64) {
    auto key = "volatile_" + std::to_string(run.result.instructions) + "_" + reg;
    write(reg, z.bv_const(key.c_str(), width));
  };
  if (run.arm) {
    for (unsigned j = 0; j < (run.darwin ? 18u : 19u); ++j)
      clobber("X" + std::to_string(j));
    write("X30", Address{Region::Link, static_cast<int64_t>(++run.nextLink)});
    for (unsigned j = 0; j < 32; ++j) {
      auto reg = "V" + std::to_string(j);
      if (j < 8 || j >= 16)
        clobber(reg);
      clobber("high_" + reg);
    }
  } else {
    for (auto *reg : {"RAX", "RCX", "RDX", "RSI", "RDI", "R8", "R9", "R10", "R11"})
      clobber(reg);
    for (unsigned j = 0; j < 16; ++j)
      clobber("XMM" + std::to_string(j), 128);
  }
  if (status) {
    auto reg = run.arm ? "X0" : "RAX";
    write(reg, z3::concat(bits(reg).extract(63, 32), *status));
  }
}

void CPU::enter(const std::string &target) {
  require(sp() % 16 == 0, "unaligned stack at call");
  if (symbolic::cpuHelper(target))
    return helper(target);
  if (target == "graphc_fail") {
    uint64_t reason = 0;
    require(bits(run.arm ? "X0" : "RDI").simplify().is_numeral_u64(reason) &&
                reason < std::size(GuardReasons) && reason,
            "invalid failure callback");
    auto &failure = run.result.failure;
    failure = choose(s.path, immediate(reason, 8), failure);
    s.done = true;
    return;
  }
  auto it = run.image.find(target);
  require(it != run.image.end(), "unresolved machine call");
  require(s.frames.size() <= MaxCallDepth, "machine call depth");
  Return frame{s.function, s.pc, sp(), {Region::Link, static_cast<int64_t>(++run.nextLink)}};
  auto preserve = [&](std::string reg) { frame.preserved.emplace(reg, read(reg)); };
  if (run.arm) {
    for (unsigned i = run.darwin ? 18 : 19; i <= 29; ++i)
      preserve("X" + std::to_string(i));
    for (unsigned i = 8; i <= 15; ++i)
      preserve("V" + std::to_string(i));
    write("X30", frame.link);
    // Linker veneers may use the two intra-procedure scratch registers.
    for (auto *reg : {"X16", "X17"}) {
      auto sym = "call_" + std::to_string(run.nextLink) + reg;
      write(reg, z.bv_const(sym.c_str(), 64));
    }
  } else {
    for (auto *r : {"RBX", "RBP", "R12", "R13", "R14", "R15"})
      preserve(r);
    write("SP", offset(read("SP"), -8));
    store(pointer(read("SP")), 64, frame.link);
  }
  s.frames.push_back(std::move(frame));
  s.flags = {};
  s.function = target;
  s.pc = it->second.start;
}

void CPU::leave() {
  require(!s.frames.empty(), "return with no matching call");
  auto frame = std::move(s.frames.back());
  s.frames.pop_back();
  auto link = run.arm ? read("X30") : load(pointer(read("SP")), 64);
  require(pointer(link) == frame.link, "return address was not preserved");
  if (!run.arm)
    write("SP", offset(read("SP"), 8));
  require(sp() == frame.sp, "unbalanced stack");
  for (auto &[reg, before] : frame.preserved) {
    auto after = read(reg);
    if (auto *a = std::get_if<Address>(&before))
      require(*a == pointer(after), "saved pointer changed");
    else if (!z3::eq(number(before), number(after)))
      unsafe(number(before) != number(after));
  }
  s.function = std::move(frame.caller);
  s.pc = frame.pc;
  s.flags = {};
  if (!s.frames.empty())
    return;
  Term value = immediate(0);
  if (run.framed) {
    auto output = [&](int64_t slot) {
      return little(8, [&](int64_t i) {
        auto it = s.output.find(slot * 8 + i);
        require(it != s.output.end(), "unwritten result byte");
        return it->second;
      });
    };
    value = output(0);
    for (size_t i = 1; i < run.signature.result.width(); ++i)
      value = z3::concat(value, output(i));
  } else
    value = bits(run.arm ? "X0" : "RAX");
  run.result.returned = run.result.returned || s.path;
  run.result.output = choose(s.path, value, run.result.output);
  s.done = true;
}

void CPU::jump(int64_t target) {
  require(run.image.at(s.function).instructions.contains(target),
          "branch outside a procedure or into an instruction");
  if (target < s.pc && run.splits && run.unreachable(s.path)) {
    s.done = true;
    return;
  }
  if (target < s.pc && ++s.frames.back().backedges[target] > MaxProofIterations) {
    run.result.cutoff = run.result.cutoff || s.path;
    s.done = true;
    return;
  }
  s.pc = target;
}
void CPU::branch(const Term &test, int64_t target) {
  auto cond = test.simplify();
  if (cond.is_false())
    return;
  if (cond.is_true())
    return jump(target);
  require(++run.splits <= MaxPaths && run.work.size() < MaxPending,
          "machine path expansion limit");
  auto &other = run.work.emplace_back(s);
  other.path = s.path && !test;
  s.path = s.path && test;
  jump(target);
}
void CPU::unsafe(const Term &flag) {
  run.result.unsafe = run.result.unsafe || (s.path && flag);
}
Term Flags::less(bool inclusive) const {
  if (comparison) {
    auto &[x, y] = *comparison;
    return inclusive ? x <= y : x < y;
  }
  auto test = flag(negative) != flag(overflow);
  return inclusive ? flag(zero) || test : test;
}
void CPU::logic(const Term &result) {
  auto &f = s.flags;
  f.comparison.reset();
  f.negative = bit(result, width(result) - 1);
  f.zero = result == immediate(0, width(result));
  f.carry = z.bool_val(false);
  f.overflow = z.bool_val(false);
  if (!run.arm) {
    auto even = z.bool_val(true);
    for (unsigned i = 0; i < 8; ++i)
      even = even != bit(result, i);
    f.parity = even;
  }
}
Term CPU::arithmetic(const Term &x, const Term &y, bool sub, bool flags) {
  require(width(x) == width(y), "arithmetic register width mismatch");
  auto result = sub ? x - y : x + y;
  if (flags) {
    logic(result);
    auto sign = width(x) - 1;
    auto a = bit(x, sign), b = bit(y, sign);
    if (sub) {
      s.flags.comparison = std::pair{x, y};
      s.flags.zero = x == y;
    }
    s.flags.overflow = (sub ? a != b : a == b) && (bit(result, sign) != a);
    s.flags.carry = sub ? (run.arm ? z3::uge(x, y) : z3::ult(x, y)) : z3::ult(result, x);
  }
  return result;
}
Term CPU::floating(const Term &value) {
  auto bits = width(value);
  require(bits == 32 || bits == 64, "unsupported float width");
  run.result.floating = true;
  return value.mk_from_ieee_bv(bits == 32 ? z.fpa_sort(8, 24) : z.fpa_sort(11, 53));
}
Term CPU::truncateFloat(const Term &value, unsigned bits, bool sign) {
  require((bits == 32 || bits == 64) && (run.arm || sign), "unsupported scalar conversion");
  return symbolic::truncateInteger(value, bits, sign, run.arm).word;
}
Term CPU::raw(const Term &value) {
  return symbolic::floatBits(value, s.path, run.result.nanPath,
                             "object_nan_" + std::to_string(run.result.instructions));
}

LLVMResult evaluate(Inputs &frame, const Signature &sig, const Target &target,
                    const symbolic::CPUEntry &abi, const Image &image, size_t &peak,
                    symbolic::CallEffects &calls,
                    const std::function<bool(const Term &)> &unreachable) {
  std::deque<LoopFrame> iterations;
  auto subject = calls.loop ? symbol(calls.loop->function) : std::string{};
  size_t edgeCount = 0;
  Execution run{image,
                sig,
                !target.triple.starts_with("x86_64"),
                target.triple.starts_with("arm64-apple-"),
                abi.framed,
                frame.z,
                calls,
                unreachable,
                frame.bytes()};
  for (size_t i = 0; i < frame.args.size(); ++i) {
    auto packed = slots::pack(frame.args[i]);
    for (size_t j = 0; j < sig.parameters[i].width(); ++j)
      run.inputs.push_back(slots::slice(packed, j, 1));
  }
  auto &entry = run.work.emplace_back(State{frame.z.bool_val(true), "", 0});
  CPU initial{run, entry};
  setup(initial);
  initial.enter(abi.name);
  while (!run.work.empty()) {
    auto state = std::move(run.work.back());
    run.work.pop_back();
    if (run.splits >= 8 && run.unreachable(state.path))
      continue;
    CPU cpu{run, state};
    while (!state.done) {
      require(++run.result.instructions <= MaxVisits, "machine instruction expansion limit");
      if (calls.loop && state.function == subject && state.pc == calls.loop->pc) {
        if (state.iteration) {
          require(++edgeCount <= 64, "too many machine loop paths");
          calls.loop->arrive(state.path, true, calls.position(), run.result.bytes);
          state.iteration->edges.push_back(std::move(state));
          break;
        }
        require(iterations.size() < 16, "too many machine loop entries");
        iterations.emplace_back().start(run, state);
      }
      auto &body = image.at(state.function);
      auto found = body.instructions.find(state.pc);
      require(found != body.instructions.end(), "execution falls off the end of code");
      auto &inst = found->second;
      state.pc = inst.next;
      if (run.arm)
        cpu.arm64(inst);
      else
        cpu.x86(inst);
    }
  }
  for (auto &iteration : iterations)
    iteration.finish(*calls.loop);
  peak = run.peak;
  return run.result;
}
} // namespace graphc::detail::machine
