#pragma once

#include "graphc/Graph/Value.h"
#include <memory>
#include <mutex>
#include <sqlite3.h>

namespace graphc::detail {

class Statement;
class Lease;

class Database {
public:
  std::mutex mutex;
  enum class Mode { Store, CacheReader, Journal };
  explicit Database(const std::string &path, Mode mode = Mode::Store);
  void execute(const char *sql) const;
  sqlite3 *get() const { return handle.get(); }
  [[noreturn]] void fail() const;
  // Only for short, non-nested statements under the connection's Store mutex.
  Lease cached(const char *sql);
  // Caller holds the connection lock and must rehash the returned bytes.
  std::string readBlob(std::string_view digest);

private:
  std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> handle{nullptr, sqlite3_close_v2};
  std::map<std::string, std::unique_ptr<Statement>, std::less<>> statements;
};

class Statement {
public:
  Statement(const Database &db, const char *sql);
  Statement &text(int index, std::string_view value);
  Statement &blob(int index, std::string_view bytes);
  Statement &integer(int index, int64_t n);
  bool step();
  void run();
  void reset();
  std::string string(int col) const;
  int64_t number(int col) const;

private:
  const Database &db;
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr, sqlite3_finalize};
};

class Lease {
public:
  explicit Lease(Statement &statement) : statement(statement) {}
  Lease(const Lease &) = delete;
  ~Lease() { statement.reset(); }
  Statement &operator*() const { return statement; }
  Statement *operator->() const { return &statement; }

private:
  Statement &statement;
};

class Write {
public:
  explicit Write(Database &db) : db(db) { db.execute("BEGIN IMMEDIATE"); }
  Write(const Write &) = delete;
  ~Write() {
    if (!committed)
      sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr);
  }
  void commit() {
    db.execute("COMMIT");
    committed = true;
  }

private:
  Database &db;
  bool committed = false;
};

} // namespace graphc::detail
