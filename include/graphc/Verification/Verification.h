#pragma once

#include "graphc/Runtime/Output.h"
#include "graphc/Runtime/Runner.h"
#include "graphc/Verification/Policy.h"
#include "graphc/Verification/Translation.h"

namespace graphc {
enum class Status {
  NotEvaluated,
  Passed,
  Failed,
  Proven,
  Disproven,
  Unknown,
  Timeout,
  Unsupported,
  Stale
};
enum class TestSuite { Unit, Integration, Property, Fuzz };
enum class Access { Implementation, Specification };
std::string_view name(Status status);
Status parseStatus(std::string_view value);

struct Evidence {
  NodeID obligation;
  NodeID subject;
  NodeKind kind;
  Status status;
  Digest key;
  Digest output;
  bool reusable;
  Value details;
  Value value() const;
};

// Reproduction covers every unit. Translation checks cover only the
// closures named by the policy. Unrelated units are never claimed proven.
struct ObjectReview {
  bool reproduce = false;
  Runner::ObjectPins expected{};
  void check(NodeID, Digest) const;
  std::optional<Runner::ObjectPins> selection(Engine &, NodeID root, unsigned jobs) const;
};

struct BrowserModule;
struct BrowserReview {
  bool required = false;
  std::map<NodeID, Digest> linked{};
  Runner::ObjectPins shaders{};
  void check(const BrowserModule &) const;
  void requireEntry(NodeID) const;
};

struct Report {
  EvidencePolicy required;
  size_t checked = 0;
  std::vector<Evidence> evidence;
  Array diagnostics;
  Array artifacts;
  std::optional<NodeID> target;
  Array analyses{};
  Runner::ObjectPins translations{};
  std::map<NodeID, Digest> linked{};
  std::map<std::string, Runner::ObjectPins> shaders{};
  Array budgets{};
  std::optional<Digest> reviewedShader(std::string_view stage, NodeID id) const;
  ObjectReview reviewedObjects() const;
  BrowserReview reviewedBrowser(bool webgpu) const;
  bool ok() const;
  Value value(const Engine &engine, bool verbose = false) const;
};

Node makeTest(NodeID id, NodeID subject, Array args, Value expected,
              Value metadata = Object{}, TestSuite suite = TestSuite::Unit,
              const Input *input = nullptr, const Output *expectedOutput = nullptr,
              const Value *replay = nullptr);
Node makePropertyTest(NodeID id, NodeID subject, int64_t seed, unsigned cases,
                      Value predicate, Value metadata = Object{},
                      const Input *input = nullptr, const Value *replay = nullptr);
Node makeFuzzTest(NodeID id, NodeID subject, int64_t seed, unsigned cases,
                  Value metadata = Object{}, const Input *input = nullptr,
                  const Value *replay = nullptr);
Node testNode(NodeID id, Value payload, Value metadata = Object{});
void checkTest(NodeID id, const Value &payload, const Signature &signature);
Node makeContract(NodeID id, NodeID subject, Value pre, Value post,
                  std::vector<NodeID> assumptions = {}, Value metadata = Object{},
                  std::optional<Value> invariant = {});
Node contractNode(NodeID id, Value payload, Value metadata = Object{});
Node makeProof(NodeID id, NodeID contract, Value metadata = Object{});
struct SolverOptions {
  unsigned timeoutMs = 3000;
  unsigned resourceLimit = 5'000'000;
};
void registerVerification(Engine &engine, const Target &target, const Runner &runner,
                          SolverOptions solver = {});
Report verify(Engine &engine, const EvidencePolicy &required = Policy::Default,
              unsigned jobs = 1);
// Scoped checks never discharge a snapshot-wide policy.
std::vector<NodeID> obligationsFor(const Snapshot &snapshot, NodeID target);
Report verifyTarget(Engine &engine, NodeID target, unsigned jobs = 1,
                    const EvidencePolicy &launchPolicy = Policy::Default);
std::optional<Evidence> cachedEvidence(Engine &engine, NodeID obligation);
Evidence checkObligation(Engine &engine, NodeID obligation);
Value statistics(const Engine &engine, bool verbose = false);
Value describeLocation(const DiagnosticLocation &location);
Value diagnostic(const Error &error);

// Enforce specification ownership independently of success or failure.
struct AssertionChanges {
  size_t added = 0;
  size_t removed = 0;
};
AssertionChanges assertionChanges(const Value &oldBody, const Value &newBody,
                                  bool memory = false);
void authorize(const Snapshot &base, const Snapshot &candidate, Access access);
} // namespace graphc
