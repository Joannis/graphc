#pragma once
#include "../Semantics/Invariant.h"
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

// The domain uses canonical input frames and one immutable byte array. Both
// sides of a comparison must use exactly these same terms.
struct Inputs {
  z3::context z;
  std::optional<SymbolicInput> input;
  Terms args;
  Term valid;
  explicit Inputs(const Signature &sig);
  const SymbolicInput *bytes() const { return input ? &*input : nullptr; }
  const char *logic(bool floating, bool writer) const;
  Object witness(const z3::model &model, const Signature &sig) const;
};

class Translation {
public:
  Translation(Inputs &frame, const Summaries &callees,
              const std::map<NodeID, Function> *bodies = nullptr, std::string prefix = {},
              const SharedCalls *shared = nullptr)
      : z(frame.z), callees(callees), bodies(bodies), prefix(std::move(prefix)),
        shared(shared), input(frame.bytes()), assumptions(z.bool_val(true)), emitted(z) {}
  void induct(const Function &fn, const Expr &predicate) {
    loop = &inductionFold(fn.body);
    invariant = &predicate;
    writer = fn.sig.effects.output;
    phase = "initial";
  }

  Term eval(const Expr &, const Terms &, const Term *result, Term &live, bool record = true);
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
  void append(Term &live, const Term &count, const Term &bytes, const Expr &origin) {
    require(live, z3::ule(count, emitted.maximum() - emitted.length), "output_limit", true,
            origin);
    emitted.append(live, count, bytes);
  }
  const std::optional<Term> &proofIndex() const { return arbitrary; }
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
  std::optional<Term> arbitrary;
  size_t calls = 0;
  size_t budget = FormulaSlots;
};

bool selectWitness(Context &, z3::solver &, const Terms &args,
                   const std::optional<SymbolicInput> &input,
                   const std::optional<Term> &proofIndex, z3::model &, SolverOptions);
SolverResult inconclusive(z3::solver &);
void configure(z3::solver &, SolverOptions);
} // namespace graphc::detail::symbolic
