#pragma once

#include "graphc/Query/Query.h"

namespace graphc {
struct Candidate {
  int64_t seq;
  Digest inputs;
  Digest output;
  std::string trace;
};
struct PendingResult {
  QueryResult result;
  std::string identity;
  std::string trace;
  int64_t duration;
};

// The engine and the trusted cache exchange share one insertion path.
class Cache {
public:
  explicit Cache(Store &store) : store(store) {}
  std::unique_ptr<Store> reader();
  std::vector<Candidate> load(Digest key, std::string_view identity, int64_t before);
  QueryInspection::Record describe(Digest key, const Candidate &candidate, Array trace,
                                   size_t matched);
  void record(const QueryResult &result, std::string_view identity, std::string_view trace,
              int64_t duration);
  void record(std::span<const PendingResult> entries);
  static bool insert(detail::Database &db, const QueryResult &result,
                     std::string_view identity, std::string_view trace, int64_t duration,
                     std::string_view worker);

private:
  Store &store;
};
} // namespace graphc
