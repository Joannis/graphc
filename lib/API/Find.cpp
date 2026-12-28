#include "Structural.h"
#include "graphc/API/JSON.h"
#include "graphc/Semantics/Module.h"
#include <algorithm>

namespace graphc::api::structural {
namespace {
template <class Visitor> void walk(const Expression &source, const Visitor &visit) {
  visit(source);
  for (const auto &operand : source.operands)
    walk(operand, visit);
}

using Distances = std::map<NodeID, size_t>;

// Multi-source breadth-first search, including recursive components only once.
Distances dependents(const Snapshot &snapshot, std::vector<NodeID> work, bool callsOnly) {
  Distances distances;
  for (auto root : work)
    distances.emplace(root, 0);
  for (size_t i = 0; i < work.size(); ++i) {
    auto subject = work[i];
    const auto distance = distances.at(subject) + 1;
    for (auto edge : snapshot.incoming(subject)) {
      if (callsOnly && (edge.kind != DependencyKind::Implementation ||
                        snapshot.at(edge.target).kind != NodeKind::Function))
        continue;
      if (distances.emplace(edge.target, distance).second)
        work.push_back(edge.target);
    }
  }
  return distances;
}

void mark(const Snapshot &snapshot, std::set<NodeID> &live) {
  std::vector<NodeID> work(live.begin(), live.end());
  for (size_t i = 0; i < work.size(); ++i)
    for (auto edge : snapshot.at(work[i]).dependencies)
      if (live.insert(edge.target).second)
        work.push_back(edge.target);
}

bool declaration(const Node &node) {
  return node.kind == NodeKind::Function || Constant::accepts(node) ||
         TypeDefinition::accepts(node);
}

void scan(Engine &engine, const Value &args, Page &page, Object &header, bool duplicates) {
  struct Group {
    NodeID sample, occurrence, last;
    size_t size;
    std::string path;
    std::string_view operation, type;
    const Value *body;
    size_t count = 0, functions = 0;
  };
  std::map<Digest, Group> groups;
  const bool verbose = flag(args, "verbose");
  size_t replyBytes = 0;
  auto rowWithinLimit = [&](Value row) {
    replyBytes += json(row).size();
    if (replyBytes > 1024 * 1024)
      throw Error("limit",
                  "structural matches exceed 1 MiB, use a smaller page or omit verbose");
    return row;
  };
  size_t minSize = 1, minCount = 1;
  if (duplicates) {
    minSize = bounded(args, "min_size", 3, MaxExpressionOperations);
    minCount = bounded(args, "min_count", 2, 1'000'000'000);
    if (minCount < 2)
      throw Error("range", "min_count must be at least 2");
  } else if (args.find("min_size") || args.find("min_count"))
    throw Error("field", "min_size and min_count require duplicates mode");
  Selector selector(engine.view(), args);
  auto candidates = selector.candidates(engine.view(), args);
  header["functions_scanned"] = candidates.size();
  for (auto subject : candidates) {
    Tree tree(engine, subject);
    walk(tree.body, [&](const Expression &site) {
      Captures captures;
      if (!selector.matches(tree, site, captures))
        return;
      if (!duplicates) {
        page.append([&] {
          auto row = tree.describe(site, verbose);
          Object bindings;
          for (const auto &[label, value] : captures) {
            auto capture = tree.describe(*value.site, verbose);
            capture.erase("id");
            capture.erase("revision");
            bindings[label] = std::move(capture);
          }
          if (!bindings.empty())
            row["bindings"] = std::move(bindings);
          return rowWithinLimit(std::move(row));
        });
        return;
      }
      const auto &shape = tree.shape(site);
      if (shape.size < minSize)
        return;
      // The sample body belongs to the immutable snapshot, not the scratch
      // tree. Only copy it when its group lands on the requested page.
      auto &expr = tree.typed(site);
      auto [found, inserted] =
          groups.try_emplace(shape.key, subject, site.id, subject, shape.size, site.path,
                             name(expr.op), name(expr.type), &tree.source(site));
      if (groups.size() > 250000)
        throw Error("limit",
                    "too many distinct subtrees, narrow the scope or increase min_size");
      auto &group = found->second;
      ++group.count;
      if (inserted || group.last != subject) {
        group.last = subject;
        ++group.functions;
      }
    });
  }
  // Show groups with the most repeated source operations first. The map
  // supplies a deterministic digest order for ties.
  std::vector<const decltype(groups)::value_type *> ranked;
  for (const auto &entry : groups)
    if (entry.second.count >= minCount)
      ranked.push_back(&entry);
  std::ranges::stable_sort(ranked, std::greater<>(), [](const auto *entry) {
    auto &group = entry->second;
    return (group.count - 1) * group.size;
  });
  for (auto *entry : ranked)
    page.append([&] {
      auto &[key, group] = *entry;
      Object row{{"group", key.hex()},       {"count", group.count},
                 {"size", group.size},       {"functions", group.functions},
                 {"id", group.sample.str()}, {"expression_id", group.occurrence.str()},
                 {"path", group.path},       {"operation", group.operation},
                 {"type", group.type}};
      if (verbose)
        row["body"] = *group.body;
      return rowWithinLimit(std::move(row));
    });
}

void unusedParameters(Engine &engine, const Value &args, Page &page, Object &header) {
  auto candidates = functions(engine.view(), args);
  header["functions_scanned"] = candidates.size();
  for (auto subject : candidates) {
    Tree tree(engine, subject);
    const auto &params = tree.function.sig.parameters;
    std::vector<bool> used(params.size(), false);
    walk(tree.body, [&](const Expression &site) {
      const auto &expr = tree.typed(site);
      if (expr.op == Op::Argument)
        used.at(static_cast<size_t>(expr.number)) = true;
    });
    for (size_t i = 0; i < params.size(); ++i)
      if (!used[i])
        page.append([&] {
          auto row = summary(tree.node).object();
          row["index"] = i;
          row["type"] = params[i].value();
          return row;
        });
  }
}

void callers(Engine &engine, const Value &args, Page &page, Object &header, bool capability) {
  const auto &snapshot = engine.view();
  std::vector<NodeID> roots;
  if (capability) {
    auto label = args.at("capability").string();
    if (!validCapability(label))
      throw Error("capability", "invalid capability name");
    size_t checked = 0;
    for (auto subject : snapshot.select({NodeKind::Function})) {
      if (!readSignature(snapshot, subject).capabilities.contains(label))
        continue;
      ++checked;
      Tree tree(engine, subject);
      bool found = false;
      walk(tree.body, [&](const Expression &site) {
        const auto &expr = tree.typed(site);
        found |= expr.op == Op::External && expr.capability == label;
      });
      if (found)
        roots.push_back(subject);
    }
    header["functions_scanned"] = checked;
    header["direct"] = roots.size();
  } else {
    auto root = id(args, "target");
    requireFunction(snapshot, root);
    roots.push_back(root);
  }
  for (auto [subject, distance] : dependents(snapshot, roots, true))
    if (capability || distance)
      page.append([&] {
        auto row = summary(snapshot.at(subject)).object();
        row["distance"] = distance;
        return row;
      });
}

void checkMode(const Value &args, std::string_view mode) {
  for (const auto &[key, value] : args.object()) {
    if (key == "tx" || key == "branch" || key == "snapshot" || key == "limit" ||
        key == "offset" || key == "verbose" || key == "mode")
      continue;
    if ((mode == "expressions" || mode == "duplicates") && key != "roots")
      continue;
    if ((mode == "callers" && key == "target") ||
        (mode == "capability" && key == "capability") ||
        ((mode == "unreachable" || mode == "unused") && key == "roots") ||
        (mode == "unused_parameters" && (key == "id" || key == "ids" || key == "module")) ||
        (mode == "impact" && (key == "id" || key == "ids")))
      continue;
    throw Error("field", key + " is not available in " + std::string(mode) + " mode");
  }
}
} // namespace

Reachability::Reachability(const Snapshot &snapshot, const EvidencePolicy &policy,
                           const Value &args) {
  reachable = references(args, "roots");
  for (auto root : reachable)
    requireFunction(snapshot, root);
  for (const auto &[label, binding] : publicExports(snapshot).names)
    reachable.insert(binding.target);
  hasRoots = !reachable.empty();
  mark(snapshot, reachable);

  // The execution roots answer "unreachable". A declaration is removable
  // only if all references from other retained bindings are also absent.
  auto live = reachable;
  auto policyRoots = policy.analysisRoots();
  for (const auto &budget : policy.budgets())
    policyRoots.insert(budget.id);
  for (auto subject : snapshot.select()) {
    if (live.contains(subject))
      continue;
    if (!declaration(snapshot.at(subject)) || policy.subjects().contains(subject) ||
        policy.pins().contains(subject) || policyRoots.contains(subject))
      live.insert(subject);
  }
  mark(snapshot, live);
  for (auto subject :
       snapshot.select({NodeKind::Function, NodeKind::Type, NodeKind::Constant}))
    if (!live.contains(subject))
      unused.insert(subject);
}

Value find(Engine &engine, const EvidencePolicy &policy, const Value &args) {
  const auto &snapshot = engine.view();
  auto mode = text(args, "mode", "expressions");
  checkMode(args, mode);
  Page page(args);
  Object header{
      {"mode", mode}, {"snapshot", snapshot.digest().hex()}, {"commit", snapshot.id()}};
  if (mode == "expressions" || mode == "duplicates")
    scan(engine, args, page, header, mode == "duplicates");
  else if (mode == "unused_parameters")
    unusedParameters(engine, args, page, header);
  else if (mode == "capability" || mode == "callers")
    callers(engine, args, page, header, mode == "capability");
  else if (mode == "unreachable" || mode == "unused") {
    Reachability state(snapshot, policy, args);
    header["has_roots"] = state.hasRoots;
    for (auto subject :
         snapshot.select({NodeKind::Function, NodeKind::Type, NodeKind::Constant})) {
      if (mode == "unreachable" ? (snapshot.at(subject).kind != NodeKind::Function ||
                                   state.reachable.contains(subject))
                                : !state.unused.contains(subject))
        continue;
      page.append([&] {
        auto row = summary(snapshot.at(subject)).object();
        row["removable"] = state.unused.contains(subject);
        return row;
      });
    }
  } else if (mode == "impact") {
    if (!!args.find("id") == !!args.find("ids"))
      throw Error("field", "impact requires id or ids");
    auto subjects = references(args, "ids");
    if (args.find("id"))
      subjects.insert(id(args));
    for (auto root : subjects)
      (void)snapshot.at(root);
    auto impact =
        affected(snapshot, snapshot, args, {subjects.begin(), subjects.end()}).object();
    impact.insert(header.begin(), header.end());
    return impact;
  } else
    throw Error("field", "unknown graph.find mode " + mode);
  if (flag(args, "verbose"))
    header["stats"] = statistics(engine);
  return std::move(page).finish(std::move(header));
}

std::set<NodeID> affectedFunctions(const Snapshot &before, const Snapshot &after,
                                   const std::set<NodeID> &touched) {
  std::set<NodeID> result;
  for (auto *view : {&before, &after}) {
    std::vector<NodeID> starts;
    for (auto id : touched)
      if (auto *node = view->find(id); node && node->kind == NodeKind::Function)
        starts.push_back(id);
    for (auto [id, distance] : dependents(*view, std::move(starts), true))
      if (auto *original = before.find(id); original && original->kind == NodeKind::Function)
        result.insert(id);
  }
  return result;
}

Value affected(const Snapshot &before, const Snapshot &after, const Value &args,
               const std::vector<NodeID> &changed, const std::set<NodeID> *units) {
  auto touched = dependents(before, changed, false);
  if (units)
    for (auto [subject, distance] : dependents(after, changed, false)) {
      auto [it, fresh] = touched.emplace(subject, distance);
      if (!fresh)
        it->second = std::min(it->second, distance);
    }
  std::map<NodeKind, size_t> byKind;
  size_t exports = 0;
  Page page(args);
  for (auto [subject, distance] : touched) {
    auto *node = after.find(subject);
    if (!node)
      node = &before.at(subject);
    ++byKind[node->kind];
    Array names;
    if (Module::accepts(*node)) {
      auto module = Module::parse(node->payload);
      for (const auto &[label, binding] : module.exports)
        if ((!units && !distance) || touched.contains(binding.target) ||
            std::ranges::any_of(binding.contracts,
                                [&](auto &pin) { return touched.contains(pin.first); })) {
          ++exports;
          names.emplace_back(label);
        }
    }
    page.append([&] {
      auto row = summary(*node).object();
      row["distance"] = distance;
      if (units) {
        row["changed"] = !distance;
        if (node->kind == NodeKind::Function)
          row["compile_candidate"] = units->contains(subject);
      }
      if (!names.empty())
        row["exports"] = std::move(names);
      return row;
    });
  }
  Object counts;
  for (auto [kind, n] : byKind)
    counts.emplace(name(kind), n);
  Object header{{"counts", std::move(counts)}, {"exports", exports}, {"conservative", true}};
  if (units) {
    header["compile_candidates"] = units->size();
    if (exports) {
      auto original = publicExports(before).digest;
      auto proposed = publicExports(after).digest;
      header["previous_public_interface"] = original.hex();
      header["public_interface"] = proposed.hex();
      header["public_interface_changed"] = original != proposed;
    }
  }
  return std::move(page).finish(std::move(header));
}

} // namespace graphc::api::structural
