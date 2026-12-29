#include "LLVMExecution.h"
#include "LoopValidation.h"
#include "ScalarFP.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Semantics/Storage.h"
#include <llvm/ADT/PostOrderIterator.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>
#include <map>
#include <set>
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
enum class Region {
  Arguments,
  Result,
  Source,
  Sink,
  Cursor,
  Literal,
  Scratch,
  Memory,
  Local
};
struct Address {
  Region region;
  Term offset;
  const llvm::GlobalVariable *global = nullptr;
  const llvm::AllocaInst *local = nullptr;
};
using Addresses = std::unordered_map<const V *, Address>;
struct LocalStorage {
  unsigned bits;
  Terms values, initialized;
};
struct State {
  Term path;
  Bindings values;
  Addresses pointers{};
  Datum scratch{};
  std::map<const llvm::AllocaInst *, LocalStorage> locals{};
  size_t localBytes = 0;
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
  bool inducted = false;
  bool floating = false;
  Term nanPath = z.bool_val(false);
  llvm::LLVMContext llvmContext;
  std::map<std::string, std::unique_ptr<llvm::Module>, std::less<>> units;

  const SymbolicInput *input;
  Terms words, result, written;
  std::optional<ByteEffects> captured;
  std::map<const llvm::GlobalVariable *, std::string> literals;

  CallEffects &calls;
  size_t localAccessBudget = 128 * 1024;
  const std::function<bool(const Term &)> &unreachable;
  Interpreter(Inputs &frame, CallEffects &calls,
              const std::function<bool(const Term &)> &unreachable)
      : z(frame.z), input(frame.bytes()), calls(calls), unreachable(unreachable) {}

  void load(NodeID id, const std::string &text, const Target &target, const CPUEntry &abi) {
    llvm::SMDiagnostic diag;
    auto module = llvm::parseAssemblyString(text, diag, llvmContext);
    expect(module && !llvm::verifyModule(*module), "invalid module");
    expect(module->getTargetTriple().str() == target.triple &&
               module->getDataLayoutStr() == target.layout,
           "wrong target or layout");
    expect(module->alias_empty() && module->ifunc_empty() &&
               module->getModuleInlineAsm().empty(),
           "unexpected global state");
    for (auto &g : module->globals()) {
      auto *array = llvm::dyn_cast<llvm::ArrayType>(g.getValueType());
      expect(g.isConstant() && g.hasPrivateLinkage() && g.hasInitializer() &&
                 !g.isThreadLocal() && !g.isExternallyInitialized() &&
                 g.getAddressSpace() == 0 && g.getName().starts_with("graphc_text_") &&
                 array && array->getElementType()->isIntegerTy(8) &&
                 array->getNumElements() && array->getNumElements() <= MaxStaticTextBytes,
             "expected an immutable private byte literal");
      if (auto *data = llvm::dyn_cast<llvm::ConstantDataArray>(g.getInitializer()))
        literals.emplace(&g, data->getAsString().str());
      else {
        expect(llvm::isa<llvm::ConstantAggregateZero>(g.getInitializer()),
               "expected constant bytes");
        literals.emplace(&g, std::string(array->getNumElements(), '\0'));
      }
    }
    size_t definitions = 0;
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
      if (!fn.isDeclaration()) {
        expect(fn.hasFnAttribute("graphc.node") && abi.allows(id, fn.getName()),
               "unrecognized definition");
        ++definitions;
      }
    }
    expect(definitions == abi.definitions(id), "missing CPU function definition");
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
    return floatBits(value, s.path, nanPath, "llvm_nan_" + std::to_string(instructions));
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

  // A symbolic offset is meaningful only within its original allocation.
  // Never expose a pointer as an integer, even after a call or GEP.
  Address address(const State &s, const V *v) const {
    expect(v->getType()->isPointerTy() && !v->getType()->getPointerAddressSpace(),
           "invalid address space");
    if (auto it = s.pointers.find(v); it != s.pointers.end())
      return it->second;
    if (auto *global = llvm::dyn_cast<llvm::GlobalVariable>(v)) {
      expect(literals.contains(global), "unknown literal");
      return {Region::Literal, z.bv_val(0, 64), global};
    }
    if (auto *gep = llvm::dyn_cast<llvm::GEPOperator>(v)) {
      // LLVM folds constant in-bounds references to private byte arrays.
      auto *global = llvm::dyn_cast<llvm::GlobalVariable>(gep->getPointerOperand());
      expect(gep->getNumIndices() == 1, "invalid literal GEP");
      auto *offset = llvm::dyn_cast<llvm::ConstantInt>(gep->getOperand(1));
      expect(global && literals.contains(global) &&
                 gep->getSourceElementType()->isIntegerTy(8) && offset &&
                 offset->getBitWidth() <= 64 && !offset->isNegative() &&
                 offset->getZExtValue() <= literals.at(global).size(),
             "invalid constant byte offset");
      return {Region::Literal, z.bv_val(offset->getZExtValue(), 64), global};
    }
    reject("unrecognized pointer");
  }

  static uint64_t fixed(const Address &p) {
    uint64_t n = 0;
    expect(p.offset.simplify().is_numeral_u64(n), "expected a constant pointer offset");
    return n;
  }

  static uint64_t slot(const Address &p, uint64_t limit) {
    auto offset = fixed(p);
    expect(offset % 8 == 0 && offset / 8 < limit, "invalid frame offset");
    return offset / 8;
  }

  static void access(const Address &p, llvm::Type *type, unsigned alignment, bool simple) {
    bool word = p.region == Region::Arguments || p.region == Region::Result ||
                p.region == Region::Cursor || p.region == Region::Scratch;
    expect(simple && type->isIntegerTy() &&
               (type->isIntegerTy(64) || (!word && type->isIntegerTy(8))) &&
               alignment <= (word ? 8u : 1u),
           "invalid alignment, width or memory ordering");
  }

  LocalStorage &localAccess(State &s, const Address &p, llvm::Type *type, unsigned alignment,
                            bool simple) {
    auto &local = s.locals.at(p.local);
    expect(simple && type->isIntegerTy(local.bits) && alignment <= local.bits / 8,
           "invalid private stack access type, alignment or ordering");
    expect(localAccessBudget >= local.values.size(), "private stack access budget exceeded");
    localAccessBudget -= local.values.size();
    if (local.bits == 64)
      expect(fixed(p) == 0, "invalid private length address");
    else
      require(s, z3::ult(p.offset, z.bv_val(uint64_t(local.values.size()), 64)));
    return local;
  }

  Term load(const llvm::LoadInst &op, State &s) {
    auto p = address(s, op.getPointerOperand());
    if (p.region == Region::Local) {
      auto &local = localAccess(s, p, op.getType(), op.getAlign().value(), op.isSimple());
      auto defined = z.bool_val(false);
      auto value = z.bv_val(0, local.bits);
      for (size_t i = 0; i < local.values.size(); ++i) {
        auto here = p.offset == z.bv_val(uint64_t(i), 64);
        defined = defined || (here && local.initialized[i]);
        value = z3::ite(here, local.values[i], value);
      }
      require(s, defined);
      return value;
    }
    access(p, op.getType(), op.getAlign().value(), op.isSimple());
    unsigned bytes = width(op.getType()) / 8;
    switch (p.region) {
    case Region::Scratch:
      return lane(s.scratch, slot(p, s.scratch.size()));
    case Region::Arguments:
      return words.at(slot(p, words.size()));
    case Region::Source:
      expect(input, "undeclared byte input");
      require(s, ByteEffects::fits(p.offset, bytes, input->length));
      return readBytes(*input, p.offset, bytes);
    case Region::Cursor:
      expect(captured && fixed(p) == 0, "invalid output cursor read");
      require(s, captured->initialized);
      return captured->length;
    case Region::Literal: {
      auto &data = literals.at(p.global);
      auto start = fixed(p);
      if (start > data.size() || bytes > data.size() - start) {
        require(s, z.bool_val(false));
        return z.bv_val(0, bytes * 8);
      }
      return literalBytes(z, data, start, bytes);
    }
    default:
      reject("unexpected read from write-only storage");
    }
  }

  void store(const llvm::StoreInst &op, State &s) {
    auto p = address(s, op.getPointerOperand());
    auto *v = op.getValueOperand();
    if (p.region == Region::Local) {
      auto &local = localAccess(s, p, v->getType(), op.getAlign().value(), op.isSimple());
      auto value = lane(read(z, s, v));
      for (size_t i = 0; i < local.values.size(); ++i) {
        auto here = p.offset == z.bv_val(uint64_t(i), 64);
        local.values[i] = z3::ite(here, value, local.values[i]);
        local.initialized[i] = here || local.initialized[i];
      }
      return;
    }
    access(p, v->getType(), op.getAlign().value(), op.isSimple());
    auto value = lane(read(z, s, v));
    switch (p.region) {
    case Region::Scratch:
      s.scratch[slot(p, s.scratch.size())] = value;
      break;
    case Region::Result: {
      auto lane = slot(p, result.size());
      result[lane] = z3::ite(s.path, value, result[lane]);
      written[lane] = written[lane] || s.path;
      break;
    }
    case Region::Sink:
      expect(captured.has_value(), "undeclared byte output");
      require(s,
              ByteEffects::fits(p.offset, width(v->getType()) / 8, ByteEffects::capacity(z)));
      captured->store(s.path, p.offset, value);
      break;
    case Region::Cursor:
      expect(captured && fixed(p) == 0, "invalid output cursor write");
      captured->setLength(s.path, value);
      break;
    default:
      reject("write to immutable storage");
    }
  }

  Datum helper(const llvm::CallInst &call, const llvm::Function &fn, State &s) {
    auto name = fn.getName();
    bool literal = name == "graphc_own_buffer";
    bool memory = name == "graphc_memory";
    bool buffered = name == "graphc_buffered";
    expect(
        fn.isDeclaration() && fn.getFunctionType() == call.getFunctionType() &&
            call.arg_size() == (literal    ? 5
                                : buffered ? 9
                                           : 6) &&
            (literal ? fn.getReturnType()->isIntegerTy(32) : fn.getReturnType()->isVoidTy()),
        "invalid worker helper declaration");
    auto verify = [&](unsigned i, Region region) {
      auto p = address(s, call.getArgOperand(i));
      expect(p.region == region && fixed(p) == 0,
             "incorrect worker context or private scratch");
    };
    auto word = [&](unsigned i) {
      auto *arg = call.getArgOperand(i);
      expect(arg->getType()->isIntegerTy(64), "invalid worker metadata");
      return lane(read(z, s, arg));
    };
    verify(literal ? 4 : 5, Region::Scratch);
    if (literal || memory)
      verify(0, Region::Memory);
    if (literal) {
      auto size = CallEffects::constant(word(3));
      auto *arg = call.getArgOperand(2);
      std::string_view data;
      if (size) {
        auto p = address(s, arg);
        expect(p.region == Region::Literal, "expected a private literal");
        auto text = std::string_view(literals.at(p.global));
        auto start = fixed(p);
        expect(start <= text.size() && size <= text.size() - start,
               "invalid literal transfer");
        data = text.substr(start, size);
      } else
        expect(llvm::isa<llvm::ConstantPointerNull>(arg) &&
                   !arg->getType()->getPointerAddressSpace(),
               "expected null empty literal");
      auto owner = calls.transfer(s.path, word(1), data, lane(s.scratch));
      s.scratch.front() = owner;
      return {CallEffects::status(owner)};
    }
    Terms metadata;
    for (unsigned i = memory ? 1 : 0; i < 5; ++i)
      metadata.push_back(word(i));
    if (buffered) {
      verify(6, Region::Memory);
      metadata.push_back(word(7));
      metadata.push_back(word(8));
    }
    auto &endpoint = memory ? calls.memory(metadata) : calls.resolve(metadata);
    Terms data;
    for (size_t j = 0; j < endpoint.words(); ++j)
      data.push_back(lane(s.scratch, j));
    auto reply = calls.exchange(s.path, endpoint, data, captured);
    if (memory)
      s.scratch.assign(GC_FRAME_WORDS, std::nullopt);
    for (size_t j = 0; j < reply.size(); ++j)
      s.scratch.at(j) = reply[j];
    return {};
  }

  Datum operation(const I &op, State &s, unsigned depth) {
    auto arg = [&](size_t i) { return read(z, s, op.getOperand(i)); };
    auto word = [&](size_t i) { return lane(arg(i)); };
    if (auto *alloc = llvm::dyn_cast<llvm::AllocaInst>(&op)) {
      auto *count = llvm::dyn_cast<llvm::ConstantInt>(alloc->getArraySize());
      expect(alloc->isStaticAlloca() && !alloc->isUsedWithInAlloca() &&
                 !alloc->isSwiftError() && !alloc->getAddressSpace() && count,
             "expected an entry-block stack allocation");
      auto *type = alloc->getAllocatedType();
      auto alignment = alloc->getAlign().value();
      if (type->isIntegerTy(64) && alignment == 8 && count->equalsInt(GC_FRAME_WORDS)) {
        expect(s.scratch.empty(), "expected one fixed scratch frame");
        s.scratch.resize(GC_FRAME_WORDS);
        s.pointers.emplace(alloc, Address{Region::Scratch, z.bv_val(0, 64)});
        return {};
      }
      auto lanes = count->getValue().getLimitedValue(MaxLocalByteCapacity + 1);
      expect((type->isIntegerTy(8) && alignment == 1 && lanes &&
              lanes <= MaxLocalByteCapacity) ||
                 (type->isIntegerTy(64) && alignment == 8 && lanes == 1),
             "unsupported private stack allocation");
      auto bits = width(type);
      s.localBytes += lanes * bits / 8;
      expect(s.localBytes <= MaxLocalByteStorage, "private stack storage exceeds its limit");
      s.locals.emplace(alloc, LocalStorage{bits, Terms(lanes, z.bv_val(0, bits)),
                                           Terms(lanes, z.bool_val(false))});
      s.pointers.emplace(alloc, Address{Region::Local, z.bv_val(0, 64), nullptr, alloc});
      return {};
    }
    if (auto *gep = llvm::dyn_cast<llvm::GetElementPtrInst>(&op)) {
      auto p = address(s, gep->getPointerOperand());
      auto *type = gep->getSourceElementType();
      expect(gep->getNumIndices() == 1 && (type->isIntegerTy(8) || type->isIntegerTy(64)),
             "unsupported pointer calculation");
      if (p.region == Region::Local)
        expect(type->isIntegerTy(8) && s.locals.at(p.local).bits == 8 &&
                   gep->getPointerOperand() == p.local,
               "expected a byte displacement from the start of private storage");
      auto index = word(1);
      unsigned bits = index.get_sort().bv_size();
      expect(bits <= 64, "oversized GEP index");
      if (bits < 64)
        index = z3::sext(index, 64 - bits);
      p.offset = p.offset + index * z.bv_val(width(type) / 8, 64);
      s.pointers.insert_or_assign(gep, std::move(p));
      return {};
    }
    if (auto *opLoad = llvm::dyn_cast<llvm::LoadInst>(&op))
      return {load(*opLoad, s)};
    if (auto *opStore = llvm::dyn_cast<llvm::StoreInst>(&op)) {
      store(*opStore, s);
      return {};
    }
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
      if (cpuHelper(fn->getName()))
        return helper(*call, *fn, s);
      auto it = units.find(fn->getName().str());
      if (it == units.end())
        reject("unresolved direct call");
      auto *body = it->second->getFunction(fn->getName());
      expect(body && !body->isDeclaration() &&
                 body->getFunctionType() == call->getFunctionType(),
             "incompatible callee declaration");
      Terms args;
      Addresses bindings;
      for (auto &a : call->args()) {
        if (a->getType()->isPointerTy()) {
          auto p = address(s, a);
          expect(p.region != Region::Scratch && p.region != Region::Local,
                 "private stack address passed to a graph function");
          bindings.emplace(body->getArg(args.size()), std::move(p));
          args.push_back(z.bv_val(0, 64));
        } else {
          width(a->getType());
          args.push_back(lane(read(z, s, a)));
        }
      }
      return execute(*body, args, s.path, depth + 1, bindings);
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
  Datum execute(llvm::Function &fn, const Terms &args, Term &live, unsigned depth,
                const Addresses &addresses) {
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
    Block *header = nullptr;
    std::set<const llvm::AllocaInst *> loopWrites;
    auto *cut = calls.loop;
    if (cut && fn.getName() == symbol(cut->function)) {
      expect(!inducted && depth == 1, "expected one direct loop entry");
      inducted = true;
      for (auto &[key, p] : addresses)
        expect(p.region != Region::Result, "result frame visible across loop");
      llvm::DominatorTree tree(fn);
      for (auto *b : blocks)
        for (auto *to : llvm::successors(b))
          if (position.at(to) <= position.at(b)) {
            expect(!header && tree.dominates(to, b) && llvm::pred_size(to) == 2,
                   "expected a single natural loop with two incoming edges");
            header = to;
          }
      expect(header, "missing loop header");
      llvm::LoopInfo loops(tree);
      auto *loop = loops.getLoopFor(header);
      expect(loop && loop->getHeader() == header, "missing natural loop");
      for (auto *block : loop->blocks())
        for (auto &instruction : *block)
          if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&instruction)) {
            auto *base = store->getPointerOperand();
            if (auto *gep = llvm::dyn_cast<llvm::GetElementPtrInst>(base))
              base = gep->getPointerOperand();
            if (auto *alloc = llvm::dyn_cast<llvm::AllocaInst>(base))
              loopWrites.insert(alloc);
          }
    }
    State entry{live, {}, addresses};
    for (auto &a : fn.args()) {
      if (addresses.contains(&a)) {
        expect(a.getType()->isPointerTy() && !a.getType()->getPointerAddressSpace(),
               "wrong pointer argument");
        continue;
      }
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
    } else if (!fn.getReturnType()->isVoidTy())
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
        // The recognized induction backedge is terminal: its full path and
        // each phi update are checked by the final induction obligations,
        // rather than adding another pending state. Only screen ordinary
        // backward edges where pruning reduces actual symbolic expansion.
        if (dest <= rank && to != header && unreachable(next.path))
          return;
        if (pass > MaxProofIterations) {
          cutoff = cutoff || next.path;
          return;
        }
        transfers += next.values.size() + next.pointers.size() + next.scratch.size() +
                     2 * next.localBytes;
        expect(transfers <= 2 * 1024 * 1024, "state merge budget exceeded");
        Bindings incoming;
        for (auto &phi : to->phis()) {
          charge(phi);
          incoming.emplace(&phi, read(z, next, phi.getIncomingValueForBlock(block)));
        }
        if (to == header) {
          bool again = dest <= rank;
          cut->arrive(next.path, again, calls.position(), captured);
          // Simultaneous block arguments implement (index, state words).
          // Establish the concrete first edge before introducing arbitrary
          // values. A backedge has to re-establish the entire relation.
          auto slotsInState = cut->expr.type.slots();
          expect(incoming.size() == slotsInState.size() + 1, "wrong loop state arity");
          size_t i = 0;
          for (auto &phi : header->phis()) {
            auto &incomingValue = incoming.at(&phi);
            auto &source = again ? cut->next : cut->initial;
            auto actual = lane(incomingValue);
            bool logical = i && slotsInState[i - 1] == Type::Scalar::Bool;
            expect(incomingValue.size() == 1 && phi.getType()->isIntegerTy(logical ? 1 : 64),
                   "wrong loop state representation");
            auto expected =
                i ? slots::slice(source, i - 1, 1) : (again ? cut->index + 1 : cut->zero);
            auto variable = i ? slots::slice(cut->carried, i - 1, 1) : cut->index;
            if (logical) {
              actual = z3::zext(actual, 63);
              variable = variable.extract(0, 0);
            }
            auto violation = next.path && actual != expected;
            if (again)
              cut->updates.push_back(violation);
            else
              cut->bad = cut->bad || violation;
            incomingValue = Datum{variable};
            ++i;
          }
          if (again)
            return;
          // All LLVM live-ins are SSA definitions dominating the header.
          // The private transfer frame must be written before being read.
          next.scratch.assign(next.scratch.size(), std::nullopt);
          // A stack slot can be a live-in only when the loop cannot write it.
          // Modified slots have to be initialized again in the current step.
          for (auto &[alloc, local] : next.locals)
            if (loopWrites.contains(alloc))
              std::fill(local.initialized.begin(), local.initialized.end(),
                        z.bool_val(false));
        }
        for (auto &[key, val] : incoming)
          next.values.insert_or_assign(key, std::move(val));
        auto [it, inserted] = pending.try_emplace(Key{pass, dest}, std::move(next));
        if (inserted)
          return;
        auto &old = it->second;
        merge(old.scratch, next.scratch, next.path);
        for (auto &[alloc, prior] : old.locals) {
          auto &incoming = next.locals.at(alloc);
          for (size_t i = 0; i < prior.values.size(); ++i) {
            if (!z3::eq(incoming.values[i], prior.values[i]))
              prior.values[i] = z3::ite(next.path, incoming.values[i], prior.values[i]);
            if (!z3::eq(incoming.initialized[i], prior.initialized[i]))
              prior.initialized[i] =
                  z3::ite(next.path, incoming.initialized[i], prior.initialized[i]);
          }
        }
        for (auto ptr = old.pointers.begin(); ptr != old.pointers.end();) {
          auto found = next.pointers.find(ptr->first);
          if (found == next.pointers.end()) {
            ptr = old.pointers.erase(ptr);
            continue;
          }
          auto &p = ptr->second;
          auto &q = found->second;
          expect(p.region == q.region && p.global == q.global && p.local == q.local,
                 "ambiguous pointer origin");
          if (!z3::eq(p.offset, q.offset))
            p.offset = z3::ite(next.path, q.offset, p.offset);
          ++ptr;
        }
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
          if (fn.getReturnType()->isVoidTy()) {
            live = live || s.path;
            break;
          }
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

  // Use the ordinary control-flow interpreter for the public entry, including
  // its length guards and initialization of the shared output cursor.
  Term wrapper(llvm::Function &fn, const Signature &sig, Term &returned, bool framed) {
    Terms args;
    Addresses pointers;
    auto pointer = [&](Region region) {
      auto index = args.size();
      args.push_back(z.bv_val(0, 64));
      pointers.emplace(fn.getArg(index), Address{region, z.bv_val(0, 64)});
    };
    if (framed) {
      size_t count = sig.effects.memory
                         ? 8
                         : 2 + (sig.effects.input ? 2 : 0) + (sig.effects.output ? 3 : 0);
      expect(fn.arg_size() == count && fn.getReturnType()->isVoidTy(),
             "invalid framed entry");
      pointer(Region::Arguments);
      pointer(Region::Result);
      if (sig.effects.input || sig.effects.memory) {
        expect(input || !sig.effects.input, "missing input length");
        pointer(Region::Source);
        args.push_back(input ? input->length : z.bv_val(0, 64));
      }
      if (sig.effects.output || sig.effects.memory) {
        if (sig.effects.output)
          captured.emplace(z);
        pointer(Region::Sink);
        args.push_back(captured ? ByteEffects::capacity(z) : z.bv_val(0, 64));
        pointer(Region::Cursor);
      }
      if (sig.effects.memory)
        pointer(Region::Memory);
      result.resize(sig.result.width(), z.bv_val(0, 64));
      written.resize(result.size(), z.bool_val(false));
    } else {
      expect(fn.arg_size() == MaxParameters && fn.getReturnType()->isIntegerTy(64) &&
                 sig.result.width() == 1 && words.size() <= MaxParameters,
             "invalid scalar entry");
      args = words;
      args.resize(MaxParameters, z.bv_val(0, 64));
    }
    returned = z.bool_val(true);
    auto value = execute(fn, args, returned, 0, pointers);
    if (!framed)
      return lane(value);
    for (auto &present : written)
      unsafe = unsafe || (returned && !present);
    auto answer = result.front();
    for (size_t i = 1; i < result.size(); ++i)
      answer = z3::concat(answer, result[i]);
    return answer;
  }
};
} // namespace

LLVMResult evaluateLLVM(Inputs &frame, const Signature &sig, const Target &target,
                        const CPUEntry &abi, const std::map<NodeID, std::string> &modules,
                        CallEffects &calls,
                        const std::function<bool(const Term &)> &unreachable) {
  Interpreter ir(frame, calls, unreachable);
  for (auto &[id, text] : modules)
    ir.load(id, text, target, abi);
  auto *entry = ir.units.at(symbol(abi.unit))->getFunction(abi.name);
  expect(entry && !entry->isDeclaration(), "missing worker entry");
  for (size_t i = 0; i < frame.args.size(); ++i) {
    auto value = slots::pack(frame.args[i]);
    for (size_t j = 0; j < sig.parameters[i].width(); ++j)
      ir.words.push_back(slots::slice(value, j, 1));
  }
  auto returned = frame.z.bool_val(false);
  auto output = ir.wrapper(*entry, sig, returned, abi.framed);
  expect(!calls.loop || ir.inducted, "missing inductive implementation");
  return {output,          returned,    ir.failure,
          ir.unsafe,       ir.cutoff,   ir.nanPath,
          ir.instructions, ir.floating, std::move(ir.captured)};
}
} // namespace graphc::detail::symbolic
