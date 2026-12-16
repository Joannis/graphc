#include "graphc/Runtime/Input.h"
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/JSON.h>

namespace graphc {
Input::Input(std::string bytes) : data(std::move(bytes)) {
  if (data.size() > MaxInputBytes)
    throw Error("limit", "input exceeds 16 MiB");
}

Input Input::parse(const Value &value) {
  if (auto *text = std::get_if<std::string>(&value.data)) {
    if (!llvm::json::isUTF8(*text))
      throw Error("input", "expected UTF-8 text or a hex object");
    return Input(*text);
  }
  if (!value.find("hex") || value.object().size() != 1)
    throw Error("input", "expected UTF-8 text or a hex object");
  auto &hex = value.at("hex").string();
  if (hex.size() % 2 || hex.size() / 2 > MaxInputBytes)
    throw Error("input", "expected pairs of hexadecimal digits for at most 16 MiB");
  std::string bytes;
  bytes.reserve(hex.size() / 2);
  for (size_t i = 0; i < hex.size(); i += 2) {
    auto high = llvm::hexDigitValue(hex[i]);
    auto low = llvm::hexDigitValue(hex[i + 1]);
    if (high > 15 || low > 15)
      throw Error("input", "invalid hex input");
    bytes.push_back(static_cast<char>((high << 4) | low));
  }
  return Input(std::move(bytes));
}

Value Input::value() const {
  if (llvm::json::isUTF8(data))
    return data;
  return Object{{"hex", llvm::toHex(data, true)}};
}
Value Input::identity() const {
  return Object{{"bytes", data.size()}, {"digest", hash("input-bytes", data).hex()}};
}
} // namespace graphc
