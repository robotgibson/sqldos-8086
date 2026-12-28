#include "sqlite3.h"
#include <stdio.h>
#include <string.h>

extern void sqlite3RegisterDosPCache(void);

static int g_pass = 0;
static int g_fail = 0;

static void check(int cond, const char *name){
  if( cond ){
    g_pass++;
    printf("[PASS] %s\n", name);
  }else{
    g_fail++;
    printf("[FAIL] %s\n", name);
  }
}

static int exec_ok(sqlite3 *db, const char *sql){
  char *err = 0;
  int rc = sqlite3_exec(db, sql, 0, 0, &err);
  if( rc != SQLITE_OK ){
    printf("  SQL ERR (%d): %s -> %s\n", rc, sql, err ? err : "");
    sqlite3_free(err);
    return 0;
  }
  return 1;
}

static int query_int(sqlite3 *db, const char *sql, long *pOut){
  sqlite3_stmt *stmt = 0;
  int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, 0);
  if( rc != SQLITE_OK ){ printf("  QRY PREP ERR (%d): %s -> %s\n", rc, sql, sqlite3_errmsg(db)); return 0; }
  rc = sqlite3_step(stmt);
  if( rc != SQLITE_ROW ){ printf("  QRY STEP ERR (%d): %s -> %s\n", rc, sql, sqlite3_errmsg(db)); }
  if( rc == SQLITE_ROW ){
    *pOut = (long)sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return 1;
  }
  sqlite3_finalize(stmt);
  return 0;
}

int main(void){
  sqlite3 *db = 0;
  sqlite3 *dbHost = 0;
  long val = 0;
  int i;
  char sqlBuf[128];

  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3RegisterDosPCache();
  printf("=== SQLite %s 16-bit Real-Mode DOS Unit Tests ===\n", sqlite3_libversion());

  remove("UNIT16.DB");
  check(sqlite3_open("UNIT16.DB", &db) == SQLITE_OK, "Open 8.3 database UNIT16.DB");
  check(exec_ok(db, "CREATE TABLE items(id INTEGER PRIMARY KEY, cat TEXT, qty INTEGER);"), "CREATE TABLE items");
  check(exec_ok(db, "CREATE INDEX idx_cat ON items(cat);"), "CREATE INDEX idx_cat");

  /* 16-bit signed integer boundaries */
  check(exec_ok(db, "INSERT INTO items VALUES(-32768, 'min16', 10);"), "INSERT min 16-bit rowid (-32768)");
  check(exec_ok(db, "INSERT INTO items VALUES(0, 'zero', 20);"), "INSERT zero rowid");
  check(exec_ok(db, "INSERT INTO items VALUES(32767, 'max16', 30);"), "INSERT max 16-bit rowid (32767)");

  /* Transaction ROLLBACK via 8.3 journal */
  check(exec_ok(db, "BEGIN; INSERT INTO items VALUES(100, 'temp', 999); ROLLBACK;"), "Transaction ROLLBACK");
  check(query_int(db, "SELECT COUNT(*) FROM items;", &val) && val == 3, "Row count == 3 after ROLLBACK");

  /* Aggregate & WHERE queries */
  check(query_int(db, "SELECT SUM(qty) FROM items WHERE id >= 0;", &val) && val == 50, "SUM(qty) WHERE id >= 0 == 50");

  /* UPDATE & DELETE */
  check(exec_ok(db, "UPDATE items SET qty = 40 WHERE id = 32767;"), "UPDATE row");
  check(exec_ok(db, "DELETE FROM items WHERE id = -32768;"), "DELETE row");
  check(query_int(db, "SELECT SUM(qty) FROM items;", &val) && val == 60, "SUM(qty) after UPDATE/DELETE == 60");

  /* Multi-table JOIN, NULL, and BLOB handling */
  check(exec_ok(db, "CREATE TABLE cats(cat TEXT PRIMARY KEY, label TEXT, tag BLOB);"), "CREATE TABLE cats (BLOB + JOIN)");
  check(exec_ok(db, "INSERT INTO cats VALUES('zero', 'Origin', X'CAFEBABE');"), "INSERT BLOB X'CAFEBABE'");
  check(exec_ok(db, "INSERT INTO cats VALUES('max16', NULL, NULL);"), "INSERT NULL text and blob");
  check(query_int(db, "SELECT SUM(i.qty) FROM items i JOIN cats c ON i.cat = c.cat WHERE c.tag IS NOT NULL;", &val) && val == 20,
        "JOIN with IS NOT NULL BLOB filter == 20");
  check(query_int(db, "SELECT LENGTH(tag) FROM cats WHERE cat = 'zero';", &val) && val == 4,
        "BLOB LENGTH(X'CAFEBABE') == 4");

  /* Close first schema connection and open dedicated BULK16.DB to keep DS schema minimal */
  sqlite3_close(db);
  sqlite3_release_memory(32767);
  db = 0;
  remove("BULK16.DB");
  sqlite3_open("BULK16.DB", &db);

  /* Multi-page B-tree splits across DOS Far-Memory PCache pool (120 rows) */
  check(exec_ok(db, "CREATE TABLE bulk(k INTEGER PRIMARY KEY, v INTEGER, pad TEXT);"), "CREATE TABLE bulk");
  {
    int batch;
    i = 1;
    for(batch = 0; batch < 3 && i <= 120; batch++){
      sqlite3_stmt *pIns = 0;
      exec_ok(db, "BEGIN;");
      if( sqlite3_prepare_v2(db, "INSERT INTO bulk VALUES(?1, ?2, ?3);", -1, &pIns, 0) != SQLITE_OK ) break;
      for(; i <= (batch + 1) * 40; i++){
        sprintf(sqlBuf, "far-page-%04d", i);
        sqlite3_bind_int(pIns, 1, i);
        sqlite3_bind_int(pIns, 2, i * 2);
        sqlite3_bind_text(pIns, 3, sqlBuf, -1, SQLITE_STATIC);
        if( sqlite3_step(pIns) != SQLITE_DONE ){
          printf("  BIND INSERT ERR at i=%d: %s\n", i, sqlite3_errmsg(db));
          break;
        }
        sqlite3_reset(pIns);
      }
      sqlite3_finalize(pIns);
      exec_ok(db, "COMMIT;");
      if( i <= (batch + 1) * 40 ) break;
    }
  }
  check(i == 121, "Bulk INSERT 120 rows across multiple 1 KB far pages");
  sqlite3_db_release_memory(db);
  check(query_int(db, "SELECT COUNT(*) FROM bulk;", &val) && val == 120, "Multi-page COUNT(*) == 120");
  check(query_int(db, "SELECT SUM(v) FROM bulk WHERE k BETWEEN 20 AND 100;", &val) && val == 9720,
        "Multi-page range SUM(v) == 9720");

  /* Persistence across close & reopen */
  sqlite3_close(db);
  db = 0;
  check(sqlite3_open("BULK16.DB", &db) == SQLITE_OK, "Reopen persisted multi-page BULK16.DB");
  check(query_int(db, "SELECT COUNT(*) FROM bulk;", &val) && val == 120, "Persisted multi-page count == 120");
  sqlite3_close(db);
  db = 0;
  sqlite3_release_memory(32767);

  /* Heavy-load stress test: 500 rows, unindexed ORDER BY, and 3-table JOIN */
  {
    sqlite3 *dbStress = 0;
    sqlite3_stmt *pSt = 0;
    int b, row = 1;
    remove("STRESS16.DB");
    check(sqlite3_open("STRESS16.DB", &dbStress) == SQLITE_OK, "Open STRESS16.DB for 2,000-row heavy-load suite");
    exec_ok(dbStress, "CREATE TABLE s_tiers(tid INTEGER PRIMARY KEY, mult INTEGER);");
    exec_ok(dbStress, "INSERT INTO s_tiers VALUES(1, 1), (2, 2);");
    exec_ok(dbStress, "CREATE TABLE s_users(uid INTEGER PRIMARY KEY, tid INTEGER, uname TEXT);");
    exec_ok(dbStress, "BEGIN;");
    for(i = 1; i <= 10; i++){
      sprintf(sqlBuf, "INSERT INTO s_users VALUES(%d, %d, 'user-%02d');", i, (i % 2) + 1, i);
      exec_ok(dbStress, sqlBuf);
    }
    exec_ok(dbStress, "COMMIT;");
    exec_ok(dbStress, "CREATE TABLE s_orders(oid INTEGER PRIMARY KEY, uid INTEGER, v INTEGER, sort_tag TEXT);");
    for(b = 0; b < 20 && row <= 2000; b++){
      exec_ok(dbStress, "BEGIN;");
      if( sqlite3_prepare_v2(dbStress, "INSERT INTO s_orders VALUES(?1, ?2, ?3, ?4);", -1, &pSt, 0) != SQLITE_OK ) break;
      for(; row <= (b + 1) * 100; row++){
        sprintf(sqlBuf, "tag-%04d", 5000 - row);
        sqlite3_bind_int(pSt, 1, row);
        sqlite3_bind_int(pSt, 2, ((row - 1) % 10) + 1);
        sqlite3_bind_int(pSt, 3, row * 3);
        sqlite3_bind_text(pSt, 4, sqlBuf, -1, SQLITE_STATIC);
        if( sqlite3_step(pSt) != SQLITE_DONE ){
          printf("  STRESS INSERT ERR at row=%d: %s\n", row, sqlite3_errmsg(dbStress));
          break;
        }
        sqlite3_reset(pSt);
        if( (row % 25) == 0 ) sqlite3_db_release_memory(dbStress);
      }
      sqlite3_finalize(pSt);
      sqlite3_db_release_memory(dbStress);
      exec_ok(dbStress, "COMMIT;");
      sqlite3_db_release_memory(dbStress);
      if( row <= (b + 1) * 100 ) break;
    }
    check(row == 2001 && query_int(dbStress, "SELECT COUNT(*) FROM s_orders;", &val) && val == 2000,
          "Heavy load: 2,000 rows inserted across 384-page far-memory pool");
    sqlite3_db_release_memory(dbStress);
    sqlite3_release_memory(32767);
    check(query_int(dbStress, "SELECT v FROM s_orders ORDER BY sort_tag DESC LIMIT 1;", &val) && val == 3,
          "Heavy load: unindexed ORDER BY across 2,000 rows == 3");
    sqlite3_db_release_memory(dbStress);
    check(query_int(dbStress,
          "SELECT SUM(o.v * t.mult) FROM s_orders o JOIN s_users u ON o.uid = u.uid JOIN s_tiers t ON u.tid = t.tid WHERE t.mult = 2;",
          &val) && val == 6000000L,
          "Heavy load: 3-table JOIN across 2,000 rows == 6000000");
    sqlite3_close(dbStress);
    remove("STRESS16.DB");
  }

  /* Bidirectional test: read 64-bit Linux-created HOST64.DB in 16-bit DOS */
  if( sqlite3_open("HOST64.DB", &dbHost) == SQLITE_OK ){
    check(query_int(dbHost, "SELECT SUM(score) FROM host_tbl;", &val) && val == 300,
          "Read 64-bit Linux HOST64.DB inside 16-bit DOS == 300");
    sqlite3_close(dbHost);
  }

  printf("=== SUMMARY: %d passed, %d failed ===\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
