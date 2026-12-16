#pragma once

#include "graphc/Semantics/Function.h"

namespace graphc {
// A bounded snapshot of read-only bytes. An empty snapshot and no capability
// are distinct. The graph and worker never receive a host path or descriptor.
class Input {
public:
  explicit Input(std::string bytes);
  static Input parse(const Value &);
  std::string_view bytes() const { return data; }
  Value value() const;
  Value identity() const;

private:
  std::string data;
};
} // namespace graphc
