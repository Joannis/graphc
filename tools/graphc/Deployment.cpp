#include "Deployment.h"
#include "../Options.h"
#include <iostream>

namespace graphc::deploy {
Array usage() {
  return {"graphc deploy propose CONTROL DIR --fleet FILE --sign KEY --release ID --previous "
          "none|ID --probe FILE",
          "graphc deploy prepare NODE DIR --fleet FILE --sign KEY --proposal ID [--audit] "
          "[options]",
          "graphc deploy commit CONTROL DIR --fleet FILE --sign KEY --proposal ID --ready "
          "MEMBER=ID ...",
          "graphc deploy recover CONTROL DIR --fleet FILE --sign KEY --proposal ID",
          "graphc deploy activate NODE DIR --fleet FILE --decision ID [options]",
          "graphc deploy status LOCAL --fleet FILE",
          "graphc deploy run NODE --fleet FILE --decision ID [options] < request.json"};
}

Value command(int argc, char **argv) {
  constexpr auto invalid = "invalid deployment command, see graphc deploy --help";
  if (argc < 6)
    throw Error("usage", invalid);
  auto op = std::string_view(argv[2]);
  bool propose = op == "propose", prepare = op == "prepare", commit = op == "commit",
       recover = op == "recover", activate = op == "activate", run = op == "run",
       status = op == "status";
  if (!propose && !prepare && !commit && !recover && !activate && !run && !status)
    throw Error("usage", invalid);
  Path home(pathArgument(argv[3])), directory, key;
  if (!run && !status)
    directory = pathArgument(argv[4]);
  const char *fleetFile = nullptr, *health = nullptr;
  std::optional<Digest> release, proposal, decision, previous;
  Receipts ready;
  bool audit = false, observed = false;
  std::vector<char *> common{argv[0]};
  for (int i = directory.empty() ? 4 : 5; i < argc; ++i) {
    auto flag = std::string_view(argv[i]);
    auto next = [&] {
      if (++i >= argc)
        throw Error("usage", invalid);
      return argv[i];
    };
    if (flag == "--fleet" && !fleetFile)
      fleetFile = pathArgument(next());
    else if (flag == "--sign" && (prepare || propose || commit || recover) && key.empty())
      key = pathArgument(next());
    else if (flag == "--previous" && propose && !observed) {
      auto text = std::string_view(next());
      if (text != "none")
        previous = Digest::parse(text);
      observed = true;
    } else if (flag == "--probe" && propose && !health)
      health = pathArgument(next());
    else if (flag == "--release" && propose && !release)
      release = Digest::parse(next());
    else if (flag == "--proposal" && (prepare || commit || recover) && !proposal)
      proposal = Digest::parse(next());
    else if (flag == "--decision" && (activate || run) && !decision)
      decision = Digest::parse(next());
    else if (flag == "--audit" && prepare && !audit)
      audit = true;
    else if (flag == "--ready" && commit) {
      auto item = std::string_view(next());
      auto pos = item.find('=');
      if (!pos || pos == std::string_view::npos ||
          !ready.emplace(item.substr(0, pos), Digest::parse(item.substr(pos + 1))).second)
        throw Error("usage", "expected a distinct member=receipt per --ready");
    } else if (prepare || activate || run)
      collectOption(common, i, argc, argv);
    else
      throw Error("usage", invalid);
  }
  if (!fleetFile || (propose && (!release || !observed || !health)) ||
      ((prepare || propose || commit || recover) && key.empty()) ||
      ((prepare || commit || recover) && !proposal) || ((activate || run) && !decision))
    throw Error("usage", invalid);
  bool verbose = false;
  auto options = launchOptions(int(common.size()), common.data(), 1, &verbose);
  if (options.cache != CacheMode::Persistent || verbose)
    throw Error("usage", invalid);
  auto fleet = Fleet::parse(optionDocument(fleetFile, "fleet"));
  std::optional<std::string> init;
  if (!key.empty()) {
    auto pin = exchange::signerID(key);
    if (prepare)
      init = fleet.member(pin);
    else if (pin != fleet.coordinator)
      throw Error("untrusted", "expected coordinator signing key");
    else if (propose)
      init = Coordinator;
  }
  Local local(home, fleet, init);
  if (status)
    return local.status();
  if (propose)
    return deploy::propose(local, directory, key, *release, previous,
                           optionDocument(health, "health"));
  if (recover)
    return deploy::recover(local, directory, key, *proposal);
  if (commit)
    return deploy::commit(local, directory, key, *proposal, ready);
  if (prepare)
    return deploy::prepare(local, directory, key, *proposal, options, audit);
  if (activate)
    return deploy::activate(local, directory, *decision, options);
  std::string line;
  if (!readFrame(std::cin, line))
    throw Error("usage", "expected an invocation on stdin");
  return deploy::run(local, *decision, options, parseJSON(line));
}
} // namespace graphc::deploy
