#include "WasmProgram.h"
#include <algorithm>
#include <bit>

namespace graphc::detail::wasm {
Access access(unsigned op) {
  constexpr Access forms[] = {
      {I32, 4},       {I64, 8}, {F32, 4},       {F64, 8}, {I32, 1, true}, {I32, 1},
      {I32, 2, true}, {I32, 2}, {I64, 1, true}, {I64, 1}, {I64, 2, true}, {I64, 2},
      {I64, 4, true}, {I64, 4}, {I32, 4},       {I64, 8}, {F32, 4},       {F64, 8},
      {I32, 1},       {I32, 2}, {I64, 1},       {I64, 2}, {I64, 4}};
  require(op >= Load32 && op - Load32 < std::size(forms), "unknown memory opcode");
  return forms[op - Load32];
}

namespace {
// The linker's relocations may leave padded LEB values. Accept the legal
// padding but never wrap a high payload bit or continue past the last byte.
struct Reader {
  std::string_view input;

  std::string_view take(size_t count) {
    require(count <= input.size(), "truncated binary");
    auto result = input.substr(0, count);
    input.remove_prefix(count);
    return result;
  }
  uint8_t byte() { return static_cast<uint8_t>(take(1).front()); }
  uint64_t leb(unsigned bits, bool sign) {
    uint64_t result = 0;
    for (unsigned shift = 0; shift < bits; shift += 7) {
      auto b = byte();
      auto k = bits - shift;
      if (k < 7) {
        auto extra = 127u & (127u << k);
        bool negative = sign && (b & (1u << (k - 1)));
        require((b & extra) == (negative ? extra : 0), "invalid LEB high bits");
      }
      result |= uint64_t(b & 127) << shift;
      if (!(b & 128)) {
        if (sign && (b & 64) && shift + 7 < 64)
          result |= UINT64_MAX << (shift + 7);
        return bits == 32 ? uint32_t(result) : result;
      }
    }
    unsupported("oversized LEB");
  }
  uint32_t size() { return static_cast<uint32_t>(leb(32, false)); }
  uint64_t immediate(unsigned count) {
    uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i)
      value |= uint64_t(byte()) << (8 * i);
    return value;
  }
  Reader section(unsigned id) {
    require(byte() == id, "unexpected section, import or initializer");
    return {take(size())};
  }
  Kind type(bool block = false) {
    auto kind = byte();
    require((kind >= F64 && kind <= I32) || (block && kind == Void),
            "unsupported value type");
    return static_cast<Kind>(kind);
  }
  void finish() const { require(input.empty(), "trailing section data"); }
};

struct FuncType {
  std::vector<Kind> params;
  Kind result = Void;
};

struct Control {
  unsigned kind;
  size_t position, height;
  Kind result;
  bool unreachable = false;
  std::vector<size_t> branches{};
};

// Check each function including unreachable instructions. The only
// stack-polymorphic values are below an explicitly unreachable control edge.
struct Checker {
  const Module &module;
  Function &fn;
  size_t &instructions;
  std::vector<Control> blocks{};
  std::vector<Kind> stack{};

  Kind pop(Kind expected = Any) {
    auto &scope = blocks.back();
    if (stack.size() == scope.height) {
      require(scope.unreachable, "missing operand");
      return expected;
    }
    auto actual = stack.back();
    stack.pop_back();
    require(actual == expected || actual == Any || expected == Any, "operand type mismatch");
    return actual;
  }
  void push(Kind type) {
    if (type != Void) {
      require(stack.size() < 2048, "operand stack limit");
      stack.push_back(type);
    }
  }
  void stop() {
    blocks.back().unreachable = true;
    stack.resize(blocks.back().height);
  }
  void checkEnd(const Control &c) {
    if (c.result != Void)
      pop(c.result);
    require(stack.size() == c.height, "unexpected values at block end");
  }
  void numeric(unsigned op) {
    auto apply = [&](Kind from, Kind to, bool binary = false) {
      pop(from);
      if (binary)
        pop(from);
      push(to);
    };
    if (op < EqF32)
      return apply(op < Eqz64 ? I32 : I64, I32, op != Eqz32 && op != Eqz64);
    if (op < Clz32)
      return apply(op < EqF64 ? F32 : F64, I32, true);
    if (op < Abs32) {
      auto k = op < Clz64 ? I32 : I64;
      return apply(k, k, op >= (k == I32 ? Add32 : Add64));
    }
    if (op < Wrap64) {
      auto k = op < Abs64 ? F32 : F64;
      return apply(k, k, op >= (k == F32 ? AddF32 : AddF64));
    }
    if (op == Wrap64)
      return apply(I64, I32);
    if (op == Extend32 || op == Extend32 + 1)
      return apply(I32, I64);
    if (op < Convert32 || (op >= Saturate && op < Saturate + 8)) {
      unsigned index = op >= Saturate ? op - Saturate
                       : op < Trunc64 ? op - Trunc32
                                      : 4 + op - Trunc64;
      return apply((index & 2) ? F64 : F32, index < 4 ? I32 : I64);
    }
    if (op == Demote || op == Promote)
      return apply(op == Demote ? F64 : F32, op == Demote ? F32 : F64);
    if (op < Reinterpret) {
      auto base = op < Demote ? Convert32 : Convert64;
      return apply(op - base < 2 ? I32 : I64, op < Demote ? F32 : F64);
    }
    if (op < Extend8) {
      constexpr Kind kinds[] = {I32, I64, F32, F64};
      auto index = op - Reinterpret;
      return apply(kinds[index ^ 2], kinds[index]);
    }
    if (op <= Extend8 + 4)
      return apply(op < Extend8 + 2 ? I32 : I64, op < Extend8 + 2 ? I32 : I64);
    unsupported("unknown numeric opcode");
  }
  void operation(Reader &body, size_t pc, Instruction &inst) {
    unsigned op = inst.op;
    if (op == Trap)
      return stop();
    if (op == Nop)
      return;
    if (op == Block || op == Loop || op == If) {
      if (op == If)
        pop(I32);
      require(blocks.size() < 256, "nested block limit");
      blocks.push_back({op, pc, stack.size(), body.type(true)});
      return;
    }
    if (op == Else) {
      auto &c = blocks.back();
      require(c.kind == If, "unmatched else");
      checkEnd(c);
      fn.code[c.position].target = pc + 1;
      c.kind = Else;
      c.unreachable = false;
      c.branches.push_back(pc);
      return;
    }
    if (op == End) {
      auto &c = blocks.back();
      checkEnd(c);
      if (c.kind == If) {
        require(c.result == Void, "if without value on alternate path");
        fn.code[c.position].target = pc + 1;
      }
      for (auto branch : c.branches)
        fn.code[branch].target = pc + 1;
      auto result = c.result;
      blocks.pop_back();
      push(result);
      return;
    }
    if (op == Branch || op == BranchIf || op == Return) {
      auto depth = op == Return ? blocks.size() - 1 : size_t(body.size());
      require(depth < blocks.size(), "unknown label");
      if (op == BranchIf)
        pop(I32);
      auto &target = blocks[blocks.size() - 1 - depth];
      inst.height = target.height;
      if (target.kind == Loop)
        inst.target = target.position + 1;
      else {
        target.branches.push_back(pc);
        inst.keep = target.result != Void;
        if (inst.keep) {
          pop(target.result);
          if (op == BranchIf)
            push(target.result);
        }
      }
      if (op != BranchIf)
        stop();
      return;
    }
    if (op == Call) {
      auto id = body.size();
      require(id < module.functions.size(), "unknown direct call");
      auto &callee = module.functions[id];
      inst.immediate = id;
      for (size_t j = callee.parameters; j; --j)
        pop(callee.locals[j - 1]);
      return push(callee.result);
    }
    if (op == LocalGet || op == LocalSet || op == LocalTee) {
      auto i = body.size();
      require(i < fn.locals.size(), "unknown local");
      inst.immediate = i;
      if (op != LocalGet)
        pop(fn.locals[i]);
      if (op != LocalSet)
        push(fn.locals[i]);
      return;
    }
    if (op == GlobalGet || op == GlobalSet) {
      inst.immediate = body.size();
      require(inst.immediate < (op == GlobalGet ? 3u : 1u), "unknown or immutable global");
      if (op == GlobalGet)
        push(I32);
      else
        pop(I32);
      return;
    }
    if (op == Drop) {
      pop();
      return;
    }
    if (op == Select) {
      pop(I32);
      auto y = pop(), x = pop(y);
      return push(x);
    }
    if (op >= Load32 && op <= Store64_32) {
      auto form = access(op);
      require(body.size() <= unsigned(std::countr_zero(form.bytes)),
              "invalid memory alignment");
      inst.immediate = body.size();
      if (op >= Store32)
        pop(form.type);
      pop(I32);
      if (op < Store32)
        push(form.type);
      return;
    }
    if (op >= Const32 && op <= ConstF64) {
      constexpr Kind constants[] = {I32, I64, F32, F64};
      auto k = constants[op - Const32];
      inst.immediate =
          op < ConstF32 ? body.leb(width(k), true) : body.immediate(width(k) / 8);
      return push(k);
    }
    if (op == Prefix) {
      auto sub = body.size();
      require(sub < 8 || sub == 10 || sub == 11, "unsupported extended opcode");
      inst.op = op = Saturate + sub;
      if (op == Copy || op == Fill) {
        require(!body.byte() && (op == Fill || !body.byte()), "invalid memory index");
        for (int i = 0; i < 3; ++i)
          pop(I32);
        return;
      }
    }
    require(op >= Eqz32 && (op <= Extend8 + 4 || op >= Saturate), "unmodeled opcode");
    numeric(op);
  }
  void check(Reader body) {
    auto groups = body.size();
    require(groups <= 512, "local group limit");
    while (groups--) {
      auto n = body.size();
      require(n <= 2048 - fn.locals.size(), "local limit");
      fn.locals.insert(fn.locals.end(), n, body.type());
    }
    blocks.push_back({Return, 0, 0, fn.result});
    while (!blocks.empty()) {
      require(++instructions <= 131072, "decoded instruction limit");
      auto pc = fn.code.size();
      auto &instruction = fn.code.emplace_back(Instruction{body.byte()});
      operation(body, pc, instruction);
    }
    body.finish();
  }
};
} // namespace

Module parse(std::string_view bytes) {
  Reader input{bytes};
  require(bytes.size() <= 16 * 1024 * 1024 &&
              input.take(8) == std::string_view("\0asm\1\0\0\0", 8),
          "expected a wasm32 module");
  Module module{};
  auto types = input.section(1);
  auto n = types.size();
  require(n && n <= 1024, "type limit");
  std::vector<FuncType> table;
  while (n--) {
    require(types.byte() == 0x60, "expected function type");
    auto &fn = table.emplace_back();
    auto count = types.size();
    require(count <= 256, "parameter limit");
    while (count--)
      fn.params.push_back(types.type());
    auto results = types.size();
    require(results <= 1, "multi-value return");
    if (results)
      fn.result = types.type();
  }
  types.finish();
  auto functions = input.section(3);
  n = functions.size();
  require(n && n <= 1024, "function limit");
  while (n--) {
    auto index = functions.size();
    require(index < table.size(), "unknown function type");
    auto &type = table[index];
    module.functions.push_back({type.params.size(), type.params, type.result});
  }
  functions.finish();
  auto memory = input.section(5);
  require(memory.size() == 1 && memory.byte() == 1 && memory.size() == 65 &&
              memory.size() == 1024,
          "unexpected memory limits");
  memory.finish();
  auto globals = input.section(6);
  require(globals.size() == 3, "unexpected global count");
  for (unsigned j = 0; j < 3; ++j) {
    require(globals.type() == I32 && globals.byte() == (j == 0) &&
                globals.byte() == Const32 &&
                globals.leb(32, true) == (j == 2 ? Module::Heap : Module::Stack) &&
                globals.byte() == End,
            "unexpected global layout");
  }
  globals.finish();
  auto exports = input.section(7);
  require(exports.size() == 4, "unexpected export count");
  std::map<std::string_view, std::pair<uint8_t, uint32_t>> names;
  for (int j = 0; j < 4; ++j) {
    auto name = exports.take(exports.size());
    auto kind = exports.byte();
    require(names.emplace(name, std::pair{kind, exports.size()}).second, "duplicate export");
  }
  exports.finish();
  auto check = [&](std::string_view name, unsigned kind) {
    auto found = names.find(name);
    require(found != names.end() && found->second.first == kind,
            "missing or mistyped export");
    return found->second.second;
  };
  require(check("memory", 2) == 0 && check("graphc_status", 3) == 1 &&
              check("__heap_base", 3) == 2,
          "wrong exported addresses");
  module.entry = check("graphc_run", 0);
  require(module.entry < module.functions.size(), "missing entry");
  auto &signature = module.functions[module.entry];
  require(signature.result == Void &&
              signature.locals == std::vector<Kind>{I32, I32, I32, I64, I32, I64, I32},
          "unexpected browser entry ABI");
  auto code = input.section(10);
  require(code.size() == module.functions.size(), "incomplete code section");
  size_t instructions = 0;
  for (auto &fn : module.functions)
    Checker{module, fn, instructions}.check({code.take(code.size())});
  code.finish();
  input.finish();
  return module;
}
} // namespace graphc::detail::wasm
