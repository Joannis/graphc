#pragma once
#include "graphc/Semantics/Type.h"

namespace graphc::detail {
// A forward declaration does not yet determine the width or ownership of
// a record containing a reference. Only the resolved type may be used.
void checkLayoutSyntax(const Value &layout);

// Visit only reference slots in descriptors. Record field names, enum labels
// and the data of a literal must never be treated as node references.
template <class V, class Visitor>
void eachTypeReference(V &type, const Visitor &visit, size_t depth = 0) {
  if (depth > MaxTypeDepth + 1)
    throw Error("limit", "structural type nesting exceeds 8");
  auto *fields = std::get_if<Object>(&type.data);
  if (!fields)
    return;
  if (fields->size() == 1 && fields->contains("ref")) {
    visit(fields->at("ref"));
  } else if (fields->contains("variant")) {
    if (auto *cases = std::get_if<Object>(&fields->at("variant").data))
      for (auto &[tag, item] : *cases)
        if (auto *members = std::get_if<Object>(&item.data))
          for (auto &[label, member] : *members)
            eachTypeReference(member, visit, depth + 1);
  } else if (fields->size() == 1 && fields->contains("record")) {
    auto *members = std::get_if<Object>(&fields->at("record").data);
    if (members)
      for (auto &[key, child] : *members)
        eachTypeReference(child, visit, depth + 1);
  } else if (fields->size() == 2 && fields->contains("array")) {
    eachTypeReference(fields->at("array"), visit, depth + 1);
  } else if (fields->size() == 1 && fields->contains("map")) {
    if (auto *types = std::get_if<Array>(&fields->at("map").data))
      for (auto &item : *types)
        eachTypeReference(item, visit, depth + 1);
  } else if (fields->size() == 1 && (fields->contains("view") || fields->contains("mut") ||
                                     fields->contains("set"))) {
    eachTypeReference(fields->begin()->second, visit, depth + 1);
  } else if (fields->size() <= 2 && fields->contains("vector")) {
    eachTypeReference(fields->at("vector"), visit, depth + 1);
  } else if (fields->size() == 2 && fields->contains("ok") && fields->contains("error")) {
    eachTypeReference(fields->at("ok"), visit, depth + 1);
    eachTypeReference(fields->at("error"), visit, depth + 1);
  }
}

template <class V, class Visitor>
void eachInterfaceReference(V &value, const Visitor &visit) {
  auto *sig = std::get_if<Object>(&value.data);
  if (!sig)
    return;
  if (sig->contains("params"))
    if (auto *args = std::get_if<Array>(&sig->at("params").data))
      for (auto &arg : *args)
        eachTypeReference(arg, visit);
  if (sig->contains("result"))
    eachTypeReference(sig->at("result"), visit);
}

template <class V, class Visitor>
void eachSignatureReference(V &payload, const Visitor &visit) {
  auto *fields = std::get_if<Object>(&payload.data);
  if (!fields || !fields->contains("interface"))
    return;
  eachInterfaceReference(fields->at("interface"), visit);
  if (fields->contains("capabilities"))
    if (auto *caps = std::get_if<Object>(&fields->at("capabilities").data))
      for (auto &[name, value] : *caps)
        eachInterfaceReference(value, visit);
}

template <class V, class Visitor>
void eachConstructorReference(V &expr, const Visitor &visit) {
  auto *args = std::get_if<Array>(&expr.data);
  if (!args || args->size() < 2)
    return;
  auto &name = args->front().string();
  if (name == "literal" || name == "ok" || name == "error" || name == "vector" ||
      name == "cast" || name == "alloc" || name == "base64_encode" || name == "variant")
    eachTypeReference((*args)[1], visit);
}
} // namespace graphc::detail
