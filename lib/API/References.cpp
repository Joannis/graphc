#include "References.h"
#include "../Semantics/Body.h"
#include "../Semantics/TypeReferences.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Runtime/Async.h"
#include "graphc/Semantics/Flow.h"
#include "graphc/Semantics/Module.h"
#include <set>

namespace graphc::api {
namespace {
constexpr size_t MaxRefs = 256;

void checkName(std::string_view name) {
  if (!Type::validLabel(name))
    throw Error("reference", "batch names require 1..63 ASCII letters, digits or underscores "
                             "starting with a letter");
}

Value *field(Value &value, std::string_view key) {
  auto *fields = std::get_if<Object>(&value.data);
  if (!fields)
    return nullptr;
  auto it = fields->find(key);
  return it == fields->end() ? nullptr : &it->second;
}

template <typename Visit>
void eachFieldValue(Value &owner, std::string_view key, Visit visit) {
  auto *items = field(owner, key);
  if (!items)
    return;
  if (auto *array = std::get_if<Array>(&items->data))
    for (auto &item : *array)
      visit(item);
}

// Only visit known UUID positions. A byte string, display name, enum,
// metadata value or opaque payload may legitimately contain "$name".
struct Resolver {
  const Object &bindings;

  std::string resolve(std::string_view value) const {
    if (!value.starts_with('$'))
      return std::string(value);
    value.remove_prefix(1);
    checkName(value);
    auto it = bindings.find(value);
    if (it == bindings.end())
      throw Error("reference", "unknown batch reference $" + std::string(value));
    return it->second.string();
  }

  void bind(Value &value) const {
    auto *s = std::get_if<std::string>(&value.data);
    if (s && s->starts_with('$'))
      *s = resolve(*s);
  }

  void bind(Value &value, std::string_view key) const {
    if (auto *v = field(value, key))
      bind(*v);
  }

  void test(Value &value) const {
    bind(value, "subject");
    for (auto key : {"input", "expected_output"})
      if (auto *v = field(value, key))
        bind(*v, "fixture");
  }

  void body(Value &root, Value &expr, size_t depth = 0) const try {
    if (depth > MaxExpressionDepth)
      throw Error("limit", "expression nesting exceeds 48");
    auto *args = std::get_if<Array>(&expr.data);
    if (!args || args->size() < 2)
      return;
    auto &op = args->front().string();
    if (op == "call" || op == "const")
      bind((*args)[1]);
    detail::eachConstructorReference(expr, [&](Value &ref) { bind(ref); });
    detail::eachOperand(
        expr, [&](Value &child, size_t, std::string_view) { body(root, child, depth + 1); });
  } catch (const Error &e) {
    if (e.location)
      throw;
    throw detail::located(e, "body", root, expr);
  }

  void function(Value &value) const {
    if (auto *tasks = field(value, "tasks")) {
      eachFieldValue(*tasks, "spawn", [&](Value &job) { bind(job, "call"); });
      if (auto *join = field(*tasks, "join"))
        bind(*join, "call");
    }
    if (auto *expr = field(value, "body"))
      body(*expr, *expr);
  }

  void exports(Value &payload) const {
    if (!Module::reserved(payload))
      return;
    auto *api = field(payload, "interface");
    auto *items = api ? field(*api, "exports") : nullptr;
    auto *entries = items ? std::get_if<Object>(&items->data) : nullptr;
    if (!entries)
      return;
    for (auto &[label, descriptor] : *entries) {
      bind(descriptor, "target");
      if (auto *pins = field(descriptor, "contracts")) {
        Object resolved;
        for (auto &[id, revision] : pins->object())
          if (!resolved.emplace(resolve(id), revision).second)
            throw Error("reference", "duplicate contract pin after batch resolution");
        *pins = std::move(resolved);
      }
    }
  }

  void payload(NodeKind kind, Value &data) const {
    switch (kind) {
    case NodeKind::Type:
      if (TypeDefinition::reserved(data))
        if (auto *layout = field(data, "layout"))
          detail::eachTypeReference(*layout, [&](Value &ref) { bind(ref); });
      break;
    case NodeKind::Constant:
      if (Constant::reserved(data))
        if (auto *resources = field(data, "resources"))
          if (auto *type = field(*resources, "type"))
            detail::eachTypeReference(*type, [&](Value &ref) { bind(ref); });
      break;
    case NodeKind::Function:
      detail::eachSignatureReference(data, [&](Value &ref) { bind(ref); });
      if (auto *expr = field(data, "body"); expr && structuredBody(*expr)) {
        expandStructured(*expr, data.at("interface").at("result"));
        std::get<Object>(data.data).try_emplace("effects", "infer");
      }
      function(data);
      break;
    case NodeKind::Test:
      test(data);
      break;
    case NodeKind::Proof:
      bind(data, "contract");
      break;
    case NodeKind::Contract:
      bind(data, "subject");
      eachFieldValue(data, "arena_calls", [&](Value &id) { bind(id); });
      if (auto *instance = field(data, "instance"))
        bind(*instance, "generic");
      if (auto *claim = field(data, "contract"))
        eachFieldValue(*claim, "assumptions", [&](Value &id) { bind(id); });
      break;
    case NodeKind::Environment:
      if (auto *tag = field(data, "format"); tag && *tag == AsyncPlan::Format)
        eachFieldValue(data, "handlers", [&](Value &id) { bind(id); });
      else if (tag && *tag == tensor::Format)
        eachFieldValue(data, "steps", [&](Value &step) {
          bind(step, "kernel");
          bind(step, "product");
        });
      break;
    case NodeKind::Module:
      exports(data);
      break;
    default:
      break;
    }
  }
};
} // namespace

Object bindReferences(const Value &request) {
  Object refs;
  if (auto *supplied = request.find("refs")) {
    if (supplied->object().size() > MaxRefs)
      throw Error("limit", "at most 256 batch references");
    for (auto &[key, id] : supplied->object()) {
      checkName(key);
      refs.emplace(key, NodeID::parse(id.string()).str());
    }
  }
  std::set<std::string_view> declarations;
  for (auto &change : request.at("changes").array()) {
    auto &op = change.at("op").string();
    if (op != "graph.create" && op != "graph.add_test")
      continue;
    auto *id = change.at("args").find("id");
    if (!id || !id->string().starts_with('$'))
      continue;
    auto key = std::string_view(id->string()).substr(1);
    checkName(key);
    if (!declarations.insert(key).second)
      throw Error("reference", "duplicate batch declaration $" + std::string(key));
    if (refs.contains(key))
      continue;
    if (request.find("if_review"))
      throw Error("review", "supply the refs from graph.preview");
    if (refs.size() == MaxRefs)
      throw Error("limit", "at most 256 batch references");
    refs.emplace(key, NodeID::random().str());
  }
  return refs;
}

void resolveReferences(const Object &refs, const Transaction &draft, std::string_view action,
                       Value &args) {
  Resolver resolver{refs};
  resolver.bind(args, "id");
  if (action == "graph.remove")
    return;
  if (action == "graph.add_test") {
    resolver.test(args);
    return;
  }
  auto *id = args.find("id");
  try {
    if (auto *data = field(args, "payload")) {
      if (action == "graph.create")
        resolver.payload(nodeKind(args.at("kind").string()), *data);
      else if (auto *old = draft.find(NodeID::parse(args.at("id").string())))
        resolver.payload(old->kind, *data);
    }
    if (auto *expr = field(args, "body");
        action == "graph.mutate" && expr && structuredBody(*expr))
      if (auto *old = draft.find(NodeID::parse(args.at("id").string()));
          old && old->kind == NodeKind::Function)
        expandStructured(*expr, old->payload.at("interface").at("result"));
    resolver.function(args);
    eachFieldValue(args, "edits", [&](Value &edit) { resolver.function(edit); });
    eachFieldValue(args, "dependencies", [&](Value &edge) { resolver.bind(edge, "target"); });
  } catch (const Error &e) {
    if (id)
      throw e.atNode(id->string());
    throw;
  }
}

} // namespace graphc::api
