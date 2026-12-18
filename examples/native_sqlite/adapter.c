// Trusted package adapter. No graph-supplied SQL, paths or connection strings.
#include "graphc/Runtime/NativeBinding.h"
#include <sqlite3.h>
#include <string.h>

static void destroy(void *object) { sqlite3_close(object); }

static int open_database(GCNativeCall *call) {
  sqlite3 *db = NULL;
  int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_PRIVATECACHE;
  int code = sqlite3_open_v2(":memory:", &db, flags, NULL);
  if (code == SQLITE_OK)
    code = sqlite3_exec(db, "CREATE TABLE kv(k INTEGER PRIMARY KEY, v INTEGER NOT NULL)",
                        NULL, NULL, NULL);
  if (code != SQLITE_OK) {
    sqlite3_close(db);
    return 1;
  }
  call->created = (GCNativeResource){db, destroy};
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
      call->output_words != (put ? 1u : 3u))
    return 1;
  const char *sql =
      put ? "INSERT OR REPLACE INTO kv VALUES(?1, ?2)" : "SELECT v FROM kv WHERE k = ?1";
  sqlite3_stmt *stmt = NULL;
  int code = sqlite3_prepare_v2(call->resource, sql, -1, &stmt, NULL);
  if (code == SQLITE_OK)
    code = sqlite3_bind_int64(stmt, 1, call->arguments[2]);
  if (code == SQLITE_OK && put)
    code = sqlite3_bind_int64(stmt, 2, call->arguments[3]);
  if (code == SQLITE_OK)
    code = sqlite3_step(stmt);
  if (get && code == SQLITE_ROW) {
    call->result[0] = 1;
    call->result[1] = sqlite3_column_int64(stmt, 0);
  } else if (put && code == SQLITE_DONE) {
    call->result[0] = 1;
  }
  // An absent row is the zero-initialized error arm (missing).
  int ok = code == SQLITE_DONE || (get && code == SQLITE_ROW);
  return sqlite3_finalize(stmt) != SQLITE_OK || !ok;
}

const GCNativeProvider graphc_native_kv = {GRAPHC_NATIVE_ABI, "sqlite3", "3", invoke};
