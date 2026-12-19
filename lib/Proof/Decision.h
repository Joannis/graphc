#pragma once
#include "graphc/Semantics/Function.h"
#include "graphc/Verification/Certificate.h"
#include <algorithm>
#include <array>
#include <set>

namespace graphc::certificate {
inline constexpr size_t MaxVariables = 512, MaxNodes = 65536, MaxRules = 100000;
inline constexpr size_t MaxProofItems = 750000, MaxTheoremBytes = 512 * 1024;
inline constexpr size_t MaxClaims = 32, MaxNesting = 16;
struct Claim {
  NodeID subject;
  Expr pre, post;
  std::map<NodeID, std::vector<NodeID>> assumptions;
};
struct Bundle {
  NodeID root;
  std::map<NodeID, Function> functions;
  std::map<NodeID, Claim> contracts;
  explicit Bundle(const Value &);
};

inline void require(bool test, std::string message) {
  if (!test)
    throw Error("certificate", std::move(message));
}

// References 0 and 1 are false and true. Each other node represents an
// ordered Shannon decision. The first V decisions are the input variables.
using Ref = uint32_t;
using Triple = std::array<Ref, 3>;
struct Decisions {
  Ref variables;
  std::vector<Triple> nodes;
  std::map<Triple, Ref> numbers;
  explicit Decisions(Ref count) : variables(count), nodes(2, Triple{count, 0, 0}) {
    require(count <= MaxVariables, "too many Boolean variables");
    for (Ref i = 0; i < count; ++i) {
      numbers.emplace(Triple{i, 0, 1}, nodes.size());
      nodes.push_back({i, 0, 1});
    }
  }
  virtual ~Decisions() = default;
  virtual Ref select(Ref test, Ref yes, Ref no) = 0;
  static std::optional<Ref> trivial(const Triple &key) {
    auto [c, t, f] = key;
    if (c < 2)
      return c ? t : f;
    if (t == f)
      return t;
    if (t == 1 && f == 0)
      return c;
    return {};
  }
  Ref variable(const Triple &key) const {
    return std::min({nodes.at(key[0])[0], nodes.at(key[1])[0], nodes.at(key[2])[0]});
  }
  Triple cofactor(Triple key, Ref var, bool high) const {
    for (auto &ref : key)
      if (auto &node = nodes.at(ref); node[0] == var)
        ref = node[1 + high];
    return key;
  }
};

struct Obligation {
  Ref domain, violation;
};
Ref inputBits(const Bundle &, NodeID contract);
Obligation circuit(const Bundle &, NodeID contract, Decisions &);
} // namespace graphc::certificate
