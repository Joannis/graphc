#pragma once
#include "../Semantics/Invariant.h"
#include "../Semantics/Ownership.h"
#include "Solver.h"
#include "SymbolicOutput.h"

namespace graphc::detail::symbolic {
using Term = z3::expr;
using Terms = std::vector<Term>;
using Kind = Type::Kind;
z3::sort valueSort(z3::context &z, const Type &type);

struct SymbolicInput {
  Term length, bytes;
  explicit SymbolicInput(z3::context &z)
      : length(slots::boundedWord<MaxInputBytes>(z, "input_length")),
        bytes(z.constant("input", z.array_sort(z.bv_sort(64), z.bv_sort(8)))) {}

  Term at(unsigned i) const { return z3::select(bytes, length.ctx().bv_val(i, 64)); }
  uint64_t size(const z3::model &model) const {
    return model.eval(length, true).get_numeral_uint64();
  }
  void describe(Object &witness, const z3::model &model) const {
    const auto n = size(model);
    witness["input_length"] = n;
    if (n > 4096) {
      witness["input_omitted"] = true;
      return;
    }
    std::string data;
    data.reserve(n);
    for (unsigned i = 0; i < n; ++i)
      data.push_back(static_cast<char>(model.eval(at(i), true).get_numeral_uint64()));
    witness["input"] = Input(std::move(data)).value();
  }
};

// The behavior query models every completed external call with a distinct
// arbitrary reply. Calls in untaken arms do not consume trace positions.
struct ExternalEvent {
  std::string operation;
  Term active;
  Terms arguments;
  Term result;
};
using ExternalTrace = std::vector<ExternalEvent>;

struct Failure {
  Term condition;
  std::string reason;
  const Expr *origin;
  const char *phase;
};

struct Checkpoint {
  Term count, index, state;
  std::optional<Term> outputLength;
};

// Two views of an unchanged, non-writing function may share one pair of
// uninterpreted functions. Guard zero means that the call returned normally.
struct SharedCall {
  z3::func_decl guard, result;
};
using SharedCalls = std::map<NodeID, SharedCall>;

struct SymbolicCollection {
  Type type;
  Term length, data;
  std::optional<Term> positions;
  uint64_t capacityBound(bool imported) const;
  Term keyAt(const Term &index) const;
  Term inverse(const Term &index) const;
  Term position(const Term &key, const Term &active, Term &constraints) const;
  std::vector<SymbolicSpan> writes;
  SymbolicCollection(z3::context &z, const Type &type, size_t index);
  Term at(const Term &index) const;
  void extend(const Term &active, const Term &offset, const Term &count, const Term &source,
              std::span<const SymbolicSpan> updates, size_t &budget);
  Value concrete(const z3::model &model, size_t &remaining) const;
};

// Entry-only proof state. Allocation sites receive separate symbolic arrays,
// including distinct iterations of an unrolled loop. Values stored in the
// arrays remain immutable terms when later updates replace the current term.
struct SymbolicArena {
  struct Block {
    SymbolicCollection values;
    Term capacity, alive, stride;
    // Conservative across both arms of conditionals and unrolled steps.
    size_t maxLength = 0;
    // Local tables have a bounded number of insertions. Keep their dense
    // prefix as packed rows, avoiding arrays indexed by symbolic lookups.
    Terms tableRows{};
    Term find(const Term &packedKey, size_t &budget) const;
    Term tableRow(const Term &index, size_t &budget) const;
    void writeTable(const Term &index, const Term &row, const Term &active, size_t &budget);
    void sort(const Expr &, const Term &live, size_t &budget);
  };
  std::map<size_t, Block> blocks;
  size_t next = MaxParameters + 1;
  Term limit, used, peak;
  explicit SymbolicArena(const Term &limit)
      : limit(limit), used(limit.ctx().bv_val(0, 64)), peak(used) {}
  Block *source(const Term &tag);
  Block &resolve(const Term &view);
  void charge(const Term &live, const Term &bytes);
  void release(Block &, const Term &live);
  Term grow(Block &, const Term &live, const Term &minimum, bool exact);
  Term growText(Block &, const Term &live, const Term &minimum, bool exact,
                const Term &promote);
};

// The domain uses canonical input frames and immutable storage arrays. Both
// sides of a comparison must use exactly these same terms.
struct Inputs {
  z3::context z;
  std::optional<SymbolicInput> input;
  std::optional<Term> memoryBytes;
  std::map<size_t, SymbolicCollection> collections;
  Terms args;
  Term valid;
  explicit Inputs(const Signature &sig, bool fresh = false);
  const SymbolicInput *bytes() const { return input ? &*input : nullptr; }
  const char *logic(bool floating, bool writer) const;
  Object witness(const z3::model &model, const Signature &sig) const;
};

class RuntimeReference;
class Translation {
public:
  Translation(Inputs &frame, const Summaries &callees,
              const std::map<NodeID, Function> *bodies = nullptr, std::string prefix = {},
              const SharedCalls *shared = nullptr)
      : z(frame.z), callees(callees), bodies(bodies), prefix(std::move(prefix)),
        shared(shared), frame(frame), input(frame.bytes()), assumptions(z.bool_val(true)),
        emitted(z) {
    if (frame.memoryBytes)
      arena.emplace(*frame.memoryBytes);
  }
  void observe(ExternalTrace &events) { trace = &events; }
  void induct(const Function &fn, const Expr &predicate) {
    loop = &inductionFold(fn.body);
    invariant = &predicate;
    writer = fn.sig.effects.output;
    phase = "initial";
  }

  Term eval(const Expr &, const Terms &, const Term *result, Term &live, bool record = true);
  Term execute(const Function &, Term &live);
  Value concreteResult(const z3::model &, const Term &, const Type &);
  Term apply(NodeID id, const Expr &origin, const Terms &actuals, Term &live);
  const Term &constraints() const { return assumptions; }
  const Term &outputLength() const { return emitted.length; }
  Term outputAt(const Term &index);
  Term failureCode() const;
  Term uncovered() const;
  bool usesFloat() const { return floating; }
  void require(Term &live, const Term &condition, const char *reason, bool record,
               const Expr &origin) {
    if (record)
      failures.push_back(
          {live && !condition, reason, application ? application : &origin, phase});
    live = live && condition;
  }
  void append(Term &live, const Term &count, const Term &bytes, const Expr &origin,
              std::optional<Term> offset = {}, std::span<const SymbolicSpan> writes = {}) {
    if (budget < writes.size())
      throw Error("unsupported", "expanded output snapshots exceed the formula budget");
    budget -= writes.size();
    require(live, z3::ule(count, emitted.maximum() - emitted.length), "output_limit", true,
            origin);
    emitted.append(live, count, bytes, std::move(offset), writes);
  }
  const std::optional<Term> &proofIndex() const { return arbitrary; }
  const std::optional<Term> &indexChoice() const { return choice; }
  std::optional<Term> sameIndex() const {
    if (!checkpoint || !arbitrary)
      return {};
    return *arbitrary == checkpoint->index;
  }
  void describeOutput(Object &witness, const z3::model &model) const {
    emitted.describe(witness, model);
  }
  void describeCheckpoint(Object &example, const Failure &failure,
                          const z3::model &model) const {
    if (!failure.phase)
      return;
    example["phase"] = failure.phase;
    if (std::string_view(failure.phase) == "initial")
      return;
    const auto &point = *checkpoint;
    example["count"] = slots::concrete(model, point.count, Type::I64);
    example["index"] = slots::concrete(model, point.index, Type::I64);
    example["state"] = slots::concrete(model, point.state, loop->type);
    if (point.outputLength)
      example["prior_output_length"] = slots::concrete(model, *point.outputLength, Type::I64);
  }
  Term violation() const {
    Term any = z.bool_val(false);
    for (const auto &failure : failures)
      any = any || failure.condition;
    return assumptions && any;
  }
  const Failure &cause(const z3::model &model) const {
    for (const auto &failure : failures)
      if (model.eval(failure.condition, true).is_true())
        return failure;
    throw Error("solver", "SAT model did not select a failing obligation");
  }

private:
  friend class RuntimeReference;
  RuntimeReference *runtime = nullptr;
  ExternalTrace *trace = nullptr;
  std::optional<SymbolicArena> arena;
  const Cleanup *cleanup = nullptr;
  Term invoke(const Function &, const Terms &, Term &);
  Term load(const Expr &, const Term &);
  Term selectValue(const Type &, const Term &condition, const Term &yes, const Term &no);
  Term allocate(const Expr &, const Terms &, const Term *, Term &, bool, Term *fits);
  Term allocationScope(const Expr &, const Terms &, const Term *, Term &, bool);
  Term mutate(const Expr &, const Terms &, const Term *, Term &, bool);
  Term byteArray(const Term &origin);
  Term lookup(const Expr &, const Terms &, const Term *, Term &, bool);
  Term element(const Type &source, const Term &view, const Term &index);
  Term collection(const Expr &, const Terms &, const Term *result, Term &live, bool record);
  z3::sort floatSort(const Type &type);
  Term floatWord(const Expr &, const Term &value, Term &live, bool record);
  Term cast(const Expr &, const Term &word, Term &live, bool record);
  Term numeric(const Expr &, const Term &left, const Term &right, Term &live, bool record);
  Term induction(const Expr &, const Terms &, Term &live);

  // The actual terms keep their Z3 identifiers live for the duration of a
  // translation. Each use independently checks coverage and charges its slice.
  struct Invocation {
    Terms args;
    Term result;
    std::optional<SymbolicOutput> chunk;
  };
  using CallKey = std::pair<NodeID, std::vector<unsigned>>;
  std::map<CallKey, Invocation> invocations;
  void relate(NodeID id, const Invocation &call, const Term &live);
  std::map<NodeID, std::vector<std::pair<const Invocation *, Term>>> previous;
  size_t congruences = CongruenceLimit;

  // A verified postcondition holds at every word. Keep the caller's path
  // separate so instantiation changes only the callee's bound proof index.
  struct Indexed {
    Term active, parameter, formula;
    size_t cost;
    Term at(const Term &index) const;
  };
  void specialize(const Term &subject, const Term &index);
  std::map<unsigned, std::vector<Indexed>> indexed;
  std::optional<Term> parameter;
  bool inSummary = false;
  size_t instances = IndexInstances, instanceBudget = IndexSlots;
  z3::context &z;
  const Summaries &callees;
  const std::map<NodeID, Function> *bodies;
  std::string prefix;
  const SharedCalls *shared;
  std::optional<Term> sharedFailure;
  unsigned nesting = 0;
  const Inputs &frame;
  const SymbolicInput *input;
  Term assumptions;
  SymbolicOutput emitted;
  const SymbolicOutput *observed = &emitted;
  Terms locals;
  std::vector<Failure> failures;
  const Expr *application = nullptr;
  const Expr *loop = nullptr;
  const Expr *invariant = nullptr;
  const char *phase = nullptr;
  bool writer = false;
  bool floating = false;
  std::optional<Checkpoint> checkpoint;
  std::optional<Term> arbitrary, choice;
  size_t calls = 0;
  size_t budget = FormulaSlots;
};

bool canonicalize(Context &, z3::solver &, const Terms &, z3::model &, SolverOptions);
bool selectWitness(Context &, z3::solver &, const Inputs &,
                   const std::optional<Term> &proofIndex, z3::model &, SolverOptions);
SolverResult inconclusive(z3::solver &);
void configure(z3::solver &, SolverOptions);
} // namespace graphc::detail::symbolic
