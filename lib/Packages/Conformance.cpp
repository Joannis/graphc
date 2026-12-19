#include "../Runtime/Process.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Capabilities.h"
#include "graphc/Runtime/Fixture.h"
#include <llvm/Support/MemoryBuffer.h>
#include <set>

namespace graphc::packages {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("adapter_probe", std::move(message));
}

// Use the public ABI at both sides. Equal bytes can have different hex
// spellings, and imported sequences are represented in canonical storage.
bool same(const Type &type, const Value &a, const Value &b) {
  if (type.collection())
    return type.encodeCollection(a) == type.encodeCollection(b);
  return type.flatten(a) == type.flatten(b);
}

struct Mode {
  bool consumes, creates, releases;
};
Mode ownership(const Value &resolution, const std::string &name) {
  for (auto &[id, binding] : resolution.at("bindings").object()) {
    if (!binding.at("grants").find(name))
      continue;
    auto &rule = binding.at("contract").at("operations").at(name).at("ownership");
    if (rule == "value")
      return {};
    auto &mode = rule.at("mode");
    auto *rules = resolution.find("protocols");
    auto *protocol = rules ? rules->find(name) : nullptr;
    return {mode != "create", mode == "create" || (protocol && protocol->find("retain")),
            mode == "release"};
  }
  throw Error("adapter_probe", "ungranted operation in observation");
}

void compare(const Signature &sig, const Value &resolution, const Value &expected,
             const Value &actual) {
  validateReplay(actual, sig.capabilities, 1);
  auto &want = expected.at("calls").array(), &have = actual.at("calls").array();
  require(want.size() == have.size(), "different live call count");
  // Nonces exist only in this comparison. Pair a fresh opaque result
  // with each fixture ticket, then enforce the same alias and release
  // relation at every subsequent borrow or transfer.
  std::map<std::string, std::string> active;
  std::set<std::string> issued, fixtures;
  for (size_t i = 0; i < want.size(); ++i) {
    auto &a = want[i], &b = have[i];
    auto &name = a.at("name").string();
    auto at = " at call " + std::to_string(i) + " (" + name + ")";
    require(b.at("name") == name, "unexpected operation" + at);
    auto mode = ownership(resolution, name);
    auto &interface = sig.capabilities.at(name);
    auto &first = a.at("args").array(), &second = b.at("args").array();
    if (mode.consumes) {
      auto live = active.find(encode(first.at(0)));
      require(live != active.end() && live->second == encode(second.at(0)),
              "different ticket" + at);
      if (mode.releases)
        active.erase(live);
    }
    for (size_t j = mode.consumes; j < first.size(); ++j)
      require(same(interface.parameters.at(j), first[j], second[j]),
              "different argument " + std::to_string(j) + at);
    auto &left = a.at("result"), &right = b.at("result");
    if (mode.creates) {
      auto handle = encode(right), token = encode(left);
      require(issued.insert(handle).second && fixtures.insert(token).second,
              "ticket is not fresh" + at);
      active.emplace(std::move(token), std::move(handle));
    } else
      require(same(interface.result, left, right), "different live result" + at);
  }
  require(active.empty(), "resource still live after the last operation");
}

struct Case {
  NodeID id;
  std::vector<std::string> command;
  std::string input;
};
} // namespace

Object probeAdapters(Engine &engine, const Value &resolution,
                     const NativeExecutable &executable, const std::filesystem::path &program,
                     const Value &request, std::chrono::milliseconds timeout) {
  require(request.object().size() == 5 && request.at("format") == "graphc.adapter-probes/1",
          "expected graphc.adapter-probes/1, environment, options, grants and tests");
  auto &environment = request.at("environment").string();
  auto &tests = request.at("tests").array();
  require(Type::validLabel(environment) && !tests.empty() && tests.size() <= 32,
          "expected a named public fixture environment and 1..32 tests");
  auto entry = NodeID::parse(resolution.at("entry").string());
  auto sig = readSignature(engine.view(), entry);
  require(!resolution.at("service").boolean(), "services cannot record native calls");
  auto path = std::filesystem::absolute(program).string();
  std::vector<std::string> base{path, "--probe-stream"};
  for (auto &[k, v] : request.at("options").object()) {
    require(Type::validLabel(k) && !v.string().empty() && v.string().size() <= 4096 &&
                v.string().find('\0') == std::string::npos,
            "invalid probe option");
    base.insert(base.end(), {"--option", k, v.string()});
  }
  for (auto &grant : request.at("grants").array())
    base.insert(base.end(), {"--grant", grant.string()});

  // Validate every pin before the first effect. The live phase is never
  // placed behind a query cache or replayed as a new observation.
  std::vector<Case> work;
  std::set<NodeID> seen;
  size_t remaining = 16 * 1024 * 1024;
  for (auto &pin : tests) {
    auto id = NodeID::parse(pin.at("id").string());
    auto plan = adapterPlan(engine, id);
    require(seen.insert(id).second && plan.at("test") == pin &&
                plan.at("entry") == entry.str(),
            "stale, duplicate or wrong-entry adapter test");
    require(plan.at("grants") == request.at("grants"),
            "expected the exact sorted grant list");
    auto &payload = engine.view().at(id).payload;
    auto &item = work.emplace_back(Case{id, base, {}});
    if (auto *input = payload.find("input")) {
      if (auto fixture = FixtureRef::parse(*input))
        item.input = fixture->read(engine);
      else
        item.input = Input::parse(*input).bytes();
    }
    size_t bytes = item.input.size();
    for (auto &arg : payload.at("args").array()) {
      auto text = json(arg);
      require(text.size() <= 65536, "probe argument exceeds 64 KiB");
      bytes += text.size();
      item.command.emplace_back(std::move(text));
    }
    require(bytes <= remaining, "probe input exceeds 16 MiB");
    remaining -= bytes;
  }
  for (auto &item : work) {
    auto binary = llvm::MemoryBuffer::getFile(path, false, false);
    require(binary && (*binary)->getBufferSize() == executable.bytes &&
                hash("executable", (*binary)->getBuffer()) == executable.digest,
            "linked executable changed before the probe");
    std::string_view input = item.input;
    auto output = detail::supervise(
        detail::ProcessKind::Provider, std::move(item.command), std::span(&input, 1),
        std::chrono::steady_clock::now() + timeout, MaxReplayBytes + 1024 * 1024);
    auto line = output.find('\n');
    require(line != std::string::npos && line <= MaxReplayBytes, "missing live transcript");
    auto &payload = engine.view().at(item.id).payload;
    try {
      auto trace = parseJSON(std::string_view(output).substr(0, line));
      compare(sig, resolution, payload.at("replay"), trace);
      auto actual = parseJSON(std::string_view(output).substr(line + 1));
      require(same(sig.result, actual, payload.at("expected")), "different command result");
    } catch (const Error &e) {
      throw Error("adapter_probe",
                  e.code == "adapter_probe" ? e.what() : "invalid typed child response",
                  item.id.str());
    }
  }
  auto trust = adapterTrust(engine, resolution);
  Object observed{{"format", "graphc.adapter-observation/1"},
                  {"status", "passed"},
                  {"entry", entry.str()},
                  {"environment", environment},
                  {"target", resolution.at("target")},
                  {"providers", trust.at("identities")},
                  {"executable", executable.digest.hex()},
                  {"resolution", resolution.at("digest")},
                  {"tests", tests},
                  {"live_executions", work.size()}};
  observed["digest"] = hash("adapter-observation/1", encode(observed)).hex();
  return observed;
}
} // namespace graphc::packages
