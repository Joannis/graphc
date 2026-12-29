#include "FrameSIMD.h"
#include <llvm/ADT/ScopeExit.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/Transforms/InstCombine/InstCombine.h>
#include <llvm/Transforms/Scalar/SimplifyCFG.h>
#include <llvm/Transforms/Utils/Cloning.h>

namespace graphc::detail {
namespace {
using namespace llvm;

// The frame ABI is an array of 64-bit slots. A load at a variable offset,
// through a different base or with stronger memory semantics cannot be packed.
bool slot(Value *ptr, Value *base, const DataLayout &layout, int64_t &offset) {
  return GetPointerBaseWithConstantOffset(ptr, offset, layout) == base && offset >= 0 &&
         offset < (1 << 24) && offset % 8 == 0;
}

struct Recipe {
  enum Kind { Input, Literal, Binary } kind;
  Value *value;
  unsigned left = 0, right = 0;
  Value *lanes[8] = {};
  int shuffle[8] = {};
  unsigned first = 0;
  bool broadcast = false, permute = false;
};

struct Planner {
  Function &frame;
  const DataLayout &layout;
  SmallVector<Recipe, 32> nodes;

  // Build a bounded expression tree from the first lane. No IR changes on
  // a mismatch. Avoid exponential work on shared expression DAGs.
  int plan(Value *value, unsigned depth = 0) {
    if (!value->getType()->isIntegerTy(64) || depth > 24 || nodes.size() >= 64)
      return -1;
    if (isa<LoadInst>(value))
      nodes.push_back({Recipe::Input, value});
    else if (isa<ConstantInt>(value))
      nodes.push_back({Recipe::Literal, value});
    else {
      auto *op = dyn_cast<BinaryOperator>(value);
      if (!op || op->hasPoisonGeneratingFlags())
        return -1;
      switch (op->getOpcode()) {
      case Instruction::Add:
      case Instruction::Sub:
      case Instruction::And:
      case Instruction::Or:
      case Instruction::Xor:
        break;
      case Instruction::Shl:
      case Instruction::LShr:
      case Instruction::AShr: {
        auto *amount = dyn_cast<ConstantInt>(op->getOperand(1));
        if (!amount || amount->getZExtValue() >= 64)
          return -1;
        break;
      }
      default:
        return -1;
      }
      int a = plan(op->getOperand(0), depth + 1);
      if (a < 0)
        return -1;
      int b = plan(op->getOperand(1), depth + 1);
      if (b < 0)
        return -1;
      nodes.push_back({Recipe::Binary, value, unsigned(a), unsigned(b)});
    }
    return int(nodes.size()) - 1;
  }

  // Every output lane must have the same operation tree. Keep the actual
  // literal and input for each leaf so shuffles never change operand order.
  bool match(unsigned index, Value *actual, unsigned lane) {
    auto &r = nodes[index];
    r.lanes[lane] = actual;
    if (r.kind == Recipe::Literal)
      return isa<ConstantInt>(actual);
    if (r.kind == Recipe::Input)
      return isa<LoadInst>(actual);
    auto *op = dyn_cast<BinaryOperator>(actual);
    if (!op || op->hasPoisonGeneratingFlags() ||
        op->getOpcode() != cast<BinaryOperator>(r.value)->getOpcode())
      return false;
    if (op->isShift() && op->getOperand(1) != cast<BinaryOperator>(r.value)->getOperand(1))
      return false;
    return match(r.left, op->getOperand(0), lane) && match(r.right, op->getOperand(1), lane);
  }

  // Accept a single broadcast or a permutation of an exact contiguous
  // interval. Never widen across an unobserved (possibly invalid) slot.
  bool verifyInputs(unsigned count) {
    for (auto &r : nodes) {
      if (r.kind != Recipe::Input)
        continue;
      int64_t offsets[8];
      r.first = 0;
      r.broadcast = true;
      r.permute = false;
      for (unsigned j = 0; j < count; ++j) {
        auto *load = cast<LoadInst>(r.lanes[j]);
        if (!slot(load->getPointerOperand(), frame.getArg(0), layout, offsets[j]))
          return false;
        if (offsets[j] < offsets[r.first])
          r.first = j;
        r.broadcast &= offsets[j] == offsets[0];
      }
      if (r.broadcast)
        continue;
      unsigned used = 0;
      for (unsigned j = 0; j < count; ++j) {
        unsigned lane = (offsets[j] - offsets[r.first]) / 8;
        if (lane >= count || (used & (1u << lane)))
          return false;
        used |= 1u << lane;
        r.shuffle[j] = lane;
        r.permute |= lane != j;
      }
    }
    return true;
  }

  Value *emit(IRBuilder<> &builder, unsigned count) const {
    SmallVector<Value *, 32> values;
    for (const Recipe &r : nodes) {
      switch (r.kind) {
      case Recipe::Input: {
        if (r.broadcast) {
          values.push_back(builder.CreateVectorSplat(count, r.value));
          break;
        }
        auto *load = cast<LoadInst>(r.lanes[r.first]);
        Value *v = builder.CreateAlignedLoad(FixedVectorType::get(load->getType(), count),
                                             load->getPointerOperand(), load->getAlign());
        if (r.permute)
          v = builder.CreateShuffleVector(v, ArrayRef<int>(r.shuffle, count));
        values.push_back(v);
        break;
      }
      case Recipe::Literal: {
        SmallVector<Constant *, 8> elements;
        for (unsigned i = 0; i < count; ++i)
          elements.push_back(cast<Constant>(r.lanes[i]));
        values.push_back(ConstantVector::get(elements));
        break;
      }
      case Recipe::Binary:
        values.push_back(builder.CreateBinOp(cast<BinaryOperator>(r.value)->getOpcode(),
                                             values[r.left], values[r.right]));
        break;
      }
    }
    return values.back();
  }
};
} // namespace

void FrameSIMD::run(llvm::Function &original, llvm::Function &scalar,
                    llvm::FunctionAnalysisManager &analyses) {
  auto *result = dyn_cast<StructType>(scalar.getReturnType());
  if (!result || result->getNumElements() < 2 || result->getNumElements() > 256 ||
      original.arg_size() != 2 || original.size() != 1 ||
      scalar.getInstructionCount() > 4096 || !original.getArg(0)->getType()->isPointerTy() ||
      !original.getArg(1)->getType()->isPointerTy())
    return;
  outputs = result->getNumElements();
  // Speculative inlining is local to the candidate. A miss must leave the
  // original wrapper available to the ordinary LLVM cost model.
  ValueToValueMapTy mapping;
  auto &frame = *CloneFunction(&original, mapping);
  auto discard = make_scope_exit([&] {
    if (!groups) {
      frame.eraseFromParent();
      return;
    }
    frame.takeName(&original);
    original.replaceAllUsesWith(&frame);
    original.eraseFromParent();
  });
  CallInst *call = nullptr;
  for (auto &inst : frame.front())
    if (auto *c = dyn_cast<CallInst>(&inst)) {
      if (call || c->getCalledFunction() != &scalar)
        return;
      call = c;
    }
  InlineFunctionInfo info;
  if (!call || !InlineFunction(*call, info).isSuccess())
    return;
  FunctionPassManager cleanup;
  cleanup.addPass(SimplifyCFGPass());
  cleanup.addPass(InstCombinePass());
  cleanup.addPass(SimplifyCFGPass());
  cleanup.run(frame, analyses);
  analyses.invalidate(frame, PreservedAnalyses::none());
  if (frame.size() != 1)
    return;

  const auto &layout = frame.getDataLayout();
  SmallVector<StoreInst *> stores;
  for (auto &inst : frame.front()) {
    if (auto *load = dyn_cast<LoadInst>(&inst)) {
      if (!stores.empty() || !load->isSimple() || !load->getType()->isIntegerTy(64))
        return;
    } else if (auto *store = dyn_cast<StoreInst>(&inst)) {
      int64_t offset;
      if (!store->isSimple() || !store->getValueOperand()->getType()->isIntegerTy(64) ||
          !slot(store->getPointerOperand(), frame.getArg(1), layout, offset) ||
          offset != int64_t(stores.size() * 8))
        return;
      stores.push_back(store);
    } else if (isa<CallBase>(inst) || inst.mayHaveSideEffects() ||
               inst.mayReadOrWriteMemory())
      return;
  }
  if (stores.size() != outputs)
    return;
  IRBuilder<> reads(stores.front());
  SmallVector<StoreInst *> retired;
  SmallVector<std::pair<StoreInst *, Value *>> pending;
  for (unsigned i = 0; i + 1 < outputs;) {
    Planner planner{frame, layout, {}};
    int root = planner.plan(stores[i]->getValueOperand());
    unsigned count = width / 64;
    if (root < 0 || planner.nodes[root].kind != Recipe::Binary)
      count = 1;
    while (count >= 2) {
      bool ok = i + count <= outputs;
      for (unsigned j = 0; ok && j < count; ++j)
        ok = planner.match(root, stores[i + j]->getValueOperand(), j);
      if (ok && planner.verifyInputs(count))
        break;
      count /= 2;
    }
    if (count >= 2) {
      pending.emplace_back(stores[i], planner.emit(reads, count));
      retired.append(stores.begin() + i, stores.begin() + i + count);
      lanes += count;
      ++groups;
    }
    i += count;
  }
  // Delay insertion until all input reads are in place, including when
  // the first scalar store is replaced and buffers overlap.
  for (auto [store, packed] : pending) {
    IRBuilder<> writes(store);
    writes.CreateAlignedStore(packed, store->getPointerOperand(), store->getAlign());
  }
  for (auto *store : retired)
    store->eraseFromParent();
}
} // namespace graphc::detail
