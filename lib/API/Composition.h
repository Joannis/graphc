#pragma once

#include "../Library/Dataflow.h"
#include "Library.h"

namespace graphc::api::stdlib {
inline constexpr size_t MaxPaths = 512, MaxEdges = 8192, MaxPlans = 16;
struct Path {
  std::vector<Match> calls;
  Object bindings;
  Array links;
  int64_t score = 0;
  std::set<std::string> missing{};
  std::optional<Value> additional{};
};
Object blocked(std::string code, Value detail = {}, std::string status = "unknown");
Object materialize(Catalog &, const Value &request, const Target &, const Path &);
Value hierarchy(Catalog &, const Value &request);
Value partition(const Value &request);
Value planDataflow(Catalog &, const Value &request, const Target &);
std::optional<Array> inferDataflow(const Value &request);
} // namespace graphc::api::stdlib
