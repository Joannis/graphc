#pragma once

#include "graphc/Semantics/Function.h"

namespace graphc {
// A completed capture. Keep at most one batch per agent session, and return
// bounded windows without re-executing the program or rehashing the bytes.
class Output {
public:
  explicit Output(std::string bytes);
  static Output parse(const Value &);
  Value value() const;
  std::string_view bytes() const { return data; }
  Digest digest() const { return id; }
  Object identity() const;
  Value page(size_t offset = 0, size_t limit = 32768) const;

private:
  std::string data;
  Digest id;
};
} // namespace graphc
