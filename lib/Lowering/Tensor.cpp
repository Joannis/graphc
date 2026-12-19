#include "graphc/Lowering/Tensor.h"
#include <algorithm>

namespace graphc::tensor {
namespace {
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("tensor", std::move(message));
}
void fields(const Value &object, std::initializer_list<std::string_view> names) {
  for (auto key : names)
    (void)object.at(key);
  require(object.object().size() == names.size(), "unexpected tensor field");
}
Type element(const Value &v) {
  Type type = Type::parse(v);
  require((type.numeric() || type == Type::Bool) && type.value() == v,
          "expected a scalar tensor element type");
  return type;
}
size_t extent(const Value &d) {
  auto n = d.unsignedInteger();
  require(n && n <= MaxElements, "expected extent 1..65536");
  return n;
}
size_t volume(const Shape &shape, size_t limit) {
  size_t n = 1;
  bool symbolic = false;
  for (auto d : shape) {
    // Zero is a private marker used only during declaration validation.
    if (!d)
      symbolic = true;
    else {
      require(d <= limit / n, "tensor shape exceeds its element budget");
      n *= d;
    }
  }
  return symbolic ? 0 : n;
}
size_t grids(size_t n) { return (n + Tile - 1) / Tile; }
Array numbers(const Shape &shape) { return Array(shape.begin(), shape.end()); }
Shape indices(const Value &values, size_t limit, size_t maxCount) {
  Shape result;
  require(values.array().size() <= maxCount, "too many tensor indices");
  for (auto &v : values.array()) {
    auto index = v.unsignedInteger();
    require(index < limit, "tensor index out of bounds or forward reference");
    result.push_back(index);
  }
  return result;
}
Shape contiguous(const Shape &shape) {
  Shape strides(shape.size());
  size_t stride = 1;
  for (size_t i = shape.size(); i > 0; --i) {
    strides[i - 1] = stride;
    stride *= shape[i - 1];
  }
  return strides;
}
Shape broadcast(Shape a, const Shape &b) {
  if (a.size() < b.size())
    a.insert(a.begin(), b.size() - a.size(), 1);
  for (size_t i = 0; i < b.size(); ++i) {
    auto &left = a[a.size() - b.size() + i];
    auto right = b[i];
    require(!left || !right || left == 1 || right == 1 || left == right,
            "incompatible broadcast dimensions");
    if (left == 1 || (!left && right > 1))
      left = right;
  }
  return a;
}
Shape access(const Shape &source, const Shape &dest, Shape strides) {
  require(source.size() <= dest.size(), "cannot broadcast to a lower rank");
  for (size_t i = 0; i < source.size(); ++i) {
    auto target = dest[dest.size() - source.size() + i];
    require(!source[i] || !target || source[i] == 1 || source[i] == target,
            "cannot broadcast to the requested extent");
    if (source[i] == 1)
      strides[i] = 0;
  }
  strides.insert(strides.begin(), dest.size() - source.size(), 0);
  return strides;
}
void checkArity(const Stage &stage, size_t expected) {
  require(stage.args.size() == expected, "wrong number of inputs for " + stage.op);
}
void reduction(Stage &stage, size_t blocks, size_t length) {
  require(stage.order == "tree" || stage.order == "left",
          "expected explicit left or tree reduction order");
  if (!blocks || !length)
    return;
  stage.calls += blocks * (length - 1);
  if (stage.order == "left")
    stage.grids += grids(blocks) * (length - 1);
  else
    while (length > 1) {
      stage.grids += grids(blocks * (length / 2));
      length = (length + 1) / 2;
    }
}

struct Builder {
  const Value &declaration;
  const Array *actual;
  std::function<Signature(NodeID)> resolve;
  Plan plan{};
  bool symbolic = false;

  Shape shape(const Value &pattern, const Value *provided = nullptr, bool input = false) {
    Shape result;
    auto rank = pattern.array().size();
    require(rank <= MaxRank, "tensor rank exceeds six");
    if (provided)
      require(provided->array().size() == rank, "tensor rank mismatch");
    for (size_t i = 0; i < rank; ++i) {
      auto &d = pattern.array()[i];
      auto size = provided ? extent(provided->array()[i]) : 0;
      if (auto *key = std::get_if<std::string>(&d.data)) {
        require(Type::validLabel(*key), "invalid dimension name");
        if (input)
          plan.bindings.try_emplace(*key, size);
        auto it = plan.bindings.find(*key);
        require(it != plan.bindings.end(), "unbound dimension " + *key);
        auto bound = it->second.unsignedInteger();
        require(!provided || size == bound, "conflicting bindings for " + *key);
        if (!bound)
          symbolic = true;
        result.push_back(bound);
      } else {
        auto fixed = extent(d);
        require(!provided || size == fixed, "tensor shape differs from declaration");
        result.push_back(fixed);
      }
    }
    (void)volume(result, MaxElements);
    return result;
  }

  Type application(NodeID id, const std::vector<Type> &params) {
    auto sig = resolve(id);
    if (sig.parameters != params || !(sig.result.numeric() || sig.result == Type::Bool) ||
        sig.effects != Effects{} || !sig.capabilities.empty())
      throw Error("tensor", "expected a pure scalar kernel with exact element parameters",
                  id.str());
    return sig.result;
  }

  void append(Buffer buffer) {
    plan.elements += buffer.elements();
    require(plan.elements <= MaxValues, "tensor plan exceeds 262144 materialized elements");
    plan.buffers.push_back(std::move(buffer));
  }

  void lower(const Value &item) {
    Stage stage;
    stage.op = item.at("op").string();
    auto &op = stage.op;
    stage.args = indices(item.at("args"), plan.buffers.size(), MaxParameters);
    require(!stage.args.empty(), "a tensor step needs at least one source");
    auto &first = plan.buffers.at(stage.args.front());
    Type output = first.type;
    Shape shapeOut;
    auto &iteration = stage.iteration;
    if (op == "map") {
      fields(item, {"op", "args", "kernel"});
      stage.kernel = NodeID::parse(item.at("kernel").string());
      std::vector<Type> params;
      for (auto index : stage.args) {
        auto &src = plan.buffers.at(index);
        params.push_back(src.type);
        shapeOut = broadcast(std::move(shapeOut), src.shape);
      }
      output = application(*stage.kernel, params);
      iteration = shapeOut;
      for (auto index : stage.args) {
        auto &src = plan.buffers.at(index).shape;
        stage.strides.push_back(access(src, shapeOut, contiguous(src)));
      }
    } else if (op == "reshape" || op == "broadcast") {
      fields(item, {"op", "args", "shape"});
      checkArity(stage, 1);
      iteration = shapeOut = shape(item.at("shape"));
      if (op == "reshape") {
        auto a = first.elements(), b = volume(shapeOut, MaxElements);
        require(!a || !b || a == b, "reshape must preserve element count");
        stage.strides.push_back(contiguous(shapeOut));
      } else
        stage.strides.push_back(access(first.shape, shapeOut, contiguous(first.shape)));
    } else if (op == "transpose") {
      fields(item, {"op", "args", "axes"});
      checkArity(stage, 1);
      auto rank = first.shape.size();
      auto axes = indices(item.at("axes"), rank, MaxRank);
      require(axes.size() == rank &&
                  std::set<size_t>(axes.begin(), axes.end()).size() == rank,
              "transpose requires a permutation of all axes");
      Shape stride, source = contiguous(first.shape);
      for (auto axis : axes) {
        shapeOut.push_back(first.shape[axis]);
        stride.push_back(source[axis]);
      }
      iteration = shapeOut;
      stage.strides.push_back(std::move(stride));
    } else if (op == "reduce" || op == "matmul") {
      stage.kernel = NodeID::parse(item.at("kernel").string());
      stage.order = item.at("order").string();
      if (op == "reduce") {
        fields(item, {"op", "args", "axis", "kernel", "order"});
        checkArity(stage, 1);
        auto axis = item.at("axis").unsignedInteger();
        require(axis < first.shape.size(), "invalid reduction axis");
        Shape stride = contiguous(first.shape);
        shapeOut = first.shape;
        auto length = shapeOut[axis], step = stride[axis];
        shapeOut.erase(shapeOut.begin() + axis);
        stride.erase(stride.begin() + axis);
        iteration = shapeOut;
        iteration.push_back(length);
        stride.push_back(step);
        stage.strides.push_back(std::move(stride));
      } else {
        fields(item, {"op", "args", "product", "kernel", "order"});
        checkArity(stage, 2);
        auto &other = plan.buffers.at(stage.args[1]);
        Shape a = first.shape, b = other.shape;
        require(a.size() >= 2 && b.size() >= 2,
                "matmul expects two matrices with optional batch axes");
        auto as = contiguous(a), bs = contiguous(b);
        auto inner = a.back(), k = b[b.size() - 2], m = a[a.size() - 2], n = b.back();
        require(!inner || !k || inner == k, "matmul has different contraction lengths");
        a.resize(a.size() - 2);
        b.resize(b.size() - 2);
        as.resize(a.size());
        bs.resize(b.size());
        shapeOut = broadcast(a, b);
        auto left = access(a, shapeOut, std::move(as)),
             right = access(b, shapeOut, std::move(bs));
        left.insert(left.end(), {inner, 0, 1});
        right.insert(right.end(), {0, 1, n});
        stage.strides = {std::move(left), std::move(right)};
        shapeOut.insert(shapeOut.end(), {m, n});
        iteration = shapeOut;
        iteration.push_back(inner ? inner : k);
        stage.product = NodeID::parse(item.at("product").string());
        output = application(*stage.product, {first.type, other.type});
      }
      require(application(*stage.kernel, {output, output}) == output,
              "reducer must preserve the element type");
    } else {
      throw Error("tensor", "unsupported tensor operation: " + op);
    }
    stage.lanes = volume(iteration, MaxValues);
    if (op == "map" || stage.product) {
      stage.calls = stage.lanes;
      stage.grids = grids(stage.lanes);
    }
    if (op == "reduce" || op == "matmul")
      reduction(stage, volume(shapeOut, MaxElements), iteration.back());
    plan.calls += stage.calls;
    plan.grids += stage.grids;
    require(plan.calls <= MaxCalls && plan.grids <= MaxGrids,
            "tensor dispatch budget exceeded");
    plan.stages.emplace_back(std::move(stage));
    append({output, std::move(shapeOut)});
  }

  Plan build(bool permitSymbols) {
    (void)kernels(declaration);
    auto &inputs = declaration.at("inputs").array();
    if (actual)
      require(actual->size() == inputs.size(), "tensor input count differs");
    plan.inputs = inputs.size();
    for (size_t i = 0; i < inputs.size(); ++i) {
      auto &input = inputs[i];
      fields(input, {"type", "shape"});
      append({element(input.at("type")),
              shape(input.at("shape"), actual ? &actual->at(i) : nullptr, true)});
    }
    for (auto &step : declaration.at("steps").array())
      lower(step);
    require(permitSymbols || !symbolic, "supply shapes for symbolic tensor dimensions");
    plan.outputs = indices(declaration.at("outputs"), plan.buffers.size(), MaxParameters);
    require(!plan.outputs.empty(), "expected at least one output");
    size_t count = 0;
    for (auto i : plan.outputs)
      count += plan.buffers[i].elements();
    require(count <= MaxOutputs, "tensor response exceeds 32768 elements");
    return std::move(plan);
  }
};
} // namespace

size_t Buffer::elements() const { return volume(shape, MaxElements); }

Value Plan::value() const {
  Array table, steps;
  for (auto &buffer : buffers)
    table.emplace_back(
        Object{{"type", buffer.type.value()}, {"shape", numbers(buffer.shape)}});
  for (auto &stage : stages) {
    Array strides;
    for (auto &stride : stage.strides)
      strides.emplace_back(numbers(stride));
    Object step{{"op", stage.op},
                {"args", numbers(stage.args)},
                {"iteration", numbers(stage.iteration)},
                {"strides", std::move(strides)},
                {"lanes", stage.lanes},
                {"calls", stage.calls},
                {"grids", stage.grids}};
    if (stage.kernel)
      step["kernel"] = stage.kernel->str();
    if (stage.product)
      step["product"] = stage.product->str();
    if (!stage.order.empty())
      step["order"] = stage.order;
    steps.emplace_back(std::move(step));
  }
  return Object{{"format", Layout},
                {"inputs", inputs},
                {"bindings", bindings},
                {"elements", elements},
                {"calls", calls},
                {"grids", grids},
                {"buffers", std::move(table)},
                {"steps", std::move(steps)},
                {"outputs", numbers(outputs)}};
}

std::set<NodeID> kernels(const Value &data) {
  fields(data, {"format", "inputs", "steps", "outputs"});
  require(data.at("format") == Format, "expected graphc.tensor/1");
  auto count = data.at("inputs").array().size();
  require(count && count <= MaxParameters, "expected 1..8 tensor inputs");
  auto &steps = data.at("steps").array();
  require(!steps.empty() && steps.size() <= MaxSteps, "expected 1..32 tensor steps");
  std::set<NodeID> ids;
  for (auto &step : steps)
    for (auto key : {"kernel", "product"})
      if (auto *id = step.find(key))
        ids.insert(NodeID::parse(id->string()));
  return ids;
}

void check(const Snapshot &snapshot, const Value &data) {
  Builder{data, nullptr, [&](NodeID kernel) { return readSignature(snapshot, kernel, true); }}
      .build(true);
}

Plan specialize(const Snapshot &snapshot, const Value &data, const Array &shapes) {
  return Builder{data, &shapes,
                 [&](NodeID kernel) { return readSignature(snapshot, kernel, true); }}
      .build(false);
}

void registerLayout(Engine &engine) {
  engine.define(
      "tensor_layout", GRAPHC_TENSOR_VERSION, Object{{"format", Layout}, {"tile", Tile}},
      [](Context &ctx, NodeID id, const Value &request) {
        auto node = ctx.read(id);
        require(node.kind == NodeKind::Environment, "expected a tensor environment");
        auto *shapes = request.find("shapes");
        return encode(Builder{node.payload, shapes ? &shapes->array() : nullptr,
                              [&](NodeID kernel) { return readSignature(ctx, kernel, true); }}
                          .build(false)
                          .value());
      });
}
} // namespace graphc::tensor
