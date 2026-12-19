#include "../Packages/Files.h"
#include "Application.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Runtime/Service.h"
#include <sys/stat.h>

namespace graphc::api::app {
Object execute(Engine &engine, const SessionOptions &options, const Value &request,
               NodeID entry, bool service, const Runner::ObjectPins *evidence,
               std::map<Digest, Output> &outputs) {
  auto sig = readSignature(engine.view(), entry);
  Array arguments;
  if (auto *args = request.find("args"))
    arguments = args->array();
  else if (service && sig.parameters[1] == Type::I64)
    arguments = {startEvent(), 0};
  sig.validate(arguments);
  std::optional<Input> input;
  if (auto *data = request.find("input")) {
    if (auto ref = FixtureRef::parse(*data))
      input.emplace(ref->read(engine));
    else
      input = Input::parse(*data);
  } else if (service)
    input.emplace("");
  if (sig.effects.input != bool(input))
    throw Error("effects", sig.effects.input ? "application needs an input snapshot"
                                             : "application does not accept input");
  std::string bytes;
  MemoryReport memory;
  ExternalCalls calls;
  calls.replay = request.find("replay");
  auto value =
      options.runner.execute(engine, entry, arguments, nullptr, input ? &*input : nullptr,
                             sig.effects.output ? &bytes : nullptr, evidence, calls, &memory);
  engine.event("jit_link");
  Object result{{"result", std::move(value)}, {"mode", service ? "service_step" : "command"}};
  if (engine.view().at(entry).payload.find("tasks"))
    result["mode"] = "task_group";
  if (input)
    result["input"] = input->identity();
  if (sig.effects.output) {
    Output captured(std::move(bytes));
    result["output"] = captured.page();
    outputs.try_emplace(captured.digest(), std::move(captured));
  }
  if (sig.effects.memory)
    result["memory"] = memory.value();
  calls.describe(result);
  return result;
}

Object build(Engine &engine, const SessionOptions &options, const packages::Lockfile &lock,
             NodeID entry, bool service, const std::optional<std::string> &transport,
             const fs::path &directory, const Runner::ObjectPins *evidence,
             const Value *policy) {
  if (!options.target.isNative())
    throw Error("target", "application executables require a native target");
  const auto &host = *options.application;
  auto sig = readSignature(engine.view(), entry);
  if (host.approvedPolicy && (!policy || !host.compile ||
                              packages::obligationDigest(*policy) != *host.approvedPolicy))
    throw Error("obligation_policy", "application policy differs from operator approval");
  if (!host.compile && host.links.isNull() && (transport || !sig.capabilities.empty()))
    throw Error("native_links",
                "the entry requires operator-supplied --native links or --adapters approval");
  auto units = compileUnits(engine, entry, options.jobs, UnitOutput::Object);
  if (evidence)
    for (auto &unit : units)
      if (!evidence->contains(unit.id) || evidence->at(unit.id) != unit.digest)
        throw Error("nonreproducible", "object differs from release evidence", unit.id.str());
  auto dir = directory / ("build-" + NodeID::random().str());
  if (::mkdir(dir.c_str(), 0700))
    throw Error("file", "cannot reserve private application build directory");
  auto destination = dir / "program";
  auto artifact = objectSet(engine.view(), options.target, units);
  Object result{{"artifact", artifact.hex()},
                {"units", units.size()},
                {"target", options.target.triple},
                {"binary", destination.string()},
                {"link_executions", 1}};
  try {
    auto links = host.compile ? host.compile(lock, dir) : host.links;
    if (host.approvedPolicy) {
      auto checked = links.object();
      checked["format"] = packages::ObligationLinks;
      checked.try_emplace("protocols", Object{});
      checked["entry"] = entry.str();
      checked["policy"] = host.approvedPolicy->hex();
      checked["obligations"] = *policy;
      links = std::move(checked);
    }
    if (transport && (!links.find("transport") || links.at("transport").isNull() ||
                      links.at("transport").at("package") != *transport))
      throw Error("native_links", "service requires the selected transport " + *transport);
    NativeExecutable executable{};
    if (!links.isNull()) {
      auto linked = packages::linkNative(
          engine.view(), engine, entry, units, options.target, links, destination, service,
          options.runner.memoryBytes, true, policy, host.adapterPolicy);
      executable = linked.executable;
      result["adapter_trust"] = std::move(linked.trust);
      result["native"] = std::move(linked.resolution);
      auto document = dir / "links.json";
      packages::internal::replaceFile(document, {}, json(links) + "\n");
      result["link_document"] = document.string();
    } else {
      if (!host.adapterPolicy.isNull())
        throw Error("adapter_policy", "adapter evidence requires native bindings");
      auto link = service ? linkService : linkExecutable;
      executable = link(engine.view(), entry, units, destination, options.runner.memoryBytes);
    }
    result["bytes"] = executable.bytes;
    result["executable"] = executable.digest.hex();
    if (service)
      result["service"] = ServiceFormat;
    if (sig.effects.memory)
      result["memory_bytes"] = options.runner.memoryBytes;
    return result;
  } catch (...) {
    std::error_code ignored;
    fs::remove_all(dir, ignored);
    throw;
  }
}
} // namespace graphc::api::app
