#include "graphc/API/JSON.h"
#include <charconv>
#include <llvm/ADT/APFloat.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/ConvertUTF.h>
#include <llvm/Support/JSON.h>

namespace graphc {
namespace {
constexpr size_t MaxFrame = 1024 * 1024;

// Parse container and number syntax here to reject duplicate object keys,
// unbounded recursion and integer round trips through double. UTF-8 is
// checked once for the frame. Only escaped text needs decoding after that.
class Parser {
public:
  explicit Parser(std::string_view text, size_t maxBytes = MaxFrame, size_t items = 100000)
      : text(text), maxBytes(maxBytes), remaining(items) {}
  Value parse() {
    if (text.size() > maxBytes || !llvm::json::isUTF8(text))
      fail(maxBytes == MaxFrame ? "expected a UTF-8 request of at most 1 MiB"
                                : "expected a UTF-8 document of at most 16 MiB");
    auto result = value(0);
    spaces();
    if (pos != text.size())
      fail("trailing data");
    return result;
  }

private:
  std::string_view text;
  size_t pos = 0;
  size_t maxBytes, remaining;
  [[noreturn]] void fail(const char *message) const {
    throw Error("json", std::string(message) + " at byte " + std::to_string(pos));
  }
  void spaces() {
    while (pos < text.size() &&
           (text[pos] == ' ' || text[pos] == '\n' || text[pos] == '\r' || text[pos] == '\t'))
      ++pos;
  }
  bool take(char ch) {
    spaces();
    if (pos == text.size() || text[pos] != ch)
      return false;
    ++pos;
    return true;
  }
  unsigned codeUnit() {
    if (text.size() - pos < 4)
      fail("truncated Unicode escape");
    unsigned unit = 0;
    auto end = text.data() + pos + 4;
    auto result = std::from_chars(text.data() + pos, end, unit, 16);
    if (result.ec != std::errc{} || result.ptr != end)
      fail("invalid Unicode escape");
    pos += 4;
    return unit;
  }
  std::string string() {
    if (!take('"'))
      fail("expected string");
    std::string result;
    auto start = pos;
    while (pos < text.size()) {
      char ch = text[pos++];
      if (static_cast<unsigned char>(ch) < 32)
        fail("unescaped control character");
      if (ch != '"' && ch != '\\')
        continue;
      result.append(text.substr(start, pos - start - 1));
      if (ch == '"')
        return result;
      if (pos == text.size())
        fail("unterminated escape");
      char escape = text[pos++];
      if (escape == 'u') {
        auto unit = codeUnit();
        if (unit >= 0xd800 && unit <= 0xdbff) {
          if (text.substr(pos, 2) != "\\u")
            fail("unpaired high surrogate");
          pos += 2;
          auto low = codeUnit();
          if (low < 0xdc00 || low > 0xdfff)
            fail("invalid surrogate pair");
          unit = 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00);
        } else if (unit >= 0xdc00 && unit <= 0xdfff) {
          fail("unpaired low surrogate");
        }
        char bytes[4], *end = bytes;
        if (!llvm::ConvertCodePointToUTF8(unit, end))
          fail("invalid Unicode escape");
        result.append(bytes, end);
      } else {
        constexpr std::string_view escapes = "\"\\/bfnrt";
        constexpr std::string_view decoded = "\"\\/\b\f\n\r\t";
        auto index = escapes.find(escape);
        if (index == std::string_view::npos)
          fail("invalid string escape");
        result += decoded[index];
      }
      start = pos;
    }
    fail("unterminated string");
  }
  bool digit() const { return pos < text.size() && text[pos] >= '0' && text[pos] <= '9'; }
  void digits() {
    if (!digit())
      fail("expected digits");
    while (digit())
      ++pos;
  }
  Value number() {
    auto start = pos;
    if (text[pos] == '-')
      ++pos;
    if (pos < text.size() && text[pos] == '0')
      ++pos;
    else
      digits();
    bool real = false;
    if (pos < text.size() && text[pos] == '.') {
      real = true;
      ++pos;
      digits();
    }
    if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
      real = true;
      ++pos;
      if (pos < text.size() && (text[pos] == '-' || text[pos] == '+'))
        ++pos;
      digits();
    }
    auto parse = [&](auto n) -> Value {
      auto end = text.data() + pos;
      auto parsed = std::from_chars(text.data() + start, end, n);
      if (parsed.ec != std::errc{} || parsed.ptr != end)
        fail(real ? "number outside binary64 range" : "integer outside 64-bit range");
      return n;
    };
    if (real) {
      // Floating-point from_chars is not implemented by every libc++.
      // APFloat implements locale-independent IEEE binary64 rounding.
      auto token = text.substr(start, pos - start);
      llvm::APFloat n(0.0);
      auto converted = n.convertFromString(token, llvm::APFloat::rmNearestTiesToEven);
      if (!converted) {
        llvm::consumeError(converted.takeError());
        fail("number outside binary64 range");
      }
      // An inexact subnormal is valid, but a nonzero significand rounded
      // all the way to zero is outside the range, just as from_chars was.
      auto mantissa = token.substr(0, token.find_first_of("eE"));
      if (!n.isFinite() || (*converted & (llvm::APFloat::opInvalidOp | llvm::APFloat::opOverflow)) ||
          (n.isZero() && mantissa.find_first_of("123456789") != std::string_view::npos))
        fail("number outside binary64 range");
      return n.convertToDouble();
    }
    return text[start] == '-' ? parse(int64_t{}) : parse(uint64_t{});
  }
  Value value(size_t depth) {
    if (depth > 96 || !remaining--)
      fail("request is too complex");
    if (take('{')) {
      Object result;
      if (!take('}')) {
        do {
          auto key = string();
          if (!take(':'))
            fail("expected colon");
          if (!result.emplace(std::move(key), value(depth + 1)).second)
            fail("duplicate object key");
        } while (take(','));
        if (!take('}'))
          fail("expected object end");
      }
      return result;
    }
    if (take('[')) {
      Array result;
      if (!take(']')) {
        do {
          result.push_back(value(depth + 1));
        } while (take(','));
        if (!take(']'))
          fail("expected array end");
      }
      return result;
    }
    if (pos == text.size())
      fail("expected value");
    if (text[pos] == '"')
      return string();
    if (text.substr(pos, 4) == "null") {
      pos += 4;
      return {};
    }
    if (text.substr(pos, 4) == "true") {
      pos += 4;
      return true;
    }
    if (text.substr(pos, 5) == "false") {
      pos += 5;
      return false;
    }
    return number();
  }
};
} // namespace

Value parseJSON(std::string_view text) { return Parser(text).parse(); }
Value parseDocument(std::string_view text) {
  return Parser(text, 16 * MaxFrame, 1'000'000).parse();
}
bool readFrame(std::istream &input, std::string &line) {
  line.clear();
  bool oversized = false;
  for (char ch; input.get(ch);) {
    if (ch == '\n') {
      if (oversized)
        break;
      return true;
    }
    if (line.size() < MaxFrame)
      line += ch;
    else
      oversized = true;
  }
  if (oversized)
    throw Error("limit", "frame exceeds 1 MiB");
  return !line.empty();
}
} // namespace graphc
