#include "Library.h"
#include <set>

namespace graphc::api::stdlib {
namespace {
// The denominator is the public interface, including older releases that
// had no semantic records. Local proposals have no package interface yet.
struct Subject {
  std::string package, label;
  NodeID id;
  bool external = false;
  std::set<NodeID> laws{}, tests{};
  std::set<std::string> capabilities{};
};

std::set<NodeID> closure(const Snapshot &snapshot, NodeID root) {
  if (snapshot.at(root).kind != NodeKind::Function)
    throw Error("field", "coverage root must be a function", root.str());
  std::set<NodeID> seen{root};
  std::vector<NodeID> work{root};
  for (size_t i = 0; i < work.size(); ++i)
    for (auto edge : snapshot.at(work[i]).dependencies)
      if (edge.kind == DependencyKind::Implementation && seen.insert(edge.target).second)
        work.push_back(edge.target);
  return seen;
}

std::vector<Subject> inventory(const Index &index, const Value &request) {
  std::vector<Subject> result;
  auto &snapshot = index.view;
  auto reachable =
      request.find("root") ? closure(snapshot, id(request, "root")) : std::set<NodeID>{};
  auto filter = text(request, "package");
  bool transitive = flag(request, "include_transitive") || !reachable.empty();
  auto matches = [&](NodeID subject, const std::string &package) {
    return (filter.empty() || filter == package) &&
           (!request.find("id") || subject == id(request)) &&
           (reachable.empty() || reachable.contains(subject));
  };
  auto append = [&](Subject row) {
    if (auto *key = request.find("capability");
        key && !row.capabilities.contains(key->string()))
      return;
    result.push_back(std::move(row));
  };
  std::map<NodeID, std::vector<const Entry *>> bindings;
  for (auto &entry : index.entries)
    bindings[entry.subject].push_back(&entry);
  if (auto &installation = index.installation) {
    for (auto &[name, lib] : installation->libraries) {
      if (!transitive && !installation->lock.root.dependencies.contains(name))
        continue;
      for (auto &[label, exp] : lib.api.exports) {
        if (!matches(exp.target, name))
          continue;
        Subject row{name, label, exp.target, !exp.signature.capabilities.empty()};
        for (auto &[law, revision] : exp.contracts)
          row.laws.insert(law);
        for (auto edge : snapshot.incoming(row.id)) {
          auto &node = snapshot.at(edge.target);
          if (node.kind == NodeKind::Test && lib.members.contains(node.id) &&
              id(node.payload, "subject") == row.id)
            row.tests.insert(node.id);
        }
        for (auto *entry : bindings[row.id])
          if (lib.members.contains(entry->implementation->id))
            row.capabilities.insert(entry->key());
        append(std::move(row));
      }
    }
  }
  for (auto &[subject, entries] : bindings) {
    if (entries.empty() || !entries[0]->package.empty() || !matches(subject, ""))
      continue;
    Subject row{"", entries[0]->key(), subject, !entries[0]->sig.capabilities.empty()};
    for (auto *entry : entries) {
      row.capabilities.insert(entry->key());
      for (auto &ref : entry->evidence->payload.at("obligations").array()) {
        auto check = NodeID::parse(ref.string());
        (snapshot.at(check).kind == NodeKind::Test ? row.tests : row.laws).insert(check);
      }
    }
    append(std::move(row));
  }
  return result;
}

struct Counts {
  size_t exports = 0, indexed = 0, specified = 0, proved = 0, tested = 0, external = 0,
         restricted = 0, refuted = 0, guardOnly = 0;

  Object value() const {
    return {{"exports", exports},
            {"indexed", indexed},
            {"specified", specified},
            {"proven", proved},
            {"tested", tested},
            {"external", external},
            {"restricted_domain", restricted},
            {"refuted", refuted},
            {"safety_only", guardOnly}};
  }
};
} // namespace

Value Catalog::coverage(const Value &request, const Value &args) {
  for (auto &[field, value] : request.object())
    if (field != "id" && field != "root" && field != "package" && field != "capability" &&
        field != "verify" && field != "include_transitive" && field != "gap")
      throw Error("field", "unexpected coverage option: " + field);
  auto gap = text(request, "gap");
  if (gap != "" && gap != "contract" && gap != "proof" && gap != "tests" &&
      gap != "external" && gap != "index")
    throw Error("field", "expected contract, proof, tests, external or index");
  auto subjects = inventory(*index, request);
  auto verify = flag(request, "verify");
  if (verify) {
    std::set<NodeID> unique;
    for (auto &row : subjects)
      unique.insert(row.laws.begin(), row.laws.end());
    if (unique.size() > 256)
      throw Error("limit", "select up to 256 contracts by root, package or subject");
  }
  Engine inspect(store, index->view, CacheMode::Inspect);
  registerVerification(inspect, options.target, options.runner, options.solver);
  std::map<NodeID, std::optional<Evidence>> seen;
  auto check = [&](NodeID id, bool law) -> const std::optional<Evidence> & {
    auto [it, added] = seen.try_emplace(id);
    if (added)
      it->second = law && verify ? std::optional(checkObligation(engine, id))
                                 : cachedEvidence(inspect, id);
    return it->second;
  };

  Page page(args);
  Counts total;
  std::map<std::string, Counts> byPackage;
  Object pins;
  for (auto &row : subjects) {
    bool proven = !row.laws.empty(), tested = !row.tests.empty();
    bool refuted = false, restricted = false, safetyOnly = !row.laws.empty();
    size_t passed = 0;
    for (auto law : row.laws) {
      auto &contract = index->view.at(law).payload.at("contract");
      restricted |= contract.at("requires") != true;
      safetyOnly &= contract.at("ensures") == true;
      auto &e = check(law, true);
      proven &= e && e->status == Status::Proven && e->reusable;
      refuted |= e && e->status == Status::Disproven;
    }
    for (auto test : row.tests) {
      auto &e = check(test, false);
      bool success = e && e->status == Status::Passed && e->reusable;
      passed += success;
      tested &= success;
      refuted |= e && e->status == Status::Failed;
    }
    for (auto *counts : {&total, &byPackage[row.package]}) {
      ++counts->exports;
      counts->indexed += !row.capabilities.empty();
      counts->specified += !row.laws.empty();
      counts->proved += proven;
      counts->tested += tested;
      counts->external += row.external;
      counts->restricted += restricted;
      counts->refuted += refuted;
      counts->guardOnly += safetyOnly;
    }
    if (proven && !refuted)
      for (auto law : row.laws)
        pins[law.str()] = index->view.at(law).revision.hex();
    if ((gap == "contract" && !row.laws.empty()) || (gap == "proof" && proven) ||
        (gap == "tests" && tested) || (gap == "external" && !row.external) ||
        (gap == "index" && !row.capabilities.empty()))
      continue;
    page.append([&]() -> Value {
      Array laws, capabilities;
      for (auto &capability : row.capabilities)
        capabilities.emplace_back(capability);
      for (auto law : row.laws) {
        auto &e = seen.at(law);
        auto &node = index->view.at(law);
        auto &claim = node.payload.at("contract");
        Object item{{"id", law.str()},
                    {"revision", node.revision.hex()},
                    {"status", name(e ? e->status : Status::NotEvaluated)},
                    {"restricted_domain", claim.at("requires") != true},
                    {"safety_only", claim.at("ensures") == true},
                    {"assumptions", claim.at("assumptions")}};
        if (e) {
          item["key"] = e->key.hex();
          item["artifact"] = e->output.hex();
          item["reusable"] = e->reusable;
        }
        laws.emplace_back(std::move(item));
      }
      Object item{{"package", row.package},       {"name", row.label},
                  {"subject", row.id.str()},      {"capabilities", std::move(capabilities)},
                  {"contracts", std::move(laws)}, {"proven", proven},
                  {"refuted", refuted},           {"external", row.external},
                  {"tests", row.tests.size()},    {"passed", passed}};
      if (flag(args, "verbose")) {
        Array tests;
        for (auto id : row.tests) {
          auto &e = seen.at(id);
          tests.emplace_back(Object{{"id", id.str()},
                                    {"status", name(e ? e->status : Status::NotEvaluated)}});
        }
        item["test_evidence"] = std::move(tests);
      }
      return item;
    });
  }
  Object packages;
  for (auto &[package, counts] : byPackage) {
    auto report = counts.value();
    if (!package.empty()) {
      auto &release = index->installation->lock.packages.at(package);
      report["version"] = release.manifest.version.str();
      report["digest"] = release.digest.hex();
    }
    packages.emplace(package, std::move(report));
  }
  Object result{{"format", "graphc.coverage/1"},
                {"counts", total.value()},
                {"packages", std::move(packages)},
                {"scope", "declared_contracts"},
                {"target", options.target.triple},
                {"tests_mode", "inspect"},
                {"contracts_mode", verify ? "verify" : "inspect"}};
  if (flag(args, "verbose"))
    result["suggested_pins"] = std::move(pins);
  return std::move(page).finish(std::move(result));
}
} // namespace graphc::api::stdlib
