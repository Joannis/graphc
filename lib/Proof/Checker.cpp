#include "Decision.h"

namespace graphc::certificate {
namespace {
// The kernel only looks up earlier equations. It cannot invent a missing
// case or search for a proof. Each split uses a strictly smaller variable
// suffix and has to discharge both branches.
struct Reader final : Decisions {
  struct Equation {
    Ref result;
    bool used = false;
  };
  std::map<Triple, Equation> known;

  Ref select(Ref test, Ref yes, Ref no) override {
    Triple key{test, yes, no};
    if (auto result = trivial(key))
      return *result;
    auto it = known.find(key);
    require(it != known.end(), "missing decision identity");
    it->second.used = true;
    return it->second.result;
  }

  Reader(Ref count, const Value &proof, size_t &remaining) : Decisions(count) {
    auto &table = proof.at("nodes").array(), &rules = proof.at("rules").array();
    auto cost = 4 * table.size() + 5 * rules.size();
    require(proof.object().size() == 2 && nodes.size() + table.size() <= MaxNodes &&
                rules.size() <= MaxRules && cost <= remaining,
            "invalid or oversized proof");
    remaining -= cost;
    for (auto &row : table) {
      auto &fields = row.array();
      require(fields.size() == 3, "invalid decision");
      auto var = fields[0].unsignedInteger(), low = fields[1].unsignedInteger(),
           high = fields[2].unsignedInteger();
      require(var < count && low < nodes.size() && high < nodes.size() && low != high &&
                  var < nodes[low][0] && var < nodes[high][0],
              "unordered or unreduced decision");
      Triple key{Ref(var), Ref(low), Ref(high)};
      require(numbers.emplace(key, nodes.size()).second, "duplicate decision");
      nodes.push_back(key);
    }
    std::vector<bool> built(nodes.size());
    for (auto &row : rules) {
      auto &fields = row.array();
      require(fields.size() == 4, "invalid decision identity");
      auto ref = [&](size_t index) {
        auto n = fields[index].unsignedInteger();
        require(n < nodes.size(), "invalid decision reference");
        return Ref(n);
      };
      Triple key{ref(0), ref(1), ref(2)};
      auto result = ref(3);
      require(!trivial(key), "redundant decision identity");
      auto var = variable(key);
      require(var < count, "cannot split a terminal");
      auto side = [&](bool high) {
        auto [c, t, f] = cofactor(key, var, high);
        return select(c, t, f);
      };
      auto low = side(false), high = side(true);
      if (low == high)
        require(result == low, "incorrect equal-branch reduction");
      else {
        require(nodes[result] == Triple{var, low, high}, "incorrect Shannon expansion");
        built[result] = true;
      }
      require(known.emplace(key, Equation{result}).second, "repeated decision identity");
    }
    for (size_t n = count + 2; n < built.size(); ++n)
      require(built[n], "unjustified auxiliary decision");
  }

  void finish(const Obligation &goal) const {
    // By strict variable order and reduction, any non-false decision has
    // a path to true. A vacuous implication does not prove a contract.
    require(goal.domain != 0, "empty contract domain");
    require(goal.violation == 0, "undischarged contract violation");
    for (auto &[key, eq] : known)
      require(eq.used, "unreachable decision identity");
  }
};
} // namespace

Object check(const Value &certificate, Digest expected) {
  require(certificate.object().size() == 3 && certificate.at("format").string() == Format,
          "invalid certificate format");
  auto &source = certificate.at("theorem");
  require(pin(source) == expected, "theorem pin mismatch");
  Bundle bundle(source);
  auto &proofs = certificate.at("proofs").object();
  require(proofs.size() == bundle.contracts.size(), "wrong number of proofs");
  size_t remaining = MaxProofItems, decisions = 0, rules = 0;
  for (auto &[id, claim] : bundle.contracts) {
    auto count = inputBits(bundle, id);
    auto &proof = certificate.at("proofs").at(id.str());
    Reader kernel(count, proof, remaining);
    kernel.finish(circuit(bundle, id, kernel));
    decisions += kernel.nodes.size() - 2;
    rules += kernel.known.size();
  }
  auto &payload = source.at("contracts").at(bundle.root.str());
  return {{"format", Format},
          {"status", "proven"},
          {"theorem", expected.hex()},
          {"contract", bundle.root.str()},
          {"statement", hash("statement", encode(payload)).hex()},
          {"subject", payload.at("subject")},
          {"claims", bundle.contracts.size()},
          {"decisions", decisions},
          {"rules", rules},
          {"digest", hash("portable-certificate", encode(certificate)).hex()}};
}
} // namespace graphc::certificate
