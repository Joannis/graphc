#include "Database.h"
#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Store.h"
#include <algorithm>
#include <chrono>

namespace graphc::detail {
namespace {
constexpr int Application = 0x47524331; // GRC1
constexpr int BusyTimeoutMs = 5000;

// Changing journal mode upgrades a read lock. SQLite can skip its busy
// handler to avoid deadlock if another opener already has a reservation.
// Finish the statement (releasing the read lock) before retrying. This is
// the only statement to retry and runs outside all migration transactions.
void enableWAL(Database &db) {
  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::milliseconds(BusyTimeoutMs);
  sqlite3_busy_timeout(db.get(), 0);
  for (int delay = 1;; delay = std::min(delay * 2, 50)) {
    int rc = sqlite3_exec(db.get(), "PRAGMA journal_mode=WAL", nullptr, nullptr, nullptr);
    if (rc == SQLITE_OK)
      break;
    if (rc != SQLITE_BUSY || Clock::now() >= deadline)
      db.fail();
    sqlite3_sleep(delay);
  }
  sqlite3_busy_timeout(db.get(), BusyTimeoutMs);
}

void createSchema(Database &db) {
  db.execute(R"sql(
    PRAGMA application_id = 0x47524331;
    PRAGMA user_version = 1;
    CREATE TABLE revisions(
      hash TEXT PRIMARY KEY, payload BLOB NOT NULL
    ) STRICT, WITHOUT ROWID;
    CREATE TABLE edges(
      revision TEXT REFERENCES revisions(hash), target TEXT, kind TEXT,
      PRIMARY KEY(revision,target,kind)
    ) STRICT, WITHOUT ROWID;
    CREATE INDEX by_target ON edges(target,revision,kind);
    CREATE TABLE snapshots(
      id INTEGER PRIMARY KEY, parent INTEGER REFERENCES snapshots(id), digest TEXT NOT NULL
    ) STRICT;
    CREATE TABLE bindings(
      snapshot INTEGER REFERENCES snapshots(id), node TEXT,
      revision TEXT NOT NULL REFERENCES revisions(hash), metadata BLOB NOT NULL,
      PRIMARY KEY(snapshot,node)
    ) STRICT, WITHOUT ROWID;
    CREATE INDEX by_revision ON bindings(revision,snapshot,node);
    CREATE TABLE roots(
      name TEXT PRIMARY KEY, snapshot INTEGER NOT NULL REFERENCES snapshots(id)
    ) STRICT, WITHOUT ROWID;
    CREATE TABLE blobs(
      hash TEXT PRIMARY KEY, data BLOB NOT NULL
    ) STRICT, WITHOUT ROWID;
  )sql");
  Statement(db, "INSERT INTO snapshots(id,digest) VALUES(1,?)")
      .text(1, hash("snapshot", "").hex())
      .run();
  db.execute("INSERT INTO roots VALUES('main',1)");
}

void addQueryCache(Database &db) {
  db.execute(R"sql(
    CREATE TABLE query_results(
      seq INTEGER PRIMARY KEY,
      query_hash TEXT NOT NULL, input_hash TEXT NOT NULL,
      output_hash TEXT NOT NULL REFERENCES blobs(hash),
      identity BLOB NOT NULL, trace BLOB NOT NULL, checksum TEXT NOT NULL,
      duration_ns INTEGER NOT NULL,
      UNIQUE(query_hash,input_hash)
    ) STRICT;
    CREATE INDEX queries_by_recency ON query_results(query_hash,seq DESC);
    PRAGMA user_version=2;
  )sql");
}
void addPages(Database &db) {
  db.execute(R"sql(
    CREATE TABLE IF NOT EXISTS page_notes(
      hash TEXT PRIMARY KEY, data BLOB NOT NULL
    ) STRICT, WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS binding_pages(
      hash TEXT PRIMARY KEY, pairs BLOB NOT NULL, kinds BLOB NOT NULL,
      notes TEXT NOT NULL REFERENCES page_notes(hash)
    ) STRICT, WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS snapshot_pages(
      snapshot INTEGER REFERENCES snapshots(id), first TEXT,
      page TEXT NOT NULL REFERENCES binding_pages(hash),
      PRIMARY KEY(snapshot,first)
    ) STRICT, WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS origins(
      revision TEXT REFERENCES revisions(hash), node TEXT,
      PRIMARY KEY(revision,node)
    ) STRICT, WITHOUT ROWID;
    PRAGMA user_version=4;
  )sql");
}
int64_t scalar(const Database &db, const char *sql) {
  Statement query(db, sql);
  if (!query.step())
    throw Error("database", "expected a scalar");
  return query.number(0);
}
} // namespace

Database::Database(const std::string &path, Mode mode) {
  if (path.empty() || path.find('\0') != path.npos)
    throw Error("database", "invalid database path");
  sqlite3 *raw = nullptr;
  auto flags = mode == Mode::CacheReader ? SQLITE_OPEN_READONLY
                                         : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
  int rc = sqlite3_open_v2(path.c_str(), &raw, flags, nullptr);
  handle.reset(raw);
  if (rc != SQLITE_OK)
    fail();
  sqlite3_busy_timeout(get(), BusyTimeoutMs);
  execute("PRAGMA foreign_keys=ON; PRAGMA trusted_schema=OFF");
  if (mode == Mode::Journal) {
    // Operator-selected data must never be treated as a graph, cache or archive.
    constexpr int JournalID = 0x47434c31; // GCL1
    auto file = sqlite3_db_filename(get(), "main");
    if (!file || !*file)
      throw Error("journal", "a journal requires a persistent file");
    if (scalar(*this, "PRAGMA application_id") == 0) {
      Write write(*this);
      if (!scalar(*this, "PRAGMA application_id") && !scalar(*this, "PRAGMA user_version") &&
          !scalar(*this, "SELECT count(*) FROM sqlite_schema"))
        execute(R"sql(
          PRAGMA application_id=0x47434c31;
          PRAGMA user_version=1;
          CREATE TABLE journal(
            stream TEXT, serial INTEGER, digest TEXT NOT NULL, request TEXT NOT NULL,
            header BLOB NOT NULL, attachment BLOB NOT NULL,
            PRIMARY KEY(stream,serial), UNIQUE(stream,digest),
            CHECK(serial > 0), CHECK(length(header) <= 1048576),
            CHECK(length(attachment) <= 16777216)
          ) STRICT, WITHOUT ROWID;
          CREATE UNIQUE INDEX receipt ON journal(stream,request) WHERE request <> '';
          CREATE TABLE heads(
            stream TEXT PRIMARY KEY, digest TEXT NOT NULL,
            FOREIGN KEY(stream,digest) REFERENCES journal(stream,digest)
          ) STRICT, WITHOUT ROWID;
        )sql");
      write.commit();
    }
    if (scalar(*this, "PRAGMA application_id") != JournalID ||
        scalar(*this, "PRAGMA user_version") != 1)
      throw Error("schema", "not a supported GraphC runtime journal");
    enableWAL(*this);
    execute("PRAGMA synchronous=FULL; PRAGMA fullfsync=ON; PRAGMA checkpoint_fullfsync=ON");
    return;
  }
  if (mode == Mode::CacheReader) {
    // The coordinator already owns a fully initialized store. Readers
    // must never create a file, run migrations or change journal mode.
    if (scalar(*this, "PRAGMA application_id") != Application ||
        scalar(*this, "PRAGMA user_version") != Store::SchemaVersion)
      throw Error("schema", "unexpected cache reader database");
    execute("PRAGMA cache_size=-4096; PRAGMA query_only=ON");
    return;
  }
  if (scalar(*this, "PRAGMA application_id") == 0) {
    Write write(*this);
    if (!scalar(*this, "PRAGMA application_id") && !scalar(*this, "PRAGMA user_version") &&
        !scalar(*this, "SELECT count(*) FROM sqlite_schema"))
      createSchema(*this);
    write.commit();
  }
  if (scalar(*this, "PRAGMA application_id") != Application)
    throw Error("schema", "not a GraphC store");
  if (scalar(*this, "PRAGMA user_version") == 1) {
    Write write(*this);
    if (scalar(*this, "PRAGMA user_version") == 1)
      addQueryCache(*this);
    write.commit();
  }
  if (scalar(*this, "PRAGMA user_version") == 2) {
    Write write(*this);
    if (scalar(*this, "PRAGMA user_version") == 2)
      execute("ALTER TABLE query_results ADD COLUMN worker TEXT;"
              "PRAGMA user_version=3");
    write.commit();
  }
  if (scalar(*this, "PRAGMA user_version") == 3) {
    Write write(*this);
    if (scalar(*this, "PRAGMA user_version") == 3)
      addPages(*this);
    write.commit();
  }
  if (scalar(*this, "PRAGMA user_version") == 4) {
    Write write(*this);
    if (scalar(*this, "PRAGMA user_version") == 4)
      execute("CREATE TABLE IF NOT EXISTS result_index("
              "key TEXT PRIMARY KEY, data BLOB NOT NULL, checksum TEXT NOT NULL"
              ") STRICT, WITHOUT ROWID; PRAGMA user_version=5");
    write.commit();
  }
  if (scalar(*this, "PRAGMA user_version") == 5) {
    Write write(*this);
    if (scalar(*this, "PRAGMA user_version") == 5)
      execute("CREATE TABLE IF NOT EXISTS merge_parents("
              "snapshot INTEGER REFERENCES snapshots(id), parent INTEGER REFERENCES "
              "snapshots(id),"
              "PRIMARY KEY(snapshot,parent), CHECK(parent < snapshot)"
              ") STRICT, WITHOUT ROWID; PRAGMA user_version=6");
    write.commit();
  }
  // Schema 7 permits GCV2 values in existing BLOB columns. GCV1 remains
  // canonical for its original domain, so no content needs rewriting.
  if (scalar(*this, "PRAGMA user_version") == 6) {
    Write write(*this);
    if (scalar(*this, "PRAGMA user_version") == 6)
      execute("PRAGMA user_version=7");
    write.commit();
  }
  if (scalar(*this, "PRAGMA user_version") == 7) {
    Write write(*this);
    if (scalar(*this, "PRAGMA user_version") == 7)
      execute(R"sql(
        CREATE TABLE IF NOT EXISTS graph_claims(
          branch TEXT REFERENCES roots(name), subject TEXT, owner TEXT NOT NULL,
          token TEXT NOT NULL, base INTEGER NOT NULL REFERENCES snapshots(id),
          revision TEXT NOT NULL, expires_ms INTEGER NOT NULL, keep_until_ms INTEGER NOT NULL,
          PRIMARY KEY(branch,subject)
        ) STRICT, WITHOUT ROWID;
        CREATE TABLE IF NOT EXISTS graph_claim_requests(
          owner TEXT, request TEXT, fingerprint TEXT NOT NULL, token TEXT NOT NULL,
          base INTEGER NOT NULL REFERENCES snapshots(id), revision TEXT NOT NULL,
          expires_ms INTEGER NOT NULL, keep_until_ms INTEGER NOT NULL,
          PRIMARY KEY(owner,request)
        ) STRICT, WITHOUT ROWID;
        PRAGMA user_version=8;
      )sql");
    write.commit();
  }
  if (scalar(*this, "PRAGMA user_version") != Store::SchemaVersion)
    throw Error("schema", "not a supported GraphC store");
  enableWAL(*this);
  // Keep hot index pages across batched cache writes. These are connection
  // settings. They do not relax durable commits or change the store format.
  execute(
      "PRAGMA synchronous=FULL; PRAGMA cache_size=-32768; PRAGMA wal_autocheckpoint=8192");
}
void Database::execute(const char *sql) const {
  if (sqlite3_exec(get(), sql, nullptr, nullptr, nullptr) != SQLITE_OK)
    fail();
}
void Database::fail() const {
  throw Error("database", get() ? sqlite3_errmsg(get()) : "cannot open SQLite");
}

Lease Database::cached(const char *sql) {
  auto it = statements.find(sql);
  if (it == statements.end())
    it = statements.emplace(sql, std::make_unique<Statement>(*this, sql)).first;
  return Lease(*it->second);
}

std::string Database::readBlob(std::string_view digest) {
  auto query = cached("SELECT data FROM blobs WHERE hash=?");
  if (!query->text(1, digest).step())
    throw Error("missing_blob", "unknown blob " + std::string(digest));
  return query->string(0);
}

Statement::Statement(const Database &db, const char *sql) : db(db) {
  sqlite3_stmt *raw = nullptr;
  int rc = sqlite3_prepare_v2(db.get(), sql, -1, &raw, nullptr);
  stmt.reset(raw);
  if (rc != SQLITE_OK)
    db.fail();
}
Statement &Statement::text(int index, std::string_view v) {
  if (sqlite3_bind_text64(stmt.get(), index, v.empty() ? "" : v.data(), v.size(),
                          SQLITE_TRANSIENT, SQLITE_UTF8) != SQLITE_OK)
    db.fail();
  return *this;
}
Statement &Statement::blob(int index, std::string_view v) {
  if (sqlite3_bind_blob64(stmt.get(), index, v.empty() ? "" : v.data(), v.size(),
                          SQLITE_TRANSIENT) != SQLITE_OK)
    db.fail();
  return *this;
}
Statement &Statement::integer(int index, int64_t n) {
  if (sqlite3_bind_int64(stmt.get(), index, n) != SQLITE_OK)
    db.fail();
  return *this;
}
bool Statement::step() {
  int rc = sqlite3_step(stmt.get());
  if (rc != SQLITE_ROW && rc != SQLITE_DONE)
    db.fail();
  return rc == SQLITE_ROW;
}
void Statement::run() {
  if (step())
    throw Error("database", "unexpected row");
  reset();
}
void Statement::reset() {
  sqlite3_reset(stmt.get());
  sqlite3_clear_bindings(stmt.get());
}
std::string Statement::string(int col) const {
  auto *data = static_cast<const char *>(sqlite3_column_blob(stmt.get(), col));
  int size = sqlite3_column_bytes(stmt.get(), col);
  if (!data && size)
    db.fail();
  return std::string(data ? data : "", size);
}
int64_t Statement::number(int col) const { return sqlite3_column_int64(stmt.get(), col); }

} // namespace graphc::detail
