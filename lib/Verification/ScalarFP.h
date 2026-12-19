#pragma once
#include "Symbolic.h"
#include <bit>
#include <cmath>

namespace graphc::detail::symbolic {
struct IntegerConversion {
  Term word, invalid;
};

// The fixed-width hardware conversions round toward zero. The exceptional
// result is either a saturated value or x86's integer indefinite. A
// trapping instruction must additionally exclude the invalid condition.
inline IntegerConversion truncateInteger(const Term &value, unsigned bits, bool sign,
                                         bool saturate) {
  auto &z = value.ctx();
  auto rtz = z3::to_expr(z, Z3_mk_fpa_rtz(z));
  auto rounded = z3::to_expr(z, Z3_mk_fpa_round_to_integral(z, rtz, value));
  auto lower = uint64_t(sign) << (bits - 1);
  auto limit = std::ldexp(1.0, bits - unsigned(sign));
  auto bound = [&](double x) {
    auto raw = value.get_sort().fpa_sbits() == 24
                   ? z.bv_val(std::bit_cast<uint32_t>(float(x)), 32)
                   : z.bv_val(std::bit_cast<uint64_t>(x), 64);
    return raw.mk_from_ieee_bv(value.get_sort());
  };
  auto integer = z3::to_expr(z, sign ? Z3_mk_fpa_to_sbv(z, rtz, rounded, bits)
                                     : Z3_mk_fpa_to_ubv(z, rtz, rounded, bits));
  auto min = z.bv_val(lower, bits);
  auto max = saturate ? z.bv_val(lower - 1, bits) : min;
  auto below = rounded < bound(sign ? -limit : 0), above = rounded >= bound(limit);
  auto nan = value.mk_is_nan();
  return {z3::ite(nan, saturate ? z.bv_val(0, bits) : min,
                  z3::ite(below, min, z3::ite(above, max, integer))),
          nan || below || above};
}

inline Term floatBits(const Term &value, const Term &path, Term &nanPath,
                      const std::string &name) {
  auto &z = value.ctx();
  // Model every IEEE NaN encoding with an independent symbolic word per
  // instruction execution. SMT's fp.to_ieee_bv alone leaves NaNs unspecified.
  auto sort = value.get_sort();
  unsigned bits = sort.fpa_ebits() + sort.fpa_sbits();
  auto raw = z.bv_const(name.c_str(), bits);
  uint64_t canonical = bits == 32 ? 0x7fc00000ULL : 0x7ff8000000000000ULL;
  auto nan = z3::ite(raw.mk_from_ieee_bv(sort).mk_is_nan(), raw, z.bv_val(canonical, bits));
  nanPath = nanPath || (path && value.mk_is_nan());
  return z3::ite(value.mk_is_nan(), nan, value.mk_to_ieee_bv());
}
} // namespace graphc::detail::symbolic
