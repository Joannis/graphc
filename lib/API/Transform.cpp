#include "CallPaths.h"
#include "Refactor.h"

namespace graphc::api::structural {
namespace {
struct Match {
  Expression *root;
  Captures captures;
};

std::vector<Match> select(Tree &tree, const Selector &selector, std::string_view overlap) {
  std::vector<Match> selected;
  auto visit = [&](auto &self, Expression &site) -> void {
    Captures captures;
    bool match = selector.matches(tree, site, captures);
    auto previous = selected.size();
    if (!match || overlap != "outermost")
      for (auto &child : site.operands)
        self(self, child);
    if (!match)
      return;
    if (previous == selected.size())
      selected.push_back({&site, std::move(captures)});
    else if (overlap != "innermost")
      throw Error("overlap", "nested matches require overlap outermost or innermost",
                  tree.node.id.str());
  };
  visit(visit, tree.body);
  return selected;
}

class Replacement {
public:
  Replacement(const Value &value, const Selector &selector)
      : pattern(detail::split(value, {}, "")) {
    auto validate = [&](auto &self, const Expression &site) -> void {
      if (std::holds_alternative<Object>(site.operation.data)) {
        fields(site.operation, {"use"});
        auto &label = site.operation.at("use").string();
        if (!selector.names.contains(label))
          throw Error("pattern", "unknown template binding " + label);
      }
      for (const auto &child : site.operands)
        self(self, child);
    };
    validate(validate, pattern);
  }

  Expression apply(const Match &match, Expansion &budget) const {
    std::set<std::string> used;
    bool movedRoot = false;
    auto build = [&](auto &self, const Expression &site, size_t depth) -> Expression {
      if (std::holds_alternative<Object>(site.operation.data)) {
        const auto &name = site.operation.at("use").string();
        auto &capture = match.captures.at(name);
        movedRoot |= capture.site == match.root;
        budget.charge(*capture.site);
        auto copy = *capture.site;
        rebase(copy, capture.depth, depth);
        // Only one use can carry the original identities.
        if (!used.insert(name).second)
          forget(copy);
        return copy;
      }
      budget.charge(site.operation);
      auto result = generated(site.operation);
      for (size_t i = 0; i < site.operands.size(); ++i)
        result.operands.push_back(self(self, site.operands[i], depth + bindings(site, i)));
      return result;
    };
    auto result = build(build, pattern, 0);
    // Wrapping a whole bound occurrence moves its identity to the operand.
    // A replacement operation otherwise takes the selected site's identity.
    if (!movedRoot && !std::holds_alternative<Object>(pattern.operation.data))
      inherit(result, *match.root);
    return result;
  }

private:
  Expression pattern;
  static void forget(Expression &site) {
    inherit(site, generated({}));
    for (auto &child : site.operands)
      forget(child);
  }
};

bool simple(Op op) {
  return op == Op::Argument || op == Op::Local || op == Op::Integer || op == Op::Boolean ||
         op == Op::Literal || op == Op::Constant;
}

struct Helper {
  Signature sig;
  Value body;
};

// Build the helper and one call in a single traversal. Only captures are
// evaluated before the new call. A retained guard or nontrivial operation
// prevents later fallible or effectful expressions from being hoisted.
class Outline {
public:
  Outline(const Tree &tree, const Match &match) : tree(tree) {
    helper.sig.result = tree.typed(*match.root).type;
    for (const auto &[label, capture] : match.captures) {
      if (capture.site == match.root)
        throw Error("pattern", "select an operation around the capture to extract",
                    tree.node.id.str());
      holes.insert(capture.site->id);
      for (auto *site : capture.repeated)
        holes.insert(site->id);
    }
    helper.body = assemble(visit(*match.root, 0, true));
    if (helper.sig.inputWidth() > MaxSlots)
      throw Error("signature", "helper inputs exceed 64 scalar slots", tree.node.id.str());
  }

  Expression call(NodeID target, const Expression &root) {
    Array operation{"call", target.str()};
    operation.resize(arguments.size() + 2);
    auto site = generated(std::move(operation), std::move(arguments));
    inherit(site, root);
    return site;
  }

  Helper helper;

private:
  const Tree &tree;
  std::set<NodeID> holes;
  std::vector<Expression> arguments;
  std::map<std::pair<Op, size_t>, size_t> free;
  bool barrier = false;

  Expression parameter(const Expression &source, size_t depth, bool borrow) {
    if (arguments.size() >= MaxParameters)
      throw Error("signature", "helper needs more than 8 parameters", tree.node.id.str());
    auto index = arguments.size();
    auto arg = source;
    rebase(arg, depth, 0);
    auto type = tree.typed(source).type;
    if (borrow) {
      arg = generated(Array{"borrow", Value{}}, {std::move(arg)});
      type = Type::view(type);
    }
    arguments.emplace_back(std::move(arg));
    helper.sig.parameters.push_back(type);
    helper.sig.effects.memory |= type.collection();
    return generated(Array{"arg", index});
  }

  Expression visit(const Expression &site, size_t depth, bool strict,
                   const Expr *parent = nullptr) {
    const auto &expr = tree.typed(site);
    if (holes.contains(site.id)) {
      if ((!strict || barrier) && !simple(expr.op))
        throw Error("order", "capture would move ahead of a guard or another operation",
                    tree.node.id.str());
      // A repeated named operand can have effects. Preserve each evaluation.
      return parameter(site, depth, needsViewCapture(expr, parent, tree.node.id));
    }
    if (expr.op == Op::Argument ||
        (expr.op == Op::Local && static_cast<size_t>(expr.number) >= depth)) {
      auto borrow = needsViewCapture(expr, parent, tree.node.id);
      auto index = static_cast<size_t>(expr.number) - (expr.op == Op::Local ? depth : 0);
      auto [existing, fresh] = free.emplace(std::pair{expr.op, index}, arguments.size());
      if (fresh)
        return parameter(site, depth, borrow);
      return generated(Array{"arg", existing->second});
    }

    auto &sig = helper.sig;
    sig.effects.memory |= expr.memoryOperation() || expr.type.collection();
    if (expr.op == Op::Call) {
      const auto &callee = tree.function.callees.at(expr.target);
      sig.effects.input |= callee.effects.input;
      sig.effects.output |= callee.effects.output;
      sig.effects.memory |= callee.effects.memory;
      sig.capabilities.insert(callee.capabilities.begin(), callee.capabilities.end());
    } else if (expr.op == Op::External) {
      sig.capabilities.emplace(expr.capability,
                               tree.function.sig.capabilities.at(expr.capability));
    } else if (expr.op == Op::Emit || expr.op == Op::EmitBytes)
      sig.effects.output = true;
    else if (expr.op == Op::Byte || expr.op == Op::InputLength || expr.op == Op::InputView)
      sig.effects.input = true;

    auto result = generated(site.operation);
    for (size_t i = 0; i < site.operands.size(); ++i) {
      bool guarded =
          i && (expr.op == Op::If || expr.op == Op::Assert || expr.op == Op::Fold ||
                expr.op == Op::TryAllocate || expr.op == Op::Each || expr.op == Op::Mut);
      result.operands.push_back(
          visit(site.operands[i], depth + bindings(site, i), strict && !guarded, &expr));
    }
    barrier |= !simple(expr.op);
    return result;
  }
};
} // namespace

Object transform(Plan &plan, Engine &engine, const Value &step, bool extract) {
  const auto &snapshot = engine.view();
  Selector selector(snapshot, step);
  if (!selector.selectsTree() && !step.find("operation") && !step.find("target") &&
      !step.find("capability"))
    throw Error("field", "supply a structural selector");
  auto overlap = text(step, "overlap", "reject");
  if (overlap != "reject" && overlap != "outermost" && overlap != "innermost")
    throw Error("field", "expected overlap reject, outermost or innermost");
  std::optional<Replacement> replacement;
  std::optional<Helper> helper;
  NodeID helperID;
  if (extract) {
    auto &name = step.at("name").string();
    if (name.empty() || name.size() > 256)
      throw Error("limit", "helper name requires 1..256 bytes");
    if (step.find("helper_id"))
      helperID = id(step, "helper_id");
  } else
    replacement.emplace(step.at("replacement"), selector);

  size_t count = 0, changed = 0;
  auto candidates = selector.candidates(snapshot, step);
  for (auto subject : candidates) {
    Tree tree(engine, subject);
    auto matches = select(tree, selector, overlap);
    if (matches.empty())
      continue;
    Expansion budget;
    for (auto &match : matches) {
      if (extract) {
        Outline outline(tree, match);
        if (!helper) {
          helper.emplace(std::move(outline.helper));
          // Neither the display name nor a review guard should change the
          // semantic result of the same extraction.
          if (!step.find("helper_id"))
            helperID = NodeID::named(
                encode(Array{"graphc.extract/1", snapshot.digest().hex(), subject.str(),
                             helper->sig.description(), helper->body}));
          if (snapshot.find(helperID))
            throw Error("exists", "helper already exists", helperID.str());
        } else if (helper->sig != outline.helper.sig || helper->body != outline.helper.body)
          throw Error("pattern", "matches do not share one helper body and signature",
                      subject.str());
        *match.root = outline.call(helperID, *match.root);
      } else
        *match.root = replacement->apply(match, budget);
    }
    count += matches.size();
    ++changed;
    plan.put(rebuild(tree.node, tree.body, tree.node.payload.object()));
  }
  Object info{
      {"matches", count}, {"functions", changed}, {"functions_scanned", candidates.size()}};
  if (helper) {
    auto node = makeFunction(helperID, helper->sig, std::move(helper->body),
                             Object{{"name", step.at("name")}});
    plan.put(node);
    // Inspect the combined candidate, including all new edges and any
    // cycle introduced between two callers through the shared helper.
    auto candidate = plan.draft.preview();
    auto depth = CallPaths(candidate, true).longest(helperID) +
                 CallPaths(candidate, false).longest(helperID) - 1;
    if (depth > MaxCallDepth)
      throw Error("depth", "new helper could exceed the 256 frame depth limit",
                  helperID.str());
    info["depth_bound"] = depth;
    info["helper"] = summary(node);
    info["signature"] = helper->sig.description();
  }
  return info;
}
} // namespace graphc::api::structural
