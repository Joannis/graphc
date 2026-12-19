#include "../Proof/Decision.h"
#include "Analysis.h"
#include <algorithm>

namespace graphc::detail {
namespace {
using namespace certificate;

// Only plain executable claims are exported. Read the actual bindings as
// tracked inputs, including layouts and immutable values. A proof for an
// unchanged statement does not silently follow a changed implementation.
std::string theorem(Context &ctx, NodeID root, const Value &) {
  Object claims, functions, layouts, constants;
  std::map<NodeID, Digest> typed;
  size_t remaining = MaxTheoremBytes;
  auto add = [&](Object &table, NodeID id, const Value &value) {
    if (table.contains(id.str()))
      return;
    auto size = encode(value).size();
    if (size > remaining)
      throw Error("unsupported", "portable theorem exceeds 512 KiB");
    remaining -= size;
    table.emplace(id.str(), value);
  };
  auto collect = [&](auto &self, NodeID id) -> void {
    if (claims.contains(id.str()))
      return;
    if (claims.size() >= MaxClaims)
      throw Error("unsupported", "portable proof closure exceeds 32 claims");
    auto claim = ctx.read(id);
    if (claim.kind != NodeKind::Contract)
      throw Error("type", "expected a contract", id.str());
    if (claim.payload.object().size() != 2)
      throw Error("unsupported", "expected a plain contract without proof annotations");
    add(claims, id, claim.payload);
    auto subject = NodeID::parse(claim.payload.at("subject").string());
    std::vector<Dependency> edges{{subject, DependencyKind::Implementation}};
    if (!functions.contains(subject.str())) {
      auto fn = ctx.read(subject);
      if (fn.kind != NodeKind::Function)
        throw Error("type", "expected an executable subject", subject.str());
      auto body = ctx.query("type_check", subject);
      typed.emplace(subject, hash("blob", body));
      add(functions, subject, fn.payload);
      for (auto dep : fn.dependencies) {
        if (dep.kind == DependencyKind::Layout)
          add(layouts, dep.target, decode(ctx.query("type_layout", dep.target)));
        if (dep.kind == DependencyKind::Resource)
          add(constants, dep.target, decode(ctx.query("constant_value", dep.target)));
      }
    }
    for (auto &ref : claim.payload.at("contract").at("assumptions").array()) {
      auto child = NodeID::parse(ref.string());
      edges.push_back({child, DependencyKind::Contract});
      self(self, child);
    }
    std::sort(edges.begin(), edges.end());
    require(edges == claim.dependencies, "contract dependencies differ from statement");
  };
  collect(collect, root);
  Value source = Object{{"format", Theorem},
                        {"semantics", SemanticsVersion},
                        {"root", root.str()},
                        {"contracts", std::move(claims)},
                        {"functions", std::move(functions)},
                        {"layouts", std::move(layouts)},
                        {"constants", std::move(constants)}};
  (void)pin(source);
  auto detached = Bundle(source);
  for (auto &[id, digest] : typed)
    require(hash("blob", detached.functions.at(id).serialize()) == digest,
            "detached function differs from typed graph");
  return encode(source);
}

// This producer is deliberately absent from the standalone checker. Search
// can be replaced without changing the local proof rules.
struct Writer final : Decisions {
  std::map<Triple, Ref> cache;
  Array rows;
  size_t &budget;
  Writer(Ref count, size_t &budget) : Decisions(count), budget(budget) {}
  void charge(size_t cost) {
    if (budget < cost)
      throw Error("budget", "combined certificate size limit");
    budget -= cost;
  }
  Ref decision(Ref var, Ref low, Ref high) {
    if (low == high)
      return low;
    Triple key{var, low, high};
    auto [it, inserted] = numbers.try_emplace(key, nodes.size());
    if (inserted) {
      if (nodes.size() >= MaxNodes)
        throw Error("budget", "portable decision table limit");
      charge(4);
      nodes.push_back(key);
    }
    return it->second;
  }

  Ref select(Ref test, Ref yes, Ref no) override {
    Triple key{test, yes, no};
    if (auto simple = trivial(key))
      return *simple;
    if (auto it = cache.find(key); it != cache.end())
      return it->second;
    auto var = variable(key);
    auto split = [&](bool high) {
      auto [c, t, f] = cofactor(key, var, high);
      return select(c, t, f);
    };
    auto low = split(false);
    auto high = split(true);
    auto result = decision(var, low, high);
    if (rows.size() >= MaxRules)
      throw Error("budget", "portable derivation limit");
    charge(5);
    cache.emplace(key, result);
    rows.emplace_back(Array{test, yes, no, result});
    return result;
  }

  Value finish(const Obligation &goal) {
    require(goal.domain && !goal.violation,
            "independent derivation did not establish the contract");
    Array table;
    for (size_t i = variables + 2; i < nodes.size(); ++i)
      table.emplace_back(Array{nodes[i][0], nodes[i][1], nodes[i][2]});
    return Object{{"nodes", std::move(table)}, {"rules", std::move(rows)}};
  }
};

std::string outcome(std::string_view status, std::string_view why) {
  return encode(Object{{"format", Format}, {"status", status}, {"reason", why}});
}

std::string derive(Context &ctx, NodeID id, const Value &) try {
  auto existing = decode(ctx.query("verify_contract", id));
  if (existing.at("status").string() != "proven") {
    auto *why = existing.at("details").find("reason");
    return outcome(existing.at("status").string(),
                   why ? why->string() : "contract is not established");
  }
  auto source = decode(ctx.query("portable_theorem", id));
  auto expected = pin(source);
  auto bundle = Bundle(source);
  size_t remaining = MaxProofItems;
  Object proofs;
  for (auto &[key, claim] : bundle.contracts) {
    Writer writer(inputBits(bundle, key), remaining);
    proofs.emplace(key.str(), writer.finish(circuit(bundle, key, writer)));
  }
  Value certificate = Object{
      {"format", Format}, {"theorem", std::move(source)}, {"proofs", std::move(proofs)}};
  auto summary = check(certificate, expected);
  summary["certificate"] = std::move(certificate);
  return encode(summary);
} catch (const Error &error) {
  if (error.code == "unsupported")
    return outcome("unsupported", error.what());
  if (error.code == "budget" || error.code == "certificate") {
    ctx.nonReusable();
    return outcome("unknown", error.what());
  }
  throw;
}

std::string exportProof(Context &ctx, NodeID id, const Value &args) try {
  if (!args.isNull() && (args.object().size() != 1 || !args.find("mode")))
    throw Error("field", "expected only mode in certificate request");
  auto mode = args.isNull() ? "summary" : args.at("mode").string();
  if (mode == "pin") {
    auto source = decode(ctx.query("portable_theorem", id));
    auto &payload = source.at("contracts").at(id.str());
    return encode(Object{{"format", Format},
                         {"status", "pinned"},
                         {"theorem", pin(source).hex()},
                         {"statement", hash("statement", encode(payload)).hex()},
                         {"subject", payload.at("subject")}});
  }
  if (mode != "export" && mode != "summary")
    throw Error("field", "expected certificate mode summary, export or pin");
  auto bytes = ctx.query("derive_certificate", id);
  if (mode == "export" && bytes.size() <= 128 * 1024)
    return bytes;
  auto result = decode(bytes);
  auto &summary = std::get<Object>(result.data);
  if (summary.erase("certificate")) {
    summary["inline_available"] = bytes.size() <= 128 * 1024;
    if (mode == "export")
      summary["export"] = "use graphc certificate DB CONTRACT NEW_FILE for large proofs";
  }
  return encode(result);
} catch (const Error &error) {
  if (error.code != "unsupported")
    throw;
  return outcome("unsupported", error.what());
}

std::string checkProof(Context &ctx, NodeID id, const Value &args) {
  if (args.isNull() || args.object().size() != 1 || !args.find("certificate"))
    throw Error("field", "expected request.certificate");
  auto source = decode(ctx.query("portable_theorem", id));
  auto expected = pin(source);
  try {
    return encode(check(args.at("certificate"), expected));
  } catch (const Error &error) {
    return outcome("rejected", error.what());
  }
}
} // namespace
void registerCertificates(Engine &engine) {
  Object env{{"semantics", SemanticsVersion}, {"version", 1}};
  engine.define("portable_theorem", GRAPHC_CERTIFICATE_VERSION, env, theorem);
  engine.define("derive_certificate", GRAPHC_CERTIFICATE_VERSION, env, derive);
  engine.define("certificate", GRAPHC_CERTIFICATE_VERSION, env, exportProof);
  engine.define("check_certificate", GRAPHC_CERTIFICATE_VERSION, env, checkProof);
}
} // namespace graphc::detail
