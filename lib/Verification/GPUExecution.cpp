#include "Device.h"
#include <llvm/ADT/DenseMap.h>
#include <mlir/Dialect/Arith/IR/Arith.h>
#include <mlir/Dialect/GPU/IR/GPUDialect.h>
#include <mlir/Dialect/MemRef/IR/MemRef.h>
#include <mlir/IR/Verifier.h>
#include <mlir/Parser/Parser.h>

namespace graphc::detail::device {
namespace {
namespace gpu = mlir::gpu;
namespace arith = mlir::arith;
namespace memref = mlir::memref;

void attributes(mlir::Operation *op, std::initializer_list<llvm::StringRef> names) {
  for (auto attr : op->getAttrs())
    require(llvm::is_contained(names, attr.getName().getValue()),
            "unsupported kernel attribute");
}
mlir::Operation *only(mlir::Region &body) {
  require(llvm::hasSingleElement(body) && llvm::hasSingleElement(body.front()),
          "expected one kernel");
  return &body.front().front();
}
mlir::Block &entry(mlir::ModuleOp module, NodeID root, Lane &lane) {
  attributes(module, {"graphc.root", "graphc.scalar", "graphc.output_words"});
  auto id = module->getAttrOfType<mlir::StringAttr>("graphc.root");
  auto scalar = module->getAttrOfType<mlir::StringAttr>("graphc.scalar");
  auto words = module->getAttrOfType<mlir::IntegerAttr>("graphc.output_words");
  require(id && id.str() == root.str() && scalar && scalar.str() == name(lane.scalar) &&
              words && words.getType().isInteger(64) &&
              words.getUInt() == lane.outputs.size(),
          "kernel metadata disagrees with graph");
  auto kernels = mlir::dyn_cast<gpu::GPUModuleOp>(only(module.getBodyRegion()));
  require(kernels && kernels.getName() == "kernels", "unexpected GPU module");
  attributes(kernels, {"sym_name"});
  auto fn = mlir::dyn_cast<gpu::GPUFuncOp>(only(kernels->getRegion(0)));
  require(fn && fn.getName() == "graphc_map" && fn.isKernel() &&
              fn.getFunctionType().getNumInputs() == lane.columns.size() + 1 &&
              fn.getFunctionType().getNumResults() == 0 &&
              fn.getNumWorkgroupAttributions() == 0 && llvm::hasSingleElement(fn.getBody()),
          "unexpected GPU entry point");
  attributes(fn, {"function_type", "gpu.kernel", "sym_name", "workgroup_attributions"});
  auto &block = fn.getBody().front();
  require(block.getNumArguments() == lane.columns.size() + 1, "unexpected kernel arguments");
  for (auto argument : block.getArguments()) {
    auto t = mlir::dyn_cast<mlir::MemRefType>(argument.getType());
    require(t && t.getRank() == 1 && t.isDynamicDim(0) && !t.getMemorySpace() &&
                t.getLayout().isIdentity() &&
                (lane.scalar == Type::F32 ? t.getElementType().isF32()
                                          : t.getElementType().isSignlessInteger(32)),
            "unexpected memory layout");
  }
  return block;
}
Cell constant(Lane &lane, arith::ConstantOp op) {
  auto type = op.getType();
  if (auto f = mlir::dyn_cast<mlir::FloatAttr>(op.getValue())) {
    require(type.isF32(), "wrong floating literal type");
    auto bits = f.getValue().bitcastToAPInt().getZExtValue();
    return lane.cast(lane.literal(uint32_t(bits)), Element::Float);
  }
  auto n = mlir::dyn_cast<mlir::IntegerAttr>(op.getValue());
  require(n && (type.isSignlessInteger(1) || type.isSignlessInteger(32) || type.isIndex()) &&
              n.getValue().getActiveBits() <= 32,
          "unsupported integer literal");
  auto bits = n.getValue().getZExtValue();
  if (type.isSignlessInteger(1))
    return {Element::Bool, lane.z.bool_val(bits != 0)};
  return lane.literal(uint32_t(bits));
}
Cell integerCompare(Lane &lane, arith::CmpIPredicate pred, Cell a, Cell b) {
  using enum arith::CmpIPredicate;
  auto signedTest = [&](std::string_view op) {
    return lane.binary(op, lane.cast(a, Element::Signed), lane.cast(b, Element::Signed));
  };
  switch (pred) {
  case eq:
    return lane.binary("==", a, b);
  case ne:
    return lane.binary("!=", a, b);
  case slt:
    return signedTest("<");
  case sle:
    return signedTest("<=");
  case sgt:
    return signedTest(">");
  case sge:
    return signedTest(">=");
  case ult:
    return lane.binary("<", a, b);
  case ule:
    return lane.binary("<=", a, b);
  case ugt:
    return lane.binary(">", a, b);
  case uge:
    return lane.binary(">=", a, b);
  }
  unsupported("unexpected integer comparison");
}
Cell floatCompare(Lane &lane, arith::CmpFPredicate pred, const Cell &a, const Cell &b) {
  using enum arith::CmpFPredicate;
  switch (pred) {
  case OEQ:
    return lane.binary("==", a, b, true);
  case ONE:
    return lane.binary("!=", a, b, true);
  case OLT:
    return lane.binary("<", a, b, true);
  case OLE:
    return lane.binary("<=", a, b, true);
  case OGT:
    return lane.binary(">", a, b, true);
  case OGE:
    return lane.binary(">=", a, b, true);
  default:
    unsupported("unexpected floating comparison");
  }
}

struct Interpreter {
  Lane &lane;
  mlir::Block &block;
  llvm::DenseMap<mlir::Value, size_t> indices{};
  std::vector<Cell> values{};
  size_t column(mlir::Value value) {
    auto binding = mlir::dyn_cast<mlir::BlockArgument>(value);
    require(binding && binding.getOwner() == &block, "indirect buffer access");
    return binding.getArgNumber();
  }
  Cell read(mlir::Value value) {
    auto it = indices.find(value);
    require(it != indices.end(), "undefined kernel value");
    return values[it->second];
  }
  Cell evaluate(mlir::Operation &op) {
    auto use = [&](size_t i) { return read(op.getOperand(i)); };
    if (auto id = mlir::dyn_cast<gpu::GlobalIdOp>(op)) {
      attributes(&op, {"dimension"});
      require(id.getDimension() == gpu::Dimension::x, "unexpected GPU dimension");
      return lane.index();
    }
    if (auto literal = mlir::dyn_cast<arith::ConstantOp>(op)) {
      attributes(&op, {"value"});
      return constant(lane, literal);
    }
    if (mlir::isa<memref::LoadOp>(op)) {
      attributes(&op, {});
      auto bits = lane.load(column(op.getOperand(0)), use(1));
      return lane.scalar == Type::F32 ? lane.cast(bits, Element::Float) : bits;
    }
    if (mlir::isa<arith::SelectOp>(op)) {
      attributes(&op, {});
      return lane.select(use(0), use(1), use(2));
    }
    require(op.getNumOperands() == 2, "unexpected kernel operation");
    auto x = use(0), y = use(1);
    if (auto flags = op.getAttr("fastmath")) {
      auto f = mlir::dyn_cast<arith::FastMathFlagsAttr>(flags);
      require(f && f.getValue() == arith::FastMathFlags::none, "fast math");
    }
    if (auto overflow = op.getAttr("overflowFlags")) {
      auto f = mlir::dyn_cast<arith::IntegerOverflowFlagsAttr>(overflow);
      require(f && f.getValue() == arith::IntegerOverflowFlags::none,
              "integer overflow flags");
    }
    if (auto cmp = mlir::dyn_cast<arith::CmpIOp>(op)) {
      attributes(&op, {"predicate"});
      return integerCompare(lane, cmp.getPredicate(), x, y);
    }
    if (auto cmp = mlir::dyn_cast<arith::CmpFOp>(op)) {
      attributes(&op, {"predicate", "fastmath"});
      return floatCompare(lane, cmp.getPredicate(), x, y);
    }
    attributes(&op, {"fastmath", "overflowFlags"});
    if (mlir::isa<arith::AddIOp, arith::AddFOp>(op))
      return lane.binary("+", x, y);
    if (mlir::isa<arith::SubIOp, arith::SubFOp>(op))
      return lane.binary("-", x, y);
    if (mlir::isa<arith::MulIOp, arith::MulFOp>(op))
      return lane.binary("*", x, y);
    bool predicate = x.type == Element::Bool;
    if (mlir::isa<arith::AndIOp>(op))
      return lane.binary(predicate ? "&&" : "&", x, y);
    if (mlir::isa<arith::OrIOp>(op))
      return lane.binary(predicate ? "||" : "|", x, y);
    if (mlir::isa<arith::XOrIOp>(op))
      return lane.binary(predicate ? "!=" : "^", x, y);
    unsupported("unexpected GPU instruction");
  }
  LLVMResult execute() {
    for (auto &op : block) {
      lane.count();
      if (mlir::isa<gpu::ReturnOp>(op)) {
        attributes(&op, {});
        require(&op == &block.back() && op.getNumOperands() == 0, "unexpected GPU return");
        return lane.finish();
      }
      if (mlir::isa<memref::StoreOp>(op)) {
        attributes(&op, {});
        auto bits = read(op.getOperand(0));
        lane.store(column(op.getOperand(1)), read(op.getOperand(2)), bits);
        continue;
      }
      require(op.getNumResults() == 1, "unexpected kernel results");
      auto result = evaluate(op);
      indices.insert({op.getResult(0), values.size()});
      values.push_back(std::move(result));
    }
    unsupported("kernel has no return");
  }
};
} // namespace

LLVMResult evaluateGPU(symbolic::Inputs &frame, const Signature &sig, NodeID root,
                       std::string_view source) {
  mlir::MLIRContext context(mlir::MLIRContext::Threading::DISABLED);
  context.loadDialect<gpu::GPUDialect, memref::MemRefDialect, arith::ArithDialect>();
  mlir::ScopedDiagnosticHandler handler(&context,
                                        [](mlir::Diagnostic &) { return mlir::success(); });
  auto module = mlir::parseSourceString<mlir::ModuleOp>(llvm::StringRef(source), &context);
  require(module && mlir::succeeded(mlir::verify(*module)), "invalid GPU module");
  Lane lane(frame, sig, "gpu_mlir");
  return Interpreter{lane, entry(*module, root, lane)}.execute();
}
} // namespace graphc::detail::device
