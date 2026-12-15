#include "graphc/API/JSON.h"
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

namespace graphc {
namespace {
llvm::json::Value toJSON(const Value &v) {
  if (v.isNull())
    return nullptr;
  if (auto *b = std::get_if<bool>(&v.data))
    return *b;
  if (auto *n = std::get_if<int64_t>(&v.data))
    return *n;
  if (auto *s = std::get_if<std::string>(&v.data))
    return llvm::json::isUTF8(*s) ? *s : llvm::json::fixUTF8(*s);
  if (auto *a = std::get_if<Array>(&v.data)) {
    llvm::json::Array result;
    result.reserve(a->size());
    for (const auto &item : *a)
      result.push_back(toJSON(item));
    return result;
  }
  llvm::json::Object result;
  for (const auto &[key, value] : v.object())
    result[key] = toJSON(value);
  return result;
}
} // namespace
std::string json(const Value &value) {
  std::string text;
  llvm::raw_string_ostream out(text);
  out << toJSON(value);
  return text;
}
} // namespace graphc
