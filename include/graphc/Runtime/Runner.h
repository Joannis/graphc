#pragma once

#include "graphc/Lowering/Compiler.h"
#include "graphc/Runtime/Capabilities.h"
#include "graphc/Runtime/Input.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <span>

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

struct StreamOptions {
  size_t chunkBytes = 4 * 1024 * 1024;
  bool lines = false;
  size_t inputLimit = 1024 * 1024 * 1024;
  size_t outputLimit = 1024 * 1024 * 1024;
};

// Return the number of bytes read, or zero at EOF. The source must honor
// the supplied deadline. Only the supervisor calls this function.
using StreamReader =
    std::function<size_t(std::span<char>, std::chrono::steady_clock::time_point)>;
namespace detail {
class StreamExchange;
}
class StreamResult {
public:
  MemoryReport memory;
  size_t chunks = 0, drains = 0;
  size_t inputBytes = 0, outputBytes = 0;
  Digest inputDigest{}, outputDigest{};
  Value value() const;
  Value page(size_t offset = 0, size_t limit = 32768) const;
  void copy(const std::function<void(std::string_view)> &sink) const;

private:
  friend class detail::StreamExchange;
  std::shared_ptr<std::FILE> spool;
  void read(std::span<char> bytes, size_t offset) const;
};

struct Runner {
  std::filesystem::path binary;
  std::chrono::milliseconds timeout{5000};
  size_t memoryBytes = DefaultMemoryBytes;
  static Runner sibling(const char *argv0);
  static std::string_view isolation();
  static std::string processor();
  Value identity() const;
  // Only accept graph functions. There is deliberately no public raw-object
  // execution entry point on the agent-facing API.
  // A writer requires explicit capture. Publish bytes only after every
  // result has been validated. Pure functions and input readers emit none.
  // When supplied, require a matching digest for every object in the
  // implementation closure before sending the request to the worker.
  using ObjectPins = std::map<NodeID, Digest>;
  // For concurrent dispatch. Capture a bounded immutable graph and its
  // checked objects once. Calls retain neither Store nor Engine references.
  using Prepared =
      std::function<Value(NodeID, const Array &, std::chrono::steady_clock::time_point,
                          const std::atomic<bool> &)>;
  Prepared preparePure(Engine &, std::span<const NodeID> entries, ObjectPins &pins) const;
  // One worker and one arena across bounded chunks. The entry accepts
  // (mut<State>, page: i64, draining: bool) and returns whether to continue.
  StreamResult stream(Engine &, NodeID, const Value &initialState, StreamReader,
                      StreamOptions = {}, const ObjectPins *verified = nullptr) const;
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
  // Tensor grids are pure scalar batches with a wider lane index. CPU and
  // device work share the plan deadline and approved code bindings.
  struct Grid {
    const ObjectPins &units;
    std::chrono::steady_clock::time_point deadline;
    std::optional<Digest> shader{};
  };
  Array executeGrid(Engine &, NodeID, std::span<const Row>, const Grid &) const;
  // Compiler-generated kernels only. Vendor devices always require CPU agreement.
  std::filesystem::path acceleratorWorker(std::string_view backend) const;
  std::string_view acceleratorImplementation() const;
  Array executeAccelerator(Engine &, NodeID, std::span<const Row>, std::string_view device,
                           Object &observation, const Grid *grid = nullptr,
                           const ObjectPins *verified = nullptr,
                           std::optional<Digest> approvedKernel = {}) const;
  Array executeMetal(Engine &, NodeID, std::span<const Row>, bool compare,
                     Object &observation, const Grid *grid = nullptr,
                     const ObjectPins *verified = nullptr,
                     std::optional<Digest> approvedKernel = {}) const;
  // Time repeated pure batches between worker barriers, after linking.
  // Return one independently validated result per row. Durations include IPC.
  Array profileRows(Engine &, NodeID, std::span<const Row>, size_t repetitions,
                    std::vector<uint64_t> &nanoseconds) const;
  Array executeRows(Engine &engine, NodeID subject, std::span<const Row> cases,
                    std::string *entryObject = nullptr, const Input *input = nullptr,
                    std::vector<std::string> *outputs = nullptr,
                    const ObjectPins *verified = nullptr, ExternalCalls calls = {},
                    std::vector<MemoryReport> *memory = nullptr,
                    const std::atomic<bool> *cancel = nullptr,
                    std::chrono::steady_clock::time_point deadline =
                        std::chrono::steady_clock::time_point::max()) const;
  Array executeMany(Context &context, NodeID subject, std::span<const Array> cases,
                    const Input *input = nullptr, std::vector<std::string> *outputs = nullptr,
                    const Value *replay = nullptr,
                    std::vector<MemoryReport> *memory = nullptr) const;
  // Private to an attached-test engine, including its parallel query workers.
  struct TestTemplates;
  static std::shared_ptr<TestTemplates> testTemplates();
  Array verifyCases(Context &, NodeID, std::span<const Array>, const Input *,
                    std::vector<std::string> *, const Value *, std::vector<MemoryReport> *,
                    TestTemplates *) const;
};
} // namespace graphc
