#include "graphc/Query/Query.h"
#include "Cache.h"
#include "Parallel.h"
#include <chrono>
#include <limits>

namespace graphc {
namespace {
struct ActiveFrame {
  std::set<Digest> &active;
  Digest key;
  ~ActiveFrame() { active.erase(key); }
};

using Clock = std::chrono::steady_clock;
} // namespace

void InvocationControl::check() const {
  if (cancel && cancel->load(std::memory_order_relaxed))
    throw Error("cancelled", "verification request cancelled");
  if (deadline != Clock::time_point::max() && Clock::now() >= deadline)
    throw Error("timeout", "verification deadline elapsed");
}

const InvocationControl &Context::invocation() const { return engine.invocation(); }
void Context::event(std::string_view event, uint64_t count) { engine.event(event, count); }
uint64_t Engine::events(std::string_view event) const {
  auto it = eventsByName.find(event);
  return it == eventsByName.end() ? 0 : it->second;
}

const Node &Context::require(NodeID id) {
  if (auto *node = engine.snapshot.find(id))
    return *node;
  // A body might recover from a missing input. The absence is a real read.
  trace.emplace_back(Array{"exists", id.str(), false});
  throw Error("missing_node", "unknown node", id.str());
}

SemanticRead Context::read(NodeID id) {
  const auto &node = require(id);
  trace.emplace_back(
      Array{"facet", id.str(), name(DependencyKind::Implementation), node.revision.hex()});
  return {node.kind, node.payload, node.dependencies, node.revision};
}
bool Context::exists(NodeID id) {
  bool present = engine.snapshot.revisionOf(id).has_value();
  trace.emplace_back(Array{"exists", id.str(), present});
  return present;
}
NodeKind Context::kind(NodeID id) {
  auto k = require(id).kind;
  trace.emplace_back(Array{"kind", id.str(), name(k)});
  return k;
}
Value Context::facet(NodeID id, DependencyKind kind) {
  const auto &node = require(id);
  trace.emplace_back(Array{"facet", id.str(), name(kind), node.fingerprint(kind).hex()});
  return node.projection(kind);
}
Digest Context::resolved(NodeID id) {
  require(id);
  auto digest = engine.resolved(id);
  trace.emplace_back(Array{"resolved", id.str(), digest.hex()});
  return digest;
}
std::string Context::query(std::string_view name, NodeID id, const Value &parameters) {
  try {
    QueryResult result;
    if (probe && probe->request.name == name && probe->request.id == id &&
        probe->request.parameters == parameters) {
      auto child = std::move(probe);
      if (child->observation.failure)
        std::rethrow_exception(child->observation.failure);
      result = std::move(child->observation.result);
    } else {
      result = engine.run(name, id, parameters);
    }
    trace.emplace_back(Array{"query", id.str(), name, parameters, result.output.hex()});
    reusable &= result.reusable;
    return std::move(result.bytes);
  } catch (...) {
    // A failed child has no output fingerprint to validate on the next run.
    nonReusable();
    throw;
  }
}

void Engine::define(std::string name, std::string version, Value environment,
                    QueryBody body) {
  if (started || name.empty() || version.empty() || !body || definitions.contains(name))
    throw Error("query_definition", "invalid, duplicate or late query definition: " + name);
  counters.try_emplace(name);
  definitions.emplace(std::move(name), Definition{std::move(version), std::move(environment),
                                                  std::move(body)});
}

const QueryStats &Engine::stats(std::string_view name) const {
  auto it = counters.find(name);
  if (it == counters.end())
    throw Error("unknown_query", std::string(name));
  return it->second;
}

Digest Engine::resolved(NodeID id) {
  snapshot.at(id);
  if (batch)
    return batch->resolved(id);
  if (!groups)
    groups = snapshot.resolved();
  return groups->at(id);
}

// During one read-only traversal the snapshot, definitions and observed
// inputs are fixed. A missing child is often referenced by every historical
// version of its parent. Without remembering the miss, replay can grow
// exponentially with the depth of a stale chain. Never carry negative
// observations into the next top-level request or an executing query.
struct Engine::Validation {
  std::set<Digest> missing;
  bool stable = true;
};

size_t Engine::matchingPrefix(const Array &trace, Context &context, Validation *validation) {
  size_t matched = 0;
  for (const auto &read : trace) {
    control.check();
    const auto &fields = read.array();
    if (fields.size() < 3)
      throw Error("corrupt", "invalid query dependency");
    const auto &type = fields[0].string();
    auto id = NodeID::parse(fields[1].string());
    if (type == "exists" && fields.size() == 3) {
      if (snapshot.revisionOf(id).has_value() != fields[2].boolean())
        return matched;
    } else if (type == "kind" && fields.size() == 3) {
      auto *node = snapshot.find(id);
      if (!node || name(node->kind) != fields[2].string())
        return matched;
    } else if (type == "facet" && fields.size() == 4) {
      auto kind = dependencyKind(fields[2].string());
      if (kind == DependencyKind::Implementation) {
        auto revision = snapshot.revisionOf(id);
        if (!revision || revision->hex() != fields[3].string())
          return matched;
      } else {
        auto *node = snapshot.find(id);
        if (!node || node->fingerprint(kind).hex() != fields[3].string())
          return matched;
      }
    } else if (type == "resolved" && fields.size() == 3) {
      if (!snapshot.find(id) || resolved(id).hex() != fields[2].string())
        return matched;
    } else if (type == "query" && fields.size() == 5) {
      // Only a child's observable output propagates. A changed implementation
      // or environment forces the child to run before we can compare outputs.
      if (!definitions.contains(fields[2].string()))
        return matched;
      auto observe = [&](QueryOutcome observation) {
        // Retrying a failed child at each level of a previously green
        // chain doubles the work at each step. Forward this observation
        // once to the body about to run, never to the shared memo.
        if (mode == CacheMode::Persistent)
          context.probe = std::make_unique<Context::Probe>(
              QueryRequest{fields[2].string(), id, fields[3]}, std::move(observation));
      };
      try {
        // A consumer observes an output fingerprint. Even in signing mode,
        // an already validated child need not be reloaded for every caller.
        auto child = evaluate(fields[2].string(), id, fields[3], false, nullptr, validation);
        if (!child.reusable) {
          observe({std::move(child), {}});
          return matched;
        }
        if (child.output.hex() != fields[4].string())
          return matched;
      } catch (const Error &error) {
        control.check();
        // A body may recover from a child failure. Re-evaluate the parent to
        // observe its current control flow. Never hide a store integrity error.
        if (error.code == "corrupt" || error.code == "database" ||
            error.code == "nondeterminism" || error.code == "missing_blob")
          throw;
        // A cycle or depth limit depends on the active path. Its failure
        // cannot establish absence for this key or any enclosing query.
        if (validation && error.code != "cache_miss")
          validation->stable = false;
        observe({{}, std::current_exception()});
        return matched;
      } catch (...) {
        // Native clients may use their own exception types. Keep their
        // recovery paths consistent with cache-disabled evaluation.
        if (validation)
          validation->stable = false;
        observe({{}, std::current_exception()});
        return matched;
      }
    } else {
      throw Error("corrupt", "unknown query dependency");
    }
    ++matched;
  }
  return matched;
}

QueryResult Engine::run(std::string_view name, NodeID id, const Value &parameters) {
  if (!readOnly())
    return evaluate(name, id, parameters, true);
  Validation validation;
  return evaluate(name, id, parameters, true, nullptr, &validation);
}

QueryInspection Engine::explain(std::string_view name, NodeID id, const Value &parameters) {
  if (!readOnly() || batch || !active.empty())
    throw Error("cache_mode", "query inspection requires an idle read-only engine");
  QueryInspection inspection;
  try {
    Validation validation;
    evaluate(name, id, parameters, false, &inspection, &validation);
  } catch (const Error &error) {
    if (error.code != "cache_miss")
      throw;
  }
  return inspection;
}

QueryResult Engine::evaluate(std::string_view name, NodeID id, const Value &parameters,
                             bool needBytes, QueryInspection *inspection,
                             Validation *validation) {
  control.check();
  started = true;
  auto it = definitions.find(name);
  if (it == definitions.end())
    throw Error("unknown_query", std::string(name), id.str());
  const auto &definition = it->second;
  auto &stats = counters.at(it->first);
  auto identity = encode(
      Array{1, name, definition.version, id.str(), parameters, definition.environment});
  auto key = hash("query", identity);
  if (inspection)
    *inspection = {key, definition.version, definition.environment, {}};
  auto reuse = [&](MemoEntry entry) {
    ++stats.memoryHits;
    if (needBytes && !entry.loaded) {
      entry.result.bytes = store.blob(entry.result.output);
      ++stats.blobReads;
      remember(entry.result);
    }
    return std::move(entry.result);
  };
  std::optional<Batch::Lease> lease;
  if (batch && &batch->parent != this && mode != CacheMode::Disabled) {
    lease.emplace(*batch, *this, key, id, needBytes);
    if (lease->cached)
      return reuse(std::move(*lease->cached));
  } else if (auto hit = memo.find(key); !inspection && hit != memo.end()) {
    return reuse(hit->second.copyFor(needBytes));
  }
  if (validation && validation->missing.contains(key))
    throw Error("cache_miss", "no matching query result", id.str());
  if (active.size() >= MaxActiveQueries || !active.insert(key).second)
    throw Error("query_cycle", "cyclic or excessively deep query: " + std::string(name),
                id.str());
  ActiveFrame frame{active, key};
  Cache cache(store);
  std::optional<Digest> previous;
  Context context(*this);
  if (mode != CacheMode::Disabled) {
    // Older versions matter on branch changes and after reverting an edit.
    int64_t before = std::numeric_limits<int64_t>::max();
    while (true) {
      auto candidates = cache.load(key, identity, before);
      if (candidates.empty())
        break;
      for (const auto &candidate : candidates) {
        if (!previous)
          previous = candidate.output;
        ++stats.validations;
        auto trace = decode(candidate.trace);
        auto matched = matchingPrefix(trace.array(), context, validation);
        bool valid = matched == trace.array().size();
        // A historical match supersedes an earlier mismatch on a revert.
        // Keep only the newest candidate when every trace is stale.
        if (inspection && (valid || !inspection->record))
          inspection->record =
              cache.describe(key, candidate, std::get<Array>(std::move(trace.data)), matched);
        if (valid) {
          QueryResult result{key, candidate.inputs, candidate.output, {}, true};
          // Validate every selected output for signing on its first lookup,
          // including intermediate results. Only consumers requesting the
          // bytes need to reload a memoized result after payload eviction.
          bool load = needBytes || mode == CacheMode::LookupOnly;
          if (load) {
            result.bytes = store.blob(candidate.output);
            ++stats.blobReads;
          } else {
            ++stats.fingerprintHits;
          }
          ++stats.reused;
          remember(result, load);
          return result;
        }
        if (context.probe)
          break;
      }
      before = candidates.back().seq;
      if (context.probe || candidates.size() < 16)
        break;
    }
  }
  if (readOnly()) {
    if (validation && validation->stable && active.size() > 1)
      validation->missing.insert(key);
    throw Error("cache_miss", "no matching query result", id.str());
  }
  ++stats.executions;
  stats.executedNodes.push_back(id);
  auto start = Clock::now();
  try {
    auto bytes = definition.body(context, id, parameters);
    control.check();
    auto nanos =
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    stats.durationNanos += nanos;
    auto trace = encode(std::move(context.trace));
    QueryResult result{key, hash("inputs", trace), hash("blob", bytes), std::move(bytes),
                       context.reusable};
    if (previous) {
      if (*previous == result.output)
        ++stats.unchangedOutputs;
      else
        ++stats.changedOutputs;
    }
    if (mode == CacheMode::Persistent && context.reusable) {
      if (batch)
        batch->record({result, std::move(identity), std::move(trace), nanos});
      else {
        cache.record(result, identity, trace, nanos);
        remember(result);
      }
    }
    return result;
  } catch (...) {
    ++stats.failures;
    throw;
  }
}

} // namespace graphc
