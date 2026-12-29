#include "graphc/Runtime/Runner.h"
#include "../Semantics/Sites.h"
#include "Broker.h"
#include "HostObject.h"
#include "Reply.h"
#include "Stream.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Semantics/Storage.h"
#include "graphc/Semantics/Tasks.h"
#include <array>
#include <llvm/ADT/SmallVector.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/TargetParser/Host.h>
#include <mutex>
#include <set>

namespace graphc {
struct Runner::TestTemplates {
  static constexpr size_t Limit = 8, MaxActivations = 128;
  struct Entry {
    Digest key{};
    bool active = false;
    size_t activations = 0;
    std::unique_ptr<detail::WorkerTemplate> worker;
  };
  std::mutex mutex;
  std::array<Entry, Limit> cache;

  class Lease {
  public:
    Lease(TestTemplates &pool, Digest key) : pool(pool) {
      std::unique_ptr<detail::WorkerTemplate> retired;
      std::lock_guard lock(pool.mutex);
      auto find = [&](auto predicate) {
        return std::ranges::find_if(
            pool.cache, [&](const Entry &item) { return !item.active && predicate(item); });
      };
      auto slot = find([&](const Entry &item) { return item.worker && item.key == key; });
      if (slot == pool.cache.end())
        slot = find([](const Entry &item) { return !item.worker; });
      if (slot == pool.cache.end())
        slot = find([](const Entry &) { return true; });
      if (slot != pool.cache.end()) {
        entry = &*slot;
        entry->active = true;
        if (entry->key != key) {
          retired = std::move(entry->worker);
          entry->key = key;
          entry->activations = 0;
        }
      }
    }
    Lease(const Lease &) = delete;
    ~Lease() {
      if (entry) {
        if (!reusable)
          entry->worker.reset();
        std::lock_guard lock(pool.mutex);
        entry->active = false;
      }
    }
    Entry *entry = nullptr;
    bool reusable = false;

  private:
    TestTemplates &pool;
  };
};

std::shared_ptr<Runner::TestTemplates> Runner::testTemplates() {
  return std::make_shared<TestTemplates>();
}

namespace {
using namespace std::chrono;
using namespace protocol;

llvm::SmallVector<Runner::Row, 1> borrowRows(NodeID subject, std::span<const Array> cases) {
  if (cases.size() > MaxCases)
    throw Error("limit", "worker requires 1..256 cases", subject.str());
  return {cases.begin(), cases.end()};
}

// Only static words and zero placeholders enter the ordinary argument frame.
// Each descriptor is created from checked data inside the worker.
struct Arguments {
  Array inputs, lengths;
  std::vector<CollectionUsage> imported;
  Value memory;
  std::vector<std::string> transfers;

  Arguments(const Signature &sig, std::span<const Runner::Row> cases, size_t budget) {
    if (budget > MaxMemoryBytes)
      throw Error("limit", "memory budget exceeds 128 MiB");
    size_t transferred = 0;
    for (const Array &args : cases) {
      if (args.size() != sig.parameters.size())
        throw Error("arity", "wrong number of arguments");
      Array words, row;
      CollectionUsage cost;
      for (size_t i = 0; i < args.size(); ++i) {
        const auto &type = sig.parameters[i];
        try {
          if (type.collection()) {
            auto encoded = type.encodeCollection(args[i], &cost);
            if (encoded.size() > MaxCollectionBytes - transferred)
              throw Error("limit", "combined collection arguments exceed 16 MiB");
            row.emplace_back(encoded.size());
            transferred += encoded.size();
            transfers.push_back(std::move(encoded));
            words.resize(words.size() + type.width(), Value(0));
          } else {
            if (type == Type::I64 || type == Type::Bool)
              type.validate(args[i]);
            for (auto word : type.flatten(args[i]))
              words.emplace_back(word);
          }
        } catch (const Error &e) {
          throw Error(e.code == "limit" ? "limit" : "type",
                      "argument " + std::to_string(i) + ": " + e.what());
        }
      }
      inputs.emplace_back(std::move(words));
      if (sig.effects.memory) {
        imported.push_back(cost);
        lengths.emplace_back(std::move(row));
      }
    }
    if (!sig.effects.memory)
      return;
    Array params;
    size_t slot = 0;
    for (const auto &type : sig.parameters) {
      if (type.collection())
        params.emplace_back(Object{{"slot", slot},
                                   {"format", type.storageFormat()},
                                   {"mode", type.owner()                      ? "move"
                                            : type.kind() == Type::Kind::View ? "view"
                                                                              : "mut"}});
      slot += type.width();
    }
    memory =
        Object{{"budget", budget},
               {"params", std::move(params)},
               {"lengths", std::move(lengths)},
               {"result", sig.result.owner() ? Value(sig.result.storageFormat()) : Value{}}};
  }
};

struct Measurement {
  size_t repetitions;
  size_t phase = 0;
  steady_clock::time_point start{};
  std::vector<uint64_t> samples{};

  std::optional<std::string> accept(std::string_view bytes) {
    auto now = steady_clock::now();
    constexpr std::string_view stamp = GRAPHC_WORKER_VERSION;
    if (!bytes.starts_with(ProfileMagic) || phase > ProfileSamples)
      throw Error("worker", "unexpected profiling barrier");
    bytes.remove_prefix(ProfileMagic.size());
    if (bytes.size() < stamp.size() + 1)
      return std::nullopt;
    if (bytes.size() != stamp.size() + 1 || !bytes.starts_with(stamp) ||
        static_cast<unsigned char>(bytes.back()) != phase)
      throw Error("worker", "bad profiling barrier or implementation");
    if (phase++)
      samples.push_back(duration_cast<nanoseconds>(now - start).count());
    start = steady_clock::now();
    return std::string(ProfileMagic);
  }
};

std::string prefix(std::string_view header) {
  std::string bytes;
  for (int shift : {24, 16, 8, 0})
    bytes.push_back(static_cast<char>((header.size() >> shift) & 255));
  return bytes;
}

// Only the checked link closure crosses this control channel. The fixture
// and case header go directly to a single-use child over a different socket.
template <class Parse>
std::optional<Array>
runTemplate(Runner::TestTemplates &templates, const Runner &runner, const Signature &sig,
            const Object &fields, std::span<const std::string> objects,
            std::span<const std::string_view> packet, steady_clock::time_point deadline,
            size_t limit, const std::atomic<bool> *cancel, detail::WorkerTimings &timings,
            bool &reused, Parse parse) {
  Object plan{{"version", Version},           {"worker", GRAPHC_WORKER_VERSION},
              {"entry", fields.at("entry")},  {"framed", sig.framed()},
              {"reads", sig.effects.input},   {"writes", sig.effects.output},
              {"memory", sig.effects.memory}, {"sizes", fields.at("sizes")}};
  auto header = encode(plan);
  Array digests;
  for (const auto &bytes : objects)
    digests.emplace_back(hash("blob", bytes).hex());
  const auto key =
      hash("worker-test-template/1",
           encode(Array{hash("test-template-plan", header).hex(),
                        hash("test-template-worker-path", runner.binary.string()).hex(),
                        runner.memoryBytes, runner.timeout.count(), digests}));
  Runner::TestTemplates::Lease lease(templates, key);
  if (!lease.entry)
    return std::nullopt;
  if (!lease.entry->worker) {
    auto frame = prefix(header);
    std::vector<std::string_view> link{frame, header};
    link.insert(link.end(), objects.begin(), objects.end());
    try {
      lease.entry->worker = std::make_unique<detail::WorkerTemplate>(
          runner.binary.string(), GRAPHC_WORKER_VERSION, link, deadline, cancel, timings);
    } catch (const Error &error) {
      if (error.code == "timeout" || error.code == "cancelled")
        throw;
      ++timings.templateFallbacks;
      return std::nullopt;
    }
    lease.entry->activations = 0;
  } else
    reused = true;
  auto activationFields = fields;
  activationFields["sizes"] = Array{};
  header = encode(activationFields);
  auto frame = prefix(header);
  auto parts = packet.first(packet.size() - objects.size());
  std::vector<std::string_view> activation(parts.begin(), parts.end());
  activation[0] = frame;
  activation[1] = header;
  auto response = lease.entry->worker->run(activation, deadline, limit, cancel, timings);
  if (!response)
    return std::nullopt;
  auto keep = ++lease.entry->activations < Runner::TestTemplates::MaxActivations;
  try {
    auto result = parse(*response);
    lease.reusable = keep;
    return result;
  } catch (const GuardFailure &) {
    lease.reusable = keep;
    throw;
  }
}

struct TestExecution {
  Runner::TestTemplates *pool;
  detail::WorkerTimings timings{};
  bool reused = false;
};

template <class Read, class Resolve, class Compile>
Array executeClosure(const Runner &runner, NodeID subject, const Signature &sig,
                     std::span<const Runner::Row> cases, const Input *input,
                     std::vector<std::string> *outputs, ExternalCalls calls,
                     std::vector<MemoryReport> *reports, detail::Broker::Event event,
                     Read read, Resolve signature, Compile compile,
                     detail::StreamExchange *stream = nullptr, Measurement *profile = nullptr,
                     steady_clock::time_point outer = steady_clock::time_point::max(),
                     const std::atomic<bool> *cancel = nullptr, bool grid = false,
                     TestExecution *test = nullptr) {
  if (cases.empty() || cases.size() > (grid ? MaxGrid : MaxCases))
    throw Error("limit",
                grid ? "grid requires 1..8192 lanes" : "worker requires 1..256 cases",
                subject.str());
  if (grid &&
      (profile || stream || sig.effects != Effects{} || !sig.capabilities.empty() ||
       !sig.result.scalar() || sig.parameters.empty() ||
       std::ranges::any_of(sig.parameters, [](const Type &t) { return !t.scalar(); })))
    throw Error("grid", "expected a pure scalar kernel", subject.str());
  if (sig.effects.output && !outputs)
    throw Error("effects", "missing output capture", subject.str());
  if (sig.effects.input != (input != nullptr || stream != nullptr))
    throw Error("effects",
                sig.effects.input
                    ? "missing input snapshot"
                    : "unexpected input for a function without the input effect",
                subject.str());
  Arguments arguments(sig, cases, runner.memoryBytes);
  std::vector<NodeID> work{subject};
  // Payloads belong to the immutable snapshot. Keep the read made at link
  // time so a loop doesn't append a query dependency for every iteration.
  std::map<NodeID, const Value *> linked{{subject, nullptr}};
  std::map<std::pair<NodeID, size_t>, std::string> sites;
  auto resolve = [&](NodeID origin, size_t site) -> std::string {
    auto key = std::pair{origin, site};
    if (auto match = sites.find(key); match != sites.end())
      return match->second;
    auto unit = linked.find(origin);
    if (unit == linked.end() || !unit->second)
      throw Error("worker", "external call outside the linked program");
    try {
      const auto &payload = *unit->second;
      const auto &expr = detail::sourceExpression(payload.at("body"), site).array();
      if (expr.size() >= 2 && expr[0].string() == "external" &&
          payload.at("capabilities").find(expr[1].string()))
        return sites.emplace(key, expr[1].string()).first->second;
    } catch (const Error &) {
    }
    throw Error("worker", "invalid external call site", origin.str());
  };
  auto broker = [&]() {
    try {
      return detail::Broker(sig.capabilities, calls, cases.size(), resolve, event);
    } catch (const Error &e) {
      throw e.atNode(subject.str());
    }
  }();
  Array sizes;
  size_t compiled = 0;
  std::vector<std::string> objects;
  for (size_t i = 0; i < work.size(); ++i) {
    auto id = work[i];
    auto bytes = compile(id);
    if (bytes.empty() || bytes.size() > MaxInput - compiled || work.size() > MaxUnits)
      throw Error("limit", "program exceeds worker limits", subject.str());
    host::requireNative(bytes, id);
    sizes.emplace_back(bytes.size());
    compiled += bytes.size();
    objects.push_back(std::move(bytes));
    const auto &source = read(id);
    linked.at(id) = &source.payload;
    for (auto edge : source.dependencies)
      if (edge.kind == DependencyKind::Implementation &&
          linked.try_emplace(edge.target, nullptr).second)
        work.push_back(edge.target);
  }
  if (!runner.binary.is_absolute() || runner.timeout.count() < 1 ||
      runner.timeout > minutes(1))
    throw Error("worker", "expected an absolute worker path and a timeout of 1..60000 ms");
  Value schedule;
  TaskReply tasks;
  if (auto *declaration = linked.at(subject)->find("tasks")) {
    if (grid)
      throw Error("grid", "task groups cannot run inside a grid", subject.str());
    auto group = TaskGroup::parse(*declaration);
    schedule = group.lower(sig, signature);
    auto &steps = schedule.at("steps").array();
    if (cases.size() > MaxTaskLaunches / steps.size())
      throw Error("limit", "task batch exceeds 256 launches, use smaller batches",
                  subject.str());
    tasks.jobs = steps.size();
    tasks.workers = schedule.at("workers").unsignedInteger();
    for (auto &step : steps)
      tasks.fallible |= step.at("error_width").integer() != 0;
  }
  Object fields{{"version", Version},
                {"tasks", std::move(schedule)},
                {"worker", GRAPHC_WORKER_VERSION},
                {"entry", subject.str()},
                {"framed", sig.framed()},
                {"writes", sig.effects.output},
                {"external", !sig.capabilities.empty()},
                {"stream", stream ? stream->options.chunkBytes : 0},
                {"data", input ? Value(input->bytes().size()) : Value{}},
                {"inputs", sig.inputWidth()},
                {"outputs", sig.result.width()},
                {"cases", std::move(arguments.inputs)},
                {"memory", std::move(arguments.memory)},
                {"sizes", std::move(sizes)}};
  if (grid)
    fields["grid"] = 1;
  if (profile) {
    if (sig.effects != Effects{} || !sig.capabilities.empty() || tasks.jobs || stream)
      throw Error("profile", "expected a pure function without task groups", subject.str());
    if (!profile->repetitions || profile->repetitions > ProfileMaxCalls / cases.size())
      throw Error("limit", "expected 1..1048576 invocations per sample", subject.str());
    fields["profile"] = profile->repetitions;
  }
  auto header = encode(fields);
  if (header.size() > MaxHeader)
    throw Error("limit", "worker header too large", subject.str());
  auto frame = prefix(header);
  std::vector<std::string_view> packet{frame, header};
  packet.reserve(3 + arguments.transfers.size() + objects.size());
  if (input)
    packet.push_back(input->bytes());
  packet.insert(packet.end(), arguments.transfers.begin(), arguments.transfers.end());
  packet.insert(packet.end(), objects.begin(), objects.end());
  Array results;
  std::vector<std::string> captured;
  MemoryReply memory{runner.memoryBytes,
                     sig.result.owner() ? &sig.result : nullptr,
                     {},
                     std::move(arguments.imported)};
  auto locateGuard = [&](GuardFailure &failure) {
    auto origin = NodeID::parse(failure.node);
    auto unit = linked.find(origin);
    if (unit == linked.end() || !unit->second)
      throw Error("worker", "guard refers to a function outside the linked program");
    if (failure.site) {
      try {
        failure.location =
            detail::sourceLocation("body", unit->second->at("body"), failure.site);
      } catch (const Error &) {
        throw Error("worker", "guard refers to an invalid expression", failure.node);
      }
    }
  };
  auto parse = [&](std::string_view response) {
    Array parsed;
    try {
      parsed = parseReply(response, GRAPHC_WORKER_VERSION, cases.size(), sig.result.width(),
                          sig.effects.output ? &captured : nullptr,
                          sig.effects.memory ? &memory : nullptr,
                          tasks.jobs ? &tasks : nullptr, grid);
    } catch (GuardFailure &failure) {
      locateGuard(failure);
      throw;
    }
    if (!memory.collection)
      for (auto &value : parsed) {
        std::vector<int64_t> slots;
        for (const auto &word : value.array())
          slots.push_back(word.integer());
        try {
          value = sig.result.expand(slots);
        } catch (const Error &e) {
          throw Error("worker", e.what(), subject.str());
        }
      }
    return parsed;
  };
  {
    const auto now = steady_clock::now();
    if (outer <= now)
      throw Error("timeout", "execution deadline elapsed before worker start", subject.str());
    auto deadline = std::min(outer, now + runner.timeout);
    detail::OnCall onCall;
    if (profile)
      onCall = [&](std::string_view bytes) { return profile->accept(bytes); };
    else if (stream)
      onCall = [&](std::string_view bytes) { return stream->accept(bytes, deadline); };
    else if (!sig.capabilities.empty())
      onCall = [&](std::string_view bytes) { return broker.accept(bytes, deadline, cancel); };
    std::vector<std::string> command{runner.binary.string()};
    if (profile)
      command.emplace_back("--profile");
    if (grid)
      command.emplace_back("--grid");
    if (test)
      command.emplace_back("--verification-test");
    const auto limit = MaxResponse + (sig.effects.output ? MaxOutputBytes : 0) +
                       (memory.collection ? MaxCollectionBytes : 0);
    std::optional<Array> templated;
    constexpr size_t MaxTemplateObjects = 8 * 1024 * 1024;
    if (test && test->pool && !onCall && !tasks.jobs && !grid &&
        compiled <= MaxTemplateObjects)
      templated = runTemplate(*test->pool, runner, sig, fields, objects, packet, deadline,
                              limit, cancel, test->timings, test->reused, parse);
    if (templated)
      results = std::move(*templated);
    else {
      std::string response;
      try {
        response = detail::supervise(tasks.jobs ? detail::ProcessKind::TaskWorker
                                                : detail::ProcessKind::Worker,
                                     std::move(command), packet, deadline, limit, onCall,
                                     cancel, test ? &test->timings : nullptr);
      } catch (GuardFailure &failure) {
        locateGuard(failure);
        throw;
      }
      results = parse(response);
    }
  }
  if (tasks.jobs) {
    auto count = [&](std::string_view name, size_t n) {
      for (size_t i = 0; i < n; ++i)
        event(name);
    };
    count("task_groups", cases.size());
    count("parallel_groups", tasks.parallel);
    count("tasks_started", tasks.started);
    count("tasks_cancelled", tasks.cancelled);
    count("tasks_skipped", tasks.jobs * cases.size() - tasks.started);
  }
  broker.finish(subject);
  if (outputs)
    *outputs = std::move(captured);
  if (reports)
    *reports = std::move(memory.reports);
  return results;
}
} // namespace

Runner::Prepared Runner::preparePure(Engine &engine, std::span<const NodeID> entries,
                                     ObjectPins &pins) const {
  struct Unit {
    Value payload;
    std::vector<Dependency> dependencies;
    std::string object;
    Signature sig;
  };
  struct Program {
    std::map<NodeID, Unit> units;
    std::set<NodeID> roots;
  };
  auto program = std::make_shared<Program>();
  program->roots.insert(entries.begin(), entries.end());
  std::set<NodeID> pending = program->roots;
  size_t remaining = 32 * 1024 * 1024;
  while (!pending.empty()) {
    auto id = *pending.begin();
    pending.erase(pending.begin());
    if (program->units.contains(id))
      continue;
    if (program->units.size() >= 256)
      throw Error("limit", "prepared program exceeds 256 functions", id.str());
    const auto &node = engine.view().at(id);
    auto sig = readSignature(engine.view(), id, true);
    if (sig.effects != Effects{} || !sig.capabilities.empty() || sig.hasCollections() ||
        node.payload.find("tasks"))
      throw Error("unsupported", "expected pure inline functions without nested task groups",
                  id.str());
    auto compiled = engine.run("compile", id);
    auto size = compiled.bytes.size() + encode(node.payload).size();
    if (size > remaining)
      throw Error("limit", "prepared program exceeds 32 MiB", id.str());
    remaining -= size;
    pins[id] = compiled.output;
    program->units.emplace(
        id, Unit{node.payload, node.dependencies, std::move(compiled.bytes), std::move(sig)});
    for (auto edge : node.dependencies)
      if (edge.kind == DependencyKind::Implementation)
        pending.insert(edge.target);
  }
  return [runner = *this, code = std::shared_ptr<const Program>(program)](
             NodeID id, const Array &args, steady_clock::time_point deadline,
             const std::atomic<bool> &cancel) {
    if (!code->roots.contains(id))
      throw Error("worker", "entry outside prepared program", id.str());
    Runner::Row row(args);
    auto results = executeClosure(
        runner, id, code->units.at(id).sig, {&row, 1}, nullptr, nullptr, {}, nullptr,
        [](std::string_view) {}, [&](NodeID n) -> const Unit & { return code->units.at(n); },
        [&](NodeID n) { return code->units.at(n).sig; },
        [&](NodeID n) { return code->units.at(n).object; }, nullptr, nullptr, deadline,
        &cancel);
    return std::move(results.front());
  };
}

Runner Runner::sibling(const char *argv0) {
  static int anchor;
  auto exe = std::filesystem::path(llvm::sys::fs::getMainExecutable(argv0, &anchor));
  return {exe.parent_path() / "graph-runner"};
}

std::string Runner::processor() { return llvm::sys::getHostCPUName().str(); }

std::string_view Runner::isolation() {
#ifdef GRAPHC_SECCOMP
  return "linux_seccomp";
#else
  return "process";
#endif
}

Value MemoryReport::value() const {
  return Object{{"budget_bytes", budget}, {"peak_bytes", peak}, {"allocations", allocations}};
}

Value Runner::identity() const {
  return Object{{"worker", protocol::Version},
                {"implementation", GRAPHC_WORKER_VERSION},
                {"isolation", isolation()},
                {"max_cases", protocol::MaxCases},
                {"max_data", MaxInputBytes},
                {"max_output", MaxOutputBytes},
                {"memory_bytes", memoryBytes},
                {"max_collection_bytes", MaxCollectionBytes},
                {"max_external_calls", MaxCalls},
                {"max_replay", MaxReplayBytes},
#ifdef GRAPHC_SANITIZED
                {"sanitized", true},
#else
                {"sanitized", false},
#endif
                {"timeout_ms", timeout.count()},
                {"depth", MaxCallDepth},
                {"max_input", protocol::MaxInput}};
}

Value Runner::execute(Engine &e, NodeID id, const Array &args, std::string *entryObject,
                      const Input *input, std::string *output, const ObjectPins *verified,
                      ExternalCalls calls, MemoryReport *memory) const {
  std::vector<std::string> bytes;
  std::vector<MemoryReport> reports;
  auto results =
      executeMany(e, id, std::span(&args, 1), entryObject, input, output ? &bytes : nullptr,
                  verified, calls, memory ? &reports : nullptr);
  if (memory)
    *memory = reports.empty() ? MemoryReport{} : reports.front();
  if (output)
    *output = bytes.empty() ? std::string{} : std::move(bytes.front());
  return std::move(results.front());
}
Value Runner::execute(Context &ctx, NodeID id, const Array &args, const Input *input,
                      std::string *output, const Value *replay) const {
  std::vector<std::string> bytes;
  auto results =
      executeMany(ctx, id, std::span(&args, 1), input, output ? &bytes : nullptr, replay);
  if (output)
    *output = bytes.empty() ? std::string{} : std::move(bytes.front());
  return std::move(results.front());
}
Array Runner::executeMany(Engine &e, NodeID id, std::span<const Array> cases,
                          std::string *entryObject, const Input *input,
                          std::vector<std::string> *outputs, const ObjectPins *verified,
                          ExternalCalls calls, std::vector<MemoryReport> *memory) const {
  return executeRows(e, id, borrowRows(id, cases), entryObject, input, outputs, verified,
                     calls, memory);
}
namespace {
Array runChecked(const Runner &runner, Engine &e, NodeID id,
                 std::span<const Runner::Row> cases, std::string *entryObject,
                 const Input *input, std::vector<std::string> *outputs,
                 const Runner::ObjectPins *verified, ExternalCalls calls,
                 std::vector<MemoryReport> *memory, detail::StreamExchange *stream,
                 Measurement *profile = nullptr, const Runner::Grid *grid = nullptr,
                 const std::atomic<bool> *cancel = nullptr,
                 steady_clock::time_point deadline = steady_clock::time_point::max()) {
  return executeClosure(
      runner, id, readSignature(e.view(), id), cases, input, outputs, calls, memory,
      [&](std::string_view name) { e.event(name); },
      [&](NodeID n) -> const Node & { return e.view().at(n); },
      [&](NodeID n) { return readSignature(e.view(), n, true); },
      [&](NodeID n) {
        auto object = e.run("compile", n);
        if (verified) {
          auto pin = verified->find(n);
          if (pin == verified->end() || pin->second != object.output)
            throw Error("nonreproducible", "worker object differs from release evidence",
                        n.str());
        }
        if (entryObject && id == n)
          *entryObject = object.bytes;
        return std::move(object.bytes);
      },
      stream, profile, grid ? grid->deadline : deadline, cancel, grid != nullptr);
}
} // namespace

Array Runner::executeGrid(Engine &engine, NodeID subject, std::span<const Row> rows,
                          const Grid &grid) const {
  const auto &control = engine.invocation();
  control.check();
  return runChecked(*this, engine, subject, rows, nullptr, nullptr, nullptr, &grid.units, {},
                    nullptr, nullptr, nullptr, &grid, control.cancel);
}

Array Runner::executeRows(Engine &e, NodeID id, std::span<const Row> cases,
                          std::string *entryObject, const Input *input,
                          std::vector<std::string> *outputs, const ObjectPins *verified,
                          ExternalCalls calls, std::vector<MemoryReport> *memory,
                          const std::atomic<bool> *cancel,
                          steady_clock::time_point deadline) const {
  return runChecked(*this, e, id, cases, entryObject, input, outputs, verified, calls, memory,
                    nullptr, nullptr, nullptr, cancel, deadline);
}

Array Runner::profileRows(Engine &engine, NodeID subject, std::span<const Row> rows,
                          size_t repetitions, std::vector<uint64_t> &nanoseconds) const {
  Measurement profile{repetitions};
  const auto &control = engine.invocation();
  control.check();
  auto results =
      runChecked(*this, engine, subject, rows, nullptr, nullptr, nullptr, nullptr, {},
                 nullptr, nullptr, &profile, nullptr, control.cancel, control.deadline);
  if (profile.samples.size() != ProfileSamples)
    throw Error("worker", "incomplete workload measurement", subject.str());
  nanoseconds = std::move(profile.samples);
  return results;
}

StreamResult Runner::stream(Engine &e, NodeID id, const Value &state, StreamReader read,
                            StreamOptions settings, const ObjectPins *verified) const {
  auto sig = readSignature(e.view(), id);
  if (sig.parameters.size() != 3 || sig.parameters[0].kind() != Type::Kind::Mut ||
      sig.parameters[1] != Type::I64 || sig.parameters[2] != Type::Bool ||
      sig.result != Type::Bool || sig.effects != Effects{true, true, true} ||
      !sig.capabilities.empty())
    throw Error("signature",
                "stream requires (mut<State>, i64, bool) -> bool with input, memory, output "
                "and no external calls",
                id.str());
  detail::StreamExchange exchange(std::move(read), settings);
  const Array row{state, 0, false};
  const Row cases[]{row};
  std::vector<std::string> outputs;
  std::vector<MemoryReport> memory;
  auto result = runChecked(*this, e, id, cases, nullptr, nullptr, &outputs, verified, {},
                           &memory, &exchange);
  if (result.at(0).boolean() || !outputs.at(0).empty())
    throw Error("worker", "invalid final stream receipt");
  return exchange.finish(memory.at(0));
}

namespace {
Array executeContext(const Runner &runner, Context &ctx, NodeID id,
                     std::span<const Array> cases, const Input *input,
                     std::vector<std::string> *outputs, const Value *replay,
                     std::vector<MemoryReport> *memory, TestExecution *test = nullptr) {
  const auto &control = ctx.invocation();
  control.check();
  return executeClosure(
      runner, id, readSignature(ctx, id), borrowRows(id, cases), input, outputs,
      ExternalCalls{.replay = replay}, memory,
      [&](std::string_view name) { ctx.event(name); }, [&](NodeID n) { return ctx.read(n); },
      [&](NodeID n) { return readSignature(ctx, n, true); },
      [&](NodeID n) { return ctx.query("compile", n); }, nullptr, nullptr, control.deadline,
      control.cancel, false, test);
}
} // namespace

Array Runner::executeMany(Context &ctx, NodeID id, std::span<const Array> cases,
                          const Input *input, std::vector<std::string> *outputs,
                          const Value *replay, std::vector<MemoryReport> *memory) const {
  return executeContext(*this, ctx, id, cases, input, outputs, replay, memory);
}

Array Runner::verifyCases(Context &ctx, NodeID id, std::span<const Array> cases,
                          const Input *input, std::vector<std::string> *outputs,
                          const Value *replay, std::vector<MemoryReport> *memory,
                          TestTemplates *templates) const {
  TestExecution test{replay ? nullptr : templates};
  auto record = [&] {
    const auto &timings = test.timings;
    ctx.event("jit_link", timings.links);
    ctx.event("test_link_nanos", timings.link);
    ctx.event("test_worker_start_nanos", timings.startup);
    ctx.event("test_transfer_nanos", timings.transfer);
    ctx.event("test_worker_setup_nanos", timings.setup);
    ctx.event("test_worker_response_nanos", timings.response);
    ctx.event("test_worker_exit_nanos", timings.exit);
    ctx.event("test_worker_processes", timings.processes);
    ctx.event("test_activations", timings.activated);
    ctx.event("test_template_hits",
              test.reused && timings.processes && !timings.templateStartupFailures);
    ctx.event("test_template_fallbacks", timings.templateFallbacks);
    ctx.event("test_template_startup_failures", timings.templateStartupFailures);
    if (input && timings.transferred)
      ctx.event("test_fixture_bytes", input->bytes().size());
  };
  try {
    auto result =
        executeContext(*this, ctx, id, cases, input, outputs, replay, memory, &test);
    record();
    return result;
  } catch (...) {
    record();
    throw;
  }
}
} // namespace graphc
