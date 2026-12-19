#include "Machine.h"
#include <charconv>

namespace graphc::detail::machine {
namespace {
Term condition(const Flags &f, int64_t code) {
  switch (code) {
  case 0:
    return flag(f.overflow);
  case 1:
    return !flag(f.overflow);
  case 2:
    return flag(f.carry);
  case 3:
    return !flag(f.carry);
  case 4:
    return flag(f.zero);
  case 5:
    return !flag(f.zero);
  case 6:
    return flag(f.carry) || flag(f.zero);
  case 7:
    return !flag(f.carry) && !flag(f.zero);
  case 8:
    return flag(f.negative);
  case 9:
    return !flag(f.negative);
  case 10:
    return flag(f.parity);
  case 11:
    return !flag(f.parity);
  case 12:
    return f.less();
  case 13:
    return !f.less();
  case 14:
    return f.less(true);
  case 15:
    return !f.less(true);
  default:
    unsupported("invalid x86 condition");
  }
}
std::string physical(const std::string &name) {
  if (name == "RSP" || name == "ESP" || name == "SP" || name == "SPL")
    return "SP";
  if (name == "SIL" || name == "DIL" || name == "BPL")
    return "R" + name.substr(0, 2);
  if (name == "AL" || name == "BL" || name == "CL" || name == "DL")
    return "R" + name.substr(0, 1) + "X";
  if (name == "AH" || name == "BH" || name == "CH" || name == "DH")
    unsupported("high byte register");
  if (name.starts_with('E'))
    return "R" + name.substr(1);
  if (name.starts_with('R')) {
    if (name.size() >= 3 && name[1] >= '0' && name[1] <= '9' &&
        (name.back() == 'D' || name.back() == 'W' || name.back() == 'B'))
      return name.substr(0, name.size() - 1);
    return name;
  }
  if (name.size() == 2 && name != "-")
    return "R" + name;
  if (name.starts_with("XMM"))
    return name;
  unsupported("unmodeled register " + name);
}

unsigned parseWidth(std::string_view &name) {
  unsigned n = 0;
  auto number = std::from_chars(name.data(), name.data() + name.size(), n);
  require(number.ec == std::errc{} && (n == 8 || n == 16 || n == 32 || n == 64),
          "bad operand width");
  name.remove_prefix(number.ptr - name.data());
  return n;
}
Term replaceLow(const Term &full, const Term &low) {
  require(width(full) > width(low), "bad partial register access");
  return z3::concat(full.extract(width(full) - 1, width(low)), low);
}
} // namespace

void CPU::x86(const Instruction &i) {
  auto &op = i.op;
  auto reg = [&](size_t k) { return physical(i.reg(k)); };
  auto word = [&](size_t k, unsigned n) {
    auto &name = i.reg(k);
    if (name == "AH" || name == "BH" || name == "CH" || name == "DH") {
      require(n == 8, "invalid high byte read");
      return bits("R" + name.substr(0, 1) + "X").extract(15, 8);
    }
    return bits(reg(k), n);
  };
  auto put = [&](const std::string &dst, const Term &data) {
    auto n = width(data);
    if (dst.starts_with("XMM"))
      return write(dst, widen(data, 128));
    if (n >= 32)
      return write(dst, widen(data, 64));
    // A partial overwrite of an opaque incoming register can forget all
    // prior bits. It does not read a pointer or require the same pointer
    // on a later iteration. Any subsequent wider read still fails closed.
    if (s.iteration && !s.definedRegisters.contains(dst)) {
      auto old = s.registers.find(dst);
      if (old == s.registers.end() || !std::holds_alternative<Term>(old->second))
        return write(dst, Partial{data});
    }
    auto prior = read(dst);
    if (auto *full = std::get_if<Term>(&prior))
      return write(dst, replaceLow(*full, data));
    if (auto *partial = std::get_if<Partial>(&prior); partial && width(partial->low) > n)
      return write(dst, Partial{replaceLow(partial->low, data)});
    write(dst, Partial{data});
  };
  auto memory = [&](size_t j) {
    auto scale = i.imm(j + 1);
    require(i.reg(j + 4) == "-" && i.reg(j) != "-" && i.reg(j) != "RIP" &&
                (scale == 1 || scale == 2 || scale == 4 || scale == 8),
            "unsupported machine addressing");
    auto base = read(reg(j));
    if (i.reg(j + 2) == "-")
      return offset(base, i.imm(j + 3));
    auto index = read(reg(j + 2));
    if (scale == 1 && std::holds_alternative<Address>(index))
      std::swap(base, index);
    return offset(indexed(base, number(index) * immediate(scale)), i.imm(j + 3));
  };
  auto fetch = [&](size_t j, unsigned n) -> Word {
    if (i.literal)
      return load({Region::Literal, i.literal->offset, {}, i.literal->bytes}, n);
    if (i.reg(j) != "RIP")
      return load(memory(j), n);
    require(!i.imm(j + 3) && i.reg(j + 2) == "-" && i.reg(j + 4) == "-" &&
                i.imm(j + 1) == 1 && n <= 64 && n / 8 <= i.constant.size(),
            "invalid read-only literal");
    uint64_t value = 0;
    for (unsigned b = 0; b < n / 8; ++b)
      value |= uint64_t(static_cast<unsigned char>(i.constant[b])) << (b * 8);
    return z.bv_val(value, n);
  };
  if (!i.constant.empty())
    require((op == "MOVSSrm" || op == "MOVSDrm" || op == "ADDSSrm_Int" ||
             op == "ADDSDrm_Int" || op == "SUBSSrm_Int" || op == "SUBSDrm_Int" ||
             op == "MULSSrm_Int" || op == "MULSDrm_Int" || op == "DIVSSrm_Int" ||
             op == "DIVSDrm_Int" || op == "CMPSSrmi_Int" || op == "CMPSDrmi_Int") &&
                i.reg(op.starts_with("MOV") ? 1 : 2) == "RIP",
            "unsupported x86 literal reference");
  if (op == "CALL64pcrel32")
    return enter(i.target);
  if (op == "RET64")
    return leave();
  if (op == "JMP_1" || op == "JMP_4")
    return jump(i.next + i.imm(0));
  if (op == "JCC_1" || op == "JCC_4")
    return branch(condition(s.flags, i.imm(1)), i.next + i.imm(0));
  if (op == "NOOP" || op == "NOOPL" || op == "NOOPW" || op == "NOOPQ")
    return;
  if (op == "PUSH64r" || op == "PUSH64i8" || op == "PUSH64i32") {
    auto value = op == "PUSH64r" ? read(reg(0)) : Word(immediate(i.imm(0)));
    write("SP", offset(read("SP"), -8));
    return store(pointer(read("SP")), 64, value);
  }
  if (op == "POP64r") {
    require(reg(0) != "SP", "pop into stack pointer");
    write(reg(0), load(pointer(read("SP")), 64));
    return write("SP", offset(read("SP"), 8));
  }
  if (op == "SETCCr")
    return put(reg(0),
               choose(condition(s.flags, i.imm(1)), immediate(1, 8), immediate(0, 8)));
  if (op == "CBW" || op == "CWDE" || op == "CDQE") {
    unsigned n = op == "CBW" ? 16 : op == "CWDE" ? 32 : 64;
    return put("RAX", widen(bits("RAX", n / 2), n, true));
  }
  if (op == "LEA64r" && i.literal)
    return write(reg(0), Address{Region::Literal, i.literal->offset, {}, i.literal->bytes});
  if (op == "LEA64r" || op == "LEA64_32r") {
    auto scale = i.imm(2), disp = i.imm(4);
    require(i.reg(5) == "-" && i.reg(1) != "RIP" &&
                (scale == 1 || scale == 2 || scale == 4 || scale == 8),
            "unsupported effective address");
    auto base = i.reg(1) == "-" ? Word(immediate(0)) : read(reg(1));
    if (std::holds_alternative<Address>(base)) {
      require(op == "LEA64r", "narrowed address");
      if (i.reg(3) != "-")
        base = indexed(base, word(3, 64) * immediate(scale));
      return write(reg(0), offset(base, disp));
    }
    auto index = i.reg(3) == "-" ? immediate(0) : word(3, 64);
    auto value = number(base) + index * immediate(scale) + immediate(disp);
    return put(reg(0), narrow(value, op == "LEA64r" ? 64 : 32));
  }
  if (op == "CQO" || op == "CDQ" || op == "CWD") {
    unsigned n = op == "CQO" ? 64 : op == "CDQ" ? 32 : 16;
    return put("RDX", z3::ashr(bits("RAX", n), n - 1));
  }
  if (op == "MOVDI2PDIrr" || op == "MOVPDI2DIrr")
    return put(reg(0), word(1, 32));
  if (op == "MOV64toPQIrr" || op == "MOVPQIto64rr")
    return put(reg(0), word(1, 64));
  if (op == "MOVDQArr" || op == "MOVAPSrr" || op == "MOVAPDrr")
    return put(reg(0), word(1, 128));
  if (op == "ANDPSrr" || op == "ANDPDrr" || op == "PANDrr")
    return put(reg(0), word(1, 128) & word(2, 128));
  if (op == "XORPSrr" || op == "XORPDrr" || op == "PXORrr")
    return put(reg(0), word(1, 128) ^ word(2, 128));
  if (op == "MOVAPSrm" || op == "MOVUPSrm" || op == "MOVAPSmr" || op == "MOVUPSmr") {
    bool reading = op.ends_with("rm");
    auto addr = memory(reading ? 1 : 0);
    if (op.starts_with("MOVA"))
      require(addr.region == Region::Stack && addr.offset % 16 == 0,
              "unproven SSE alignment");
    if (reading)
      return put(reg(0), number(load(addr, 128)));
    return store(addr, 128, word(5, 128));
  }
  if (op == "MOVSSrm" || op == "MOVSDrm")
    return put(reg(0), number(fetch(1, op == "MOVSSrm" ? 32 : 64)));
  if (op == "MOVSSmr" || op == "MOVSDmr") {
    auto n = op == "MOVSSmr" ? 32 : 64;
    return store(memory(0), n, word(5, n));
  }
  if (op == "CMPSSrmi_Int" || op == "CMPSDrmi_Int" || op == "CMPSSrri_Int" ||
      op == "CMPSDrri_Int") {
    auto n = op.starts_with("CMPSS") ? 32u : 64u;
    bool mem = op.ends_with("rmi_Int");
    auto test = i.imm(mem ? 7 : 3);
    auto x = floating(word(1, n)), y = floating(mem ? number(fetch(2, n)) : word(2, n));
    require(test == 1 || test == 2, "unsupported SSE comparison");
    auto value = choose(test == 1 ? x < y : x <= y, immediate(-1, n), immediate(0, n));
    return put(reg(0), replaceLow(word(1, 128), value));
  }
  if (op == "CVTSD2SSrr_Int" || op == "CVTSS2SDrr_Int") {
    bool single = op == "CVTSD2SSrr_Int";
    auto value = floating(word(2, single ? 64 : 32));
    auto converted = z3::fpa_to_fpa(value, single ? z.fpa_sort(8, 24) : z.fpa_sort(11, 53));
    return put(reg(0), replaceLow(word(1, 128), raw(converted)));
  }
  if (op == "CVTSI642SSrr_Int" || op == "CVTSI642SDrr_Int" || op == "CVTSI2SSrr_Int" ||
      op == "CVTSI2SDrr_Int") {
    auto input = word(2, op.starts_with("CVTSI64") ? 64 : 32);
    auto sort = op.ends_with("SSrr_Int") ? z.fpa_sort(8, 24) : z.fpa_sort(11, 53);
    return put(reg(0), replaceLow(word(1, 128), raw(z3::sbv_to_fpa(input, sort))));
  }
  if (op == "CVTTSD2SI64rr_Int" || op == "CVTTSS2SI64rr_Int" || op == "CVTTSD2SIrr_Int" ||
      op == "CVTTSS2SIrr_Int") {
    auto value = floating(word(1, op.starts_with("CVTTSS") ? 32 : 64));
    return put(reg(0), truncateFloat(value, op.ends_with("64rr_Int") ? 64 : 32, true));
  }
  if (op == "UCOMISDrr" || op == "UCOMISSrr") {
    unsigned n = op == "UCOMISSrr" ? 32 : 64;
    auto x = floating(word(0, n)), y = floating(word(1, n));
    auto unordered = x.mk_is_nan() || y.mk_is_nan();
    s.flags = {z.bool_val(false), unordered || z3::fp_eq(x, y), unordered || x < y,
               z.bool_val(false), unordered};
    return;
  }
  if (op.ends_with("SSrr_Int") || op.ends_with("SDrr_Int") || op.ends_with("SSrm_Int") ||
      op.ends_with("SDrm_Int")) {
    auto method = op.substr(0, op.size() - 8);
    require(method == "ADD" || method == "SUB" || method == "MUL" || method == "DIV",
            "unsupported SSE operation");
    unsigned n = op.find("SS") != std::string::npos ? 32 : 64;
    auto x = floating(word(1, n));
    auto y = floating(op.ends_with("rm_Int") ? number(fetch(2, n)) : word(2, n));
    auto out = raw(method == "ADD"   ? x + y
                   : method == "SUB" ? x - y
                   : method == "MUL" ? x * y
                                     : x / y);
    return put(reg(0), replaceLow(word(1, 128), out));
  }

  auto position = op.find_first_of("0123456789");
  if (position == std::string::npos)
    unsupported("x86 " + op);
  std::string_view stem(op.data(), position), mode = std::string_view(op).substr(position);
  auto n = parseWidth(mode);
  if (stem == "MOV") {
    if (mode == "mr")
      return store(memory(0), n, read(reg(5)));
    if (mode == "mi" || mode == "mi32" || mode == "mi16" || mode == "mi8")
      return store(memory(0), n, immediate(i.imm(5), n));
    if (mode == "ri" || mode == "ri32")
      return put(reg(0), immediate(i.imm(1), n));
    if (mode == "rr" || mode == "rm") {
      auto value = mode == "rr" ? read(reg(1)) : fetch(1, n);
      if (n == 64)
        return write(reg(0), value);
      if (n <= 16)
        return put(reg(0), lowBits(value, n));
      auto data = number(value);
      // Unsigned quotient and remainder are bounded by the numerator
      // for a nonzero divisor. Preserve that wide term through a MOV32
      // on the narrow fast path. For zero, keep the exact SMT results
      // (all ones for division, the numerator for remainder), even though
      // reaching the hardware divide by zero is independently unsafe.
      if (n == 32 && width(data) == 64 && data.is_app() &&
          (data.decl().decl_kind() == Z3_OP_BUREM ||
           data.decl().decl_kind() == Z3_OP_BUDIV) &&
          (data.arg(0).extract(63, 32) == 0).simplify().is_true()) {
        if (data.decl().decl_kind() == Z3_OP_BUDIV)
          data = choose(data.arg(1) == 0, immediate(UINT32_MAX), data);
        return put(reg(0), data);
      }
      return put(reg(0), narrow(data, n));
    }
  }
  if (stem == "MOVZX" || stem == "MOVSX") {
    require(mode.starts_with("rr") || mode.starts_with("rm"), "unexpected move extension");
    bool memory = mode.starts_with("rm");
    mode.remove_prefix(2);
    auto src = parseWidth(mode);
    require(mode.empty() && src < n, "invalid move extension");
    return put(reg(0),
               widen(memory ? number(fetch(1, src)) : word(1, src), n, stem == "MOVSX"));
  }
  if (stem == "CMOV" && mode == "rm")
    return put(reg(0), choose(condition(s.flags, i.imm(7)), number(fetch(2, n)), word(1, n)));
  if (stem == "CMOV" && mode == "rr")
    return put(reg(0), choose(condition(s.flags, i.imm(3)), word(2, n), word(1, n)));
  if (stem == "NOT" && mode == "r")
    return put(reg(0), ~word(1, n));
  if (stem == "NEG" && mode == "r")
    return put(reg(0), arithmetic(immediate(0, n), word(1, n), true));
  if ((stem == "DEC" || stem == "INC") && mode == "r") {
    auto carry = s.flags.carry;
    auto result = arithmetic(word(1, n), immediate(1, n), stem == "DEC");
    s.flags.carry = carry;
    return put(reg(0), result);
  }
  if ((stem == "MUL" || stem == "IMUL") && mode == "r") {
    bool sign = stem == "IMUL";
    auto product = widen(bits("RAX", n), n * 2, sign) * widen(word(0, n), n * 2, sign);
    auto low = narrow(product, n);
    s.flags = {};
    s.flags.carry = s.flags.overflow = product != widen(low, n * 2, sign);
    if (n == 8)
      return put("RAX", product);
    put("RAX", low);
    return put("RDX", product.extract(n * 2 - 1, n));
  }
  if ((stem == "DIV" || stem == "IDIV") && mode == "r") {
    auto x = bits("RAX", n), y = word(0, n);
    auto high = n == 8 ? bits("RAX").extract(15, 8) : bits("RDX", n);
    bool sign = stem == "IDIV";
    // Only the canonical sign/zero-extended numerator can be replaced
    // by a single-width divide. Forward every other case as unresolved.
    unsafe(high != (sign ? z3::ashr(x, n - 1) : immediate(0, n)) || y == 0);
    if (sign)
      unsafe(x == z.bv_val(uint64_t(1) << (n - 1), n) && y == immediate(-1, n));
    // With high == 0 and y != 0 the quotient and remainder are at
    // most x. DIV32 therefore equals this full zero-extended operation,
    // including the upper halves of RAX and RDX. Keep the wide terms
    // available for congruence with an alternate IDIV64 path.
    if (!sign && n == 32) {
      x = widen(x, 64);
      y = widen(y, 64);
    }
    auto quotient = sign ? x / y : z3::udiv(x, y);
    auto remainder = sign ? z3::srem(x, y) : z3::urem(x, y);
    if (n == 8)
      put("RAX", z3::concat(remainder, quotient));
    else {
      put("RAX", quotient);
      put("RDX", remainder);
    }
    s.flags = {};
    return;
  }
  if ((stem == "SHL" || stem == "SHR" || stem == "SAR") &&
      (mode == "ri" || mode == "rCL" || mode == "r1")) {
    auto x = word(1, n);
    auto count =
        mode == "rCL" ? widen(bits("RCX", 8), n) : immediate(mode == "r1" ? 1 : i.imm(2), n);
    auto masked = count & immediate(n == 64 ? 63 : 31, n);
    auto result = stem == "SHL"   ? z3::shl(x, masked)
                  : stem == "SHR" ? z3::lshr(x, masked)
                                  : z3::ashr(x, masked);
    uint64_t amount = 0;
    if (!masked.simplify().is_numeral_u64(amount))
      s.flags = {};
    else if (amount) {
      logic(result);
      s.flags.carry.reset();
      s.flags.overflow.reset();
      if (amount < n)
        s.flags.carry = bit(x, stem == "SHL" ? n - amount : amount - 1);
      if (amount == 1)
        s.flags.overflow = stem == "SHL"   ? bit(result, n - 1) != flag(s.flags.carry)
                           : stem == "SHR" ? bit(x, n - 1)
                                           : z.bool_val(false);
    }
    return put(reg(0), result);
  }
  if (stem == "ADD" || stem == "SUB" || stem == "CMP" || stem == "TEST" || stem == "XOR" ||
      stem == "AND" || stem == "OR" || stem == "IMUL") {
    bool compare = stem == "CMP" || stem == "TEST", accumulator = mode.starts_with("i");
    bool imm = mode == "ri8" || mode == "ri32" || mode == "ri" || mode == "i8" ||
               mode == "i16" || mode == "i32" ||
               (stem == "IMUL" && (mode == "rri" || mode == "rri8" || mode == "rri32"));
    if (stem == "TEST" &&
        (mode == "mi8" || mode == "mi32" || mode == "mi" || mode == "mi16")) {
      logic(number(fetch(0, n)) & immediate(i.imm(5), n));
      return;
    }
    if (mode == "mr" && compare) {
      auto x = number(fetch(0, n)), y = word(5, n);
      if (stem == "CMP")
        arithmetic(x, y, true);
      else
        logic(x & y);
      return;
    }
    if (stem == "CMP" && (mode == "mi8" || mode == "mi32" || mode == "mi")) {
      arithmetic(number(fetch(0, n)), immediate(i.imm(5), n), true);
      return;
    }
    require(mode == "rr" || mode == "rm" || imm, "unsupported binary operand form");
    auto dst = accumulator ? std::string("RAX") : reg(0);
    size_t left = compare ? 0 : 1, right = accumulator ? 0 : left + 1;
    auto source = accumulator ? dst : reg(left);
    auto original = read(source);
    if (n == 64 && stem == "ADD" && mode == "rr") {
      auto index = read(reg(right));
      if (std::holds_alternative<Address>(index))
        std::swap(original, index);
      if (std::holds_alternative<Address>(original)) {
        s.flags = {};
        return write(dst, indexed(original, number(index)));
      }
    }
    if (n == 64 && imm && (stem == "ADD" || stem == "SUB") &&
        std::holds_alternative<Address>(original)) {
      s.flags = {};
      return write(dst, offset(original, stem == "SUB" ? -i.imm(right) : i.imm(right)));
    }
    if (stem == "XOR" && mode == "rr" && source == reg(right)) {
      auto zero = immediate(0, n);
      logic(zero);
      return put(dst, zero);
    }
    auto x = lowBits(original, n);
    auto y = imm            ? immediate(i.imm(right), n)
             : mode == "rm" ? number(fetch(right, n))
                            : word(right, n);
    if (stem == "CMP" || stem == "ADD" || stem == "SUB") {
      auto v = arithmetic(x, y, stem != "ADD");
      if (!compare)
        put(dst, v);
      return;
    }
    if (stem == "IMUL") {
      auto full = widen(x, 2 * n, true) * widen(y, 2 * n, true);
      auto low = narrow(full, n);
      s.flags = {};
      s.flags.overflow = s.flags.carry = full != widen(low, 2 * n, true);
      return put(dst, low);
    }
    auto v = stem == "XOR" ? x ^ y : stem == "OR" ? x | y : x & y;
    logic(v);
    if (!compare)
      put(dst, v);
    return;
  }
  unsupported("x86 " + op);
}
} // namespace graphc::detail::machine
