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
const char *FullInstructions =
    "Use graph.search and graph.query for discovery. Find typed patterns with graph.find. "
    "Use stdlib.find for installed capabilities. In a new project run graphc init "
    "and restart the server to load its local catalog. "
    "Compare functions with graph.equivalence. Use equivalence=true in graph.refactor "
    "to require proof before staging. Carry the tx from graph.begin "
    "through staging, verification and graph.commit. A failed commit leaves the draft open.";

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
  const char *instructions() const {
    return options.tools.all() ? FullInstructions
                               : "Use only the graph tools listed for this session. "
                                 "Keep any transaction handle private.";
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
      if (method == "server/discover")
        return success({{"supportedVersions", supported()},
                        {"capabilities", Capabilities},
                        {"_meta", Object{{"io.modelcontextprotocol/serverInfo", Server}}},
                        {"instructions", instructions()}},
                       true);
      if (method == "ping")
        return success({}, modern);
      if (method == "tools/list") {
        if (params.find("cursor"))
          return error(id, -32602, "Unknown cursor");
        Object catalog{{"tools", options.tools.catalog()}};
        if (modern) {
          // A launcher-selected catalog can vary by session. Include the
          // required hints but mark those catalogs immediately stale.
          catalog["cacheScope"] = "private";
          catalog["ttlMs"] = options.tools.all() ? 60000 : 0;
        }
        return success(std::move(catalog), modern);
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
        auto result = session().call(name, args);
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
    if (!options.sources && !project.packages.empty())
      options.sources = project.sources();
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
