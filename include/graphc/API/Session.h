#pragma once

#include "graphc/Runtime/Output.h"
#include "graphc/Verification/Verification.h"
#include <chrono>
#include <filesystem>
#include <functional>
#include <set>

namespace graphc {
class Journal;
namespace api {
struct LiveInstance;
struct AsyncInstance;
} // namespace api
namespace api::stdlib {
struct Index;
}
namespace packages {
class Sources;
struct Lockfile;
} // namespace packages

// A named subset of graph operations. This controls dispatch and discovery
// in one session. Each enabled operation retains its full semantics.
class ToolSelection {
public:
  ToolSelection() = default;
  explicit ToolSelection(std::string_view commaSeparated);
  bool all() const { return names.empty(); }
  bool includes(std::string_view operation) const;
  Array catalog() const;

private:
  std::set<std::string, std::less<>> names;
};

// The launcher supplies both paths. No tool argument or package can redirect
// workspace reads or writes outside these directories.
struct PackageWorkspace {
  static constexpr std::string_view Format = "graphc.workspace/1";
  static constexpr std::string_view AdapterFormat = "graphc.adapter/1";
  static constexpr std::string_view BytesFormat = "graphc.bytes/1";
  std::filesystem::path root, output;
};

// All paths and native link inputs are selected at launch. Only the CLI
// can opt into compiling explicitly reviewed local adapter sources.
struct ApplicationHost {
  static constexpr std::string_view Format = "graphc.app/1";
  static constexpr std::string_view CheckedFormat = "graphc.app/2";
  static constexpr std::string_view Adapters = "graphc.adapters/1";
  static constexpr std::string_view CheckedAdapters = "graphc.adapters/2";
  std::filesystem::path database;
  Value links;
  Value adapterPolicy;
  std::optional<Digest> approvedPolicy;
  std::function<Value(const packages::Lockfile &, const std::filesystem::path &)> compile;
  bool directAdd = false;
};

struct SessionOptions {
  Runner runner;
  Target target = Target::native();
  CacheMode cache = CacheMode::Persistent;
  EvidencePolicy policy{};
  Access access = Access::Implementation;
  SolverOptions solver{};
  unsigned jobs = 1;
  ToolSelection tools{};
  std::optional<CapabilityGrants> grants{};
  std::shared_ptr<const packages::Sources> sources{};
  std::optional<PackageWorkspace> workspace{};
  std::optional<ApplicationHost> application{};
  std::filesystem::path liveStore{};
  bool mutationTesting = true;
  std::filesystem::path experimentStore{};
  bool proofGatedEdits = false;
};

// Add bounded test-quality feedback to a successful authoring report. A
// historical or draft baseline selects only new and changed implementations.
inline constexpr size_t MutationSubjectLimit = 4;
size_t reportMutationTests(Object &report, const Snapshot &, const Snapshot *baseline,
                           const SessionOptions &, const Value &request = Object{},
                           size_t subjectLimit = MutationSubjectLimit);

// Handles are private to a Session. Closing it discards all open transactions.
// Trusted launch configuration controls publication policy and privileges.
class Session {
public:
  Session(Store &store, SessionOptions options) : store(store), options(std::move(options)) {}
  Value call(std::string_view operation, const Value &arguments = Object{},
             const std::atomic<bool> *cancel = nullptr,
             std::chrono::steady_clock::time_point deadline =
                 std::chrono::steady_clock::time_point::max());
  const ToolSelection &selection() const { return options.tools; }
  static Array tools();
  static bool supports(std::string_view operation);
  struct SnapshotPins {
    SnapshotID snapshot;
    std::optional<SnapshotID> from;
  };
  static std::optional<SnapshotPins> pinnedSnapshots(std::string_view operation,
                                                     const Value &args);
  static std::optional<SnapshotID> pinnedRead(std::string_view operation, const Value &args);
  static bool workspaceOperation(std::string_view operation);

private:
  Store &store;
  SessionOptions options;
  std::shared_ptr<const api::stdlib::Index> libraryIndex;
  std::map<std::string, std::unique_ptr<Transaction>, std::less<>> drafts;
  std::map<std::string, std::shared_ptr<const api::LiveInstance>, std::less<>> instances;
  std::map<std::string, std::shared_ptr<api::AsyncInstance>, std::less<>> asynchronous;
  Value async(std::string_view op, const Value &args);
  Value live(std::string_view op, const Value &args);
  std::shared_ptr<Journal> liveJournal;
  std::map<Digest, Output> outputs;
  std::optional<StreamResult> streamOutput;
  struct ReviewedEdit {
    Digest digest;
    std::string sourceTransaction;
    std::string operation;
    Object arguments;
    Value details{};
  };
  std::optional<ReviewedEdit> lastReview;
  void closeDraft(const std::string &token);
  struct Upload {
    NodeID handle;
    size_t size;
    std::optional<Digest> expected;
    std::string bytes;
  };
  struct ReadyInput {
    Input snapshot;
    Value identity;
  };
  std::optional<Upload> pending;
  std::optional<ReadyInput> ready;
  Value receive(const Value &args);
  const ReadyInput &requireInput(const Value &digest) const;
  Value execute(const Value &args, const std::atomic<bool> *cancel,
                std::chrono::steady_clock::time_point deadline);
  Value stageReview(const Value &args, const InvocationControl &control);
  Value package(std::string_view operation, const Value &args,
                const InvocationControl &control);
  std::unique_ptr<Transaction> &draft(const Value &args);
  Snapshot view(const Value &args);
  struct PreparedPreview {
    const Value *repair;
  };
  Value edit(std::string_view operation, const Value &args, const InvocationControl &control,
             const PreparedPreview *prepared = nullptr);
  Value refactor(const Value &args, const InvocationControl &control);
  Value merge(std::string_view operation, const Value &args,
              const InvocationControl &control);
  Value stageEdit(std::unique_ptr<Transaction> &current, std::unique_ptr<Transaction> next,
                  Value result, const InvocationControl &control, bool verified = false);
  Value publish(const Value &args);
  Value workflow(const Value &, const std::atomic<bool> *,
                 std::chrono::steady_clock::time_point);
  Value repairWorkflow(const Snapshot &, const Value &, Object, InvocationControl);
  Value context(const Value &);
  std::optional<NodeID> contextSalt;
};
} // namespace graphc
