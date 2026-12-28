#include "../Query/Index.h"
#include "Body.h"
#include "Detached.h"
#include "Failures.h"
#include "Invariant.h"
#include "Layouts.h"
#include "Ownership.h"
#include "Sites.h"
#include "graphc/Semantics/Function.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Semantics/Tasks.h"
#include <algorithm>
#include <bit>

namespace graphc {
namespace {
using enum Type::Scalar;
void expect(bool condition, std::string message) {
  if (!condition)
    throw Error("type", std::move(message));
}
enum class Scope { Body, Precondition, Property, Postcondition, Invariant };
struct Checker {
  const Signature &sig;
  Context *ctx;
  Scope scope;
  Type::Resolver resolve{};
  std::map<NodeID, Signature> calls{};
  std::map<NodeID, Expr> constants{};
  size_t remaining = MaxExpressionOperations;
  std::vector<Type> locals{};
  size_t descriptors = MaxDescriptorCost, slots = MaxExpressionSlots;
  size_t textBytes = MaxStaticTextBytes;

  void charge(const Type &type) {
    if (type.descriptorCost() > descriptors)
      throw Error("limit", "expanded type descriptors exceed 4 MiB");
    descriptors -= type.descriptorCost();
  }
  void chargeCapabilities(const Signature &signature) {
    for (const auto &[name, cap] : signature.capabilities) {
      for (const auto &type : cap.parameters)
        charge(type);
      charge(cap.result);
    }
  }

  const Value *failed = nullptr;
  const detail::Bindings *bindings = nullptr;

  Expr root(const Value &v, const Type &type, std::string_view field) {
    try {
      auto expr = check(v, 0);
      expect(expr.type == type,
             field == "body" ? "return type mismatch" : "predicate must be boolean");
      return expr;
    } catch (const Error &error) {
      throw detail::located(error, field, v, failed ? *failed : v);
    }
  }

  Expr check(const Value &v, size_t depth) try {
    auto expr = infer(v, depth);
    size_t cost = expr.type.width();
    // A dynamic shift selects one candidate per payload slot at each
    // power-of-two step. Charge the network even if a later pass folds it.
    if (expr.op == Op::Concat || (expr.op == Op::Slice && !expr.type.indirect()))
      cost += (cost - 1) * std::bit_width(expr.type.length());
    if (expr.op == Op::Variant && expr.type.recursive()) {
      for (auto &field : expr.type.caseFields(expr.number))
        if (field.self())
          cost += expr.type.width() * (1 + std::bit_width(expr.type.nodeCapacity()));
    }
    if (expr.op == Op::CaseField && expr.type.recursive() && expr.inputs[0].type == expr.type)
      cost += expr.type.width() * (1 + expr.number % MaxSlots) *
              (1 + std::bit_width(expr.type.nodeCapacity()));
    if (cost > slots)
      throw Error("limit", "expression exceeds 32768 scalar slots");
    slots -= cost;
    charge(expr.type);
    return expr;
  } catch (const Error &) {
    if (!failed)
      failed = &v;
    throw;
  }

  static Expr literal(const Type &type, const Value &v, std::optional<NodeID> id = {}) {
    expect(!type.indirect(), "use alloc for owned storage, not an inline literal");
    auto values = type.flatten(v);
    auto lanes = type.slots();
    Expr expr{id ? Op::Constant : Op::Literal, type, 0, id.value_or(NodeID{})};
    for (size_t i = 0; i < lanes.size(); ++i)
      expr.inputs.emplace_back(lanes[i] == I64 ? Op::Integer : Op::Boolean, lanes[i],
                               values[i]);
    return expr;
  }

  Expr memory(Op op, const Array &a, size_t depth, std::optional<Expr> first = {});

  Expr infer(const Value &v, size_t depth) {
    if (depth > MaxExpressionDepth || !remaining)
      throw Error("limit", "expression exceeds depth 48 or 4096 operations");
    --remaining;
    if (const auto *n = std::get_if<int64_t>(&v.data))
      return {Op::Integer, I64, *n};
    if (const auto *b = std::get_if<bool>(&v.data))
      return {Op::Boolean, Bool, *b};
    if (std::holds_alternative<uint64_t>(v.data) || std::holds_alternative<double>(v.data))
      return literal(scalarType(v), v);
    const auto &a = v.array();
    if (a.empty())
      throw Error("operation", "empty operation");
    const auto &op = a[0].string();
    auto arity = [&](size_t n) {
      expect(a.size() == n + 1, "invalid operand count for " + op);
    };
    using Kind = Type::Kind;
    for (int i = static_cast<int>(Op::Allocate); i <= static_cast<int>(Op::MemoryPeak); ++i)
      if (op == name(static_cast<Op>(i)))
        return memory(static_cast<Op>(i), a, depth);
    for (auto codec : {Op::Base64Encode, Op::Base64Decode, Op::Base64DecodeInto})
      if (op == name(codec))
        return memory(codec, a, depth);
    if (op == "input_length" || op == "byte") {
      arity(op == "byte" ? 1 : 0);
      if (!sig.effects.input)
        throw Error("effects", op + " requires the input effect");
      if (op == "input_length")
        return {Op::InputLength, I64};
      auto index = check(a[1], depth + 1);
      expect(index.type == I64, "byte index must be i64");
      return {Op::Byte, I64, 0, {}, {std::move(index)}};
    }
    if (op == "emit_text" || op == "text_literal" || op == "bytes_literal") {
      arity(1);
      bool emit = op == "emit_text";
      if (emit && !sig.effects.output)
        throw Error("effects", "emit_text requires the output effect");
      if (!emit && !sig.effects.memory)
        throw Error("effects", op + " requires the memory effect");
      expect(ctx != nullptr && scope == Scope::Body,
             op + " is only valid in a function body");
      auto &bytes = a[1].string();
      if (bytes.size() > textBytes)
        throw Error("limit", "static text in one function exceeds 1 MiB");
      textBytes -= bytes.size();
      Expr expr = emit                   ? Expr{Op::EmitText, I64}
                  : op == "text_literal" ? Expr{Op::TextLiteral, Type::string()}
                                         : Expr{Op::BytesLiteral, Type::bytes()};
      expr.text = std::make_shared<const std::string>(bytes);
      return expr;
    }
    if (op == "emit" || op == "output_length" || op == "output_byte") {
      arity(op == "output_length" ? 0 : 1);
      if (!sig.effects.output)
        throw Error("effects", op + " requires the output effect");
      if (op == "emit")
        expect(ctx != nullptr, "emit is only valid in a function body");
      else
        expect(scope == Scope::Postcondition || scope == Scope::Property ||
                   scope == Scope::Invariant,
               op + " requires an output postcondition or loop invariant");
      if (op == "output_length")
        return {Op::OutputLength, I64};
      auto argument = check(a[1], depth + 1);
      expect(argument.type == I64, op + " requires i64");
      return {op == "emit" ? Op::Emit : Op::OutputByte, I64, 0, {}, {std::move(argument)}};
    }
    if (op == "literal") {
      arity(2);
      return literal(Type::parse(a[1], resolve), a[2]);
    }
    if (op == "cast") {
      arity(2);
      auto target = Type::parse(a[1], resolve);
      auto input = check(a[2], depth + 1);
      expect(target.numeric() && input.type.numeric(), "cast requires numeric types");
      return {Op::Cast, target, 0, {}, {std::move(input)}};
    }
    if (op == "const") {
      arity(1);
      expect(ctx || bindings, "const is only valid in a function body");
      auto id = NodeID::parse(a[1].string());
      if (auto it = constants.find(id); it != constants.end())
        return it->second;
      auto constant = ctx ? Constant::parse(decode(ctx->query("constant_value", id)))
                          : bindings->constant(id);
      return constants.emplace(id, literal(constant.type, constant.value, id)).first->second;
    }
    if (op == "array") {
      expect(a.size() >= 2 && a.size() <= MaxSlots + 1, "expected 1..64 array elements");
      std::vector<Expr> elements;
      for (size_t i = 1; i < a.size(); ++i) {
        elements.push_back(check(a[i], depth + 1));
        expect(elements.back().type == elements.front().type,
               "array elements must have one type");
      }
      return {Op::Array,
              Type::array(elements.front().type, elements.size()),
              0,
              {},
              std::move(elements)};
    }
    if (op == "vector" || op == "string") {
      size_t first = op == "vector" ? 3 : 2;
      expect(a.size() >= first, "missing " + op + " constructor arguments");
      auto capacity = a[first - 1].unsignedInteger();
      auto type = op == "vector" ? Type::vector(Type::parse(a[1], resolve), capacity)
                                 : Type::string(capacity);
      expect(a.size() - first <= capacity, op + " constructor exceeds capacity");
      Expr expr{op == "vector" ? Op::Vector : Op::String, type};
      for (size_t i = first; i < a.size(); ++i) {
        expr.inputs.push_back(check(a[i], depth + 1));
        expect(expr.inputs.back().type == type.part(0), op + " element type mismatch");
      }
      return expr;
    }
    if (op == "record") {
      arity(1);
      expect(a[1].object().size() <= MaxSlots, "too many record fields");
      std::map<std::string, Type> fields;
      std::vector<Expr> values;
      for (const auto &[field, expr] : a[1].object()) {
        values.push_back(check(expr, depth + 1));
        fields.emplace(field, values.back().type);
      }
      auto record = Type::record(std::move(fields));
      if (record.boxed() && (scope != Scope::Body || !sig.effects.memory))
        throw Error("effects",
                    "constructing an owned record requires memory in a function body");
      return {Op::Record, record, 0, {}, std::move(values)};
    }
    if (op == "length" || op == "at" || op == "put" || op == "capacity" || op == "append" ||
        op == "concat" || op == "slice") {
      arity(op == "length" || op == "capacity" ? 1 : op == "put" || op == "slice" ? 3 : 2);
      auto array = check(a[1], depth + 1);
      if (array.type.indirect()) {
        expect(op != "append" && op != "concat",
               "use push or extend on a mutable collection");
        auto tag = op == "length"     ? Op::Length
                   : op == "at"       ? Op::At
                   : op == "capacity" ? Op::Capacity
                   : op == "put"      ? Op::Put
                                      : Op::Slice;
        return memory(tag, a, depth, std::move(array));
      }
      if (op == "length" || op == "at" || op == "put")
        expect(array.type.kind() == Kind::Array || array.type.sequence(),
               "expected an array, vector or string");
      else
        expect(array.type.sequence(), "expected a vector or string");
      if (op == "length" || op == "capacity")
        return {op == "length" ? Op::Length : Op::Capacity,
                I64,
                static_cast<int64_t>(array.type.length()),
                {},
                {std::move(array)}};
      auto second = check(a[2], depth + 1);
      if (op == "append" || op == "concat") {
        if (op == "append")
          expect(second.type == array.type.part(0), "append element type mismatch");
        else
          expect(second.type.kind() == array.type.kind() &&
                     second.type.part(0) == array.type.part(0),
                 "concat requires two strings or two vectors of the same element type");
        return {op == "append" ? Op::Append : Op::Concat,
                array.type,
                0,
                {},
                {std::move(array), std::move(second)}};
      }
      expect(second.type == I64, "index must be i64");
      if (op == "at")
        return {Op::At, array.type.part(0), 0, {}, {std::move(array), std::move(second)}};
      auto value = check(a[3], depth + 1);
      if (op == "slice")
        expect(value.type == I64, "slice count must be i64");
      else
        expect(value.type == array.type.part(0), "replacement type mismatch");
      return {op == "slice" ? Op::Slice : Op::Put,
              array.type,
              0,
              {},
              {std::move(array), std::move(second), std::move(value)}};
    }
    if (op == "field" || op == "with") {
      arity(op == "field" ? 2 : 3);
      auto record = check(a[1], depth + 1);
      auto layout = record.type.storage();
      expect(layout.kind() == Kind::Record, "expected a record");
      auto index = static_cast<int64_t>(layout.index(a[2].string()));
      if (op == "field")
        return {Op::Field, layout.part(index).readType(), index, {}, {std::move(record)}};
      expect(!layout.boxed(), "use put_field on a mutable owned record");
      auto value = check(a[3], depth + 1);
      expect(value.type == record.type.part(index), "record replacement type mismatch");
      return {Op::With, record.type, index, {}, {std::move(record), std::move(value)}};
    }
    if (op == "variant") {
      arity(3);
      auto type = Type::parse(a[1], resolve);
      expect(type.kind() == Kind::Variant, "expected variant descriptor");
      auto tag = type.index(a[2].string());
      auto &fields = type.caseFields(tag);
      expect(a[3].object().size() == fields.size(), "wrong variant field count");
      Expr expr{Op::Variant, type, static_cast<int64_t>(tag)};
      for (auto &field : fields) {
        auto input = check(a[3].at(field.label), depth + 1);
        expect(input.type == (field.self() ? type : type.part(field.index)),
               "wrong type for variant field " + field.label);
        expr.inputs.push_back(std::move(input));
      }
      return expr;
    }
    if (op == "node_count") {
      arity(1);
      auto tree = check(a[1], depth + 1);
      expect(tree.type.recursive(), "node_count requires a recursive variant");
      return {Op::NodeCount, I64, 0, {}, {std::move(tree)}};
    }
    if (op == "case_index" || op == "is_case" || op == "case_field") {
      arity(op == "case_field" ? 3 : 2);
      auto value = check(a[1], depth + 1);
      auto type = value.type;
      expect(type.kind() == Kind::Variant, "expected a variant");
      if (op == "case_index") {
        auto &labels = type.labels();
        expect(a[2] == Value(Array(labels.begin(), labels.end())),
               "expected exactly one match arm for each variant case in label order");
        return {Op::CaseIndex, I64, 0, {}, {std::move(value)}};
      }
      auto tag = type.index(a[2].string());
      if (op == "is_case")
        return {Op::IsCase, Bool, static_cast<int64_t>(tag), {}, {std::move(value)}};
      auto &fields = type.caseFields(tag);
      for (size_t i = 0; i < fields.size(); ++i)
        if (fields[i].label == a[3].string())
          return {Op::CaseField,
                  fields[i].self() ? type : type.part(fields[i].index),
                  static_cast<int64_t>(tag * MaxSlots + i),
                  {},
                  {std::move(value)}};
      throw Error("type", "unknown variant field " + a[3].string());
    }
    if (op == "ok" || op == "error") {
      arity(2);
      auto other = Type::parse(a[1], resolve);
      auto value = check(a[2], depth + 1);
      auto type =
          op == "ok" ? Type::result(value.type, other) : Type::result(other, value.type);
      return {op == "ok" ? Op::Ok : Op::Error, type, 0, {}, {std::move(value)}};
    }
    if (op == "is_ok" || op == "unwrap" || op == "unwrap_error") {
      arity(1);
      auto result = check(a[1], depth + 1);
      expect(result.type.kind() == Kind::Result, "expected a result value");
      if (op == "is_ok")
        return {Op::IsOk, Bool, 0, {}, {std::move(result)}};
      auto side = op == "unwrap" ? 0 : 1;
      return {side ? Op::UnwrapError : Op::Unwrap,
              result.type.part(side),
              side,
              {},
              {std::move(result)}};
    }
    if (op == "arg") {
      arity(1);
      auto index = a[1].integer();
      expect(index >= 0 && static_cast<size_t>(index) < sig.parameters.size(),
             "argument index out of bounds");
      return {Op::Argument, sig.parameters[index], index};
    }
    if (op == "local") {
      arity(1);
      auto index = a[1].integer();
      expect(index >= 0 && static_cast<size_t>(index) < locals.size(),
             "local index out of scope");
      return {Op::Local, locals.at(locals.size() - 1 - index), index};
    }
    if (op == "let") {
      arity(2);
      auto value = check(a[1], depth + 1);
      locals.push_back(value.type);
      auto body = check(a[2], depth + 1);
      locals.pop_back();
      return {Op::Let, body.type, 0, {}, {std::move(value), std::move(body)}};
    }
    if (op == "fold") {
      arity(4);
      auto limit = a[1].integer();
      expect(limit >= 0 && limit <= MaxIterations, "invalid static loop limit");
      auto count = check(a[2], depth + 1);
      expect(count.type == I64, "iteration count must be i64");
      auto initial = check(a[3], depth + 1);
      locals.push_back(I64);
      locals.push_back(initial.type);
      auto step = check(a[4], depth + 1);
      locals.pop_back();
      locals.pop_back();
      expect(step.type == initial.type, "loop step must preserve the accumulator type");
      return {Op::Fold,
              initial.type,
              limit,
              {},
              {std::move(count), std::move(initial), std::move(step)}};
    }
    if (op == "proof_index") {
      arity(0);
      expect(scope == Scope::Postcondition || scope == Scope::Invariant,
             "proof_index requires a formal postcondition or loop invariant");
      return {Op::ProofIndex, I64};
    }
    if (op == "result") {
      arity(0);
      expect(scope == Scope::Postcondition || scope == Scope::Property,
             "result is only valid in a postcondition");
      return {Op::Result, sig.result};
    }
    if (op == "external") {
      expect(scope == Scope::Body && ctx && a.size() >= 2,
             "external calls require a capability name and a function body");
      const auto &name = a[1].string();
      auto declaration = sig.capabilities.find(name);
      if (declaration == sig.capabilities.end())
        throw Error("capability", "undeclared external capability");
      const auto &endpoint = declaration->second;
      arity(1 + endpoint.parameters.size());
      Expr call{Op::External, endpoint.result};
      call.capability = name;
      for (size_t i = 0; i < endpoint.parameters.size(); ++i) {
        call.inputs.push_back(check(a[i + 2], depth + 1));
        expect(call.inputs.back().type == endpoint.parameters[i],
               "incorrect argument type in external call to " + name);
      }
      return call;
    }
    if (op == "call") {
      expect((ctx || bindings) && a.size() >= 2, "invalid call or call in predicate");
      auto target = NodeID::parse(a[1].string());
      if (!calls.contains(target)) {
        auto signature =
            ctx ? readSignature(*ctx, target, true) : bindings->signature(target);
        for (const auto &type : signature.parameters)
          charge(type);
        charge(signature.result);
        chargeCapabilities(signature);
        for (const auto &[name, required] : signature.capabilities) {
          auto it = sig.capabilities.find(name);
          if (it == sig.capabilities.end() || it->second != required)
            throw Error("capability", "call to " + target.str() +
                                          " requires a matching declaration for " + name);
        }
        calls.emplace(target, std::move(signature));
      }
      const auto &callee = calls.at(target);
      if (callee.effects.input && !sig.effects.input)
        throw Error("effects", "call to " + target.str() + " requires the input effect");
      if (callee.effects.output && !sig.effects.output)
        throw Error("effects", "call to " + target.str() + " requires the output effect");
      if (callee.effects.memory && !sig.effects.memory)
        throw Error("effects", "call to " + target.str() + " requires the memory effect");
      arity(1 + callee.parameters.size());
      Expr call{Op::Call, callee.result, 0, target};
      for (size_t i = 0; i < callee.parameters.size(); ++i) {
        call.inputs.push_back(check(a[i + 2], depth + 1));
        expect(call.inputs.back().type == callee.parameters[i],
               "incorrect argument type in call to " + target.str());
      }
      return call;
    }
    if (op == "if") {
      arity(3);
      auto condition = check(a[1], depth + 1), yes = check(a[2], depth + 1),
           no = check(a[3], depth + 1);
      expect(condition.type == Bool,
             "if requires a bool condition, got " + std::string(name(condition.type)));
      expect(yes.type == no.type, "if branches must match: " + std::string(name(yes.type)) +
                                      " vs " + std::string(name(no.type)));
      return {Op::If, yes.type, 0, {}, {std::move(condition), std::move(yes), std::move(no)}};
    }
    if (op == "assert") {
      arity(2);
      expect(ctx || bindings, "assertions cannot appear in predicates");
      auto condition = check(a[1], depth + 1), value = check(a[2], depth + 1);
      expect(condition.type == Bool, "assertions require bool");
      return {Op::Assert, value.type, 0, {}, {std::move(condition), std::move(value)}};
    }
    if (op == "not") {
      arity(1);
      auto operand = check(a[1], depth + 1);
      expect(operand.type == Bool, "not requires bool");
      return {Op::Not, Bool, 0, {}, {std::move(operand)}};
    }
    for (auto tag : {Op::Add, Op::Sub, Op::Mul, Op::Div, Op::Rem, Op::Eq, Op::Ne, Op::Lt,
                     Op::Le, Op::Gt, Op::Ge, Op::And, Op::Or, Op::BitAnd, Op::BitOr,
                     Op::BitXor, Op::Shl, Op::LShr, Op::AShr}) {
      if (op != name(tag))
        continue;
      arity(2);
      auto lhs = check(a[1], depth + 1), rhs = check(a[2], depth + 1);
      if (lhs.type != rhs.type) {
        std::string msg = "mismatched operand types for " + op + ": " +
                          std::string(name(lhs.type)) + " vs " + std::string(name(rhs.type));
        auto canRetypeLiteral = [](const Value &value, const Type &target) {
          if (!target.numeric() || !(std::holds_alternative<int64_t>(value.data) ||
                                     std::holds_alternative<uint64_t>(value.data) ||
                                     std::holds_alternative<double>(value.data)))
            return false;
          try {
            target.validate(value);
            return true;
          } catch (const Error &) {
            return false;
          }
        };
        if (tag >= Op::Eq && tag <= Op::Ge) {
          if (canRetypeLiteral(a[1], rhs.type))
            msg += "; use [\"literal\", \"" + std::string(name(rhs.type)) + "\", ...]";
          else if (canRetypeLiteral(a[2], lhs.type))
            msg += "; use [\"literal\", \"" + std::string(name(lhs.type)) + "\", ...]";
        }
        expect(false, msg);
      }
      expect(!lhs.type.indirect(), "opaque descriptors cannot be compared as values");
      if (tag == Op::And || tag == Op::Or)
        expect(lhs.type == Bool, op + " requires bool");
      else if (tag == Op::Rem || (tag >= Op::BitAnd && tag <= Op::AShr))
        expect(lhs.type.kind() == Kind::Integer, op + " requires integers");
      else if (tag != Op::Eq && tag != Op::Ne)
        expect(lhs.type.numeric(), op + " requires numbers");
      auto result = (tag == Op::Add || tag == Op::Sub || tag == Op::Mul || tag == Op::Div ||
                     tag == Op::Rem || (tag >= Op::BitAnd && tag <= Op::AShr))
                        ? lhs.type
                        : Type(Bool);
      return {tag, result, 0, {}, {std::move(lhs), std::move(rhs)}};
    }
    throw Error("operation", "unknown operation '" + op + "'");
  }
};

Expr Checker::memory(Op op, const Array &a, size_t depth, std::optional<Expr> first) {
  if (!sig.effects.memory)
    throw Error("effects", "collection operations require the memory effect");
  using Kind = Type::Kind;
  const auto &label = a[0].string();
  auto arity = [&](size_t n) {
    expect(a.size() == n + 1, "invalid operand count for " + label);
  };
  if (scope != Scope::Body) {
    expect(
        op == Op::Length || op == Op::At || op == Op::Slice || op == Op::Borrow ||
            op == Op::Range || op == Op::InputView || op == Op::Contains || op == Op::Get ||
            op == Op::GetOr ||
            (op == Op::MemoryLimit &&
             (scope == Scope::Precondition || scope == Scope::Postcondition)) ||
            (scope == Scope::Postcondition && (op == Op::MemoryPeak || op == Op::MemoryUsed)),
        "memory mutation and allocation are only allowed in function bodies");
  }
  std::vector<Expr> children;
  auto child = [&](size_t i) {
    if (i == 1 && first)
      children.push_back(std::move(*first));
    else
      children.push_back(check(a.at(i), depth + 1));
    return children.back().type;
  };
  auto number = [&](size_t i) {
    expect(child(i) == I64, label + " requires an i64 index or count");
  };
  auto done = [&](Type result, int64_t attr = 0) {
    return Expr{op, std::move(result), attr, {}, std::move(children)};
  };
  switch (op) {
  case Op::MemoryLimit:
  case Op::MemoryUsed:
  case Op::MemoryPeak:
    arity(0);
    return done(I64);
  case Op::InputView:
    arity(0);
    if (!sig.effects.input)
      throw Error("effects", "input_view requires the input effect");
    return done(Type::view(Type::bytes()));
  case Op::Base64Encode: {
    arity(2);
    auto output = Type::parse(a[1], resolve);
    expect(output == Type::bytes() || output == Type::string(),
           "base64_encode output must be bytes or string");
    expect(child(2).storage() == Type::bytes(),
           "base64_encode requires a byte buffer or view");
    return done(output);
  }
  case Op::Base64Decode:
  case Op::Base64DecodeInto: {
    bool append = op == Op::Base64DecodeInto;
    arity(append ? 2 : 1);
    if (append)
      expect(child(1) == Type::mut(Type::bytes()),
             "base64_decode_into requires an exclusive bytes destination");
    auto source = child(append ? 2 : 1).storage();
    expect(source == Type::bytes() || source == Type::string(),
           "base64 decode requires bytes or text");
    return done(append ? Type::result(I64, Type::enumeration(
                                               {"invalid_length", "invalid_digit",
                                                "invalid_padding", "insufficient_memory"}))
                       : Type::bytes());
  }
  case Op::Allocate: {
    arity(2);
    auto type = Type::parse(a[1], resolve);
    expect(type.owner() && !type.boxed(), "alloc requires an owned collection type");
    number(2);
    return done(type);
  }
  case Op::TryAllocate: {
    arity(3);
    auto type = child(1);
    expect(children.front().op == Op::Allocate || children.front().op == Op::Utf8 ||
               children.front().op == Op::TextLiteral ||
               children.front().op == Op::BytesLiteral ||
               (children.front().op == Op::Record && type.boxed()),
           "try_alloc requires alloc, utf8, an owned literal or an owned record");
    locals.push_back(type);
    auto result = child(2);
    locals.pop_back();
    expect(result == child(3), "try_alloc requires matching success and fallback types");
    return done(result);
  }
  case Op::Range:
    arity(2);
    number(1);
    number(2);
    return done(Type::range());
  default:
    break;
  }
  expect(a.size() >= 2, "missing collection for " + label);
  auto source = child(1);
  const auto &storage = source.storage();
  auto kind = storage.kind();
  auto range = kind == Kind::Range;
  auto table = kind == Kind::Set || kind == Kind::Map;
  expect(source.collection() || range, "expected a collection or range");
  if (storage.boxed())
    expect(op == Op::PutField || op == Op::Mut || op == Op::Borrow || op == Op::Move ||
               op == Op::Drop,
           "expected a collection, not an owned record");
  if (range)
    expect(op == Op::Length || op == Op::Each || op == Op::At || op == Op::Slice,
           "expected a collection");
  if (op == Op::PutField || op == Op::Push || op == Op::TryPush || op == Op::Put ||
      op == Op::Insert || op == Op::Remove || op == Op::Reserve || op == Op::TryReserve ||
      op == Op::Sort || op == Op::SortBy || op == Op::Clear || op == Op::Extend ||
      op == Op::TryExtend || op == Op::TryInsert)
    expect(source.kind() == Kind::Mut, label + " requires an exclusive mutable borrow");
  switch (op) {
  case Op::Move:
  case Op::Drop:
    arity(1);
    expect(source.owner(), label + " requires an owner");
    return done(op == Op::Move ? source : Type(I64));
  case Op::Mut: {
    arity(2);
    const auto &place = children.front();
    // Only a mutable parent can lend a child exclusively. A map lends
    // the value of an indexed entry, never the entry or its key.
    bool projection = source.kind() == Kind::View &&
                      (place.op == Op::Get || place.op == Op::Field ||
                       (place.op == Op::At &&
                        place.inputs.at(0).type.storage().kind() == Kind::DynamicVector)) &&
                      place.inputs.at(0).type.kind() == Kind::Mut;
    if (place.op == Op::Field && place.number == 1 && source.kind() == Kind::View &&
        place.inputs.front().op == Op::At) {
      const auto &map = place.inputs.front().inputs.front().type;
      projection |= map.kind() == Kind::Mut && map.storage().kind() == Kind::Map;
    }
    expect(source.owner() || projection,
           "mut requires an owner or a child of a mutable borrow");
    locals.push_back(Type::mut(storage));
    auto result = child(2);
    locals.pop_back();
    return done(result);
  }
  case Op::Utf8:
    arity(1);
    expect(kind == Kind::Bytes, "utf8 requires a byte buffer or view");
    return done(Type::string());
  case Op::PutField: {
    arity(3);
    expect(storage.boxed(), "put_field requires an owned record");
    auto index = storage.index(a[2].string());
    expect(child(3) == storage.part(index), "field replacement type mismatch");
    return done(I64, index);
  }
  case Op::Borrow:
    arity(1);
    return done(Type::view(storage));
  case Op::Length:
  case Op::Capacity:
  case Op::Clear:
    arity(1);
    return done(I64);
  case Op::EmitBytes:
    arity(1);
    if (!sig.effects.output)
      throw Error("effects", "emit_bytes requires the output effect");
    expect(kind == Kind::Bytes || kind == Kind::Text,
           "emit_bytes requires bytes or a string");
    return done(I64);
  case Op::Slice:
    arity(3);
    expect(!table, "slice requires an ordered sequence");
    number(2);
    number(3);
    return done(range ? source : Type::view(storage));
  case Op::At:
    arity(2);
    number(2);
    return done(source.element().readType());
  case Op::Put:
    arity(3);
    expect(!table, "put requires a mutable sequence");
    number(2);
    expect(child(3) == source.element(), "replacement type mismatch");
    return done(I64);
  case Op::Each: {
    arity(3);
    auto initial = child(2);
    locals.push_back(I64);
    locals.push_back(source.element().readType());
    locals.push_back(initial);
    auto step = child(3);
    locals.resize(locals.size() - 3);
    expect(step == initial, "each must preserve the accumulator type");
    return done(initial);
  }
  case Op::Reserve:
  case Op::TryReserve:
    arity(2);
    number(2);
    return done(op == Op::TryReserve ? Bool : I64);
  case Op::Push:
  case Op::TryPush:
    arity(2);
    expect(!table && child(2) == source.element(),
           "push requires a matching sequence element");
    return done(op == Op::TryPush ? Bool : I64);
  case Op::Extend:
  case Op::TryExtend:
    arity(2);
    expect(!storage.nested(), "extend cannot copy owners, push each moved element instead");
    expect(!table && child(2).storage() == storage,
           "extend requires matching sequence types");
    return done(op == Op::TryExtend ? Bool : I64);
  case Op::Insert:
  case Op::TryInsert:
  case Op::Remove:
  case Op::Contains:
  case Op::Get:
  case Op::GetOr: {
    bool lookup = op == Op::Get || op == Op::GetOr;
    expect(table && (!lookup || kind == Kind::Map),
           label + " requires a compatible map or set");
    bool value =
        ((op == Op::Insert || op == Op::TryInsert) && kind == Kind::Map) || op == Op::GetOr;
    arity(value ? 3 : 2);
    auto key = child(2);
    bool insert = op == Op::Insert || op == Op::TryInsert;
    expect((insert ? key : key.storage()) == storage.part(0), "key type mismatch");
    if (op == Op::GetOr)
      expect(!storage.part(1).owner(), "get_or requires an inline value");
    if (value)
      expect(child(3) == storage.part(1), "map value type mismatch");
    return done(lookup ? storage.part(1).readType() : Type(Bool));
  }
  case Op::Sort:
  case Op::SortBy: {
    arity(op == Op::Sort ? 1 : 2);
    auto key = storage.part(0);
    size_t index = 0;
    if (op == Op::SortBy) {
      expect(key.kind() == Kind::Record, "sort_by requires a record element or key");
      index = key.index(a[2].string());
      auto part = key.part(index);
      key = std::move(part);
    }
    expect(key.scalar() || key.kind() == Kind::Enum || key.kind() == Kind::Text,
           "sort requires a scalar, string or enum key");
    return done(I64, index);
  }
  default:
    throw Error("operation", "invalid collection operation");
  }
}

Type layout(Context &ctx, NodeID id) {
  return Type::parse(decode(ctx.query("type_layout", id)));
}

std::string checkFunction(Context &ctx, NodeID id, const Value &) {
  try {
    auto node = ctx.read(id);
    expect(node.kind == NodeKind::Function, "expected a function");
    auto *tasks = node.payload.find("tasks");
    auto *wrapper = node.payload.find("inline");
    expect(node.payload.object().size() ==
               3 + size_t(node.payload.find("capabilities") != nullptr) +
                   size_t(node.payload.find("failure") != nullptr) +
                   size_t(wrapper != nullptr) + size_t(tasks != nullptr),
           "expected interface, body, effects and optional capabilities, failure, inline or "
           "tasks");
    // Only the function's own references are direct layout edges. A
    // callee's references are observed independently through readSignature.
    std::map<NodeID, Type> layouts;
    auto resolve = [&](NodeID ref) {
      auto [it, inserted] = layouts.try_emplace(ref);
      if (inserted)
        it->second = layout(ctx, ref);
      return it->second;
    };
    auto sig = Signature::fromPayload(node.payload, resolve);
    Checker checker{sig, &ctx, Scope::Body, resolve};
    checker.chargeCapabilities(sig);
    auto body = checker.root(node.payload.at("body"), sig.result, "body");
    std::vector<Dependency> expected;
    for (const auto &[callee, unused] : checker.calls)
      expected.push_back({callee, DependencyKind::Implementation});
    for (const auto &[constant, unused] : checker.constants)
      expected.push_back({constant, DependencyKind::Resource});
    for (const auto &[ref, unused] : layouts)
      expected.push_back({ref, DependencyKind::Layout});
    std::sort(expected.begin(), expected.end());
    expect(node.dependencies == expected,
           "declared edges do not match calls, constants and layouts");
    Function fn{id, std::move(sig), std::move(body), std::move(checker.calls)};
    if (wrapper) {
      bool direct = false;
      detail::eachExpression(fn.body,
                             [&](const Expr &expr) { direct |= expr.op == Op::External; });
      expect(*wrapper == true && !tasks && direct && !fn.callees.contains(id),
             "inline requires true on a nonrecursive external wrapper");
    }
    if (tasks) {
      auto group = TaskGroup::parse(*tasks);
      if (group.body(node.payload.at("interface").at("result")) != node.payload.at("body"))
        throw Error("task_group", "task schedule differs from the checked expression");
      (void)group.lower(fn.sig, [&](NodeID target) { return fn.callees.at(target); });
      fn.taskGroup = true;
    }
    if (fn.sig.effects.memory)
      detail::checkOwnership(fn, &node.payload.at("body"));
    detail::checkFailures(fn, node.payload.at("body"), wrapper != nullptr);
    return fn.serialize();
  } catch (const Error &e) {
    if (!e.location)
      throw e.atNode(id.str());
    auto error = e;
    error.node = id.str();
    throw error;
  }
}
} // namespace

const Signature &detail::Bindings::signature(NodeID id) const {
  auto entry = signatures.find(id);
  if (entry == signatures.end())
    throw Error("type", "missing function in closed bindings", id.str());
  return entry->second;
}
const Constant &detail::Bindings::constant(NodeID id) const {
  auto entry = constants.find(id);
  if (entry == constants.end())
    throw Error("type", "missing constant in closed bindings", id.str());
  return entry->second;
}
Function detail::detached(NodeID id, const Value &body, const Bindings &bindings,
                          const Type::Resolver &resolve) {
  auto &sig = bindings.signature(id);
  if (sig.effects != Effects{} || !sig.capabilities.empty() || sig.hasCollections())
    throw Error("unsupported", "independent checking requires pure inline values", id.str());
  Checker checker{sig, nullptr, Scope::Body, resolve};
  checker.bindings = &bindings;
  auto checked = checker.root(body, sig.result, "body");
  Function fn{id, sig, std::move(checked), std::move(checker.calls)};
  detail::checkFailures(fn, body);
  return fn;
}

Signature readSignature(Context &ctx, NodeID id, bool asCallee) {
  if (ctx.kind(id) != NodeKind::Function)
    throw Error("type", "expected function", id.str());
  auto declaration = ctx.facet(id, DependencyKind::Effect).object();
  auto abi = ctx.facet(id, DependencyKind::ABI);
  if (asCallee && abi.find("entry_only"))
    throw Error("task_group", "a task group is an invocation entry and cannot be called",
                id.str());
  declaration.emplace("interface", abi.at("interface"));
  return Signature::fromPayload(declaration, [&](NodeID ref) { return layout(ctx, ref); });
}

Type readLayout(const Snapshot &snapshot, NodeID id) {
  return detail::resolveLayout(
      id, [&](NodeID ref) { return detail::semanticRead(snapshot.at(ref)); });
}

Constant readConstant(const Snapshot &snapshot, NodeID id) try {
  return Constant::read(detail::semanticRead(snapshot.at(id)),
                        [&](NodeID ref) { return readLayout(snapshot, ref); });
} catch (const Error &e) {
  throw e.atNode(id.str());
}

Signature readSignature(const Snapshot &snapshot, NodeID id, bool asCallee) {
  const auto &node = snapshot.at(id);
  if (asCallee && node.kind == NodeKind::Function && node.payload.find("tasks"))
    throw Error("task_group", "a task group is an invocation entry and cannot be called",
                id.str());
  if (node.kind != NodeKind::Function)
    throw Error("type", "expected a function", id.str());
  return Signature::fromPayload(node.payload,
                                [&](NodeID ref) { return readLayout(snapshot, ref); });
}

Expr checkPredicate(const Value &predicate, const Signature &sig, bool allowResult,
                    std::string_view field) {
  Checker checker{sig, nullptr, allowResult ? Scope::Property : Scope::Precondition};
  return checker.root(predicate, Bool, field);
}
Expr checkPostcondition(const Value &predicate, const Signature &sig) {
  Checker checker{sig, nullptr, Scope::Postcondition};
  return checker.root(predicate, Bool, "contract.ensures");
}
const Expr &detail::inductionFold(const Expr &body) {
  const Expr *target = nullptr;
  auto visit = [&](auto &self, const Expr &expr, bool conditional) -> void {
    if (expr.op == Op::Fold || expr.op == Op::Each) {
      if (target || conditional)
        throw Error("unsupported", "invariant requires one unconditional outer fold or each");
      target = &expr;
      return;
    }
    for (size_t i = 0; i < expr.inputs.size(); ++i)
      self(self, expr.inputs[i],
           conditional || ((expr.op == Op::If || expr.op == Op::TryAllocate) && i != 0));
  };
  visit(visit, body, false);
  if (!target)
    throw Error("unsupported", "invariant requires an outer fold or each");
  return *target;
}

Expr detail::checkInvariant(const Value &predicate, const Function &fn) {
  Checker checker{fn.sig, nullptr, Scope::Invariant};
  checker.locals = {I64, inductionFold(fn.body).type};
  return checker.root(predicate, Bool, "invariant");
}

void registerSemantics(Engine &engine) {
  engine.define("type_layout", GRAPHC_TYPE_VERSION,
                Object{{"formats", Array{TypeDefinition::Format, TypeDefinition::Composite}}},
                [](Context &ctx, NodeID id, const Value &) {
                  auto result =
                      detail::resolveLayout(id, [&](NodeID ref) { return ctx.read(ref); });
                  return encode(result.value());
                });
  engine.define("constant_value", GRAPHC_TYPE_VERSION,
                Object{{"formats", Array{Constant::Format, Constant::Linked}}},
                [](Context &ctx, NodeID id, const Value &) {
                  try {
                    auto value = Constant::read(ctx.read(id),
                                                [&](NodeID ref) { return layout(ctx, ref); });
                    return encode(value.payload());
                  } catch (const Error &e) {
                    throw e.atNode(id.str());
                  }
                });
  Module::registerCheck(engine);
  engine.define("type_check", GRAPHC_TYPE_VERSION, Object{{"semantics", SemanticsVersion}},
                checkFunction);
  detail::ResultIndex::enable(engine, "types", "6",
                              {"type_layout", "constant_value", "type_check"});
  detail::ResultIndex::enable(engine, "constant-kinds", "1", {"constant_value"});
}

} // namespace graphc
