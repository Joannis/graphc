#pragma once
#include "graphc/Graph/Value.h"
#include <algorithm>

namespace graphc::detail {
inline bool validLabel(std::string_view s) {
  auto letter = [](char c) { return ('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z'); };
  return !s.empty() && s.size() <= 63 && letter(s.front()) &&
         std::all_of(s.begin(), s.end(),
                     [&](char c) { return letter(c) || c == '_' || ('0' <= c && c <= '9'); });
}

// Source expression order agrees with Expr::inputs. A literal is one source
// expression even when the checker represents its bits as multiple constants.
// Only expression positions are addressable. Attribute and data slots are opaque.
template <class V, class Visitor> void eachOperand(V &source, Visitor visit) {
  auto *args = std::get_if<Array>(&source.data);
  if (!args || args->size() < 2)
    return;
  const auto &op = args->front().string();
  if (op == "literal" || op == "const" || op == "arg" || op == "local" || op == "emit_text" ||
      op == "text_literal" || op == "bytes_literal")
    return;
  if (op == "case_index" || op == "is_case" || op == "case_field") {
    visit((*args)[1], 1, std::string_view{});
    return;
  }
  if (op == "record" || op == "variant") {
    size_t index = op == "record" ? 1 : 3;
    if (args->size() <= index)
      throw Error("type", "missing constructor fields");
    auto *fields = std::get_if<Object>(&(*args)[index].data);
    if (!fields)
      throw Error("type", "expected record fields");
    for (auto &[key, child] : *fields) {
      if (!validLabel(key))
        throw Error("type", "invalid record field label");
      visit(child, index, std::string_view(key));
    }
    return;
  }
  size_t first = 1;
  if (op == "vector")
    first = 3;
  else if (op == "call" || op == "external" || op == "fold" || op == "ok" || op == "error" ||
           op == "string" || op == "cast" || op == "alloc" || op == "base64_encode")
    first = 2;
  for (size_t i = first; i < args->size(); ++i)
    if (i != 2 || (op != "field" && op != "with" && op != "sort_by" && op != "put_field"))
      visit((*args)[i], i, std::string_view{});
}

inline std::string childPath(std::string_view parent, size_t index, std::string_view field) {
  auto path = std::string(parent) + "/" + std::to_string(index);
  if (!field.empty())
    path += "/" + std::string(field);
  return path;
}

} // namespace graphc::detail
