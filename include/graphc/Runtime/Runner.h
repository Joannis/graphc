#pragma once

#include "graphc/Lowering/Compiler.h"
#include "graphc/Runtime/Capabilities.h"
#include "graphc/Runtime/Input.h"
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>

namespace graphc {
struct GuardFailure : Error {
  size_t index;
  size_t site;
  GuardFailure(std::string code, std::string message, std::string node, size_t index,
               size_t site = 0)
      : Error(std::move(code), std::move(message), std::move(node)), index(index),
        site(site) {}
};

struct MemoryReport {
  size_t budget = 0;
  size_t peak = 0;
  size_t allocations = 0;
  Value value() const;
};

struct Runner {
  std::filesystem::path binary;
  std::chrono::milliseconds timeout{5000};
  size_t memoryBytes = DefaultMemoryBytes;
  static Runner sibling(const char *argv0);
  static std::string_view isolation();
  Value identity() const;
  // Only accept graph functions. There is deliberately no public raw-object
  // execution entry point on the agent-facing API.
  // A writer requires explicit capture. Publish bytes only after every
  // result has been validated. Pure functions and input readers emit none.
  // When supplied, require a matching digest for every object in the
  // implementation closure before sending the request to the worker.
  using ObjectPins = std::map<NodeID, Digest>;
  Value execute(Engine &engine, NodeID subject, const Array &arguments,
                std::string *entryObject = nullptr, const Input *input = nullptr,
                std::string *output = nullptr, const ObjectPins *verified = nullptr,
                ExternalCalls calls = {}, MemoryReport *memory = nullptr) const;
  Value execute(Context &context, NodeID subject, const Array &arguments,
                const Input *input = nullptr, std::string *output = nullptr,
                const Value *replay = nullptr) const;
  // One link and a shared deadline and transfer limits. Each case gets a
  // fresh allocation budget. Guard failures identify the failing case by
  // its zero-based index in the input span.
  Array executeMany(Engine &engine, NodeID subject, std::span<const Array> cases,
                    std::string *entryObject = nullptr, const Input *input = nullptr,
                    std::vector<std::string> *outputs = nullptr,
                    const ObjectPins *verified = nullptr, ExternalCalls calls = {},
                    std::vector<MemoryReport> *memory = nullptr) const;
  // Borrow non-contiguous rows, including arrays nested inside a JSON
  // request. The runner retains no references after this call returns.
  using Row = std::reference_wrapper<const Array>;
  Array executeRows(Engine &engine, NodeID subject, std::span<const Row> cases,
                    std::string *entryObject = nullptr, const Input *input = nullptr,
                    std::vector<std::string> *outputs = nullptr,
                    const ObjectPins *verified = nullptr, ExternalCalls calls = {},
                    std::vector<MemoryReport> *memory = nullptr) const;
  Array executeMany(Context &context, NodeID subject, std::span<const Array> cases,
                    const Input *input = nullptr, std::vector<std::string> *outputs = nullptr,
                    const Value *replay = nullptr,
                    std::vector<MemoryReport> *memory = nullptr) const;
};
} // namespace graphc
