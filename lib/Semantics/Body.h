#pragma once
#include "graphc/Semantics/Function.h"

namespace graphc::detail {
// Source expression order agrees with Expr::inputs. A literal is one source
// expression even when the checker represents its bits as multiple constants.
// Only expression positions are addressable. Attribute and data slots are opaque.
template <class V, class Visitor> void eachOperand(V &source, Visitor visit) {
  auto *args = std::get_if<Array>(&source.data);
  if (!args || args->size() < 2)
    return;
  const auto &op = args->front().string();
  if (op == "literal" || op == "const" || op == "arg" || op == "local")
    return;
  if (op == "record") {
    auto *fields = std::get_if<Object>(&(*args)[1].data);
    if (!fields)
      throw Error("type", "expected record fields");
    for (auto &[key, child] : *fields) {
      if (!Type::validLabel(key))
        throw Error("type", "invalid record field label");
      visit(child, 1, std::string_view(key));
    }
    return;
  }
  size_t first = op == "call" || op == "fold" || op == "ok" || op == "error" ? 2 : 1;
  for (size_t i = first; i < args->size(); ++i)
    if (i != 2 || (op != "field" && op != "with"))
      visit((*args)[i], i, std::string_view{});
}

inline std::string childPath(std::string_view parent, size_t index, std::string_view field) {
  auto path = std::string(parent) + "/" + std::to_string(index);
  if (!field.empty())
    path += "/" + std::string(field);
  return path;
}

std::optional<DiagnosticLocation> location(std::string_view field, const Value &root,
                                           const Value &site);
Error located(const Error &error, std::string_view field, const Value &root,
              const Value &site);
} // namespace graphc::detail
