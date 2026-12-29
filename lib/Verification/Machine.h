#pragma once
#include "LLVMExecution.h"
#include <functional>
#include <map>
#include <set>
#include <variant>

namespace graphc::detail::machine {
using symbolic::Inputs;
using symbolic::LLVMResult;
using symbolic::Term;
using symbolic::Terms;

[[noreturn]] inline void unsupported(std::string reason) {
  throw Error("unsupported", "object validation: " + std::move(reason));
}
inline void require(bool test, std::string_view reason) {
  if (!test)
    unsupported(std::string(reason));
}

struct Operand {
  // A dash denotes an absent x86 addressing register. Empty means immediate.
  std::string name;
  int64_t value = 0;
};
// Views refer to immutable object bytes held for the whole interpretation.
struct Literal {
  enum class Use { Page, Low, AddLow, ByteLow, Relative };
  Use use;
  std::string_view bytes;
  int64_t offset;
};
struct Instruction {
  int64_t pc, next;
  std::string op;
  std::vector<Operand> operands{};
  std::string target{};
  std::string constant{};
  std::optional<Literal> literal{};
  const std::string &reg(size_t i) const {
    require(i < operands.size() && !operands[i].name.empty(), "expected a register");
    return operands[i].name;
  }
  int64_t imm(size_t i) const {
    require(i < operands.size() && operands[i].name.empty(), "expected an immediate");
    return operands[i].value;
  }
};
struct Procedure {
  int64_t start;
  std::map<int64_t, Instruction> instructions{};
};
using Image = std::map<std::string, Procedure, std::less<>>;
using Objects = std::map<NodeID, std::string>;
Image readImage(const Target &, const Objects &, const symbolic::CPUEntry &);

// Pointers may be copied and spilled, but never observed as integers.
// Only bounded byte regions permit symbolic address calculations.
enum class Region {
  Input,
  Output,
  Stack,
  StackByte,
  Link,
  Source,
  Sink,
  Cursor,
  Page,
  Literal,
  Memory
};
struct Address {
  Region region;
  int64_t offset;
  std::optional<Term> index{};
  std::string_view data{};
  bool operator==(const Address &other) const {
    return region == other.region && data.data() == other.data.data() &&
           offset == other.offset && bool(index) == bool(other.index) &&
           (!index || z3::eq(*index, *other.index));
  }
};
// A byte-register write can replace the low part of a dead pointer.
// Retain only bits known after that write. Never reconstruct the pointer.
struct Partial {
  Term low;
};
using Word = std::variant<Term, Address, Partial>;
using Registers = std::map<std::string, Word, std::less<>>;
struct Flags {
  std::optional<Term> negative, zero, carry, overflow, parity;
  // After subtraction N xor V is exactly signed x < y, even on overflow.
  // Keep the original comparison so guards share a term with the graph.
  std::optional<std::pair<Term, Term>> comparison{};
  Term less(bool inclusive = false) const;
};
struct Return {
  std::string caller;
  int64_t pc, sp;
  Address link;
  Registers preserved{};
  std::map<int64_t, size_t> backedges{};
};
struct Division {
  Term numerator, divisor, quotient;
  bool sign;
};
struct LoopFrame;
struct State {
  Term path;
  std::string function;
  int64_t pc;
  Registers registers{};
  std::map<int64_t, Word> stack{};
  std::map<int64_t, Term> conditionalStack{};
  std::map<int64_t, Term> output{};
  Flags flags{};
  std::optional<Division> division{};
  std::vector<Return> frames{};
  bool done = false;
  LoopFrame *iteration = nullptr;
  std::set<std::string> definedRegisters{};
  std::set<int64_t> definedStack{};
};
struct Execution {
  const Image &image;
  const Signature &signature;
  bool arm, darwin, framed;
  z3::context &z;
  symbolic::CallEffects &calls;
  const std::function<bool(const Term &)> &unreachable;
  const symbolic::SymbolicInput *source = nullptr;
  Terms inputs{};
  std::vector<State> work{};
  size_t nextLink = 0, splits = 0, memoryWork = 0, peak = 0;
  LLVMResult result{z.bv_val(0, signature.result.width() * 64),
                    z.bool_val(false),
                    z.bv_val(0, 8),
                    z.bool_val(false),
                    z.bool_val(false),
                    z.bool_val(false),
                    0,
                    false};
};

inline unsigned width(const Term &x) { return x.get_sort().bv_size(); }
inline Term narrow(const Term &x, unsigned bits) {
  require(bits && width(x) >= bits, "invalid register width");
  return width(x) == bits ? x : x.extract(bits - 1, 0);
}
inline Term widen(const Term &x, unsigned bits, bool sign = false) {
  if (width(x) >= bits)
    return narrow(x, bits);
  return sign ? z3::sext(x, bits - width(x)) : z3::zext(x, bits - width(x));
}
inline Term number(const Word &word) {
  auto *bits = std::get_if<Term>(&word);
  if (!bits)
    unsupported("pointer used as a number");
  return *bits;
}
inline Term lowBits(const Word &word, unsigned bits) {
  if (auto *p = std::get_if<Partial>(&word))
    return narrow(p->low, bits);
  return narrow(number(word), bits);
}
inline Address pointer(const Word &word) {
  auto *address = std::get_if<Address>(&word);
  if (!address)
    unsupported("unknown address");
  return *address;
}
inline Term flag(const std::optional<Term> &value) {
  if (!value)
    unsupported("undefined status flag");
  return *value;
}
inline Term bit(const Term &word, unsigned index) {
  require(index < width(word), "bit index out of bounds");
  return word.extract(index, index) == word.ctx().bv_val(1, 1);
}
inline Term choose(const Term &test, const Term &yes, const Term &no) {
  return z3::ite(test, yes, no);
}

struct CPU {
  Execution &run;
  State &s;
  z3::context &z = run.z;

  Term immediate(int64_t value, unsigned n = 64) const { return z.bv_val(value, n); }
  Address offset(const Word &, int64_t) const;
  Address indexed(const Word &, const Term &) const;
  Word read(const std::string &name, unsigned bits = 64);
  Term bits(const std::string &name, unsigned n = 64);
  void write(const std::string &name, Word word);
  int64_t sp() const;
  Term stackByte(const Address &, unsigned bits, const std::optional<Term> &value);
  Word load(Address, unsigned bits);
  void store(Address, unsigned bits, const Word &);
  void enter(const std::string &target);
  void helper(const std::string &name);
  void leave();
  void jump(int64_t target);
  void branch(const Term &, int64_t target);
  void unsafe(const Term &);
  void logic(const Term &result);
  Term arithmetic(const Term &left, const Term &right, bool subtract, bool flags = true);
  Term floating(const Term &);
  Term raw(const Term &);
  Term truncateFloat(const Term &, unsigned bits, bool sign);
  void arm64(const Instruction &);
  void x86(const Instruction &);
};

LLVMResult evaluate(Inputs &, const Signature &, const Target &, const symbolic::CPUEntry &,
                    const Image &, size_t &peak, symbolic::CallEffects &,
                    const std::function<bool(const Term &)> &unreachable);
} // namespace graphc::detail::machine
