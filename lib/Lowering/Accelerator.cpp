#include "graphc/Lowering/Accelerator.h"
#include "MLIR.h"
#include <bit>
#include <llvm/ADT/DenseMap.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/Support/FormatVariadic.h>
#include <mlir/Dialect/GPU/IR/GPUDialect.h>
#include <mlir/Dialect/MemRef/IR/MemRef.h>
#include <mlir/Parser/Parser.h>
#include <set>

namespace graphc {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("accelerator", std::move(message));
}

// The GPU entry denotes one invocation per lane. Only a bounded, total
// integer fragment permits speculative evaluation of both sides of select.
// f32 dispatches additionally require a full CPU comparison before release.
struct Kernel {
  Context &ctx;
  Type scalar;
  std::string program;
  std::set<NodeID> live{};
  size_t operations = 0;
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

  using Variables = std::vector<std::string>;
  std::string call(const Function &fn, const Variables &arguments) {
    require(live.size() < 32 && live.insert(fn.id).second,
            "recursive or too deep GPU call graph");
    require(fn.sig.effects == Effects{} && fn.sig.capabilities.empty() && !fn.taskGroup,
            "kernel must be pure and free of tasks and host calls");
    for (auto &t : fn.sig.parameters)
      type(t);
    type(fn.sig.result);
    Variables locals;
    auto result = lower(fn.body, arguments, locals);
    live.erase(fn.id);
    return result;
  }
  size_t visits = 0;
  std::string lower(const Expr &e, const Variables &args, Variables &locals) {
    if (++visits > MaxExpressionOperations)
      throw Error("limit", "expanded GPU kernel exceeds 4096 operations");
    auto child = [&](size_t i) { return lower(e.inputs.at(i), args, locals); };
    auto t = type(e.type);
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
    case Op::Constant:
    case Op::Literal: {
      auto bits = static_cast<uint32_t>(e.literal() ? e.inputs.front().number : e.number);
      if (e.type == Type::Bool)
        return variable(bits ? "arith.constant true" : "arith.constant false");
      auto value = floating() ? llvm::formatv("{0:X8}", bits).str()
                              : std::to_string(std::bit_cast<int32_t>(bits));
      return variable("arith.constant " + value + " : " + t);
    }
    case Op::If: {
      auto condition = child(0);
      auto yes = child(1);
      auto no = child(2);
      return variable("arith.select " + condition + ", " + yes + ", " + no + " : " + t);
    }
    case Op::Not: {
      auto input = child(0);
      auto one = variable("arith.constant true");
      return variable("arith.xori " + input + ", " + one + " : i1");
    }
    case Op::Eq:
    case Op::Ne:
    case Op::Lt:
    case Op::Le:
    case Op::Gt:
    case Op::Ge: {
      auto lhs = child(0);
      auto rhs = child(1);
      auto operand = type(e.inputs[0].type);
      std::string pred(name(e.op));
      if (operand == "f32")
        pred = "o" + pred;
      else if (e.op != Op::Eq && e.op != Op::Ne)
        pred = (scalar == Type::I32 ? "s" : "u") + pred;
      return variable(std::string(operand == "f32" ? "arith.cmpf " : "arith.cmpi ") + pred +
                      ", " + lhs + ", " + rhs + " : " + operand);
    }
    case Op::Add:
    case Op::Sub:
    case Op::Mul:
    case Op::BitAnd:
    case Op::BitOr:
    case Op::BitXor:
    case Op::And:
    case Op::Or: {
      auto lhs = child(0);
      auto rhs = child(1);
      std::string op = e.op == Op::BitAnd || e.op == Op::And ? "andi"
                       : e.op == Op::BitOr || e.op == Op::Or ? "ori"
                       : e.op == Op::BitXor
                           ? "xori"
                           : std::string(name(e.op)) + (floating() ? "f" : "i");
      return variable("arith." + op + " " + lhs + ", " + rhs + " : " + t);
    }
    default:
      throw Error("accelerator",
                  "unsupported or fallible GPU operation " + std::string(name(e.op)));
    }
  }

  std::string module(const Function &fn) {
    require(!fn.sig.parameters.empty() &&
                (scalar == Type::I32 || scalar == Type::U32 || scalar == Type::F32),
            "expected one to eight i32, u32 or f32 inputs and a matching output");
    std::string buffer = "memref<?x" + type(scalar) + ">";
    program = "module attributes {graphc.root = \"" + fn.id.str() + "\", graphc.scalar = \"" +
              std::string(name(scalar)) +
              "\"} {\ngpu.module @kernels {\ngpu.func @graphc_map(";
    Variables inputs;
    for (size_t i = 0; i < fn.sig.parameters.size(); ++i) {
      require(fn.sig.parameters[i] == scalar, "kernel input and result types must agree");
      program += "%a" + std::to_string(i) + ": " + buffer + ", ";
    }
    program += "%out: " + buffer + ") kernel {\n%lane = gpu.global_id x\n";
    for (size_t i = 0; i < fn.sig.parameters.size(); ++i)
      inputs.push_back(
          variable("memref.load %a" + std::to_string(i) + "[%lane] : " + buffer));
    auto value = call(fn, inputs);
    program +=
        "memref.store " + value + ", %out[%lane] : " + buffer + "\ngpu.return\n}\n}\n}\n";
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
  auto text = Kernel{ctx, fn.sig.result, {}}.module(fn);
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
  explicit Shader(bool web) : web(web) {}
  bool web;
  std::string source;
  llvm::DenseMap<mlir::Value, std::string> names;
  size_t next = 0;
  std::string bits(std::string value, std::string_view type) const {
    auto t = web             ? std::string(type)
             : type == "i32" ? "int"
             : type == "f32" ? "float"
                             : "uint";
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
    source += "  " + std::string(web ? "let " : "const auto ") + key + " = " + value + ";\n";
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
        left = bits(left, "i32");
        right = bits(right, "i32");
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

  std::string translate(mlir::gpu::GPUFuncOp kernel) {
    auto &block = kernel.getBody().front();
    auto count = block.getNumArguments();
    require(count >= 2 && count <= MaxParameters + 1 && (!web || count <= 8),
            "unsupported shader buffer count");
    source =
        web ? ""
            : "#include <metal_stdlib>\nusing namespace metal;\nkernel void graphc_map(\n";
    for (unsigned i = 0; i < count; ++i) {
      auto name = "buffer" + std::to_string(i);
      names.insert({block.getArgument(i), name});
      bool output = i + 1 == count;
      if (web)
        source += "@group(0) @binding(" + std::to_string(i) + ") var<storage, " +
                  (output ? "read_write" : "read") + "> " + name + ": array<u32>;\n";
      else
        source += std::string(output ? "  device uint *" : "  device const uint *") + name +
                  " [[buffer(" + std::to_string(i) + ")]],\n";
    }
    if (web)
      source += "@compute @workgroup_size(64)\nfn graphc_map(@builtin(global_invocation_id) "
                "gid: vec3<u32>) {\n"
                "  let lane = gid.x;\n  if (lane >= arrayLength(&" +
                use(block.getArgument(count - 1)) + ")) { return; }\n";
    else
      source += "  uint lane [[thread_position_in_grid]]) {\n";
    for (auto &op : block)
      lower(op);
    return source + "}\n";
  }
};

std::string shader(Context &ctx, NodeID id, bool web) {
  detail::Session session;
  auto module = parse(session, ctx.query("gpu_mlir", id), id);
  std::string code;
  module->walk([&](mlir::gpu::GPUFuncOp kernel) {
    require(code.empty(), "expected a single GPU entry");
    code = Shader(web).translate(kernel);
  });
  require(!code.empty() && code.size() <= 512 * 1024, "invalid or oversized device kernel");
  return code;
}
} // namespace

void registerAccelerator(Engine &engine) {
  Object env{{"mlir", LLVM_VERSION_STRING}, {"abi", 1}};
  engine.define("gpu_mlir", GRAPHC_GPU_VERSION, env, gpuMLIR);
  engine.define(
      "metal", GRAPHC_SHADER_VERSION, env,
      [](Context &ctx, NodeID id, const Value &) { return shader(ctx, id, false); });
  engine.define("wgsl", GRAPHC_SHADER_VERSION, env,
                [](Context &ctx, NodeID id, const Value &) { return shader(ctx, id, true); });
}
} // namespace graphc
