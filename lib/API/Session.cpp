#include "Internal.h"
#include <algorithm>

namespace graphc {
namespace api {
namespace {
Value compile(Engine &engine, const SessionOptions &options, const Value &args) {
  auto emit = text(args, "emit", "object");
  bool verbose = flag(args, "verbose");
  if (emit != "object") {
    if (emit != "mlir" && emit != "llvm_ir")
      throw Error("emit", "expected object, mlir or llvm_ir");
    auto subject = id(args);
    auto result = engine.run(emit, subject);
    if (result.bytes.size() > 512 * 1024)
      throw Error("limit", "IR exceeds the response limit");
    return Object{{"id", subject.str()},
                  {"format", emit},
                  {"ir", std::move(result.bytes)},
                  {"digest", result.output.hex()},
                  {"stats", statistics(engine, verbose)}};
  }
  std::set<NodeID> units;
  if (args.find("id")) {
    std::vector<NodeID> work{id(args)};
    for (size_t i = 0; i < work.size(); ++i) {
      auto unit = work[i];
      if (!units.insert(unit).second)
        continue;
      for (auto edge : engine.view().at(unit).dependencies)
        if (edge.kind == DependencyKind::Implementation)
          work.push_back(edge.target);
    }
  } else {
    for (auto &[uuid, node] : engine.view().nodes())
      if (node->kind == NodeKind::Function)
        units.insert(uuid);
  }
  std::vector<QueryRequest> requests;
  for (auto unit : units)
    requests.push_back({"compile", unit});
  auto objects = engine.runMany(requests, options.jobs);
  Array results;
  for (size_t i = 0; i < requests.size(); ++i) {
    auto unit = requests[i].id;
    const auto &object = objects[i].get();
    results.emplace_back(Object{
        {"id", unit.str()}, {"object", object.output.hex()}, {"size", object.bytes.size()}});
  }
  return paginate(std::move(results), args,
                  {{"target", options.target.triple},
                   {"snapshot", engine.view().digest().hex()},
                   {"stats", statistics(engine, verbose)},
                   {"persisted", engine.cacheMode() == CacheMode::Persistent}});
}
} // namespace

void boundReport(Object &result, const Value &args) {
  for (std::string key : {"results", "diagnostics"}) {
    auto &list = std::get<Array>(result.at(key).data);
    auto page = paginate(std::move(list), args);
    result[key] = page.at("items");
    if (auto *next = page.find("next"))
      result["next_" + key] = *next;
  }
}

Value run(Engine &engine, const SessionOptions &options, std::string_view op,
          const Value &args) {
  registerVerification(engine, options.target, options.runner, options.solver);
  if (op == "graph.compile")
    return compile(engine, options, args);
  if (op == "graph.execute") {
    auto subject = id(args);
    auto result = options.runner.execute(engine, subject, args.at("args").array());
    engine.event("jit_link");
    return Object{{"id", subject.str()},
                  {"result", std::move(result)},
                  {"stats", statistics(engine, flag(args, "verbose"))}};
  }
  auto required = args.find("policy") ? policy(args.at("policy").string()) : options.policy;
  auto report = verify(engine, required, options.jobs);
  if (op == "graph.verify") {
    auto result = report.value(engine, flag(args, "verbose")).object();
    boundReport(result, args);
    return result;
  }
  Array failures;
  auto filter = args.find("id") ? std::optional<NodeID>(id(args)) : std::nullopt;
  if (filter)
    engine.view().at(*filter);
  for (const auto &entry : report.evidence) {
    if (filter && *filter != entry.subject && *filter != entry.obligation)
      continue;
    if (entry.status == Status::Failed || entry.details.find("counterexample"))
      failures.push_back(entry.value());
  }
  return paginate(std::move(failures), args,
                  {{"verified", report.ok()}, {"stats", statistics(engine)}});
}
} // namespace api

std::unique_ptr<Transaction> &Session::draft(const Value &args) {
  auto it = drafts.find(args.at("tx").string());
  if (it == drafts.end())
    throw Error("transaction", "unknown or expired transaction");
  return it->second;
}

Snapshot Session::view(const Value &args) {
  if (args.find("tx"))
    return draft(args)->preview();
  if (auto *number = args.find("snapshot"))
    return store.snapshot(number->integer());
  return store.head(api::text(args, "branch", "main"));
}

Value Session::call(std::string_view op, const Value &args) {
  api::validate(op, args);
  if (op == "graph.begin") {
    if (drafts.size() >= 16)
      throw Error("limit", "at most 16 open transactions");
    auto branch = api::text(args, "branch", "main");
    auto tx = std::make_unique<Transaction>(store.begin(branch));
    auto token = NodeID::random().str();
    Object result{{"tx", token},
                  {"branch", branch},
                  {"base", tx->base().id()},
                  {"snapshot", tx->base().digest().hex()},
                  {"policy", name(options.policy)}};
    drafts.emplace(token, std::move(tx));
    return result;
  }
  if (op == "graph.abort") {
    draft(args);
    drafts.erase(args.at("tx").string());
    return Object{{"aborted", true}};
  }
  if (op == "graph.create" || op == "graph.mutate" || op == "graph.add_test" ||
      op == "graph.remove" || op == "graph.batch")
    return edit(op, args);
  if (op == "graph.commit")
    return publish(args);
  if (op == "graph.merge")
    return merge(args);
  if (op == "graph.history") {
    Array entries;
    for (auto number : store.history(api::text(args, "branch", "main")))
      entries.emplace_back(number);
    return api::paginate(std::move(entries), args);
  }
  auto snapshot = view(args);
  if (op == "graph.branch") {
    auto &branch = args.at("name").string();
    store.branch(branch, snapshot.id());
    return Object{
        {"branch", branch}, {"commit", snapshot.id()}, {"snapshot", snapshot.digest().hex()}};
  }
  if (op == "graph.diff") {
    if (!args.find("from") && !args.find("tx"))
      throw Error("diff", "specify a from snapshot or a transaction");
    auto base =
        args.find("from") ? store.snapshot(args.at("from").integer()) : draft(args)->base();
    return api::diff(store, options, base, snapshot, args);
  }
  if (op == "graph.compile" || op == "graph.execute" || op == "graph.verify" ||
      op == "graph.counterexamples") {
    Engine engine(store, snapshot, options.cache);
    return api::run(engine, options, op, args);
  }
  return api::inspect(op, snapshot, args);
}
} // namespace graphc
