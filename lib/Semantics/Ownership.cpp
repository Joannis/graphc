#include "Ownership.h"
#include "Sites.h"

namespace graphc::detail {
namespace {
struct State {
  bool moved = false;
  bool exclusive = false;
  size_t readers = 0;
  bool operator==(const State &) const = default;
};

class Ownership {
  const Function &fn;
  const Value *source;
  Cleanup cleanup;
  // Parameters first, then locals in binding order. Indices survive vector
  // growth while an operand introduces nested bindings.
  std::vector<State> states;
  struct Loan {
    size_t index;
    bool exclusive;
  };
  using Loans = std::vector<Loan>;

  [[noreturn]] void reject(const Expr &expr, std::string code, std::string message) const {
    Error error(std::move(code), std::move(message), fn.id.str());
    if (source)
      error.location = sourceLocation("body", *source, expressionSite(fn.body, expr));
    throw error;
  }

  size_t binding(const Expr &expr, bool exclusive) const {
    size_t i = static_cast<size_t>(expr.number);
    if (expr.op == Op::Local && i < states.size() - fn.sig.parameters.size())
      i = states.size() - 1 - i;
    else if (expr.op != Op::Argument || i >= fn.sig.parameters.size())
      reject(expr, "lifetime", "bind the owner with let before accessing its storage");
    auto &state = states[i];
    if (state.moved)
      reject(expr, "moved", "use of a moved or dropped collection");
    if (state.exclusive || (exclusive && state.readers))
      reject(expr, "borrow", "conflicting access to borrowed storage");
    return i;
  }

  void borrow(const Expr &expr, Loans &loans, bool exclusive = false) {
    if (!exclusive && expr.op == Op::InputView)
      return;
    if (expr.op == Op::Slice || expr.op == Op::Borrow || expr.op == Op::At ||
        expr.op == Op::Get || expr.op == Op::Field) {
      // A projection keeps the entire parent tree live. In particular a
      // mutable sub-loan suspends its parent until the body returns.
      borrow(expr.inputs.at(0), loans, exclusive);
      readOperands(expr);
      return;
    }
    auto index = binding(expr, exclusive);
    if (exclusive)
      states[index].exclusive = true;
    else
      ++states[index].readers;
    loans.push_back({index, exclusive});
  }

  void release(const Loans &loans) {
    for (auto [index, exclusive] : loans) {
      if (exclusive)
        states[index].exclusive = false;
      else
        --states[index].readers;
    }
  }

  // Lookup consumes a key's contents, never its ownership. Finish those
  // reads at the lookup, even when the result lives much longer.
  void readOperands(const Expr &expr) {
    Loans loans;
    for (size_t i = 1; i < expr.inputs.size(); ++i)
      if (expr.inputs[i].type.collection())
        borrow(expr.inputs[i], loans);
      else
        evaluate(expr.inputs[i]);
    release(loans);
  }

  void scope(const Expr &site, const Type &type, const Expr &body) {
    states.emplace_back();
    evaluate(body);
    if (type.owner() && !states.back().moved)
      cleanup.locals.insert(&site);
    states.pop_back();
  }

  void branches(const Expr &expr) {
    auto before = states;
    if (expr.op == Op::TryAllocate)
      scope(expr, expr.inputs[0].type, expr.inputs[1]);
    else
      evaluate(expr.inputs[1]);
    auto yes = std::move(states);
    states = std::move(before);
    evaluate(expr.inputs[2]);
    if (states != yes)
      reject(expr, "ownership", "both branches must transfer or retain the same owners");
  }

  void loop(const Expr &expr) {
    const auto &args = expr.inputs;
    Loans loans;
    if (args[0].type.collection())
      borrow(args[0], loans);
    else
      evaluate(args[0]);
    evaluate(args[1]);
    auto before = states;
    // The accumulator is owned by this iteration. Unconsumed state is
    // dropped after the new accumulator has been evaluated.
    states.emplace_back();
    if (expr.op == Op::Each)
      states.emplace_back();
    scope(expr, args[1].type, args[2]);
    states.resize(before.size());
    if (states != before)
      reject(expr, "ownership", "a loop may not move or drop an outer owner");
    release(loans);
  }

  void evaluate(const Expr &expr) {
    const auto &args = expr.inputs;
    if (expr.type.borrowed())
      reject(expr, "lifetime", "borrowed values cannot escape their lexical scope");
    switch (expr.op) {
    case Op::Argument:
    case Op::Local:
      if (expr.type.owner()) {
        (void)binding(expr, true);
        reject(expr, "ownership", "use move to transfer ownership or borrow to read");
      }
      return;
    case Op::Drop:
    case Op::Move:
      states[binding(args.at(0), true)].moved = true;
      return;
    case Op::Let: {
      Loans loans;
      if (args[0].type.kind() == Type::Kind::View)
        borrow(args[0], loans);
      else
        evaluate(args[0]);
      scope(expr, args[0].type, args[1]);
      release(loans);
      return;
    }
    case Op::Mut: {
      Loans loans;
      borrow(args[0], loans, true);
      scope(expr, Type::mut(args[0].type.storage()), args[1]);
      release(loans);
      return;
    }
    case Op::TryAllocate:
    case Op::If:
      evaluate(args[0]);
      branches(expr);
      return;
    case Op::Fold:
    case Op::Each:
      loop(expr);
      return;
    case Op::External:
    case Op::Call: {
      Loans loans;
      for (const auto &arg : args)
        if (arg.type.borrowed())
          borrow(arg, loans, arg.type.kind() == Type::Kind::Mut);
        else
          evaluate(arg);
      release(loans);
      return;
    }
    case Op::TryExtend:
    case Op::Base64DecodeInto:
    case Op::Extend: {
      Loans loans;
      borrow(args[0], loans, true);
      borrow(args[1], loans);
      release(loans);
      return;
    }
    case Op::Remove: {
      Loans loans;
      borrow(args[0], loans, true);
      readOperands(expr);
      release(loans);
      return;
    }
    case Op::PutField:
    case Op::Push:
    case Op::TryPush:
    case Op::Reserve:
    case Op::TryReserve:
    case Op::Insert:
    case Op::TryInsert:
    case Op::Sort:
    case Op::SortBy:
    case Op::Clear:
    case Op::Put:
      if (args[0].type.collection()) {
        // The exclusive receiver is a non-transferable lexical binding.
        // Reads such as insert(m, k, get_or(m, k, 0) + 1) complete before
        // this operation writes. No shared loan may outlive that point.
        (void)binding(args[0], true);
        for (size_t i = 1; i < args.size(); ++i)
          evaluate(args[i]);
        return;
      }
      break;
    case Op::Field:
    case Op::Length:
    case Op::Capacity:
    case Op::At:
    case Op::Contains:
    case Op::Get:
    case Op::GetOr:
    case Op::Base64Encode:
    case Op::Base64Decode:
    case Op::Utf8:
    case Op::EmitBytes:
      if (args[0].type.collection()) {
        Loans loans;
        borrow(args[0], loans);
        readOperands(expr);
        release(loans);
        return;
      }
      break;
    default:
      break;
    }
    for (const auto &child : args)
      evaluate(child);
  }

public:
  Ownership(const Function &fn, const Value *source)
      : fn(fn), source(source), states(fn.sig.parameters.size()) {}

  Cleanup check() {
    evaluate(fn.body);
    for (size_t i = fn.sig.parameters.size(); i; --i)
      if (fn.sig.parameters[i - 1].owner() && !states[i - 1].moved)
        cleanup.parameters.push_back(i - 1);
    return std::move(cleanup);
  }
};
} // namespace

Cleanup checkOwnership(const Function &fn, const Value *source) {
  return Ownership(fn, source).check();
}
} // namespace graphc::detail
