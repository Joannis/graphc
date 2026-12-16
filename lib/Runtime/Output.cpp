#include "graphc/Runtime/Output.h"
#include "graphc/Runtime/Input.h"
#include <algorithm>

namespace graphc {
Output::Output(std::string bytes) : data(std::move(bytes)) {
  if (data.size() > MaxOutputBytes)
    throw Error("limit", "output exceeds 16 MiB");
  id = hash("output-bytes", data);
}

Output Output::parse(const Value &value) {
  try {
    auto input = Input::parse(value);
    return Output(std::string(input.bytes()));
  } catch (const Error &) {
    throw Error("output",
                "expected output as UTF-8 text or pairs of hex digits up to 16 MiB");
  }
}

Value Output::value() const { return Input(data).value(); }

Object Output::identity() const { return {{"bytes", data.size()}, {"digest", id.hex()}}; }

Value Output::page(size_t offset, size_t limit) const {
  if (offset > data.size() || limit == 0 || limit > 32768)
    throw Error("range", "invalid output window");
  auto count = std::min(limit, data.size() - offset);
  auto result = identity();
  result["offset"] = offset;
  // Share the fixture representation. A page may split a UTF-8 sequence,
  // in which case the page is losslessly represented as hex.
  result["data"] = Input(data.substr(offset, count)).value();
  if (offset + count < data.size())
    result["next"] = offset + count;
  return result;
}
} // namespace graphc
