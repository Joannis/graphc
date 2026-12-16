#include "Program.h"
#include "graphc/API/JSON.h"
#include "graphc/API/Session.h"
#include <charconv>
#include <chrono>
#include <iostream>
#include <sys/resource.h>

namespace graphc::benchmark {
namespace {
using Clock = std::chrono::steady_clock;
struct Timer {
  Clock::time_point start = Clock::now();
  int64_t nanos() const {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
  }
};

struct WorkingDirectory {
  std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("graphc-bench-" + NodeID::random().str());
  std::string file = (root / "store.sqlite").string();
  WorkingDirectory() {
    if (!std::filesystem::create_directory(root))
      throw Error("benchmark", "cannot create work directory");
  }
  ~WorkingDirectory() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }
  uint64_t bytes() const {
    uint64_t size = 0;
    for (const auto &entry : std::filesystem::directory_iterator(root))
      size += entry.file_size();
    return size;
  }
};

int64_t peakBytes() {
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage))
    throw Error("benchmark", "getrusage failed");
#ifdef __APPLE__
  return usage.ru_maxrss;
#else
  return usage.ru_maxrss * 1024;
#endif
}

unsigned number(std::string_view text) {
  unsigned n = 0;
  auto end = text.data() + text.size();
  auto parsed = std::from_chars(text.data(), end, n);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    throw Error("benchmark", "expected a positive integer");
  return n;
}
void require(bool ok, std::string_view message) {
  if (!ok)
    throw Error("benchmark", std::string(message));
}

struct Measurement {
  Value compilation, verification;
  std::vector<Digest> objects;
  Array evidence;
  int64_t compileNs, verifyNs;
  int64_t proofs;

  Value metrics() const {
    return Object{{"compile_ns", compileNs},
                  {"compile", compilation},
                  {"verify_ns", verifyNs},
                  {"verify", verification},
                  {"proofs_executed", proofs}};
  }
  void compare(const Measurement &fresh) const {
    require(objects == fresh.objects, "native objects differ from fresh recomputation");
    require(evidence == fresh.evidence, "verification differs from fresh recomputation");
  }
  void checkCounts(std::string_view phase, const Program &program) const {
    bool cold = phase == "cold", warm = phase == "warm", test = phase == "test_only";
    auto compiled = compilation.at("compilation_executions").integer();
    auto tests = verification.at("test_executions").integer();
    auto functions = static_cast<int64_t>(program.functions.size());
    auto subjects = static_cast<int64_t>(program.subjects());
    auto affected = program.shape == "fanout" ? subjects : 2;
    require(compiled == (cold ? functions : (warm || test ? 0 : 1)),
            "unexpected number of compiled units");
    require(tests == (cold   ? subjects
                      : warm ? 0
                      : test ? 1
                             : affected),
            "unexpected affected tests");
    require(proofs == (cold ? subjects : (warm || test ? 0 : 1)),
            "unexpected affected proofs");
    if (warm)
      require(!compilation.at("query_executions").integer() &&
                  !verification.at("query_executions").integer(),
              "a warm build executed work");
  }
};

struct Trial {
  const Program &program;
  unsigned jobs;
  Target target;
  Runner runner;
  bool structural;
  WorkingDirectory work;
  std::map<NodeID, Digest> previous;
  std::optional<Measurement> baseline;

  Trial(const Program &program, unsigned jobs, const char *argv0, bool structural)
      : program(program), jobs(jobs), target(Target::native()),
        runner(Runner::sibling(argv0)), structural(structural) {
    if (!jobs || jobs > Engine::MaxJobs)
      throw Error("benchmark", "invalid worker count");
  }

  Measurement measure(Store &store, Snapshot snapshot, CacheMode mode) {
    Measurement m;
    {
      Engine engine(store, snapshot, mode);
      registerCompiler(engine, target);
      auto requests = program.requests("compile");
      Timer timer;
      auto objects = engine.runMany(requests, jobs);
      m.compileNs = timer.nanos();
      for (const auto &outcome : objects)
        m.objects.push_back(outcome.get().output);
      m.compilation = statistics(engine);
      auto &compiled = engine.stats("compile").executedNodes;
      if (mode == CacheMode::Persistent && compiled.size() == 1)
        require(compiled.front() == program.leaf, "unrelated unit was recompiled");
    }
    {
      // A fresh engine validates the disk cache. This is the first evaluation
      // of the obligations in the cold phase. Compilation precedes verification.
      Engine engine(store, snapshot, mode);
      registerVerification(engine, target, runner);
      Timer timer;
      auto report =
          verify(engine, program.perFunction ? Policy::Critical : Policy::Default, jobs);
      m.verifyNs = timer.nanos();
      if (!report.ok())
        throw Error("benchmark", json(report.value(engine)));
      require(report.checked == program.functions.size() &&
                  report.evidence.size() == 2 * program.subjects(),
              "verification skipped a function or obligation");
      for (const auto &entry : report.evidence)
        m.evidence.push_back(entry.value());
      m.verification = statistics(engine);
      m.proofs = engine.stats("verify_contract").executions;
      if (mode == CacheMode::Persistent && m.proofs == 1)
        require(engine.stats("verify_contract").executedNodes.front() == program.guarantee,
                "dependent proof unexpectedly recomputed");
      auto &tests = engine.stats("run_test").executedNodes;
      if (mode == CacheMode::Persistent && tests.size() <= 2)
        for (auto id : tests)
          require(id == program.unit || (tests.size() == 2 && id == program.integration),
                  "unrelated test was run");
    }
    return m;
  }

  void queryMeasurements(Object &row, std::string_view phase, Store &store,
                         Snapshot snapshot) {
    auto actual = measure(store, snapshot, CacheMode::Persistent);
    actual.checkCounts(phase, program);
    row["incremental"] = actual.metrics();
    // A cold and a warm trial use the identical snapshot. Retain the former's
    // independent check, including every object digest and every evidence key.
    if (phase != "warm") {
      baseline = measure(store, snapshot, CacheMode::Disabled);
      row["disabled"] = baseline->metrics();
    }
    actual.compare(*baseline);
    row["matches_disabled"] = true;
    if (phase == "warm") {
      Engine lookup(store, snapshot, CacheMode::LookupOnly);
      registerSemantics(lookup);
      auto requests = program.requests("type_check");
      Timer timer;
      auto results = lookup.runMany(requests, jobs);
      row["lookup_ns"] = timer.nanos();
      for (const auto &result : results)
        result.get();
      auto &stats = lookup.stats("type_check");
      require(stats.reused == program.functions.size(), "incomplete lookup");
      row["lookup_count"] = stats.reused;
    }
  }

  void phase(std::string_view name) {
    Object row{{"format", 1},
               {"phase", name},
               {"nodes", program.size()},
               {"functions", program.functions.size()},
               {"shape", program.shape},
               {"jobs", jobs},
               {"target", target.triple},
               {"workload", structural            ? "graph"
                            : program.perFunction ? "evidence"
                                                  : "pipeline"}};
    if (program.perFunction)
      row["obligations"] = 2 * program.subjects();
    if (name != "warm") {
      Timer timer;
      {
        Store store(work.file);
        auto tx = store.begin();
        if (name == "cold")
          program.create(tx);
        else
          program.mutate(tx, name);
        tx.commit();
      }
      row["write_ns"] = timer.nanos();
    }
    {
      Timer load;
      Store store(work.file);
      auto snapshot = store.head();
      row["load_ns"] = load.nanos();
      require(snapshot.nodes().size() == program.size(), "wrong graph size");
      row["snapshot"] = snapshot.digest().hex();
      Timer resolve;
      auto groups = snapshot.resolved();
      row["resolve_ns"] = resolve.nanos();
      Timer indexed;
      auto edges = store.dependents(snapshot.id(), program.leaf);
      row["reverse_ns"] = indexed.nanos();
      row["direct_dependents"] = edges.size();
      require(edges == snapshot.dependents(program.leaf),
              "reverse edge index disagrees with scan");
      if (!previous.empty()) {
        size_t changed = 0;
        for (auto &[id, digest] : groups)
          changed += previous.at(id) != digest;
        row["resolved_changes"] = changed;
        if (name == "warm" || name == "test_only")
          require(changed == (name == "warm" ? 0u : 1u),
                  "unexpected transitive invalidation");
      }
      previous = std::move(groups);
      if (!structural)
        queryMeasurements(row, name, store, snapshot);
    }
    row["store_bytes"] = work.bytes();
    row["peak_rss_bytes"] = peakBytes();
    std::cout << json(std::move(row)) << std::endl;
  }

  void authoring() {
    {
      Store store(work.file);
      auto tx = store.begin();
      program.create(tx);
      tx.commit();
    }
    Store store(work.file);
    Session api(store, {runner});
    Object times;
    auto measure = [&](std::string label, std::string op, Object args) {
      Timer timer;
      auto response = api.call("graph." + op, std::move(args));
      times[label] = timer.nanos();
      return response;
    };
    auto subject = program.leaf.str();
    auto search = measure("open_search", "search", {{"kind", "function"}, {"limit", 5}});
    require(search.at("items").array().size() == 5 &&
                search.at("total").integer() ==
                    static_cast<int64_t>(program.functions.size()),
            "wrong search page");
    measure("search", "search", {{"kind", "function"}, {"limit", 5}});
    auto get = Object{{"id", subject}, {"fields", Array{"interface", "obligations"}}};
    auto item = measure("query", "query", get);
    require(item.at("obligations").array().size() == 2, "wrong associations");
    measure("repeat_query", "query", get);
    measure("reverse", "dependents", {{"id", subject}, {"limit", 5}});
    auto impact = measure("impact", "impact", {{"id", subject}, {"limit", 5}});
    auto tx = measure("begin", "begin", {}).at("tx");
    measure("mutation", "mutate",
            {{"tx", tx}, {"id", subject}, {"body", Array{"sub", Array{"arg", 0}, -1}}});
    auto draft = measure("draft_query", "query",
                         {{"tx", tx}, {"id", subject}, {"fields", Array{"body"}}});
    auto repeat = measure("repeat_draft", "query",
                          {{"tx", tx}, {"id", subject}, {"fields", Array{"body"}}});
    require(draft == repeat && draft.at("revision") != item.at("revision"), "stale draft");
    auto diff = measure("diff", "diff", {{"tx", tx}});
    require(diff.at("total").integer() == 1, "unexpected diff");
    api.call("graph.abort", Object{{"tx", tx}});
    require(api.call("graph.query", get) == item, "aborted edit became visible");
    std::cout << json(Object{{"format", 1},
                             {"workload", "authoring"},
                             {"shape", program.shape},
                             {"nodes", program.size()},
                             {"timings_ns", std::move(times)},
                             {"impact", impact.at("total")},
                             {"peak_rss_bytes", peakBytes()}})
              << std::endl;
  }
};

int run(int argc, char **argv) {
  if ((argc == 5 || (argc == 6 && std::string_view(argv[5]) == "--names")) &&
      std::string_view(argv[1]) == "seed") {
    Program program(number(argv[2]), argv[3]);
    std::filesystem::path destination(argv[4]);
    if (!std::filesystem::create_directory(destination))
      throw Error("benchmark", "the output directory must be new");
    Store store((destination / "program.sqlite").string());
    auto tx = store.begin();
    program.create(tx, argc == 6);
    auto snapshot = tx.commit();
    std::cout << json(Object{{"nodes", snapshot.size()},
                             {"snapshot", snapshot.digest().hex()},
                             {"subject", program.leaf.str()},
                             {"unit", program.unit.str()},
                             {"functions", program.functions.size()}})
              << std::endl;
    return 0;
  }
  if (argc != 5)
    throw Error("usage", "graph-bench N SHAPE JOBS graph|pipeline|authoring|evidence");
  std::string_view mode(argv[4]);
  require(mode == "graph" || mode == "pipeline" || mode == "authoring" || mode == "evidence",
          "unknown workload");
  Program program(number(argv[1]), argv[2], mode == "evidence");
  Trial trial(program, number(argv[3]), argv[0], mode == "graph");
  if (mode == "authoring") {
    trial.authoring();
    return 0;
  }
  trial.phase("cold");
  trial.phase("warm");
  trial.phase(program.shape == "fanout" ? "high_fanout" : "leaf");
  trial.phase("contract_preserving");
  trial.phase("test_only");
  return 0;
}
} // namespace
} // namespace graphc::benchmark

int main(int argc, char **argv) {
  try {
    return graphc::benchmark::run(argc, argv);
  } catch (const std::exception &error) {
    std::cerr << "graph-bench: " << error.what() << '\n';
    return 1;
  }
}
