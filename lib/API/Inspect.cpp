#include "../Semantics/Functions.h"
#include "../Verification/Assertions.h"
#include "Analyses.h"
#include "Internal.h"
#include "Structural.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Verification/Library.h"
#include <algorithm>
#include <deque>

namespace graphc::api {
namespace {
constexpr DependencyKind Facets[] = {
    DependencyKind::Implementation, DependencyKind::Interface,  DependencyKind::Contract,
    DependencyKind::Effect,         DependencyKind::Layout,     DependencyKind::ABI,
    DependencyKind::Resource,       DependencyKind::Environment};

Object header(const Snapshot &snapshot) {
  return {{"snapshot", snapshot.digest().hex()}, {"commit", snapshot.id()}};
}
Value edgeValue(Dependency dep) {
  return Object{{"target", dep.target.str()}, {"kind", name(dep.kind)}};
}
Value query(const Snapshot &snapshot, const Node &node, const Value &args) {
  auto response = summary(node).object();
  Array defaults{"payload", "obligations"};
  const auto &fields = args.find("fields") ? args.at("fields").array() : defaults;
  if (fields.size() > 16)
    throw Error("limit", "at most 16 selected fields");
  for (const auto &field : fields) {
    const auto &key = field.string();
    if (key == "payload")
      response[key] = node.payload;
    else if (key == "metadata")
      response[key] = node.metadata;
    else if (key == "dependencies") {
      Array entries;
      for (auto edge : node.dependencies) {
        if (entries.size() == 100)
          throw Error("limit", "use graph.dependencies for large lists");
        entries.push_back(edgeValue(edge));
      }
      response[key] = std::move(entries);
    } else if (key == "obligations") {
      Array attached;
      for (auto edge : snapshot.incoming(node.id)) {
        const auto &other = snapshot.at(edge.target);
        if (!obligation(other.kind))
          continue;
        if (attached.size() == 100) {
          response["more_obligations"] = true;
          break;
        }
        attached.push_back(summary(other));
      }
      response[key] = std::move(attached);
    } else if (key == "fingerprints") {
      Object fingerprints;
      for (auto facet : Facets)
        fingerprints.emplace(name(facet), node.fingerprint(facet).hex());
      response[key] = std::move(fingerprints);
    } else if (key == "resolved_layout" && TypeDefinition::accepts(node)) {
      response[key] = readLayout(snapshot, node.id).value();
    } else if (key == "resolved_layout" && Constant::accepts(node)) {
      response[key] = readConstant(snapshot, node.id).type.value();
    } else if (key == "resolved_interface" && node.kind == NodeKind::Function) {
      response[key] = readSignature(snapshot, node.id).value();
    } else if (key == "resolved_capabilities" && node.kind == NodeKind::Function) {
      response[key] = capabilityTable(readSignature(snapshot, node.id).capabilities);
    } else if (key == "capabilities" && node.kind == NodeKind::Function) {
      auto *caps = node.payload.find(key);
      response[key] = caps ? *caps : Value(Object{});
    } else if (key == "tasks" && node.kind == NodeKind::Function) {
      auto *tasks = node.payload.find(key);
      response[key] = tasks ? *tasks : Value{};
    } else if (key == "suite" && node.kind == NodeKind::Test) {
      response[key] = text(node.payload, "suite", "unit");
    } else if (key == "body" || key == "effects" || key == "interface" || key == "contract" ||
               key == "subject" || key == "expected" || key == "args" || key == "predicate" ||
               key == "seed" || key == "cases" || key == "input" ||
               key == "expected_output" || key == "replay" || key == "invariant" ||
               key == "resources" || key == "arena_calls" || key == "instance" ||
               key == "layout") {
      response[key] = node.payload.at(key);
    } else if (key != "id" && key != "name" && key != "kind" && key != "revision") {
      throw Error("field", "unknown selected field '" + key + "'");
    }
  }
  return response;
}
Value impact(const Snapshot &snapshot, NodeID subject, const Value &args) {
  std::deque<std::pair<NodeID, int>> frontier{{subject, 0}};
  std::set<NodeID> seen{subject};
  Page rows(args);
  while (!frontier.empty()) {
    auto [id, depth] = frontier.front();
    frontier.pop_front();
    for (auto edge : snapshot.incoming(id)) {
      if (!seen.insert(edge.target).second)
        continue;
      rows.append([&] {
        auto row = summary(snapshot.at(edge.target)).object();
        row["depth"] = depth + 1;
        row["via"] = name(edge.kind);
        return row;
      });
      frontier.emplace_back(edge.target, depth + 1);
    }
  }
  auto fields = header(snapshot);
  fields["conservative"] = true;
  return std::move(rows).finish(std::move(fields));
}

bool exportChanges(const Node *old, const Node *now, Object &row, Array &changes) {
  auto api = [](const Node *node) -> const Value * {
    return node && Module::accepts(*node) ? node->payload.find("interface") : nullptr;
  };
  auto *prior = api(old), *next = api(now);
  if (prior == next || (prior && next && *prior == *next))
    return false;
  changes.emplace_back("exports");
  auto beforeEntry = prior ? text(*prior, "entry") : "";
  auto afterEntry = next ? text(*next, "entry") : "";
  if (beforeEntry != afterEntry) {
    changes.emplace_back("entry");
    if (!beforeEntry.empty())
      row["previous_entry"] = beforeEntry;
    if (!afterEntry.empty())
      row["entry"] = afterEntry;
  }

  std::set<std::string> names;
  for (auto *module : {prior, next})
    if (module)
      for (auto &[label, descriptor] : module->at("exports").object())
        names.insert(label);
  Array items;
  size_t changed = 0;
  for (auto &label : names) {
    auto *before = prior ? prior->at("exports").find(label) : nullptr;
    auto *after = next ? next->at("exports").find(label) : nullptr;
    if (before && after && *before == *after)
      continue;
    if (++changed > 8)
      continue;
    Object delta{{"name", label}};
    if (before)
      delta["previous_target"] = before->at("target");
    if (after)
      delta["target"] = after->at("target");
    if (before && after) {
      for (auto key :
           {"interface", "effects", "contracts", "capabilities", "failure", "inline"}) {
        auto a = before->find(key), b = after->find(key);
        if (bool(a) != bool(b) || (a && *a != *b))
          delta[std::string(key) + "_changed"] = true;
      }
    }
    items.emplace_back(std::move(delta));
  }
  row["bindings_changed"] = changed;
  if (changed)
    row["bindings"] = std::move(items);
  return true;
}

Value evidenceSummary(const Evidence &e) {
  return Object{{"key", e.key.hex()}, {"status", name(e.status)}, {"output", e.output.hex()}};
}
} // namespace

Value summary(const Node &node) {
  Object data{
      {"id", node.id.str()}, {"kind", name(node.kind)}, {"revision", node.revision.hex()}};
  if (const auto *v = node.metadata.find("name"))
    data["name"] = *v;
  if (node.kind == NodeKind::Function && node.payload.find("tasks"))
    data["entry_only"] = true;
  return data;
}

Page::Page(const Value &args)
    : offset(args.find("offset") ? static_cast<size_t>(args.at("offset").integer()) : 0),
      limit(args.find("limit") ? static_cast<size_t>(args.at("limit").integer()) : 25) {}

Value Page::finish(Object header) && {
  auto end = offset + items.size();
  header["total"] = total;
  header["items"] = std::move(items);
  if (end < total)
    header["next"] = end;
  return header;
}

Value paginate(Array rows, const Value &args, Object header) {
  Page page(args);
  for (auto &row : rows)
    page.append([&] { return std::move(row); });
  return std::move(page).finish(std::move(header));
}

NodeID selectedFunction(Engine &engine, const Value &args) {
  if (auto *entry = args.find("entry")) {
    auto table = publicExports(engine);
    if (auto *expected = args.find("expect_interface");
        expected && Digest::parse(expected->string()) != table.digest)
      throw Error("interface_mismatch", "public interface does not match the pinned digest");
    return table.resolve(entry->string());
  }
  return id(args);
}

Value exports(Engine &engine, const Value &args) {
  const auto &snapshot = engine.view();
  auto table = publicExports(engine);
  auto fields = header(snapshot);
  fields["selection"] = table.names.empty() ? "legacy" : "protected";
  if (!table.names.empty())
    fields["public_interface"] = table.digest.hex();
  std::optional<NodeID> filter;
  if (args.find("module"))
    filter = id(args, "module");
  bool verbose = flag(args, "verbose");
  Page rows(args);
  for (const auto &[label, binding] : table.names) {
    if ((filter && binding.module != *filter) ||
        (args.find("name") && label != args.at("name").string()))
      continue;
    rows.append([&] {
      const auto &item =
          snapshot.at(binding.module).payload.at("interface").at("exports").at(label);
      Object row{{"name", label},
                 {"module", binding.module.str()},
                 {"id", binding.target.str()},
                 {"default", table.entry == label}};
      if (item.find("capabilities"))
        row["requires_worker"] = true;
      else
        row["c_function"] = cExportName(label);
      if (verbose) {
        for (auto key :
             {"interface", "effects", "contracts", "capabilities", "failure", "inline"})
          if (auto *field = item.find(key))
            row[key] = *field;
      }
      return row;
    });
  }
  fields["stats"] = statistics(engine, verbose);
  return std::move(rows).finish(std::move(fields));
}

Value explain(Engine &engine, const Value &args) {
  auto target = id(args);
  auto kind = engine.view().at(target).kind;
  auto defaultQuery =
      library::is(engine.view().at(target), tensor::Format)            ? "tensor_layout"
      : library::isOptimization(engine.view().at(target))              ? "check_optimization"
      : library::is(engine.view().at(target), library::Derivative)     ? "check_derivative"
      : library::is(engine.view().at(target), library::Specialization) ? "specialization"
      : TypeDefinition::accepts(engine.view().at(target))              ? "type_layout"
      : Constant::accepts(engine.view().at(target))                    ? "constant_value"
      : Module::accepts(engine.view().at(target))                      ? "check_module"
      : isFixture(engine.view().at(target))                            ? "fixture"
      : kind == NodeKind::Function                                     ? "compile"
      : kind == NodeKind::Contract                                     ? "verify_contract"
      : kind == NodeKind::Proof                                        ? "verify_proof"
      : kind == NodeKind::Test                                         ? "run_test"
                                                                       : "";
  auto query = text(args, "query", defaultQuery);
  if (query.empty() ||
      (query != defaultQuery && !supportsAnalysis(query, kind) &&
       !(kind == NodeKind::Contract && query == "smt") &&
       !(kind == NodeKind::Function &&
         (query == "type_check" || query == "mlir" || query == "llvm_ir" ||
          query == "profile_binding" || query == "wasm_object" || query == "wasm_bridge" ||
          query == "wasm_link" || acceleratorFormat(query) || query == "reproduce"))))
    throw Error("query", "no such built-in query for this node kind", target.str());
  Value parameters;
  if (query == "tensor_layout") {
    parameters = args.find("request") ? args.at("request") : Value(Object{});
    for (auto &[key, field] : parameters.object())
      if (key != "shapes" || !std::holds_alternative<Array>(field.data))
        throw Error("field", "expected tensor request with shapes");
  } else {
    if (args.find("request") && !supportsAnalysis(query, kind))
      throw Error("field", "request is only supported for analysis and tensor queries");
    parameters = analysisParameters(args);
  }
  auto inspection = engine.explain(query, target, parameters);
  auto fields = header(engine.view());
  fields["id"] = target.str();
  fields["query"] = query;
  fields["identity"] = inspection.identity.hex();
  bool verbose = flag(args, "verbose");
  fields["stats"] = statistics(engine, verbose);
  if (verbose) {
    fields["version"] = std::move(inspection.version);
    fields["environment"] = std::move(inspection.environment);
  }
  Page rows(args);
  if (!inspection.record) {
    fields["cache_status"] = "absent";
    return std::move(rows).finish(std::move(fields));
  }
  const auto &record = *inspection.record;
  fields["cache_status"] = record.current() ? "current" : "stale";
  fields["inputs"] = record.inputs.hex();
  fields["output"] = record.output.hex();
  fields["origin"] = record.worker ? "worker" : "local";
  if (record.worker)
    fields["worker"] = record.worker->hex();
  else if (verbose)
    fields["duration_ns"] = record.durationNanos;
  if (!record.current())
    fields["first_unmatched"] = record.matched;
  for (size_t i = 0; i < record.trace.size(); ++i) {
    rows.append([&] {
      const auto &r = record.trace[i].array();
      if (r.size() < 3)
        throw Error("corrupt", "invalid query read", target.str());
      const auto &tag = r[0].string();
      Object row{{"index", i},
                 {"read", tag},
                 {"id", r[1]},
                 {"state", i < record.matched    ? "matched"
                           : i == record.matched ? "unmatched"
                                                 : "unchecked"}};
      if (tag == "facet" || tag == "query")
        row[tag] = r[2];
      if (verbose)
        row["expected"] = r.back();
      return row;
    });
  }
  return std::move(rows).finish(std::move(fields));
}

Value evidence(Store &store, const SessionOptions &options, const Snapshot &snapshot,
               const std::optional<Snapshot> &base, const Value &args) {
  Engine current(store, snapshot, CacheMode::Inspect);
  registerVerification(current, options.target, options.runner, options.solver);
  std::optional<Engine> previous;
  if (base) {
    previous.emplace(store, *base, CacheMode::Inspect);
    registerVerification(*previous, options.target, options.runner, options.solver);
  }
  auto target = id(args);
  Page rows(args);
  for (auto obligation : obligationsFor(snapshot, target)) {
    rows.append([&]() -> Value {
      if (auto match = cachedEvidence(current, obligation)) {
        auto entry = match->value().object();
        if (!flag(args, "verbose"))
          entry.erase("details");
        return entry;
      }
      Object entry{{"obligation", obligation.str()},
                   {"kind", name(snapshot.at(obligation).kind)},
                   {"status", name(Status::NotEvaluated)}};
      if (previous) {
        if (auto old = cachedEvidence(*previous, obligation)) {
          entry["status"] = name(Status::Stale);
          entry["previous_key"] = old->key.hex();
        }
      }
      return entry;
    });
  }
  auto result = header(snapshot);
  result["target"] = target.str();
  bool verbose = flag(args, "verbose");
  result["stats"] = statistics(current, verbose);
  if (previous) {
    result["from"] = base->id();
    result["previous_stats"] = statistics(*previous, verbose);
  }
  return std::move(rows).finish(std::move(result));
}

void Page::search(const Snapshot &snapshot, const Value &args) {
  SearchOptions options;
  options.limit = limit;
  options.offset = offset;
  if (args.find("kind"))
    options.kind = nodeKind(args.at("kind").string());
  auto mode = text(args, "match", "text");
  if (mode == "id")
    options.mode = SearchMode::ID;
  else if (mode == "name")
    options.mode = SearchMode::Name;
  else if (mode != "text")
    throw Error("field", "match must be text, id or name");
  if (options.mode != SearchMode::Text && !args.find("text"))
    throw Error("field", "match requires text");
  auto found = snapshot.search(text(args, "text"), options);
  total = found.total;
  for (auto id : found.ids)
    items.push_back(summary(snapshot.at(id)));
}

Value inspect(std::string_view op, const Snapshot &snapshot, const Value &args) {
  Page rows(args);
  if (op == "graph.search") {
    rows.search(snapshot, args);
  } else {
    auto uuid = id(args);
    const auto &node = snapshot.at(uuid);
    if (op == "graph.query")
      return query(snapshot, node, args);
    if (op == "graph.impact")
      return impact(snapshot, uuid, args);
    const auto &edges =
        op == "graph.dependencies" ? node.dependencies : snapshot.incoming(uuid);
    for (auto edge : edges) {
      rows.append([&] {
        auto row = summary(snapshot.at(edge.target)).object();
        row["via"] = name(edge.kind);
        return row;
      });
    }
  }
  return std::move(rows).finish(header(snapshot));
}

Value diff(Store &store, const SessionOptions &options, const Snapshot &base,
           const Snapshot &candidate, const Value &args, DiffDetail level) {
  const bool impact = level != DiffDetail::Changes;
  Engine before(store, base, CacheMode::Inspect), after(store, candidate, CacheMode::Inspect);
  for (auto *engine : {&before, &after})
    registerVerification(*engine, options.target, options.runner, options.solver);
  Page rows(args);
  auto changedIDs = candidate.changesFrom(base);
  auto sensitive = detail::assertionEdits(
      base, candidate, changedIDs, options.cache == CacheMode::Persistent ? &store : nullptr);
  std::set<NodeID> inspect(changedIDs.begin(), changedIDs.end());
  detail::FunctionChanges functions;
  if (impact) {
    functions = detail::functionChanges(candidate, base, changedIDs, true);
    inspect.insert(functions.work.begin(), functions.work.end());
  }
  const bool checkCache = options.cache != CacheMode::Disabled;
  size_t weakened = 0;
  Object objects{{"absent", 0}, {"stale", 0}, {"current", 0}, {"disabled", 0}};
  Object invalidated{{"test", 0}, {"contract", 0}, {"proof", 0}};
  auto established = invalidated;
  auto count = [](Object &fields, std::string_view key) {
    auto &n = fields.at(std::string(key));
    n = n.integer() + 1;
  };
  // Unmodified obligations can still have changed evidence.
  for (auto uuid : candidate.select({NodeKind::Contract, NodeKind::Test, NodeKind::Proof}))
    inspect.insert(uuid);
  for (auto uuid : inspect) {
    auto *old = base.find(uuid), *now = candidate.find(uuid);
    bool isObligation = (old && obligation(old->kind)) || (now && obligation(now->kind));
    bool unit = functions.work.contains(uuid);
    if (same(old, now) && !isObligation && !unit)
      continue;
    auto row = summary(now ? *now : *old).object();
    Array changes;
    bool review = false;
    if (!old || !now) {
      changes.emplace_back(now ? "added" : "removed");
      if (isObligation)
        changes.emplace_back(now ? "obligation_added" : "obligation_removed");
      review = old != nullptr;
    } else {
      if (old->metadata != now->metadata)
        changes.emplace_back("metadata");
      if (old->revision == now->revision && old->expressionIDs != now->expressionIDs)
        changes.emplace_back("expression_ids");
      if (old->revision != now->revision) {
        row["previous"] = old->revision.hex();
        // A UUID can be independently introduced on two branches, or
        // reintroduced after deletion. Compare schemas before reading fields.
        bool differentKind = old->kind != now->kind;
        review = isObligation || differentKind;
        if (differentKind) {
          row["previous_kind"] = name(old->kind);
          changes.emplace_back("kind");
        }
        if (obligation(old->kind) != obligation(now->kind))
          changes.emplace_back(obligation(old->kind) ? "obligation_removed"
                                                     : "obligation_added");
        else if (isObligation)
          changes.emplace_back("obligation_changed");
        if (!differentKind && old->kind == NodeKind::Contract) {
          auto *a = old->payload.find("invariant"), *b = now->payload.find("invariant");
          if ((a && !b) || (!a && b) || (a && b && *a != *b))
            changes.emplace_back("invariant");
          auto *priorCalls = old->payload.find("arena_calls"),
               *nextCalls = now->payload.find("arena_calls");
          if (bool(priorCalls) != bool(nextCalls) ||
              (priorCalls && *priorCalls != *nextCalls))
            changes.emplace_back("arena_calls");
          auto *left = old->payload.find("instance"), *right = now->payload.find("instance");
          if ((left && !right) || (!left && right) || (left && right && *left != *right))
            changes.emplace_back("instance");
        }
        if (!differentKind && old->kind == NodeKind::Function &&
            old->payload.at("body") != now->payload.at("body")) {
          changes.emplace_back("implementation");
          auto delta = assertionChanges(old->payload.at("body"), now->payload.at("body"),
                                        Effects::parse(old->payload.at("effects")).memory);
          if (delta.removed || delta.added) {
            changes.emplace_back("assertions");
            row["assertions_removed"] = delta.removed;
            row["assertions_added"] = delta.added;
            review |= delta.removed > 0;
          }
        }
        for (auto facet : Facets) {
          if (facet == DependencyKind::Implementation ||
              old->fingerprint(facet) == now->fingerprint(facet))
            continue;
          changes.emplace_back(name(facet));
          review = true;
        }
        if (!isObligation && old->kind != NodeKind::Function)
          changes.emplace_back("payload");
        if (old->dependencies != now->dependencies)
          changes.emplace_back("dependencies");
      }
    }
    if (sensitive.contains(uuid)) {
      changes.emplace_back("assertion_dependency");
      review = true;
    }
    review |= exportChanges(old, now, row, changes);
    if (review) {
      ++weakened;
      row["possible_weakening"] = true;
    }
    if (unit) {
      if (functions.callers.contains(uuid))
        changes.emplace_back("call_interface");
      if (functions.layouts.contains(uuid))
        changes.emplace_back("shared_layout");
      if (functions.readers.contains(uuid))
        changes.emplace_back("constant_value");
      Object artifact;
      std::string state = "disabled";
      if (checkCache) {
        if (old && old->kind == NodeKind::Function) {
          auto previous = before.explain("compile", uuid);
          if (previous.record && previous.record->current())
            artifact["previous"] = previous.record->output.hex();
        }
        auto current = after.explain("compile", uuid);
        state = !current.record ? "absent" : current.record->current() ? "current" : "stale";
        if (state == "current")
          artifact["object"] = current.record->output.hex();
      }
      artifact["cache_status"] = state;
      count(objects, state);
      row["compile"] = std::move(artifact);
    }
    if (isObligation && checkCache) {
      auto previous = cachedEvidence(before, uuid), current = cachedEvidence(after, uuid);
      if (previous && (!current || previous->key != current->key)) {
        count(invalidated, name(previous->kind));
        changes.emplace_back("evidence_invalidated");
        row["previous_evidence"] = evidenceSummary(*previous);
      }
      if (current && (!previous || previous->key != current->key)) {
        count(established, name(current->kind));
        changes.emplace_back("evidence_established");
        row["evidence"] = evidenceSummary(*current);
      }
    }
    if (!changes.empty()) {
      row["changes"] = std::move(changes);
      rows.append([&] { return std::move(row); });
    }
  }
  auto fields = header(candidate);
  fields["base"] = base.id();
  if (impact) {
    Object summary{{"bindings", changedIDs.size()},
                   {"compile_candidates", functions.work.size()},
                   {"removed_functions", functions.removed.size()},
                   {"objects", std::move(objects)},
                   {"cache_checked", checkCache},
                   {"possible_weakenings", weakened}};
    if (checkCache) {
      summary["evidence_invalidated"] = std::move(invalidated);
      summary["evidence_established"] = std::move(established);
    }
    fields["impact"] = std::move(summary);
    fields["target"] = options.target.triple;
    fields["optimization"] = options.target.optimization;
    if (level == DiffDetail::Refactor) {
      fields["change_count"] = changedIDs.size();
      fields["affected"] =
          structural::affected(base, candidate, args, changedIDs, &functions.work);
    }
  }
  return std::move(rows).finish(std::move(fields));
}
} // namespace graphc::api
