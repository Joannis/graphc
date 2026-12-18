#include "../Runtime/Native.h"
#include "../Semantics/Body.h"
#include "graphc/Packages/Native.h"
#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace graphc::host {
namespace {
// Refine the portable handle layout into nominal references at the point
// where the complete program and its approved native contracts are known.
// Token zero represents all non-resource values. Copying a handle does not
// create a second owner. Retaining creates an independent ticket.
using Token = unsigned;
struct Owner {
  std::string adapter, resource, lifetime, state, origin;
  Token group;
  NodeID function;
  const Value *site; // Stable in the immutable program for the duration of this check.
  bool operator==(const Owner &) const = default;
};
using Live = std::map<Token, Owner>;
struct Rule {
  std::string lifetime = "owned", from, to;
};
Rule parseRule(const std::string &name, Import &op, const Value &value) {
  auto mode = op.ownership;
  Rule rule;
  auto invalid = [&] { throw Error("resource_protocol", "invalid protocol for " + name); };
  if (mode == Ownership::Value || value.object().empty())
    invalid();
  for (auto &[key, item] : value.object()) {
    if (key == "from" && mode != Ownership::Create && Type::validLabel(item.string()))
      rule.from = item.string();
    else if (key == "to" && mode != Ownership::Release && Type::validLabel(item.string()))
      rule.to = item.string();
    else if (key == "lifetime" && mode == Ownership::Create &&
             (item == "shared" || item == "owned" || item == "lease"))
      rule.lifetime = item.string();
    else if (key == "retain" && mode == Ownership::Borrow && item.boolean() &&
             op.signature.parameters.size() == 1 &&
             op.signature.result == packages::nativeHandle())
      op.ownership = Ownership::Retain;
    else if (key == "discard" && mode == Ownership::Release && item.boolean())
      op.ownership = Ownership::Discard;
    else
      invalid();
  }
  if (op.ownership == Ownership::Retain && !rule.to.empty())
    invalid();

  if (rule.lifetime == "lease" && !op.signature.parameters.empty())
    invalid();
  return rule;
}

struct Scope {
  NodeID function;
  std::vector<Token> args, locals;
};

struct Checker {
  const Snapshot &program;
  NativePlan &plan;
  std::map<std::string, Rule> rules;
  Live live;
  unsigned issued = 0, visits = 0;
  std::set<NodeID> active;
  std::map<NodeID, bool> impure;

  void configure(const Value &spec, bool service) {
    for (auto &[name, value] : spec.object()) {
      auto found = plan.bindings.find(name);
      if (found == plan.bindings.end())
        throw Error("resource_protocol", "unbound resource operation " + name);
      auto &binding = found->second;
      auto &op = binding.operation;
      auto &rule = rules[name];
      rule = parseRule(name, op, value);
      if (rule.lifetime == "lease") {
        if (!service || plan.pool)
          throw Error("resource_protocol",
                      "expected one zero-argument lease creator per service");
        op.ownership = Ownership::Lease;
        plan.pool = true;
      }
    }
  }

  [[noreturn]] void reject(NodeID id, std::string code, std::string reason) const {
    throw Error(std::move(code), std::move(reason), id.str());
  }

  Token invoke(NodeID id, const Value &site, const std::string &name,
               const std::vector<Token> &args) {
    auto &binding = plan.bindings.at(name);
    auto &op = binding.operation;
    auto mode = op.ownership;
    auto &rule = rules[name];
    bool consumes =
        mode != Ownership::Create && mode != Ownership::Lease && mode != Ownership::Value;
    for (size_t i = consumes ? 1 : 0; i < args.size(); ++i)
      if (args[i])
        reject(id, "resource_escape", "unexpected handle argument to " + name);
    if (mode == Ownership::Value)
      return 0;
    if (!consumes) {
      if (live.size() >= plan.maxResources)
        reject(id, "resource_limit", "simultaneous owners exceed max_resources at " + name);
      if (mode == Ownership::Lease)
        for (auto &[_, owner] : live)
          if (owner.lifetime == "lease")
            reject(id, "resource_limit", "one outstanding connection lease per step");
      ++issued;
      live.emplace(issued, Owner{binding.adapter, op.resource, rule.lifetime, rule.to, name,
                                 issued, id, &site});
      return issued;
    }
    auto it = live.find(args.front());
    if (it == live.end() || it->second.adapter != binding.adapter ||
        it->second.resource != op.resource)
      reject(id, "resource_lifetime", "expected live " + op.resource + " for " + name);
    auto &owner = it->second;
    if (!rule.from.empty() && owner.state != rule.from)
      reject(id, "resource_state", name + " requires " + rule.from + ", got " + owner.state);
    if (mode == Ownership::Borrow && op.signature.result == packages::nativeHandle())
      reject(id, "resource_protocol", "a borrowed handle result requires an explicit retain");
    if (mode == Ownership::Retain) {
      if (owner.lifetime != "shared")
        reject(id, "resource_lifetime", "retain requires shared ownership");
      if (live.size() >= plan.maxResources)
        reject(id, "resource_limit", "retain exceeds max_resources");
      auto ticket = owner;
      ticket.origin = name;
      ticket.function = id;
      ticket.site = &site;
      live.emplace(++issued, std::move(ticket));
      return issued;
    }
    if (mode == Ownership::Release || mode == Ownership::Discard) {
      if (mode == Ownership::Discard && owner.lifetime != "lease")
        reject(id, "resource_lifetime", "discard requires a lease");
      live.erase(it);
    } else if (!rule.to.empty()) {
      for (auto &[_, other] : live)
        if (other.group == owner.group)
          other.state = rule.to;
    }
    return 0;
  }

  Token call(NodeID id, std::vector<Token> args, unsigned depth) {
    for (auto token : args)
      if (token && !live.contains(token))
        reject(id, "resource_lifetime", "call receives a released handle");
    auto [it, fresh] = impure.try_emplace(id);
    if (fresh)
      it->second = !readSignature(program, id).capabilities.empty();
    if (!it->second && std::ranges::all_of(args, [](Token t) { return !t; }))
      return 0;
    if (!active.insert(id).second)
      reject(id, "resource_unknown", "recursive resource flow needs a summary");
    Scope frame{id, std::move(args), {}};
    auto token = evaluate(program.at(id).payload.at("body"), frame, depth + 1);
    active.erase(id);
    return token;
  }

  Token evaluate(const Value &expr, Scope &scope, unsigned depth) try {
    auto id = scope.function;
    if (++visits > 250000 || depth > 256)
      reject(id, "resource_unknown", "resource analysis budget exceeded");
    auto *items = std::get_if<Array>(&expr.data);
    if (!items)
      return 0;
    const auto &a = *items;
    const auto &op = a.at(0).string();
    auto child = [&](size_t i) { return evaluate(a.at(i), scope, depth + 1); };
    if (op == "local" || op == "arg") {
      size_t i = a.at(1).unsignedInteger();
      Token ref =
          op == "arg" ? scope.args.at(i) : scope.locals.at(scope.locals.size() - 1 - i);
      if (ref && !live.contains(ref))
        reject(id, "resource_lifetime", "use after release");
      return ref;
    }
    if (op == "let") {
      auto value = child(1);
      scope.locals.push_back(value);
      auto result = child(2);
      scope.locals.pop_back();
      return result;
    }
    if (op == "if" || op == "try_alloc") {
      if (child(1))
        reject(id, "resource_escape", "resource as a guard");
      auto initial = live;
      if (op == "try_alloc")
        scope.locals.push_back(0);
      auto yes = child(2);
      if (op == "try_alloc")
        scope.locals.pop_back();
      auto accepted = std::exchange(live, std::move(initial));
      auto no = child(3);
      if (live != accepted || yes != no)
        reject(id, "resource_join",
               "branches disagree on live owners, state or handle result");
      return yes;
    }
    std::vector<Token> args;
    detail::eachOperand(expr, [&](const Value &value, size_t index, std::string_view) {
      unsigned bind = (op == "each" && index == 3)   ? 3
                      : (op == "fold" && index == 4) ? 2
                      : (op == "mut" && index == 2)  ? 1
                                                     : 0;
      bool repeat = bind > 1;
      Live before;
      if (repeat)
        before = live;
      scope.locals.resize(scope.locals.size() + bind);
      auto token = evaluate(value, scope, depth + 1);
      scope.locals.resize(scope.locals.size() - bind);
      if (repeat && before != live)
        reject(id, "resource_join", "loop back edge changes resource lifetime or state");
      if (token && op != "call" && op != "external")
        reject(id, "resource_escape",
               "cannot project, store or transform a resource with " + op);
      args.push_back(token);
    });
    if (op == "external")
      return invoke(id, expr, a.at(1).string(), args);
    if (op == "call")
      return call(NodeID::parse(a.at(1).string()), std::move(args), depth);
    return 0;
  } catch (const Error &error) {
    if (error.location || error.node != scope.function.str())
      throw;
    throw detail::located(error, "body", program.at(scope.function).payload.at("body"), expr);
  }
};
} // namespace

void validateProtocol(const std::string &name, Import op, const Value &rule) {
  (void)parseRule(name, op, rule);
}

void checkLifetimes(const Snapshot &program, NodeID entry, NativePlan &plan,
                    const Value &protocols, bool service) {
  Checker checker{program, plan, {}, {}, 0, 0, {}, {}};
  checker.configure(protocols, service);
  auto sig = readSignature(program, entry);
  if (checker.call(entry, std::vector<Token>(sig.parameters.size()), 0))
    throw Error("resource_escape", "a handle expires at invocation return", entry.str());
  if (!checker.live.empty()) {
    const auto &owner = checker.live.begin()->second;
    Error error("unreleased_resource",
                "release " + owner.resource + " acquired by " + owner.origin +
                    " on every exit with using or lease",
                owner.function.str());
    throw detail::located(error, "body", program.at(owner.function).payload.at("body"),
                          *owner.site);
  }
}
} // namespace graphc::host
