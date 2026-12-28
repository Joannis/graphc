#include "Internal.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Packages/Native.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Semantics/Tasks.h"
#include "graphc/Verification/Library.h"

namespace graphc {
Value Session::execute(const Value &args, const std::atomic<bool> *cancel,
                       std::chrono::steady_clock::time_point deadline) {
  outputs.clear();
  streamOutput.reset();
  auto graph = view(args);
  if (args.find("id") && library::is(graph.at(api::id(args)), tensor::Format))
    return api::runTensor(store, graph, options, args, true, {cancel, deadline});
  if (args.find("devices") || args.find("if_plan"))
    throw Error("arguments", "devices and if_plan require a tensor environment");
  auto runner = options.runner;
  auto device = api::text(args, "device", "cpu");
  auto backend = deviceQuery(device);
  if (device != "cpu" && backend.empty())
    throw Error("device", "expected cpu, metal, metal_checked, adreno, cuda, rocm or qnn");
  if (device != "cpu" && (args.find("input") || args.find("input_digest") ||
                          args.find("stream") || args.find("replay") || args.find("live")))
    throw Error("device", "accelerator execution takes pure argument rows only");
  if (auto *budget = args.find("memory_bytes")) {
    auto amount = budget->unsignedInteger();
    if (amount > runner.memoryBytes)
      throw Error("limit", "memory_bytes exceeds the session budget");
    runner.memoryBytes = amount;
  }
  Engine engine(store, std::move(graph), options.cache, {cancel, deadline});
  if (!api::flag(args, "live"))
    (void)packages::installed(engine.view());
  registerVerification(engine, options.target, runner, options.solver);
  auto subject = api::selectedFunction(engine, args);
  if (api::flag(args, "live"))
    packages::checkProviderExecution(engine.view(), subject);
  auto *inputs = args.find("inputs");
  if (bool(args.find("args")) == bool(inputs))
    throw Error("arguments", "supply exactly one of args or inputs", subject.str());
  Object result{{"id", subject.str()}};
  std::optional<Runner::ObjectPins> pins;
  std::optional<Digest> kernel;
  if (options.policy.requiresTranslation()) {
    auto report = verify(engine, options.policy, options.jobs);
    if (!report.ok()) {
      auto failure = report.value(engine).object();
      api::boundReport(failure, Object{});
      failure["status"] = "rejected";
      return failure;
    }
    if (device != "cpu")
      kernel = report.reviewedShader(backend == "metal" ? "metal_checked" : backend, subject);
    pins = report.reviewedObjects().selection(engine, subject, options.jobs);
    options.policy.identify(result, "verified_policy");
  }
  auto *verified = pins ? &*pins : nullptr;
  if (auto tasks = taskSchedule(engine.view(), subject); !tasks.isNull())
    result["tasks"] = describeTasks(tasks);
  auto resolutions = library::checkResolutions(
      engine, options.policy, subject, api::flag(args, "live"), runner.memoryBytes,
      backend.empty() ? std::nullopt : std::optional(backend));
  if (!resolutions.empty())
    result["resolutions"] = std::move(resolutions);
  std::optional<Input> supplied;
  const Input *input = nullptr;
  if (auto *data = args.find("input")) {
    if (auto ref = FixtureRef::parse(*data))
      supplied.emplace(ref->read(engine));
    else
      supplied = Input::parse(*data);
    input = &*supplied;
    result["input"] = input->identity();
  } else if (auto *digest = args.find("input_digest")) {
    const auto &stored = requireInput(*digest);
    input = &stored.snapshot;
    result["input"] = stored.identity;
  }

  if (auto *stream = args.find("stream")) {
    if (inputs || args.at("args").array().size() != 1 || args.find("live") ||
        args.find("replay"))
      throw Error("arguments", "a stream requires one initial state and no external calls");
    StreamOptions settings;
    std::vector<FixtureRef> fixtures;
    for (const auto &[key, value] : stream->object()) {
      if (key == "chunk_bytes")
        settings.chunkBytes = value.unsignedInteger();
      else if (key == "lines")
        settings.lines = value.boolean();
      else if (key == "input_limit")
        settings.inputLimit = value.unsignedInteger();
      else if (key == "output_limit")
        settings.outputLimit = value.unsignedInteger();
      else if (key == "fixtures") {
        if (input || value.array().size() > protocol::MaxStreamPages)
          throw Error("arguments", "use a single input or up to 65536 ordered fixtures");
        for (const auto &entry : value.array()) {
          auto ref = FixtureRef::parse(entry);
          if (!ref)
            throw Error("arguments", "expected a pinned fixture reference");
          fixtures.push_back(*ref);
        }
      } else {
        throw Error("field", "unknown stream option " + key);
      }
    }
    if (!input && !stream->find("fixtures"))
      throw Error("effects", "supply input, input_digest or stream.fixtures");
    std::string storage;
    std::string_view bytes = input ? input->bytes() : std::string_view{};
    size_t index = 0;
    auto read = [&](std::span<char> buffer, auto deadline) {
      while (bytes.empty() && index < fixtures.size()) {
        if (std::chrono::steady_clock::now() >= deadline)
          throw Error("timeout", "stream fixture deadline reached");
        storage = fixtures[index++].read(engine);
        bytes = storage;
      }
      size_t count = std::min(buffer.size(), bytes.size());
      bytes.copy(buffer.data(), count);
      bytes.remove_prefix(count);
      return count;
    };
    streamOutput = runner.stream(engine, subject, args.at("args").array().front(), read,
                                 settings, verified);
    engine.event("jit_link");
    auto response = streamOutput->value().object();
    response["id"] = subject.str();
    if (verified)
      options.policy.identify(response, "verified_policy");
    if (result.contains("resolutions"))
      response["resolutions"] = std::move(result.at("resolutions"));
    response["stats"] = statistics(engine, api::flag(args, "verbose"));
    return response;
  }

  std::vector<Runner::Row> cases;
  if (inputs) {
    const auto &rows = inputs->array();
    if (rows.empty() || rows.size() > protocol::MaxCases)
      throw Error("limit", "expected 1..256 input arrays", subject.str());
    cases.reserve(rows.size());
    for (const auto &row : rows)
      cases.emplace_back(row.array());
  } else {
    cases.emplace_back(args.at("args").array());
  }

  if (device != "cpu") {
    Object observation;
    auto values = runner.executeAccelerator(engine, subject, cases, device, observation,
                                            nullptr, verified, kernel);
    result["accelerator"] = std::move(observation);
    if (inputs)
      result["results"] = std::move(values);
    else
      result["result"] = std::move(values.front());
    result["stats"] = statistics(engine, api::flag(args, "verbose"));
    return result;
  }

  std::vector<std::string> captured;
  bool live = api::flag(args, "live");
  if (live && !options.grants)
    throw Error("capability_denied", "this session has no live grants", subject.str());
  Value recording;
  ExternalCalls calls{live ? &*options.grants : nullptr, args.find("replay"), &recording};
  std::vector<MemoryReport> memory;
  auto values = runner.executeRows(engine, subject, cases, nullptr, input, &captured,
                                   verified, calls, &memory, cancel, deadline);
  if (!memory.empty()) {
    if (inputs) {
      Array reports;
      for (const auto &report : memory)
        reports.emplace_back(report.value());
      result["memory"] = std::move(reports);
    } else {
      result["memory"] = memory.front().value();
    }
  }
  calls.describe(result);
  engine.event("jit_link");
  if (inputs)
    result["results"] = std::move(values);
  else
    result["result"] = std::move(values.front());

  if (!captured.empty()) {
    // Limit the initial payload across the entire batch. The caller can
    // fetch a full window from any selected row without another JIT link.
    Array pages;
    for (auto &bytes : captured) {
      Output output(std::move(bytes));
      auto digest = output.digest();
      auto stored = outputs.try_emplace(digest, std::move(output));
      pages.push_back(stored.first->second.page(0, 4096 / captured.size()));
    }
    if (inputs)
      result["outputs"] = std::move(pages);
    else
      result["output"] = std::move(pages.front());
  }
  result["stats"] = statistics(engine, api::flag(args, "verbose"));
  return result;
}
} // namespace graphc
