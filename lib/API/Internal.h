#pragma once

#include "graphc/API/Session.h"
#include <array>

namespace graphc::api {
inline constexpr std::array<std::string_view, 4> BatchActions{
    "graph.create", "graph.mutate", "graph.add_test", "graph.remove"};
inline constexpr size_t MaxChunkBytes = 256 * 1024;
enum class SnapshotAccess { Ordered, Single, ExpressionDiff };
struct Method {
  std::string_view name, description;
  std::vector<std::string_view> required, optional;
  SnapshotAccess snapshotAccess = SnapshotAccess::Ordered;
};
const std::vector<Method> &methods();
Array topics();
Object asyncHelp();
Object tensorHelp();
Value runTensor(Store &, const Snapshot &, const SessionOptions &, const Value &, bool,
                InvocationControl = {});
Value describe(const SessionOptions &options, const Value &args);
void validate(std::string_view op, const Value &args);
void validateStep(const Value &step);
// The same create-only authoring schema used for package sources. Only
// accept stable identities and a detached graph. Callers must still verify.
std::vector<NodeID> stageSources(Transaction &, const Value &batch);
void stageProposal(Transaction &, const Array &changes);
Value inference(Store &, const Snapshot &, const SessionOptions &, const Value &, bool);
Value repair(Store &, const Snapshot &, const SessionOptions &, const Value &,
             InvocationControl);
Value mutationTest(Store &, const Snapshot &, const SessionOptions &, const Value &);
Value differentiation(Store &, const Snapshot &, const SessionOptions &, const Value &);
Value verificationStage(Store &, const Snapshot &, const SessionOptions &, const Value &,
                        const std::atomic<bool> *, std::chrono::steady_clock::time_point);
Value engineeringBudget(Store &, const Snapshot &, const SessionOptions &, const Value &,
                        InvocationControl);
Value engineeringExperiment(Store &, const SessionOptions &, const Value &,
                            const std::atomic<bool> *, std::chrono::steady_clock::time_point);
Value tuning(Store &, const Snapshot &, const SessionOptions &, const Value &);
Value optimization(Store &, const Snapshot &, const SessionOptions &, const Value &, bool);
Value workspace(std::string_view operation, const SessionOptions &, const Value &args);
Value application(std::string_view operation, const SessionOptions &, const Value &args,
                  std::map<Digest, Output> &outputs, InvocationControl);

inline NodeID id(const Value &args, std::string_view field = "id") {
  return NodeID::parse(args.at(field).string());
}
inline std::string text(const Value &args, std::string_view field,
                        std::string fallback = {}) {
  if (auto *value = args.find(field))
    return value->string();
  return fallback;
}
inline bool flag(const Value &args, std::string_view field) {
  auto *value = args.find(field);
  return value && value->boolean();
}
inline bool obligation(NodeKind k) {
  return k == NodeKind::Test || k == NodeKind::Proof || k == NodeKind::Contract;
}
inline bool same(const Node *a, const Node *b) {
  return a == b || (a && b && a->revision == b->revision && a->metadata == b->metadata &&
                    a->expressionIDs == b->expressionIDs);
}
Value summary(const Node &node);
NodeID selectedFunction(Engine &engine, const Value &args);
Value exports(Engine &engine, const Value &args);
// Count all matches but only materialize the requested window.
struct Page {
  explicit Page(const Value &args);
  void search(const Snapshot &, const Value &args);
  template <class Build> void append(Build build) {
    if (total++ >= offset && items.size() < limit)
      items.emplace_back(build());
  }
  Value finish(Object header = {}) &&;

private:
  size_t offset, limit, total = 0;
  Array items;
};
struct Extraction {
  Object create;
  Array edits;
  Object info;
};
bool needsViewCapture(const Expr &source, const Expr *parent, NodeID subject);
Extraction planExtraction(Engine &engine, const Value &args);
Value expressions(Engine &engine, const Value &args);
Value expressionDiff(const Snapshot &base, const Snapshot &candidate, const Value &args);
std::string expressionPath(const Node &subject, const Value &selector);
std::vector<std::string> patchBody(Value &body, const Array &edits, const Node &subject);
Value inspect(std::string_view op, const Snapshot &snapshot, const Value &args);
Value explain(Engine &engine, const Value &args);
enum class DiffDetail { Changes, Impact, Refactor };
Value diff(Store &store, const SessionOptions &options, const Snapshot &base,
           const Snapshot &candidate, const Value &args,
           DiffDetail detail = DiffDetail::Changes);
Value evidence(Store &store, const SessionOptions &options, const Snapshot &snapshot,
               const std::optional<Snapshot> &base, const Value &args);
Value equivalence(Store &, const SessionOptions &, const Snapshot &before,
                  const Snapshot &after, const Value &args);
Value checkRefactoring(Store &, const SessionOptions &, const Snapshot &before,
                       const Snapshot &after, const std::set<NodeID> &touched,
                       const Value &args);
Value paginate(Array rows, const Value &args, Object header = {});
void boundReport(Object &result, const Value &args);
Value run(Engine &engine, const SessionOptions &options, std::string_view op,
          const Value &args);
} // namespace graphc::api
