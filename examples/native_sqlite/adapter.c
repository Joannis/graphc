// Trusted package adapter. No graph-supplied SQL, paths or connection strings.
#include "graphc/Runtime/NativeBinding.h"
#include <sqlite3.h>
#include <string.h>

// The error discriminants follow package.json. The GraphC consumer also
// reports close failures, which arrive through the release path below.
enum Failure { Missing, Prepare, Bind, Step, ColumnType, Finalize };
enum WriteSuccess { Stored };

static void destroy(void *object) {
  if (sqlite3_close(object) != SQLITE_OK)
    graphc_native_release_failed();
}

static int open_database(GCNativeCall *call) {
  sqlite3 *db = NULL;
  int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_PRIVATECACHE;
  int code = sqlite3_open_v2(":memory:", &db, flags, NULL);
  if (!db)
    return 1;
  if (code == SQLITE_OK)
    code = sqlite3_exec(db, "CREATE TABLE kv(k INTEGER PRIMARY KEY, v INTEGER NOT NULL)",
                        NULL, NULL, NULL);
  if (code != SQLITE_OK) {
    // No owner exists yet. Fail the activation on either error.
    if (sqlite3_close(db) != SQLITE_OK)
      return 2;
    return 1;
  }
  call->created = (GCNativeResource){db, destroy};
  return 0;
}

// Result frames contain a success tag, an ok lane and an error lane.
// Never publish a success before the statement has finished and closed.
static int fail(GCNativeCall *call, sqlite3_stmt *stmt, enum Failure failure) {
  // A step failure may be repeated by finalize. Report the first failure.
  if (stmt && sqlite3_finalize(stmt) != SQLITE_OK && failure == Missing)
    failure = Finalize;
  call->result[0] = 0;
  call->result[1] = 0; // Inactive ok lane.
  call->result[2] = failure;
  return 0;
}

static int invoke(GCNativeCall *call) {
  if (sqlite3_libversion_number() / 1000000 != 3)
    return 1;
  if (!strcmp(call->name, "sqlite.open") && !call->input_words && call->output_words == 2)
    return open_database(call);
  // Release invokes the registered destructor directly in the bridge.
  int put = !strcmp(call->name, "sqlite.put");
  int get = !strcmp(call->name, "sqlite.get");
  if (!call->resource || !(put || get) || call->input_words != (put ? 4u : 3u) ||
      call->output_words != 3)
    return 1;
  const char *sql =
      put ? "INSERT OR REPLACE INTO kv VALUES(?1, ?2)" : "SELECT v FROM kv WHERE k = ?1";
  sqlite3_stmt *stmt = NULL;
  if (sqlite3_prepare_v2(call->resource, sql, -1, &stmt, NULL) != SQLITE_OK || !stmt)
    return fail(call, stmt, Prepare);
  if (sqlite3_bind_int64(stmt, 1, call->arguments[2]) != SQLITE_OK ||
      (put && sqlite3_bind_int64(stmt, 2, call->arguments[3]) != SQLITE_OK))
    return fail(call, stmt, Bind);
  int code = sqlite3_step(stmt);
  int64_t value = Stored;
  if (get) {
    if (code != SQLITE_ROW)
      return fail(call, stmt, code == SQLITE_DONE ? Missing : Step);
    if (sqlite3_column_type(stmt, 0) != SQLITE_INTEGER)
      return fail(call, stmt, ColumnType);
    value = sqlite3_column_int64(stmt, 0);
    code = sqlite3_step(stmt);
  }
  if (code != SQLITE_DONE)
    return fail(call, stmt, Step);
  if (sqlite3_finalize(stmt) != SQLITE_OK)
    return fail(call, NULL, Finalize);
  call->result[0] = 1;
  call->result[1] = value;
  call->result[2] = 0; // Inactive error lane.
  return 0;
}

const GCNativeProvider graphc_native_kv = {GRAPHC_NATIVE_ABI, "sqlite3", "3", invoke};
