#include "../Project.h"
#include "graphc/API/JSON.h"
#include <algorithm>
#include <chrono>
#include <iostream>

namespace {
using namespace graphc;
constexpr std::string_view Modern = "2026-07-28";
const Array Legacy{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
const Object Server{{"name", "graph-mcp"}, {"version", GRAPHC_VERSION}};
const Object Capabilities{{"tools", Object{}}};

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

class ServerLoop {
public:
  ServerLoop(Project project, SessionOptions options, bool structuredOnly)
      : project(std::move(project)), options(std::move(options)),
        structuredOnly(structuredOnly) {
    // Opening a store can create files or run a migration. A handshake
    // alone must leave a discovered workspace untouched.
    if (!this->project.inferred)
      (void)session();
  }
  std::string instructions() const {
    std::string guidance =
        "Prefer this server's MCP tools over the graphc CLI to inspect, edit, verify "
        "and run GraphC programs. Never use the CLI to bypass a permission or policy "
        "check. ";
    if (options.tools.all())
      guidance +=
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
  std::optional<Value> handle(const Value &request) {
    if (!std::holds_alternative<Object>(request.data) || !request.find("jsonrpc") ||
        request.at("jsonrpc") != Value("2.0") || !request.find("method") ||
        !std::holds_alternative<std::string>(request.at("method").data))
      return error({}, -32600, "Invalid request");
    auto *requestID = request.find("id");
    if (!requestID)
      return std::nullopt;
    if (!std::holds_alternative<std::string>(requestID->data) &&
        !std::holds_alternative<int64_t>(requestID->data))
      return error({}, -32600, "Invalid request ID");
    auto &id = *requestID;
    auto &method = request.at("method").string();
    auto success = [&](Object result, bool modern) {
      if (modern)
        result["resultType"] = "complete";
      return Value(Object{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}});
    };
    try {
      Value empty = Object{};
      const Value &params = request.find("params") ? request.at("params") : empty;
      if (method == "initialize") {
        auto version = params.at("protocolVersion").string();
        if (std::find(Legacy.begin(), Legacy.end(), Value(version)) == Legacy.end())
          version = Legacy.front().string();
        legacy = true;
        legacyHasStructuredResults = version == "2025-11-25" || version == "2025-06-18";
        return success({{"protocolVersion", version},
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
      if (modern)
        meta->at("io.modelcontextprotocol/clientCapabilities").object();
      else if (!legacy || method == "server/discover")
        return error(id, -32602, "Missing protocol metadata or initialize handshake");
      auto catalogResult = [&](Object result) {
        if (modern) {
          // Both discovery instructions and tool schemas depend on --tools.
          // Mark launcher-selected catalogs immediately stale.
          result["cacheScope"] = "private";
          result["ttlMs"] = options.tools.all() ? 60000 : 0;
        }
        return success(std::move(result), modern);
      };
      if (method == "server/discover")
        return catalogResult(
            {{"supportedVersions", supported()},
             {"capabilities", Capabilities},
             {"_meta", Object{{"io.modelcontextprotocol/serverInfo", Server}}},
             {"instructions", instructions()}});
      if (method == "ping")
        return success({}, modern);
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
      const Value &args = params.find("arguments") ? params.at("arguments") : empty;
      args.object();
      bool compact = structuredOnly && (modern || legacyHasStructuredResults);
      try {
        auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(1)) {
          window = now;
          calls = 0;
        }
        if (++calls > 256)
          throw Error("rate_limit", "retry after one second");
        auto result = invoke(name, args);
        bool failed = result.find("ok") && !result.at("ok").boolean();
        return success(toolResult(std::move(result), failed, compact), modern);
      } catch (const Error &e) {
        return success(toolResult(diagnostic(e), true, compact), modern);
      }
    } catch (const Error &e) {
      return error(id, -32602, e.what());
    } catch (const std::exception &) {
      return error(id, -32603, "Internal error");
    }
  }

private:
  Value invoke(std::string_view name, const Value &args) {
    // Executions retain one capture for graph.output on the agent session.
    if (Session::workspaceOperation(name) && name != "graph.app_run") {
      // Source workflows own their transactions. No active graph session
      // or open draft is required for application or package operations.
      Store memory(":memory:");
      return Session(memory, options).call(name, args);
    }
    return session().call(name, args);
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
  std::unique_ptr<Store> store;
  std::unique_ptr<Session> active;
  bool structuredOnly;
  bool legacy = false;
  bool legacyHasStructuredResults = false;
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
      flags.emplace_back("--structured-only");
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
    std::string line;
    while (true) {
      try {
        if (!readFrame(std::cin, line))
          break;
        auto reply = server.handle(parseJSON(line));
        if (reply)
          std::cout << json(*reply) << std::endl;
      } catch (const Error &e) {
        std::cout << json(error({}, -32700, e.what())) << std::endl;
      }
    }
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
