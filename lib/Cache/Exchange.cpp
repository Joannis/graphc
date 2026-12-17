#include "../Graph/Database.h"
#include "../Query/Cache.h"
#include "Internal.h"
#include <algorithm>
#include <array>

namespace graphc {
namespace {
using detail::Statement;
using exchange::Directory;
constexpr int64_t Version = 1;
constexpr int64_t MaxRecords = 1'000'000;
constexpr size_t MaxPageRecords = 256;
constexpr size_t PageBudget = 2 * 1024 * 1024;
constexpr std::string_view Protocol = "graphc/cache/ed25519";
constexpr std::array<std::string_view, 12> Builtins{
    "type_check",   "mlir",      "llvm_ir",      "compile", "run_test",    "verify_contract",
    "verify_proof", "reproduce", "check_module", "fixture", "type_layout", "constant_value"};

void expect(bool valid) {
  if (!valid)
    throw Error("attestation", "malformed or unsupported cache manifest");
}

void checkRecord(const Value &identity, const Value &trace) {
  auto &fields = identity.array();
  expect(fields.size() == 6 && fields[0].integer() == 1 && fields[4].isNull());
  auto &kind = fields[1].string();
  expect(std::find(Builtins.begin(), Builtins.end(), kind) != Builtins.end());
  expect(!fields[2].string().empty());
  NodeID::parse(fields[3].string());
  fields[5].object();
  expect(!trace.array().empty());
  for (const auto &read : trace.array()) {
    const auto &r = read.array();
    expect(r.size() >= 3);
    const auto &tag = r[0].string();
    NodeID::parse(r[1].string());
    if (tag == "exists" && r.size() == 3)
      r[2].boolean();
    else if (tag == "kind" && r.size() == 3)
      nodeKind(r[2].string());
    else if (tag == "facet" && r.size() == 4) {
      dependencyKind(r[2].string());
      Digest::parse(r[3].string());
    } else if (tag == "resolved" && r.size() == 3)
      Digest::parse(r[2].string());
    else if (tag == "query" && r.size() == 5) {
      const auto &child = r[2].string();
      expect(std::find(Builtins.begin(), Builtins.end(), child) != Builtins.end());
      expect(r[3].isNull());
      Digest::parse(r[4].string());
    } else {
      throw Error("attestation", "invalid dependency trace");
    }
  }
}

struct Publisher {
  Directory &directory;
  Array pages;
  Array records;
  size_t pageSize = 0;

  void flush() {
    if (records.empty())
      return;
    auto page = encode(std::move(records));
    pages.emplace_back(directory.put("cache-page", page).hex());
    records.clear();
    pageSize = 0;
  }

  void append(detail::Database &db, const QueryResult &result, bool loaded) {
    Statement query(db, R"sql(
      SELECT identity,trace FROM query_results
      WHERE query_hash=? AND input_hash=? AND output_hash=? AND worker IS NULL
    )sql");
    if (!query.text(1, result.identity.hex())
             .text(2, result.inputs.hex())
             .text(3, result.output.hex())
             .step())
      throw Error("cache_origin", "can only sign local query results");
    auto identity = query.string(0), trace = query.string(1);
    expect(hash("query", identity) == result.identity &&
           hash("inputs", trace) == result.inputs);
    auto id = decode(identity), deps = decode(trace);
    checkRecord(id, deps);
    // Keep a page small enough for the canonical decoder even with long traces.
    auto size = identity.size() + trace.size() + 80;
    if (records.size() == MaxPageRecords || pageSize + size > PageBudget)
      flush();
    // A validated lookup can exceed the payload memo budget. Reread
    // evicted bytes under the existing lock and reject corruption before
    // writing anything derived from those bytes to the remote directory.
    std::string restored;
    if (!loaded) {
      restored = db.readBlob(result.output.hex());
      if (hash("blob", restored) != result.output)
        throw Error("corrupt", "blob digest mismatch");
    }
    auto blob = directory.put("blob", loaded ? result.bytes : restored);
    expect(blob == result.output);
    records.emplace_back(Array{std::move(id), std::move(deps), blob.hex()});
    pageSize += size;
  }
};
} // namespace

Value CacheExchange::publish(const Engine &engine, const Path &path, const Path &key) {
  if (engine.mode != CacheMode::LookupOnly || engine.memo.empty() ||
      engine.memo.size() > static_cast<size_t>(MaxRecords))
    throw Error("cache_origin", "export requires 1..1000000 validated cache entries");
  auto &store = engine.store;
  std::lock_guard lock(store.mutex);
  // An Engine can evaluate a draft or a view from another store. Snapshot
  // numbers are local, so check both the binding and its semantic digest.
  const auto &view = engine.view();
  // Subsets can only select existing bindings, and cannot inherit
  // authority from an unpublished draft. Sign the scoped digest below.
  auto [number, digest] = view.sourceCommit.value_or(std::pair{view.id(), view.digest()});
  if (number <= 0 || !Statement(*store.db, "SELECT 1 FROM snapshots WHERE id=? AND digest=?")
                          .integer(1, number)
                          .text(2, digest.hex())
                          .step())
    throw Error("cache_origin",
                "signing requires a committed snapshot in the producer store");
  // A local result can depend on previously imported artifacts. Do not silently
  // re-attest even a derived entry using the operator's key.
  if (Statement(*store.db, "SELECT 1 FROM query_results WHERE worker IS NOT NULL LIMIT 1")
          .step())
    throw Error("cache_origin", "use a dedicated local-only producer store to sign results");
  exchange::Signer signer(key);
  std::filesystem::create_directories(path);
  Directory directory(path);
  Publisher publisher{directory, {}, {}};
  for (const auto &[_, entry] : engine.memo)
    publisher.append(*store.db, entry.result, entry.loaded);
  publisher.flush();
  auto message = encode(Array{Protocol, Version, signer.worker().hex(), view.digest().hex(),
                              engine.memo.size(), std::move(publisher.pages)});
  auto id = directory.put("cache-attestation", signer.sign(message));
  return Object{{"worker", signer.worker().hex()},
                {"manifest", id.hex()},
                {"snapshot", view.digest().hex()},
                {"records", engine.memo.size()},
                {"bytes", directory.bytes()}};
}

Value CacheExchange::ingest(Store &store, const Path &path, Digest manifest,
                            Digest trustedWorker) {
  Directory directory(path);
  auto envelope = directory.read("cache-attestation", manifest);
  auto signedValue = exchange::authenticate(envelope, trustedWorker);
  auto &header = signedValue.array();
  expect(header.size() == 6 && header[0].string() == Protocol &&
         header[1].integer() == Version);
  expect(header[2].string() == trustedWorker.hex());
  auto source = Digest::parse(header[3].string());
  auto count = header[4].integer();
  expect(count > 0 && count <= MaxRecords);
  auto &pages = header[5].array();
  expect(!pages.empty() && pages.size() <= static_cast<size_t>(count));

  std::lock_guard lock(store.mutex);
  detail::Write transaction(*store.db);
  std::optional<Digest> previous;
  int64_t total = 0, inserted = 0;
  for (const auto &page : pages) {
    auto entries = decode(directory.read("cache-page", Digest::parse(page.string())));
    expect(!entries.array().empty() && entries.array().size() <= MaxPageRecords);
    for (const auto &entry : entries.array()) {
      auto &row = entry.array();
      expect(++total <= count && row.size() == 3);
      checkRecord(row[0], row[1]);
      auto identity = encode(row[0]), trace = encode(row[1]);
      auto key = hash("query", identity);
      expect(!previous || *previous < key);
      previous = key;
      auto output = Digest::parse(row[2].string());
      QueryResult result{key, hash("inputs", trace), output, directory.read("blob", output),
                         true};
      if (Cache::insert(*store.db, result, identity, trace, 0, trustedWorker.hex()))
        ++inserted;
    }
  }
  expect(total == count);
  transaction.commit();
  return Object{{"worker", trustedWorker.hex()},
                {"manifest", manifest.hex()},
                {"source_snapshot", source.hex()},
                {"records", total},
                {"inserted", inserted},
                {"bytes", directory.bytes()}};
}
int64_t CacheExchange::clear(Store &store) {
  std::lock_guard lock(store.mutex);
  detail::Write transaction(*store.db);
  store.db->execute("DELETE FROM query_results");
  auto removed = sqlite3_changes64(store.db->get());
  store.db->execute("DELETE FROM result_index");
  transaction.commit();
  return removed;
}
} // namespace graphc
