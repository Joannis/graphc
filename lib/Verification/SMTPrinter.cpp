#include "SMTPrinter.h"
#include "graphc/Graph/Value.h"
#include <algorithm>

namespace graphc::detail {
namespace {
constexpr size_t MaxScript = 2 * 1024 * 1024;
void append(std::string &text, std::string_view suffix) {
  if (suffix.size() > MaxScript - text.size())
    throw Error("limit", "SMT-LIB script exceeds 2 MiB");
  text += suffix;
}

std::string sortName(const z3::sort &type) {
  if (type.is_bool())
    return "Bool";
  if (type.is_bv())
    return "(_ BitVec " + std::to_string(type.bv_size()) + ")";
  if (type.is_fpa())
    return "(_ FloatingPoint " + std::to_string(type.fpa_ebits()) + " " +
           std::to_string(type.fpa_sbits()) + ")";
  if (type.is_array() && type.array_domain().is_bv() && type.array_range().is_bv())
    return "(Array " + sortName(type.array_domain()) + " " + sortName(type.array_range()) +
           ")";
  throw Error("unsupported", "unhandled SMT sort");
}

// Export exactly the operations used by Translation. Refuse internal Z3
// operators and extension syntax. Parameterized operators carry integer indices.
std::string operation(const z3::func_decl &decl) {
  auto index = [&](unsigned i) {
    auto number = Z3_get_decl_int_parameter(decl.ctx(), decl, i);
    decl.ctx().check_error();
    return std::to_string(number);
  };
  switch (decl.decl_kind()) {
  case Z3_OP_EQ:
  case Z3_OP_IFF:
    return "=";
  case Z3_OP_DISTINCT:
    return "distinct";
  case Z3_OP_ITE:
    return "ite";
  case Z3_OP_AND:
    return "and";
  case Z3_OP_OR:
    return "or";
  case Z3_OP_NOT:
    return "not";
  case Z3_OP_IMPLIES:
    return "=>";
  case Z3_OP_BADD:
    return "bvadd";
  case Z3_OP_BSUB:
    return "bvsub";
  case Z3_OP_BMUL:
    return "bvmul";
  case Z3_OP_BSDIV:
    return "bvsdiv";
  case Z3_OP_BSREM:
    return "bvsrem";
  case Z3_OP_BUDIV:
    return "bvudiv";
  case Z3_OP_BUREM:
    return "bvurem";
  case Z3_OP_ULEQ:
    return "bvule";
  case Z3_OP_ULT:
    return "bvult";
  case Z3_OP_UGEQ:
    return "bvuge";
  case Z3_OP_UGT:
    return "bvugt";
  case Z3_OP_SLEQ:
    return "bvsle";
  case Z3_OP_SLT:
    return "bvslt";
  case Z3_OP_SGEQ:
    return "bvsge";
  case Z3_OP_SGT:
    return "bvsgt";
  case Z3_OP_BAND:
    return "bvand";
  case Z3_OP_BOR:
    return "bvor";
  case Z3_OP_BXOR:
    return "bvxor";
  case Z3_OP_BNOT:
    return "bvnot";
  case Z3_OP_BSHL:
    return "bvshl";
  case Z3_OP_BLSHR:
    return "bvlshr";
  case Z3_OP_BASHR:
    return "bvashr";
  case Z3_OP_CONCAT:
    return "concat";
  case Z3_OP_SELECT:
    return "select";
  case Z3_OP_STORE:
    return "store";
  case Z3_OP_EXTRACT:
    return "(_ extract " + index(0) + " " + index(1) + ")";
  case Z3_OP_ZERO_EXT:
    return "(_ zero_extend " + index(0) + ")";
  case Z3_OP_SIGN_EXT:
    return "(_ sign_extend " + index(0) + ")";
  case Z3_OP_FPA_IS_NAN:
    return "fp.isNaN";
  case Z3_OP_FPA_IS_INF:
    return "fp.isInfinite";
  case Z3_OP_FPA_IS_ZERO:
    return "fp.isZero";
  case Z3_OP_FPA_ADD:
    return "fp.add";
  case Z3_OP_FPA_SUB:
    return "fp.sub";
  case Z3_OP_FPA_MUL:
    return "fp.mul";
  case Z3_OP_FPA_DIV:
    return "fp.div";
  case Z3_OP_FPA_LT:
    return "fp.lt";
  case Z3_OP_FPA_LE:
    return "fp.leq";
  case Z3_OP_FPA_GT:
    return "fp.gt";
  case Z3_OP_FPA_GE:
    return "fp.geq";
  case Z3_OP_FPA_ROUND_TO_INTEGRAL:
    return "fp.roundToIntegral";
  case Z3_OP_FPA_TO_FP:
    return "(_ to_fp " + index(0) + " " + index(1) + ")";
  case Z3_OP_FPA_TO_FP_UNSIGNED:
    return "(_ to_fp_unsigned " + index(0) + " " + index(1) + ")";
  case Z3_OP_FPA_TO_SBV:
    return "(_ fp.to_sbv " + index(0) + ")";
  case Z3_OP_FPA_TO_UBV:
    return "(_ fp.to_ubv " + index(0) + ")";
  default:
    throw Error("unsupported", "unhandled SMT operation");
  }
}

bool variable(std::string_view name) {
  if (name == "input_length" || name == "input" || name == "loop_index" ||
      name == "proof_index" || name == "loop_state" || name == "size_loop" ||
      name == "bytes_loop" || name == "memory_bytes")
    return true;
  if (name.starts_with("arg_"))
    name.remove_prefix(4);
  else if (name.starts_with("view_length_"))
    name.remove_prefix(12);
  else if (name.starts_with("view_data_"))
    name.remove_prefix(10);
  else if (name.starts_with("view_rank_"))
    name.remove_prefix(10);
  else if (name.starts_with("bytes_"))
    name.remove_prefix(6);
  else if (name.starts_with("size_"))
    name.remove_prefix(5);
  else if (name.starts_with("return_"))
    name.remove_prefix(7);
  else
    return false;
  return !name.empty() &&
         std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; });
}

struct Printer {
  std::string text;
  std::string constraints;
  std::map<unsigned, std::string> terms;
  size_t definitions = 0;

  std::string emit(const z3::expr &term) {
    auto decl = term.decl();
    if (term.is_true() || term.is_false())
      return term.is_true() ? "true" : "false";
    if (decl.decl_kind() == Z3_OP_FPA_RM_NEAREST_TIES_TO_EVEN)
      return "RNE";
    if (decl.decl_kind() == Z3_OP_FPA_RM_TOWARD_ZERO)
      return "RTZ";
    if (decl.decl_kind() == Z3_OP_UNINTERPRETED) {
      auto name = decl.name().str();
      // Only fixed ASCII names from symbolic execution enter the script.
      if (term.num_args() || !variable(name))
        throw Error("unsupported", "invalid SMT variable");
      append(text, "(declare-fun " + name + " () " + sortName(term.get_sort()) + ")\n");
      return name;
    }
    std::string number;
    if (term.is_bv() && term.is_numeral(number))
      return "(_ bv" + number + " " + std::to_string(term.get_sort().bv_size()) + ")";
    auto name = "t" + std::to_string(definitions++);
    if (decl.decl_kind() == Z3_OP_FPA_TO_IEEE_BV) {
      // SMT-LIB has no portable fp.to_ieee_bv. A fresh word whose IEEE
      // interpretation equals the result is unique for every finite value,
      // including signed zero. Nonfinite results already fail a guard.
      auto fp = term.arg(0);
      auto type = fp.get_sort();
      append(text, "(declare-fun " + name + " () " + sortName(term.get_sort()) + ")\n");
      append(constraints, " (= ((_ to_fp " + std::to_string(type.fpa_ebits()) + " " +
                              std::to_string(type.fpa_sbits()) + ") " + name + ") " +
                              terms.at(fp.id()) + ")");
      return name;
    }
    append(text, "(define-fun " + name + " () " + sortName(term.get_sort()) + " (" +
                     operation(decl));
    for (unsigned i = 0; i < term.num_args(); ++i) {
      append(text, " ");
      append(text, terms.at(term.arg(i).id()));
    }
    append(text, "))\n");
    return name;
  }
};
} // namespace

std::string script(const z3::expr &formula, const char *logic) {
  Printer p;
  append(p.text, std::string("(set-logic ") + logic + ")\n");
  // Traverse the DAG in operand order without recursive expansion. Solver
  // allocation IDs are used only for memoization, never for output names.
  struct Frame {
    z3::expr term;
    unsigned next = 0;
  };
  std::vector<Frame> stack{{formula}};
  while (!stack.empty()) {
    auto &[term, next] = stack.back();
    if (!term.is_app())
      throw Error("unsupported", "expected quantifier-free SMT expression");
    if (next < term.num_args()) {
      auto child = term.arg(next++);
      if (!p.terms.contains(child.id()))
        stack.push_back({std::move(child)});
    } else {
      p.terms.emplace(term.id(), p.emit(term));
      stack.pop_back();
    }
  }
  auto root = p.terms.at(formula.id());
  if (!p.constraints.empty())
    root = "(and " + root + p.constraints + ")";
  append(p.text, "(assert " + root + ")\n(check-sat)\n");
  return std::move(p.text);
}
} // namespace graphc::detail
