#include "graphc/Verification/Equivalence.h"
#include "Internal.h"
#include "Structural.h"

namespace graphc::api {
namespace {
EquivalenceOptions configuration(const SessionOptions &options, const Value &request) {
  auto contracts = [&](std::string_view key) {
    auto refs = structural::references(request, key);
    return std::vector<NodeID>(refs.begin(), refs.end());
  };
  return {options.solver, options.cache, contracts("left_contracts"),
          contracts("right_contracts")};
}
} // namespace

Value equivalence(Store &store, const SessionOptions &options, const Snapshot &before,
                  const Snapshot &after, const Value &args) {
  auto left = id(args), right = args.find("target") ? id(args, "target") : left;
  EquivalenceChecker checker(store, before, after, configuration(options, args));
  const auto *condition = args.find("requires");
  auto proof = checker.compare(left, right, condition ? *condition : Value(true));
  Object result = proof.value();
  result["before"] = before.digest().hex();
  result["snapshot"] = after.digest().hex();
  if (args.find("from") || !args.find("target"))
    result["from"] = before.id();
  for (auto key : {"requires", "left_contracts", "right_contracts"})
    if (auto *item = args.find(key))
      result[key] = *item;
  result["stats"] = checker.statistics(flag(args, "verbose"));
  return result;
}

Value checkRefactoring(Store &store, const SessionOptions &options, const Snapshot &before,
                       const Snapshot &after, const std::set<NodeID> &touched,
                       const Value &args) {
  const auto &gate = args.at("equivalence");
  auto affected = structural::affectedFunctions(before, after, touched);
  bool selected = gate != Value(true);
  auto roots = selected ? structural::references(gate, "roots") : affected;
  for (auto id : roots)
    if (!affected.contains(id))
      throw Error("field", "expected an affected pre-existing function", id.str());
  if (roots.size() > 256)
    throw Error("limit", "select at most 256 equivalence roots");
  auto config = selected ? configuration(options, gate)
                         : EquivalenceOptions{options.solver, options.cache};
  EquivalenceChecker checker(store, before, after, std::move(config));

  // Output paging only controls how many successful comparisons are shown.
  // Never page the set of proof obligations or hide the first failed root.
  Page proofs(args);
  Object report{{"scope", selected ? "selected" : "affected"},
                {"affected", affected.size()},
                {"requested", roots.size()}};
  size_t checked = 0;
  Status status = Status::Proven;
  if (roots.empty()) {
    status = Status::Unsupported;
    report["reason"] = "no affected pre-existing function to compare";
  }
  for (auto id : roots) {
    ++checked;
    auto result = after.find(id)
                      ? checker.compare(id, id)
                      : EquivalenceResult{
                            id, id, Status::Unsupported, {{"reason", "function removed"}}};
    if (!result.proven()) {
      status = result.status;
      report["failure"] = result.value();
      break;
    }
    proofs.append([&] { return result.value(); });
  }
  report["status"] = name(status);
  report["ok"] = status == Status::Proven;
  report["checked"] = checked;
  report["stats"] = checker.statistics();
  return std::move(proofs).finish(std::move(report));
}
} // namespace graphc::api
