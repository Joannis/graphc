#pragma once

#include "graphc/Graph/Value.h"
#include <memory>
#include <sqlite3.h>

namespace graphc::detail {

class Database {
public:
  explicit Database(const std::string &path);
  void execute(const char *sql) const;
  sqlite3 *get() const { return handle.get(); }
  [[noreturn]] void fail() const;

private:
  std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> handle{nullptr, sqlite3_close_v2};
};

class Statement {
public:
  Statement(const Database &db, const char *sql);
  Statement &text(int index, std::string_view value);
  Statement &blob(int index, std::string_view bytes);
  Statement &integer(int index, int64_t n);
  bool step();
  void run();
  std::string string(int col) const;
  int64_t number(int col) const;

private:
  const Database &db;
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr, sqlite3_finalize};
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
