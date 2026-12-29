#include "Materialize.h"
#include "../Semantics/Ownership.h"
#include "../Semantics/Sites.h"
#include "MLIR.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Semantics/Storage.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <llvm/ADT/DenseMap.h>
#include <llvm/Support/SaveAndRestore.h>
#include <mlir/Dialect/LLVMIR/LLVMDialect.h>
#include <optional>

namespace graphc {
namespace {
namespace arith = mlir::arith;
namespace func = mlir::func;
namespace scf = mlir::scf;
using V = mlir::Value;
using Predicate = arith::CmpIPredicate;
using FPredicate = arith::CmpFPredicate;

constexpr int64_t MaxLocalByteCapacity = 32;
constexpr int64_t MaxLocalByteStorage = 256;
constexpr size_t MaxLocalByteVisits = 8192;

bool localByteOperation(Op op) {
  switch (op) {
  case Op::At:
  case Op::Capacity:
  case Op::Clear:
  case Op::Length:
  case Op::Push:
  case Op::Put:
    return true;
  default:
    return false;
  }
}

// The candidate is binding 0 relative to its let body. Track a direct mut loan
// as a second name for the same buffer. Reject every other use, including a
// view, call, transfer or explicit drop. Count both arms as an upper bound;
// appends to this owner in a loop body have no bound in this analysis.
bool localByteUses(const Expr &expr, int64_t depth, std::optional<int64_t> loan,
                   bool repeated, int64_t &pushesLeft, size_t &visitsLeft) {
  if (visitsLeft == 0)
    return false;
  --visitsLeft;
  auto namesBuffer = [&](const Expr &e) {
    if (e.op != Op::Local)
      return false;
    int64_t slot = depth - 1 - e.number;
    return slot == 0 || slot == loan;
  };
  if (namesBuffer(expr))
    return false;
  bool receiver = !expr.inputs.empty() && namesBuffer(expr.inputs.front());
  if (receiver && expr.op != Op::Mut && !localByteOperation(expr.op))
    return false;
  if (receiver && expr.op == Op::Push && (repeated || --pushesLeft < 0))
    return false;

  for (size_t i = receiver ? 1 : 0; i < expr.inputs.size(); ++i) {
    int64_t bindings = 0;
    bool loopBody = i == 2 && (expr.op == Op::Fold || expr.op == Op::Each);
    if (i == 1 && (expr.op == Op::Let || expr.op == Op::Mut || expr.op == Op::TryAllocate))
      bindings = 1;
    if (loopBody)
      bindings = expr.op == Op::Each ? 3 : 2;
    if (!localByteUses(expr.inputs[i], depth + bindings,
                       receiver && expr.op == Op::Mut ? std::optional{depth} : loan,
                       repeated || loopBody, pushesLeft, visitsLeft))
      return false;
  }
  return true;
}

class Materializer {
public:
  Materializer(mlir::MLIRContext &context, const Function &fn,
               const std::map<NodeID, Function> &wrappers, bool optimize = false,
               bool promoteByteBuffers = false)
      : function(fn), wrappers(wrappers), optimize(optimize),
        promoteByteBuffers(promoteByteBuffers), b(&context),
        loc(mlir::NameLoc::get(b.getStringAttr(fn.id.str()))),
        module(mlir::ModuleOp::create(loc)) {}
  mlir::ModuleOp build() {
    if (function.sig.effects.input || function.sig.effects.output ||
        function.sig.effects.memory || !function.sig.capabilities.empty())
      b.getContext()->loadDialect<mlir::LLVM::LLVMDialect>();
    b.setInsertionPointToStart(module->getBody());
    if (function.sig.effects.memory) {
      auto i64 = b.getI64Type();
      auto ptr = mlir::LLVM::LLVMPointerType::get(b.getContext());
      runtime = func::FuncOp::create(b, loc, "graphc_memory",
                                     b.getFunctionType({ptr, i64, i64, i64, i64, ptr}, {}));
      runtime.setPrivate();
    }
    if (!function.sig.capabilities.empty()) {
      auto i64 = b.getI64Type();
      auto ptr = mlir::LLVM::LLVMPointerType::get(b.getContext());
      bridge = func::FuncOp::create(b, loc, "graphc_external",
                                    b.getFunctionType({i64, i64, i64, i64, i64, ptr}, {}));
      bridge.setPrivate();
      if (std::ranges::any_of(function.sig.capabilities,
                              [](const auto &op) { return op.second.buffers.has_value(); })) {
        buffered = func::FuncOp::create(
            b, loc, "graphc_buffered",
            b.getFunctionType({i64, i64, i64, i64, i64, ptr, ptr, i64, i64}, {}));
        buffered.setPrivate();
      }
    }
    std::set<NodeID> declared;
    auto declare = [&](const Function &fn) {
      for (const auto &[id, sig] : fn.callees)
        if (id != function.id && !wrappers.contains(id) && declared.insert(id).second)
          func::FuncOp::create(b, loc, symbol(id), signature(sig)).setPrivate();
    };
    declare(function);
    for (auto &[id, wrapper] : wrappers)
      declare(wrapper);
    impl = func::FuncOp::create(b, loc, symbol(function.id), signature(function.sig));
    b.setInsertionPointToStart(impl.addEntryBlock());
    size_t firstParameter = 1;
    // Allocate once per stack frame, even when a call is inside a fold.
    if (bridge || runtime)
      scratch = mlir::LLVM::AllocaOp::create(b, loc,
                                             mlir::LLVM::LLVMPointerType::get(b.getContext()),
                                             b.getI64Type(), integer(GC_FRAME_WORDS), 8);
    if (function.sig.effects.input) {
      data = impl.getArgument(firstParameter++);
      length = impl.getArgument(firstParameter++);
    }
    if (function.sig.effects.output) {
      sink = impl.getArgument(firstParameter++);
      capacity = impl.getArgument(firstParameter++);
      written = impl.getArgument(firstParameter++);
    }
    if (runtime)
      memory = impl.getArgument(firstParameter++);
    Values parameters(impl.getArguments().drop_front(firstParameter));
    auto result = body(function, impl.getArgument(0), parameters);
    func::ReturnOp::create(b, loc, result);
    wrapper();
    return *module;
  }

private:
  const Function &function;
  const std::map<NodeID, Function> &wrappers;
  bool optimize, promoteByteBuffers;
  const Function *active = &function;
  mlir::OpBuilder b;
  mlir::Location loc;
  mlir::OwningOpRef<mlir::ModuleOp> module;
  func::FuncOp impl, bridge, buffered, runtime, staticBuffer;
  llvm::DenseMap<mlir::StringAttr, mlir::LLVM::GlobalOp> strings;
  V depth, data, length, sink, capacity, written, scratch, memory;
  detail::Cleanup cleanup;
  llvm::ArrayRef<V> formals;
  size_t inlineSlots = 131072, inlineBytes = 4 * 1024 * 1024;
  unsigned nesting = 0;
  using Values = llvm::SmallVector<V, 4>;
  using Types = llvm::SmallVector<mlir::Type, 4>;
  std::vector<Values> locals;
  struct LocalBytes {
    V data, count;
    int64_t capacity;
  };
  llvm::DenseMap<V, LocalBytes> localBytes;
  int64_t localByteStorage = MaxLocalByteStorage;
  size_t localByteVisits = MaxLocalByteVisits;
  llvm::DenseMap<const Expr *, size_t> sites;

  // Evaluate the caller's arguments first. Each wrapper gets its own
  // bindings, depth, ownership plan and original node/site numbers. All
  // activations use the containing frame's single synchronous scratch area.
  Values body(const Function &fn, V budget, llvm::ArrayRef<V> parameters) {
    if (&fn != &function) {
      if (nesting > 8)
        throw Error("limit", "inline wrapper depth exceeds eight", fn.id.str());
      detail::eachExpression(fn.body, [&](const Expr &expr) {
        size_t bytes = expr.text ? expr.text->size() : 0;
        if (expr.type.width() > inlineSlots || bytes > inlineBytes)
          throw Error("limit", "inline wrapper expansion exceeds per-function limit",
                      fn.id.str());
        inlineSlots -= expr.type.width();
        inlineBytes -= bytes;
      });
    }
    llvm::SaveAndRestore level(nesting, nesting + 1);
    llvm::SaveAndRestore owner(active, &fn);
    llvm::SaveAndRestore limit(depth, budget);
    llvm::SaveAndRestore args(formals, parameters);
    llvm::SaveAndRestore vars(locals, decltype(locals){});
    llvm::SaveAndRestore origins(sites, decltype(sites){});
    llvm::SaveAndRestore plan(cleanup, fn.sig.effects.memory ? detail::checkOwnership(fn)
                                                             : detail::Cleanup{});
    llvm::SaveAndRestore<mlir::Location> location(
        loc, mlir::NameLoc::get(b.getStringAttr(fn.id.str())));
    guard(compare(Predicate::sgt, depth, integer(0)), "depth");
    auto result = expression(fn.body);
    for (size_t i : cleanup.parameters) {
      size_t lane = 0;
      for (size_t j = 0; j < i; ++j)
        lane += fn.sig.parameters[j].width();
      drop(fn.sig.parameters[i], formals[lane], nullptr);
    }
    return result;
  }

  Types types(const Type &type) {
    Types result;
    for (auto slot : type.slots())
      result.push_back(slot == Type::Bool ? b.getI1Type() : b.getI64Type());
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
    if (effects.memory)
      inputs.push_back(mlir::LLVM::LLVMPointerType::get(b.getContext()));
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
  size_t siteOf(const Expr *origin) {
    // Preorder is defined by the typed source tree, independent of the order
    // in which guards are materialized or reordered by later passes.
    if (origin && sites.empty()) {
      size_t next = 0;
      detail::eachExpression(active->body,
                             [&](const Expr &expr) { sites.try_emplace(&expr, ++next); });
    }
    auto site = origin ? sites.lookup(origin) : 0;
    if (origin && !site)
      throw Error("encoding", "missing expression site", active->id.str());
    return site;
  }
  void guard(V ok, llvm::StringRef kind, const Expr *origin = nullptr) {
    sem::GuardOp::create(b, loc, ok, kind, active->id.str(), siteOf(origin));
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

  V slot(int32_t index) {
    namespace L = mlir::LLVM;
    return L::GEPOp::create(b, loc, scratch.getType(), b.getI64Type(), scratch,
                            llvm::ArrayRef<L::GEPArg>{index});
  }

  Values external(const Expr &expr) {
    namespace L = mlir::LLVM;
    const auto &cap = active->sig.capabilities.at(expr.capability);
    auto key = capabilityKey(expr.capability, cap);
    // Nested calls share scratch. Evaluate all operands before writing any
    // words. The only addresses in this ABI are compiler-owned constants.
    Values args;
    for (const auto &operand : expr.inputs)
      args.append(expression(operand));
    for (int i = 0; i < 4; ++i)
      L::StoreOp::create(b, loc, integer(detail::identityWord(key, 8 * i)), slot(i));
    int32_t index = 4;
    for (V value : args)
      L::StoreOp::create(b, loc, toHost(value), slot(index++));
    Values frame{integer(detail::identityWord(active->id, 0)),
                 integer(detail::identityWord(active->id, 8)),
                 integer(siteOf(&expr)),
                 integer(args.size()),
                 integer(expr.type.width()),
                 scratch};
    if (cap.buffers) {
      frame.push_back(memory);
      frame.push_back(integer(cap.bufferLayout()));
      frame.push_back(integer(cap.outputKind()));
    }
    func::CallOp::create(b, loc, cap.buffers ? buffered : bridge, frame);
    Values result;
    index = 0;
    for (auto type : expr.type.slots()) {
      auto lane = L::LoadOp::create(b, loc, b.getI64Type(), slot(index++));
      result.push_back(fromHost(lane, type));
    }
    return result;
  }

  // Frame offsets are constants derived from checked signatures. The optional
  // input region is read-only and has no graph-visible addresses.
  void frameWrapper(const Signature &sig, NodeID target, llvm::StringRef name,
                    int64_t frames) {
    namespace L = mlir::LLVM;
    b.getContext()->loadDialect<L::LLVMDialect>();
    auto ptr = L::LLVMPointerType::get(b.getContext());
    bool input = sig.effects.input;
    Types parameters{ptr, ptr};
    // One stable host ABI for all memory entry points. Internal calls pass
    // only the effects explicitly declared by the callee.
    appendEffects(parameters, runtime ? Effects{true, true, true} : sig.effects);
    auto entry = func::FuncOp::create(b, loc, name, b.getFunctionType(parameters, {}));
    b.setInsertionPointToStart(entry.addEntryBlock());
    auto address = [&](unsigned arg, int32_t index) -> V {
      return L::GEPOp::create(b, loc, ptr, b.getI64Type(), entry.getArgument(arg),
                              llvm::ArrayRef<L::GEPArg>{index});
    };
    Values args{integer(frames)};
    if (input) {
      V size = entry.getArgument(3);
      guard(compare(Predicate::ule, size, integer(MaxInputBytes)), "bounds");
      args.push_back(entry.getArgument(2));
      args.push_back(size);
    }
    if (sig.effects.output) {
      auto first = input || runtime ? 4 : 2;
      V limit = entry.getArgument(first + 1);
      V position = entry.getArgument(first + 2);
      guard(compare(Predicate::ule, limit, integer(MaxOutputBytes)), "bounds");
      L::StoreOp::create(b, loc, integer(0), position);
      args.append({entry.getArgument(first), limit, position});
    }
    if (runtime)
      args.push_back(entry.getArgument(7));
    int32_t index = 0;
    for (const auto &param : sig.parameters)
      for (auto slot : param.slots()) {
        auto word = L::LoadOp::create(b, loc, b.getI64Type(), address(0, index++));
        args.push_back(fromHost(word, slot));
      }
    auto call = func::CallOp::create(b, loc, symbol(target), types(sig.result), args);
    index = 0;
    for (V value : call.getResults()) {
      auto word = toHost(value);
      L::StoreOp::create(b, loc, word, address(1, index++));
    }
    func::ReturnOp::create(b, loc);
  }

  void wrapper() {
    b.setInsertionPointToEnd(module->getBody());
    if (function.taskGroup) {
      // Only a scheduler can enter this group. Each task receives the
      // same remaining call depth as the reference body's direct call.
      for (const auto &[target, sig] : function.callees) {
        b.setInsertionPointToEnd(module->getBody());
        frameWrapper(sig, target, taskSymbol(function.id, target), MaxCallDepth - 1);
      }
      return;
    }
    if (function.sig.framed())
      return frameWrapper(function.sig, function.id,
                          hostSymbol(function.id, true, function.sig.effects), MaxCallDepth);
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

  V validCodePoint(V value) {
    auto inRange = compare(Predicate::ule, value, integer(0x10ffff));
    auto fromSurrogate = arith::SubIOp::create(b, loc, value, integer(0xd800));
    auto scalar = compare(Predicate::uge, fromSurrogate, integer(0x800));
    return arith::AndIOp::create(b, loc, inRange, scalar);
  }

  // Inactive elements are always all-zero, including nested tags and lengths.
  void resizeSequence(Values &values, const Type &type) {
    auto slots = type.slots();
    if (values.size() > slots.size())
      values.resize(slots.size());
    V word, bit;
    for (size_t i = values.size(); i < slots.size(); ++i) {
      auto &zero = slots[i] == Type::Bool ? bit : word;
      if (!zero)
        zero = integer(0, slots[i] == Type::Bool ? 1 : 64);
      values.push_back(zero);
    }
  }

  Values sequence(const Expr &expr) {
    Values values{integer(expr.inputs.size())};
    for (const auto &child : expr.inputs)
      values.append(expression(child));
    // Finish evaluating every operand before the constructor's own checks.
    if (expr.op == Op::String && values.size() > 1) {
      V valid = validCodePoint(values[1]);
      for (size_t i = 2; i < values.size(); ++i)
        valid = arith::AndIOp::create(b, loc, valid, validCodePoint(values[i]));
      guard(valid, "unicode", &expr);
    }
    resizeSequence(values, expr.type);
    return values;
  }

  // Dynamic indexing never turns graph data into a memory address. Select a
  // whole element, including inactive lanes, in one bounded comparison chain.
  Values indexed(const Expr &expr) {
    const auto &array = expr.inputs.at(0).type;
    auto values = expression(expr.inputs[0]);
    bool append = expr.op == Op::Append;
    bool write = expr.op != Op::At;
    V index = append ? values.front() : expression(expr.inputs[1]).front();
    auto first = values.begin() + array.offset(0);
    auto result = write ? expression(expr.inputs[append ? 1 : 2])
                        : Values(first, first + array.part(0).width());
    if (append) {
      guard(compare(Predicate::ult, index, integer(array.length())), "capacity", &expr);
      values.front() = arith::AddIOp::create(b, loc, index, integer(1));
    } else {
      auto limit = array.sequence() ? values.front() : integer(array.length());
      guard(compare(Predicate::ult, index, limit), "bounds", &expr);
    }
    if (write && array.kind() == Type::Kind::String)
      guard(validCodePoint(result.front()), "unicode", &expr);
    for (size_t i = write ? 0 : 1; i < array.length(); ++i) {
      auto match = compare(Predicate::eq, index, integer(i));
      for (size_t j = 0; j < result.size(); ++j) {
        auto &slot = values[array.offset(i) + j];
        auto &candidate = write ? slot : result[j];
        candidate =
            arith::SelectOp::create(b, loc, match, write ? result[j] : slot, candidate);
      }
    }
    return write ? values : result;
  }

  // A barrel shift over complete elements costs O(width * log(capacity))
  // selects. Only constant lane indices are used, even for an invalid shift.
  void shift(Values &values, const Type &type, V amount, bool right) {
    bool tree = type.recursive();
    size_t count = tree ? type.nodeCapacity() : type.length();
    size_t width = tree ? type.nodeWidth() : type.part(0).width();
    size_t first = tree ? 0 : 1;
    auto zero = integer(0);
    auto bit = integer(0, 1);
    for (size_t step = 1; step <= count; step *= 2) {
      auto masked = arith::AndIOp::create(b, loc, amount, integer(step));
      auto enabled = compare(Predicate::ne, masked, zero);
      auto stride = step * width;
      auto previous = values;
      for (size_t i = first; i < values.size(); ++i) {
        V displaced = previous[i].getType().isInteger(1) ? bit : zero;
        if (right ? i >= first + stride : i + stride < values.size())
          displaced = previous[right ? i - stride : i + stride];
        values[i] = arith::SelectOp::create(b, loc, enabled, displaced, previous[i]);
      }
    }
  }

  Values variant(const Expr &expr) {
    const auto &type = expr.type;
    const auto &fields = type.caseFields(expr.number);
    Values words;
    for (auto slot : type.slots())
      words.push_back(integer(0, slot == Type::Bool ? 1 : 64));
    words[0] = integer(expr.number);
    V size = integer(1);
    for (size_t i = 0; i < fields.size(); ++i) {
      auto value = expression(expr.inputs[i]);
      if (!fields[i].self()) {
        std::copy(value.begin(), value.end(), words.begin() + type.offset(fields[i].index));
        continue;
      }
      auto count = value[1];
      shift(value, type, size, true);
      // Subtrees have disjoint active rows and zero padding.
      for (size_t j = type.nodeWidth(); j < value.size(); ++j)
        words[j] = arith::OrIOp::create(b, loc, words[j], value[j]);
      size = arith::AddIOp::create(b, loc, size, count);
    }
    if (type.recursive()) {
      guard(compare(Predicate::ule, size, integer(type.nodeCapacity())), "capacity", &expr);
      words[1] = size;
    }
    return words;
  }

  Values caseField(const Expr &expr) {
    const auto &type = expr.inputs.front().type;
    auto words = expression(expr.inputs.front());
    size_t tag = expr.number / MaxSlots, index = expr.number % MaxSlots;
    auto &fields = type.caseFields(tag);
    guard(compare(Predicate::eq, words[0], integer(tag)), "variant", &expr);
    auto &field = fields.at(index);
    if (!field.self()) {
      auto begin = words.begin() + type.offset(field.index);
      return Values(begin, begin + expr.type.width());
    }
    // Skip the parent row, then the whole span of each earlier sibling.
    shift(words, type, integer(1), false);
    for (size_t i = 0; i < index; ++i)
      if (fields[i].self())
        shift(words, type, words[1], false);
    for (size_t row = 1; row < type.nodeCapacity(); ++row) {
      auto active = compare(Predicate::ult, integer(row), words[1]);
      for (size_t j = 0; j < type.nodeWidth(); ++j) {
        auto &slot = words[row * type.nodeWidth() + j];
        slot = arith::SelectOp::create(b, loc, active, slot,
                                       integer(0, slot.getType().isInteger(1) ? 1 : 64));
      }
    }
    return words;
  }

  Values concatOrSlice(const Expr &expr) {
    auto left = expression(expr.inputs[0]);
    auto right = expression(expr.inputs[1]);
    auto size = left.front();
    V split;
    if (expr.op == Op::Concat) {
      auto total = arith::AddIOp::create(b, loc, size, right.front());
      guard(compare(Predicate::ule, total, integer(expr.type.length())), "capacity", &expr);
      // On success the active prefix of the right operand fits, even if its
      // declared capacity is larger than the output's.
      resizeSequence(right, expr.type);
      shift(right, expr.type, size, /*right=*/true);
      split = size;
      left.front() = total;
    } else {
      V start = right.front();
      V count = expression(expr.inputs[2]).front();
      auto validStart = compare(Predicate::ule, start, size);
      auto remaining = arith::SubIOp::create(b, loc, size, start);
      auto validCount = compare(Predicate::ule, count, remaining);
      guard(arith::AndIOp::create(b, loc, validStart, validCount), "bounds", &expr);
      shift(left, expr.type, start, /*right=*/false);
      // Fill the slice's inactive tail with zeros in place of a suffix.
      right.clear();
      resizeSequence(right, expr.type);
      split = count;
      left.front() = count;
    }
    for (size_t i = 0; i < expr.type.length(); ++i) {
      auto prefix = compare(Predicate::ult, integer(i), split);
      for (size_t j = 0; j < expr.type.part(i).width(); ++j) {
        size_t lane = expr.type.offset(i) + j;
        left[lane] = arith::SelectOp::create(b, loc, prefix, left[lane], right[lane]);
      }
    }
    return left;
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

  V textAddress(const Expr &expr) {
    namespace L = mlir::LLVM;
    // Length-delimited LLVM attributes preserve interior zero bytes.
    if (expr.text->empty())
      return L::ZeroOp::create(b, loc, L::LLVMPointerType::get(b.getContext()));
    auto contents = b.getStringAttr(*expr.text);
    auto &global = strings[contents];
    if (!global) {
      mlir::OpBuilder::InsertionGuard restore(b);
      b.setInsertionPointToStart(module->getBody());
      auto type = L::LLVMArrayType::get(b.getI8Type(), expr.text->size());
      global =
          L::GlobalOp::create(b, loc, type, true, L::Linkage::Private,
                              "graphc_text_" + std::to_string(strings.size()), contents, 1);
    }

    return L::AddressOfOp::create(b, loc, global);
  }

  V emitText(const Expr &expr) {
    namespace L = mlir::LLVM;
    auto size = expr.text->size();
    auto count = integer(size);
    if (!size)
      return count;
    auto position = L::LoadOp::create(b, loc, b.getI64Type(), written);
    auto remaining = arith::SubIOp::create(b, loc, capacity, position);
    auto fits = arith::AndIOp::create(b, loc, compare(Predicate::ule, position, capacity),
                                      compare(Predicate::ule, count, remaining));
    auto branch = scf::IfOp::create(b, loc, fits, true);
    mlir::OpBuilder::InsertionGuard restore(b);
    b.setInsertionPointToStart(branch.thenBlock());
    auto start = textAddress(expr);
    auto offset = [&](V base, V index) {
      return L::GEPOp::create(b, loc, base.getType(), b.getI8Type(), base,
                              mlir::ValueRange{index});
    };
    auto output = offset(sink, position);
    // A counted copy avoids emitting a store per byte or linking an
    // external memcpy into the isolated worker. Both sides can be unaligned.
    auto copy = [&](V index, mlir::Type word) {
      auto value = L::LoadOp::create(b, loc, word, offset(start, index), 1);
      L::StoreOp::create(b, loc, value, offset(output, index), 1);
    };
    size_t end = size - size % 8;
    if (end) {
      auto loop = scf::ForOp::create(b, loc, integer(0), integer(end), integer(8));
      mlir::OpBuilder::InsertionGuard inner(b);
      b.setInsertionPointToStart(loop.getBody());
      copy(loop.getInductionVar(), b.getI64Type());
    }
    for (size_t i = end; i < size; ++i)
      copy(integer(i), b.getI8Type());
    auto next = arith::AddIOp::create(b, loc, position, count);
    L::StoreOp::create(b, loc, next, written);
    b.setInsertionPointToStart(branch.elseBlock());
    guard(fits, "output_limit", &expr);
    return count;
  }

  Values dispatch(unsigned command, const Values &args, const Type &type,
                  const Expr *origin) {
    namespace L = mlir::LLVM;
    if (!runtime || args.size() > GC_FRAME_WORDS)
      throw Error("encoding", "invalid collection operation frame", active->id.str());
    int32_t index = 0;
    for (V value : args)
      L::StoreOp::create(b, loc, toHost(value), slot(index++));
    Values frame{memory,
                 integer(command),
                 integer(detail::identityWord(active->id, 0)),
                 integer(detail::identityWord(active->id, 8)),
                 integer(siteOf(origin)),
                 scratch};
    func::CallOp::create(b, loc, runtime, frame);
    Values result;
    index = 0;
    for (auto lane : type.slots()) {
      auto word = L::LoadOp::create(b, loc, b.getI64Type(), slot(index++));
      result.push_back(fromHost(word, lane));
    }
    return result;
  }

  void drop(const Type &type, V owner, const Expr *origin) {
    dispatch(GC_DROP, {integer(type.storageFormat()), owner, integer(0), integer(-1)},
             Type::I64, origin);
  }

  void descriptor(Values &args, const Values &source) {
    args.append(source);
    if (source.size() == 1)
      args.append({integer(0), integer(-1)});
  }

  void placeLocalBytes(const Expr &binding, V owner) {
    namespace L = mlir::LLVM;
    const auto &allocation = binding.inputs[0];
    if (!promoteByteBuffers || !cleanup.locals.contains(&binding) ||
        allocation.op != Op::Allocate || allocation.type.kind() != Type::Kind::Bytes ||
        allocation.inputs[0].op != Op::Integer)
      return;
    auto size = allocation.inputs[0].number;
    if (size <= 0 || size > MaxLocalByteCapacity || size + 8 > localByteStorage)
      return;
    auto pushesLeft = size;
    if (!localByteUses(binding.inputs[1], 1, std::nullopt, false, pushesLeft,
                       localByteVisits) ||
        pushesLeft == size)
      return;

    // Keep the arena reservation and ticket (and thus the same accounting,
    // failure and cleanup). The arena payload and length stay unused.
    localByteStorage -= size + 8;
    LocalBytes bytes;
    {
      mlir::OpBuilder::InsertionGuard restore(b);
      b.setInsertionPointToStart(&impl.getBody().front());
      auto pointer = L::LLVMPointerType::get(b.getContext());
      bytes = {L::AllocaOp::create(b, loc, pointer, b.getI8Type(), integer(size), 1),
               L::AllocaOp::create(b, loc, pointer, b.getI64Type(), integer(1), 8), size};
    }
    // A site can run more than once in an enclosing loop.
    L::StoreOp::create(b, loc, integer(0), bytes.count, 8);
    localBytes.try_emplace(owner, bytes);
  }

  Values accessLocalBytes(const Expr &expr, LocalBytes bytes) {
    namespace L = mlir::LLVM;
    if (expr.op == Op::Capacity)
      return {integer(bytes.capacity)};
    if (expr.op == Op::Clear) {
      auto zero = integer(0);
      L::StoreOp::create(b, loc, zero, bytes.count, 8);
      return {zero};
    }
    // Evaluate the operands before checking bounds or byte values, as in
    // graphc_memory. An index or value expression can itself read the buffer.
    V index, value;
    if (expr.op == Op::At || expr.op == Op::Put)
      index = expression(expr.inputs[1]).front();
    if (expr.op == Op::Push || expr.op == Op::Put)
      value = expression(expr.inputs.back()).front();
    V count = L::LoadOp::create(b, loc, b.getI64Type(), bytes.count, 8);
    if (expr.op == Op::Length)
      return {count};
    if (expr.op == Op::Push)
      index = count; // The lexical use bound proves count < capacity here.
    else
      guard(compare(Predicate::ult, index, count), "bounds", &expr);
    auto address = L::GEPOp::create(b, loc, bytes.data.getType(), b.getI8Type(), bytes.data,
                                    llvm::ArrayRef<L::GEPArg>{index});
    if (expr.op == Op::At)
      return {extend(L::LoadOp::create(b, loc, b.getI8Type(), address, 1), false)};
    guard(compare(Predicate::ule, value, integer(255)), "byte_range", &expr);
    if (expr.op == Op::Push)
      guard(compare(Predicate::ult, index, integer(bytes.capacity)), "allocation", &expr);
    L::StoreOp::create(b, loc, narrow(value, 8), address, 1);
    if (expr.op == Op::Push) {
      count = arith::AddIOp::create(b, loc, count, integer(1));
      L::StoreOp::create(b, loc, count, bytes.count, 8);
    }
    return {count};
  }

  Values iterate(const Expr &expr) {
    auto source = expression(expr.inputs[0]);
    const auto &type = expr.inputs[0].type;
    const bool each = expr.op == Op::Each;
    Values args;
    V count = source.front();
    if (each && type.collection()) {
      args.push_back(integer(type.storageFormat()));
      descriptor(args, source);
      count = dispatch(GC_LENGTH, args, Type::I64, &expr).front();
    } else if (each)
      count = source[1];
    auto zero = integer(0);
    auto ok = compare(Predicate::ule, count, integer(each ? MaxIterations : expr.number));
    guard(ok, "bounds", &expr);
    auto upper = arith::SelectOp::create(b, loc, ok, count, zero);
    auto initial = expression(expr.inputs[1]);
    auto loop = scf::ForOp::create(b, loc, zero, upper, integer(1), initial);
    mlir::OpBuilder::InsertionGuard restore(b);
    b.setInsertionPointToStart(loop.getBody());
    auto index = loop.getInductionVar();
    locals.push_back({index});
    if (each) {
      if (type.collection()) {
        args.push_back(index);
        locals.push_back(dispatch(GC_AT, args, type.element().readType(), &expr));
      } else
        locals.push_back({arith::AddIOp::create(b, loc, source[0], index)});
    }
    auto iters = loop.getRegionIterArgs();
    locals.emplace_back(iters.begin(), iters.end());
    auto step = expression(expr.inputs[2]);
    if (cleanup.locals.contains(&expr))
      drop(expr.type, locals.back().front(), &expr);
    locals.resize(locals.size() - (each ? 3 : 2));
    scf::YieldOp::create(b, loc, step);
    return Values(loop.getResults());
  }

  Values allocate(const Expr &expr, bool recover) {
    if (expr.op == Op::TextLiteral || expr.op == Op::BytesLiteral) {
      namespace L = mlir::LLVM;
      if (!staticBuffer) {
        mlir::OpBuilder::InsertionGuard restore(b);
        b.setInsertionPointToStart(module->getBody());
        auto ptr = L::LLVMPointerType::get(b.getContext());
        auto i64 = b.getI64Type();
        staticBuffer = func::FuncOp::create(
            b, loc, "graphc_own_buffer",
            b.getFunctionType({ptr, i64, ptr, i64, ptr}, {b.getI32Type()}));
        staticBuffer.setPrivate();
      }
      Values args{memory, integer(gc_kind(expr.type.storageFormat())), textAddress(expr),
                  integer(expr.text->size()), scratch};
      L::StoreOp::create(b, loc, integer(0), slot(0));
      auto code = func::CallOp::create(b, loc, staticBuffer, args).getResult(0);
      // Canonical source strings are always valid UTF-8. Only allocation
      // failure is recoverable. A failed transfer cannot yield an owner.
      auto ok = compare(Predicate::eq, code, integer(0, 32));
      if (recover)
        ok = arith::OrIOp::create(
            b, loc, ok, compare(Predicate::eq, code, integer(guardCode("allocation"), 32)));
      guard(ok, "allocation", &expr);
      return {L::LoadOp::create(b, loc, b.getI64Type(), slot(0))};
    }
    if (expr.op == Op::Utf8) {
      Values input{integer(expr.inputs[0].type.storageFormat())};
      descriptor(input, expression(expr.inputs[0]));
      return dispatch(recover ? GC_TRY_UTF8 : GC_UTF8, input, expr.type, &expr);
    }
    Values args{integer(expr.type.storageFormat())};
    bool record = expr.op == Op::Record;
    if (record)
      args.push_back(integer(expr.type.ownerMask()));
    for (const auto &operand : expr.inputs)
      args.append(expression(operand));
    unsigned cmd = record ? (recover ? GC_TRY_RECORD : GC_RECORD_INIT)
                          : (recover ? GC_TRY_ALLOC : GC_ALLOC);
    return dispatch(cmd, args, expr.type, &expr);
  }

  Values tryAllocate(const Expr &expr) {
    const auto &allocation = expr.inputs[0];
    auto owner = allocate(allocation, true);
    auto success = compare(Predicate::ne, owner.front(), integer(0));
    auto branch = scf::IfOp::create(b, loc, types(expr.type), success, true);
    mlir::OpBuilder::InsertionGuard restore(b);
    b.setInsertionPointToStart(branch.thenBlock());
    locals.push_back(owner);
    auto body = expression(expr.inputs[1]);
    locals.pop_back();
    if (cleanup.locals.contains(&expr))
      drop(allocation.type, owner.front(), &expr);
    scf::YieldOp::create(b, loc, body);
    b.setInsertionPointToStart(branch.elseBlock());
    scf::YieldOp::create(b, loc, expression(expr.inputs[2]));
    return Values(branch.getResults());
  }

  static unsigned command(Op op) {
    switch (op) {
    case Op::Field:
      return GC_FIELD;
    case Op::PutField:
      return GC_PUT_FIELD;
    case Op::Drop:
      return GC_DROP;
    case Op::Borrow:
      return GC_BORROW;
    case Op::Slice:
      return GC_SLICE;
    case Op::Length:
      return GC_LENGTH;
    case Op::Capacity:
      return GC_CAPACITY;
    case Op::At:
      return GC_AT;
    case Op::Put:
      return GC_PUT;
    case Op::Push:
      return GC_PUSH;
    case Op::TryPush:
      return GC_TRY_PUSH;
    case Op::Extend:
      return GC_EXTEND;
    case Op::TryExtend:
      return GC_TRY_EXTEND;
    case Op::Reserve:
      return GC_RESERVE;
    case Op::TryReserve:
      return GC_TRY_RESERVE;
    case Op::Insert:
      return GC_INSERT;
    case Op::TryInsert:
      return GC_TRY_INSERT;
    case Op::Remove:
      return GC_REMOVE;
    case Op::Get:
      return GC_GET;
    case Op::GetOr:
      return GC_GET_OR;
    case Op::Contains:
      return GC_CONTAINS;
    case Op::Clear:
      return GC_CLEAR;
    case Op::Sort:
    case Op::SortBy:
      return GC_SORT;
    case Op::EmitBytes:
      return GC_EMIT;
    case Op::Base64Encode:
      return GC_BASE64_ENCODE;
    case Op::Base64Decode:
      return GC_BASE64_DECODE;
    case Op::Base64DecodeInto:
      return GC_BASE64_DECODE_INTO;
    default:
      throw Error("encoding", "invalid collection command");
    }
  }

  Values collection(const Expr &expr) {
    auto operand = [&](size_t i) { return expression(expr.inputs.at(i)); };
    switch (expr.op) {
    case Op::MemoryLimit:
      return dispatch(GC_LIMIT, {}, expr.type, &expr);
    case Op::MemoryUsed:
      return dispatch(GC_USED, {}, expr.type, &expr);
    case Op::MemoryPeak:
      return dispatch(GC_PEAK, {}, expr.type, &expr);
    case Op::InputView:
      return {integer(-1), integer(0), length};
    case Op::Move:
      return operand(0);
    case Op::Mut: {
      locals.push_back({operand(0).front()});
      auto body = operand(1);
      locals.pop_back();
      return body;
    }
    case Op::Each:
      return iterate(expr);
    case Op::TextLiteral:
    case Op::BytesLiteral:
    case Op::Allocate:
    case Op::Utf8:
    case Op::Record:
      return allocate(expr, false);
    case Op::TryAllocate:
      return tryAllocate(expr);
    case Op::Range: {
      auto start = operand(0).front();
      auto end = operand(1).front();
      auto positive = compare(Predicate::sge, start, integer(0));
      auto ordered = compare(Predicate::sge, end, start);
      guard(arith::AndIOp::create(b, loc, positive, ordered), "bounds", &expr);
      return {start, arith::SubIOp::create(b, loc, end, start)};
    }
    default:
      break;
    }
    const auto &type = expr.inputs.at(0).type;
    auto source = operand(0);
    if (localByteOperation(expr.op))
      if (auto found = localBytes.find(source.front()); found != localBytes.end())
        return accessLocalBytes(expr, found->second);
    if (type.kind() == Type::Kind::Range) {
      if (expr.op == Op::Length)
        return {source[1]};
      auto start = operand(1).front();
      auto absolute = arith::AddIOp::create(b, loc, source[0], start);
      if (expr.op == Op::At) {
        guard(compare(Predicate::ult, start, source[1]), "bounds", &expr);
        return {absolute};
      }
      auto count = operand(2).front();
      auto rest = arith::SubIOp::create(b, loc, source[1], start);
      auto valid = compare(Predicate::ule, start, source[1]);
      auto fits = compare(Predicate::ule, count, rest);
      guard(arith::AndIOp::create(b, loc, valid, fits), "bounds", &expr);
      return {absolute, count};
    }
    // Complete all operand evaluations before reusing the shared scratch.
    Values args{integer(type.storageFormat())};
    descriptor(args, source);
    if (expr.op == Op::Base64Encode)
      args.push_back(integer(gc_kind(expr.type.storageFormat())));
    else if (expr.op == Op::Base64DecodeInto) {
      args.push_back(integer(expr.inputs[1].type.storageFormat()));
      descriptor(args, operand(1));
    } else if (expr.op == Op::Extend || expr.op == Op::TryExtend)
      descriptor(args, operand(1));
    else if (expr.op == Op::Field || expr.op == Op::PutField) {
      const auto &layout = type.storage();
      const auto &part = layout.part(expr.number);
      args.push_back(integer(layout.offset(expr.number)));
      args.push_back(integer(part.owner() ? 0 : part.width()));
      if (expr.op == Op::PutField)
        args.append(operand(1));
    } else if ((expr.op == Op::Get || expr.op == Op::Contains || expr.op == Op::Remove ||
                expr.op == Op::GetOr) &&
               type.storage().part(0).owner()) {
      descriptor(args, operand(1));
      if (expr.op == Op::GetOr)
        args.append(operand(2));
    } else if (expr.op == Op::Sort || expr.op == Op::SortBy) {
      const auto &item = type.storage().part(0);
      bool field = expr.op == Op::SortBy;
      const auto &key = field ? item.part(expr.number) : item;
      unsigned order = key.kind() == Type::Kind::Text ? GC_LEXICAL
                       : key == Type::F32             ? GC_FLOAT32
                       : key == Type::F64             ? GC_FLOAT64
                       : key.isSigned()               ? GC_SIGNED
                                                      : GC_UNSIGNED;
      args.push_back(integer(field ? item.offset(expr.number) : 0));
      args.push_back(integer(order | (item.boxed() ? GC_BOXED : 0)));
    } else {
      for (size_t i = 1; i < expr.inputs.size(); ++i)
        args.append(operand(i));
    }
    return dispatch(command(expr.op), args, expr.type, &expr);
  }

  // Only speculate loads of already-bound scalar values. On insufficient
  // capacity or any invalid byte, replay the original writes in order so
  // the partial output, first failing guard and its site remain identical.
  Values emitBlock(const Expr &expr) {
    namespace L = mlir::LLVM;
    Values bytes;
    auto pos = L::LoadOp::create(b, loc, b.getI64Type(), written);
    auto count = integer(expr.inputs.size());
    auto left = arith::SubIOp::create(b, loc, capacity, pos);
    V ok = arith::AndIOp::create(b, loc, compare(Predicate::ule, pos, capacity),
                                 compare(Predicate::ule, count, left));
    for (auto &item : expr.inputs) {
      auto value = expression(item.inputs.front()).front();
      bytes.push_back(value);
      ok = arith::AndIOp::create(b, loc, ok, compare(Predicate::ule, value, integer(255)));
    }
    auto branch = scf::IfOp::create(b, loc, ok, true);
    mlir::OpBuilder::InsertionGuard restore(b);
    b.setInsertionPointToStart(branch.thenBlock());
    for (size_t i = 0; i < bytes.size(); ++i) {
      auto index = arith::AddIOp::create(b, loc, pos, integer(i));
      auto ptr = L::GEPOp::create(b, loc, sink.getType(), b.getI8Type(), sink,
                                  mlir::ValueRange{index});
      auto byte = arith::TruncIOp::create(b, loc, b.getI8Type(), bytes[i]);
      L::StoreOp::create(b, loc, byte, ptr, 1);
    }
    L::StoreOp::create(b, loc, arith::AddIOp::create(b, loc, pos, count), written);
    b.setInsertionPointToStart(branch.elseBlock());
    for (size_t i = 0; i < bytes.size(); ++i)
      emit(bytes[i], expr.inputs[i]);
    return bytes;
  }

  Values expression(const Expr &expr) {
    if (optimize && expr.op == Op::Array && expr.inputs.size() >= 2 &&
        expr.inputs.size() <= 16 && std::ranges::all_of(expr.inputs, [](const Expr &e) {
          if (e.op != Op::Emit)
            return false;
          auto op = e.inputs.front().op;
          return op == Op::Integer || op == Op::Argument || op == Op::Local;
        }))
      return emitBlock(expr);
    if (expr.memoryOperation())
      return collection(expr);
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
    case Op::EmitText:
      return {emitText(expr)};
    case Op::Cast:
      return {castNumber(expr, scalar(0))};
    case Op::Argument: {
      size_t start = 0;
      for (int64_t i = 0; i < expr.number; ++i)
        start += active->sig.parameters[i].width();
      auto range = formals.slice(start, expr.type.width());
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
    case Op::String:
    case Op::Vector:
      return sequence(expr);
    case Op::Append:
    case Op::At:
    case Op::Put:
      return indexed(expr);
    case Op::Concat:
    case Op::Slice:
      return concatOrSlice(expr);
    case Op::Length:
      if (expr.inputs[0].type.sequence())
        return {scalar(0)};
      (void)operand(0);
      return {integer(expr.number)};
    case Op::Capacity:
      (void)operand(0);
      return {integer(expr.inputs[0].type.length())};
    case Op::Variant:
      return variant(expr);
    case Op::NodeCount:
      return {operand(0)[1]};
    case Op::CaseIndex:
      return {scalar(0)};
    case Op::IsCase:
      return {compare(Predicate::eq, scalar(0), integer(expr.number))};
    case Op::CaseField:
      return caseField(expr);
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
      if (expr.inputs[0].op == Op::Allocate)
        placeLocalBytes(expr, locals.back().front());
      auto body = operand(1);
      if (cleanup.locals.contains(&expr)) {
        localBytes.erase(locals.back().front());
        drop(expr.inputs[0].type, locals.back().front(), &expr);
      }
      locals.pop_back();
      return body;
    }
    case Op::Fold:
      return iterate(expr);
    case Op::External:
      return external(expr);
    case Op::Call: {
      Values args{arith::SubIOp::create(b, loc, depth, integer(1))};
      if (auto wrapper = wrappers.find(expr.target); wrapper != wrappers.end()) {
        Values actuals;
        for (const auto &arg : expr.inputs)
          actuals.append(expression(arg));
        return body(wrapper->second, args.front(), actuals);
      }
      auto effects = active->callees.at(expr.target).effects;
      if (effects.input)
        args.append({data, length});
      if (effects.output)
        args.append({sink, capacity, written});
      if (effects.memory)
        args.push_back(memory);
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

  // Every numeric lane travels between expressions as one canonical i64.
  // Arithmetic itself must run at the declared precision, including shifts.
  V narrow(V raw, unsigned bits) {
    if (bits == 64)
      return raw;
    return arith::TruncIOp::create(b, loc, b.getIntegerType(bits), raw);
  }
  V extend(V value, bool sign) {
    if (value.getType().isInteger(64))
      return value;
    if (sign)
      return arith::ExtSIOp::create(b, loc, b.getI64Type(), value);
    return arith::ExtUIOp::create(b, loc, b.getI64Type(), value);
  }
  mlir::Type fpType(unsigned bits) {
    if (bits == 32)
      return b.getF32Type();
    return b.getF64Type();
  }
  V floating(mlir::Type type, double value) {
    return arith::ConstantOp::create(b, loc, b.getFloatAttr(type, value));
  }
  V unpackFloat(V raw, unsigned bits) {
    return arith::BitcastOp::create(b, loc, fpType(bits), narrow(raw, bits));
  }
  V packFloat(const Expr &expr, V value) {
    auto bits = expr.type.bits();
    V word = arith::BitcastOp::create(b, loc, b.getIntegerType(bits), value);
    word = extend(word, false);
    // Both signs of infinity and every NaN sort at or above +infinity
    // after clearing the sign bit. Canonicalize both zeros for structural eq.
    auto mask = integer(bits == 32 ? 0x7fffffff : INT64_MAX);
    auto infinity = integer(bits == 32 ? 0x7f800000 : INT64_C(0x7ff0000000000000));
    auto magnitude = arith::AndIOp::create(b, loc, word, mask);
    guard(compare(Predicate::ult, magnitude, infinity), "numeric", &expr);
    auto zero = integer(0);
    return arith::SelectOp::create(b, loc, compare(Predicate::eq, magnitude, zero), zero,
                                   word);
  }

  V floatToInteger(const Expr &expr, V value) {
    const auto &target = expr.type;
    auto type = value.getType();
    auto bits = target.bits();
    bool sign = target.isSigned();
    double upper = std::ldexp(1.0, bits - (sign ? 1 : 0));
    // Check the *truncated* result without first executing a potentially
    // poisonous conversion. Signed values in (min - 1, min] are valid. If
    // min - 1 isn't representable, no source value lies in (min - 1, min).
    bool inclusiveMin = sign && bits > (type.isF32() ? 24u : 53u);
    double lower = !sign ? -1.0 : inclusiveMin ? -upper : -upper - 1.0;
    auto low = arith::CmpFOp::create(b, loc, inclusiveMin ? FPredicate::OGE : FPredicate::OGT,
                                     value, floating(type, lower));
    auto high = arith::CmpFOp::create(b, loc, FPredicate::OLT, value, floating(type, upper));
    auto valid = arith::AndIOp::create(b, loc, low, high);
    guard(valid, "numeric", &expr);
    value = arith::SelectOp::create(b, loc, valid, value, floating(type, 0));
    auto result = b.getIntegerType(bits);
    if (sign)
      return extend(arith::FPToSIOp::create(b, loc, result, value), true);
    return extend(arith::FPToUIOp::create(b, loc, result, value), false);
  }

  V castNumber(const Expr &expr, V value) {
    const auto &source = expr.inputs[0].type;
    const auto &target = expr.type;
    if (source == target)
      return value;
    if (source.kind() == Type::Kind::Float)
      value = unpackFloat(value, source.bits());
    if (target.kind() == Type::Kind::Integer) {
      if (source.kind() == Type::Kind::Float)
        return floatToInteger(expr, value);
      return extend(narrow(value, target.bits()), target.isSigned());
    }
    auto result = fpType(target.bits());
    if (source.kind() == Type::Kind::Float) {
      if (source.bits() < target.bits())
        value = arith::ExtFOp::create(b, loc, result, value);
      else
        value = arith::TruncFOp::create(b, loc, result, value);
    } else if (source.isSigned()) {
      value = arith::SIToFPOp::create(b, loc, result, value);
    } else {
      value = arith::UIToFPOp::create(b, loc, result, value);
    }
    return packFloat(expr, value);
  }

  V floatingBinary(const Expr &expr, V lhs, V rhs) {
    switch (expr.op) {
    case Op::Add:
      return packFloat(expr, arith::AddFOp::create(b, loc, lhs, rhs));
    case Op::Sub:
      return packFloat(expr, arith::SubFOp::create(b, loc, lhs, rhs));
    case Op::Mul:
      return packFloat(expr, arith::MulFOp::create(b, loc, lhs, rhs));
    case Op::Div: {
      auto type = rhs.getType();
      auto nonzero = arith::CmpFOp::create(b, loc, FPredicate::ONE, rhs, floating(type, 0));
      guard(nonzero, "division", &expr);
      rhs = arith::SelectOp::create(b, loc, nonzero, rhs, floating(type, 1));
      return packFloat(expr, arith::DivFOp::create(b, loc, lhs, rhs));
    }
    case Op::Lt:
      return arith::CmpFOp::create(b, loc, FPredicate::OLT, lhs, rhs);
    case Op::Le:
      return arith::CmpFOp::create(b, loc, FPredicate::OLE, lhs, rhs);
    case Op::Gt:
      return arith::CmpFOp::create(b, loc, FPredicate::OGT, lhs, rhs);
    case Op::Ge:
      return arith::CmpFOp::create(b, loc, FPredicate::OGE, lhs, rhs);
    default:
      throw Error("operation", "invalid floating operation", active->id.str());
    }
  }

  V binary(const Expr &expr, V lhs, V rhs) {
    if (expr.op == Op::And)
      return arith::AndIOp::create(b, loc, lhs, rhs);
    if (expr.op == Op::Or)
      return arith::OrIOp::create(b, loc, lhs, rhs);
    const auto &type = expr.inputs[0].type;
    auto bits = type.bits();
    if (type.kind() == Type::Kind::Float) {
      lhs = unpackFloat(lhs, bits);
      rhs = unpackFloat(rhs, bits);
      return floatingBinary(expr, lhs, rhs);
    }
    lhs = narrow(lhs, bits);
    rhs = narrow(rhs, bits);
    auto result = integerBinary(expr, lhs, rhs, bits, type.isSigned());
    return expr.type == Type::Bool ? result : extend(result, type.isSigned());
  }

  V integerBinary(const Expr &expr, V lhs, V rhs, unsigned bits, bool sign) {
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
      auto amount = arith::AndIOp::create(b, loc, rhs, integer(bits - 1, bits));
      if (expr.op == Op::Shl)
        return arith::ShLIOp::create(b, loc, lhs, amount);
      if (expr.op == Op::LShr)
        return arith::ShRUIOp::create(b, loc, lhs, amount);
      return arith::ShRSIOp::create(b, loc, lhs, amount);
    }
    case Op::Div:
    case Op::Rem: {
      V safe = compare(Predicate::ne, rhs, integer(0, bits));
      if (sign) {
        int64_t minimum =
            bits == 64 ? std::numeric_limits<int64_t>::min() : -(int64_t{1} << (bits - 1));
        auto notMin = compare(Predicate::ne, lhs, integer(minimum, bits));
        auto notMinusOne = compare(Predicate::ne, rhs, integer(-1, bits));
        auto noOverflow = arith::OrIOp::create(b, loc, notMin, notMinusOne);
        safe = arith::AndIOp::create(b, loc, safe, noOverflow);
      }
      guard(safe, "division", &expr);
      // Even if the failure handler returned, LLVM must never see a poisoned divisor.
      rhs = arith::SelectOp::create(b, loc, safe, rhs, integer(1, bits));
      if (!sign) {
        if (expr.op == Op::Div)
          return arith::DivUIOp::create(b, loc, lhs, rhs);
        return arith::RemUIOp::create(b, loc, lhs, rhs);
      }
      if (expr.op == Op::Div)
        return arith::DivSIOp::create(b, loc, lhs, rhs);
      return arith::RemSIOp::create(b, loc, lhs, rhs);
    }
    case Op::Lt:
      return compare(sign ? Predicate::slt : Predicate::ult, lhs, rhs);
    case Op::Le:
      return compare(sign ? Predicate::sle : Predicate::ule, lhs, rhs);
    case Op::Gt:
      return compare(sign ? Predicate::sgt : Predicate::ugt, lhs, rhs);
    case Op::Ge:
      return compare(sign ? Predicate::sge : Predicate::uge, lhs, rhs);
    default:
      throw Error("operation", "invalid executable operation", active->id.str());
    }
  }
};
} // namespace

std::string detail::checkedModule(Context &ctx, NodeID id) {
  auto function = Function::deserialize(ctx.query("type_check", id));
  if (function.sig.capabilities.empty())
    return materialize(function);
  std::map<NodeID, Function> wrappers;
  std::set<NodeID> visiting, visited;
  size_t remaining = 16 * 1024 * 1024;
  auto visit = [&](auto &self, const Function &fn) -> void {
    if (!visiting.insert(fn.id).second)
      throw Error("inline_cycle", "recursive inline wrappers", fn.id.str());
    if (visiting.size() > 9)
      throw Error("limit", "inline wrapper depth exceeds eight", fn.id.str());
    for (auto &[callee, sig] : fn.callees) {
      if (sig.capabilities.empty() || visited.contains(callee) ||
          !ctx.facet(callee, DependencyKind::Resource).find("inline"))
        continue;
      if (visiting.contains(callee))
        throw Error("inline_cycle", "recursive inline wrappers", callee.str());
      auto bytes = ctx.query("type_check", callee);
      if (wrappers.size() == 128 || bytes.size() > remaining)
        throw Error("limit", "inline wrapper closure exceeds limit", fn.id.str());
      remaining -= bytes.size();
      auto &wrapper = wrappers.emplace(callee, Function::deserialize(bytes)).first->second;
      if (sig != wrapper.sig || callee != wrapper.id)
        throw Error("inline", "wrapper signature differs from call", callee.str());
      self(self, wrapper);
      visited.insert(callee);
    }
    visiting.erase(fn.id);
  };
  visit(visit, function);
  Session session;
  Materializer materializer(session.context, function, wrappers);
  return session.checkedText(materializer.build(), function.id);
}

// Keep the expansion small even for hostile DAGs. Only consider up to four
// call sites per level, two levels deep. Do not mix in native wrappers.
std::string detail::runtimeModule(Context &ctx, NodeID id, bool localByteBuffers) {
  auto root = Function::deserialize(ctx.query("type_check", id));
  auto eligible = [](const Function &fn) {
    return !fn.taskGroup && !fn.sig.effects.memory && fn.sig.capabilities.empty();
  };
  if (root.taskGroup || !root.sig.capabilities.empty() ||
      (root.sig.effects.memory && !localByteBuffers))
    return checkedModule(ctx, id);
  std::map<NodeID, Function> imports;
  auto visit = [&](auto &self, const Function &fn, unsigned depth) -> void {
    unsigned calls = 0;
    detail::eachExpression(fn.body, [&](const Expr &e) { calls += e.op == Op::Call; });
    if (calls > 4)
      return;
    for (auto &[key, sig] : fn.callees) {
      if (key == id || imports.contains(key) || sig.effects.memory ||
          !sig.capabilities.empty())
        continue;
      auto bytes = ctx.query("type_check", key);
      if (bytes.size() > 32768)
        continue;
      auto child = Function::deserialize(bytes);
      if (!eligible(child) || child.id != key || child.sig != sig ||
          (depth == 2 && !child.callees.empty()))
        continue;
      size_t slots = 0, sites = 0;
      bool loop = false;
      detail::eachExpression(child.body, [&](const Expr &e) {
        slots += e.type.width();
        sites += e.op == Op::Call;
        loop |= e.op == Op::Fold || e.op == Op::Each;
      });
      if (slots > 768 || sites > 4 || loop)
        continue;
      // Only import direct non-leaves when their children are leaves.
      // Reject cycles and cross-edges between direct candidates.
      if (std::ranges::any_of(child.callees, [&](const auto &edge) {
            return edge.first == id || root.callees.contains(edge.first);
          }))
        continue;
      auto &saved = imports.emplace(key, std::move(child)).first->second;
      if (depth == 1)
        self(self, saved, 2);
    }
  };
  if (eligible(root))
    visit(visit, root, 1);
  Session session;
  Materializer materializer(session.context, root, imports, eligible(root), localByteBuffers);
  return session.checkedText(materializer.build(), id);
}

std::string materialize(const Function &function) {
  detail::Session session;
  const std::map<NodeID, Function> empty;
  Materializer materializer(session.context, function, empty);
  return session.checkedText(materializer.build(), function.id);
}
} // namespace graphc
