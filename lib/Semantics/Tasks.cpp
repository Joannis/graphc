#include "graphc/Semantics/Tasks.h"
#include <algorithm>

namespace graphc {
namespace {
void require(bool valid, std::string reason) {
  if (!valid)
    throw Error("task_group", std::move(reason));
}
size_t bound(const Value &value, std::string_view field, size_t max) {
  auto n = value.at(field).unsignedInteger();
  require(n && n <= max, "expected " + std::string(field) + " in 1.." + std::to_string(max));
  return n;
}
bool pure(const Signature &sig) {
  return sig.effects == Effects{} && sig.capabilities.empty() && !sig.hasCollections();
}
} // namespace

TaskGroup TaskGroup::parse(const Value &value) {
  TaskGroup group;
  auto *budget = value.find("channel_bytes");
  require(value.at("format") == TaskFormat &&
              value.object().size() == 5 + size_t(budget != nullptr),
          "expected graphc.tasks/1, workers, deadline_ms, spawn, join and optional "
          "channel_bytes");
  group.workers = bound(value, "workers", MaxWorkers);
  group.deadline = bound(value, "deadline_ms", MaxTaskDeadline);
  group.budget = budget ? bound(value, "channel_bytes", MaxChannelBytes) : MaxChannelBytes;
  auto &spawn = value.at("spawn").array();
  require(!spawn.empty() && spawn.size() <= MaxChannels, "expected 1..16 spawned tasks");
  std::map<std::string, size_t> channels;
  std::vector<bool> used(spawn.size());
  for (size_t i = 0; i <= spawn.size(); ++i) {
    bool join = i == spawn.size();
    auto &item = join ? value.at("join") : spawn[i];
    auto *cancel = item.find("cancel_on_error");
    require(
        item.object().size() == 2 + size_t(!join) + size_t(cancel != nullptr) &&
            (!cancel || (!join && cancel->boolean())),
        "expected call and args, with channel and optional cancel_on_error:true on spawn");
    Job job{NodeID::parse(item.at("call").string()), {}, cancel != nullptr};
    auto &args = item.at("args").array();
    require(args.size() <= MaxParameters, "too many task arguments");
    for (auto &arg : args) {
      auto &source = arg.array();
      require(source.size() == 2, "expected [arg,index] or [channel,name]");
      if (source[0] == "arg") {
        auto n = source[1].unsignedInteger();
        require(n < MaxParameters, "invalid task input index");
        job.args.push_back({false, size_t(n)});
      } else {
        require(source[0] == "channel", "expected an argument or channel");
        auto it = channels.find(source[1].string());
        require(it != channels.end(), "receive requires an earlier sender");
        used[it->second] = true;
        job.args.push_back({true, it->second});
      }
    }
    if (!join) {
      auto &name = item.at("channel").string();
      require(Type::validLabel(name) && channels.emplace(name, i).second,
              "each channel needs a unique identifier");
    }
    group.jobs.push_back(std::move(job));
  }
  require(std::ranges::find(used, false) == used.end(),
          "channel has no receiver leading to join");
  return group;
}

Value TaskGroup::body(const Value &resultType) const {
  auto call = [&](size_t i) {
    Array expr{"call", jobs[i].target.str()};
    for (auto source : jobs[i].args) {
      if (!source.channel) {
        expr.emplace_back(Array{"arg", source.index});
        continue;
      }
      Value value = Array{"local", i - 1 - source.index};
      if (jobs[source.index].cancel)
        value = Array{"unwrap", std::move(value)};
      expr.push_back(std::move(value));
    }
    return expr;
  };
  Value body = call(jobs.size() - 1);
  for (size_t i = jobs.size() - 1; i-- > 0;) {
    if (jobs[i].cancel) {
      require(std::holds_alternative<Object>(resultType.data) && resultType.find("ok") &&
                  resultType.find("error"),
              "cancel_on_error requires an explicit Result interface");
      Value current = Array{"local", 0};
      Value failure = Array{"error", resultType.at("ok"), Array{"unwrap_error", current}};
      body = Array{"if", Array{"is_ok", current}, std::move(body), std::move(failure)};
    }
    body = Array{"let", call(i), std::move(body)};
  }
  return body;
}

Value TaskGroup::lower(const Signature &entry,
                       const std::function<Signature(NodeID)> &resolve) const {
  require(pure(entry), "task groups require pure inline parameters and results");
  Array steps;
  std::vector<Type> channels;
  size_t bytes = 0;
  for (size_t i = 0; i < jobs.size(); ++i) {
    auto &job = jobs[i];
    auto sig = resolve(job.target);
    bool join = i + 1 == jobs.size();
    require(pure(sig), "tasks cannot share mutable storage, byte streams or capabilities");
    require(sig.parameters.size() == job.args.size(), "task argument count mismatch");
    Array inputs;
    for (size_t j = 0; j < job.args.size(); ++j) {
      auto source = job.args[j];
      // Source zero is the entry frame. A channel carries only the
      // successful payload if this producer propagates errors.
      size_t slot = 0, offset = 0;
      if (source.channel) {
        require(channels[source.index] == sig.parameters[j], "incompatible channel type");
        slot = 1 + source.index;
        offset = jobs[source.index].cancel ? 1 : 0;
      } else {
        require(source.index < entry.parameters.size() &&
                    entry.parameters[source.index] == sig.parameters[j],
                "incompatible task argument");
        for (size_t k = 0; k < source.index; ++k)
          offset += entry.parameters[k].width();
      }
      inputs.emplace_back(Array{slot, offset, sig.parameters[j].width()});
    }
    size_t failure = 0;
    if (join)
      require(sig.result == entry.result, "join result differs from the entry result");
    else {
      bytes += sig.result.width() * sizeof(int64_t);
      require(bytes <= budget, "channel_bytes does not cover the reserved result frames");
      if (job.cancel) {
        require(sig.result.kind() == Type::Kind::Result &&
                    entry.result.kind() == Type::Kind::Result &&
                    sig.result.part(1) == entry.result.part(1),
                "expected a common Result error type");
        failure = sig.result.part(1).width();
        channels.push_back(sig.result.part(0));
      } else
        channels.push_back(sig.result);
    }
    steps.emplace_back(Object{{"target", job.target.str()},
                              {"args", std::move(inputs)},
                              {"width", sig.result.width()},
                              {"error_width", failure}});
  }
  return Object{{"workers", workers},
                {"deadline_ms", deadline},
                {"channel_bytes", bytes},
                {"steps", std::move(steps)}};
}

Value taskSchedule(const Snapshot &snapshot, NodeID id) {
  auto &payload = snapshot.at(id).payload;
  if (auto *tasks = payload.find("tasks")) {
    auto group = TaskGroup::parse(*tasks);
    require(group.body(payload.at("interface").at("result")) == payload.at("body"),
            "task schedule differs from the checked expression");
    return group.lower(readSignature(snapshot, id),
                       [&](NodeID target) { return readSignature(snapshot, target, true); });
  }
  return {};
}
Object describeTasks(const Value &schedule) {
  return {{"format", TaskFormat},
          {"schedule", hash("task-schedule/1", encode(schedule)).hex()},
          {"workers", schedule.at("workers")},
          {"deadline_ms", schedule.at("deadline_ms")},
          {"channels", schedule.at("steps").array().size() - 1},
          {"channel_bytes", schedule.at("channel_bytes")}};
}
} // namespace graphc
