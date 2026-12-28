#include "../Packages/Files.h"
#include "Application.h"
#include "graphc/API/JSON.h"
#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Runtime/Service.h"
#include <sys/stat.h>

namespace graphc::api::app {
namespace {
void checkReceipt(const Value &expected, const Object &actual) {
  auto compare = [](const Value &pin, const Object &built, std::string_view section) {
    for (const auto &[key, value] : built) {
      const auto *wanted = pin.find(key);
      if (!wanted || *wanted != value)
        throw Error("nonreproducible",
                    "build receipt differs at " + std::string(section) + key);
    }
    if (pin.object().size() != built.size())
      throw Error("build_receipt", "unexpected fields in build receipt");
  };
  for (const auto *section : {"inputs", "link", "output"}) {
    const auto *pin = expected.find(section);
    if (!pin)
      throw Error("build_receipt", "missing build receipt section " + std::string(section));
    compare(*pin, actual.at(section).object(), std::string(section) + ".");
  }
  if (expected.object().size() != actual.size())
    throw Error("build_receipt", "unexpected fields in build receipt");
}

Digest portableNativeResolution(Object resolution) {
  resolution.erase("digest");
  auto bindings = resolution.at("bindings").object();
  for (auto &[id, binding] : bindings) {
    auto fields = binding.object();
    fields.erase("library_dirs");
    binding = std::move(fields);
  }
  resolution["bindings"] = std::move(bindings);
  if (auto transport = resolution.find("transport");
      transport != resolution.end() && !transport->second.isNull()) {
    auto fields = transport->second.object();
    fields.erase("library_dirs");
    transport->second = std::move(fields);
  }
  return hash("native-build-resolution/1", encode(resolution));
}
} // namespace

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
             const Value *policy, const Reproduction *reproduction,
             std::optional<Digest> cachePins) {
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
                {"binary", destination.string()}};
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
    Object linkReceipt;
    auto *linkInputs = reproduction ? &linkReceipt : nullptr;
    if (!links.isNull()) {
      auto linked = packages::linkNative(
          engine.view(), engine, entry, units, options.target, links, destination, service,
          options.runner.memoryBytes, true, policy, host.adapterPolicy, {}, linkInputs);
      executable = linked.executable;
      result["adapter_trust"] = std::move(linked.trust);
      result["native"] = std::move(linked.resolution);
      auto document = dir / "links.json";
      packages::internal::replaceFile(document, {}, json(links) + "\n");
      result["link_document"] = document.string();
    } else {
      if (!host.adapterPolicy.isNull())
        throw Error("adapter_policy", "adapter evidence requires native bindings");
      if (cachePins && !service && !reproduction) {
        executable = linkCachedExecutable(engine.view(), entry, units, destination,
                                          options.runner.memoryBytes,
                                          {host.database, *cachePins, engine.invocation()});
      } else {
        auto link = service ? linkService : linkExecutable;
        executable = link(engine.view(), entry, units, destination,
                          options.runner.memoryBytes, linkInputs);
      }
    }
    result["bytes"] = executable.bytes;
    result["executable"] = executable.digest.hex();
    if (service)
      result["service"] = ServiceFormat;
    if (sig.effects.memory)
      result["memory_bytes"] = options.runner.memoryBytes;
    if (reproduction) {
      Object inputs{
          {"sources", reproduction->sources.hex()},
          {"lock", lock.digest().hex()},
          {"snapshot", engine.view().digest().hex()},
          {"entry", entry.str()},
          {"kind", service ? "service" : "command"},
          {"graphc", GRAPHC_VERSION},
          {"compiler", Object{{"mlir", GRAPHC_MLIR_VERSION},
                              {"llvm_ir", GRAPHC_IR_VERSION},
                              {"object", GRAPHC_OBJECT_VERSION}}},
          {"semantics", SemanticsVersion},
          {"target", options.target.identity()},
          {"worker", options.runner.identity()},
          {"solver", Object{{"timeout_ms", options.solver.timeoutMs},
                            {"resource_limit", options.solver.resourceLimit}}},
          {"evidence_policy", hash("release-policy/1", encode(options.policy.value())).hex()},
          {"application_policy",
           policy ? Value(packages::obligationDigest(*policy).hex()) : Value{}},
          {"adapter_policy",
           host.adapterPolicy.isNull()
               ? Value{}
               : Value(hash("adapter-policy/1", encode(host.adapterPolicy)).hex())}};
      if (auto native = result.find("native"); native != result.end())
        inputs["native_resolution"] = portableNativeResolution(native->second.object()).hex();
      auto checksum = linkReceipt.extract("sha256");
      Object receipt{{"format", NativeBuildReceipt},
                     {"inputs", std::move(inputs)},
                     {"link", std::move(linkReceipt)},
                     {"output", Object{{"object_set", artifact.hex()},
                                       {"sha256", std::move(checksum.mapped())},
                                       {"bytes", executable.bytes}}}};
      if (reproduction->expected)
        checkReceipt(*reproduction->expected, receipt);
      auto data = json(receipt) + "\n";
      if (data.size() > 1024 * 1024)
        throw Error("limit", "native build receipt exceeds 1 MiB");
      auto file = dir / "build-receipt.json";
      packages::internal::replaceFile(file, {}, data);
      result["build_receipt"] = file.string();
      result["build_digest"] = hash(NativeBuildReceipt, encode(receipt)).hex();
      result["reproduction_verified"] = reproduction->expected != nullptr;
    }
    executable.describe(result);
    return result;
  } catch (...) {
    std::error_code ignored;
    fs::remove_all(dir, ignored);
    throw;
  }
}
} // namespace graphc::api::app
