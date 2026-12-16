#include "Cache.h"
#include "../Graph/Database.h"

namespace graphc {
namespace {
std::string checksum(const std::string &key, const std::string &inputs,
                     const std::string &output) {
  return hash("query-record", key + inputs + output).hex();
}
} // namespace

std::unique_ptr<Store> Cache::reader() {
  std::lock_guard lock(store.mutex);
  auto *db = store.db->get();
  auto *file = sqlite3_db_filename(db, "main");
  if (!file || !*file)
    return {}; // In-memory databases have no independent file to reopen.
  auto checkPath = [&] {
    int moved = 0;
    int rc = sqlite3_file_control(db, "main", SQLITE_FCNTL_HAS_MOVED, &moved);
    if (rc == SQLITE_NOTFOUND)
      return false;
    if (rc != SQLITE_OK || moved)
      throw Error("database", "cannot reopen a moved graph store");
    return true;
  };
  if (!checkPath())
    return {};
  // Materialize the WAL and shared-memory index on the writable handle.
  // A newly initialized database may not yet have performed a WAL read.
  store.db->execute("PRAGMA user_version");
  auto reader = std::make_unique<detail::Database>(file, detail::Database::Mode::CacheReader);
  if (!checkPath())
    return {};
  return std::unique_ptr<Store>(new Store(std::move(reader)));
}

std::vector<Candidate> Cache::load(Digest key, std::string_view identity, int64_t before) {
  // Hold the connection lock only for SQLite. Independent workers can validate
  // checksums and decode their traces in parallel.
  struct Row {
    int64_t seq;
    std::string inputs, output, trace, checksum, identity;
  };
  std::vector<Row> rows;
  auto hex = key.hex();
  {
    std::lock_guard lock(store.mutex);
    auto select = store.db->cached(R"sql(
      SELECT seq,input_hash,output_hash,trace,checksum,identity FROM query_results
      WHERE query_hash=? AND seq<? ORDER BY seq DESC LIMIT 16
    )sql");
    select->text(1, hex).integer(2, before);
    while (select->step())
      rows.push_back({select->number(0), select->string(1), select->string(2),
                      select->string(3), select->string(4), select->string(5)});
  }
  std::vector<Candidate> results;
  results.reserve(rows.size());
  for (auto &row : rows) {
    auto inputs = hash("inputs", row.trace);
    if (row.identity != identity || inputs.hex() != row.inputs ||
        row.checksum != checksum(hex, row.inputs, row.output))
      throw Error("corrupt", "query cache checksum mismatch");
    results.push_back({row.seq, inputs, Digest::parse(row.output), std::move(row.trace)});
  }
  return results;
}

QueryInspection::Record Cache::describe(Digest key, const Candidate &candidate, Array trace,
                                        size_t matched) {
  std::lock_guard lock(store.mutex);
  detail::Statement info(*store.db, R"sql(
    SELECT worker,duration_ns FROM query_results
    WHERE seq=? AND query_hash=? AND input_hash=? AND output_hash=?
  )sql");
  if (!info.integer(1, candidate.seq)
           .text(2, key.hex())
           .text(3, candidate.inputs.hex())
           .text(4, candidate.output.hex())
           .step())
    throw Error("cache_changed", "cache record disappeared during inspection");
  auto worker = info.string(0);
  return {candidate.inputs,
          candidate.output,
          worker.empty() ? std::nullopt : std::optional(Digest::parse(worker)),
          info.number(1),
          std::move(trace),
          matched};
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
      .text(6, checksum(result.identity.hex(), result.inputs.hex(), result.output.hex()))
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
