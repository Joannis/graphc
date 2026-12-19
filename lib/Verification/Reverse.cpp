#include "ClosedProgram.h"
#include "Differentiation.h"
#include <algorithm>
#include <deque>
#include <limits>

namespace graphc::detail {
namespace {
using Kind = Type::Kind;
using Slot = size_t;
using Product = std::vector<Slot>;
constexpr Slot None = std::numeric_limits<Slot>::max();

void require(bool condition, std::string message) {
  if (!condition)
    throw Error("differentiation", std::move(message));
}

// The tape is a compile-time object. Only scalar operations and local
// bindings are emitted. Products use the same lane and field order as the
// checked function. No tape storage or callbacks escape to the runtime.
struct Step {
  Type type;
  Op op;
  Product operands;
  Slot guard = None;
  Value atom;
  bool active = false;
  std::optional<int64_t> integer;
};
struct Frame {
  std::vector<Product> args, locals;
};

Value literal(const Type &type, Value value) {
  return Array{"literal", type.value(), std::move(value)};
}
Value zero(const Type &type) {
  if (type == Type::Bool)
    return false;
  return literal(type, type.kind() == Kind::Float ? Value(0.0) : Value(0));
}
void productType(const Type &type) {
  require(!type.indirect() &&
              (type.scalar() || type.kind() == Kind::Array || type.kind() == Kind::Record),
          "expected scalars, fixed arrays or inline records");
}
template <typename F> void leaves(const Type &type, Value value, F &apply) {
  productType(type);
  if (type.scalar()) {
    apply(type, std::move(value));
    return;
  }
  for (size_t i = 0; i < type.length(); ++i) {
    auto part = type.kind() == Kind::Array ? Array{"at", value, i}
                                           : Array{"field", value, type.labels().at(i)};
    leaves(type.part(i), std::move(part), apply);
  }
}
Product member(const Type &type, const Product &value, size_t i) {
  auto start = type.offset(i);
  return Product(value.begin() + start, value.begin() + start + type.part(i).width());
}
void append(Product &out, const Product &items) {
  out.insert(out.end(), items.begin(), items.end());
}

struct Tape {
  const Program &program;
  std::deque<Step> code;
  size_t depth = 0, expanded = 0, primal = 0;
  Product sensitivities{};

  Slot save(Step step) {
    require(code.size() < 4096, "reverse tape exceeds 4096 scalar entries");
    code.push_back(std::move(step));
    return code.size() - 1;
  }
  Slot constant(const Type &type, Value value) {
    auto n = type == Type::I64 ? std::optional<int64_t>(value.integer()) : std::nullopt;
    return save({type, Op::Literal, {}, None, literal(type, value), false, n});
  }
  Slot number(const Type &type, double value) { return constant(type, value); }
  Slot emit(Op op, const Type &type, Product operands, Slot guard = None) {
    bool active = type.kind() == Kind::Float &&
                  std::ranges::any_of(operands, [&](Slot i) { return code.at(i).active; });
    return save({type, op, std::move(operands), guard, {}, active, {}});
  }
  Product parameter(const Type &type, size_t i, bool seed = false) {
    Product out;
    auto leaf = [&](const Type &scalar, Value source) {
      auto floating = scalar.kind() == Kind::Float;
      require(!seed || floating, "vjp requires an entirely floating output");
      out.push_back(
          save({scalar, Op::Argument, {}, None, std::move(source), floating && !seed, {}}));
    };
    leaves(type, Array{"arg", i}, leaf);
    return out;
  }
  Slot condition(Slot parent, Slot when) {
    return parent == None ? when : emit(Op::And, Type::Bool, {parent, when});
  }
  Product select(Slot predicate, const Product &yes, const Product &no) {
    require(yes.size() == no.size(), "mismatched branches in reverse tape");
    Product result;
    for (size_t i = 0; i < yes.size(); ++i) {
      if (yes[i] == no[i])
        result.push_back(yes[i]);
      else
        result.push_back(emit(Op::If, code.at(yes[i]).type, {predicate, yes[i], no[i]}));
    }
    return result;
  }

  Product access(const Expr &expr, Frame &frame, Slot guard) {
    auto &type = expr.inputs[0].type;
    auto array = lower(expr.inputs[0], frame, guard);
    if (expr.op == Op::Length)
      return {constant(Type::I64, type.length())};
    auto index = lower(expr.inputs[1], frame, guard).at(0);
    auto fixed = code.at(index).integer;
    if (fixed && (*fixed < 0 || size_t(*fixed) >= type.length()))
      fixed.reset();
    Product value;
    if (expr.op == Op::Put)
      value = lower(expr.inputs[2], frame, guard);
    if (fixed) {
      if (expr.op == Op::At)
        return member(type, array, *fixed);
      std::copy(value.begin(), value.end(), array.begin() + type.offset(*fixed));
      return array;
    }
    auto low = emit(Op::Ge, Type::Bool, {index, constant(Type::I64, 0)});
    auto high = emit(Op::Lt, Type::Bool, {index, constant(Type::I64, type.length())});
    auto inRange = emit(Op::And, Type::Bool, {low, high});
    // Preserve the actual bounds guard (as distinct from an assertion).
    auto checked =
        emit(Op::If, Type::I64, {inRange, constant(Type::I64, 0), constant(Type::I64, 1)});
    emit(Op::At, Type::I64, {checked}, guard);
    Product output;
    for (size_t i = 0; i < type.length(); ++i) {
      auto old = member(type, array, i);
      if (expr.op == Op::At && i == 0) {
        output = old;
        continue;
      }
      auto match = emit(Op::Eq, Type::Bool, {index, constant(Type::I64, i)});
      if (expr.op == Op::At)
        output = select(match, old, output);
      else
        append(output, select(match, value, old));
    }
    return output;
  }

  Product lower(const Expr &expr, Frame &frame, Slot guard) {
    struct Exit {
      size_t &d;
      ~Exit() { --d; }
    } exit{depth};
    require(++depth <= 96 && ++expanded <= 32768,
            "expanded reverse program exceeds depth or work limit");
    productType(expr.type);
    auto child = [&](size_t i) { return lower(expr.inputs.at(i), frame, guard); };
    auto scalar = [&](size_t i) { return child(i).at(0); };
    auto n = size_t(expr.number);
    switch (expr.op) {
    case Op::Argument:
      return frame.args.at(n);
    case Op::Local:
      return frame.locals.at(frame.locals.size() - 1 - n);
    case Op::Integer:
      return {constant(Type::I64, expr.number)};
    case Op::Boolean:
      return {constant(Type::Bool, expr.number != 0)};
    case Op::Literal:
    case Op::Constant: {
      Product result;
      size_t lane = 0;
      auto leaf = [&](const Type &type, Value) {
        auto slot = expr.inputs.at(lane++).number;
        result.push_back(constant(type, type.expand({&slot, 1})));
      };
      leaves(expr.type, {}, leaf);
      return result;
    }
    case Op::Array:
    case Op::Record: {
      Product result;
      for (size_t i = 0; i < expr.inputs.size(); ++i)
        append(result, child(i));
      return result;
    }
    case Op::Field:
      return member(expr.inputs[0].type, child(0), n);
    case Op::With: {
      auto old = child(0);
      auto value = child(1);
      std::copy(value.begin(), value.end(), old.begin() + expr.type.offset(n));
      return old;
    }
    case Op::Length:
    case Op::At:
    case Op::Put:
      return access(expr, frame, guard);
    case Op::Let: {
      auto value = child(0);
      frame.locals.push_back(std::move(value));
      auto body = child(1);
      frame.locals.pop_back();
      return body;
    }
    case Op::Call: {
      Frame called;
      for (size_t i = 0; i < expr.inputs.size(); ++i)
        called.args.push_back(child(i));
      return lower(program.functions.at(expr.target).body, called, guard);
    }
    case Op::Assert: {
      auto test = scalar(0);
      emit(Op::Assert, Type::Bool, {test}, guard);
      return child(1);
    }
    case Op::If: {
      auto test = scalar(0);
      auto yes = lower(expr.inputs[1], frame, condition(guard, test));
      auto other = emit(Op::Not, Type::Bool, {test});
      auto no = lower(expr.inputs[2], frame, condition(guard, other));
      return select(test, yes, no);
    }
    case Op::Fold: {
      require(n <= MaxProofIterations, "reverse fold exceeds 64 unrolled steps");
      auto count = scalar(0);
      auto fixed = code.at(count).integer;
      if (fixed && (*fixed < 0 || size_t(*fixed) > n))
        fixed.reset();
      if (!fixed)
        emit(Op::Fold, Type::I64, {count, constant(Type::I64, expr.number)}, guard);
      auto state = child(1);
      for (size_t i = 0; i < (fixed ? size_t(*fixed) : n); ++i) {
        auto index = constant(Type::I64, i);
        auto active = fixed ? None : emit(Op::Lt, Type::Bool, {index, count});
        frame.locals.push_back({index});
        frame.locals.push_back(state);
        auto next = lower(expr.inputs[2], frame, fixed ? guard : condition(guard, active));
        frame.locals.resize(frame.locals.size() - 2);
        state = fixed ? std::move(next) : select(active, next, state);
      }
      return state;
    }
    case Op::Cast:
      require(expr.inputs[0].type.kind() != Kind::Float || expr.type.kind() == Kind::Float,
              "float to integer conversion is discontinuous");
      return {emit(expr.op, expr.type, {scalar(0)}, guard)};
    case Op::Not:
      return {emit(expr.op, expr.type, {scalar(0)}, guard)};
    default:
      require(((expr.op >= Op::Add && expr.op <= Op::Or) ||
               (expr.op >= Op::BitAnd && expr.op <= Op::AShr)) &&
                  expr.inputs.size() == 2 && expr.inputs[0].type.scalar(),
              "unsupported reverse operation: " + std::string(name(expr.op)));
      return {emit(expr.op, expr.type, {scalar(0), scalar(1)}, guard)};
    }
  }

  // Traverse each primal node exactly once in reverse topological order.
  // Contributions from all uses have accumulated before processing a node.
  void backward(const Product &outputs, const Product &seeds) {
    primal = code.size();
    sensitivities.resize(primal, None);
    auto contribute = [&](Slot i, Slot delta) {
      if (!code.at(i).active)
        return;
      auto &stored = sensitivities.at(i);
      stored = stored == None ? delta : emit(Op::Add, code[i].type, {stored, delta});
    };
    for (size_t i = 0; i < outputs.size(); ++i)
      contribute(outputs[i], seeds.at(i));
    for (size_t i = primal; i--;) {
      auto dy = sensitivities[i];
      auto &step = code[i];
      if (dy == None || step.op == Op::Argument)
        continue;
      auto &t = step.type;
      auto x = step.operands.at(0);
      if (step.op == Op::Cast) {
        contribute(x, emit(Op::Cast, code[x].type, {dy}, step.guard));
        continue;
      }
      auto y = step.operands.at(1);
      auto binary = [&](Op op, Slot a, Slot b) { return emit(op, t, {a, b}, step.guard); };
      auto minus = [&](Slot value) { return binary(Op::Sub, number(t, 0.0), value); };
      switch (step.op) {
      case Op::Add:
        contribute(x, dy);
        contribute(y, dy);
        break;
      case Op::Sub:
        contribute(x, dy);
        if (code[y].active)
          contribute(y, minus(dy));
        break;
      case Op::Mul:
        if (code[x].active)
          contribute(x, binary(Op::Mul, dy, y));
        if (code[y].active)
          contribute(y, binary(Op::Mul, dy, x));
        break;
      case Op::Div: {
        auto scaled = binary(Op::Div, dy, y);
        contribute(x, scaled);
        if (code[y].active)
          contribute(y, minus(binary(Op::Mul, scaled, i)));
        break;
      }
      case Op::If: {
        auto z = step.operands[2];
        auto empty = number(t, 0.0);
        if (code[y].active)
          contribute(y, emit(Op::If, t, {x, dy, empty}));
        if (code[z].active)
          contribute(z, emit(Op::If, t, {x, empty, dy}));
        break;
      }
      default:
        throw Error("differentiation", "unhandled active reverse operation");
      }
    }
  }
};

// Bind a maximal consecutive group of independent scalars in one local.
// The canonical field names preserve evaluation order, including all
// guard-only operations and unused strict operands.
struct Printer {
  const Tape &tape;
  struct Position {
    size_t layer, field;
  };
  std::vector<Position> locations;
  std::vector<Product> layers;
  static std::string label(size_t n) { return "v" + std::to_string(100 + n); }

  explicit Printer(const Tape &tape) : tape(tape), locations(tape.code.size(), {None, 0}) {
    for (Slot i = 0; i < tape.code.size(); ++i) {
      auto &step = tape.code[i];
      if (!step.atom.isNull())
        continue;
      auto pending = [&](Slot src) {
        return src != None && locations[src].layer != None &&
               locations[src].layer + 1 == layers.size();
      };
      if (layers.empty() || layers.back().size() == MaxSlots || pending(step.guard) ||
          std::ranges::any_of(step.operands, pending))
        layers.emplace_back();
      require(layers.size() <= MaxExpressionDepth,
              "reverse tape exceeds local nesting limit");
      locations[i] = {layers.size() - 1, layers.back().size()};
      layers.back().push_back(i);
    }
  }
  Value read(Slot ref, size_t depth) const {
    auto &step = tape.code.at(ref);
    if (!step.atom.isNull())
      return step.atom;
    auto [layer, field] = locations.at(ref);
    require(layer < depth, "invalid reverse binding");
    Value local = Array{"local", depth - layer - 1};
    if (layers[layer].size() == 1)
      return local;
    return Array{"field", std::move(local), label(field)};
  }
  Value operation(Slot i, size_t depth) const {
    auto &entry = tape.code[i];
    auto arg = [&](size_t k) { return read(entry.operands.at(k), depth); };
    Array expr{name(entry.op)};
    switch (entry.op) {
    case Op::Assert:
      expr = {name(entry.op), arg(0), true};
      break;
    case Op::At:
      expr = {"at", Array{"array", 0}, arg(0)};
      break;
    case Op::Fold:
      expr = {"fold", *tape.code.at(entry.operands.at(1)).integer, arg(0), 0,
              Array{"local", 0}};
      break;
    case Op::Cast:
      expr = {"cast", entry.type.value(), arg(0)};
      break;
    default:
      for (auto operand : entry.operands)
        expr.push_back(read(operand, depth));
    }
    if (entry.guard == None)
      return expr;
    return Array{"if", read(entry.guard, depth), std::move(expr), zero(entry.type)};
  }
  Value bind(Value result) const {
    for (size_t depth = layers.size(); depth--;) {
      auto &group = layers[depth];
      Value binding;
      if (group.size() == 1)
        binding = operation(group.front(), depth);
      else {
        Object fields;
        for (size_t i = 0; i < group.size(); ++i)
          fields.emplace(label(i), operation(group[i], depth));
        binding = Array{"record", std::move(fields)};
      }
      result = Array{"let", std::move(binding), std::move(result)};
    }
    return result;
  }

  using Output = std::pair<Type, Value>;
  std::optional<Output> product(const Type &type, const Product &slots, bool gradient) const {
    if (type.scalar()) {
      if (!gradient)
        return Output{type, read(slots.at(0), layers.size())};
      if (type.kind() != Kind::Float)
        return {};
      auto partial = tape.sensitivities.at(slots.at(0));
      return Output{type, partial == None ? zero(type) : read(partial, layers.size())};
    }
    if (type.kind() == Kind::Array) {
      Array result{"array"};
      Type element;
      for (size_t i = 0; i < type.length(); ++i) {
        auto child = product(type.part(i), member(type, slots, i), gradient);
        if (!child)
          return {};
        element = child->first;
        result.push_back(std::move(child->second));
      }
      return Output{Type::array(element, type.length()), std::move(result)};
    }
    require(type.kind() == Kind::Record, "unsupported reverse result");
    std::map<std::string, Type> fields;
    Object values;
    for (size_t i = 0; i < type.length(); ++i)
      if (auto child = product(type.part(i), member(type, slots, i), gradient)) {
        auto &key = type.labels().at(i);
        fields.emplace(key, child->first);
        values.emplace(key, std::move(child->second));
      }
    if (fields.empty())
      return {};
    return Output{Type::record(std::move(fields)), Array{"record", std::move(values)}};
  }
};

} // namespace

ReversePlan reversePlan(Context &ctx, NodeID id, bool vjp) try {
  auto program = closedProgram(ctx, id);
  require(program.functions.size() <= 64, "reverse call graph exceeds 64 functions");
  const auto &fn = program.functions.at(id);
  auto sig = fn.sig;
  require(vjp || sig.result.kind() == Kind::Float,
          "reverse requires a floating scalar output, or use vjp");
  require(!vjp || sig.parameters.size() < MaxParameters, "vjp needs an extra seed argument");
  Tape tape{program, {}};
  Frame frame;
  for (size_t i = 0; i < sig.parameters.size(); ++i)
    frame.args.push_back(tape.parameter(sig.parameters[i], i));
  auto outputs = tape.lower(fn.body, frame, None);
  Product seeds;
  if (vjp) {
    seeds = tape.parameter(sig.result, sig.parameters.size(), true);
    sig.parameters.push_back(sig.result);
  } else
    seeds.push_back(tape.number(sig.result, 1.0));
  tape.backward(outputs, seeds);

  Printer printer(tape);
  auto result = printer.product(sig.result, outputs, false);
  require(bool(result), "expected a nonempty floating output");
  Object values{{"value", std::move(result->second)}};
  std::map<std::string, Type> fields{{"value", sig.result}};
  for (size_t i = 0; i < frame.args.size(); ++i)
    if (auto grad = printer.product(sig.parameters[i], frame.args[i], true)) {
      auto key = "d" + std::to_string(i);
      fields.emplace(key, grad->first);
      values.emplace(key, std::move(grad->second));
    }
  require(fields.size() > 1, "reverse differentiation needs a floating input");
  sig.result = Type::record(std::move(fields));
  Object sources;
  for (auto &[key, body] : program.functions)
    sources.emplace(key.str(), Object{{"revision", ctx.read(key).revision.hex()}});
  auto body = printer.bind(Array{"record", std::move(values)});
  return {std::move(sig), std::move(body), std::move(sources),
          Object{{"primal_slots", tape.primal},
                 {"reverse_slots", tape.code.size() - tape.primal},
                 {"layers", printer.layers.size()}}};
} catch (const Error &error) {
  if (error.code == "unsupported")
    throw Error("differentiation", error.what(), id.str());
  throw;
}
} // namespace graphc::detail
