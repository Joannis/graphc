#include "Machine.h"
#include <bit>

namespace graphc::detail::machine {
namespace {
std::string physical(const std::string &name) {
  if (name == "FP")
    return "X29";
  if (name == "LR")
    return "X30";
  if (name == "WZR")
    return "XZR";
  if (name == "WSP")
    return "SP";
  if (name.starts_with('W'))
    return "X" + name.substr(1);
  if (name.starts_with('D') || name.starts_with('Q') ||
      (name.starts_with('S') && name != "SP"))
    return "V" + name.substr(1);
  return name;
}
unsigned precision(const std::string &reg) {
  return reg.starts_with('W') || (reg.starts_with('S') && reg != "SP") ? 32 : 64;
}
Term condition(const Flags &f, int64_t code, z3::context &z) {
  switch (code) {
  case 0:
    return flag(f.zero);
  case 1:
    return !flag(f.zero);
  case 2:
    return flag(f.carry);
  case 3:
    return !flag(f.carry);
  case 4:
    return flag(f.negative);
  case 5:
    return !flag(f.negative);
  case 6:
    return flag(f.overflow);
  case 7:
    return !flag(f.overflow);
  case 8:
    return flag(f.carry) && !flag(f.zero);
  case 9:
    return !flag(f.carry) || flag(f.zero);
  case 10:
    return flag(f.negative) == flag(f.overflow);
  case 11:
    return flag(f.negative) != flag(f.overflow);
  case 12:
    return !flag(f.zero) && (flag(f.negative) == flag(f.overflow));
  case 13:
    return flag(f.zero) || (flag(f.negative) != flag(f.overflow));
  case 14:
  case 15:
    return z.bool_val(true);
  default:
    unsupported("invalid AArch64 condition");
  }
}

uint64_t logicalMask(uint64_t code, unsigned bits) {
  // Decode the repeating, rotated run of ones (N:immr:imms).
  require(code < 8192, "bad logical immediate");
  unsigned shape = ((code >> 6) & 64) | (~code & 63);
  require(shape >= 2, "empty logical immediate");
  unsigned size = std::bit_floor(shape), count = (code & (size - 1)) + 1;
  require(size <= bits && count < size, "reserved logical immediate");
  unsigned rotate = (code >> 6) & (size - 1);
  uint64_t value = 0;
  for (unsigned i = 0; i < bits; ++i)
    if ((i + rotate) % size < count)
      value |= uint64_t(1) << i;
  return value;
}
Term shift(Term x, unsigned mode, const Term &amount) {
  switch (mode) {
  case 0:
    return z3::shl(x, amount);
  case 1:
    return z3::lshr(x, amount);
  case 2:
    return z3::ashr(x, amount);
  case 3:
    return z3::lshr(x, amount) | z3::shl(x, x.ctx().bv_val(width(x), width(x)) - amount);
  default:
    unsupported("unexpected shift");
  }
}
Term shifted(const Term &x, int64_t encoding) {
  require(encoding >= 0 && encoding < 256 && (unsigned(encoding) & 63) < width(x),
          "invalid shifted register");
  return shift(x, encoding >> 6, x.ctx().bv_val(encoding & 63, width(x)));
}
uint64_t fpLiteral(uint64_t imm, unsigned bits) {
  require(imm <= 255, "invalid floating literal");
  unsigned fraction = bits == 32 ? 23 : 52;
  unsigned exponent = bits - fraction - 1;
  uint64_t high =
      (imm & 64) ? (uint64_t(1) << (exponent - 1)) - 4 : uint64_t(1) << (exponent - 1);
  return ((imm >> 7) << (bits - 1)) | ((high | ((imm >> 4) & 3)) << fraction) |
         ((imm & 15) << (fraction - 4));
}

void transfer(CPU &cpu, const Instruction &i) {
  std::string_view op = i.op;
  bool load = op.starts_with("LD"), pair = op.starts_with("LDP") || op.starts_with("STP");
  bool unscaled = op.starts_with("LDUR") || op.starts_with("STUR");
  require(pair || unscaled || op.starts_with("LDR") || op.starts_with("STR"),
          "unsupported memory transfer");
  op.remove_prefix(unscaled ? 4 : 3);
  bool pre = op.ends_with("pre"), post = op.ends_with("post");
  bool indexed = op.ends_with("roX") || op.ends_with("roW");
  auto suffix = pre                ? "pre"
                : post             ? "post"
                : pair || unscaled ? "i"
                : indexed          ? (op.ends_with("roW") ? "roW" : "roX")
                                   : "ui";
  require(op.ends_with(suffix), "unmodeled memory addressing");
  op.remove_suffix(std::string_view(suffix).size());
  auto n = op == "Q"                ? 128
           : op == "X" || op == "D" ? 64
           : op == "W" || op == "S" ? 32
           : op == "BB"             ? 8
           : op == "HH"             ? 16
                                    : 0;
  require(n && (n >= 32 || !pair), "unsupported transfer width");
  int count = pair ? 2 : 1, first = (pre || post) ? 1 : 0, base = first + count;
  auto address = physical(i.reg(base));
  auto ptr = cpu.read(address);
  auto resolve = [&] {
    if (!indexed) {
      auto delta = i.imm(base + 1) * (pair || !(pre || post || unscaled) ? n / 8 : 1);
      return cpu.offset(ptr, delta);
    }
    require(!pair && !unscaled && !pre && !post, "invalid indexed transfer");
    auto index = cpu.bits(physical(i.reg(base + 1)), i.op.ends_with("roX") ? 64 : 32);
    index = widen(index, 64, i.imm(base + 2) != 0);
    if (i.imm(base + 3))
      index = index * cpu.immediate(n / 8);
    return cpu.indexed(ptr, index);
  };
  auto moved = resolve();
  if (pre || post) {
    require(physical(i.reg(0)) == address, "invalid register writeback");
    for (int k = 0; k < count; ++k)
      require(physical(i.reg(first + k)) != address, "unpredictable base overlap");
  }
  if (pair && load)
    require(physical(i.reg(first)) != physical(i.reg(first + 1)), "overlapping pair load");
  if (pre)
    cpu.write(address, moved);
  for (int j = 0; j < count; ++j) {
    auto cell = cpu.offset(post ? ptr : Word(moved), j * (n / 8));
    auto reg = physical(i.reg(j + first));
    if (n == 128) {
      if (load) {
        auto word = number(cpu.load(cell, n));
        cpu.write(reg, narrow(word, 64));
        cpu.write("high_" + reg, word.extract(127, 64));
      } else {
        cpu.store(cell, n, z3::concat(cpu.bits("high_" + reg), cpu.bits(reg)));
      }
    } else if (load) {
      auto word = cpu.load(cell, n);
      if (n < 64)
        word = widen(number(word), 64);
      cpu.write(reg, word);
    } else
      cpu.store(cell, n, cpu.read(reg));
  }
  if (post)
    cpu.write(address, moved);
}
} // namespace

void CPU::arm64(const Instruction &i) {
  auto &op = i.op;
  auto reg = [&](size_t k) { return physical(i.reg(k)); };
  auto word = [&](size_t k) { return bits(reg(k), precision(i.reg(k))); };
  auto put = [&](Term v) { write(reg(0), widen(v, 64)); };
  auto cond = [&](size_t k) { return condition(s.flags, i.imm(k), z); };
  auto destination = [&](size_t k) { return i.pc + i.imm(k) * 4; };

  if (run.darwin)
    for (auto &operand : i.operands)
      require(operand.name != "X18" && operand.name != "W18", "reserved platform register");
  if (auto &ref = i.literal) {
    // An ADRP pair must name exactly the same atom and addend before
    // we can treat it as the address of an immutable object.
    if (op == "ADRP")
      return write(reg(0), Address{Region::Page, ref->offset, {}, ref->bytes});
    auto page = pointer(read(reg(1)));
    require(page.region == Region::Page && page.offset == ref->offset &&
                page.data.data() == ref->bytes.data(),
            "unmatched AArch64 literal page");
    page.region = Region::Literal;
    if (op == "ADDXri")
      return write(reg(0), page);
    require(op == "LDRBBui", "unmodeled page-relative operation");
    return put(number(load(page, 8)));
  }
  if (op == "BL")
    return enter(i.target);
  if (op == "RET") {
    require(reg(0) == "X30", "indirect return");
    return leave();
  }
  if (op == "B")
    return jump(destination(0));
  if (op == "Bcc")
    return branch(cond(0), destination(1));
  if (op == "CBZX" || op == "CBZW" || op == "CBNZX" || op == "CBNZW") {
    auto zero = word(0) == 0;
    return branch(op.starts_with("CBNZ") ? !zero : zero, destination(1));
  }
  if (op == "TBZW" || op == "TBZX" || op == "TBNZW" || op == "TBNZX") {
    auto test = bit(word(0), i.imm(1));
    return branch(op.starts_with("TBNZ") ? test : !test, destination(2));
  }
  if (op.starts_with("LD") || op.starts_with("ST"))
    return transfer(*this, i);
  if (op == "HINT" && !i.imm(0))
    return;

  if (op == "FCMPDrr" || op == "FCMPSrr" || op == "FCMPDri" || op == "FCMPSri") {
    auto x = floating(word(0));
    auto y = floating(op.ends_with("ri") ? immediate(0, width(word(0))) : word(1));
    s.flags = {x < y, z3::fp_eq(x, y), !(x < y), x.mk_is_nan() || y.mk_is_nan(), {}};
    return;
  }
  if (op == "CCMPXi" || op == "CCMNXi" || op == "CCMPWi" || op == "CCMNWi" ||
      op == "CCMPXr" || op == "CCMNXr" || op == "CCMPWr" || op == "CCMNWr") {
    auto test = cond(3), x = word(0);
    auto y = op.ends_with('i') ? immediate(i.imm(1), width(x)) : word(1);
    arithmetic(x, y, op.starts_with("CCMP"));
    auto set = [&](std::optional<Term> &f, unsigned mask) {
      f = choose(test, flag(f), z.bool_val((i.imm(2) & mask) != 0));
    };
    set(s.flags.negative, 8);
    set(s.flags.zero, 4);
    set(s.flags.carry, 2);
    set(s.flags.overflow, 1);
    return;
  }
  if (op == "FMOVXDr" || op == "FMOVDXr" || op == "FMOVWSr" || op == "FMOVSWr" ||
      op == "FMOVDr" || op == "FMOVSr")
    return put(word(1));
  auto n = precision(i.reg(0));
  if (op == "MOVID" && i.imm(1) == 0)
    return put(immediate(0));
  if (op == "MOVIv2i32") {
    auto shift = i.imm(2);
    require(shift >= 0 && shift <= 24 && shift % 8 == 0 && i.imm(1) >= 0 && i.imm(1) <= 255,
            "unsupported vector immediate");
    auto both = immediate(i.imm(1) << shift, 32);
    return put(z3::concat(both, both));
  }
  if (op == "SCVTFUXSri" || op == "SCVTFUXDri" || op == "UCVTFUXSri" || op == "UCVTFUXDri" ||
      op == "SCVTFUWSri" || op == "SCVTFUWDri" || op == "UCVTFUWSri" || op == "UCVTFUWDri") {
    auto sort = n == 32 ? z.fpa_sort(8, 24) : z.fpa_sort(11, 53);
    return put(raw(op.front() == 'S' ? z3::sbv_to_fpa(word(1), sort)
                                     : z3::ubv_to_fpa(word(1), sort)));
  }
  if (op == "FCVTZSUWSr" || op == "FCVTZSUXDr" || op == "FCVTZSUWDr" || op == "FCVTZSUXSr" ||
      op == "FCVTZUUWSr" || op == "FCVTZUUXDr" || op == "FCVTZUUWDr" || op == "FCVTZUUXSr")
    return put(truncateFloat(floating(word(1)), n, op.starts_with("FCVTZS")));
  if (op == "FMOVDi" || op == "FMOVSi")
    return put(z.bv_val(fpLiteral(i.imm(1), n), n));
  if (op == "FADDSrr" || op == "FADDDrr" || op == "FSUBSrr" || op == "FSUBDrr" ||
      op == "FMULSrr" || op == "FMULDrr" || op == "FDIVSrr" || op == "FDIVDrr") {
    auto x = floating(word(1)), y = floating(word(2));
    return put(raw(op.starts_with("FADD")   ? x + y
                   : op.starts_with("FSUB") ? x - y
                   : op.starts_with("FMUL") ? x * y
                                            : x / y));
  }
  if (op == "FCSELDrrr" || op == "FCSELSrrr")
    return put(choose(cond(3), word(1), word(2)));
  if (op == "FCVTDSr" || op == "FCVTSDr")
    return put(raw(
        z3::fpa_to_fpa(floating(word(1)), n == 32 ? z.fpa_sort(8, 24) : z.fpa_sort(11, 53))));
  if (op == "UMULHrr" || op == "SMULHrr") {
    auto product =
        widen(word(1), 128, op.front() == 'S') * widen(word(2), 128, op.front() == 'S');
    return put(product.extract(127, 64));
  }
  if (op == "UMADDLrrr" || op == "SMADDLrrr" || op == "UMSUBLrrr" || op == "SMSUBLrrr") {
    auto product =
        widen(word(1), 64, op.front() == 'S') * widen(word(2), 64, op.front() == 'S');
    return put(op[2] == 'A' ? word(3) + product : word(3) - product);
  }
  std::string_view stem = op;
  auto suffix = stem.find_last_of("XW");
  if (suffix == std::string_view::npos || (stem[suffix] == 'X') != (n == 64))
    unsupported("AArch64 " + op);
  auto mode = stem.substr(suffix + 1);
  stem = stem.substr(0, suffix);

  if (mode == "i" && (stem == "MOVZ" || stem == "MOVK" || stem == "MOVN")) {
    auto src = stem == "MOVK" ? 2 : 1;
    auto amount = i.imm(src + 1);
    require(amount >= 0 && amount < n, "invalid move shift");
    auto data = uint64_t(i.imm(src)) << amount;
    if (stem == "MOVK")
      return put((word(1) & z.bv_val(~(uint64_t(65535) << amount), n)) | z.bv_val(data, n));
    return put(z.bv_val(stem == "MOVZ" ? data : ~data, n));
  }
  if (mode == "ri" && (stem == "UBFM" || stem == "SBFM")) {
    unsigned r = i.imm(2), s = i.imm(3);
    require(r < n && s < n, "invalid bit field");
    unsigned first = r <= s ? r : 0;
    auto v = widen(word(1).extract(s, first), n, stem == "SBFM");
    return put(r <= s ? v : z3::shl(v, n - r));
  }
  if (mode == "r" &&
      (stem == "CSEL" || stem == "CSINC" || stem == "CSINV" || stem == "CSNEG")) {
    auto other = word(2);
    if (stem == "CSINC")
      other = other + 1;
    if (stem == "CSINV")
      other = ~other;
    if (stem == "CSNEG")
      other = -other;
    return put(choose(cond(3), word(1), other));
  }
  if (mode == "rrr" && (stem == "MADD" || stem == "MSUB")) {
    auto factor = word(1), divisor = word(2), base = word(3);
    auto product = factor * divisor;
    // The last division is only a hint. The identity q*y == x - rem(x,y)
    // holds even for Arm's zero divisor and modular signed overflow.
    if (auto &d = s.division;
        d && width(d->quotient) == n && z3::eq(factor.simplify(), d->quotient.simplify())) {
      auto remainder =
          d->sign ? z3::srem(d->numerator, d->divisor) : z3::urem(d->numerator, d->divisor);
      for (unsigned k = n; k >= 8; k /= 2) {
        // A narrow multiply may leave the high divisor bits unmasked.
        // Only rewrite the low k product bits whose operands agree.
        if (!z3::eq(narrow(divisor, k).simplify(), narrow(d->divisor, k).simplify()))
          continue;
        auto exact = d->numerator - remainder;
        if (k == n && stem == "MSUB" && z3::eq(d->numerator.simplify(), base.simplify()))
          return put(remainder);
        product = k == n ? exact : z3::concat(product.extract(n - 1, k), narrow(exact, k));
        break;
      }
    }
    return put(stem == "MADD" ? base + product : base - product);
  }
  if (mode == "r" && (stem == "UDIV" || stem == "SDIV")) {
    auto x = word(1), y = word(2);
    auto quotient = choose(y == 0, immediate(0, n), stem == "UDIV" ? z3::udiv(x, y) : x / y);
    s.division = Division{x, y, quotient, stem == "SDIV"};
    return put(quotient);
  }
  if (mode == "r" && (stem == "LSLV" || stem == "LSRV" || stem == "ASRV" || stem == "RORV"))
    return put(shift(word(1),
                     stem == "LSLV"   ? 0
                     : stem == "LSRV" ? 1
                     : stem == "ASRV" ? 2
                                      : 3,
                     word(2) & immediate(n - 1, n)));
  if ((mode == "ri" || mode == "rs" || mode == "rx" || mode == "rx64") &&
      (stem == "ADD" || stem == "SUB" || stem == "SUBS" || stem == "ADDS")) {
    bool sub = stem.starts_with("SUB"), set = stem.ends_with("S");
    if (mode == "ri") {
      require(i.imm(3) == 0 || i.imm(3) == 12, "invalid arithmetic shift");
      auto amount = i.imm(2) * (int64_t(1) << i.imm(3));
      auto base = read(reg(1));
      if (!set && n == 64 && std::holds_alternative<Address>(base))
        return write(reg(0), offset(base, sub ? -amount : amount));
      return put(arithmetic(word(1), immediate(amount, n), sub, set));
    }
    if (!sub && !set && n == 64 && mode == "rs") {
      auto left = read(reg(1)), right = read(reg(2));
      if (std::holds_alternative<Address>(left))
        return write(reg(0), indexed(left, shifted(number(right), i.imm(3))));
      if (std::holds_alternative<Address>(right) && !i.imm(3))
        return write(reg(0), indexed(right, number(left)));
    }
    if (mode.starts_with("rx")) {
      auto extend = i.imm(3);
      require(extend >= 0 && extend < 64 && (extend & 7) <= 4, "invalid extend");
      auto size = 8u << ((extend >> 3) & 3);
      require(size <= n, "unexpected extension width");
      auto other = widen(narrow(word(2), size), n, (extend & 32) != 0);
      return put(arithmetic(word(1), z3::shl(other, int(extend & 7)), sub, set));
    }
    return put(arithmetic(word(1), shifted(word(2), i.imm(3)), sub, set));
  }
  if ((mode == "ri" || mode == "rs") &&
      (stem == "AND" || stem == "ORR" || stem == "EOR" || stem == "ANDS" || stem == "BIC" ||
       stem == "ORN" || stem == "EON" || stem == "BICS")) {
    if (mode == "rs" && stem == "ORR" && reg(1) == "XZR" && !i.imm(3) && n == 64)
      return write(reg(0), read(reg(2)));
    auto x = word(1);
    auto y =
        mode == "ri" ? z.bv_val(logicalMask(i.imm(2), n), n) : shifted(word(2), i.imm(3));
    if (stem == "BIC" || stem == "BICS" || stem == "ORN" || stem == "EON")
      y = ~y;
    auto result = stem.starts_with("OR") ? x | y : stem.starts_with("EO") ? x ^ y : x & y;
    if (stem.ends_with("S"))
      logic(result);
    return put(result);
  }
  unsupported("AArch64 " + op);
}
} // namespace graphc::detail::machine
