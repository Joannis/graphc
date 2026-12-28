#pragma once

#include "Traversal.h"

namespace graphc::api::mutation {
struct Edit {
  std::string path;
  Value body;
  Value value() const { return Object{{"path", path}, {"body", body}}; }
};

bool contains(std::string_view root, std::string_view path);
std::vector<Edit> grammar(const Node &, const Function &, const Value &request,
                          const std::vector<int64_t> &constants, size_t limit = 512);
} // namespace graphc::api::mutation

namespace graphc {
struct SessionOptions;
namespace api {
Value adversarialVerification(Store &, const Snapshot &, const SessionOptions &, NodeID,
                              InvocationControl);
} // namespace api
} // namespace graphc
