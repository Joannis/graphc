#include "MLIR.h"
#include <algorithm>
#include <limits>

namespace graphc {
namespace {
namespace arith = mlir::arith;
namespace func = mlir::func;
namespace scf = mlir::scf;
using V = mlir::Value;
using Predicate = arith::CmpIPredicate;

class Materializer {
public:
  Materializer(mlir::MLIRContext &context, const Function &fn)
      : function(fn), b(&context), loc(mlir::NameLoc::get(b.getStringAttr(fn.id.str()))),
        module(mlir::ModuleOp::create(loc)) {}
  mlir::ModuleOp build() {
    b.setInsertionPointToStart(module->getBody());
    for (const auto &[id, sig] : function.callees)
      if (id != function.id)
        func::FuncOp::create(b, loc, symbol(id), signature(sig)).setPrivate();
    impl = func::FuncOp::create(b, loc, symbol(function.id), signature(function.sig));
    b.setInsertionPointToStart(impl.addEntryBlock());
    depth = impl.getArgument(0);
    guard(compare(Predicate::sgt, depth, integer(0)), "depth");
    auto result = expression(function.body);
    func::ReturnOp::create(b, loc, result);
    wrapper();
    return *module;
  }

private:
  const Function &function;
  mlir::OpBuilder b;
  mlir::Location loc;
  mlir::OwningOpRef<mlir::ModuleOp> module;
  func::FuncOp impl;
  V depth;
  std::vector<V> locals;

  mlir::Type scalar(Type t) { return t == Type::I64 ? b.getI64Type() : b.getI1Type(); }
  mlir::FunctionType signature(const Signature &sig) {
    llvm::SmallVector<mlir::Type> inputs{b.getI64Type()};
    for (auto type : sig.parameters)
      inputs.push_back(scalar(type));
    return b.getFunctionType(inputs, scalar(sig.result));
  }
  V integer(int64_t n, unsigned width = 64) {
    return arith::ConstantIntOp::create(b, loc, n, width);
  }
  V compare(Predicate pred, V a, V c) { return arith::CmpIOp::create(b, loc, pred, a, c); }
  void guard(V ok, llvm::StringRef kind) {
    sem::GuardOp::create(b, loc, ok, kind, function.id.str());
  }

  void wrapper() {
    // All public ORC entry points have one C-compatible signature. Calls between
    // generated functions keep i1 values and an explicit remaining stack budget.
    b.setInsertionPointToEnd(module->getBody());
    llvm::SmallVector<mlir::Type> types(MaxParameters, b.getI64Type());
    auto entry = func::FuncOp::create(b, loc, entrySymbol(function.id),
                                      b.getFunctionType(types, b.getI64Type()));
    b.setInsertionPointToStart(entry.addEntryBlock());
    llvm::SmallVector<V> args{integer(MaxCallDepth)};
    for (size_t i = 0; i < function.sig.parameters.size(); ++i) {
      V arg = entry.getArgument(i);
      if (function.sig.parameters[i] == Type::Bool)
        arg = arith::TruncIOp::create(b, loc, b.getI1Type(), arg);
      args.push_back(arg);
    }
    V result = func::CallOp::create(b, loc, impl, args).getResult(0);
    if (function.sig.result == Type::Bool)
      result = arith::ExtUIOp::create(b, loc, b.getI64Type(), result);
    func::ReturnOp::create(b, loc, result);
  }

  V expression(const Expr &expr) {
    auto operand = [&](size_t i) { return expression(expr.inputs.at(i)); };
    switch (expr.op) {
    case Op::Integer:
      return integer(expr.number);
    case Op::Boolean:
      return integer(expr.number, 1);
    case Op::Argument:
      return impl.getArgument(1 + expr.number);
    case Op::Local:
      return locals.at(locals.size() - 1 - expr.number);
    case Op::Let: {
      auto value = operand(0);
      locals.push_back(value);
      auto body = operand(1);
      locals.pop_back();
      return body;
    }
    case Op::Fold: {
      auto count = operand(0);
      auto zero = integer(0);
      auto ok = compare(Predicate::ule, count, integer(expr.number));
      guard(ok, "bounds");
      auto upper = arith::SelectOp::create(b, loc, ok, count, zero);
      auto initial = operand(1);
      auto loop =
          scf::ForOp::create(b, loc, zero, upper, integer(1), mlir::ValueRange{initial});
      mlir::OpBuilder::InsertionGuard restore(b);
      b.setInsertionPointToStart(loop.getBody());
      locals.push_back(loop.getInductionVar());
      locals.push_back(loop.getRegionIterArgs().front());
      auto step = operand(2);
      locals.pop_back();
      locals.pop_back();
      scf::YieldOp::create(b, loc, step);
      return loop.getResult(0);
    }
    case Op::Call: {
      llvm::SmallVector<V> args;
      args.push_back(arith::SubIOp::create(b, loc, depth, integer(1)));
      for (const auto &arg : expr.inputs)
        args.push_back(expression(arg));
      return func::CallOp::create(b, loc, symbol(expr.target),
                                  mlir::TypeRange{scalar(expr.type)}, args)
          .getResult(0);
    }
    case Op::Assert:
      guard(operand(0), "assertion");
      return operand(1);
    case Op::Not: {
      auto arg = operand(0);
      return arith::XOrIOp::create(b, loc, arg, integer(1, 1));
    }
    case Op::If: {
      auto condition = operand(0);
      auto op =
          scf::IfOp::create(b, loc, mlir::TypeRange{scalar(expr.type)}, condition, true);
      mlir::OpBuilder::InsertionGuard restore(b);
      b.setInsertionPointToStart(op.thenBlock());
      scf::YieldOp::create(b, loc, operand(1));
      b.setInsertionPointToStart(op.elseBlock());
      scf::YieldOp::create(b, loc, operand(2));
      return op.getResult(0);
    }
    default:
      break;
    }

    auto lhs = operand(0);
    auto rhs = operand(1);
    switch (expr.op) {
    case Op::Add:
      return arith::AddIOp::create(b, loc, lhs, rhs);
    case Op::Sub:
      return arith::SubIOp::create(b, loc, lhs, rhs);
    case Op::Mul:
      return arith::MulIOp::create(b, loc, lhs, rhs);
    case Op::BitAnd:
      return arith::AndIOp::create(b, loc, lhs, rhs);
    case Op::BitOr:
      return arith::OrIOp::create(b, loc, lhs, rhs);
    case Op::BitXor:
      return arith::XOrIOp::create(b, loc, lhs, rhs);
    case Op::Shl:
    case Op::LShr:
    case Op::AShr: {
      auto amount = arith::AndIOp::create(b, loc, rhs, integer(63));
      if (expr.op == Op::Shl)
        return arith::ShLIOp::create(b, loc, lhs, amount);
      if (expr.op == Op::LShr)
        return arith::ShRUIOp::create(b, loc, lhs, amount);
      return arith::ShRSIOp::create(b, loc, lhs, amount);
    }
    case Op::Div:
    case Op::Rem: {
      auto nonzero = compare(Predicate::ne, rhs, integer(0));
      auto notMin = compare(Predicate::ne, lhs, integer(std::numeric_limits<int64_t>::min()));
      auto notMinusOne = compare(Predicate::ne, rhs, integer(-1));
      auto noOverflow = arith::OrIOp::create(b, loc, notMin, notMinusOne);
      auto safe = arith::AndIOp::create(b, loc, nonzero, noOverflow);
      guard(safe, "division");
      // Even if the failure handler returned, LLVM must never see a poisoned divisor.
      rhs = arith::SelectOp::create(b, loc, safe, rhs, integer(1));
      if (expr.op == Op::Div)
        return arith::DivSIOp::create(b, loc, lhs, rhs);
      return arith::RemSIOp::create(b, loc, lhs, rhs);
    }
    case Op::Eq:
      return compare(Predicate::eq, lhs, rhs);
    case Op::Ne:
      return compare(Predicate::ne, lhs, rhs);
    case Op::Lt:
      return compare(Predicate::slt, lhs, rhs);
    case Op::Le:
      return compare(Predicate::sle, lhs, rhs);
    case Op::Gt:
      return compare(Predicate::sgt, lhs, rhs);
    case Op::Ge:
      return compare(Predicate::sge, lhs, rhs);
    case Op::And:
      return arith::AndIOp::create(b, loc, lhs, rhs);
    case Op::Or:
      return arith::OrIOp::create(b, loc, lhs, rhs);
    default:
      throw Error("operation", "invalid executable operation", function.id.str());
    }
  }
};
} // namespace

std::string materialize(const Function &function) {
  detail::Session session;
  Materializer materializer(session.context, function);
  return session.checkedText(materializer.build(), function.id);
}
} // namespace graphc
