#include "Analysis.h"
#include <algorithm>
#include <set>

namespace graphc::detail {
namespace {
// Bound both the semantic closure walk and the repeated public-entry
// proofs. The group is checked once and its workers remain separate roots.
std::map<NodeID, Digest> closure(Context &ctx, NodeID root) {
  std::map<NodeID, Digest> units;
  std::set<NodeID> pending{root};
  size_t remaining = 16 * 1024 * 1024;
  while (!pending.empty()) {
    auto id = *pending.begin();
    pending.erase(pending.begin());
    auto bytes = ctx.query("type_check", id);
    if (bytes.size() > remaining)
      throw Error("unsupported", "program validation exceeds 16 MiB of typed functions");
    remaining -= bytes.size();
    units.emplace(id, hash("blob", bytes));
    auto fn = Function::deserialize(bytes);
    for (auto &[child, signature] : fn.callees)
      if (!units.contains(child))
        pending.insert(child);
    if (units.size() + pending.size() > 256)
      throw Error("unsupported", "program validation covers up to 256 functions per root");
  }
  return units;
}
} // namespace

std::string validateProgram(Context &ctx, NodeID root, const Target &target) {
  Object report{{"format", "graphc.translation/1"},
                {"candidate", root.str()},
                {"target", target.identity()},
                {"stage", "program"},
                {"boundary", "all reachable CPU entries, IR and relocatable objects"},
                {"machine_code_checked", false}};
  try {
    auto units = closure(ctx, root);
    std::map<NodeID, Value> pins;
    std::map<std::string, size_t> gaps;
    Array entries, typed;
    size_t passed = 0;
    bool unknown = false, disproven = false;
    for (auto &[id, digest] : units) {
      typed.emplace_back(Array{id.str(), digest.hex()});
      auto bytes = ctx.query("validate_translation", id, Object{{"stage", "backend"}});
      auto proof = decode(bytes);
      auto &status = proof.at("status").string();
      Object row{
          {"id", id.str()}, {"status", status}, {"evidence", hash("blob", bytes).hex()}};
      for (auto key :
           {"failed_stage", "reason", "failed_task", "obligation", "update", "lane"})
        if (auto *field = proof.find(key))
          row[key] = *field;
      if (id == root)
        for (auto key : {"task_group", "scheduler_checked", "checked_wrappers"})
          if (auto *field = proof.find(key))
            report[key] = *field;
      for (auto key : {"provider_checked", "runtime_checked"})
        if (auto *field = proof.find(key))
          report[key] = *field;
      if (status == "proven") {
        if (!proof.at("machine_code_checked").boolean())
          throw Error("unsupported", "missing final CPU validation");
        ++passed;
        bool seen = false;
        for (auto &module : proof.at("modules").array()) {
          auto member = NodeID::parse(module.at("id").string());
          auto [it, inserted] = pins.emplace(member, module);
          if ((!inserted && it->second != module) || !units.contains(member))
            throw Error("unsupported", "inconsistent object closures");
          seen |= member == id;
        }
        if (!seen)
          throw Error("unsupported", "entry missing its own object");
      } else {
        unknown |= status == "unknown";
        disproven |= status == "disproven";
        ++gaps[proof.find("reason") ? proof.at("reason").string() : status];
      }
      entries.emplace_back(std::move(row));
    }
    // A caller can prove a restricted use of its child without proving the
    // child's entire interface. Count only independent entry proofs here.
    std::stable_partition(entries.begin(), entries.end(),
                          [](const Value &row) { return row.at("status") != "proven"; });
    report["graph"] = report["implementation"] =
        hash("translation-program/1", encode(typed)).hex();
    report["coverage"] = Object{{"functions", units.size()},
                                {"proven", passed},
                                {"unresolved", units.size() - passed}};
    report["entries"] = std::move(entries);
    if (passed < units.size()) {
      Array reasons;
      for (auto &[why, count] : gaps)
        reasons.emplace_back(Object{{"reason", why}, {"functions", count}});
      report["gaps"] = std::move(reasons);
      report["status"] = disproven ? "disproven" : unknown ? "unknown" : "unsupported";
      report["reason"] = "incomplete CPU translation coverage";
      if (unknown)
        ctx.nonReusable();
      return encode(report);
    }
    Array modules;
    for (auto &[id, module] : pins)
      modules.push_back(std::move(module));
    report["modules"] = std::move(modules);
    report["machine_code_checked"] = true;
    report["status"] = "proven";
  } catch (const Error &e) {
    if (e.code != "unsupported")
      throw;
    report["reason"] = e.what();
    report["status"] = "unsupported";
  }
  return encode(report);
}
} // namespace graphc::detail
