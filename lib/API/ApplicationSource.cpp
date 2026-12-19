#include "Application.h"
#include "Internal.h"
#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Service.h"
#include "graphc/Semantics/Tasks.h"
#include <algorithm>

namespace graphc::api::app {
using namespace packages;
namespace {
Object absent() { return {{"generation", 0}, {"nonce", 0}}; }

Object example(Array args, Value expected) {
  return {{"subject", "$main"}, {"args", std::move(args)}, {"expected", std::move(expected)}};
}

Array tests(Array cases) {
  Array changes;
  for (auto &item : cases)
    changes.emplace_back(Object{{"op", "graph.add_test"}, {"args", std::move(item)}});
  return changes;
}

Object taskTemplate(Array &graph, Array &laws, Array &cases) {
  auto law = [&](std::string name, Value expected, Array assumptions = {}) {
    Object claim{{"requires", true},
                 {"ensures", Array{"eq", Array{"result"}, std::move(expected)}},
                 {"assumptions", std::move(assumptions)}};
    Object payload{{"subject", "$" + name}, {"contract", std::move(claim)}};
    laws.emplace_back(Object{{"op", "graph.create"},
                             {"args", Object{{"id", "$" + name + "Law"},
                                             {"kind", "contract"},
                                             {"payload", std::move(payload)}}}});
  };
  auto function = [&](std::string name, Signature sig, Value body, Array args, int expected) {
    auto payload = sig.description();
    payload["body"] = std::move(body);
    graph.emplace_back(Object{{"op", "graph.create"},
                              {"args", Object{{"id", "$" + name},
                                              {"kind", "function"},
                                              {"name", name},
                                              {"payload", std::move(payload)}}}});
    cases.emplace_back(
        Object{{"subject", "$" + name}, {"args", std::move(args)}, {"expected", expected}});
  };
  Signature number{{}, Type::I64};
  function("left", number, Array{"mul", 6, 4}, {}, 24);
  function("right", number, Array{"mul", 6, 3}, {}, 18);
  Value sum = Array{"add", Array{"arg", 0}, Array{"arg", 1}};
  function("combine", {{Type::I64, Type::I64}, Type::I64}, sum, {1, 2}, 3);
  law("left", 24);
  law("right", 18);
  law("combine", sum);
  law("main", 42, {"$leftLaw", "$rightLaw", "$combineLaw"});
  cases.emplace_back(example({}, 42));
  Array spawn;
  for (std::string name : {"left", "right"})
    spawn.emplace_back(Object{{"channel", name}, {"call", "$" + name}, {"args", Array{}}});
  Object join{{"call", "$combine"},
              {"args", Array{Array{"channel", "left"}, Array{"channel", "right"}}}};
  Object tasks{{"format", TaskFormat},      {"workers", 2},
               {"deadline_ms", 2000},       {"channel_bytes", 16},
               {"spawn", std::move(spawn)}, {"join", std::move(join)}};
  return {{"interface", number.value()}, {"tasks", std::move(tasks)}};
}

Object mainFunction(Object payload) {
  return {{"op", "graph.create"},
          {"args", Object{{"id", "$main"},
                          {"name", "main"},
                          {"kind", "function"},
                          {"payload", std::move(payload)}}}};
}

// A working starter built from ordinary std.http and std.net exports.
// The worker can exercise the entire handler before a listener is granted.
Object serviceTemplate(Object &imports, Array &cases) {
  imports = {{"advance", Array{"std.net", "advance"}},
             {"current", Array{"std.resource", "current_action"}},
             {"send", Array{"std.net", "send"}},
             {"read", Array{"std.http", "read_request"}},
             {"headers", Array{"std.http", "response_head"}}};
  auto signature = serviceSignature();
  auto iface = signature.value();
  auto kind = iface.at("params").array().front().at("record").at("kind");
  auto media =
      Array{"literal", Object{{"enum", Array{"text", "html", "json", "binary"}}}, "text"};
  auto event = Array{"arg", 0};
  auto received =
      Array{"eq", Array{"field", event, "kind"}, Array{"literal", kind, "received"}};
  auto advance = Array{"call", "$advance", event};
  auto request = Array{"ref", "request"};
  auto send = Array{"call", "$send", Array{"field", event, "peer"}, 5000};
  // try binds the error code in the failure branch, and validated request
  // metadata in the success continuation. Zero means the head is incomplete.
  auto reject =
      Array{"block", Array{"return_if", Array{"eq", request, 0}, advance},
            Array{"do", Array{"call", "$headers", request, media, 0}}, Array{"return", send}};
  std::string message = "Hello from GraphC!\n";
  auto handle =
      Array{"block", Array{"try", "request", Array{"call", "$read", 4096}, std::move(reject)},
            Array{"do", Array{"call", "$headers", 200, media, message.size()}},
            Array{"do", Array{"if", Array{"field", request, "head"}, 0,
                              Array{"emit_text", message}}},
            Array{"return", send}};
  auto action = Array{"ref", "action"};
  auto reply = Object{{"action", action}, {"state", Array{"arg", 1}}};
  auto body = Array{"block", Array{"bind", "action", Array{"if", received, handle, advance}},
                    Array{"return", Array{"assert", Array{"call", "$current", event, action},
                                          Array{"record", std::move(reply)}}}};

  auto test = [&](Value data, std::string input, std::string op, int limit,
                  std::string output = {}) {
    bool bind = op == "bind";
    Object action{{"kind", op},
                  {"handle", data.at("peer")},
                  {"limit", limit},
                  {"timeout_ms", bind ? 0 : 5000}};
    auto fixture = example(Array{data, 0}, Object{{"action", action}, {"state", 0}});
    fixture["input"] = input;
    fixture["expected_output"] = output;
    cases.emplace_back(std::move(fixture));
  };
  test(startEvent(), "", "bind", 0);
  auto receive = [&](const std::string &input, const std::string &output) {
    Object data{{"kind", "received"},
                {"port", 8080},
                {"size", input.size()},
                {"listener", Object{{"generation", 1}, {"nonce", 12}}},
                {"peer", Object{{"generation", 2}, {"nonce", 77}}}};
    test(data, input, output.empty() ? "receive" : "send", output.empty() ? 16384 : 0,
         output);
  };
  receive("GET", "");
  auto head = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: text/plain; "
              "charset=utf-8\r\nContent-Length: " +
              std::to_string(message.size()) + "\r\n\r\n";
  receive("GET / HTTP/1.1\r\nHost: localhost\r\n\r\n", head + message);
  receive("HEAD / HTTP/1.1\r\nHost: localhost\r\n\r\n", head);
  receive("GET / HTTP/1.1\r\n\r\n",
          "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Type: text/plain; "
          "charset=utf-8\r\nContent-Length: 0\r\n\r\n");
  return {{"interface", std::move(iface)}, {"body", std::move(body)}};
}

Value required(Files &files, const fs::path &name) {
  auto value = files.document(name);
  if (!value)
    throw Error("application", "missing " + name.string() +
                                   ", use graphc init --template command, service or tasks");
  return std::move(*value);
}
} // namespace

Array taskExample() {
  Array graph, laws, cases;
  auto main = taskTemplate(graph, laws, cases);
  graph.emplace_back(mainFunction(std::move(main)));
  for (auto &law : laws)
    graph.push_back(std::move(law));
  for (auto &test : tests(std::move(cases)))
    graph.push_back(std::move(test));
  return graph;
}

Value startEvent() {
  return Object{{"kind", "start"},
                {"listener", absent()},
                {"peer", absent()},
                {"port", 0},
                {"size", 0}};
}

Value scaffold(Files &files, const Value &args) {
  auto kind = text(args, "template", "command");
  bool service = kind == "service", tasks = kind == "tasks";
  if (!service && !tasks && kind != "command")
    throw Error("application", "expected command, service or tasks template");
  auto name = text(args, "name", "local.app");
  Manifest manifest{name, Version::parse("0.1.0"), NodeID::random(), {}};
  if (service) {
    for (auto dependency : {"std.net", "std.http", "std.resource"})
      manifest.dependencies.emplace(dependency, Range::parse("^3.0.0"));
  }
  (void)Manifest::parse(manifest.value());
  for (const auto *path :
       {"graphc.app.json", "graphc.workspace.json", "package.json", "graphc.lock",
        "graph.json", "contracts.json", "tests.json", ".graphc/graphc.lock", ".graphc/app"})
    if (fs::exists(fs::symlink_status(files.root / path)))
      throw Error("exists", std::string("existing project file ") + path);
  // An MCP describe call may already have initialized an empty store.
  auto db = files.root / ".graphc" / "graph.sqlite";
  if (fs::exists(db) && Store(db.string()).head().size())
    throw Error("exists", "existing project store has graph bindings");
  Object imports;
  Array cases, graph, laws;
  Object payload;
  if (tasks)
    payload = taskTemplate(graph, laws, cases);
  else if (service)
    payload = serviceTemplate(imports, cases);
  else {
    payload = {{"interface", Signature{{}, Type::I64}.value()},
               {"body", Array{"block", Array{"return", 42}}}};
    cases.emplace_back(example({}, 42));
  }
  Object config{{"format", ApplicationHost::Format},
                {"kind", tasks ? "command" : kind},
                {"entry", "$main"},
                {"imports", imports}};
  if (flag(args, "checked") || tasks) {
    config["format"] = ApplicationHost::CheckedFormat;
    config["obligations"] = Object{{"format", Obligations}, {"operations", Object{}}};
  }
  graph.emplace_back(mainFunction(std::move(payload)));
  files.change("graph.json", Object{{"changes", std::move(graph)}});
  if (!laws.empty())
    files.change("contracts.json", Object{{"changes", std::move(laws)}});
  files.change("tests.json", Object{{"changes", tests(std::move(cases))}});
  files.change("package.json", manifest.value());
  files.change(Descriptor, config);
  files.finish();
  return Object{{"ok", true},
                {"root", files.root.string()},
                {"application", config},
                {"manifest", manifest.value()}};
}

Source Source::load(Files &files) {
  auto config = required(files, Descriptor);
  auto kind = config.at("kind").string();
  auto *transport = config.find("transport");
  auto *imports = config.find("imports");
  auto *policy = config.find("obligations");
  if (config.at("format") !=
          (policy ? ApplicationHost::CheckedFormat : ApplicationHost::Format) ||
      (kind != "service" && kind != "command") ||
      config.object().size() != 3 + size_t(imports != nullptr) +
                                    size_t(transport != nullptr) +
                                    size_t(policy != nullptr) ||
      (transport && kind != "service"))
    throw Error("application", "expected graphc.app/1 or graphc.app/2 with obligations, "
                               "kind, entry, optional imports and service transport");
  auto manifest = Manifest::parse(required(files, "package.json"));
  if (!manifest.module || !manifest.native.isNull() || !manifest.transport.isNull() ||
      !manifest.nativeDependency.empty())
    throw Error("application", "expected a graphc.package/1 root with a stable module UUID");
  Source source{std::move(manifest), config.at("entry").string(),
                kind == "service",   imports ? imports->object() : Object{},
                std::nullopt,        {}};
  if (policy) {
    if (policy->at("format") != packages::Obligations)
      throw Error("obligation_policy", "expected graphc.obligations/1");
    source.policy = *policy;
  }
  if (transport)
    source.transport = transport->string();
  for (auto name : {"graph.json", "tests.json"})
    source.documents.emplace(name, required(files, name));
  if (auto laws = files.document("contracts.json"))
    source.documents.emplace("contracts.json", std::move(*laws));
  return source;
}

NodeID Source::stage(Transaction &tx, const Installation &packages) {
  if (transport && (!manifest.dependencies.contains(*transport) ||
                    packages.lock.packages.at(*transport).manifest.transport.isNull()))
    throw Error("application", "expected a direct transport dependency");
  Object aliases;
  for (const auto &[name, value] : imports) {
    const auto &pair = value.array();
    if (pair.size() != 2 || !manifest.dependencies.contains(pair[0].string()))
      throw Error("package_import", "expected a direct [package, export] for " + name);
    const auto &exports = packages.libraries.at(pair[0].string()).api.exports;
    auto item = exports.find(pair[1].string());
    if (item == exports.end())
      throw Error("package_import", "unknown public export for " + name);
    aliases[name] = item->second.target.str();
  }
  auto batch = sourceBatch(*manifest.module, documents, false, std::move(aliases));
  auto locals = stageSources(tx, batch);
  if (!policy.isNull()) {
    if (auto *claims = policy.find("behavior")) {
      auto bound = claims->object();
      for (auto &[label, claim] : bound) {
        if (auto *ref = claim.find("id"); ref && ref->string().starts_with('$')) {
          auto fields = claim.object();
          auto *id = batch.at("refs").find(ref->string().substr(1));
          if (!id)
            throw Error("reference", "unknown behavior target " + ref->string());
          fields["id"] = *id;
          claim = std::move(fields);
        }
      }
      auto rules = policy.object();
      rules["behavior"] = std::move(bound);
      policy = std::move(rules);
    }
  }
  auto name = entry;
  if (name.starts_with('$')) {
    if (auto *ref = batch.at("refs").find(name.substr(1)))
      name = ref->string();
    else
      throw Error("reference", "unknown application entry " + entry);
  }
  auto id = NodeID::parse(name);
  if (std::ranges::find(locals, id) == locals.end() ||
      tx.find(id)->kind != NodeKind::Function)
    throw Error("entry", "application entry must be a local function", name);
  if (service) {
    auto shape = readSignature(tx.preview(), id);
    shape.capabilities.clear();
    if (shape.parameters.size() != 2 ||
        shape != serviceSignature(shape.parameters[1], shape.effects.memory))
      throw Error("service", "expected a service step with input and output", name);
  }
  return id;
}
} // namespace graphc::api::app
