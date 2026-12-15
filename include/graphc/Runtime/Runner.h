#pragma once

#include "graphc/Lowering/Compiler.h"
#include <chrono>
#include <filesystem>

namespace graphc {
struct Runner {
  std::filesystem::path binary;
  std::chrono::milliseconds timeout{5000};
  static Runner sibling(const char *argv0);
  Value identity() const;
  // Only accept graph functions. There is deliberately no public raw-object
  // execution entry point on the agent-facing API.
  Value execute(Engine &engine, NodeID subject, const Array &arguments,
                std::string *entryObject = nullptr) const;
  Value execute(Context &context, NodeID subject, const Array &arguments) const;
};
} // namespace graphc
