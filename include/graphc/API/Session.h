#pragma once

#include "graphc/Runtime/Output.h"
#include "graphc/Verification/Verification.h"

namespace graphc {

struct SessionOptions {
  Runner runner;
  Target target = Target::native();
  CacheMode cache = CacheMode::Persistent;
  EvidencePolicy policy{};
  Access access = Access::Implementation;
  SolverOptions solver{};
  unsigned jobs = 1;
};

// Handles are private to a Session. Closing it discards all open transactions.
// Trusted launch configuration controls publication policy and privileges.
class Session {
public:
  Session(Store &store, SessionOptions options) : store(store), options(std::move(options)) {}
  Value call(std::string_view operation, const Value &arguments = Object{});
  static Array tools();
  static bool supports(std::string_view operation);

private:
  Store &store;
  SessionOptions options;
  std::map<std::string, std::unique_ptr<Transaction>, std::less<>> drafts;
  std::map<Digest, Output> outputs;
  struct ReviewedBatch {
    Digest digest;
    std::string sourceTransaction;
    Array changes;
    Object refs;
  };
  std::optional<ReviewedBatch> lastReview;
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
  std::unique_ptr<Transaction> &draft(const Value &args);
  Snapshot view(const Value &args);
  Value edit(std::string_view operation, const Value &args);
  Value merge(const Value &args);
  Value publish(const Value &args);
};
} // namespace graphc
