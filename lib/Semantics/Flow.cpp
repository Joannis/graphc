#include "graphc/Semantics/Flow.h"
#include "Body.h"
#include "TypeReferences.h"
#include <deque>

namespace graphc {
namespace {
void require(bool condition, std::string message) {
  if (!condition)
    throw Error("flow", std::move(message));
}

// The first slots of a scope may have been introduced by elaboration. Raw
// local indices refer only to source binders (let, mut, each, fold, try_alloc).
struct Slot {
  enum Kind { Raw, Hidden, Named, Success, Failure, Outcome, Case } kind;
  std::string_view label{}, tag{};
  bool *referenced = nullptr;
};
struct Scope {
  std::vector<Slot> slots;
  void add(Slot::Kind kind, std::string_view label = {}) {
    if (!label.empty())
      for (auto item : slots)
        require(item.label != label, "duplicate binding " + std::string(label));
    slots.push_back({kind, label});
  }
  Value resolve(const Array &a) const {
    bool output = a[0] == "outcome";
    bool raw = a[0] == "local";
    bool payload = a[0] == "payload";
    require(a.size() == (output ? 1 : payload ? 3 : 2), "invalid reference");
    uint64_t index = raw ? a[1].unsignedInteger() : 0;
    for (size_t i = 0; i < slots.size(); ++i) {
      auto [kind, label, tag, referenced] = slots[slots.size() - i - 1];
      if (raw) {
        if (kind != Slot::Raw)
          continue;
        if (index) {
          --index;
          continue;
        }
      } else if (output ? kind != Slot::Outcome : label.empty() || label != a[1].string())
        continue;
      if (referenced)
        *referenced = true;
      Value value = Array{"local", i};
      if (payload) {
        require(kind == Slot::Case, "payload requires a variant branch");
        return Array{"case_field", std::move(value), tag, a[2]};
      }
      if (kind == Slot::Success || kind == Slot::Failure)
        return Array{kind == Slot::Success ? "unwrap" : "unwrap_error", std::move(value)};
      return value;
    }
    throw Error("flow", raw      ? "local index outside source scope"
                        : output ? "outcome outside a transaction, lease or cleanup handler"
                                 : "unknown binding " + a[1].string());
  }
};

bool higherOrderForm(const Value &op) {
  return op == "apply" || op == "map" || op == "filter" || op == "reduce" ||
         op == "map_into" || op == "reduce_each";
}

struct Expander {
  const Value &root;
  const Value &result;
  size_t remaining = MaxExpressionOperations;
  size_t copies = 4 * MaxStaticTextBytes;

  void charge(size_t depth) {
    if (depth > MaxExpressionDepth || !remaining)
      throw Error("limit", "structured body exceeds expression limits");
    --remaining;
  }
  void duplicate(const Value &v) {
    auto bytes = encode(v).size();
    if (bytes > copies)
      throw Error("limit", "structured expansion exceeds its copy budget");
    copies -= bytes;
  }
  static const std::string &binding(const Value &v) {
    auto &s = v.string();
    require(Type::validLabel(s), "expected a valid binding name");
    return s;
  }

  Value match(const Array &a, Scope scope, size_t depth, bool transfer) {
    require(a.size() == 4, "expected match, value, payload name or enum type and cases");
    auto value = expression(a[1], scope, depth + 1);
    auto &cases = a[3].object();
    Value branches;
    if (auto *binder =
            std::holds_alternative<Object>(a[2].data) ? a[2].find("variant") : nullptr) {
      require(a[2].object().size() == 1 && !cases.empty() && cases.size() <= MaxSlots,
              "expected a variant binding and 1..64 cases");
      scope.add(Slot::Case, binding(*binder));
      scope.add(Slot::Hidden);
      Array labels;
      for (auto &[tag, _] : cases)
        labels.emplace_back(tag);
      // The checker validates this witness against the resolved scrutinee,
      // including a shared layout that changes after source elaboration.
      auto tree = [&](auto &self, size_t first, size_t end) -> Value {
        if (first + 1 == end) {
          auto &tag = labels[first].string();
          scope.slots[scope.slots.size() - 2].tag = tag;
          return expression(cases.at(tag), scope, depth + 2, transfer);
        }
        auto pivot = (first + end) / 2;
        return Array{"if", Array{"lt", Array{"local", 0}, pivot}, self(self, first, pivot),
                     self(self, pivot, end)};
      };
      auto arms = tree(tree, 0, labels.size());
      branches = Array{"let", Array{"case_index", Array{"local", 0}, std::move(labels)},
                       std::move(arms)};
    } else if (std::holds_alternative<Object>(a[2].data)) {
      auto type = Type::parse(a[2]);
      require(type.kind() == Type::Kind::Enum, "expected enum descriptor or result binding");
      auto &choices = a[2].at("enum").array();
      require(choices.size() == cases.size() && !choices.empty(),
              "expected one branch per enum label");
      scope.add(Slot::Hidden);
      for (auto &choice : choices)
        require(cases.contains(choice.string()), "missing match case " + choice.string());
      // Split large domains in half so even a 64-way match fits the depth
      // bound. Only pure, compiler-generated comparisons are repeated.
      auto member = [&](auto &self, size_t first, size_t end) -> Value {
        if (first + 1 == end) {
          duplicate(a[2]);
          return Array{"eq", Array{"local", 0}, Array{"literal", a[2], choices[first]}};
        }
        auto pivot = (first + end) / 2;
        return Array{"or", self(self, first, pivot), self(self, pivot, end)};
      };
      auto tree = [&](auto &self, size_t first, size_t end) -> Value {
        if (first + 1 == end)
          return expression(cases.at(choices[first].string()), scope, depth + 2, transfer);
        auto pivot = (first + end) / 2;
        return Array{"if", member(member, first, pivot), self(self, first, pivot),
                     self(self, pivot, end)};
      };
      // Retain a type witness for a singleton without introducing a trap.
      if (choices.size() == 1) {
        scope.add(Slot::Hidden);
        branches = Array{"let", member(member, 0, 1), tree(tree, 0, 1)};
      } else
        branches = tree(tree, 0, choices.size());
    } else {
      auto &name = binding(a[2]);
      require(cases.size() == 2 && cases.contains("ok") && cases.contains("error"),
              "a result match needs exactly ok and error cases");
      scope.add(Slot::Success, name);
      auto yes = expression(cases.at("ok"), scope, depth + 2, transfer);
      scope.slots.back().kind = Slot::Failure;
      branches = Array{"if", Array{"is_ok", Array{"local", 0}}, std::move(yes),
                       expression(cases.at("error"), scope, depth + 2, transfer)};
    }
    return Array{"let", std::move(value), std::move(branches)};
  }

  // A finite closure is a variant of environments. Resolve its dispatch table
  // to ordinary calls here so every possible target participates in checking,
  // dependency tracking and effect inference, including unreachable arms.
  Value higherOrder(const Array &a, Scope scope, size_t depth, bool transfer) {
    auto &op = a.front().string();
    bool apply = op == "apply", reduce = op == "reduce", each = op == "reduce_each";
    bool into = op == "map_into";
    require(apply ? a.size() >= 2 && a.size() <= MaxParameters + 2
                  : a.size() == (reduce || each || into ? 4 : 3),
            "wrong number of operands for " + op);
    Array bindings;
    // Keep absolute positions while extending the lexical environment.
    auto bind = [&](Value v) {
      auto position = scope.slots.size();
      scope.add(Slot::Hidden);
      bindings.push_back(std::move(v));
      return position;
    };
    auto local = [&](size_t position) -> Value {
      return Array{"local", scope.slots.size() - 1 - position};
    };
    auto operand = [&](const Value &v) { return expression(v, scope, depth + 1); };
    auto *form = std::get_if<Array>(&a[1].data);
    auto kind = form && !form->empty() ? form->front().string() : std::string();
    size_t closure = 0, tag = 0;
    std::vector<size_t> captured, args;
    Array labels;
    if (kind == "callback") {
      require(form->size() == 3, "expected callback, value and dispatch table");
      auto &choices = form->at(2).object();
      require(!choices.empty() && choices.size() <= MaxSlots, "expected 1..64 callbacks");
      for (auto &[key, _] : choices)
        labels.emplace_back(key);
      closure = bind(operand(form->at(1)));
      tag = bind(Array{"case_index", local(closure), labels});
    } else if (kind == "partial") {
      require(form->size() >= 2 && form->size() <= MaxParameters + 2,
              "expected partial, function and optional captures");
      for (size_t i = 2; i < form->size(); ++i)
        captured.push_back(bind(operand(form->at(i))));
    } else if (kind == "lambda") {
      require(form->size() == 3, "expected lambda, parameters and expression");
    } else
      require(std::holds_alternative<std::string>(a[1].data),
              "expected a function or closure");

    auto invoke = [&]() -> Value {
      if (kind == "lambda") {
        auto &names = form->at(1).array();
        require(names.size() == args.size(), "wrong lambda arity");
        auto inner = scope;
        for (size_t i = 0; i < names.size(); ++i) {
          auto &label = binding(names[i]);
          for (auto &s : inner.slots)
            require(s.label != label, "duplicate binding " + label);
          inner.slots[args[i]] = {Slot::Named, label};
        }
        return expression(form->at(2), inner, depth + 1, apply && transfer);
      }
      auto call = [&](Array invocation) -> Value {
        require(invocation.size() + args.size() <= MaxParameters + 2,
                "callback has too many arguments");
        for (auto arg : args)
          invocation.push_back(local(arg));
        return invocation;
      };
      if (kind != "callback") {
        Array target{"call", kind == "partial" ? form->at(1) : a[1]};
        for (auto prefix : captured)
          target.push_back(local(prefix));
        return call(std::move(target));
      }
      auto tree = [&](auto &self, size_t begin, size_t end) -> Value {
        charge(depth + 1);
        if (begin + 1 == end) {
          auto &name = labels[begin].string();
          auto &entry = form->at(2).at(name).array();
          require(!entry.empty() && entry.size() <= MaxParameters + 1,
                  "expected callback target and optional captured fields");
          Array branch{"call", entry.front()};
          for (size_t i = 1; i < entry.size(); ++i)
            branch.emplace_back(Array{"case_field", local(closure), name, binding(entry[i])});
          return call(std::move(branch));
        }
        auto mid = (begin + end) / 2;
        return Array{"if", Array{"lt", local(tag), mid}, self(self, begin, mid),
                     self(self, mid, end)};
      };
      return tree(tree, 0, labels.size());
    };

    Value body;
    if (apply) {
      for (size_t i = 2; i < a.size(); ++i)
        args.push_back(bind(operand(a[i])));
      body = invoke();
    } else {
      auto source = bind(operand(a[2]));
      auto sequence = local(source);
      auto initial = reduce || each || into ? operand(a[3])
                     : op == "filter"       ? Value(Array{"slice", sequence, 0, 0})
                                            : sequence;
      auto index = scope.slots.size();
      scope.add(Slot::Hidden);
      if (each) {
        scope.add(Slot::Hidden);
        scope.add(Slot::Hidden);
        args = {index + 2, index + 1};
        body = Array{"each", std::move(sequence), std::move(initial), invoke()};
      } else {
        scope.add(Slot::Hidden);
        auto item = Array{"at", local(source), local(index)};
        scope.add(Slot::Hidden);
        auto acc = index + 1;
        if (reduce)
          args.push_back(acc);
        args.push_back(index + 2);
        auto step = invoke();
        if (op == "filter")
          step = Array{"if", std::move(step), Array{"append", local(acc), local(index + 2)},
                       local(acc)};
        else if (into)
          step = Array{"append", local(acc), std::move(step)};
        else if (!reduce)
          step = Array{"put", local(acc), local(index), std::move(step)};
        body = Array{"fold", MaxSlots, Array{"length", std::move(sequence)},
                     std::move(initial), Array{"let", std::move(item), std::move(step)}};
      }
    }
    for (auto i = bindings.rbegin(); i != bindings.rend(); ++i)
      body = Array{"let", std::move(*i), std::move(body)};
    return body;
  }

  Value expression(const Value &raw, const Scope &scope, size_t depth,
                   bool transfer = false) try {
    charge(depth);
    auto *items = std::get_if<Array>(&raw.data);
    if (!items || items->empty())
      return raw;
    auto &a = *items;
    auto &op = a[0].string();
    if (op == "ref" || op == "payload" || op == "outcome" || op == "local") {
      auto resolved = scope.resolve(a);
      if (transfer && resolved.array().front() == "local")
        return Array{"move", std::move(resolved)};
      return resolved;
    }
    if (op == "arg" && transfer)
      return Array{"move", raw};
    if (higherOrderForm(a[0]))
      return higherOrder(a, scope, depth, transfer);
    if (op == "match")
      return match(a, scope, depth, transfer);
    if (op == "block")
      return sequence(a, 1, scope, depth + 1, transfer);
    // Copy attributes once. Repeated deep copies of a large text literal
    // under nested raw expressions would multiply the input memory budget.
    Array value;
    value.reserve(a.size());
    detail::eachOperand(raw, [&](const Value &operand, size_t i, std::string_view field) {
      unsigned extra = 0;
      if (i == 2 && (op == "let" || op == "try_alloc" || op == "mut"))
        extra = 1;
      else if (i == 4 && op == "fold")
        extra = 2;
      else if (i == 3 && op == "each")
        extra = 3;
      auto inner = scope;
      while (extra--)
        inner.add(Slot::Raw);
      bool tail = (i >= 2 && (op == "if" || op == "try_alloc")) ||
                  (i == 2 && (op == "let" || op == "mut" || op == "assert"));
      auto child = expression(operand, inner, depth + 1, transfer && tail);
      while (value.size() < i)
        value.push_back(a[value.size()]);
      if (field.empty())
        value.push_back(std::move(child));
      else {
        if (value.size() == i)
          value.emplace_back(Object{});
        std::get<Object>(value[i].data).emplace(field, std::move(child));
      }
    });
    while (value.size() < a.size())
      value.push_back(a[value.size()]);
    return value;
  } catch (const Error &e) {
    throw detail::located(e, "body", root, raw);
  }

  static Value take(size_t index, bool transfer) {
    Value value = Array{"local", index};
    return transfer ? Value(Array{"move", std::move(value)}) : value;
  }

  // Bind the entire continuation before cleanup. An early return, failed
  // requirement or propagated error passes through the same epilogue.
  Value cleanup(Value body, const Value &action, const Value *onFailure, Scope scope,
                size_t depth, bool transfer, bool checked = true) {
    scope.add(Slot::Hidden);
    auto finish = expression(action, scope, depth + 1);
    return epilogue(std::move(body), std::move(finish), onFailure, scope, depth, transfer,
                    checked);
  }

  Value epilogue(Value body, Value finish, const Value *onFailure, Scope scope, size_t depth,
                 bool transfer, bool checked) {
    Value after;
    if (onFailure) {
      Value failed;
      if (transfer) {
        // A handler may need to check a tagged owner before disposing
        // of it. Transfer into a fresh lexical binding only if requested.
        // Otherwise preserve eager disposal before allocating a fallback.
        bool referenced = false;
        scope.slots.push_back({Slot::Outcome, {}, {}, &referenced});
        auto handler = expression(*onFailure, scope, depth + 2, true);
        failed = Array{"let", Array{referenced ? "move" : "drop", Array{"local", 0}},
                       std::move(handler)};
      } else {
        // A failed cleanup may coincide with a failed body. Let the
        // handler examine the saved value and resolve both obligations.
        scope.slots.back().kind = Slot::Outcome;
        failed = expression(*onFailure, scope, depth + 1);
      }
      after = Array{"if", std::move(finish), take(0, transfer), std::move(failed)};
    } else if (checked)
      after = Array{"assert", std::move(finish), take(0, transfer)};
    else
      after = Array{"let", std::move(finish), take(1, transfer)};
    return Array{"let", std::move(body), std::move(after)};
  }

  Value sequence(const Array &block, size_t index, Scope scope, size_t depth,
                 bool transfer) try {
    charge(depth);
    require(index < block.size(), "a block must end with return");
    auto &a = block[index].array();
    require(!a.empty(), "empty statement");
    auto &op = a[0].string();
    auto arity = [&](size_t n) {
      require(a.size() == n + 1, "wrong operand count for " + op);
    };
    auto expr = [&](size_t n, bool move = false) {
      return expression(a[n], scope, depth + 1, move);
    };
    auto tail = [&] { return sequence(block, index + 1, scope, depth + 1, transfer); };
    if (op == "return") {
      arity(1);
      require(index + 1 == block.size(), "unreachable statement after return");
      return expr(1, transfer);
    }
    if (op == "require" || op == "return_if") {
      arity(2);
      auto test = expr(1), early = expr(2, transfer);
      if (op == "require")
        return Array{"if", std::move(test), tail(), std::move(early)};
      return Array{"if", std::move(test), std::move(early), tail()};
    }
    if (op == "ignore_result") {
      arity(2);
      auto &why = a[2].string();
      require(why.size() <= 256 && why.find_first_not_of(" \t\r\n") != std::string::npos,
              "ignore_result needs a nonblank justification of at most 256 bytes");
      auto test = Array{"is_ok", expr(1)};
      scope.add(Slot::Hidden);
      return Array{"let", Array{"if", std::move(test), true, false}, tail()};
    }
    if (op == "do") {
      arity(1);
      auto step = expr(1);
      scope.add(Slot::Hidden);
      return Array{"let", std::move(step), tail()};
    }
    if (op == "lease") {
      require(a.size() == 6 || a.size() == 7,
              "lease needs a name, acquisition, condition, release and discard");
      auto acquire = expr(2);
      scope.add(Slot::Named, binding(a[1]));
      auto body = tail();
      scope.add(Slot::Outcome);
      auto dispose = Array{"if", expr(3), expr(4), expr(5)};
      scope.slots.back().kind = Slot::Hidden;
      return Array{"let", std::move(acquire),
                   epilogue(std::move(body), std::move(dispose),
                            a.size() == 7 ? &a[6] : nullptr, scope, depth, transfer, true)};
    }
    if (op == "bind" || op == "using") {
      if (op == "bind")
        arity(2);
      else
        require(a.size() == 4 || a.size() == 5,
                "using needs a name, acquisition and cleanup");
      auto value = expr(2);
      scope.add(Slot::Named, binding(a[1]));
      auto rest = tail();
      if (op == "using")
        rest = cleanup(std::move(rest), a[3], a.size() == 5 ? &a[4] : nullptr, scope, depth,
                       transfer);
      return Array{"let", std::move(value), std::move(rest)};
    }
    if (op == "defer") {
      arity(1);
      return cleanup(tail(), a[1], nullptr, scope, depth, transfer, false);
    }
    if (op == "try") {
      require(a.size() == 3 || a.size() == 4, "try needs a binding and a result");
      auto value = expr(2);
      scope.add(Slot::Failure, binding(a[1]));
      Value failure;
      if (a.size() == 4)
        failure = expr(3, transfer);
      else {
        require(std::holds_alternative<Object>(result.data) && result.find("ok") &&
                    result.find("error"),
                "implicit propagation requires a result return type");
        duplicate(result.at("ok"));
        failure = Array{"error", result.at("ok"), Array{"unwrap_error", Array{"local", 0}}};
      }
      scope.slots.back().kind = Slot::Success;
      return Array{
          "let", std::move(value),
          Array{"if", Array{"is_ok", Array{"local", 0}}, tail(), std::move(failure)}};
    }
    if (op == "transaction") {
      require(a.size() >= 5 && a.size() <= 7,
              "transaction needs begin, commit, rollback and a failure value");
      auto start = expr(1), failed = expr(4, transfer);
      auto body = tail();
      scope.add(Slot::Outcome);
      auto success = a.size() >= 6 ? expr(5) : Value(Array{"is_ok", Array{"local", 0}});
      scope.slots.back().kind = Slot::Hidden;
      scope.add(Slot::Hidden);
      auto commit = expr(2), rollback = expr(3);
      scope.add(Slot::Hidden);
      // A failed commit and a failed body share a single rollback site.
      // No callback is repeated and commit is evaluated only on success.
      duplicate(failed);
      Value aborted;
      if (transfer) {
        scope.add(Slot::Hidden);
        aborted = Array{"let", Array{"drop", Array{"local", 2}}, expr(4, true)};
      } else
        aborted = expr(4);
      Value resolved = Array{"if", Array{"local", 1}, std::move(aborted), take(2, transfer)};
      if (a.size() == 7) {
        auto rollbackFailure = expr(6, transfer);
        if (transfer)
          rollbackFailure =
              Array{"let", Array{"drop", Array{"local", 2}}, std::move(rollbackFailure)};
        resolved =
            Array{"if", Array{"local", 0}, std::move(resolved), std::move(rollbackFailure)};
      }
      auto decision =
          Array{"if", Array{"if", Array{"local", 0}, std::move(commit), false},
                take(1, transfer), Array{"let", std::move(rollback), std::move(resolved)}};
      return Array{"if", std::move(start),
                   Array{"let", std::move(body),
                         Array{"let", std::move(success), std::move(decision)}},
                   std::move(failed)};
    }
    throw Error("flow", "unknown statement " + op);
  } catch (const Error &e) {
    throw detail::located(e, "body", root, index < block.size() ? block[index] : root);
  }
};
} // namespace

bool structuredBody(const Value &body) {
  // Look only at expression operands. An enum array literal can begin with
  // "match", for instance, and a dispatch label can be named "map".
  size_t remaining = MaxExpressionOperations;
  auto visit = [&](auto &self, const Value &term, size_t depth) -> bool {
    if (depth > MaxExpressionDepth || !remaining)
      return false; // Ordinary validation diagnoses the limit at its source.
    --remaining;
    auto *args = std::get_if<Array>(&term.data);
    if (!args || args->empty())
      return false;
    auto &op = args->front();
    if (op == "block" || op == "match" || higherOrderForm(op))
      return true;
    bool found = false;
    detail::eachOperand(term, [&](const Value &child, size_t, std::string_view) {
      if (!found)
        found = self(self, child, depth + 1);
    });
    return found;
  };
  try {
    return visit(visit, body, 0);
  } catch (const Error &) {
    // Let normal reference resolution or edge collection attach the path.
    return false;
  }
}

void expandStructured(Value &body, const Value &result) {
  if (!structuredBody(body))
    return;
  Expander expander{body, result};
  bool unresolved = false;
  detail::eachTypeReference(result, [&](const Value &) { unresolved = true; });
  body = expander.expression(body, Scope{}, 0, !unresolved && Type::parse(result).owner());
}

namespace {
struct Declaration {
  Effects effects;
  Capabilities calls;
  void inspect(const Value &body, size_t depth = 0) {
    if (depth > MaxExpressionDepth)
      throw Error("limit", "expression nesting exceeds 48");
    auto *args = std::get_if<Array>(&body.data);
    if (!args || args->empty())
      return;
    auto &op = args->front().string();
    effects.input |= op == "byte" || op == "input_length" || op == "input_view";
    effects.output |= op == "emit" || op == "emit_text" || op == "emit_bytes";
    if (!effects.memory)
      for (int i = int(Op::Allocate); i <= int(Op::Base64DecodeInto); ++i)
        if (op == name(Op(i))) {
          effects.memory = true;
          break;
        }
    detail::eachOperand(body, [&](const Value &child, size_t, std::string_view) {
      inspect(child, depth + 1);
    });
  }
  bool include(const Effects &other, const Capabilities &required, NodeID id) {
    auto original = effects;
    auto count = calls.size();
    effects.input |= other.input;
    effects.output |= other.output;
    effects.memory |= other.memory;
    for (auto &[key, sig] : required) {
      auto [it, added] = calls.try_emplace(key, sig);
      if (!added && it->second != sig)
        throw Error("capability", "conflicting inferred signatures for " + key, id.str());
      if (calls.size() > MaxCapabilities)
        throw Error("limit", "inferred capability count exceeds 32", id.str());
    }
    return original != effects || count != calls.size();
  }
};
} // namespace

std::vector<Node> inferDeclarations(const Snapshot &draft, const std::set<NodeID> &changed) {
  std::map<NodeID, Declaration> pending;
  for (auto id : changed) {
    auto *node = draft.find(id);
    if (node && node->kind == NodeKind::Function && node->payload.find("effects") &&
        node->payload.at("effects") == "infer")
      pending.try_emplace(id);
  }
  // Solve the least fixed point of the changed call graph, including cycles.
  // Existing signatures are explicit boundaries. We never infer the type
  // of a directly called external operation from examples.
  std::map<NodeID, std::vector<NodeID>> callers;
  std::deque<NodeID> work;
  for (auto &[id, entry] : pending) {
    try {
      auto &node = draft.at(id);
      auto payload = node.payload.object();
      payload["effects"] = Array{"memory"};
      auto signature =
          Signature::fromPayload(payload, [&](NodeID ref) { return readLayout(draft, ref); });
      entry.effects.memory = signature.hasCollections();
      entry.calls = std::move(signature.capabilities);
      for (const auto &[_, endpoint] : entry.calls)
        entry.effects.memory |= endpoint.hasCollections();
      entry.inspect(node.payload.at("body"));
      for (auto edge : node.dependencies) {
        if (edge.kind != DependencyKind::Implementation)
          continue;
        if (pending.contains(edge.target))
          callers[edge.target].push_back(id);
        else {
          auto callee = readSignature(draft, edge.target);
          entry.include(callee.effects, callee.capabilities, id);
        }
      }
      work.push_back(id);
    } catch (const Error &e) {
      throw e.atNode(id.str());
    }
  }
  while (!work.empty()) {
    auto id = work.front();
    work.pop_front();
    auto &entry = pending.at(id);
    for (auto caller : callers[id])
      if (pending.at(caller).include(entry.effects, entry.calls, caller))
        work.push_back(caller);
  }
  std::vector<Node> result;
  size_t remaining = MaxDescriptorCost;
  for (auto &[id, entry] : pending) {
    const auto &old = draft.at(id);
    auto payload = old.payload.object();
    payload["effects"] = entry.effects.value();
    if (!entry.calls.empty()) {
      auto &caps = payload.try_emplace("capabilities", Object{}).first->second;
      for (auto &[key, sig] : entry.calls) {
        if (caps.find(key))
          continue;
        auto cost = sig.result.descriptorCost() + key.size();
        for (auto &param : sig.parameters)
          cost += param.descriptorCost();
        if (cost > remaining)
          throw Error("limit", "inferred capability descriptors exceed 4 MiB", id.str());
        remaining -= cost;
        std::get<Object>(caps.data).emplace(key, sig.value());
      }
    }
    result.emplace_back(id, old.kind, std::move(payload), old.dependencies, old.metadata,
                        old.expressionIDs);
  }
  return result;
}
} // namespace graphc
