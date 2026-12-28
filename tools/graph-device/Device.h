#pragma once
#include "graphc/Graph/Value.h"
#include <cstdint>
#include <functional>
#include <vector>

namespace graphc::device {
struct Batch {
  std::string source;
  uint32_t rows, outputWidth;
  std::vector<std::vector<uint32_t>> inputs;
};

struct Result {
  std::string name;
  std::vector<uint32_t> words;
};

struct Cleanup {
  std::string_view failed;
  template <typename Status> void record(Status status, std::string_view operation) noexcept {
    if (static_cast<uint64_t>(status) && failed.empty())
      failed = operation;
  }
};

template <typename T> class Owner {
  Cleanup &cleanup;
  std::string_view operation;
  std::function<int64_t(T)> release;
  T value{};

public:
  Owner(Cleanup &cleanup, std::string_view operation, std::function<int64_t(T)> release)
      : cleanup(cleanup), operation(operation), release(std::move(release)) {}
  Owner(const Owner &) = delete;
  Owner &operator=(const Owner &) = delete;
  ~Owner() {
    if (value)
      cleanup.record(release(value), operation);
  }
  T get() const { return value; }
  T *out() { return &value; }
};

template <typename Status> void check(Status status, std::string_view operation) {
  if (static_cast<uint64_t>(status))
    throw Error("device", std::string(operation) + " failed (" +
                              std::to_string(static_cast<int64_t>(status)) + ")");
}

Result execute(const Batch &, Cleanup &);
} // namespace graphc::device
