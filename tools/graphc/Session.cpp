#include "../Options.h"
#include "Console.h"
#include "LiveServer.h"
#include "graphc/API/JSON.h"
#include <csignal>
#include <iostream>
#include <unistd.h>

namespace graphc {
namespace {
Value readArguments() {
  std::string input, line;
  while (console::read(line)) {
    if (input.size() + line.size() + 1 > 1024 * 1024)
      throw Error("limit", "request exceeds 1 MiB");
    input += line;
    input += '\n';
  }
  return input.empty() ? Value(Object{}) : parseJSON(input);
}
} // namespace

Value oneShot(int argc, char **argv) {
  bool call = std::string_view(argv[1]) == "call";
  bool preview = std::string_view(argv[1]) == "preview";
  if (call && (argc < 4 || std::string_view(argv[3]).starts_with('-')))
    throw Error("usage", "graphc call DB graph.operation [--args JSON] [options]");
  std::vector<char *> common{argv[0]};
  const char *inlineArgs = nullptr;
  for (int i = call ? 4 : 3; i < argc; ++i) {
    if (call && std::string_view(argv[i]) == "--args") {
      if (inlineArgs || i + 1 == argc || *argv[i + 1] == '-')
        throw Error("usage", "expected one --args JSON");
      inlineArgs = argv[++i];
    } else {
      collectOption(common, i, argc, argv);
    }
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, nullptr,
                               nullptr, call, call, call);
  Value args = Object{};
  if (inlineArgs)
    args = parseJSON(inlineArgs);
  else if (!call || !::isatty(STDIN_FILENO))
    args = readArguments();
  args.object();
  Store store(argv[2]);
  Session session(store, options);
  if (call)
    return session.call(argv[3], args);
  if (args.find("steps")) {
    if (args.find("tx") || args.find("preview"))
      throw Error("field", "preview and apply manage their own transaction and preview mode");
    if (preview)
      return session.call("graph.refactor", args);
    auto plan = args.object();
    Object begin;
    if (auto branch = plan.extract("branch"))
      begin.insert(std::move(branch));
    auto opened = session.call("graph.begin", begin);
    plan["tx"] = opened.at("tx");
    plan["preview"] = false;
    auto staged = session.call("graph.refactor", std::move(plan));
    if (!staged.at("staged").boolean())
      return staged;
    auto result = session.call("graph.commit", Object{{"tx", opened.at("tx")}}).object();
    result["refactor"] = std::move(staged);
    return result;
  }
  if (preview)
    return session.call("graph.preview", args);
  Object begin;
  for (const auto &[key, item] : args.object()) {
    if (key == "branch")
      begin[key] = item;
    else if (key != "changes" && key != "if_base" && key != "if_review" && key != "refs" &&
             key != "summary_only")
      throw Error("field", "unexpected apply argument: " + key);
  }
  auto opened = session.call("graph.begin", begin);
  if (auto *base = args.find("if_base");
      base && base->integer() != opened.at("base").integer())
    throw Error("conflict", "branch base changed");
  auto tx = opened.at("tx");
  Object batch{{"tx", tx}, {"changes", args.at("changes")}};
  for (auto key : {"if_review", "refs", "summary_only"})
    if (auto *item = args.find(key))
      batch[key] = *item;
  auto changed = session.call("graph.batch", std::move(batch));
  auto result = session.call("graph.commit", Object{{"tx", tx}}).object();
  for (auto key : {"changes", "change_count", "generated", "refs", "staging_stats"})
    if (auto *item = changed.find(key))
      result[key] = *item;
  return result;
}

namespace {
volatile std::sig_atomic_t interrupted = 0;
void interruptAsync(int) { interrupted = 1; }
} // namespace

int asyncCLI(int argc, char **argv) {
  Object activation;
  bool interactive = false, verbose = false;
  std::vector<char *> common{argv[0]};
  for (int i = 3; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (flag == "--interactive" && !interactive)
      interactive = true;
    else if (flag == "--root" || flag == "--branch" || flag == "--state") {
      if (++i == argc)
        throw Error("usage", "missing async option value");
      auto key = flag == "--root" ? "id" : flag == "--state" ? "state" : "branch";
      if (!activation
               .emplace(key,
                        flag == "--state" ? parseJSON(argv[i]) : Value(pathArgument(argv[i])))
               .second)
        throw Error("usage", "duplicate async option");
    } else
      collectOption(common, i, argc, argv);
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, &verbose);
  if (!activation.contains("id"))
    throw Error("usage", "graphc async requires --root UUID");
  if (!std::filesystem::is_regular_file(argv[2]))
    throw Error("database", "async requires an existing store");
  std::string line;
  if (!activation.contains("state")) {
    if (!console::read(line))
      throw Error("usage", "provide initial state as the first JSON line or with --state");
    activation["state"] = parseJSON(line);
  }
  activation["verbose"] = verbose;
  Store store(argv[2]);
  Session session(store, options);
  struct sigaction action{};
  action.sa_handler = interruptAsync;
  if (sigemptyset(&action.sa_mask) || sigaction(SIGTERM, &action, nullptr) ||
      sigaction(SIGINT, &action, nullptr))
    throw Error("async", "cannot install cancellation handlers");
  auto current = session.call("graph.async_start", activation);
  if (!current.find("instance")) {
    console::reply(current);
    return 2;
  }
  if (interactive || verbose)
    console::reply(current);
  auto pins = [&] {
    return Object{{"instance", current.at("instance")}, {"sequence", current.at("sequence")}};
  };
  bool consumed = false;
  while (!interrupted && !consumed) {
    try {
      auto args = pins();
      if (interactive) {
        if (!console::read(line))
          break;
        auto input = parseJSON(line);
        if (input.object().size() != 1)
          throw Error("field", "expected send, poll, status or cancel");
        if (auto *send = input.find("send")) {
          args["event"] = *send;
          current = session.call("graph.async_send", args);
        } else if (auto *wait = input.find("poll")) {
          args["wait_ms"] = *wait;
          current = session.call("graph.async_poll", args);
        } else if (input.find("status") && input.at("status").boolean()) {
          args.erase("sequence");
          current = session.call("graph.async_status", args);
        } else if (input.find("cancel") && input.at("cancel").boolean())
          break;
        else
          throw Error("field", "expected send, poll, status or cancel");
      } else {
        args["wait_ms"] = 100;
        current = session.call("graph.async_poll", args);
      }
      consumed = current.at("terminal").boolean() && current.at("available").integer() == 0;
      if (interactive || consumed || !current.at("events").array().empty())
        console::reply(current);
    } catch (const console::Failure &error) {
      if (interrupted && error.code == "input")
        break;
      throw;
    } catch (const Error &error) {
      if (!interactive || !std::cin.good())
        throw;
      console::reply(diagnostic(error));
    }
  }
  auto final = session.call("graph.async_close", pins());
  if (!consumed)
    console::reply(final);
  auto &status = final.at("status");
  return status == "done" ? 0 : status == "cancelled" ? 130 : status == "timeout" ? 124 : 2;
}

int liveCLI(int argc, char **argv) {
  LiveServer::Options endpoint;
  Object activation;
  bool follow = false, verbose = false, resume = false;
  std::vector<char *> common{argv[0]};
  for (int i = 3; i < argc; ++i) {
    std::string_view flag(argv[i]);
    if (endpoint.take(i, argc, argv))
      continue;
    if (flag == "--follow" && !follow) {
      follow = true;
    } else if (flag == "--checkpoint" || flag == "--resume" || flag == "--rebind") {
      if (++i == argc ||
          !activation
               .emplace(flag == "--rebind" ? "if_head" : "checkpoint", pathArgument(argv[i]))
               .second)
        throw Error("usage", "missing or duplicate checkpoint option");
      resume |= flag == "--resume";
      if (flag == "--rebind")
        activation["rebind"] = true;
    } else if (flag == "--root" || flag == "--branch" || flag == "--check" ||
               flag == "--state") {
      if (++i == argc)
        throw Error("usage", "missing live option value");
      auto key = flag == "--root"     ? "id"
                 : flag == "--branch" ? "branch"
                 : flag == "--check"  ? "state_check"
                                      : "state";
      if (!activation
               .emplace(key,
                        flag == "--state" ? parseJSON(argv[i]) : Value(pathArgument(argv[i])))
               .second)
        throw Error("usage", "duplicate live option");
    } else
      collectOption(common, i, argc, argv);
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, &verbose,
                               nullptr, false, false, true);
  if (resume && (activation.contains("id") || activation.contains("state") ||
                 activation.contains("branch") || activation.contains("state_check")))
    throw Error("usage", "--resume restores its own entry, state, branch and checker");
  if (!resume && (!activation.contains("id") || activation.contains("rebind")))
    throw Error("usage", "provide --root UUID or --resume NAME [--rebind HEAD]");
  if (activation.contains("checkpoint") && options.liveStore.empty())
    throw Error("usage", "a checkpoint requires --live-store DB");
  if (!std::filesystem::is_regular_file(argv[2]))
    throw Error("database", "live requires an existing store");
  std::string line;
  std::unique_ptr<LiveServer> server;
  if (!endpoint.listen.empty())
    server = std::make_unique<LiveServer>(endpoint);
  else if (endpoint.clients || endpoint.ioMs || endpoint.drainMs)
    throw Error("usage", "listener limits require --listen");
  if (server && !resume && !activation.contains("state"))
    activation["state"] = server->initialState();
  if (!resume && !activation.contains("state")) {
    if (!console::read(line))
      throw Error("usage", "provide initial state as the first JSON line or with --state");
    activation["state"] = parseJSON(line);
  }
  activation["verbose"] = verbose;
  Store store(argv[2]);
  Session session(store, options);
  auto current = session.call(resume ? "graph.live_resume" : "graph.live_start", activation);
  if (!server || !current.at("ok").boolean())
    console::reply(current);
  if (!current.at("ok").boolean())
    return 2;
  auto handle = current.at("instance");
  auto refresh = [&] {
    current = session.call("graph.live_status", Object{{"instance", handle}});
  };
  auto pins = [&] {
    return Object{{"instance", handle},
                  {"generation", current.at("generation")},
                  {"sequence", current.at("sequence")},
                  {"verbose", verbose}};
  };
  auto change = [&](const Value &args) {
    auto fields = pins();
    for (auto &[key, value] : args.object())
      if (!fields.emplace(key, value).second)
        throw Error("field", "the live host supplies " + key);
    auto result = session.call("graph.reload", fields);
    refresh();
    return result;
  };
  auto event = [&](const Value &request) -> Value {
    auto &object = request.object();
    if (!request.find("event") || object.size() != 1u + bool(request.find("input")) +
                                                       bool(request.find("pinned")) +
                                                       bool(request.find("request_id")))
      throw Error("field", "expected event with optional request_id, input or pinned");
    bool pinned = request.find("pinned") && request.at("pinned").boolean();
    Object body{{"event", request.at("event")}};
    if (auto *input = request.find("input"))
      body["input"] = *input;
    if (bool(request.find("request_id")) != bool(current.find("checkpoint")))
      throw Error("checkpoint", "supply request_id exactly when running from a checkpoint");
    if (auto *key = request.find("request_id")) {
      body["request_id"] = *key;
      // A retry must recover the committed action before following a
      // branch that might now have incompatible code or fail verification.
      if (follow && !pinned) {
        auto check = body;
        check["instance"] = handle;
        auto previous = session.call("graph.live_receipt", check);
        if (previous.at("found").boolean())
          return previous;
      }
    }
    Value reloaded;
    if (follow && !pinned) {
      auto head = store.headID(current.at("branch").string());
      if (head != current.at("commit").integer()) {
        reloaded = change(Object{{"snapshot", head}});
        if (!reloaded.at("ok").boolean())
          return reloaded;
      }
    }
    auto step = pins();
    step.merge(body);
    auto answer = session.call("graph.live_step", step).object();
    refresh();
    if (!reloaded.isNull())
      answer["reloaded_from"] = reloaded.at("previous");
    return answer;
  };
  auto dispatch = [&](const Value &request) -> Value {
    if (request.object().size() == 1) {
      if (auto *reload = request.find("reload"))
        return change(*reload);
      if (auto *get = request.find("output"))
        return session.call("graph.output", *get);
      if (auto *key = request.find("receipt"))
        return session.call("graph.live_receipt",
                            Object{{"instance", handle}, {"request_id", *key}});
      if (request.find("status") && request.at("status") == true) {
        refresh();
        return current;
      }
    }
    return event(request);
  };
  if (server) {
    auto network = [&](const Value &request) -> Value {
      if (auto *offset = request.find("offset")) {
        // Paging may recover an existing capture only, never create a step.
        auto args = request.object();
        args.erase("offset");
        args["instance"] = handle;
        auto prior = session.call("graph.live_receipt", args).object();
        if (!prior.contains("output"))
          throw Error("output", "no matching committed output");
        prior["output"] =
            session.call("graph.output", Object{{"digest", prior.at("output").at("digest")},
                                                {"offset", *offset}});
        return prior;
      }
      return event(request);
    };
    auto drained = server->run(LiveServer::Protocol::Events, current, dispatch, network);
    console::reply(drained);
    return 0;
  }
  while (true) {
    try {
      if (!console::read(line))
        break;
      console::reply(dispatch(parseJSON(line)));
    } catch (const console::Failure &) {
      throw;
    } catch (const Error &error) {
      refresh();
      auto failure = diagnostic(error).object();
      failure["active"] = current;
      console::reply(failure);
    }
  }
  return 0;
}

int serveCLI(int argc, char **argv) {
  auto options = launchOptions(argc, argv, 3, nullptr, nullptr, true, true, true);
  Store store(argv[2]);
  Session session(store, options);
  std::string line;
  while (true) {
    try {
      if (!console::read(line))
        break;
      auto request = parseJSON(line);
      auto *args = request.find("args");
      if (request.object().size() != (args ? 2u : 1u))
        throw Error("field", "expected op and optional args");
      auto result = session.call(request.at("op").string(), args ? *args : Value(Object{}));
      console::reply(result);
    } catch (const console::Failure &) {
      throw;
    } catch (const Error &e) {
      console::reply(diagnostic(e));
    }
  }
  return 0;
}
} // namespace graphc
