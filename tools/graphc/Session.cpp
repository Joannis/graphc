#include "../Options.h"
#include "graphc/API/JSON.h"
#include <iostream>
#include <unistd.h>

namespace graphc {
namespace {
Value readArguments() {
  std::string input, line;
  while (readFrame(std::cin, line)) {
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
                               nullptr, call, call);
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

int serveCLI(int argc, char **argv) {
  auto options = launchOptions(argc, argv, 3, nullptr, nullptr, true, true);
  Store store(argv[2]);
  Session session(store, options);
  std::string line;
  while (true) {
    try {
      if (!readFrame(std::cin, line))
        break;
      auto request = parseJSON(line);
      auto *args = request.find("args");
      if (request.object().size() != (args ? 2u : 1u))
        throw Error("field", "expected op and optional args");
      auto result = session.call(request.at("op").string(), args ? *args : Value(Object{}));
      std::cout << json(result) << std::endl;
    } catch (const Error &e) {
      std::cout << json(diagnostic(e)) << std::endl;
    }
  }
  return 0;
}
} // namespace graphc
