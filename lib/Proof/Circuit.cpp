#include "Decision.h"
#include <bit>
#include <numeric>

namespace graphc::certificate {
namespace {
using Kind = Type::Kind;
using Word = std::vector<Ref>; // Least significant bit first.
struct Term {
  Word bits;
  Ref safe = 1;
  Ref boolean() const { return bits.at(0); }
};
struct Frame {
  std::vector<Word> args;
  Word result;
  const Claim *claim = nullptr;
  std::vector<Word> locals;
};

// Inline products are concatenated. Sums have a compact tag and one
// payload region per case. Validity requires zero padding in inactive cases.
unsigned tagWidth(const Type &type) {
  return std::max<unsigned>(1, std::bit_width(type.labels().size() - 1));
}
void lanes(const Type &type, std::vector<unsigned> &sizes) {
  switch (type.kind()) {
  case Kind::Integer:
    sizes.push_back(type.bits());
    return;
  case Kind::Boolean:
    sizes.push_back(1);
    return;
  case Kind::Enum:
    sizes.push_back(tagWidth(type));
    return;
  case Kind::Result:
    sizes.push_back(1);
    break;
  case Kind::Variant:
    if (type.recursive())
      throw Error("unsupported", "recursive values need a different proof calculus");
    sizes.push_back(tagWidth(type));
    break;
  case Kind::Array:
  case Kind::Record:
    break;
  default:
    throw Error("unsupported",
                "expected inline Boolean or integer data for a portable proof");
  }
  for (size_t i = 0; i < type.length(); ++i)
    lanes(type.part(i), sizes);
}
size_t width(const Type &t) {
  std::vector<unsigned> sizes;
  lanes(t, sizes);
  return std::accumulate(sizes.begin(), sizes.end(), size_t(0));
}
size_t offset(const Type &type, size_t index) {
  size_t sum = type.kind() == Kind::Result    ? 1
               : type.kind() == Kind::Variant ? tagWidth(type)
                                              : 0;
  for (size_t i = 0; i < index; ++i)
    sum += width(type.part(i));
  return sum;
}
Word slice(const Word &value, size_t start, size_t length) {
  require(start <= value.size() && length <= value.size() - start, "invalid proof slice");
  return Word(value.begin() + start, value.begin() + start + length);
}
Word part(const Type &type, const Word &value, size_t index) {
  return slice(value, offset(type, index), width(type.part(index)));
}
void put(const Type &type, Word &value, size_t index, const Word &field) {
  auto start = offset(type, index);
  require(start <= value.size() && field.size() == width(type.part(index)) &&
              field.size() <= value.size() - start,
          "invalid proof placement");
  std::copy(field.begin(), field.end(), value.begin() + start);
}
Word word(uint64_t n, size_t count = 64) {
  require(count <= 64, "invalid scalar width");
  Word out(count);
  for (size_t i = 0; i < count; ++i)
    out[i] = (n >> i) & 1;
  return out;
}
bool indexed(const Expr &expr) {
  return expr.op == Op::ProofIndex || std::ranges::any_of(expr.inputs, indexed);
}
std::vector<unsigned> widths(const Bundle &bundle, NodeID id) {
  auto &claim = bundle.contracts.at(id);
  std::vector<unsigned> sizes;
  for (auto &t : bundle.functions.at(claim.subject).sig.parameters)
    lanes(t, sizes);
  if (indexed(claim.post))
    sizes.push_back(64);
  return sizes;
}

struct Circuit {
  const Bundle &bundle;
  Decisions &d;
  Word index;
  size_t operations = 0, depth = 0, work = 0;
  Ref choose(Ref c, Ref yes, Ref no) {
    if (++work > 4 * 1024 * 1024)
      throw Error("budget", "portable Boolean circuit exceeds the work limit");
    return d.select(c, yes, no);
  }
  Ref neg(Ref a) { return choose(a, 0, 1); }
  Ref all(Ref a, Ref b) { return choose(a, b, 0); }
  Ref any(Ref a, Ref b) { return choose(a, 1, b); }
  Ref different(Ref a, Ref b) { return choose(a, neg(b), b); }
  Word mux(Ref c, const Word &yes, const Word &no) {
    require(yes.size() == no.size(), "mismatched mux widths");
    Word out(yes.size());
    for (size_t i = 0; i < out.size(); ++i)
      out[i] = choose(c, yes[i], no[i]);
    return out;
  }
  Ref equal(const Word &a, const Word &b) {
    require(a.size() == b.size(), "mismatched equality widths");
    Ref result = 1;
    for (size_t i = 0; i < a.size(); ++i)
      result = all(result, neg(different(a[i], b[i])));
    return result;
  }
  Ref less(const Word &a, const Word &b, bool sign = false) {
    require(a.size() == b.size(), "mismatched comparison widths");
    Ref result = 0;
    for (size_t i = 0; i < a.size(); ++i)
      result =
          choose(different(a[i], b[i]), (sign && i + 1 == a.size()) ? a[i] : b[i], result);
    return result;
  }
  Word add(const Word &a, const Word &b, bool subtract = false) {
    require(a.size() == b.size(), "mismatched adder widths");
    Ref carry = subtract;
    Word result(a.size());
    for (size_t i = 0; i < a.size(); ++i) {
      auto rhs = subtract ? neg(b[i]) : b[i];
      auto digit = different(a[i], rhs);
      result[i] = different(digit, carry);
      carry = choose(digit, carry, a[i]);
    }
    return result;
  }
  Word negative(const Word &value) { return add(Word(value.size()), value, true); }

  Word divide(const Word &a, const Word &b, bool sign, bool remainder, Ref &safe) {
    const auto n = a.size();
    safe = all(safe, neg(equal(b, Word(n))));
    if (sign) {
      auto min = equal(a, word(uint64_t(1) << (n - 1), n));
      auto minusOne = equal(b, Word(n, 1));
      safe = all(safe, neg(all(min, minusOne)));
    }
    auto numerator = sign ? mux(a.back(), negative(a), a) : a;
    auto divisor = sign ? mux(b.back(), negative(b), b) : b;
    divisor.push_back(0);
    Word quotient(n), rest(n + 1);
    for (size_t i = n; i--;) {
      std::move_backward(rest.begin(), rest.end() - 1, rest.end());
      rest[0] = numerator[i];
      quotient[i] = neg(less(rest, divisor));
      rest = mux(quotient[i], add(rest, divisor, true), rest);
    }
    rest.pop_back();
    auto result = remainder ? rest : quotient;
    if (sign) {
      auto negativeSign = remainder ? a.back() : different(a.back(), b.back());
      result = mux(negativeSign, negative(result), result);
    }
    return result;
  }

  Word binary(Op op, const Type &type, const Word &a, const Word &b, Ref &safe) {
    require(a.size() == b.size(), "mismatched operands");
    bool sign = type.isSigned();
    switch (op) {
    case Op::Eq:
      return {equal(a, b)};
    case Op::Ne:
      return {neg(equal(a, b))};
    case Op::Lt:
      return {less(a, b, sign)};
    case Op::Le:
      return {neg(less(b, a, sign))};
    case Op::Gt:
      return {less(b, a, sign)};
    case Op::Ge:
      return {neg(less(a, b, sign))};
    case Op::Add:
      return add(a, b);
    case Op::Sub:
      return add(a, b, true);
    case Op::Mul: {
      Word result(a.size());
      for (size_t i = 0; i < a.size(); ++i) {
        if (!b[i])
          continue;
        Word term(a.size());
        for (size_t j = i; j < term.size(); ++j)
          term[j] = all(b[i], a[j - i]);
        result = add(result, term);
      }
      return result;
    }
    case Op::Div:
    case Op::Rem:
      return divide(a, b, sign, op == Op::Rem, safe);
    case Op::BitXor:
    case Op::BitOr:
    case Op::Or:
    case Op::BitAnd:
    case Op::And: {
      Word out(a.size());
      for (size_t i = 0; i < a.size(); ++i) {
        if (op == Op::BitXor)
          out[i] = different(a[i], b[i]);
        else if (op == Op::And || op == Op::BitAnd)
          out[i] = all(a[i], b[i]);
        else
          out[i] = any(a[i], b[i]);
      }
      return out;
    }
    case Op::Shl:
    case Op::AShr:
    case Op::LShr: {
      auto out = a;
      for (size_t shift = 1, bit = 0; shift < a.size(); shift *= 2, ++bit) {
        Word shifted(a.size(), op == Op::AShr ? a.back() : 0);
        for (size_t i = 0; i + shift < a.size(); ++i)
          if (op == Op::Shl)
            shifted[i + shift] = out[i];
          else
            shifted[i] = out[i + shift];
        out = mux(b[bit], shifted, out);
      }
      return out;
    }
    default:
      throw Error("unsupported", "unsupported portable operation: " + std::string(name(op)));
    }
  }
  Ref valid(const Type &type, const Word &bits) {
    auto kind = type.kind();
    if (type.scalar())
      return 1;
    Ref result = 1;
    Word tag;
    if (kind == Kind::Enum || kind == Kind::Variant) {
      auto size = type.labels().size();
      auto width = tagWidth(type);
      tag = slice(bits, 0, width);
      if (size != (size_t(1) << width))
        result = less(tag, word(size, width));
      if (kind == Kind::Enum)
        return result;
    }
    for (size_t i = 0; i < type.length(); ++i) {
      auto payload = part(type, bits, i);
      auto ok = valid(type.part(i), payload);
      if (kind == Kind::Result || kind == Kind::Variant) {
        Ref active = 0;
        if (kind == Kind::Result)
          active = i == 0 ? bits.at(0) : neg(bits.at(0));
        else
          for (size_t which = 0; which < type.labels().size(); ++which)
            for (auto &field : type.caseFields(which))
              if (field.index == i)
                active = equal(tag, word(which, tag.size()));
        ok = choose(active, ok, equal(payload, Word(payload.size())));
      }
      result = all(result, ok);
    }
    return result;
  }

  Term eval(const Expr &expr, Frame &frame) {
    struct Pop {
      size_t &n;
      ~Pop() { --n; }
    } pop{depth};
    if (++depth > 96 || ++operations > 65536)
      throw Error("budget", "expanded proof expression exceeds operation or depth limit");
    auto size = width(expr.type);
    auto child = [&](size_t i) { return eval(expr.inputs.at(i), frame); };
    auto number = size_t(expr.number);
    switch (expr.op) {
    case Op::Boolean:
    case Op::Integer:
      return {word(expr.number, size)};
    case Op::Literal:
    case Op::Constant: {
      std::vector<unsigned> sizes;
      lanes(expr.type, sizes);
      require(sizes.size() == expr.inputs.size(), "inconsistent literal representation");
      Word result;
      for (size_t i = 0; i < sizes.size(); ++i) {
        auto slot = word(expr.inputs[i].number, sizes[i]);
        result.insert(result.end(), slot.begin(), slot.end());
      }
      return {std::move(result)};
    }
    case Op::Argument:
      return {frame.args.at(number)};
    case Op::Result:
      return {frame.result};
    case Op::Local:
      return {frame.locals.at(frame.locals.size() - 1 - number)};
    case Op::ProofIndex:
      return {index};
    case Op::Let: {
      auto binding = child(0);
      frame.locals.push_back(std::move(binding.bits));
      auto body = child(1);
      frame.locals.pop_back();
      body.safe = all(binding.safe, body.safe);
      return body;
    }
    case Op::Fold: {
      if (expr.number > MaxProofIterations)
        throw Error("unsupported", "portable loop bound exceeds 64 iterations");
      auto count = child(0);
      auto state = child(1);
      auto bounded = less(count.bits, word(number + 1));
      state.safe = all(state.safe, all(count.safe, bounded));
      for (size_t i = 0; i < number; ++i) {
        auto active = less(word(i), count.bits);
        frame.locals.push_back(word(i));
        frame.locals.push_back(state.bits);
        auto step = child(2);
        frame.locals.resize(frame.locals.size() - 2);
        state.bits = mux(active, step.bits, state.bits);
        state.safe = all(state.safe, choose(active, step.safe, 1));
      }
      return state;
    }
    case Op::If: {
      auto cond = child(0);
      auto yes = child(1);
      auto no = child(2);
      auto safe = all(cond.safe, choose(cond.boolean(), yes.safe, no.safe));
      return {mux(cond.boolean(), yes.bits, no.bits), safe};
    }
    case Op::Assert: {
      auto cond = child(0);
      auto body = child(1);
      body.safe = all(body.safe, all(cond.safe, cond.boolean()));
      return body;
    }
    case Op::Not: {
      auto term = child(0);
      return {{neg(term.boolean())}, term.safe};
    }
    case Op::Cast: {
      auto input = child(0);
      auto extension = expr.inputs[0].type.isSigned() ? input.bits.back() : 0;
      input.bits.resize(size, extension);
      return input;
    }
    case Op::Call: {
      Frame nested;
      Ref safe = 1;
      for (size_t i = 0; i < expr.inputs.size(); ++i) {
        auto arg = child(i);
        safe = all(safe, arg.safe);
        nested.args.push_back(std::move(arg.bits));
      }
      // A claim checks coverage of its direct calls. Each child claim is
      // itself certified over every input in its domain. Inlining the actual
      // body here avoids granting an unverified summary as an axiom.
      if (frame.claim) {
        Ref covered = 0;
        for (auto id : frame.claim->assumptions.at(expr.target)) {
          auto pre = eval(bundle.contracts.at(id).pre, nested);
          covered = any(covered, all(pre.safe, pre.boolean()));
        }
        safe = all(safe, covered);
      }
      auto actual = eval(bundle.functions.at(expr.target).body, nested);
      actual.safe = all(safe, actual.safe);
      return actual;
    }
    case Op::Record:
    case Op::Array: {
      Term result;
      for (size_t i = 0; i < expr.inputs.size(); ++i) {
        auto item = child(i);
        result.safe = all(result.safe, item.safe);
        result.bits.insert(result.bits.end(), item.bits.begin(), item.bits.end());
      }
      return result;
    }
    case Op::Variant:
    case Op::Ok:
    case Op::Error: {
      auto tag = expr.op == Op::Variant ? word(number, tagWidth(expr.type))
                                        : word(expr.op == Op::Ok, 1);
      tag.resize(size, 0);
      Ref safe = 1;
      for (size_t i = 0; i < expr.inputs.size(); ++i) {
        auto field = child(i);
        safe = all(safe, field.safe);
        auto position = expr.op == Op::Variant ? expr.type.caseFields(number).at(i).index
                                               : size_t(expr.op == Op::Error);
        put(expr.type, tag, position, field.bits);
      }
      return {std::move(tag), safe};
    }
    case Op::CaseIndex:
    case Op::IsCase:
    case Op::CaseField:
    case Op::IsOk:
    case Op::Unwrap:
    case Op::UnwrapError: {
      auto value = child(0);
      auto &type = expr.inputs[0].type;
      auto tag = slice(value.bits, 0, tagWidth(type));
      if (expr.op == Op::CaseIndex || expr.op == Op::IsOk) {
        tag.resize(size, 0);
        return {std::move(tag), value.safe};
      }
      if (expr.op == Op::IsCase)
        return {{equal(tag, word(number, tag.size()))}, value.safe};
      bool variant = expr.op == Op::CaseField;
      auto which = variant ? number / MaxSlots : size_t(expr.op == Op::Unwrap);
      auto validTag = equal(tag, word(which, tag.size()));
      auto field = variant ? type.caseFields(which).at(number % MaxSlots).index : number;
      return {part(type, value.bits, field), all(value.safe, validTag)};
    }
    case Op::Field:
    case Op::With: {
      auto record = child(0);
      auto &type = expr.inputs[0].type;
      if (expr.op == Op::Field)
        return {part(type, record.bits, number), record.safe};
      auto replacement = child(1);
      put(type, record.bits, number, replacement.bits);
      record.safe = all(record.safe, replacement.safe);
      return record;
    }
    case Op::Length:
    case Op::At:
    case Op::Put: {
      auto array = child(0);
      auto &type = expr.inputs[0].type;
      if (expr.op == Op::Length)
        return {word(type.length()), array.safe};
      auto subscript = child(1);
      auto safe = all(array.safe, subscript.safe);
      safe = all(safe, less(subscript.bits, word(type.length())));
      bool store = expr.op == Op::Put;
      Term value;
      if (store) {
        value = child(2);
        safe = all(safe, value.safe);
      }
      Word result(size);
      for (size_t i = 0; i < type.length(); ++i) {
        auto match = equal(subscript.bits, word(i));
        auto old = part(type, array.bits, i);
        if (store)
          put(type, result, i, mux(match, value.bits, old));
        else
          result = mux(match, old, result);
      }
      return {std::move(result), safe};
    }
    default:
      if (expr.inputs.size() != 2)
        throw Error("unsupported",
                    "unsupported portable operation: " + std::string(name(expr.op)));
      auto a = child(0);
      auto b = child(1);
      auto safe = all(a.safe, b.safe);
      auto result = binary(expr.op, expr.inputs[0].type, a.bits, b.bits, safe);
      return {std::move(result), safe};
    }
  }

  Obligation run(NodeID id) {
    auto &claim = bundle.contracts.at(id);
    auto &fn = bundle.functions.at(claim.subject);
    auto sizes = widths(bundle, id);
    std::vector<Word> inputs(sizes.size());
    // Interleave corresponding bits to keep adders and comparisons compact.
    Ref next = 2;
    for (size_t bit = 0; bit < 64; ++bit)
      for (size_t i = 0; i < sizes.size(); ++i)
        if (bit < sizes[i])
          inputs[i].push_back(next++);
    require(next == d.variables + 2, "inconsistent variable count");
    Frame frame;
    Ref canonical = 1;
    size_t cursor = 0;
    for (auto &type : fn.sig.parameters) {
      Word bits;
      for (size_t i = 0; i < type.width(); ++i) {
        auto &slot = inputs.at(cursor++);
        bits.insert(bits.end(), slot.begin(), slot.end());
      }
      canonical = all(canonical, valid(type, bits));
      frame.args.push_back(std::move(bits));
    }
    if (cursor < inputs.size())
      index = inputs.at(cursor);
    auto pre = eval(claim.pre, frame);
    frame.claim = &claim;
    auto body = eval(fn.body, frame);
    frame.claim = nullptr;
    frame.result = std::move(body.bits);
    auto post = eval(claim.post, frame);
    auto domain = all(canonical, all(pre.safe, pre.boolean()));
    auto success = all(body.safe, all(post.safe, post.boolean()));
    auto holds = all(pre.safe, choose(pre.boolean(), success, 1));
    return {domain, all(canonical, neg(holds))};
  }
};
} // namespace
Ref inputBits(const Bundle &bundle, NodeID id) {
  auto sizes = widths(bundle, id);
  auto count = std::accumulate(sizes.begin(), sizes.end(), size_t(0));
  if (count > MaxVariables)
    throw Error("unsupported", "portable proof exceeds 512 input bits");
  return Ref(count);
}
Obligation circuit(const Bundle &bundle, NodeID id, Decisions &d) {
  return Circuit{bundle, d, {}}.run(id);
}
} // namespace graphc::certificate
