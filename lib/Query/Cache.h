#pragma once

#include "graphc/Query/Query.h"

namespace graphc {
struct Candidate {
  int64_t seq;
  Digest inputs;
  Digest output;
  std::string trace;
};

// Only the query engine writes cache records. Graph mutation APIs cannot import them.
class Cache {
public:
  explicit Cache(Store &store) : store(store) {}
  std::vector<Candidate> load(Digest identity, int64_t before);
  void record(const QueryResult &result, std::string_view identity, std::string_view trace,
              int64_t duration);

private:
  Store &store;
};
} // namespace graphc
