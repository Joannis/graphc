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
  bool apply = std::string_view(argv[1]) == "apply";
  if (!apply && (argc < 4 || std::string_view(argv[3]).starts_with('-')))
    throw Error("usage", "graphc call DB graph.operation [--args JSON] [options]");
  std::vector<char *> common{argv[0]};
  const char *inlineArgs = nullptr;
  for (int i = apply ? 3 : 4; i < argc; ++i) {
    if (!apply && std::string_view(argv[i]) == "--args") {
      if (inlineArgs || i + 1 == argc || *argv[i + 1] == '-')
        throw Error("usage", "expected one --args JSON");
      inlineArgs = argv[++i];
    } else {
      collectOption(common, i, argc, argv);
    }
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1);
  Value args = Object{};
  if (inlineArgs)
    args = parseJSON(inlineArgs);
  else if (apply || !::isatty(STDIN_FILENO))
    args = readArguments();
  args.object();
  Store store(argv[2]);
  Session session(store, options);
  if (!apply)
    return session.call(argv[3], args);
  Object begin;
  for (const auto &[key, item] : args.object()) {
    if (key == "branch")
      begin[key] = item;
    else if (key != "changes" && key != "if_base")
      throw Error("field", "unexpected apply argument: " + key);
  }
  auto opened = session.call("graph.begin", begin);
  if (auto *base = args.find("if_base");
      base && base->integer() != opened.at("base").integer())
    throw Error("conflict", "branch base changed");
  auto tx = opened.at("tx");
  auto changed =
      session.call("graph.batch", Object{{"tx", tx}, {"changes", args.at("changes")}});
  auto result = session.call("graph.commit", Object{{"tx", tx}}).object();
  result["changes"] = changed.at("changes");
  result["staging_stats"] = changed.at("staging_stats");
  return result;
}

int serveCLI(int argc, char **argv) {
  auto options = launchOptions(argc, argv, 3);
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
