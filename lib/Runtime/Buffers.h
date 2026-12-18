#pragma once

#include "graphc/Semantics/Function.h"

namespace graphc::detail {
inline std::string encodeBuffer(const Type &type, const Value &value, size_t limit) {
  std::string bytes;
  if (type.storage().kind() == Type::Kind::Text) {
    type.validate(value);
    bytes = value.string();
  } else
    bytes = type.encodeCollection(value);
  if (bytes.size() > limit)
    throw Error("capability_limit", "value exceeds the declared external buffer limit");
  return bytes;
}

inline Value decodeBuffer(const Type &type, std::string_view bytes) {
  if (type.storage().kind() != Type::Kind::Text)
    return type.decodeCollection(bytes);
  Value text{std::string(bytes)};
  type.validate(text);
  return text;
}
} // namespace graphc::detail
