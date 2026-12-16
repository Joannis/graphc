#include "Cache.h"
#include "../Graph/Database.h"

namespace graphc {
namespace {
std::string checksum(Digest key, Digest inputs, Digest output) {
  return hash("query-record", key.hex() + inputs.hex() + output.hex()).hex();
}
} // namespace

std::vector<Candidate> Cache::load(Digest identity, int64_t before) {
  std::lock_guard lock(store.mutex);
  auto select = store.db->cached(R"sql(
    SELECT seq,input_hash,output_hash,trace,checksum,identity FROM query_results
    WHERE query_hash=? AND seq<? ORDER BY seq DESC LIMIT 16
  )sql");
  select->text(1, identity.hex()).integer(2, before);
  std::vector<Candidate> results;
  while (select->step()) {
    Candidate c{select->number(0), Digest::parse(select->string(1)),
                Digest::parse(select->string(2)), select->string(3)};
    if (hash("query", select->string(5)) != identity || hash("inputs", c.trace) != c.inputs ||
        select->string(4) != checksum(identity, c.inputs, c.output))
      throw Error("corrupt", "query cache checksum mismatch");
    results.push_back(std::move(c));
  }
  return results;
}

void Cache::record(const QueryResult &result, std::string_view identity,
                   std::string_view trace, int64_t duration) {
  std::lock_guard lock(store.mutex);
  auto &db = *store.db;
  detail::Write transaction(db);
  insert(db, result, identity, trace, duration, {});
  transaction.commit();
}

void Cache::record(std::span<const PendingResult> entries) {
  std::lock_guard lock(store.mutex);
  auto &db = *store.db;
  detail::Write transaction(db);
  for (const auto &entry : entries)
    insert(db, entry.result, entry.identity, entry.trace, entry.duration, {});
  transaction.commit();
}

bool Cache::insert(detail::Database &db, const QueryResult &result, std::string_view identity,
                   std::string_view trace, int64_t duration, std::string_view worker) {
  db.cached("INSERT OR IGNORE INTO blobs(hash,data) VALUES(?,?)")
      ->text(1, result.output.hex())
      .blob(2, result.bytes)
      .run();
  db.cached(R"sql(
    INSERT INTO query_results(query_hash,input_hash,output_hash,identity,trace,checksum,duration_ns,worker)
    VALUES(?,?,?,?,?,?,?,NULLIF(?,'')) ON CONFLICT(query_hash,input_hash) DO NOTHING
  )sql")
      ->text(1, result.identity.hex())
      .text(2, result.inputs.hex())
      .text(3, result.output.hex())
      .blob(4, identity)
      .blob(5, trace)
      .text(6, checksum(result.identity, result.inputs, result.output))
      .integer(7, duration)
      .text(8, worker)
      .run();
  if (!sqlite3_changes(db.get())) {
    detail::Statement other(
        db, "SELECT output_hash FROM query_results WHERE query_hash=? AND input_hash=?");
    if (!other.text(1, result.identity.hex()).text(2, result.inputs.hex()).step() ||
        other.string(0) != result.output.hex())
      throw Error("nondeterminism", "two results for identical query inputs");
    return false;
  }
  return true;
}
} // namespace graphc
