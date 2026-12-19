#include "graphc/Runtime/Tensor.h"
#include "Internal.h"
#include "graphc/Packages/Package.h"
#include "graphc/Verification/Library.h"

namespace graphc::api {
namespace {
struct Planner {
  Engine &engine;
  const SessionOptions &options;
  tensor::Placement placement{};
  Object objects{}, revisions{}, shaders{}, resolutions{};
  Array devices{}, reasons{};

  void pinCPU(NodeID kernel) {
    if (placement.units.contains(kernel))
      return;
    for (auto &unit : compileUnits(engine, kernel, options.jobs, UnitOutput::DigestOnly)) {
      placement.units.emplace(unit.id, unit.digest);
      objects[unit.id.str()] = unit.digest.hex();
      revisions[unit.id.str()] = engine.view().at(unit.id).revision.hex();
    }
  }

  void check(NodeID kernel, bool gpu) {
    pinCPU(kernel);
    auto key = kernel.str() + (gpu ? "/metal" : "/cpu");
    if (resolutions.contains(key))
      return;
    resolutions[key] = library::checkResolutions(
        engine, options.policy, kernel, false, options.runner.memoryBytes,
        gpu ? std::optional<std::string_view>("metal") : std::nullopt);
  }

  void place(const Value &step, std::string request, bool explicitStep) {
    auto decision = [&](std::string_view where, std::string reason) {
      placement.metal.push_back(where == "metal_checked");
      devices.emplace_back(where);
      reasons.emplace_back(std::move(reason));
    };
    auto *function = step.find("kernel");
    if (!function) {
      if (explicitStep && request != "auto" && request != "host" && request != "cpu")
        throw Error("device", "a tensor layout operation runs on the host");
      return decision("host", "index remapping");
    }
    std::set<NodeID> kernels{id(step, "kernel")};
    if (step.find("product"))
      kernels.insert(id(step, "product"));
    if (request != "cpu" && request != "auto" && request != "metal" &&
        request != "metal_checked")
      throw Error("device", "expected cpu, metal_checked or auto for tensor computation");
    auto cpu = [&](std::string why) {
      for (auto k : kernels)
        check(k, false);
      decision("cpu", std::move(why));
    };
    if (request == "cpu")
      return cpu("requested");
#ifndef __APPLE__
    if (request == "auto")
      return cpu("no Metal backend on this platform");
    throw Error("device", "Metal execution is unavailable on this platform");
#else
    if (request == "auto" && step.at("calls").unsignedInteger() < 256)
      return cpu("below 256 calls");
    Runner::ObjectPins eligible;
    try {
      for (auto k : kernels) {
        eligible.emplace(k, engine.run("metal", k).output);
        check(k, true);
      }
    } catch (const Error &e) {
      if (request == "auto" && (e.code == "accelerator" || e.code == "stale_profile" ||
                                e.code == "stale_resolution"))
        return cpu(e.what());
      throw;
    }
    for (auto &[k, d] : eligible) {
      placement.shaders.emplace(k, d);
      shaders[k.str()] = d.hex();
    }
    return decision("metal_checked", request == "auto"
                                         ? "eligible kernel with at least 256 calls"
                                         : "requested");
#endif
  }

  void select(const Value &layout, const Value &args) {
    auto &steps = layout.at("steps").array();
    auto *overrides = args.find("devices");
    if (overrides && (args.find("device") || overrides->array().size() != steps.size()))
      throw Error("device", "choose one device or exactly one device per step");
    auto device = text(args, "device", "cpu");
    if (device != "cpu" && device != "auto" && device != "metal" && device != "metal_checked")
      throw Error("device", "expected cpu, metal_checked or auto");
    for (size_t i = 0; i < steps.size(); ++i)
      place(steps[i], overrides ? overrides->array().at(i).string() : device, overrides);
  }
};
} // namespace

Value runTensor(Store &store, const Snapshot &graph, const SessionOptions &options,
                const Value &args, bool execute) {
  if (!options.target.isNative())
    throw Error("target", "tensor execution requires a native target");
  if (execute)
    for (auto &[key, _] : args.object())
      if (key != "args" && key != "device" && key != "devices" && key != "if_plan" &&
          key != "id" && key != "verbose" && key != "snapshot" && key != "branch")
        throw Error("arguments", "unexpected tensor execution field " + key);
  auto &node = graph.at(id(args));
  if (!library::is(node, tensor::Format))
    throw Error("tensor", "expected a committed graphc.tensor/1 environment", node.id.str());
  Object parameters;
  if (execute) {
    auto &inputs = args.at("args").array();
    if (inputs.size() != node.payload.at("inputs").array().size())
      throw Error("tensor", "incorrect tensor input count");
    Array shapes;
    for (auto &input : inputs)
      shapes.push_back(input.at("shape"));
    parameters["shapes"] = std::move(shapes);
  } else if (auto *shapes = args.find("shapes"))
    parameters["shapes"] = *shapes;

  Engine engine(store, graph, options.cache);
  (void)packages::installed(graph);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto lowered = engine.run("tensor_layout", node.id, parameters);
  auto layout = decode(lowered.bytes);
  auto report = verify(engine, options.policy, options.jobs);
  if (!report.ok()) {
    auto failure = report.value(engine).object();
    boundReport(failure, Object{});
    failure["status"] = "rejected";
    return failure;
  }
  Planner planner{engine, options};
  planner.select(layout, args);
  if (options.policy.global().contains(Requirement::Reproduce)) {
    Runner::ObjectPins checked;
    for (auto &item : report.artifacts)
      checked.emplace(id(item, "subject"), Digest::parse(item.at("object").string()));
    for (auto &[kernel, digest] : planner.placement.units)
      if (!checked.contains(kernel) || checked.at(kernel) != digest)
        throw Error("nonreproducible", "tensor object differs from release evidence",
                    kernel.str());
  }
  Object manifest{{"format", "graphc.tensor-plan/1"},
                  {"id", node.id.str()},
                  {"revision", node.revision.hex()},
                  {"layout", lowered.output.hex()},
                  {"executor", GRAPHC_TENSOR_EXECUTION_VERSION},
                  {"target", options.target.identity()},
                  {"runner", options.runner.identity()},
                  {"policy", options.policy.value()},
                  {"devices", planner.devices},
                  {"objects", std::move(planner.objects)},
                  {"revisions", std::move(planner.revisions)},
                  {"shaders", std::move(planner.shaders)},
                  {"resolutions", std::move(planner.resolutions)}};
  auto digest = hash("tensor/plan/1", encode(manifest)).hex();
  if (auto *pin = args.find("if_plan"); pin && *pin != digest)
    throw Error("stale_plan", "tensor layout, placement or approved code changed",
                node.id.str());
  Object result;
  if (execute) {
    // The persistent query is a reviewable layout, never a source of
    // untrusted indexing instructions. Regenerate and compare before use.
    auto plan = tensor::specialize(graph, node.payload, parameters.at("shapes").array());
    if (plan.value() != layout)
      throw Error("stale_plan", "cached tensor layout differs from the graph", node.id.str());
    result = tensor::execute(engine, options.runner, plan, planner.placement,
                             args.at("args").array());
  }
  bool verbose = flag(args, "verbose");
  result["id"] = node.id.str();
  result["plan"] = std::move(digest);
  result["devices"] = std::move(planner.devices);
  result["bindings"] = layout.at("bindings");
  result["commit"] = graph.id();
  result["stats"] = statistics(engine, verbose);
  if (!execute || verbose) {
    result["layout"] = std::move(layout);
    result["reasons"] = std::move(planner.reasons);
    result["manifest"] = std::move(manifest);
  }
  return result;
}

Object tensorHelp() {
  auto create = [](std::string_view id, std::string_view kind, Object data) {
    return Object{{"op", "graph.create"},
                  {"args", Object{{"kind", kind}, {"id", id}, {"payload", std::move(data)}}}};
  };
  auto kernel = [&](std::string_view id, std::string_view op) {
    return create(
        id, "function",
        Object{{"interface", Object{{"params", Array{"f32", "f32"}}, {"result", "f32"}}},
               {"effects", Array{}},
               {"body", Array{op, Array{"arg", 0}, Array{"arg", 1}}}});
  };
  Array shapes{Array{2, 3}, Array{3, 2}, Array{2}};
  Array args{Object{{"shape", shapes[0]}, {"values", Array{1, 2, 3, 4, 5, 6}}},
             Object{{"shape", shapes[1]}, {"values", Array{1, 0, 0, 1, 1, 1}}},
             Object{{"shape", shapes[2]}, {"values", Array{1, 2}}}};
  Array inputs{Object{{"type", "f32"}, {"shape", Array{"M", "K"}}},
               Object{{"type", "f32"}, {"shape", Array{"K", "N"}}},
               Object{{"type", "f32"}, {"shape", Array{"N"}}}};
  Array steps{Object{{"op", "matmul"},
                     {"args", Array{0, 1}},
                     {"kernel", "$sum"},
                     {"product", "$product"},
                     {"order", "tree"}},
              Object{{"op", "map"}, {"args", Array{2, 3}}, {"kernel", "$sum"}}};
  auto entry = create("$dense", "environment",
                      Object{{"format", tensor::Format},
                             {"inputs", inputs},
                             {"steps", steps},
                             {"outputs", Array{4}}});
  return {
      {"format", tensor::Format},
      {"changes", Array{kernel("$product", "mul"), kernel("$sum", "add"), entry}},
      {"shapes", shapes},
      {"args", args},
      {"expected", Array{5, 7, 11, 13}},
      {"workflow", "Commit changes, call graph.tensor_plan on the dense id with shapes, then "
                   "graph.execute with id, args, the same device preference and if_plan. "
                   "Row-major indices number inputs first, then step results."},
      {"steps",
       "map(kernel) broadcasts trailing axes. transpose(axes), reshape(shape), "
       "broadcast(shape) remap indices. reduce(axis,kernel,order) and "
       "matmul(product,kernel,order) require left or adjacent-pair tree with odd carry."},
      {"placement",
       "Choose cpu, metal_checked or auto, or supply devices per step. Layout steps run on "
       "host. Metal requires a supported platform and compares every lane against CPU."}};
}
} // namespace graphc::api
