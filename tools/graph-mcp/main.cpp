#include "../Project.h"
#include "TaskStore.h"
#include "VerificationCohort.h"
#include "graphc/API/JSON.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <iostream>
#include <mutex>
#include <thread>
#if defined(__APPLE__) && defined(__clang__)
#if __has_feature(address_sanitizer)
#define GRAPHC_MCP_ASAN_STACK
#include <pthread.h>
#include <system_error>
#endif
#endif

namespace {
using namespace graphc;
constexpr std::string_view Modern = "2026-07-28";
constexpr auto TasksExtension = "io.modelcontextprotocol/tasks";
const Array Legacy{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
const Object Server{{"name", "graph-mcp"}, {"version", GRAPHC_VERSION}};
const Object Capabilities{{"tools", Object{}}};
constexpr unsigned MaxCallsPerSecond = 256;
constexpr auto MaxQueuedCalls = MaxCallsPerSecond;
using RequestClock = std::chrono::steady_clock;
constexpr auto NoDeadline = RequestClock::time_point::max();
constexpr auto MaxRequestTimeout = std::chrono::milliseconds(60000);

Array mcpTools(const ToolSelection &selection) {
  // Give Claude Code two small entry points even when it defers tool schemas.
  // Apply client hints only to the tools the launcher chose to expose.
  auto tools = selection.catalog();
  for (auto &tool : tools) {
    const auto &name = tool.at("name").string();
    if (name == "graph.describe" || name == "graph.search")
      std::get<Object>(tool.data)["_meta"] = Object{{"anthropic/alwaysLoad", true}};
  }
  return tools;
}

Array supported() {
  Array versions{Modern};
  versions.insert(versions.end(), Legacy.begin(), Legacy.end());
  return versions;
}
Value error(Value id, int code, std::string message, Value data = {}) {
  Object body{{"code", code}, {"message", std::move(message)}};
  if (!data.isNull())
    body["data"] = std::move(data);
  return Object{{"jsonrpc", "2.0"}, {"id", std::move(id)}, {"error", std::move(body)}};
}

Value success(Value id, Object result, bool modern) {
  if (modern)
    result.try_emplace("resultType", "complete");
  return Object{{"jsonrpc", "2.0"}, {"id", std::move(id)}, {"result", std::move(result)}};
}

Object toolResult(Value result, bool failed, bool structuredOnly) {
  auto text = json(result);
  if (text.size() > 1024 * 1024) {
    result = diagnostic(
        Error("limit", "response exceeds 1 MiB, request fewer fields or a smaller page"));
    text = json(result);
    failed = true;
  }
  Array content;
  if (!structuredOnly)
    content.emplace_back(Object{{"type", "text"}, {"text", std::move(text)}});
  return Object{{"content", std::move(content)},
                {"structuredContent", std::move(result)},
                {"isError", failed}};
}

class ReplyWriter {
public:
  void write(Value reply) {
    auto encoded = json(reply);
    std::lock_guard lock(mutex);
    std::cout << encoded << std::endl;
  }

private:
  std::mutex mutex;
};

bool isRequestID(const Value &value) {
  return std::holds_alternative<std::string>(value.data) ||
         std::holds_alternative<int64_t>(value.data);
}

enum class CallLane { Ordered, Snapshot, ExpressionDiff };

#ifdef GRAPHC_MCP_ASAN_STACK
// ASan expands recursive checker's stack frames beyond the default macOS
// pthread stack. Use the same stack budget as parallel verification queries.
class OrderedWorker {
public:
  explicit OrderedWorker(std::function<void(std::stop_token)> run) : run(std::move(run)) {
    pthread_attr_t attributes;
    check(pthread_attr_init(&attributes));
    auto error = pthread_attr_setstacksize(&attributes, 16 * 1024 * 1024);
    if (!error)
      error = pthread_create(&handle, &attributes, &OrderedWorker::start, this);
    pthread_attr_destroy(&attributes);
    check(error);
  }
  OrderedWorker(const OrderedWorker &) = delete;
  OrderedWorker &operator=(const OrderedWorker &) = delete;
  ~OrderedWorker() {
    if (!joined) {
      stop.request_stop();
      join();
    }
  }

  void join() {
    if (pthread_join(handle, nullptr))
      std::terminate();
    joined = true;
  }

private:
  static void check(int error) {
    if (error)
      throw Error("worker", "MCP thread: " + std::generic_category().message(error));
  }
  static void *start(void *argument) {
    auto &thread = *static_cast<OrderedWorker *>(argument);
    thread.run(thread.stop.get_token());
    return nullptr;
  }
  std::function<void(std::stop_token)> run;
  std::stop_source stop;
  pthread_t handle{};
  bool joined = false;
};
#else
using OrderedWorker = std::jthread;
#endif

class SessionQueue {
public:
  using Call = std::function<std::optional<Value>(const std::atomic<bool> &)>;
  struct Deadline {
    RequestClock::time_point when;
    Value reply;
  };

  SessionQueue(ReplyWriter &writer, bool discardOnEOF)
      : writer(writer), discardOnEOF(discardOnEOF),
        worker([this](std::stop_token stop) { drain(stop, pending); }),
        snapshotWorker([this](std::stop_token stop) { drain(stop, snapshots); }),
        diffWorker([this](std::stop_token stop) { drain(stop, diffs); }) {}

  ~SessionQueue() {
    {
      std::lock_guard lock(mutex);
      closing = true;
    }
    ready.notify_all();
    deadlineChanged.notify_one();
    worker.join();
    snapshotWorker.join();
    diffWorker.join();
  }

  bool push(Value id, Call call, CallLane lane, std::optional<Deadline> deadline,
            bool background = false) {
    const bool timed = deadline.has_value();
    {
      std::lock_guard lock(mutex);
      const auto queued =
          pending.waiting.size() + snapshots.waiting.size() + diffs.waiting.size();
      // Keep one admission available for explicitly pinned search and query.
      const auto limit =
          MaxQueuedCalls - (lane != CallLane::Snapshot && snapshots.waiting.empty() ? 1 : 0);
      if (queued >= limit)
        return false;
      if (timed && !deadlineWorker.joinable())
        deadlineWorker = std::jthread([this] { expireQueued(); });
      switch (lane) {
      case CallLane::Ordered: {
        auto slot = background ? pending.waiting.end()
                               : std::ranges::find(pending.waiting, true, &Entry::background);
        pending.waiting.insert(
            slot, {std::move(id), std::move(call), std::move(deadline), background});
        break;
      }
      case CallLane::Snapshot:
        snapshots.waiting.push_back({std::move(id), std::move(call), std::move(deadline)});
        break;
      case CallLane::ExpressionDiff:
        diffs.waiting.push_back({std::move(id), std::move(call), std::move(deadline)});
        break;
      }
    }
    ready.notify_all();
    if (timed)
      deadlineChanged.notify_one();
    return true;
  }

  bool cancel(const Value &id) {
    std::lock_guard lock(mutex);
    auto matches = [&](const Entry &entry) { return entry.id == id; };
    size_t removed = 0;
    for (auto *lane : {&pending, &snapshots, &diffs}) {
      removed += std::erase_if(lane->waiting, matches);
      if (lane->active && lane->active->id == id)
        lane->active->cancelled.store(true, std::memory_order_relaxed);
    }
    return removed != 0;
  }

private:
  struct Entry {
    Value id;
    Call call;
    std::optional<Deadline> deadline;
    bool background = false;
  };

  struct ActiveCall {
    Value id;
    std::atomic<bool> cancelled{false};
  };

  struct Lane {
    std::deque<Entry> waiting;
    ActiveCall *active = nullptr;
  };

  void expireQueued() {
    std::unique_lock lock(mutex);
    while (!closing) {
      auto next = NoDeadline;
      const auto now = RequestClock::now();
      Array replies;
      for (auto *lane : {&pending, &snapshots, &diffs}) {
        std::erase_if(lane->waiting, [&](const Entry &entry) {
          if (!entry.deadline)
            return false;
          if (entry.deadline->when > now) {
            next = std::min(next, entry.deadline->when);
            return false;
          }
          replies.push_back(entry.deadline->reply);
          return true;
        });
      }
      if (!replies.empty()) {
        lock.unlock();
        for (auto &reply : replies)
          writer.write(std::move(reply));
        lock.lock();
      } else if (next == NoDeadline) {
        deadlineChanged.wait(lock);
      } else {
        deadlineChanged.wait_until(lock, next);
      }
    }
  }

  void drain(std::stop_token stop, Lane &lane) {
    while (true) {
      std::unique_lock lock(mutex);
      ready.wait(lock, stop, [&] { return closing || !lane.waiting.empty(); });
      if (stop.stop_requested() || (closing && (discardOnEOF || lane.waiting.empty())))
        return;
      auto entry = std::move(lane.waiting.front());
      lane.waiting.pop_front();
      if (entry.deadline && entry.deadline->when <= RequestClock::now()) {
        lock.unlock();
        writer.write(std::move(entry.deadline->reply));
        continue;
      }
      ActiveCall active{std::move(entry.id)};
      lane.active = &active;
      lock.unlock();
      auto reply = entry.call(active.cancelled);
      lock.lock();
      lane.active = nullptr;
      lock.unlock();
      if (reply)
        writer.write(std::move(*reply));
    }
  }

  ReplyWriter &writer;
  const bool discardOnEOF;
  std::mutex mutex;
  std::condition_variable_any ready;
  std::condition_variable deadlineChanged;
  bool closing = false;
  Lane pending, snapshots, diffs;
  OrderedWorker worker;
  std::jthread snapshotWorker, diffWorker, deadlineWorker;
};

class ServerLoop {
public:
  ServerLoop(Project project, SessionOptions options, bool structuredOnly)
      : project(std::move(project)), options(std::move(options)),
        structuredOnly(structuredOnly) {
    // Opening a store can create files or run a migration. A handshake
    // alone must leave a discovered workspace untouched.
    if (!this->project.inferred) {
      (void)session();
      try {
        snapshotReader = store->openReadOnlyPeer();
        expressionReader = store->openReadOnlyPeer();
      } catch (const Error &) {
        // The authoritative connection can still serve the serialized path.
      }
    }
  }
  std::string instructions() const {
    std::string guidance =
        "Prefer this server's MCP tools over the graphc CLI to inspect, edit, verify "
        "and run GraphC programs. Never use the CLI to bypass a permission or policy "
        "check. ";
    if (options.tools.all())
      guidance +=
          "Use graph.workflow with intent overview for revision-pinned agent workflows. "
          "Use graph.context for bounded context. "
          "Use graph.describe for syntax and examples, graph.search to find nodes, "
          "graph.query to inspect them and graph.find for typed patterns. "
          "Use stdlib.find for installed capabilities. Use graph.app_init, graph.app_add, "
          "graph.app_obligations, graph.app_test, graph.app_build and graph.app_run for "
          "source projects. Only the operator can grant live sockets or compile native "
          "adapters. See graph.describe topic packages for graph.package_test, "
          "graph.package_preview and local builds. Compare functions with graph.equivalence "
          "or require equivalence=true in graph.refactor. Keep the tx from graph.begin on "
          "this connection for graph.batch, graph.verify, graph.execute and graph.commit. "
          "Use dotted operation names inside batches. A failed commit leaves the draft "
          "open. ";
    else
      guidance += "Use only the tools listed for this session. "
                  "Keep any transaction handle private. ";
    guidance += "In Claude Code, use ToolSearch with `select:` followed by the full "
                "deferred tool name.";
    if (options.tools.all())
      guidance += " For example, load graph.query with `select:mcp__graphc__graph_query` "
                  "when registered as graphc.";
    return guidance;
  }
  std::optional<Value> handle(const Value &request, SessionQueue &queue) {
    if (!std::holds_alternative<Object>(request.data) || !request.find("jsonrpc") ||
        request.at("jsonrpc") != Value("2.0") || !request.find("method") ||
        !std::holds_alternative<std::string>(request.at("method").data))
      return error({}, -32600, "Invalid request");
    auto &method = request.at("method").string();
    auto *requestID = request.find("id");
    if (!requestID) {
      if (method == "notifications/cancelled") {
        const auto *params = request.find("params");
        const auto *cancelled = params ? params->find("requestId") : nullptr;
        if (cancelled && isRequestID(*cancelled))
          queue.cancel(*cancelled);
      }
      return std::nullopt;
    }
    if (!isRequestID(*requestID))
      return error({}, -32600, "Invalid request ID");
    auto &id = *requestID;
    try {
      Value empty = Object{};
      const Value &params = request.find("params") ? request.at("params") : empty;
      if (method == "initialize") {
        auto version = params.at("protocolVersion").string();
        if (std::find(Legacy.begin(), Legacy.end(), Value(version)) == Legacy.end())
          version = Legacy.front().string();
        legacy = true;
        legacyHasStructuredResults = version == "2025-11-25" || version == "2025-06-18";
        return success(id,
                       {{"protocolVersion", version},
                        {"capabilities", Capabilities},
                        {"serverInfo", Server},
                        {"instructions", instructions()}},
                       false);
      }
      auto *meta = params.find("_meta");
      auto *version = meta ? meta->find("io.modelcontextprotocol/protocolVersion") : nullptr;
      bool modern = version != nullptr;
      if (modern && version->string() != Modern)
        return error(id, -32022, "Unsupported protocol version",
                     Object{{"supported", supported()}, {"requested", *version}});
      const Value *clientCapabilities = nullptr;
      if (modern) {
        clientCapabilities = &meta->at("io.modelcontextprotocol/clientCapabilities");
        clientCapabilities->object();
      } else if (!legacy || method == "server/discover") {
        return error(id, -32602, "Missing protocol metadata or initialize handshake");
      }
      const auto *extensions =
          clientCapabilities ? clientCapabilities->find("extensions") : nullptr;
      const auto *tasksExtension = extensions ? extensions->find(TasksExtension) : nullptr;
      const bool taskClient = tasksExtension &&
                              std::holds_alternative<Object>(tasksExtension->data) &&
                              tasksExtension->object().empty();
      auto catalogResult = [&](Object result) {
        if (modern) {
          // Both discovery instructions and tool schemas depend on --tools.
          // Mark launcher-selected catalogs immediately stale.
          result["cacheScope"] = "private";
          result["ttlMs"] = options.tools.all() ? 60000 : 0;
        }
        return success(id, std::move(result), modern);
      };
      if (method == "server/discover") {
        auto capabilities = Capabilities;
        if (options.tools.includes("graph.execute") ||
            options.tools.includes("graph.verify") ||
            options.tools.includes("graph.verify_stage") ||
            options.tools.includes("graph.experiment"))
          capabilities["extensions"] = Object{{TasksExtension, Object{}}};
        return catalogResult(
            {{"supportedVersions", supported()},
             {"capabilities", std::move(capabilities)},
             {"_meta", Object{{"io.modelcontextprotocol/serverInfo", Server}}},
             {"instructions", instructions()}});
      }
      if (modern &&
          (method == "tasks/get" || method == "tasks/cancel" || method == "tasks/update"))
        return taskRequest(id, method, params, taskClient, queue);
      if (method == "ping")
        return success(id, {}, modern);
      if (method == "tools/list") {
        if (params.find("cursor"))
          return error(id, -32602, "Unknown cursor");
        return catalogResult({{"tools", mcpTools(options.tools)}});
      }
      if (method != "tools/call")
        return error(id, -32601, "Method not found");
      const auto &name = params.at("name").string();
      if (!options.tools.includes(name))
        return error(id, -32602, "Unknown tool: " + name);
      // Context reserves space for the transport as well as both payload
      // representations. Bound the only variable part of that envelope.
      if (name == "graph.context" && json(id).size() > 64)
        return error(id, -32602,
                     "graph.context requires an encoded request ID of at most 64 bytes");

      const Value &args = params.find("arguments") ? params.at("arguments") : empty;
      args.object();
      bool compact = structuredOnly && (modern || legacyHasStructuredResults);
      // Only a committed pin already present at arrival can pass a pending write.
      // All draft, branch, live and output requests retain their original ordering.
      auto deadline = NoDeadline;
      std::optional<SessionQueue::Deadline> expiration;
      if (const auto *timeout = meta ? meta->find("graphc/timeoutMs") : nullptr) {
        const auto ms = timeout->integer();
        if (ms < 1 || ms > MaxRequestTimeout.count())
          return error(id, -32602, "graphc/timeoutMs must be an integer from 1 to 60000");
        deadline = RequestClock::now() + std::chrono::milliseconds(ms);
        expiration = SessionQueue::Deadline{
            deadline,
            toolError(id, Error("timeout", "MCP request deadline elapsed before dispatch"),
                      compact, modern)};
      }
      const CallLane lane = dispatchLane(name, args);
      // Task handles and any off-lane reads retain independent verification results.
      auto cohort = taskClient || lane != CallLane::Ordered
                        ? cohorts.join({})
                        : verificationCohort(name, args, deadline);
      const bool experiment = !options.experimentStore.empty() &&
                              name == "graph.experiment" && args.find("action") &&
                              args.at("action") == "advance";
      if (taskClient && deadline == NoDeadline &&
          (name == "graph.execute" || name == "graph.verify" || experiment ||
           (name == "graph.verify_stage" && args.find("run") && args.at("run") == true))) {
        if (auto task = tasks.create()) {
          auto taskId = task->id;
          if (!queue.push(
                  taskQueueID(taskId),
                  [this, id, name, args, compact, lane, taskId](const auto &cancel) {
                    tasks.settle(taskId, invokeTool(id, name, args, compact, true, lane,
                                                    cancel, NoDeadline, {}));
                    return std::nullopt;
                  },
                  lane, std::nullopt, experiment)) {
            tasks.discard(taskId);
            return toolError(id, Error("rate_limit", "too many queued tool calls"), compact,
                             modern);
          }
          task->seed["resultType"] = "task";
          return success(id, std::move(task->seed), true);
        }
      }
      if (!queue.push(
              id,
              [this, id, name, args, compact, modern, lane, deadline,
               cohort = std::move(cohort)](const auto &cancel) {
                return invokeTool(id, name, args, compact, modern, lane, cancel, deadline,
                                  cohort);
              },
              lane, std::move(expiration), experiment))
        return toolError(id, Error("rate_limit", "too many queued tool calls"), compact,
                         modern);
      return std::nullopt;
    } catch (const Error &e) {
      return error(id, -32602, e.what());
    } catch (const std::exception &) {
      return error(id, -32603, "Internal error");
    }
  }

private:
  static Value taskQueueID(const std::string &id) { return Array{TasksExtension, id}; }

  Value taskRequest(const Value &id, std::string_view method, const Value &params,
                    bool taskClient, SessionQueue &queue) {
    if (!taskClient)
      return error(id, -32021, "Missing required client capability",
                   Object{{"requiredCapabilities",
                           Object{{"extensions", Object{{TasksExtension, Object{}}}}}}});
    const auto &taskId = params.at("taskId").string();
    if (method == "tasks/get") {
      if (auto result = tasks.get(taskId))
        return success(id, std::move(*result), true);
    } else if (tasks.contains(taskId)) {
      if (method == "tasks/update")
        params.at("inputResponses").object();
      else if (queue.cancel(taskQueueID(taskId)))
        tasks.settle(taskId, std::nullopt);
      return success(id, {}, true);
    }
    return error(id, -32602, "Unknown or expired task");
  }

  static Value toolError(const Value &id, const Error &failure, bool compact, bool modern) {
    return success(id, toolResult(diagnostic(failure), true, compact), modern);
  }

  CallLane dispatchLane(std::string_view name, const Value &args) const {
    auto pins = Session::pinnedSnapshots(name, args);
    if (!pins || !snapshotReader || (pins->from && !expressionReader))
      return CallLane::Ordered;
    try {
      // Do not wait on a connection currently serving an expression traversal.
      if (snapshotReader->containsSnapshot(pins->snapshot) &&
          (!pins->from || snapshotReader->containsSnapshot(*pins->from)))
        return pins->from ? CallLane::ExpressionDiff : CallLane::Snapshot;
    } catch (const Error &) {
      // Let the authoritative lane resolve an unreadable or unpublished pin.
    }
    return CallLane::Ordered;
  }

  std::shared_ptr<VerificationCohorts::Cohort>
  verificationCohort(std::string_view name, const Value &args,
                     RequestClock::time_point deadline) {
    const auto *pin = args.find("snapshot");
    const auto *mutationTesting = args.find("mutation_testing");
    if (name == "graph.verify" && deadline == NoDeadline && snapshotReader &&
        options.cache == CacheMode::Persistent && !options.grants &&
        !options.policy.digest() && pin && std::holds_alternative<int64_t>(pin->data) &&
        !args.find("tx") && !args.find("branch") && !args.find("id") &&
        !args.find("module") &&
        (!options.mutationTesting || (mutationTesting && *mutationTesting == Value(false)))) {
      try {
        if (snapshotReader->containsSnapshot(pin->integer()))
          return cohorts.join(json(args));
      } catch (const Error &) {
        // The authoritative verification path handles unreadable pins.
      }
    }
    return cohorts.join({});
  }

  std::optional<Value>
  invokeTool(const Value &id, std::string_view name, const Value &args, bool compact,
             bool modern, CallLane lane, const std::atomic<bool> &cancel,
             RequestClock::time_point deadline,
             const std::shared_ptr<VerificationCohorts::Cohort> &cohort) {
    try {
      {
        std::lock_guard lock(rateMutex);
        auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(1)) {
          window = now;
          calls = 0;
        }
        if (++calls > MaxCallsPerSecond)
          throw Error("rate_limit", "retry after one second");
      }
      Store *reader = nullptr;
      if (lane == CallLane::Snapshot)
        reader = snapshotReader.get();
      if (lane == CallLane::ExpressionDiff)
        reader = expressionReader.get();
      if (cohort && cohort->completed) {
        if (cancel.load(std::memory_order_relaxed))
          return std::nullopt;
        return success(id, toolResult(*cohort->completed, false, compact), modern);
      }
      auto result = reader ? Session(*reader, options).call(name, args, &cancel, deadline)
                           : invoke(name, args, cancel, deadline);
      if (cohort)
        VerificationCohorts::finish(cohort, result, *store, args.at("snapshot").integer(),
                                    cancel.load(std::memory_order_relaxed));
      bool failed = result.find("ok") && !result.at("ok").boolean();
      return success(id, toolResult(std::move(result), failed, compact), modern);
    } catch (const Error &failure) {
      if (cohort)
        cohort->open = false;
      if (failure.code == "cancelled" && cancel.load(std::memory_order_relaxed))
        return std::nullopt;
      if ((failure.code == "timeout" || failure.code == "capability_timeout") &&
          deadline <= RequestClock::now())
        return toolError(id,
                         Error("timeout", "MCP request deadline elapsed during execution"),
                         compact, modern);
      return toolError(id, failure, compact, modern);
    } catch (const std::exception &) {
      if (cohort)
        cohort->open = false;
      return error(id, -32603, "Internal error");
    }
  }

  Value invoke(std::string_view name, const Value &args, const std::atomic<bool> &cancel,
               RequestClock::time_point deadline) {
    // Executions retain one capture for graph.output on the agent session.
    if (Session::workspaceOperation(name) && name != "graph.app_run") {
      // Source workflows own their transactions. No active graph session
      // or open draft is required for application or package operations.
      Store memory(":memory:");
      return Session(memory, options).call(name, args, &cancel, deadline);
    }
    return session().call(name, args, &cancel, deadline);
  }

  Session &session() {
    if (!active) {
      store = project.open();
      active = std::make_unique<Session>(*store, options);
    }
    return *active;
  }
  Project project;
  SessionOptions options;
  std::unique_ptr<Store> store, snapshotReader, expressionReader;
  std::unique_ptr<Session> active;
  mcp::TaskStore tasks;
  VerificationCohorts cohorts;
  bool structuredOnly;
  bool legacy = false;
  bool legacyHasStructuredResults = false;
  std::mutex rateMutex;
  unsigned calls = 0;
  std::chrono::steady_clock::time_point window{};
};
} // namespace

int main(int argc, char **argv) {
  try {
    if (argc == 2 && helpFlag(argv[1])) {
      auto flags = launchFlags(true);
      flags.emplace_back("--db DB (explicit database, disables discovery)");
      flags.emplace_back("--project DIR (discover in this directory only)");
      flags.emplace_back("--show-project (print resolved paths without opening a store)");
      flags.emplace_back("--capabilities FILE");
      flags.emplace_back("--packages FILE");
      flags.emplace_back("--app-native FILE (operator-approved application link objects)");
      flags.emplace_back("--app-adapter-policy FILE (required live probe evidence)");
      flags.emplace_back(
          "--live-store DB (allow durable state in a separate runtime journal)");
      flags.emplace_back("--experiments ABSOLUTE-DB (enable local optimization experiments)");
      flags.emplace_back("--structured-only");
      flags.emplace_back("--discard-on-eof (discard pending calls when stdin closes)");
      flags.emplace_back("--proof-gated-edits (require attached proofs before staging)");
      flags.emplace_back("--tools NAME[,NAME...] (graph.* or stdlib.* methods)");
      std::cout
          << json(Object{
                 {"usage", "graph-mcp [--db DB | --project DIR] [options]"},
                 {"discovery",
                  "Search from the working directory up to the nearest project or Git root. "
                  "Default .graphc/graph.sqlite and optional .graphc/sources.json."},
                 {"options", std::move(flags)},
                 {"transport", "stdio"},
                 {"protocols", supported()}})
          << '\n';
      return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
      std::cout << json(Server) << '\n';
      return 0;
    }
    MCPOptions settings;
    int first = 1;
    if (argc > 1 && argv[1][0] != '-')
      settings.database = pathArgument(argv[first++]);
    auto options = launchOptions(argc, argv, first, nullptr, &settings);
    auto project = Project::discover(settings);
    project.configure(options, settings);
    if (!settings.applicationLinks.empty()) {
      if (!options.application)
        throw Error("usage", "--app-native requires a discovered project");
      options.application->links =
          optionDocument(settings.applicationLinks.c_str(), "native_links");
    }
    if (!settings.adapterPolicy.empty()) {
      if (!options.application || settings.applicationLinks.empty())
        throw Error("usage", "--app-adapter-policy requires --app-native");
      options.application->adapterPolicy =
          optionDocument(settings.adapterPolicy.c_str(), "adapter_policy");
    }
    if (settings.showProject) {
      std::cout << json(project.description()) << '\n';
      return 0;
    }
    ServerLoop server(std::move(project), std::move(options), settings.structuredOnly);
    ReplyWriter writer;
    SessionQueue queue(writer, settings.discardOnEOF);
    std::string line;
    while (true) {
      try {
        if (!readFrame(std::cin, line))
          break;
        auto reply = server.handle(parseJSON(line), queue);
        if (reply)
          writer.write(std::move(*reply));
      } catch (const Error &e) {
        writer.write(error({}, -32700, e.what()));
      }
    }
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
