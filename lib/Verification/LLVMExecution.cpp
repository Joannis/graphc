#include "LLVMExecution.h"
#include "graphc/Lowering/GuardCodes.h"
#include <llvm/ADT/PostOrderIterator.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>
#include <map>
#include <unordered_map>

namespace graphc::detail::symbolic {
namespace {
using I = llvm::Instruction;
using V = llvm::Value;
using Block = llvm::BasicBlock;

// Poison is permitted only while a flat aggregate is being assembled.
// Every active use of a scalar, including a return, needs a defined lane.
using Datum = std::vector<std::optional<Term>>;
using Bindings = std::unordered_map<const V *, Datum>;
struct State {
  Term path;
  Bindings values;
};
[[noreturn]] void reject(std::string message) {
  throw Error("unsupported", "LLVM validation: " + message);
}
void expect(bool condition, std::string message) {
  if (!condition)
    reject(std::move(message));
}
unsigned width(llvm::Type *type) {
  if (type->isFloatTy())
    return 32;
  if (type->isDoubleTy())
    return 64;
  expect(type->isIntegerTy() && type->getIntegerBitWidth() <= 64,
         "expected a scalar integer of at most 64 bits");
  return type->getIntegerBitWidth();
}
Term lane(const Datum &value, size_t index = 0) {
  if (index >= value.size() || !value[index])
    reject("read of an undefined aggregate member");
  return *value[index];
}
Datum read(z3::context &z, const State &s, const V *v) {
  if (auto *constant = llvm::dyn_cast<llvm::ConstantInt>(v)) {
    auto bits = width(v->getType());
    return {z.bv_val(constant->getValue().getZExtValue(), bits)};
  }
  if (auto *fp = llvm::dyn_cast<llvm::ConstantFP>(v)) {
    auto bits = width(v->getType());
    return {z.bv_val(fp->getValueAPF().bitcastToAPInt().getZExtValue(), bits)};
  }
  if (auto *aggregate = llvm::dyn_cast<llvm::Constant>(v)) {
    if (auto *type = llvm::dyn_cast<llvm::StructType>(v->getType())) {
      expect(type->getNumElements() <= MaxSlots, "large aggregate");
      Datum result(type->getNumElements());
      if (llvm::isa<llvm::PoisonValue>(aggregate))
        return result;
      // LLVM folds the initial constant insertions into a structure
      // constant. Keep partially populated members undefined until a
      // subsequent insertvalue replaces them. An observed hole still fails.
      expect(llvm::isa<llvm::ConstantStruct, llvm::ConstantAggregateZero>(aggregate),
             "unsupported structure constant");
      for (unsigned i = 0; i < type->getNumElements(); ++i) {
        (void)width(type->getElementType(i));
        auto *member = aggregate->getAggregateElement(i);
        expect(member, "missing constant member");
        if (!llvm::isa<llvm::PoisonValue>(member))
          result[i] = lane(read(z, s, member));
      }
      return result;
    }
  }
  auto it = s.values.find(v);
  if (it == s.values.end())
    reject("unsupported constant, pointer or missing SSA definition");
  return it->second;
}
Term bit(const Term &test) {
  auto &z = test.ctx();
  return z3::ite(test, z.bv_val(1, 1), z.bv_val(0, 1));
}
Term compare(llvm::CmpInst::Predicate pred, const Term &a, const Term &b) {
  using C = llvm::CmpInst;
  switch (pred) {
  case C::ICMP_EQ:
    return a == b;
  case C::ICMP_NE:
    return a != b;
  case C::ICMP_SGE:
    return a >= b;
  case C::ICMP_SGT:
    return a > b;
  case C::ICMP_SLE:
    return a <= b;
  case C::ICMP_SLT:
    return a < b;
  case C::ICMP_UGE:
    return z3::uge(a, b);
  case C::ICMP_UGT:
    return z3::ugt(a, b);
  case C::ICMP_ULE:
    return z3::ule(a, b);
  case C::ICMP_ULT:
    return z3::ult(a, b);
  default:
    reject("unsupported integer predicate");
  }
}

struct Interpreter {
  z3::context &z;
  Term failure = z.bv_val(0, 8), unsafe = z.bool_val(false), cutoff = z.bool_val(false);
  size_t instructions = 0, transfers = 0;
  bool floating = false;
  Term nanPath = z.bool_val(false);
  llvm::LLVMContext llvmContext;
  std::map<std::string, std::unique_ptr<llvm::Module>, std::less<>> units;

  explicit Interpreter(z3::context &context) : z(context) {}

  void load(NodeID id, const std::string &text, const Target &target) {
    llvm::SMDiagnostic diag;
    auto module = llvm::parseAssemblyString(text, diag, llvmContext);
    expect(module && !llvm::verifyModule(*module), "invalid module");
    expect(module->getTargetTriple().str() == target.triple &&
               module->getDataLayoutStr() == target.layout,
           "wrong target or layout");
    expect(module->global_empty() && module->alias_empty() && module->ifunc_empty() &&
               module->getModuleInlineAsm().empty(),
           "unexpected global state");
    for (auto &fn : *module) {
      expect(!fn.isVarArg() && fn.getCallingConv() == llvm::CallingConv::C &&
                 fn.hasExternalLinkage(),
             "unsupported calling convention or linkage");
      auto attrs = fn.getAttributes();
      expect(!attrs.getRetAttrs().hasAttributes(), "unexpected return attributes");
      for (auto &arg : fn.args())
        expect(!attrs.getParamAttrs(arg.getArgNo()).hasAttributes(),
               "unexpected argument attributes");
      for (auto attr : attrs.getFnAttrs())
        expect(attr.isStringAttribute() && attr.getKindAsString() == "graphc.node" &&
                   attr.getValueAsString() == id.str(),
               "unexpected function attributes");
      if (!fn.isDeclaration())
        expect(fn.hasFnAttribute("graphc.node") &&
                   (fn.getName() == symbol(id) || fn.getName() == entrySymbol(id) ||
                    fn.getName() == frameSymbol(id)),
               "unrecognized definition");
    }
    units.emplace(symbol(id), std::move(module));
  }

  void charge(const I &op) {
    if (++instructions > 128 * 1024)
      reject("instruction expansion budget exceeded");
    if (auto *math = llvm::dyn_cast<llvm::FPMathOperator>(&op))
      expect(!math->getFastMathFlags().any(),
             "fast math is outside strict floating semantics");
    expect(!op.hasPoisonGeneratingAnnotations() && !op.hasMetadataOtherThanDebugLoc(),
           "unmodeled instruction flags or metadata");
  }

  // Reject any execution reaching undefined arithmetic. This is conservative
  // even when a later select would discard a poison value.
  void require(State &s, const Term &ok) {
    unsafe = unsafe || (s.path && !ok);
    s.path = s.path && ok;
  }

  z3::sort fpSort(llvm::Type *type) {
    floating = true;
    if (type->isFloatTy())
      return z.fpa_sort(8, 24);
    if (type->isDoubleTy())
      return z.fpa_sort(11, 53);
    reject("expected IEEE binary32 or binary64");
  }

  Term floatResult(State &s, const Term &value) {
    // Model every IEEE NaN encoding with an independent symbolic word per
    // instruction execution. SMT's fp.to_ieee_bv alone leaves NaNs unspecified.
    auto sort = value.get_sort();
    unsigned bits = sort.fpa_ebits() + sort.fpa_sbits();
    auto raw = z.bv_const(("llvm_nan_" + std::to_string(instructions)).c_str(), bits);
    uint64_t canonical = bits == 32 ? 0x7fc00000ULL : 0x7ff8000000000000ULL;
    auto nan = z3::ite(raw.mk_from_ieee_bv(sort).mk_is_nan(), raw, z.bv_val(canonical, bits));
    nanPath = nanPath || (s.path && value.mk_is_nan());
    return z3::ite(value.mk_is_nan(), nan, value.mk_to_ieee_bv());
  }

  Term floatingOperation(const I &op, const Term &x, const Term &y, State &s) {
    auto sort = fpSort(op.getOperand(0)->getType());
    auto a = x.mk_from_ieee_bv(sort), b = y.mk_from_ieee_bv(sort);
    if (auto *cmp = llvm::dyn_cast<llvm::FCmpInst>(&op)) {
      using C = llvm::CmpInst;
      auto ordered = !a.mk_is_nan() && !b.mk_is_nan();
      switch (cmp->getPredicate()) {
      case C::FCMP_OEQ:
        return bit(z3::fp_eq(a, b));
      case C::FCMP_ONE:
        return bit(ordered && !z3::fp_eq(a, b));
      case C::FCMP_OGE:
        return bit(a >= b);
      case C::FCMP_OGT:
        return bit(a > b);
      case C::FCMP_OLE:
        return bit(a <= b);
      case C::FCMP_OLT:
        return bit(a < b);
      default:
        reject("unsupported floating predicate");
      }
    }
    switch (op.getOpcode()) {
    case I::FAdd:
      return floatResult(s, a + b);
    case I::FSub:
      return floatResult(s, a - b);
    case I::FMul:
      return floatResult(s, a * b);
    case I::FDiv:
      return floatResult(s, a / b);
    default:
      reject("unsupported floating instruction");
    }
  }

  Term binary(const I &op, const Term &a, const Term &b, State &s) {
    auto w = width(op.getType());
    switch (op.getOpcode()) {
    case I::Add:
      return a + b;
    case I::Sub:
      return a - b;
    case I::Mul:
      return a * b;
    case I::And:
      return a & b;
    case I::Or:
      return a | b;
    case I::Xor:
      return a ^ b;
    case I::Shl:
    case I::LShr:
    case I::AShr:
      require(s, z3::ult(b, z.bv_val(w, w)));
      if (op.getOpcode() == I::Shl)
        return z3::shl(a, b);
      return op.getOpcode() == I::LShr ? z3::lshr(a, b) : z3::ashr(a, b);
    case I::SDiv:
    case I::SRem:
      require(s, b != z.bv_val(0, w) &&
                     !(a == z.bv_val(uint64_t(1) << (w - 1), w) && b == z.bv_val(-1, w)));
      return op.getOpcode() == I::SDiv ? a / b : z3::srem(a, b);
    case I::UDiv:
    case I::URem:
      require(s, b != z.bv_val(0, w));
      return op.getOpcode() == I::UDiv ? z3::udiv(a, b) : z3::urem(a, b);
    default:
      reject(std::string("unsupported binary instruction ") + op.getOpcodeName());
    }
  }

  Datum operation(const I &op, State &s, unsigned depth) {
    auto arg = [&](size_t i) { return read(z, s, op.getOperand(i)); };
    auto word = [&](size_t i) { return lane(arg(i)); };
    if (auto *call = llvm::dyn_cast<llvm::CallInst>(&op)) {
      auto *fn = call->getCalledFunction();
      expect(fn && call->getCallingConv() == llvm::CallingConv::C &&
                 !call->hasOperandBundles() && call->getAttributes().isEmpty() &&
                 !call->isTailCall(),
             "unmodeled call site");
      if (fn->getName() == "graphc_fail") {
        expect(call->arg_size() == 4, "invalid failure callback arity");
        auto *code = llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(0));
        expect(fn->isDeclaration() && fn->getReturnType()->isVoidTy() &&
                   fn->arg_size() == 4 && code && code->getType()->isIntegerTy(64) &&
                   !guardReason(code->getSExtValue()).empty(),
               "invalid failure callback");
        for (auto &a : call->args())
          expect(a->getType()->isIntegerTy(64) && llvm::isa<llvm::ConstantInt>(a),
                 "non-constant failure metadata");
        failure = z3::ite(s.path, z.bv_val(code->getZExtValue(), 8), failure);
        s.path = z.bool_val(false);
        return {};
      }
      auto it = units.find(fn->getName().str());
      if (it == units.end())
        reject("unresolved direct call");
      auto *body = it->second->getFunction(fn->getName());
      expect(body && !body->isDeclaration() &&
                 body->getFunctionType() == call->getFunctionType(),
             "incompatible callee declaration");
      Terms args;
      for (auto &a : call->args()) {
        width(a->getType());
        args.push_back(lane(read(z, s, a)));
      }
      return execute(*body, args, s.path, depth + 1);
    }
    if (llvm::isa<llvm::FCmpInst>(op) ||
        (llvm::isa<llvm::BinaryOperator>(op) && op.getType()->isFloatingPointTy()))
      return {floatingOperation(op, word(0), word(1), s)};
    if (auto *cmp = llvm::dyn_cast<llvm::ICmpInst>(&op))
      return {bit(compare(cmp->getPredicate(), word(0), word(1)))};
    if (llvm::isa<llvm::BinaryOperator>(op))
      return {binary(op, word(0), word(1), s)};
    if (auto *insert = llvm::dyn_cast<llvm::InsertValueInst>(&op)) {
      auto aggregate = arg(0);
      expect(insert->getNumIndices() == 1 && insert->getIndices()[0] < aggregate.size(),
             "nested insertion");
      aggregate[insert->getIndices()[0]] = word(1);
      return aggregate;
    }
    if (auto *extract = llvm::dyn_cast<llvm::ExtractValueInst>(&op)) {
      expect(extract->getNumIndices() == 1, "nested extraction");
      return {lane(arg(0), extract->getIndices()[0])};
    }
    switch (op.getOpcode()) {
    case I::BitCast:
      expect(width(op.getType()) == width(op.getOperand(0)->getType()), "invalid bitcast");
      return {word(0)};
    case I::FPExt:
    case I::FPTrunc:
      return {floatResult(
          s, z3::fpa_to_fpa(word(0).mk_from_ieee_bv(fpSort(op.getOperand(0)->getType())),
                            fpSort(op.getType())))};
    case I::SIToFP:
      return {floatResult(s, z3::sbv_to_fpa(word(0), fpSort(op.getType())))};
    case I::UIToFP:
      return {floatResult(s, z3::ubv_to_fpa(word(0), fpSort(op.getType())))};
    case I::Trunc:
      return {word(0).extract(width(op.getType()) - 1, 0)};
    case I::SExt:
      return {z3::sext(word(0), width(op.getType()) - width(op.getOperand(0)->getType()))};
    case I::ZExt:
      return {z3::zext(word(0), width(op.getType()) - width(op.getOperand(0)->getType()))};
    case I::Select:
      width(op.getType());
      return {z3::ite(word(0) == z.bv_val(1, 1), word(1), word(2))};
    default:
      reject(std::string("unsupported instruction ") + op.getOpcodeName());
    }
  }

  void merge(Datum &prior, const Datum &next, const Term &take) {
    expect(prior.size() == next.size(), "mismatched phi shapes");
    for (size_t i = 0; i < prior.size(); ++i) {
      if (!prior[i] || !next[i])
        prior[i].reset();
      else if (!z3::eq(*prior[i], *next[i]))
        prior[i] = z3::ite(take, *next[i], *prior[i]);
    }
  }

  // Reverse postorder provides a join point for diamonds. Backedges start
  // another round. Every simultaneous phi is read before replacing any old
  // definition. An unexhausted path at the last round is a proof obligation.
  Datum execute(llvm::Function &fn, const Terms &args, Term &live, unsigned depth) {
    expect(depth <= MaxCallDepth && fn.arg_size() == args.size(),
           "invalid call depth or arity");
    expect(fn.size() <= 4096, "too many blocks");
    llvm::ReversePostOrderTraversal<llvm::Function *> order(&fn);
    std::vector<Block *> blocks;
    std::unordered_map<Block *, size_t> position;
    for (auto *b : order) {
      position[b] = blocks.size();
      blocks.push_back(b);
    }
    State entry{live, {}};
    for (auto &a : fn.args()) {
      auto &arg = args[a.getArgNo()];
      expect(width(a.getType()) == arg.get_sort().bv_size(), "wrong argument width");
      entry.values.emplace(&a, Datum{arg});
    }
    using Key = std::pair<size_t, size_t>;
    std::map<Key, State> pending;
    pending.emplace(Key{0, 0}, std::move(entry));
    Datum output;
    if (auto *aggregate = llvm::dyn_cast<llvm::StructType>(fn.getReturnType())) {
      expect(aggregate->getNumElements() <= MaxSlots, "oversized return");
      for (auto *item : aggregate->elements())
        output.emplace_back(z.bv_val(0, width(item)));
    } else
      output.emplace_back(z.bv_val(0, width(fn.getReturnType())));
    live = z.bool_val(false);
    while (!pending.empty()) {
      auto node = pending.extract(pending.begin());
      auto [round, rank] = node.key();
      State &s = node.mapped();
      auto *block = blocks[rank];
      auto send = [&](Block *to, State next) {
        if (next.path.is_false())
          return;
        auto dest = position.at(to);
        size_t pass = round + (dest <= rank);
        if (pass > MaxProofIterations) {
          cutoff = cutoff || next.path;
          return;
        }
        transfers += next.values.size();
        expect(transfers <= 2 * 1024 * 1024, "state merge budget exceeded");
        Bindings incoming;
        for (auto &phi : to->phis()) {
          charge(phi);
          incoming.emplace(&phi, read(z, next, phi.getIncomingValueForBlock(block)));
        }
        for (auto &[key, val] : incoming)
          next.values.insert_or_assign(key, std::move(val));
        auto [it, inserted] = pending.try_emplace(Key{pass, dest}, std::move(next));
        if (inserted)
          return;
        auto &old = it->second;
        for (auto i = old.values.begin(); i != old.values.end();) {
          auto j = next.values.find(i->first);
          if (j == next.values.end())
            i = old.values.erase(i);
          else {
            merge(i->second, j->second, next.path);
            ++i;
          }
        }
        old.path = old.path || next.path;
      };
      for (auto &op : *block) {
        if (llvm::isa<llvm::PHINode>(op))
          continue;
        charge(op);
        if (auto *ret = llvm::dyn_cast<llvm::ReturnInst>(&op)) {
          expect(ret->getReturnValue(), "missing return value");
          auto returned = read(z, s, ret->getReturnValue());
          for (size_t i = 0; i < returned.size(); ++i)
            (void)lane(returned, i);
          merge(output, returned, s.path);
          live = live || s.path;
          break;
        }
        if (auto *br = llvm::dyn_cast<llvm::BranchInst>(&op)) {
          if (br->isUnconditional())
            send(br->getSuccessor(0), std::move(s));
          else {
            auto cond = lane(read(z, s, br->getCondition())) == z.bv_val(1, 1);
            auto yes = s;
            yes.path = s.path && cond;
            s.path = s.path && !cond;
            send(br->getSuccessor(0), std::move(yes));
            send(br->getSuccessor(1), std::move(s));
          }
          break;
        }
        auto value = operation(op, s, depth);
        if (s.path.is_false())
          break;
        s.values.insert_or_assign(&op, std::move(value));
      }
    }
    return output;
  }

  // Only the generated straight-line ABI bridge is allowed to dereference
  // pointers. Track concrete word indices in two disjoint bounded frames.
  Term wrapper(llvm::Function &fn, const Terms &words, size_t size, bool framed,
               Term &returned) {
    expect(fn.size() == 1 && fn.arg_size() == (framed ? 2 : MaxParameters),
           "invalid worker entry");
    State state{z.bool_val(true), {}};
    Datum out(size);
    using Address = std::pair<unsigned, size_t>;
    std::map<const V *, Address> pointers;
    for (auto &arg : fn.args()) {
      unsigned i = arg.getArgNo();
      if (framed) {
        expect(arg.getType()->isPointerTy() && arg.getType()->getPointerAddressSpace() == 0,
               "invalid frame pointer");
        pointers[&arg] = {i, 0};
      } else {
        expect(arg.getType()->isIntegerTy(64), "invalid scalar ABI");
        state.values[&arg] = {i < words.size() ? words[i] : z.bv_val(0, 64)};
      }
    }
    auto address = [&](const V *ptr) {
      auto it = pointers.find(ptr);
      if (it == pointers.end())
        reject("unknown frame pointer");
      return it->second;
    };
    for (auto &op : fn.getEntryBlock()) {
      charge(op);
      if (auto *gep = llvm::dyn_cast<llvm::GetElementPtrInst>(&op)) {
        auto [which, index] = address(gep->getPointerOperand());
        expect(gep->getNumIndices() == 1 && gep->getSourceElementType()->isIntegerTy(64),
               "non-word address");
        auto *delta = llvm::dyn_cast<llvm::ConstantInt>(gep->getOperand(1));
        expect(delta && delta->getBitWidth() <= 64 && delta->getSExtValue() >= 0 &&
                   delta->getZExtValue() < MaxSlots,
               "invalid frame offset");
        pointers[gep] = {which, index + delta->getZExtValue()};
      } else if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&op)) {
        auto [which, index] = address(load->getPointerOperand());
        expect(!which && index < words.size() && load->getType()->isIntegerTy(64) &&
                   load->isSimple() && load->getAlign().value() <= 8,
               "invalid frame load");
        state.values[load] = {words[index]};
      } else if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&op)) {
        auto [which, index] = address(store->getPointerOperand());
        expect(which == 1 && index < out.size() &&
                   store->getValueOperand()->getType()->isIntegerTy(64) &&
                   store->isSimple() && store->getAlign().value() <= 8,
               "invalid frame store");
        out[index] = lane(read(z, state, store->getValueOperand()));
      } else if (auto *ret = llvm::dyn_cast<llvm::ReturnInst>(&op)) {
        expect(framed == fn.getReturnType()->isVoidTy(), "wrong wrapper result");
        if (!framed) {
          expect(fn.getReturnType()->isIntegerTy(64) && size == 1, "wrong scalar result");
          out[0] = lane(read(z, state, ret->getReturnValue()));
        }
      } else
        state.values[&op] = operation(op, state, 0);
    }
    returned = state.path;
    Term answer = lane(out);
    for (size_t i = 1; i < out.size(); ++i)
      answer = z3::concat(answer, lane(out, i));
    return answer;
  }
};
} // namespace

LLVMResult evaluateLLVM(Inputs &frame, const Signature &sig, const Target &target,
                        NodeID root, const std::map<NodeID, std::string> &modules) {
  Interpreter ir(frame.z);
  for (auto &[id, text] : modules)
    ir.load(id, text, target);
  auto *entry = ir.units.at(symbol(root))->getFunction(hostSymbol(root, sig.framed(), {}));
  expect(entry && !entry->isDeclaration(), "missing worker entry");
  Terms words;
  for (size_t i = 0; i < frame.args.size(); ++i) {
    auto value = slots::pack(frame.args[i]);
    for (size_t j = 0; j < sig.parameters[i].width(); ++j)
      words.push_back(slots::slice(value, j, 1));
  }
  auto returned = frame.z.bool_val(false);
  auto output = ir.wrapper(*entry, words, sig.result.width(), sig.framed(), returned);
  return {output,    returned,   ir.failure,      ir.unsafe,
          ir.cutoff, ir.nanPath, ir.instructions, ir.floating};
}
} // namespace graphc::detail::symbolic
