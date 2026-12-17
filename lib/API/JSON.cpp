#include "graphc/API/JSON.h"
#include <charconv>
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

namespace graphc {
namespace {
// Preserve the distinction between an integer and a binary64 literal even
// when the shortest decimal representation of the latter has no exponent.
void writeJSON(llvm::json::OStream &out, const Value &v) {
  if (v.isNull())
    out.value(nullptr);
  else if (auto *b = std::get_if<bool>(&v.data))
    out.value(*b);
  else if (auto *n = std::get_if<int64_t>(&v.data))
    out.value(*n);
  else if (auto *n = std::get_if<uint64_t>(&v.data))
    out.value(*n);
  else if (std::holds_alternative<double>(v.data)) {
    char buffer[32];
    auto [end, error] =
        std::to_chars(buffer, buffer + sizeof(buffer), v.real(), std::chars_format::general);
    if (error != std::errc{})
      throw Error("json", "unable to format binary64 value");
    std::string_view text(buffer, end - buffer);
    out.rawValue([&](llvm::raw_ostream &stream) {
      stream << text;
      if (text.find_first_of(".eE") == std::string_view::npos)
        stream << ".0";
    });
  } else if (auto *s = std::get_if<std::string>(&v.data)) {
    out.value(llvm::json::isUTF8(*s) ? *s : llvm::json::fixUTF8(*s));
  } else if (auto *a = std::get_if<Array>(&v.data)) {
    out.array([&] {
      for (const auto &item : *a)
        writeJSON(out, item);
    });
  } else {
    out.object([&] {
      for (const auto &[key, value] : v.object()) {
        out.attributeBegin(key);
        writeJSON(out, value);
        out.attributeEnd();
      }
    });
  }
}
} // namespace
std::string json(const Value &value) {
  std::string text;
  llvm::raw_string_ostream stream(text);
  llvm::json::OStream out(stream);
  writeJSON(out, value);
  return text;
}
} // namespace graphc
