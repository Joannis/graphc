#pragma once

#include "graphc/API/JSON.h"
#include "graphc/Graph/Identity.h"
#include <chrono>
#include <ctime>
#include <mutex>

namespace graphc::mcp {
// This registry is private to the server's stdio connection. It retains
// outcomes while that connection is alive, without owning any workers.
class TaskStore {
public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto Retention = std::chrono::minutes(5);
  static constexpr auto PollInterval = std::chrono::milliseconds(100);
  static constexpr size_t MaxTasks = 24;

  struct Handle {
    std::string id;
    Object seed;
  };

  std::optional<Handle> create() {
    std::lock_guard lock(mutex);
    const auto now = Clock::now();
    std::erase_if(records, [&](const auto &item) { return item.second.expired(now); });
    if (records.size() == MaxTasks)
      return std::nullopt;
    for (;;) {
      auto id = NodeID::random().str();
      auto [it, inserted] = records.try_emplace(id, now, std::chrono::system_clock::now());
      if (inserted)
        return Handle{id, describe(it->first, it->second)};
    }
  }

  void discard(std::string_view id) {
    std::lock_guard lock(mutex);
    if (auto it = records.find(id); it != records.end())
      records.erase(it);
  }

  bool contains(std::string_view id) {
    std::lock_guard lock(mutex);
    auto it = records.find(id);
    return it != records.end() && !it->second.expired(Clock::now());
  }

  std::optional<Object> get(std::string_view id) {
    std::lock_guard lock(mutex);
    auto it = records.find(id);
    if (it == records.end() || it->second.expired(Clock::now()))
      return std::nullopt;
    return describe(it->first, it->second);
  }

  void settle(std::string_view id, std::optional<Value> reply) {
    std::lock_guard lock(mutex);
    auto it = records.find(id);
    if (it == records.end() || !it->second.working())
      return;
    auto &record = it->second;
    record.updated = Clock::now();
    if (!reply) {
      record.status = Status::Cancelled;
    } else {
      auto &wire = std::get<Object>(reply->data);
      if (auto failure = wire.find("error"); failure != wire.end()) {
        record.status = Status::Failed;
        record.detail = std::move(failure->second);
      } else {
        record.status = Status::Completed;
        record.detail = std::move(wire.at("result"));
      }
    }
  }

private:
  enum class Status { Working, Completed, Cancelled, Failed };

  struct Record {
    Record(Clock::time_point now, std::chrono::system_clock::time_point wall)
        : created(now), updated(now), wall(wall) {}
    bool working() const { return status == Status::Working; }
    bool expired(Clock::time_point now) const {
      return !working() && now >= updated + Retention;
    }
    Clock::time_point created, updated;
    std::chrono::system_clock::time_point wall;
    Status status = Status::Working;
    Value detail;
  };

  static std::string timestamp(std::chrono::system_clock::time_point when) {
    const auto time = std::chrono::system_clock::to_time_t(when);
    std::tm utc{};
    char text[24]{};
    if (!gmtime_r(&time, &utc) ||
        !std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc))
      throw Error("system_time", "MCP task timestamp is outside the supported range");
    return text;
  }

  static Object describe(std::string_view id, const Record &record) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::system_clock::duration>(
        record.updated - record.created);
    Value ttl;
    if (!record.working())
      ttl = std::chrono::ceil<std::chrono::milliseconds>(record.updated - record.created +
                                                         Retention)
                .count();
    Object value{{"taskId", std::string(id)},
                 {"createdAt", timestamp(record.wall)},
                 {"lastUpdatedAt", timestamp(record.wall + elapsed)},
                 {"ttlMs", std::move(ttl)},
                 {"pollIntervalMs", PollInterval.count()}};
    switch (record.status) {
    case Status::Working:
      value["status"] = "working";
      break;
    case Status::Completed:
      value["status"] = "completed";
      value["result"] = record.detail;
      break;
    case Status::Cancelled:
      value["status"] = "cancelled";
      break;
    case Status::Failed:
      value["status"] = "failed";
      value["error"] = record.detail;
      break;
    }
    return value;
  }

  std::mutex mutex;
  std::map<std::string, Record, std::less<>> records;
};
} // namespace graphc::mcp
