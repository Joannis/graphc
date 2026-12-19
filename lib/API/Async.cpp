#include "graphc/Runtime/Async.h"
#include "Internal.h"
#include "graphc/Verification/Library.h"

namespace graphc::api {
struct AsyncInstance {
  size_t workers;
  std::unique_ptr<AsyncRun> run;
};

Object asyncHelp() {
  auto sig = AsyncPlan::interface(Type::I64);
  auto eventKind = sig.parameters.front().part(0).value();
  auto actionKind = AsyncPlan::actions(Type::I64).part(0).value();
  Value event = Array{"arg", 0}, state = Array{"arg", 1};
  auto on = [&](std::string_view kind) {
    return Array{"eq", Array{"field", event, "kind"}, Array{"literal", eventKind, kind}};
  };
  auto action = [&](std::string_view kind, Value peer, Value value) {
    return Array{"record", Object{{"kind", Array{"literal", actionKind, kind}},
                                  {"peer", peer},
                                  {"timeout_ms", 0},
                                  {"value", value}}};
  };
  auto create = [](std::string_view name, std::string_view kind, Value payload) {
    return Object{
        {"op", "graph.create"},
        {"args", Object{{"id", name}, {"kind", kind}, {"payload", std::move(payload)}}}};
  };
  auto handler = [&](std::string_view name, Value choice) {
    auto payload = sig.description();
    payload["body"] =
        Array{"record", Object{{"state", state}, {"action", std::move(choice)}}};
    return create(name, "function", std::move(payload));
  };
  auto parent =
      handler("$parent", Array{"if", on("start"), action("spawn", 1, state),
                               Array{"if", on("spawned"),
                                     action("join", Array{"field", event, "peer"}, state),
                                     action("done", 0, Array{"field", event, "value"})}});
  auto child = handler("$child", action("done", 0, Array{"add", state, 1}));
  auto entry = create("$tree", "environment",
                      Object{{"format", AsyncPlan::Format},
                             {"handlers", Array{"$parent", "$child"}},
                             {"workers", 2},
                             {"tasks", 8},
                             {"mailbox", 4},
                             {"steps", 64},
                             {"deadline_ms", 5000}});
  return {{"format", AsyncPlan::Format},
          {"changes", Array{parent, child, entry}},
          {"handler", sig.description()},
          {"event_kinds", eventKind},
          {"action_kinds", actionKind},
          {"workflow",
           "Stage and commit changes. Call graph.async_start with the tree id and state 41. "
           "Poll using instance, sequence and wait_ms until terminal. Expect result 42. "
           "Call graph.async_close with the last sequence. External events enter the root "
           "with peer 0."},
          {"rules",
           "Spawn peer indexes handlers. Task IDs start at 1. Join peer 0 selects any child. "
           "Receive peer -1 matches any sender. Timed waits use timeout_ms. Messages and "
           "state share one inline type."}};
}
} // namespace graphc::api

namespace graphc {
Value Session::async(std::string_view op, const Value &args) {
  using namespace api;
  if (op != "graph.async_start") {
    auto handle = text(args, "instance");
    auto it = asynchronous.find(handle);
    if (it == asynchronous.end())
      throw Error("instance", "unknown or closed async instance");
    auto &run = *it->second->run;
    Object result;
    if (op == "graph.async_status")
      result = run.status();
    else {
      auto sequence = args.at("sequence").unsignedInteger();
      if (op == "graph.async_poll")
        result = run.poll(sequence,
                          args.find("wait_ms") ? args.at("wait_ms").unsignedInteger() : 0,
                          args.find("limit") ? args.at("limit").unsignedInteger() : 32);
      else if (op == "graph.async_send")
        result = run.send(sequence, args.at("event"));
      else {
        result = run.cancel(sequence);
        asynchronous.erase(it);
      }
    }
    result["instance"] = handle;
    return result;
  }
  if (!options.target.isNative())
    throw Error("target", "async workers require a native target");
  auto graph = view(args);
  auto &node = graph.at(id(args));
  if (!library::is(node, AsyncPlan::Format))
    throw Error("async", "expected a graphc.async/1 environment", node.id.str());
  auto plan = AsyncPlan::parse(node.payload);
  auto state = plan.check(graph);
  state.validate(args.at("state"));
  auto reserved = plan.workers;
  for (auto &[key, instance] : asynchronous)
    reserved += instance->workers;
  if (reserved > AsyncPlan::MaxWorkers)
    throw Error("limit", "at most eight async workers per session, close a prior instance");
  Engine engine(store, graph, options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto report = verify(engine, options.policy, options.jobs);
  if (!report.ok()) {
    auto failure = report.value(engine).object();
    boundReport(failure, Object{});
    failure["status"] = "rejected";
    return failure;
  }
  Runner::ObjectPins pins;
  auto code = options.runner.preparePure(engine, plan.handlers, pins);
  if (options.policy.global().contains(Requirement::Reproduce)) {
    Runner::ObjectPins checked;
    for (auto &item : report.artifacts)
      checked.emplace(id(item, "subject"), Digest::parse(item.at("object").string()));
    for (auto &[id, digest] : pins)
      if (!checked.contains(id) || checked.at(id) != digest)
        throw Error("nonreproducible", "async worker object differs from release evidence",
                    id.str());
  }
  Object units;
  for (auto &[key, digest] : pins)
    units[key.str()] = digest.hex();
  auto binding = hash("async/program/1",
                      encode(Array{node.revision.hex(), units, options.target.identity(),
                                   options.policy.value(), options.runner.identity()}))
                     .hex();
  auto instance = std::make_shared<AsyncInstance>();
  instance->workers = plan.workers;
  instance->run = std::make_unique<AsyncRun>(plan, state, std::move(code), args.at("state"));
  auto handle = NodeID::random().str();
  auto result = instance->run->status();
  result["instance"] = handle;
  result["snapshot"] = graph.digest().hex();
  result["commit"] = graph.id();
  result["code"] = binding;
  result["stats"] = statistics(engine, flag(args, "verbose"));
  if (flag(args, "verbose"))
    result["objects"] = std::move(units);
  asynchronous.emplace(handle, std::move(instance));
  return result;
}
} // namespace graphc
