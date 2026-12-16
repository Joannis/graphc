#pragma once

#include "graphc/Query/Query.h"

namespace graphc {
struct Candidate {
  int64_t seq;
  Digest inputs;
  Digest output;
  std::string trace;
};

// The engine and the trusted cache exchange share one insertion path.
class Cache {
public:
  explicit Cache(Store &store) : store(store) {}
  std::vector<Candidate> load(Digest identity, int64_t before);
  void record(const QueryResult &result, std::string_view identity, std::string_view trace,
              int64_t duration);
  static bool insert(detail::Database &db, const QueryResult &result,
                     std::string_view identity, std::string_view trace, int64_t duration,
                     std::string_view worker);

private:
  Store &store;
};
} // namespace graphc
