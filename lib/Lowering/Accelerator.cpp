#include "graphc/Lowering/Accelerator.h"
#include "MLIR.h"
#include <algorithm>
#include <bit>
#include <llvm/ADT/DenseMap.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/Support/FormatVariadic.h>
#include <mlir/Dialect/GPU/IR/GPUDialect.h>
#include <mlir/Dialect/MemRef/IR/MemRef.h>
#include <mlir/Parser/Parser.h>
#include <set>
#include <variant>

namespace graphc {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("accelerator", std::move(message));
}

// The outer ABI stores rows of homogeneous, inline numeric products. A
// kernel can use Boolean predicates internally and static i64 indices for
// fixed array operations. No runtime i64 values cross the device interface.
std::vector<Type> leaves(const Type &type) {
  std::vector<Type> result;
  auto visit = [&](auto &self, const Type &t) -> void {
    if (t.scalar()) {
      result.push_back(t);
      return;
    }
    require((t.kind() == Type::Kind::Array || t.kind() == Type::Kind::Record) &&
                !t.indirect(),
            "expected scalar, fixed array or inline record");
    for (size_t i = 0; i < t.length(); ++i)
      self(self, t.part(i));
  };
  visit(visit, type);
  return result;
}
void checkShape(const Type &t, Type scalar) {
  for (const auto &element : leaves(t))
    require(element == scalar, "kernel input and result types must agree");
}

using Lane = std::variant<std::string, int64_t>;
using Product = std::vector<Lane>;
using Variables = std::vector<Product>;

const std::string &ssa(const Lane &value) {
  auto *variable = std::get_if<std::string>(&value);
  require(variable != nullptr, "static index used as a dynamic GPU operand");
  return *variable;
}
size_t index(const Product &product, size_t limit) {
  auto *literal = std::get_if<int64_t>(&product.at(0));
  require(product.size() == 1 && literal && *literal >= 0 && size_t(*literal) < limit,
          "expected a statically in-bounds index or fold count");
  return size_t(*literal);
}
Product selectField(const Type &container, Product product, size_t i, Product value = {}) {
  auto first = product.begin() + container.offset(i);
  if (value.empty())
    return Product(first, first + container.part(i).width());
  require(value.size() == container.part(i).width(), "invalid GPU field width");
  std::copy(value.begin(), value.end(), first);
  return product;
}

// Only total operations permit speculative evaluation of both sides of
// select. The supervisor compares all f32 results against a CPU worker.
struct Kernel {
  Context &ctx;
  Type scalar;
  std::string program;
  std::set<NodeID> live{};
  size_t operations = 0, visits = 0, depth = 0;
  bool floating() const { return scalar == Type::F32; }
  std::string type(const Type &t) const {
    if (t == Type::Bool)
      return "i1";
    require(t == scalar, "kernel needs one consistent numeric type");
    return floating() ? "f32" : "i32";
  }
  std::string variable(std::string operation) {
    auto result = "%v" + std::to_string(operations++);
    if (operations > MaxExpressionOperations)
      throw Error("limit", "kernel exceeds 4096 operations");
    program += result + " = " + operation + "\n";
    return result;
  }

  Product call(const Function &fn, const Variables &arguments) {
    require(live.size() < 32 && live.insert(fn.id).second,
            "recursive or too deep GPU call graph");
    require(fn.sig.effects == Effects{} && fn.sig.capabilities.empty() && !fn.taskGroup,
            "kernel must be pure and free of tasks and host calls");
    Variables locals;
    auto result = lower(fn.body, arguments, locals);
    live.erase(fn.id);
    return result;
  }

  Lane constant(Type t, int64_t raw) {
    if (t == Type::I64)
      return raw;
    if (t == Type::Bool)
      return variable(raw ? "arith.constant true" : "arith.constant false");
    auto bits = static_cast<uint32_t>(raw);
    auto value = floating() ? llvm::formatv("{0:X8}", bits).str()
                            : std::to_string(std::bit_cast<int32_t>(bits));
    return variable("arith.constant " + value + " : " + type(t));
  }

  Product lower(const Expr &e, const Variables &args, Variables &locals) {
    struct Pop {
      size_t &d;
      ~Pop() { --d; }
    } pop{depth};
    if (++depth > 128 || ++visits > MaxExpressionOperations)
      throw Error("limit", "expanded GPU kernel exceeds depth or work limit");
    auto child = [&](size_t i) { return lower(e.inputs.at(i), args, locals); };
    auto word = [&](size_t i) {
      auto value = child(i);
      require(e.inputs.at(i).type.scalar() && value.size() == 1,
              "expected scalar GPU operand");
      return ssa(value[0]);
    };
    auto &t = e.type;
    require(!t.indirect() && (t.scalar() || t.kind() == Type::Kind::Array ||
                              t.kind() == Type::Kind::Record),
            "unsupported GPU product");
    switch (e.op) {
    case Op::Argument:
      return args.at(e.number);
    case Op::Local:
      return locals.at(locals.size() - 1 - e.number);
    case Op::Let: {
      locals.push_back(child(0));
      auto result = child(1);
      locals.pop_back();
      return result;
    }
    case Op::Call: {
      Variables actuals;
      for (size_t i = 0; i < e.inputs.size(); ++i)
        actuals.push_back(child(i));
      return call(Function::deserialize(ctx.query("type_check", e.target)), actuals);
    }
    case Op::Boolean:
    case Op::Integer:
      return {constant(t, e.number)};
    case Op::Constant:
    case Op::Literal: {
      Product result;
      auto slots = leaves(t);
      for (size_t i = 0; i < slots.size(); ++i)
        result.push_back(constant(slots[i], e.inputs.at(i).number));
      return result;
    }
    case Op::Record:
    case Op::Array: {
      Product result;
      for (size_t i = 0; i < e.inputs.size(); ++i) {
        auto field = child(i);
        result.insert(result.end(), field.begin(), field.end());
      }
      return result;
    }
    case Op::Field:
    case Op::With:
    case Op::Length:
    case Op::At:
    case Op::Put: {
      const auto &container = e.inputs[0].type;
      auto product = child(0);
      if (e.op == Op::Length)
        return {int64_t(container.length())};
      auto part = e.op == Op::At || e.op == Op::Put ? index(child(1), container.length())
                                                    : size_t(e.number);
      Product value;
      if (e.op == Op::Put || e.op == Op::With)
        value = child(e.op == Op::Put ? 2 : 1);
      return selectField(container, std::move(product), part, std::move(value));
    }
    case Op::Fold: {
      auto count = index(child(0), static_cast<size_t>(e.number) + 1);
      require(count <= MaxSlots, "GPU fold exceeds 64 unrolled steps");
      auto state = child(1);
      for (size_t i = 0; i < count; ++i) {
        locals.push_back({int64_t(i)});
        locals.push_back(std::move(state));
        state = child(2);
        locals.resize(locals.size() - 2);
      }
      return state;
    }
    case Op::If: {
      auto condition = word(0);
      auto yes = child(1);
      auto no = child(2);
      auto slots = leaves(t);
      Product result;
      for (size_t i = 0; i < slots.size(); ++i)
        result.emplace_back(variable("arith.select " + condition + ", " + ssa(yes.at(i)) +
                                     ", " + ssa(no.at(i)) + " : " + type(slots[i])));
      return result;
    }
    case Op::Not: {
      auto input = word(0);
      auto one = variable("arith.constant true");
      return {variable("arith.xori " + input + ", " + one + " : i1")};
    }
    case Op::Eq:
    case Op::Ne:
    case Op::Lt:
    case Op::Le:
    case Op::Gt:
    case Op::Ge: {
      auto lhs = word(0);
      auto rhs = word(1);
      auto operand = type(e.inputs[0].type);
      std::string pred(name(e.op));
      if (operand == "f32")
        pred = "o" + pred;
      else if (e.op != Op::Eq && e.op != Op::Ne)
        pred = (scalar == Type::I32 ? "s" : "u") + pred;
      return {variable(std::string(operand == "f32" ? "arith.cmpf " : "arith.cmpi ") + pred +
                       ", " + lhs + ", " + rhs + " : " + operand)};
    }
    case Op::Add:
    case Op::Sub:
    case Op::Mul:
    case Op::BitAnd:
    case Op::BitOr:
    case Op::BitXor:
    case Op::And:
    case Op::Or: {
      auto lhs = word(0);
      auto rhs = word(1);
      std::string op = e.op == Op::BitAnd || e.op == Op::And ? "andi"
                       : e.op == Op::BitOr || e.op == Op::Or ? "ori"
                       : e.op == Op::BitXor
                           ? "xori"
                           : std::string(name(e.op)) + (floating() ? "f" : "i");
      return {variable("arith." + op + " " + lhs + ", " + rhs + " : " + type(t))};
    }
    default:
      throw Error("accelerator",
                  "unsupported or fallible GPU operation " + std::string(name(e.op)));
    }
  }

  // A buffer holds consecutive rows. Materialize the address arithmetic
  // inside the verified module so that both device languages use it.
  std::vector<std::string> offsets(size_t width) {
    auto number = [&](size_t k) {
      return variable("arith.constant " + std::to_string(k) + " : index");
    };
    if (width == 1)
      return {"%lane"};
    auto stride = number(width);
    auto base = variable("arith.muli %lane, " + stride + " : index");
    std::vector<std::string> result{base};
    for (size_t i = 1; i < width; ++i) {
      auto offset = number(i);
      result.push_back(variable("arith.addi " + base + ", " + offset + " : index"));
    }
    return result;
  }
  std::string module(const Function &fn) {
    std::string buffer = "memref<?x" + type(scalar) + ">";
    program = "module attributes {graphc.root = \"" + fn.id.str() + "\", graphc.scalar = \"" +
              std::string(name(scalar)) +
              "\", graphc.output_words = " + std::to_string(fn.sig.result.width()) +
              " : i64} {\ngpu.module @kernels {\ngpu.func @graphc_map(";
    Variables inputs;
    for (size_t i = 0; i < fn.sig.parameters.size(); ++i)
      program += "%a" + std::to_string(i) + ": " + buffer + ", ";
    program += "%out: " + buffer + ") kernel {\n%lane = gpu.global_id x\n";
    for (size_t i = 0; i < fn.sig.parameters.size(); ++i) {
      auto &row = inputs.emplace_back();
      for (auto &offset : offsets(fn.sig.parameters[i].width()))
        row.emplace_back(
            variable("memref.load %a" + std::to_string(i) + "[" + offset + "] : " + buffer));
    }
    auto value = call(fn, inputs);
    auto indices = offsets(fn.sig.result.width());
    require(indices.size() == value.size(), "inconsistent GPU result width");
    for (size_t i = 0; i < value.size(); ++i)
      program +=
          "memref.store " + ssa(value[i]) + ", %out[" + indices[i] + "] : " + buffer + "\n";
    program += "gpu.return\n}\n}\n}\n";
    return std::move(program);
  }
};

mlir::OwningOpRef<mlir::ModuleOp> parse(detail::Session &session, std::string_view text,
                                        NodeID id) {
  session.context.loadDialect<mlir::gpu::GPUDialect, mlir::memref::MemRefDialect>();
  auto module =
      mlir::parseSourceString<mlir::ModuleOp>(llvm::StringRef(text), &session.context);
  if (!module || mlir::failed(mlir::verify(*module)))
    throw Error("mlir", session.diagnostics, id.str());
  return module;
}

std::string gpuMLIR(Context &ctx, NodeID id, const Value &) {
  auto fn = Function::deserialize(ctx.query("type_check", id));
  auto text = Kernel{ctx, acceleratorScalar(fn.sig), {}}.module(fn);
  detail::Session session;
  auto module = parse(session, text, id);
  std::string result;
  llvm::raw_string_ostream os(result);
  module->print(os);
  return result;
}

// Translate the verified GPU dialect module, never the source graph. The
// supported structure is one kernel, independent row loads and one store.
// Signed arithmetic operates on unsigned bits. Only comparisons reinterpret
// those bits as signed, avoiding signed overflow in the device language.
struct Shader {
  explicit Shader(std::string_view target)
      : web(target == "wgsl"), opencl(target == "adreno"),
        vendor(opencl || target == "cuda" || target == "rocm") {}
  bool web;
  bool opencl;
  bool vendor;
  std::string source;
  llvm::DenseMap<mlir::Value, std::string> names;
  size_t next = 0;
  std::string bits(std::string value, std::string_view type) const {
    if (vendor && !opencl) {
      auto intrinsic = type == "f32" ? "__uint_as_float" : "__float_as_uint";
      return std::string(intrinsic) + "(" + value + ")";
    }
    auto t = web             ? std::string(type)
             : type == "i32" ? "int"
             : type == "f32" ? "float"
                             : "uint";
    if (opencl)
      return "as_" + t + "(" + value + ")";
    return std::string(web ? "bitcast<" : "as_type<") + t + ">(" + value + ")";
  }
  std::string use(mlir::Value v) const {
    auto it = names.find(v);
    require(it != names.end(), "unbound GPU operand");
    return it->second;
  }
  void assign(mlir::Operation &op, const std::string &value) {
    auto key = "v" + std::to_string(next++);
    names.insert({op.getResult(0), key});
    auto type = op.getResult(0).getType();
    auto declaration = web                 ? "let "
                       : !opencl           ? "const auto "
                       : type.isF32()      ? "const float "
                       : type.isInteger(1) ? "const bool "
                                           : "const uint ";
    source += std::string("  ") + declaration + key + " = " + value + ";\n";
  }
  void lower(mlir::Operation &op) {
    auto operand = [&](size_t i) { return use(op.getOperand(i)); };
    if (mlir::isa<mlir::gpu::GlobalIdOp>(op)) {
      names.insert({op.getResult(0), "lane"});
      return;
    }
    if (mlir::isa<mlir::gpu::ReturnOp>(op))
      return;
    if (auto load = mlir::dyn_cast<mlir::memref::LoadOp>(op)) {
      auto value = operand(0) + "[" + operand(1) + "]";
      return assign(op, load.getType().isF32() ? bits(value, "f32") : value);
    }
    if (mlir::isa<mlir::memref::StoreOp>(op)) {
      auto value = operand(0);
      if (op.getOperand(0).getType().isF32())
        value = bits(value, "u32");
      source += "  " + operand(1) + "[" + operand(2) + "] = " + value + ";\n";
      return;
    }
    if (auto constant = mlir::dyn_cast<mlir::arith::ConstantOp>(op)) {
      auto attribute = constant.getValue();
      if (auto f = mlir::dyn_cast<mlir::FloatAttr>(attribute))
        return assign(
            op,
            bits(std::to_string(f.getValue().bitcastToAPInt().getZExtValue()) + "u", "f32"));
      auto n = mlir::cast<mlir::IntegerAttr>(attribute).getValue().getZExtValue();
      return assign(op, op.getResult(0).getType().isInteger(1) ? (n ? "true" : "false")
                                                               : std::to_string(n) + "u");
    }
    if (mlir::isa<mlir::arith::SelectOp>(op))
      return assign(op,
                    web ? "select(" + operand(2) + ", " + operand(1) + ", " + operand(0) + ")"
                        : "(" + operand(0) + " ? " + operand(1) + " : " + operand(2) + ")");
    auto left = operand(0), right = operand(1);
    std::string pred;
    if (auto icmp = mlir::dyn_cast<mlir::arith::CmpIOp>(op))
      pred = mlir::arith::stringifyCmpIPredicate(icmp.getPredicate()).lower();
    if (auto fcmp = mlir::dyn_cast<mlir::arith::CmpFOp>(op))
      pred = mlir::arith::stringifyCmpFPredicate(fcmp.getPredicate()).lower();
    if (!pred.empty()) {
      if (pred.front() == 's') {
        if (vendor && !opencl) {
          // Flipping the sign bit maps signed order to unsigned order and
          // avoids depending on a vendor-specific integer cast intrinsic.
          left = "(" + left + " ^ 2147483648u)";
          right = "(" + right + " ^ 2147483648u)";
        } else {
          left = bits(left, "i32");
          right = bits(right, "i32");
        }
      }
      if (pred.size() == 3)
        pred.erase(0, 1);
      constexpr std::pair<std::string_view, std::string_view> comparisons[] = {
          {"eq", "=="}, {"ne", "!="}, {"lt", "<"}, {"le", "<="}, {"gt", ">"}, {"ge", ">="}};
      for (auto [key, symbol] : comparisons)
        if (pred == key)
          return assign(op, left + " " + std::string(symbol) + " " + right);
      throw Error("accelerator", "unsupported GPU predicate");
    }
    auto name = op.getName().getStringRef();
    bool condition = op.getOperand(0).getType().isInteger(1);
    auto symbol = name == "arith.addi" || name == "arith.addf"   ? "+"
                  : name == "arith.subi" || name == "arith.subf" ? "-"
                  : name == "arith.muli" || name == "arith.mulf" ? "*"
                  : name == "arith.andi"                         ? (condition ? "&&" : "&")
                  : name == "arith.ori"                          ? (condition ? "||" : "|")
                  : name == "arith.xori"                         ? (condition ? "!=" : "^")
                                                                 : nullptr;
    require(symbol != nullptr, "no shader lowering for " + name.str());
    assign(op, left + " " + symbol + " " + right);
  }

  std::string translate(mlir::gpu::GPUFuncOp kernel, size_t outputWords) {
    auto &block = kernel.getBody().front();
    auto count = block.getNumArguments();
    require(count >= 2 && count <= MaxParameters + 1 && (!web || count <= 8),
            "unsupported shader buffer count");
    if (opencl)
      source = "#pragma OPENCL FP_CONTRACT OFF\n__kernel void graphc_map(\n";
    else if (vendor)
      source = "typedef unsigned int uint;\nextern \"C\" __global__ void graphc_map(\n";
    else if (!web)
      source = "#include <metal_stdlib>\nusing namespace metal;\nkernel void graphc_map(\n";
    for (unsigned i = 0; i < count; ++i) {
      auto name = "buffer" + std::to_string(i);
      names.insert({block.getArgument(i), name});
      bool output = i + 1 == count;
      if (web)
        source += "@group(0) @binding(" + std::to_string(i) + ") var<storage, " +
                  (output ? "read_write" : "read") + "> " + name + ": array<u32>;\n";
      else if (vendor)
        source += std::string(opencl ? "  __global " : "  ") +
                  (output ? "uint *" : "const uint *") + name + ",\n";
      else
        source += std::string(output ? "  device uint *" : "  device const uint *") + name +
                  " [[buffer(" + std::to_string(i) + ")]],\n";
    }
    if (web)
      source += "@compute @workgroup_size(64)\nfn graphc_map(@builtin(global_invocation_id) "
                "gid: vec3<u32>) {\n"
                "  let lane = gid.x;\n  if (lane >= arrayLength(&" +
                use(block.getArgument(count - 1)) + ") / " + std::to_string(outputWords) +
                "u) { return; }\n";
    else if (vendor)
      source +=
          std::string("  uint lanes) {\n  const uint lane = ") +
          (opencl ? "(uint)get_global_id(0)" : "blockIdx.x * blockDim.x + threadIdx.x") +
          ";\n  if (lane >= lanes) return;\n";
    else
      source += "  uint lane [[thread_position_in_grid]]) {\n";
    for (auto &op : block)
      lower(op);
    return source + "}\n";
  }
};

// Translate only the one-word floating point subset supported by the HTP
// operator graph. Operand numbers are backward references into this recipe.
std::string qnnGraph(mlir::gpu::GPUFuncOp kernel, const Signature &sig) {
  require(
      sig.result == Type::F32 &&
          std::ranges::all_of(sig.parameters, [](const Type &t) { return t == Type::F32; }),
      "QNN requires scalar f32 arguments and result");
  auto &block = kernel.getBody().front();
  llvm::DenseMap<mlir::Value, size_t> values;
  std::string recipe = "graphc.qnn/1\n";
  auto use = [&](mlir::Value value) {
    auto it = values.find(value);
    require(it != values.end(), "unsupported QNN operand");
    return std::to_string(it->second);
  };
  bool output = false;
  for (auto &op : block) {
    if (mlir::isa<mlir::gpu::GlobalIdOp, mlir::gpu::ReturnOp>(op))
      continue;
    if (auto load = mlir::dyn_cast<mlir::memref::LoadOp>(op)) {
      auto arg = mlir::cast<mlir::BlockArgument>(load.getMemRef()).getArgNumber();
      recipe += "input " + std::to_string(arg);
    } else if (auto constant = mlir::dyn_cast<mlir::arith::ConstantOp>(op)) {
      auto value = mlir::dyn_cast<mlir::FloatAttr>(constant.getValue());
      require(bool(value), "QNN requires f32 constants");
      recipe +=
          "constant " + std::to_string(value.getValue().bitcastToAPInt().getZExtValue());
    } else if (auto store = mlir::dyn_cast<mlir::memref::StoreOp>(op)) {
      auto value = store.getValue();
      require(value.getDefiningOp<mlir::arith::AddFOp>() ||
                  value.getDefiningOp<mlir::arith::SubFOp>() ||
                  value.getDefiningOp<mlir::arith::MulFOp>(),
              "QNN requires an arithmetic result");
      recipe += "output " + use(value) + "\n";
      output = true;
      continue;
    } else {
      auto name = op.getName().getStringRef();
      auto opcode = name == "arith.addf"   ? "add"
                    : name == "arith.subf" ? "sub"
                    : name == "arith.mulf" ? "mul"
                                           : nullptr;
      require(opcode, "unsupported QNN operation " + name.str());
      recipe +=
          std::string(opcode) + " " + use(op.getOperand(0)) + " " + use(op.getOperand(1));
    }
    values.insert({op.getResult(0), values.size()});
    recipe += "\n";
  }
  require(output, "QNN graph is missing an output");
  return recipe;
}

std::string shader(Context &ctx, NodeID id, std::string_view target) {
  detail::Session session;
  auto module = parse(session, ctx.query("gpu_mlir", id), id);
  std::string code;
  module->walk([&](mlir::gpu::GPUFuncOp kernel) {
    require(code.empty(), "expected a single GPU entry");
    auto width = (*module)->getAttrOfType<mlir::IntegerAttr>("graphc.output_words");
    require(width && width.getInt() > 0 && width.getInt() <= int64_t(MaxSlots),
            "invalid GPU result stride");
    if (target == "qnn") {
      auto fn = Function::deserialize(ctx.query("type_check", id));
      code = qnnGraph(kernel, fn.sig);
    } else
      code = Shader(target).translate(kernel, width.getInt());
  });
  require(!code.empty() && code.size() <= 512 * 1024, "invalid or oversized device kernel");
  return code;
}
} // namespace

Type acceleratorScalar(const Signature &sig) {
  require(!sig.parameters.empty() && sig.parameters.size() <= MaxParameters,
          "expected one to eight GPU inputs");
  auto slots = leaves(sig.result);
  require(!slots.empty(), "empty GPU result");
  Type scalar = slots[0];
  require(scalar == Type::I32 || scalar == Type::U32 || scalar == Type::F32,
          "expected i32, u32 or f32 GPU elements");
  checkShape(sig.result, scalar);
  size_t total = 0;
  for (auto &t : sig.parameters) {
    checkShape(t, scalar);
    total += t.width();
  }
  require(total <= MaxSlots, "GPU input exceeds 64 words per row");
  return scalar;
}

Object acceleratorLayout(const Signature &sig) {
  auto scalar = acceleratorScalar(sig);
  Array widths;
  for (auto &t : sig.parameters)
    widths.emplace_back(t.width());
  return {{"format", "graphc.kernel/2"},        {"interface", sig.value()},
          {"scalar", scalar.value()},           {"input_words", std::move(widths)},
          {"output_words", sig.result.width()}, {"requires_cpu_check", scalar == Type::F32}};
}

void registerAccelerator(Engine &engine) {
  Object env{{"mlir", LLVM_VERSION_STRING}, {"abi", 2}};
  engine.define("gpu_mlir", GRAPHC_GPU_VERSION, env, gpuMLIR);
  engine.define(
      "metal", GRAPHC_SHADER_VERSION, env,
      [](Context &ctx, NodeID id, const Value &) { return shader(ctx, id, "metal"); });
  engine.define(
      "wgsl", GRAPHC_SHADER_VERSION, env,
      [](Context &ctx, NodeID id, const Value &) { return shader(ctx, id, "wgsl"); });
  for (std::string_view backend : {"adreno", "cuda", "rocm", "qnn"})
    engine.define(std::string(backend), GRAPHC_VENDOR_SHADER_VERSION, env,
                  [backend](Context &ctx, NodeID id, const Value &) {
                    return shader(ctx, id, backend);
                  });
}
} // namespace graphc
