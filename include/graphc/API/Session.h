#pragma once

#include "graphc/Runtime/Output.h"
#include "graphc/Verification/Verification.h"
#include <set>

namespace graphc {
namespace api::stdlib {
struct Index;
}
namespace packages {
class Sources;
}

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
};

// Handles are private to a Session. Closing it discards all open transactions.
// Trusted launch configuration controls publication policy and privileges.
class Session {
public:
  Session(Store &store, SessionOptions options) : store(store), options(std::move(options)) {}
  Value call(std::string_view operation, const Value &arguments = Object{});
  const ToolSelection &selection() const { return options.tools; }
  static Array tools();
  static bool supports(std::string_view operation);

private:
  Store &store;
  SessionOptions options;
  std::shared_ptr<const api::stdlib::Index> libraryIndex;
  std::map<std::string, std::unique_ptr<Transaction>, std::less<>> drafts;
  std::map<Digest, Output> outputs;
  std::optional<StreamResult> streamOutput;
  struct ReviewedEdit {
    Digest digest;
    std::string sourceTransaction;
    std::string operation;
    Object arguments;
  };
  std::optional<ReviewedEdit> lastReview;
  void closeDraft(const std::string &token);
  Value stageReview(const Value &args);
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
  Value execute(const Value &args);
  Value package(std::string_view operation, const Value &args);
  std::unique_ptr<Transaction> &draft(const Value &args);
  Snapshot view(const Value &args);
  Value edit(std::string_view operation, const Value &args);
  Value refactor(const Value &args);
  Value merge(const Value &args);
  Value publish(const Value &args);
};
} // namespace graphc
