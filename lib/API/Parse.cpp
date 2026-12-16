#include "graphc/API/JSON.h"
#include <charconv>
#include <llvm/Support/JSON.h>

namespace graphc {
namespace {
constexpr size_t MaxFrame = 1024 * 1024;

// Parse container and number syntax here to reject duplicate object keys,
// unbounded recursion and numeric round trips through double. LLVM decodes
// individual strings including JSON escapes and UTF-16 surrogate pairs.
class Parser {
public:
  explicit Parser(std::string_view text) : text(text) {}
  Value parse() {
    if (text.size() > MaxFrame || !llvm::json::isUTF8(text))
      fail("expected a UTF-8 request of at most 1 MiB");
    auto result = value(0);
    spaces();
    if (pos != text.size())
      fail("trailing data");
    return result;
  }

private:
  std::string_view text;
  size_t pos = 0;
  size_t remaining = 100000;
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
    auto start = pos - 1;
    while (pos < text.size()) {
      char ch = text[pos++];
      if (ch == '"') {
        auto decoded = llvm::json::parse(llvm::StringRef(text.substr(start, pos - start)));
        if (!decoded) {
          llvm::consumeError(decoded.takeError());
          fail("invalid string");
        }
        return decoded->getAsString()->str();
      }
      if (static_cast<unsigned char>(ch) < 32)
        fail("unescaped control character");
      if (ch == '\\' && pos < text.size() && text[pos++] == 'u') {
        // The LLVM string decoder repairs unmatched surrogates. Reject them
        // here to avoid silently changing a semantic string or map key.
        auto unit = codeUnit();
        if (unit >= 0xd800 && unit <= 0xdbff) {
          if (text.substr(pos, 2) != "\\u")
            fail("unpaired high surrogate");
          pos += 2;
          auto low = codeUnit();
          if (low < 0xdc00 || low > 0xdfff)
            fail("invalid surrogate pair");
        } else if (unit >= 0xdc00 && unit <= 0xdfff) {
          fail("unpaired low surrogate");
        }
      }
    }
    fail("unterminated string");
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
    auto start = pos;
    if (text[pos] == '-')
      ++pos;
    if (pos == text.size() || text[pos] < '0' || text[pos] > '9')
      fail("expected signed integer");
    if (text[pos] == '0')
      ++pos;
    else
      while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9')
        ++pos;
    int64_t n;
    auto parsed = std::from_chars(text.data() + start, text.data() + pos, n);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + pos)
      fail("integer outside signed 64-bit range");
    return n;
  }
};
} // namespace

Value parseJSON(std::string_view text) { return Parser(text).parse(); }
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
