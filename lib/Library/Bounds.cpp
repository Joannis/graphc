#include "Bounds.h"
#include "../Semantics/Ownership.h"
#include "graphc/Semantics/Storage.h"
#include <algorithm>
#include <bit>
#include <limits>
#include <ranges>
#include <set>

namespace graphc::library {
namespace {
using Kind = Type::Kind;
constexpr uint64_t Unknown = std::numeric_limits<uint64_t>::max();
constexpr uint64_t Limit = std::numeric_limits<int64_t>::max();

// n^power * log(n)^logs. Compare asymptotic upper bounds lexicographically.
// n bounds runtime sequence lengths, size arguments and trip counts, not
// individual integer magnitudes in ordinary arithmetic.
struct Order {
  unsigned power = 0, logs = 0;
  auto operator<=>(const Order &) const = default;
  bool known() const { return power < 1024 && logs < 1024; }
  Value value() const {
    if (!known())
      return Object{{"basis", "unknown"}};
    std::string label = "polynomial";
    if (power == 0 && logs == 0)
      label = "constant";
    if (power == 0 && logs == 1)
      label = "logarithmic";
    if (power == 1 && logs == 0)
      label = "linear";
    if (power == 1 && logs == 1)
      label = "n_log_n";
    if (power == 2 && logs == 0)
      label = "quadratic";
    if (power == 3 && logs == 0)
      label = "cubic";
    return Object{{"basis", "static_analysis"},
                  {"upper", label},
                  {"degree", power},
                  {"log_power", logs}};
  }
};
constexpr Order Unclassified{1024}, Linear{1};
Order combine(Order a, Order b) {
  Order sum{a.power + b.power, a.logs + b.logs};
  return sum.known() ? sum : Unclassified;
}

// The infinity sentinel is never published as a numeric upper bound.
// Saturating to a small runtime guard is safe only for that guarded count.
struct Bound {
  uint64_t upper = 0;
  Order order{};
  bool known() const { return upper <= Limit; }
  Value pack() const { return Array{upper, order.power, order.logs}; }
  static Bound read(const Value &encoded) {
    auto &parts = encoded.array();
    if (parts.size() != 3 || parts[1].unsignedInteger() > 1024 ||
        parts[2].unsignedInteger() > 1024)
      throw Error("resource", "invalid internal size summary");
    return {parts[0].unsignedInteger(),
            {unsigned(parts[1].unsignedInteger()), unsigned(parts[2].unsignedInteger())}};
  }
  Value describe(std::string_view scope = "invocation") const {
    if (!known())
      return Object{{"basis", "unknown"}};
    return Object{{"upper", upper}, {"scope", scope}, {"basis", "static_analysis"}};
  }
};
constexpr Bound Infinity{Unknown, Unclassified}, One{1};
Bound sum(Bound a, Bound b) {
  return {a.known() && b.known() && b.upper <= Limit - a.upper ? a.upper + b.upper : Unknown,
          std::max(a.order, b.order)};
}
Bound times(Bound a, Bound b) {
  if (!a.upper || !b.upper)
    return {};
  return {a.known() && b.known() && a.upper <= Limit / b.upper ? a.upper * b.upper : Unknown,
          combine(a.order, b.order)};
}
Bound maximum(Bound a, Bound b) {
  return {std::max(a.upper, b.upper), std::max(a.order, b.order)};
}
Bound capped(Bound x, uint64_t ceiling) {
  if (ceiling == 0)
    return {};
  return {std::min(x.upper, ceiling), x.order.known() ? x.order : Linear};
}
Bound fixed(uint64_t n) { return {n}; }
Bound variable(uint64_t n) { return {n, n ? Linear : Order{}}; }

// Live counts only NEW storage that may remain at the end of the expression.
// Previously live blocks are charged by their enclosing scope.
struct Cost {
  Bound steps, loops, calls, depth, output, allocations, peak, live, comparisons;
  Order bulk;
  static Cost opaque() {
    return {Infinity, Infinity, Infinity, Infinity, Infinity,
            Infinity, Infinity, Infinity, Infinity, Unclassified};
  }
  void sequence(const Cost &b) {
    steps = sum(steps, b.steps);
    loops = sum(loops, b.loops);
    calls = sum(calls, b.calls);
    depth = maximum(depth, b.depth);
    output = sum(output, b.output);
    allocations = sum(allocations, b.allocations);
    comparisons = sum(comparisons, b.comparisons);
    bulk = std::max(bulk, b.bulk);
    peak = maximum(peak, sum(live, b.peak));
    live = sum(live, b.live);
  }
  void choice(const Cost &b) {
    steps = maximum(steps, b.steps);
    loops = maximum(loops, b.loops);
    calls = maximum(calls, b.calls);
    depth = maximum(depth, b.depth);
    output = maximum(output, b.output);
    allocations = maximum(allocations, b.allocations);
    comparisons = maximum(comparisons, b.comparisons);
    bulk = std::max(bulk, b.bulk);
    peak = maximum(peak, b.peak);
    live = maximum(live, b.live);
  }
  void repeat(Bound n) {
    if (!n.upper) {
      *this = {};
      return;
    }
    steps = times(sum(steps, One), n);
    loops = times(sum(loops, One), n);
    calls = times(calls, n);
    output = times(output, n);
    allocations = times(allocations, n);
    comparisons = times(comparisons, n);
    bulk = combine(bulk, n.order);
    peak = sum(peak, times(live, {n.upper - 1, n.order}));
    live = times(live, n);
  }
  void allocate(Bound bytes) {
    allocations = sum(allocations, One);
    live = sum(live, bytes);
    peak = maximum(peak, live);
  }
  Order work() const { return std::max({steps.order, bulk, comparisons.order}); }

  Object resources(Bound imports = {}, Bound count = {}) const {
    auto total = sum(imports, peak);
    return {{"execution_steps", steps.describe()},
            {"loop_iterations", loops.describe()},
            {"calls", calls.describe()},
            {"call_depth", depth.describe()},
            {"output_bytes", output.describe()},
            {"comparisons", comparisons.describe()},
            {"allocations", sum(count, allocations).describe()},
            {"input_storage", imports.describe("argument_import")},
            {"temporary_memory", peak.describe("excluding_argument_import")},
            {"auxiliary_memory", total.describe()},
            {"complexity", work().value()},
            {"memory_complexity", total.order.value()}};
  }
};

Bound bytesFor(const Type &type, Bound capacity) {
  return sum(fixed(GC_DESCRIPTOR_BYTES),
             times(capacity, fixed(gc_cost(type.storageFormat()))));
}
Bound maxLength(const Type &type) {
  if (type.kind() == Kind::Array || type.sequence())
    return fixed(type.length());
  if (type.collection())
    return variable(type.storage().kind() == Kind::Text
                        ? MaxMemoryBytes
                        : MaxMemoryBytes / gc_cost(type.storageFormat()));
  return Infinity;
}

struct Shape {
  Bound number = Infinity, length = Infinity;
  const Expr *owner = nullptr;
  Value pack() const { return Array{number.pack(), length.pack()}; }
  static Shape read(const Value &fields) {
    auto &values = fields.array();
    if (values.size() != 2)
      throw Error("resource", "invalid abstract argument");
    return {Bound::read(values[0]), Bound::read(values[1])};
  }
  void join(const Shape &b) {
    length = maximum(length, b.length);
    number = maximum(number, b.number);
    if (owner != b.owner)
      owner = nullptr;
  }
};

struct Result {
  Shape shape;
  Cost cost;
  Value pack() const {
    return Array{shape.pack(),
                 cost.steps.pack(),
                 cost.loops.pack(),
                 cost.calls.pack(),
                 cost.depth.pack(),
                 cost.output.pack(),
                 cost.allocations.pack(),
                 cost.peak.pack(),
                 cost.live.pack(),
                 cost.comparisons.pack(),
                 Bound{0, cost.bulk}.pack()};
  }
  static Result read(const Value &data) {
    const auto &v = data.array();
    if (v.size() != 11)
      throw Error("resource", "invalid call summary");
    return {Shape::read(v[0]),
            {Bound::read(v[1]), Bound::read(v[2]), Bound::read(v[3]), Bound::read(v[4]),
             Bound::read(v[5]), Bound::read(v[6]), Bound::read(v[7]), Bound::read(v[8]),
             Bound::read(v[9]), Bound::read(v[10]).order}};
  }
};

// Only a direct lexical allocation has a known alias and an initially
// empty payload. Count all attempted insertions, including failed attempts,
// duplicates and writes later undone. Clear and drop can only reduce space.
struct Block {
  Bound added, reserve;
  bool repeating = false;

  Bound capacity(Bound initial, uint64_t guaranteed) const {
    auto cap = maximum(initial, reserve);
    if (added.upper <= guaranteed)
      return cap;
    // In gc_grow a non-exact resize from c to at least m only occurs when
    // c < m, and never exceeds max(m,2*c). Reserve uses the exact minimum.
    if (!added.known())
      return Infinity;
    return maximum(cap, maximum(added, times(fixed(2), {added.upper - 1, added.order})));
  }
};
using Blocks = std::map<const Expr *, Block>;

std::optional<uint64_t> constant(const Expr &expr) {
  auto *value = &expr;
  if (value->literal() && value->type == Type::I64)
    value = &value->inputs.front();
  if (value->op == Op::Integer && value->number >= 0)
    return uint64_t(value->number);
  return {};
}

// Retain the graph's argument and local numbering. A Shape supplies an
// upper bound only. No callee can assume its caller imported fresh inputs.
class Evaluator {
  Context &ctx;
  const Function &fn;
  std::vector<Shape> args, locals;
  Bound input;
  detail::Cleanup cleanup;
  Blocks blocks;
  Array *sites;
  bool mayGrow = false;

  Shape binding(const Expr &expr) {
    auto result = expr.op == Op::Argument ? args.at(expr.number)
                                          : locals.at(locals.size() - 1 - expr.number);
    if (result.owner) {
      auto &b = blocks.at(result.owner);
      result.length = b.repeating ? maxLength(expr.type) : b.added;
    } else if (mayGrow && (expr.type.owner() || expr.type.kind() == Kind::Mut))
      result.length = maxLength(expr.type);
    return result;
  }

  void merge(const Blocks &other) {
    for (auto &[key, b] : blocks) {
      auto &second = other.at(key);
      b.added = maximum(b.added, second.added);
      b.reserve = maximum(b.reserve, second.reserve);
    }
  }

  Result branch(const Expr &expr) {
    auto condition = visit(expr.inputs[0]);
    auto before = blocks;
    auto yes = visit(expr.inputs[1]);
    before.swap(blocks);
    auto no = visit(expr.inputs[2]);
    merge(before);
    yes.cost.choice(no.cost);
    yes.shape.join(no.shape);
    condition.cost.sequence(yes.cost);
    return {yes.shape, condition.cost};
  }

  Result scope(const Expr &expr) {
    auto &source = expr.inputs[0];
    auto value = visit(source, source.op == Op::Allocate);
    bool attempt = expr.op == Op::TryAllocate;
    Blocks fallback;
    if (attempt)
      fallback = blocks;
    auto local = value.shape;
    // Handle a direct allocation in its lexical context. The allocation's
    // capacity expression already contributed its own cost. Delay charging
    // this block until the maximum growth over the scope is known.
    bool tracked = source.op == Op::Allocate;
    if (tracked) {
      local = {Infinity, {}, &expr};
      blocks.emplace(&expr, Block{});
    }
    locals.push_back(local);
    auto body = visit(expr.inputs[1]);
    locals.pop_back();
    if (tracked) {
      auto block = blocks.extract(&expr).mapped();
      auto capacity =
          block.capacity(value.shape.number, constant(source.inputs[0]).value_or(0));
      Cost allocation;
      allocation.allocate(bytesFor(source.type, capacity));
      allocation.sequence(body.cost);
      if (cleanup.locals.contains(&expr))
        allocation.live = body.cost.live;
      body.cost = allocation;
      if (body.shape.owner == &expr)
        body.shape.owner = nullptr;
    }
    if (attempt) {
      blocks.swap(fallback);
      auto no = visit(expr.inputs[2]);
      merge(fallback);
      body.cost.choice(no.cost);
      body.shape.join(no.shape);
    }
    value.cost.sequence(body.cost);
    return {body.shape, value.cost};
  }

  Result loop(const Expr &expr) {
    bool each = expr.op == Op::Each;
    auto first = visit(expr.inputs[0]);
    auto n = each ? capped(first.shape.length, MaxIterations)
                  : capped(first.shape.number, expr.number);
    auto initial = visit(expr.inputs[1]);
    first.cost.sequence(initial.cost);
    if (!n.upper)
      return {initial.shape, first.cost};
    // An iteration may see the effects of any previous prefix. Analyze
    // additions relative to that prefix, never using the first trip's
    // lengths or accumulator as a universal invariant.
    auto outer = blocks;
    for (auto &[key, b] : blocks)
      b = {{}, {}, true};
    auto base = locals.size();
    locals.push_back({{n.upper - 1, n.order}});
    if (each)
      locals.emplace_back();
    locals.push_back({Infinity, maxLength(expr.type)});
    Bound increment = Infinity;
    auto body = visit(expr.inputs[2], false, &increment);
    // For next = accumulator + delta, a nonnegative per-trip bound
    // established with an unconstrained accumulator covers every prefix.
    // Unknown or overflowing arithmetic cannot justify a capacity.
    if (increment.known())
      body.shape.number = sum(initial.shape.number, times(n, increment));
    locals.resize(base);
    for (auto &[key, b] : outer) {
      b.added = sum(b.added, times(n, blocks.at(key).added));
      b.reserve = maximum(b.reserve, blocks.at(key).reserve);
    }
    blocks = std::move(outer);
    body.cost.repeat(n);
    first.cost.sequence(body.cost);
    initial.shape.join(body.shape);
    return {initial.shape, first.cost};
  }

  Result call(const Expr &expr, const std::vector<Shape> &actuals) {
    Array arguments;
    for (size_t i = 0; i < actuals.size(); ++i) {
      arguments.emplace_back(actuals[i].pack());
      if (expr.inputs[i].type.kind() == Kind::Mut && actuals[i].owner) {
        auto &b = blocks.at(actuals[i].owner);
        b.added = b.reserve = Infinity;
      }
    }
    auto data =
        ctx.query("resource_summary", expr.target, Array{input.pack(), std::move(arguments)});
    auto result = Result::read(decode(data));
    // Record the callee body once per syntactic call in a planned entry.
    // It receives values already in the worker, with the caller's bounds.
    if (sites && sites->size() < 8)
      sites->emplace_back(
          Object{{"subject", expr.target.str()}, {"resources", result.cost.resources()}});
    result.cost.calls = sum(result.cost.calls, One);
    return result;
  }

  Result strict(const Expr &expr, bool defer, Bound *increment) {
    Cost cost;
    std::vector<Shape> operands;
    for (auto &child : expr.inputs) {
      auto arg = visit(child);
      cost.sequence(arg.cost);
      operands.emplace_back(arg.shape);
    }
    Shape value{Infinity, maxLength(expr.type)};
    auto growth = [&](Bound count, bool reserve = false) {
      if (auto *owner = operands[0].owner) {
        auto &b = blocks.at(owner);
        if (reserve)
          b.reserve = maximum(b.reserve, count);
        else
          b.added = sum(b.added, count);
      } else {
        // A caller-owned block can have spare capacity or may be aliased
        // through a nested path. No fresh-allocation model applies.
        cost.peak = cost.live = Infinity;
      }
    };
    switch (expr.op) {
    case Op::Argument:
    case Op::Local:
      value = binding(expr);
      break;
    case Op::Integer:
    case Op::Constant:
    case Op::Literal:
      if (auto n = constant(expr))
        value.number = fixed(*n);
      break;
    case Op::InputLength:
      value.number = input;
      break;
    case Op::InputView:
      value.length = input;
      break;
    case Op::NodeCount:
      value.number = fixed(expr.inputs[0].type.nodeCapacity());
      break;
    case Op::Length:
      value.number = operands[0].length;
      break;
    case Op::Range:
      value.length = operands[1].number;
      break;
    case Op::Slice:
      if (operands[2].number.upper < operands[0].length.upper)
        value.length = operands[2].number;
      else
        value.length = operands[0].length;
      break;
    case Op::Borrow:
    case Op::Move:
      value.length = operands[0].length;
      break;
    case Op::Assert:
      value = operands[1];
      break;
    case Op::Add:
    case Op::Mul:
      if (increment && expr.op == Op::Add && expr.type == Type::I64) {
        for (size_t i = 0; i < 2; ++i)
          if (expr.inputs[i].op == Op::Local && expr.inputs[i].number == 0)
            *increment = operands[1 - i].number;
      }
      if (expr.type == Type::I64 && operands[0].number.known() && operands[1].number.known())
        value.number = expr.op == Op::Add ? sum(operands[0].number, operands[1].number)
                                          : times(operands[0].number, operands[1].number);
      break;
    case Op::Div:
      if (expr.type == Type::I64 && operands[0].number.known())
        if (auto divisor = constant(expr.inputs[1]); divisor && *divisor)
          value.number = {operands[0].number.upper / *divisor, operands[0].number.order};
      break;
    case Op::BitAnd:
      if (expr.type == Type::I64)
        for (auto &item : operands)
          if (item.number.known() && item.number.upper < value.number.upper)
            value.number = item.number;
      break;
    case Op::Eq:
    case Op::Ne:
    case Op::Lt:
    case Op::Le:
    case Op::Gt:
    case Op::Ge:
      cost.comparisons = sum(cost.comparisons, One);
      break;
    case Op::Emit:
      cost.output = sum(cost.output, One);
      break;
    case Op::EmitText:
      value.number = fixed(expr.text->size());
      cost.output = sum(cost.output, value.number);
      break;
    case Op::EmitBytes: {
      auto count = operands[0].length;
      if (expr.inputs[0].type.storage().kind() == Kind::Text)
        count = times(count, fixed(4));
      cost.output = sum(cost.output, count);
      cost.bulk = std::max(cost.bulk, count.order);
      break;
    }
    case Op::TextLiteral:
    case Op::BytesLiteral:
      // UTF-8 byte length bounds the number of decoded scalars.
      value.length = fixed(expr.text->size());
      cost.allocate(bytesFor(expr.type, value.length));
      break;
    case Op::Allocate:
      value.number = operands[0].number;
      value.length = {};
      if (!defer)
        cost.allocate(bytesFor(expr.type, value.number));
      if (gc_keys(expr.type.storageFormat()))
        cost.bulk = std::max(cost.bulk, value.number.order);
      break;
    case Op::Base64Encode:
    case Op::Base64Decode:
      value.length = expr.op == Op::Base64Encode
                         ? sum(times(operands[0].length, fixed(2)), fixed(4))
                         : operands[0].length;
      cost.allocate(bytesFor(expr.type, value.length));
      cost.bulk = std::max(cost.bulk, operands[0].length.order);
      break;
    case Op::Base64DecodeInto:
      growth(operands[1].length);
      cost.bulk = std::max(cost.bulk, operands[1].length.order);
      break;
    case Op::Utf8:
      value.length = operands[0].length;
      cost.allocate(bytesFor(expr.type, value.length));
      cost.bulk = std::max(cost.bulk, value.length.order);
      break;
    case Op::Record:
      if (expr.type.boxed())
        cost.allocate(bytesFor(expr.type, One));
      break;
    case Op::Insert:
    case Op::TryInsert:
      cost.bulk = Unclassified;
      [[fallthrough]];
    case Op::Push:
    case Op::TryPush:
      growth(One);
      break;
    case Op::Extend:
    case Op::TryExtend:
      cost.bulk = std::max(cost.bulk, operands[1].length.order);
      growth(operands[1].length);
      break;
    case Op::Reserve:
    case Op::TryReserve:
      growth(operands[1].number, true);
      cost.bulk = Unclassified;
      break;
    case Op::Sort:
    case Op::SortBy: {
      auto n = operands[0].length;
      auto &type = expr.inputs[0].type;
      // At most n/2 heap construction sifts and n-1 extraction sifts.
      // Each descends floor(log2(n)) levels with up to two comparisons.
      if (n.upper > 1) {
        Bound log{uint64_t(std::bit_width(n.upper) - 1),
                  n.order == Order{} ? Order{} : Order{0, 1}};
        cost.comparisons = sum(cost.comparisons, times(times(n, fixed(3)), log));
      }
      if (type.nested() || gc_keys(type.storageFormat()))
        cost.bulk = Unclassified;
      break;
    }
    case Op::Contains:
    case Op::Remove:
    case Op::Get:
    case Op::GetOr:
      cost.bulk = Unclassified;
      break;
    case Op::External:
      cost = Cost::opaque();
      break;
    case Op::Call: {
      auto child = call(expr, operands);
      value = child.shape;
      cost.sequence(child.cost);
      break;
    }
    default:
      break;
    }
    return {value, cost};
  }

  Result visit(const Expr &expr, bool defer = false, Bound *increment = nullptr) {
    Result result;
    switch (expr.op) {
    case Op::Let:
    case Op::Mut:
    case Op::TryAllocate:
      result = scope(expr);
      break;
    case Op::If:
      result = branch(expr);
      break;
    case Op::Fold:
    case Op::Each:
      result = loop(expr);
      break;
    default:
      result = strict(expr, defer, increment);
    }
    result.cost.steps = sum(result.cost.steps, One);
    return result;
  }

public:
  Evaluator(Context &ctx, const Function &fn, const Value &request, Array *sites = nullptr)
      : ctx(ctx), fn(fn), cleanup(detail::checkOwnership(fn)), sites(sites) {
    if (request.array().size() != 2 ||
        request.array()[1].array().size() != fn.sig.parameters.size())
      throw Error("resource", "invalid call assumptions");
    input = Bound::read(request.array()[0]);
    for (auto &shape : request.array()[1].array())
      args.emplace_back(Shape::read(shape));
    auto scan = [&](auto &self, const Expr &e) -> void {
      if (e.op == Op::Push || e.op == Op::TryPush || e.op == Op::Extend ||
          e.op == Op::TryExtend || e.op == Op::Base64DecodeInto || e.op == Op::Insert ||
          e.op == Op::TryInsert ||
          (e.op == Op::Call && std::ranges::any_of(e.inputs, [](const Expr &input) {
             return input.type.kind() == Kind::Mut;
           })))
        mayGrow = true;
      for (auto &child : e.inputs)
        self(self, child);
    };
    scan(scan, fn.body);
  }

  Result run() {
    auto result = visit(fn.body);
    result.cost.depth = sum(result.cost.depth, One);
    // No new storage can escape a call through inline results and read-only
    // arguments. Returning an owner or mutating a caller retains the upper bound.
    if (!fn.sig.result.owner() && std::ranges::none_of(fn.sig.parameters, [](const Type &t) {
          return t.kind() == Kind::Mut;
        }))
      result.cost.live = {};
    return result;
  }
};

// Bound the expanded tree, not just the set of unique callees. This keeps
// cache-disabled analysis bounded even for a graph of doubling call counts.
struct Budget {
  Context &ctx;
  std::set<NodeID> active{};
  size_t functions = 4096, operations = 262144;
  std::string failure{};

  bool check(const Expr &expr, unsigned depth) {
    if (depth > 192 || !operations) {
      failure = "analysis_limit";
      return false;
    }
    --operations;
    if (expr.op == Op::Call) {
      if (active.contains(expr.target)) {
        failure = "recursive_call_graph";
        return false;
      }
      if (!functions || active.size() >= 64) {
        failure = "analysis_limit";
        return false;
      }
      --functions;
      active.insert(expr.target);
      auto child = Function::deserialize(ctx.query("type_check", expr.target));
      if (!check(child.body, depth + 1))
        return false;
      active.erase(expr.target);
    }
    for (auto &child : expr.inputs)
      if (!check(child, depth + 1))
        return false;
    return true;
  }
};

Value domain(const Value &sizes, const Signature *sig) {
  Value result = true;
  auto guard = [&](Value clause) {
    if (result == true)
      result = std::move(clause);
    else
      result = Array{"and", std::move(result), std::move(clause)};
  };
  if (sizes.object().empty())
    throw Error("sizes", "expected an argument or input size bound");
  for (auto &[key, limit] : sizes.object()) {
    if (key == "input_bytes") {
      if (limit.unsignedInteger() > MaxInputBytes || (sig && !sig->effects.input))
        throw Error("sizes", "input_bytes requires bounded input and the input effect");
      guard(Array{"le", Array{"input_length"}, limit});
      continue;
    }
    if (key != "arguments")
      throw Error("sizes", "unknown size dimension: " + key);
    auto &items = limit.array();
    if (items.size() > MaxParameters || (sig && items.size() != sig->parameters.size()))
      throw Error("sizes", "expected one size or null per parameter");
    for (size_t i = 0; i < items.size(); ++i) {
      auto &n = items[i];
      if (n.isNull())
        continue;
      if (n.unsignedInteger() > uint64_t(MaxIterations))
        throw Error("sizes", "size exceeds the graph iteration limit");
      if (!sig)
        continue;
      auto &t = sig->parameters[i];
      Value arg = Array{"arg", i};
      if (t == Type::I64) {
        guard(Array{"ge", arg, 0});
        guard(Array{"le", arg, n});
      } else if ((t.collection() && !t.nested()) || t.sequence() || t.kind() == Kind::Array) {
        if (t.kind() == Kind::Array && n.unsignedInteger() < t.length())
          throw Error("sizes", "fixed array cannot satisfy size bound");
        guard(Array{"le", Array{"length", arg}, n});
      } else {
        throw Error("sizes", "a size requires i64 or a flat collection");
      }
    }
  }
  if (sig && result == true)
    throw Error("sizes", "expected at least one size bound");
  return result;
}

std::string summarize(Context &ctx, NodeID id, const Value &sizes) {
  auto fn = Function::deserialize(ctx.query("type_check", id));
  if (!sizes.isNull())
    (void)domain(sizes, &fn.sig);
  auto *args = sizes.isNull() ? nullptr : sizes.find("arguments");
  auto *bytes = sizes.isNull() ? nullptr : sizes.find("input_bytes");
  auto input = variable(bytes ? bytes->unsignedInteger() : MaxInputBytes);
  Array parameters;
  Bound imports, count;
  for (size_t i = 0; i < fn.sig.parameters.size(); ++i) {
    auto &type = fn.sig.parameters[i];
    Shape arg{Infinity, maxLength(type)};
    if (type.collection())
      arg.length = variable(MaxCollectionBytes / gc_stride(type.storageFormat()));
    if (args && !args->array()[i].isNull()) {
      auto limit = args->array()[i].unsignedInteger();
      if (type == Type::I64)
        arg.number = variable(limit);
      else if (limit < arg.length.upper)
        arg.length = variable(limit);
    }
    if (type.collection()) {
      if (type.nested()) {
        imports = count = Infinity;
      } else {
        count = sum(count, One);
        imports = sum(imports, bytesFor(type, arg.length));
      }
    }
    parameters.emplace_back(arg.pack());
  }

  Budget budget{ctx, {id}};
  auto cost = Cost::opaque();
  Array sites;
  // A speculative job may run even when the serial expansion returns
  // early. Sequential resource bounds do not describe the scheduler.
  if (fn.taskGroup)
    budget.failure = "task_group";
  else if (budget.check(fn.body, 0)) {
    Evaluator evaluator(ctx, fn, Array{input.pack(), std::move(parameters)}, &sites);
    cost = evaluator.run().cost;
  }
  Object report{{"resources", cost.resources(imports, count)}, {"sites", std::move(sites)}};
  if (!budget.failure.empty())
    report["unresolved"] = budget.failure;
  return encode(report);
}
} // namespace

Value sizeGuard(const Signature &sig, const Value &sizes) { return domain(sizes, &sig); }
void validateSizes(const Value &sizes) { (void)domain(sizes, nullptr); }

void registerBounds(Engine &engine) {
  Object env{{"model", BoundModel},
             {"semantics", SemanticsVersion},
             {"iterations", MaxIterations},
             {"memory", MaxMemoryBytes},
             {"transfer", MaxCollectionBytes},
             {"input", MaxInputBytes}};
  engine.define("resource_summary", GRAPHC_BOUNDS_VERSION, env,
                [](Context &ctx, NodeID id, const Value &params) {
                  auto fn = Function::deserialize(ctx.query("type_check", id));
                  return encode(Evaluator(ctx, fn, params).run().pack());
                });
  engine.define("library_bounds", GRAPHC_BOUNDS_VERSION, env, summarize);
}

Analysis analyze(Engine &engine, NodeID root, const Value &request) {
  auto *sizes = request.find("sizes");
  auto result = engine.run("library_bounds", root, sizes ? *sizes : Value{});
  auto report = decode(result.bytes);
  auto key =
      hash("library/bounds/1", encode(Array{result.identity.hex(), result.inputs.hex()}));
  Object pin{{"model", BoundModel},
             {"subject", root.str()},
             {"key", key.hex()},
             {"artifact", result.output.hex()}};
  if (auto *failure = report.find("unresolved"))
    pin["unresolved"] = *failure;
  return {report.at("resources").object(), std::move(pin), report.at("sites").array()};
}

std::string_view metric(std::string_view key) {
  if (key.starts_with("maximum_"))
    key.remove_prefix(8);
  if (key.starts_with("max_"))
    key.remove_prefix(4);
  if (key == "auxiliary_memory_bytes")
    return "auxiliary_memory";
  if (key == "temporary_memory_bytes")
    return "temporary_memory";
  if (key == "input_storage_bytes")
    return "input_storage";
  if (key == "time_complexity")
    return "complexity";
  if (key == "space_complexity")
    return "memory_complexity";
  if (key == "stack_bytes")
    return "stack";
  if (key == "latency_ns")
    return "latency";
  if (key == "energy_nj")
    return "energy";
  return key;
}

bool aggregateMetric(std::string_view key) {
  auto name = metric(key);
  return name == "execution_steps" || name == "loop_iterations" || name == "calls" ||
         name == "call_depth" || name == "allocations" || name == "output_bytes" ||
         name == "comparisons" || name == "auxiliary_memory" || name == "temporary_memory" ||
         name == "input_storage" || name == "complexity" || name == "memory_complexity";
}

namespace {
std::string_view evidenceMetric(std::string_view name) {
  if (name == "memory_analysis")
    return "auxiliary_memory";
  if (name == "execution_analysis")
    return "execution_steps";
  if (name == "complexity_analysis")
    return "complexity";
  if (name == "resource_analysis")
    return "all";
  return {};
}
Order parseOrder(const Value &value) {
  if (value == "constant")
    return {};
  if (value == "logarithmic")
    return {0, 1};
  if (value == "linear")
    return {1, 0};
  if (value == "n_log_n")
    return {1, 1};
  if (value == "quadratic")
    return {2, 0};
  if (value == "cubic")
    return {3, 0};
  if (std::holds_alternative<Object>(value.data) && value.object().size() == 2) {
    auto power = value.at("degree").unsignedInteger();
    auto logs = value.at("log_power").unsignedInteger();
    if (power < 1024 && logs < 1024)
      return {unsigned(power), unsigned(logs)};
  }
  throw Error("resource", "expected a complexity class or bounded degree and log_power");
}
Order getOrder(const Value &value) {
  return {unsigned(value.at("degree").unsignedInteger()),
          unsigned(value.at("log_power").unsignedInteger())};
}
} // namespace

bool boundEvidence(std::string_view name) { return !evidenceMetric(name).empty(); }

int64_t costRank(const Value &value) {
  if (value.find("degree")) {
    auto order = getOrder(value);
    return order.power * 1024 + order.logs;
  }
  return value.at("upper").integer();
}

bool needsBounds(const Value &request) {
  if (request.find("sizes"))
    return true;
  if (auto *limits = request.find("constraints"))
    for (auto &[key, limit] : limits->object())
      if (aggregateMetric(key))
        return true;
  if (auto *objectives = request.find("objectives"))
    for (auto &obj : objectives->array())
      if (obj.string().starts_with("minimize_") &&
          aggregateMetric(std::string_view(obj.string()).substr(9)))
        return true;
  if (auto *evidence = request.find("evidence"))
    for (auto &method : evidence->array())
      if (boundEvidence(method.string()))
        return true;
  if (auto *steps = request.find("steps"))
    for (auto &step : steps->array())
      if (needsBounds(step))
        return true;
  return false;
}

Object checkBounds(const Object &resources, const Value &request) {
  auto unknown = [](std::string_view name) {
    return Object{
        {"code", "resource_bound_unknown"}, {"detail", name}, {"status", "unknown"}};
  };
  if (auto *limits = request.find("constraints")) {
    for (auto &[key, wanted] : limits->object()) {
      if (!aggregateMetric(key))
        continue;
      auto name = metric(key);
      const auto &item = resources.at(std::string(name));
      bool complexity = name == "complexity" || name == "memory_complexity";
      Order threshold;
      if (complexity)
        threshold = parseOrder(wanted);
      else if (wanted.integer() < 0)
        throw Error("range", "expected nonnegative resource bound");
      auto *upper = item.find("upper");
      if (!upper)
        return unknown(key);
      if (complexity ? getOrder(item) > threshold : upper->integer() > wanted.integer())
        return {{"code", "resource_bound_exceeded"},
                {"status", "incompatible"},
                {"detail", Object{{"resource", key},
                                  {"upper", complexity ? item : *upper},
                                  {"maximum", wanted}}}};
    }
  }
  if (auto *evidence = request.find("evidence")) {
    for (auto &method : evidence->array()) {
      auto name = evidenceMetric(method.string());
      if (name == "all") {
        for (auto &[key, value] : resources)
          if (aggregateMetric(key) && !value.find("upper"))
            return unknown(key);
      } else if (!name.empty() && !resources.at(std::string(name)).find("upper")) {
        return unknown(name);
      }
    }
  }
  return {};
}

Object Analysis::checkPlan(const Value &request) const {
  auto failure = checkBounds(resources, request);
  if (!failure.empty() || !request.find("steps"))
    return failure;
  const auto &steps = request.at("steps").array();
  for (size_t i = 0; i < steps.size(); ++i) {
    if (!needsBounds(steps[i]))
      continue;
    if (sites.size() != steps.size())
      return {{"code", "resource_bound_unknown"},
              {"status", "unknown"},
              {"detail", Object{{"step", i}}}};
    failure = checkBounds(sites[i].at("resources").object(), steps[i]);
    if (!failure.empty()) {
      auto &why = failure.at("detail");
      if (auto *data = std::get_if<Object>(&why.data))
        (*data)["step"] = i;
      else
        why = Object{{"step", i}, {"resource", why}};
      return failure;
    }
  }
  return {};
}
} // namespace graphc::library
