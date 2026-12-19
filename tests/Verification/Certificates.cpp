#include "../../lib/Proof/Decision.h"
#include "graphc/Semantics/Function.h"
#include "graphc/Verification/Certificate.h"
#include <bit>
#include <gtest/gtest.h>

using namespace graphc;
namespace {
const auto subject = NodeID::named("certificate subject").str();
const auto claim = NodeID::named("certificate claim").str();

// With no inputs a derivation needs only the Boolean terminals. Test the
// checker directly, with no producer and no preceding solver invocation.
Object theorem(Value type, Value body, Value post, Value pre = true) {
  Object fn{{"interface", Object{{"params", Array{}}, {"result", type}}},
            {"effects", Array{}},
            {"body", body}};
  Object spec{{"requires", pre}, {"ensures", post}, {"assumptions", Array{}}};
  Object statement{{"subject", subject}, {"contract", spec}};
  return {{"format", certificate::Theorem},
          {"semantics", SemanticsVersion},
          {"root", claim},
          {"contracts", Object{{claim, statement}}},
          {"functions", Object{{subject, fn}}},
          {"layouts", Object{}},
          {"constants", Object{}}};
}
void check(const Object &source) {
  Object proof{{"nodes", Array{}}, {"rules", Array{}}};
  Value doc = Object{{"format", certificate::Format},
                     {"theorem", source},
                     {"proofs", Object{{claim, proof}}}};
  auto result = certificate::check(doc, certificate::pin(source));
  EXPECT_EQ(result.at("status").string(), "proven");
}

TEST(Certificates, ChecksContractDefinednessAndRejectsVacuityWithoutAnOracle) {
  auto bad = Array{"eq", Array{"div", 1, 0}, 0};
  auto trap = Array{"assert", false, true};
  EXPECT_THROW(check(theorem("bool", true, true, false)), Error);
  EXPECT_THROW(check(theorem("bool", true, true, bad)), Error);
  EXPECT_THROW(check(theorem("bool", true, bad)), Error);
  EXPECT_THROW(check(theorem("bool", true, false)), Error);
  EXPECT_THROW(check(theorem("bool", trap, true)), Error);
  EXPECT_THROW(check(theorem("bool", Array{"and", false, trap}, true)), Error);
  EXPECT_THROW(check(theorem("bool", Array{"or", true, trap}, true)), Error);
  EXPECT_THROW(check(theorem("bool", Array{"let", trap, true}, true)), Error);
  EXPECT_THROW(check(theorem("bool", Array{"call", subject}, true)), Error);
  EXPECT_THROW(check(theorem("bool", Array{"const", subject}, true)), Error);
  EXPECT_THROW(check(theorem("bool", Array{"arg", 0}, true)), Error);
  EXPECT_NO_THROW(check(theorem("bool", Array{"if", false, trap, true}, Array{"result"})));
  EXPECT_NO_THROW(check(theorem("bool", true, Array{"if", true, true, bad})));
  EXPECT_THROW(check(theorem("i64", Array{"fold", 2, -1, 0, 1}, true)), Error);
  EXPECT_THROW(check(theorem("i64", Array{"at", Array{"array", 1, 2}, 2}, true)), Error);
  EXPECT_THROW(check(theorem("i64", Array{"unwrap", Array{"error", "i64", 0}}, true)), Error);
  EXPECT_THROW(check(theorem("i64", Array{"div", INT64_MIN, -1}, true)), Error);
  EXPECT_THROW(check(theorem("i64", Array{"rem", INT64_MIN, -1}, true)), Error);
}

TEST(Certificates, SignedArithmeticAndRightShiftAgreeAtBoundaries) {
  auto narrow = [](int n) {
    return Array{"literal", "i8", std::bit_cast<int8_t>(static_cast<uint8_t>(n))};
  };
  auto eq = [&](int n) { return Array{"eq", Array{"result"}, narrow(n)}; };
  constexpr int values[] = {-128, -127, -63, -9, -8, -7, -2,  -1, 0,
                            1,    2,    7,   8,  9,  63, 126, 127};
  for (auto a : values)
    for (auto b : values) {
      SCOPED_TRACE(std::to_string(a) + ", " + std::to_string(b));
      auto expression = [&](std::string op) { return Array{op, narrow(a), narrow(b)}; };
      check(theorem("i8", expression("add"), eq(a + b)));
      check(theorem("i8", expression("sub"), eq(a - b)));
      check(theorem("i8", expression("mul"), eq(a * b)));
      check(theorem("i8", expression("ashr"), eq(a >> (b & 7))));
      check(theorem("i8", expression("lshr"), eq(static_cast<uint8_t>(a) >> (b & 7))));
      check(theorem("bool", expression("lt"), Array{"eq", Array{"result"}, a < b}));
      if (!b || (a == -128 && b == -1)) {
        EXPECT_THROW(check(theorem("i8", expression("div"), true)), Error);
        EXPECT_THROW(check(theorem("i8", expression("rem"), true)), Error);
      } else {
        check(theorem("i8", expression("div"), eq(a / b)));
        check(theorem("i8", expression("rem"), eq(a % b)));
      }
    }
}

TEST(Certificates, EveryThreeRowTreeBitPatternMatchesTheConcreteDomain) {
  // A Boolean tree of capacity three uses three rows of (tag, span, bit).
  // Evaluate the circuit directly for all 4096 assignments, bypassing both
  // the solver and proof generator. Only two leaves and four pairs are legal.
  struct Concrete : certificate::Decisions {
    unsigned mask = 0;
    Concrete() : Decisions(12) {}
    bool bit(certificate::Ref r) const { return r < 2 ? r : (mask >> (r - 2)) & 1; }
    certificate::Ref select(certificate::Ref test, certificate::Ref yes,
                            certificate::Ref no) override {
      return bit(test) ? yes : no;
    }
  } sample;
  Object shape{{"variant", Object{{"leaf", Object{{"x", "bool"}}},
                                  {"pair", Object{{"left", "self"}, {"right", "self"}}}}},
               {"capacity", 3}};
  auto pair = [&](Value a, Value b) {
    return Array{"variant", shape, "pair", Object{{"left", a}, {"right", b}}};
  };
  auto leaf = [&](bool b) { return Array{"variant", shape, "leaf", Object{{"x", b}}}; };
  Array arg{"arg", 0};
  auto field = [&](std::string key) { return Array{"case_field", arg, "pair", key}; };
  Array swap{"if", Array{"is_case", arg, "pair"}, pair(field("right"), field("left")), arg};
  auto source = theorem(shape, swap, Array{"eq", Array{"result"}, arg});
  auto fn = source.at("functions").at(subject).object();
  fn["interface"] = Object{{"params", Array{shape}}, {"result", shape}};
  source["functions"] = Object{{subject, fn}};
  certificate::Bundle program(source);
  auto id = NodeID::parse(claim);
  ASSERT_EQ(certificate::inputBits(program, id), 12u);
  // Variables 0..8 contain the low bits of each physical lane. The three
  // high span bits follow at 9..11. Enumerate the legal encodings directly.
  for (unsigned m = 0; m < 4096; ++m) {
    sample.mask = m;
    auto answer = certificate::circuit(program, id, sample);
    bool single = m == 2 || m == 6;
    constexpr unsigned pairHeader = 1 | (1 << 1) | (1 << 4) | (1 << 7) | (1 << 9);
    bool two = (m & ~((1u << 5) | (1u << 8))) == pairHeader;
    bool different = bool(m & (1u << 5)) != bool(m & (1u << 8));
    ASSERT_EQ(sample.bit(answer.domain), single || two) << m;
    ASSERT_EQ(sample.bit(answer.violation), two && different) << m;
  }
  auto full = pair(leaf(true), leaf(false));
  EXPECT_NO_THROW(check(theorem(shape, full, true)));
  EXPECT_THROW(check(theorem(shape, pair(full, leaf(false)), true)), Error);
  EXPECT_THROW(check(theorem(shape, pair(full, full), true)), Error);
  auto wrong = Array{"case_field", leaf(false), "pair", "left"};
  EXPECT_THROW(check(theorem(shape, wrong, true)), Error);
}

TEST(Certificates, RejectsUnreachableAndMalformedProofBindings) {
  auto source = theorem("i64", 42, Array{"eq", Array{"result"}, 42});
  check(source);
  auto other = NodeID::named("other").str();
  auto functions = source.at("functions").object();
  functions[other] = functions.at(subject);
  source["functions"] = functions;
  EXPECT_THROW(check(source), Error);
  source = theorem("i64", 42, true);
  source["semantics"] = SemanticsVersion + 1;
  EXPECT_THROW(check(source), Error);
  source = theorem("i64", 42, true);
  source["root"] = other;
  EXPECT_THROW(check(source), Error);
}
} // namespace
