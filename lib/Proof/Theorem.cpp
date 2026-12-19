#include "../Semantics/Detached.h"
#include "Decision.h"

namespace graphc::certificate {
Digest pin(const Value &theorem) {
  auto bytes = encode(theorem);
  if (bytes.size() > MaxTheoremBytes)
    throw Error("unsupported", "portable theorem exceeds 512 KiB");
  return hash("portable-theorem", bytes);
}

Bundle::Bundle(const Value &source) : root(NodeID::parse(source.at("root").string())) {
  require(source.object().size() == 7 && source.at("format").string() == Theorem &&
              source.at("semantics").integer() == SemanticsVersion,
          "wrong theorem format or semantics");
  auto &bodies = source.at("functions").object();
  auto &claims = source.at("contracts").object();
  if (claims.size() > MaxClaims || bodies.size() > MaxClaims)
    throw Error("unsupported", "portable proof closure exceeds 32 claims or functions");
  std::set<NodeID> declared, used;
  auto declare = [&](const std::string &key) {
    auto id = NodeID::parse(key);
    require(id.str() == key && declared.insert(id).second,
            "duplicate or noncanonical binding");
    return id;
  };

  std::map<NodeID, Type> layouts;
  detail::Bindings bindings;
  for (auto &[key, value] : source.at("layouts").object())
    layouts.emplace(declare(key), Type::parse(value));
  for (auto &[key, value] : source.at("constants").object())
    bindings.constants.emplace(declare(key), Constant::parse(value));
  Type::Resolver resolve = [&](NodeID ref) {
    auto it = layouts.find(ref);
    require(it != layouts.end(), "missing closed type");
    used.insert(ref);
    return it->second;
  };
  for (auto &[key, fn] : bodies) {
    if (fn.object().size() != 3)
      throw Error("unsupported",
                  "expected interface, body and effects for a portable function");
    bindings.signatures.emplace(declare(key), Signature::fromPayload(fn, resolve));
  }

  auto inspect = [&](auto &self, const Expr &expr) -> void {
    if (expr.op == Op::Constant)
      used.insert(expr.target);
    for (auto &child : expr.inputs)
      self(self, child);
  };
  size_t remaining = 4 * 1024 * 1024;
  for (auto &[key, fn] : bodies) {
    auto id = NodeID::parse(key);
    auto checked = detail::detached(id, fn.at("body"), bindings, resolve);
    inspect(inspect, checked.body);
    auto size = checked.serialize().size();
    if (size > remaining)
      throw Error("unsupported", "typed proof closure exceeds 4 MiB");
    remaining -= size;
    functions.emplace(id, std::move(checked));
  }
  for (auto &[key, payload] : claims) {
    auto id = declare(key);
    if (payload.object().size() != 2)
      throw Error("unsupported", "only plain executable contracts can be certified");
    auto subject = NodeID::parse(payload.at("subject").string());
    auto &sig = bindings.signature(subject);
    auto &spec = payload.at("contract");
    require(spec.object().size() == 3, "invalid contract shape");
    Claim claim{subject,
                checkPredicate(spec.at("requires"), sig, false, "contract.requires"),
                checkPostcondition(spec.at("ensures"), sig),
                {}};
    std::optional<NodeID> previous;
    for (auto &ref : spec.at("assumptions").array()) {
      auto child = NodeID::parse(ref.string());
      require((!previous || *previous < child) && claims.contains(child.str()),
              "missing, duplicate or unordered assumption");
      previous = child;
      auto target = NodeID::parse(claims.at(child.str()).at("subject").string());
      require(functions.at(subject).callees.contains(target),
              "assumption outside direct callees");
      claim.assumptions[target].push_back(child);
    }
    auto &fn = functions.at(subject);
    bool recursive = fn.callees.contains(subject);
    if (recursive)
      require(!claim.assumptions.contains(subject) &&
                  std::ranges::any_of(fn.sig.parameters, &Type::recursive),
              "expected structural recursion without a cyclic assumption");
    require(claim.assumptions.size() + size_t(recursive) == fn.callees.size(),
            "a portable claim needs contracts for every nonrecursive direct callee");
    contracts.emplace(id, std::move(claim));
  }

  // Every referenced claim will be checked separately. Reject cycles even
  // if multiple contract IDs describe the same implementation.
  std::set<NodeID> active;
  std::map<NodeID, size_t> depth;
  auto visit = [&](auto &self, NodeID id) -> size_t {
    if (auto it = depth.find(id); it != depth.end())
      return it->second;
    require(contracts.contains(id), "missing root contract");
    auto &claim = contracts.at(id);
    require(active.insert(claim.subject).second, "cyclic proof closure");
    used.insert(id);
    used.insert(claim.subject);
    size_t height = 1;
    for (auto &[callee, assumptions] : claim.assumptions)
      for (auto child : assumptions)
        height = std::max(height, 1 + self(self, child));
    active.erase(claim.subject);
    if (height > MaxNesting)
      throw Error("unsupported", "portable call depth exceeds 16");
    depth[id] = height;
    return height;
  };
  visit(visit, root);
  require(used == declared, "unreachable or missing bindings");
}
} // namespace graphc::certificate
