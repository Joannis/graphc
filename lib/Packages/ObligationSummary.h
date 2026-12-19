#pragma once
#include "graphc/Semantics/Function.h"
#include <set>
#include <span>

namespace graphc::packages::obligations {
using Labels = std::set<std::string>;
using Id = unsigned;
inline constexpr unsigned DefaultVisits = 100000, MaxVisits = 250000;
inline constexpr unsigned MaxDepth = 192, MaxDeadline = 3600000;
struct Mark {
  std::string unit;
  Labels tags;
};
// Preserve identities through lexical aliases and helper calls. A ticket
// grants exclusive authority. A status points to a pending outcome, which
// may itself guard a transition on a different ticket.
struct Fact : Mark {
  Id identity = 0, ticket = 0, status = 0;
  bool test = false, inverted = false;
};
struct Live {
  std::string kind, role, state, lock, origin;
  Id pending = 0, parent = 0;
  bool operator==(const Live &) const = default;
};
struct Pending {
  std::string origin;
  Id ticket = 0;
  std::string success, failure;
  bool operator==(const Pending &) const = default;
};
struct Usage {
  unsigned count = 0;
  Id key = 0;
  bool operator==(const Usage &) const = default;
};
struct State {
  std::map<Id, Live> live;
  std::map<Id, Pending> pending;
  std::map<std::string, Usage> usage;
  unsigned elapsed = 0, calls = 0;
};
struct Flow {
  State state;
  Labels pc, input;
  unsigned next = 0, limit = MaxDeadline, peak = 0, created = 0;
  // Visits beyond the structural expansion, due to classification fixed points.
  unsigned revisits = 0;
  void addRevisits(uint64_t n);
};

// One rename table per side of a call. Give arguments and reachable
// identities stable names. Translate old names back to caller bindings,
// assigning fresh identities only for newly observable values.
class Boundary {
public:
  Value request(const Flow &, const Object &operations, const Signature &,
                std::span<const Fact>);
  std::vector<Fact> enter(Flow &, const Value &);
  std::string finish(const Flow &, const Fact &);
  Fact resume(Flow &, const Value &);

private:
  std::map<Id, Id> names;
  std::vector<Id> bindings{0};
  Id reference(Id);
  Id bind(Flow &, const Value &);
  Value write(const State &, std::span<const Fact>, const Object *operations);
  std::vector<Fact> read(Flow &, const Value &);
};

void registerQueries(Engine &);
} // namespace graphc::packages::obligations
