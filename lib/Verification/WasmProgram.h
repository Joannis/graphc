#pragma once
#include "LLVMExecution.h"

namespace graphc::detail::wasm {
[[noreturn]] inline void unsupported(std::string message) {
  throw Error("unsupported", "WebAssembly validation: " + std::move(message));
}
inline void require(bool test, std::string_view message) {
  if (!test)
    unsupported(std::string(message));
}

// The closed module has no imports, table, initializers or hidden entry.
// Byte values are the scalar opcodes and value types in the wasm binary.
enum Kind : uint8_t { Any = 0, Void = 0x40, F64 = 0x7c, F32, I64, I32 };
inline unsigned width(Kind k) { return k == I64 || k == F64 ? 64 : 32; }
enum Code : unsigned {
  Trap = 0,
  Nop,
  Block,
  Loop,
  If,
  Else,
  End = 0x0b,
  Branch,
  BranchIf,
  Return = 0x0f,
  Call,
  Drop = 0x1a,
  Select,
  LocalGet = 0x20,
  LocalSet,
  LocalTee,
  GlobalGet,
  GlobalSet,
  Load32 = 0x28,
  Store32 = 0x36,
  Store64_32 = 0x3e,
  Const32 = 0x41,
  Const64,
  ConstF32,
  ConstF64,
  Eqz32 = 0x45,
  Eqz64 = 0x50,
  EqF32 = 0x5b,
  EqF64 = 0x61,
  Clz32 = 0x67,
  Add32 = 0x6a,
  Clz64 = 0x79,
  Add64 = 0x7c,
  Abs32 = 0x8b,
  AddF32 = 0x92,
  Abs64 = 0x99,
  AddF64 = 0xa0,
  Wrap64 = 0xa7,
  Trunc32 = 0xa8,
  Extend32 = 0xac,
  Trunc64 = 0xae,
  Convert32 = 0xb2,
  Demote = 0xb6,
  Convert64 = 0xb7,
  Promote = 0xbb,
  Reinterpret = 0xbc,
  Extend8 = 0xc0,
  Prefix = 0xfc,
  Saturate = 0x100,
  Copy = 0x10a,
  Fill
};
struct Instruction {
  unsigned op;
  uint64_t immediate = 0;
  // Checked continuation for a structured branch. The executor does not
  // have to parse an unselected block or search for a matching label.
  size_t target = 0, height = 0;
  bool keep = false;
};
struct Function {
  size_t parameters;
  std::vector<Kind> locals;
  Kind result;
  std::vector<Instruction> code{};
};
struct Module {
  std::vector<Function> functions;
  size_t entry;
  static constexpr uint32_t Stack = 4 * 1024 * 1024;
  static constexpr uint32_t Status = Stack, Heap = Stack + 32;
};
struct Access {
  Kind type;
  unsigned bytes;
  bool sign = false;
};
Access access(unsigned op);
Module parse(std::string_view);
symbolic::LLVMResult evaluate(symbolic::Inputs &, const Signature &, std::string_view bytes,
                              size_t &peak);
} // namespace graphc::detail::wasm
