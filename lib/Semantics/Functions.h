#pragma once
#include "../Query/Index.h"

namespace graphc::detail {

// Return typed data roots without repeatedly loading unrelated binary fixtures.
std::vector<NodeID> typedConstants(Engine &engine);

// For built-in separate compilation only. Every function reads its own
// implementation, the kind, ABI and effects of each direct call target,
// the complete revision of every referenced constant, and shared layouts
// in both its own definition and the signatures of direct callees.
// A layout read includes every shared type used to construct that layout.
// A constant read includes its layout.
// Object catalogs also track transitive inline wrapper bodies.
// Tests, contracts and proofs have different dependency models.
struct FunctionChanges {
  std::set<NodeID> work;
  std::vector<NodeID> removed;
  std::set<NodeID> callers, readers, layouts;
};

FunctionChanges functionChanges(const Snapshot &snapshot, const Snapshot &base,
                                std::span<const NodeID> changed, bool explain = false,
                                bool inlineBodies = true);

struct FunctionPlan {
  FunctionPlan(Engine &engine, std::string_view name);
  void publish(std::string_view data, std::span<const std::string> blobs = {}) const;
  bool needsPublication() const { return key && !exact; }
  std::string blob(Digest id) const { return index.blob(id); }
  size_t carried() const { return count - work.size(); }

  size_t count = 0;
  bool exact = false;
  std::optional<std::string> previous;
  std::vector<NodeID> work, removed;

private:
  ResultIndex index;
  std::optional<Digest> key;
  bool reuseParent(const Snapshot &snapshot, bool inlineBodies);
};

// A successful whole-program type check also records the functions that
// combine calls and assertions. The list is local to the exact input set.
struct CheckPlan : FunctionPlan {
  explicit CheckPlan(Engine &engine);
  void publishCoverage(const Snapshot &snapshot);
  static std::optional<std::set<NodeID>> guardSubjects(Store &, const Snapshot &);

private:
  std::set<NodeID> subjects;
};

} // namespace graphc::detail
