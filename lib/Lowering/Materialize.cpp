#include "../Semantics/Sites.h"
#include "MLIR.h"
#include <algorithm>
#include <limits>
#include <llvm/ADT/DenseMap.h>
#include <mlir/Dialect/LLVMIR/LLVMDialect.h>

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
    if (function.sig.effects.input || function.sig.effects.output)
      b.getContext()->loadDialect<mlir::LLVM::LLVMDialect>();
    b.setInsertionPointToStart(module->getBody());
    for (const auto &[id, sig] : function.callees)
      if (id != function.id)
        func::FuncOp::create(b, loc, symbol(id), signature(sig)).setPrivate();
    impl = func::FuncOp::create(b, loc, symbol(function.id), signature(function.sig));
    b.setInsertionPointToStart(impl.addEntryBlock());
    depth = impl.getArgument(0);
    if (function.sig.effects.input) {
      data = impl.getArgument(firstParameter++);
      length = impl.getArgument(firstParameter++);
    }
    if (function.sig.effects.output) {
      sink = impl.getArgument(firstParameter++);
      capacity = impl.getArgument(firstParameter++);
      written = impl.getArgument(firstParameter++);
    }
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
  V depth, data, length, sink, capacity, written;
  size_t firstParameter = 1;
  using Values = llvm::SmallVector<V, 4>;
  using Types = llvm::SmallVector<mlir::Type, 4>;
  std::vector<Values> locals;
  llvm::DenseMap<const Expr *, size_t> sites;

  Types types(const Type &type) {
    Types result;
    for (auto slot : type.slots())
      result.push_back(slot == Type::I64 ? b.getI64Type() : b.getI1Type());
    return result;
  }

  void appendEffects(Types &inputs, Effects effects) {
    if (effects.input) {
      inputs.push_back(mlir::LLVM::LLVMPointerType::get(b.getContext()));
      inputs.push_back(b.getI64Type());
    }
    if (effects.output) {
      auto ptr = mlir::LLVM::LLVMPointerType::get(b.getContext());
      inputs.append({ptr, b.getI64Type(), ptr});
    }
  }

  mlir::FunctionType signature(const Signature &sig) {
    Types inputs{b.getI64Type()};
    appendEffects(inputs, sig.effects);
    for (const auto &type : sig.parameters)
      inputs.append(types(type));
    return b.getFunctionType(inputs, types(sig.result));
  }
  V integer(int64_t n, unsigned width = 64) {
    return arith::ConstantIntOp::create(b, loc, n, width);
  }
  V compare(Predicate pred, V a, V c) { return arith::CmpIOp::create(b, loc, pred, a, c); }
  void guard(V ok, llvm::StringRef kind, const Expr *origin = nullptr) {
    // Preorder is defined by the typed source tree, independent of the order
    // in which guards are materialized or reordered by later passes.
    if (origin && sites.empty()) {
      size_t next = 0;
      detail::eachExpression(function.body,
                             [&](const Expr &expr) { sites.try_emplace(&expr, ++next); });
    }
    auto site = origin ? sites.lookup(origin) : 0;
    if (origin && !site)
      throw Error("encoding", "missing guard site", function.id.str());
    sem::GuardOp::create(b, loc, ok, kind, function.id.str(), site);
  }

  V fromHost(V input, Type::Scalar slot) {
    if (slot == Type::Bool)
      return arith::TruncIOp::create(b, loc, b.getI1Type(), input);
    return input;
  }
  V toHost(V value) {
    if (value.getType().isInteger(1))
      return arith::ExtUIOp::create(b, loc, b.getI64Type(), value);
    return value;
  }

  // Frame offsets are constants derived from checked signatures. The optional
  // input region is read-only and has no graph-visible addresses.
  void frameWrapper() {
    namespace L = mlir::LLVM;
    b.getContext()->loadDialect<L::LLVMDialect>();
    auto ptr = L::LLVMPointerType::get(b.getContext());
    bool input = function.sig.effects.input;
    auto name = hostSymbol(function.id, true, function.sig.effects);
    Types parameters{ptr, ptr};
    appendEffects(parameters, function.sig.effects);
    auto entry = func::FuncOp::create(b, loc, name, b.getFunctionType(parameters, {}));
    b.setInsertionPointToStart(entry.addEntryBlock());
    auto address = [&](unsigned arg, int32_t index) -> V {
      return L::GEPOp::create(b, loc, ptr, b.getI64Type(), entry.getArgument(arg),
                              llvm::ArrayRef<L::GEPArg>{index});
    };
    Values args{integer(MaxCallDepth)};
    if (input) {
      V size = entry.getArgument(3);
      guard(compare(Predicate::ule, size, integer(MaxInputBytes)), "bounds");
      args.push_back(entry.getArgument(2));
      args.push_back(size);
    }
    if (function.sig.effects.output) {
      auto first = input ? 4 : 2;
      V limit = entry.getArgument(first + 1);
      V position = entry.getArgument(first + 2);
      guard(compare(Predicate::ule, limit, integer(MaxOutputBytes)), "bounds");
      L::StoreOp::create(b, loc, integer(0), position);
      args.append({entry.getArgument(first), limit, position});
    }
    int32_t index = 0;
    for (const auto &param : function.sig.parameters)
      for (auto slot : param.slots()) {
        auto word = L::LoadOp::create(b, loc, b.getI64Type(), address(0, index++));
        args.push_back(fromHost(word, slot));
      }
    auto call = func::CallOp::create(b, loc, impl, args);
    index = 0;
    for (V value : call.getResults()) {
      auto word = toHost(value);
      L::StoreOp::create(b, loc, word, address(1, index++));
    }
    func::ReturnOp::create(b, loc);
  }

  void wrapper() {
    b.setInsertionPointToEnd(module->getBody());
    if (function.sig.framed())
      return frameWrapper();
    llvm::SmallVector<mlir::Type> signature(MaxParameters, b.getI64Type());
    auto entry = func::FuncOp::create(b, loc, entrySymbol(function.id),
                                      b.getFunctionType(signature, b.getI64Type()));
    b.setInsertionPointToStart(entry.addEntryBlock());
    Values args{integer(MaxCallDepth)};
    for (size_t i = 0; i < function.sig.parameters.size(); ++i)
      args.push_back(fromHost(entry.getArgument(i), function.sig.parameters[i].slots()[0]));
    V result = func::CallOp::create(b, loc, impl, args).getResult(0);
    func::ReturnOp::create(b, loc, toHost(result));
  }

  // Dynamic indexing never turns graph data into a memory address. Select a
  // whole element, including inactive lanes, in one bounded comparison chain.
  Values indexed(const Expr &expr) {
    const auto &array = expr.inputs.at(0).type;
    auto values = expression(expr.inputs[0]);
    V index = expression(expr.inputs[1]).front();
    bool write = expr.op == Op::Put;
    auto result = write ? expression(expr.inputs[2])
                        : Values(values.begin(), values.begin() + array.part(0).width());
    guard(compare(Predicate::ult, index, integer(array.length())), "bounds", &expr);
    for (size_t i = write ? 0 : 1; i < array.length(); ++i) {
      auto match = compare(Predicate::eq, index, integer(i));
      for (size_t j = 0; j < result.size(); ++j) {
        auto &slot = values[i * result.size() + j];
        auto &candidate = write ? slot : result[j];
        candidate =
            arith::SelectOp::create(b, loc, match, write ? result[j] : slot, candidate);
      }
    }
    return write ? values : result;
  }

  V byte(V index, const Expr &expr) {
    // Negative signed indices compare above every valid unsigned length.
    // The address and load are only materialized on the valid path. This
    // remains safe for a null pointer paired with a zero-length region.
    auto valid = compare(Predicate::ult, index, length);
    auto branch = scf::IfOp::create(b, loc, mlir::TypeRange{b.getI64Type()}, valid, true);
    mlir::OpBuilder::InsertionGuard restore(b);
    b.setInsertionPointToStart(branch.thenBlock());
    auto ptr = mlir::LLVM::GEPOp::create(b, loc, data.getType(), b.getI8Type(), data,
                                         mlir::ValueRange{index});
    auto word = mlir::LLVM::LoadOp::create(b, loc, b.getI8Type(), ptr, 1);
    auto result = arith::ExtUIOp::create(b, loc, b.getI64Type(), word);
    scf::YieldOp::create(b, loc, mlir::ValueRange{result});
    b.setInsertionPointToStart(branch.elseBlock());
    guard(valid, "bounds", &expr);
    scf::YieldOp::create(b, loc, mlir::ValueRange{integer(0)});
    return branch.getResult(0);
  }

  // The host initializes one cursor per invocation. All contributing calls
  // share it. No graph operation can inspect or replace either address.
  V emit(V value, const Expr &expr) {
    namespace L = mlir::LLVM;
    auto position = L::LoadOp::create(b, loc, b.getI64Type(), written);
    auto valid = compare(Predicate::ule, value, integer(255));
    auto space = compare(Predicate::ult, position, capacity);
    auto ok = arith::AndIOp::create(b, loc, valid, space);
    auto branch = scf::IfOp::create(b, loc, ok, true);
    mlir::OpBuilder::InsertionGuard restore(b);
    b.setInsertionPointToStart(branch.thenBlock());
    auto ptr = L::GEPOp::create(b, loc, sink.getType(), b.getI8Type(), sink,
                                mlir::ValueRange{position});
    auto byte = arith::TruncIOp::create(b, loc, b.getI8Type(), value);
    L::StoreOp::create(b, loc, byte, ptr, 1);
    auto next = arith::AddIOp::create(b, loc, position, integer(1));
    L::StoreOp::create(b, loc, next, written);
    b.setInsertionPointToStart(branch.elseBlock());
    guard(valid, "byte_range", &expr);
    guard(space, "output_limit", &expr);
    return value;
  }

  Values expression(const Expr &expr) {
    auto operand = [&](size_t i) { return expression(expr.inputs.at(i)); };
    auto scalar = [&](size_t i) -> V { return operand(i).front(); };
    switch (expr.op) {
    case Op::Integer:
      return {integer(expr.number)};
    case Op::Boolean:
      return {integer(expr.number, 1)};
    case Op::InputLength:
      return {length};
    case Op::Byte:
      return {byte(scalar(0), expr)};
    case Op::Emit:
      return {emit(scalar(0), expr)};
    case Op::Argument: {
      size_t start = firstParameter;
      for (int64_t i = 0; i < expr.number; ++i)
        start += function.sig.parameters[i].width();
      auto range = impl.getArguments().slice(start, expr.type.width());
      return Values(range.begin(), range.end());
    }
    case Op::Constant:
    case Op::Literal:
    case Op::Array:
    case Op::Record: {
      Values slots;
      for (const auto &child : expr.inputs)
        slots.append(expression(child));
      return slots;
    }
    case Op::At:
    case Op::Put:
      return indexed(expr);
    case Op::Length:
      (void)operand(0);
      return {integer(expr.number)};
    case Op::IsOk:
      return {scalar(0)};
    case Op::Ok:
    case Op::Error: {
      auto payload = operand(0);
      auto ok = expr.op == Op::Ok;
      Values result{integer(ok, 1)};
      for (size_t i = 0; i < 2; ++i) {
        if (ok == (i == 0))
          result.append(payload);
        else
          for (auto slot : expr.type.part(i).slots())
            result.push_back(integer(0, slot == Type::Bool ? 1 : 64));
      }
      return result;
    }
    case Op::Unwrap:
    case Op::UnwrapError:
    case Op::Field:
    case Op::With: {
      auto value = operand(0);
      auto first = value.begin() + expr.inputs.at(0).type.offset(expr.number);
      if (expr.op == Op::With) {
        auto replacement = operand(1);
        std::copy(replacement.begin(), replacement.end(), first);
        return value;
      }
      if (expr.op == Op::Unwrap || expr.op == Op::UnwrapError)
        guard(compare(Predicate::eq, value.front(), integer(expr.number == 0, 1)), "variant",
              &expr);
      return Values(first, first + expr.type.width());
    }
    case Op::Local:
      return locals.at(locals.size() - 1 - expr.number);
    case Op::Let: {
      locals.push_back(operand(0));
      auto body = operand(1);
      locals.pop_back();
      return body;
    }
    case Op::Fold: {
      auto count = scalar(0);
      auto zero = integer(0);
      auto ok = compare(Predicate::ule, count, integer(expr.number));
      guard(ok, "bounds", &expr);
      auto upper = arith::SelectOp::create(b, loc, ok, count, zero);
      auto initial = operand(1);
      auto loop = scf::ForOp::create(b, loc, zero, upper, integer(1), initial);
      mlir::OpBuilder::InsertionGuard restore(b);
      b.setInsertionPointToStart(loop.getBody());
      locals.push_back({loop.getInductionVar()});
      auto iters = loop.getRegionIterArgs();
      locals.emplace_back(iters.begin(), iters.end());
      auto step = operand(2);
      locals.pop_back();
      locals.pop_back();
      scf::YieldOp::create(b, loc, step);
      return Values(loop.getResults());
    }
    case Op::Call: {
      Values args{arith::SubIOp::create(b, loc, depth, integer(1))};
      auto effects = function.callees.at(expr.target).effects;
      if (effects.input)
        args.append({data, length});
      if (effects.output)
        args.append({sink, capacity, written});
      for (const auto &arg : expr.inputs)
        args.append(expression(arg));
      auto call = func::CallOp::create(b, loc, symbol(expr.target), types(expr.type), args);
      return Values(call.getResults());
    }
    case Op::Assert:
      guard(scalar(0), "assertion", &expr);
      return operand(1);
    case Op::Not: {
      auto arg = scalar(0);
      return {arith::XOrIOp::create(b, loc, arg, integer(1, 1))};
    }
    case Op::If: {
      auto condition = scalar(0);
      auto op = scf::IfOp::create(b, loc, types(expr.type), condition, true);
      mlir::OpBuilder::InsertionGuard restore(b);
      b.setInsertionPointToStart(op.thenBlock());
      scf::YieldOp::create(b, loc, operand(1));
      b.setInsertionPointToStart(op.elseBlock());
      scf::YieldOp::create(b, loc, operand(2));
      return Values(op.getResults());
    }
    case Op::Eq:
    case Op::Ne: {
      auto lhs = operand(0);
      auto rhs = operand(1);
      V equal = compare(Predicate::eq, lhs.front(), rhs.front());
      for (size_t i = 1; i < lhs.size(); ++i) {
        V match = compare(Predicate::eq, lhs[i], rhs[i]);
        equal = arith::AndIOp::create(b, loc, equal, match);
      }
      if (expr.op == Op::Ne)
        equal = arith::XOrIOp::create(b, loc, equal, integer(1, 1));
      return {equal};
    }
    default:
      auto lhs = scalar(0);
      auto rhs = scalar(1);
      return {binary(expr, lhs, rhs)};
    }
  }

  V binary(const Expr &expr, V lhs, V rhs) {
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
      guard(safe, "division", &expr);
      // Even if the failure handler returned, LLVM must never see a poisoned divisor.
      rhs = arith::SelectOp::create(b, loc, safe, rhs, integer(1));
      if (expr.op == Op::Div)
        return arith::DivSIOp::create(b, loc, lhs, rhs);
      return arith::RemSIOp::create(b, loc, lhs, rhs);
    }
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
