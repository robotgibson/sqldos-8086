/*
** Full-featured 16-bit Real-Mode MS-DOS CLI Shell for SQLite 3.56.0
** Compact static DS footprint (< 3 KB) inside a 64 KB near-data segment.
*/
#include "sqlite3.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#ifdef __MSDOS__
#include <dos.h>
#endif

extern void sqlite3RegisterDosPCache(void);

#define MODE_LIST 0
#define MODE_CSV  1
#define MODE_LINE 2

static char g_zDb[40] = ":memory:";
static char g_zSep[8] = "|";
static char g_zNull[16] = "";
static char g_zOut[32] = "stdout";
static char g_scratch[192];
static FILE *g_out = 0;
static int g_headers = 1;
static int g_mode = MODE_LIST;
static int g_echo = 0;
static int g_timer = 0;

static unsigned long getTicks(void){
#ifdef __MSDOS__
  unsigned long __far *pTicks = (unsigned long __far *)0x0040006CUL;
  return *pTicks;
#else
  return 0;
#endif
}

static void printCsvField(FILE *out, const char *s){
  int needQuote = 0;
  const char *p;
  if( !s ) s = g_zNull;
  for(p=s; *p; p++){
    if( *p=='"' || *p==',' || *p=='\n' || *p=='\r' ){ needQuote = 1; break; }
  }
  if( !needQuote ){
    fputs(s, out);
    return;
  }
  fputc('"', out);
  for(p=s; *p; p++){
    if( *p=='"' ) fputc('"', out);
    fputc(*p, out);
  }
  fputc('"', out);
}

static int printCallback(void *pArg, int nCol, char **azVal, char **azCol){
  int *pFirst = (int*)pArg;
  FILE *out = g_out ? g_out : stdout;
  int i;

  if( g_mode == MODE_LINE ){
    if( pFirst && !(*pFirst) ) fputc('\n', out);
    if( pFirst ) *pFirst = 0;
    for(i=0; i<nCol; i++){
      fprintf(out, "%12s = %s\n", azCol[i] ? azCol[i] : "", azVal[i] ? azVal[i] : g_zNull);
    }
    return 0;
  }

  if( g_headers && pFirst && *pFirst ){
    for(i=0; i<nCol; i++){
      if( g_mode == MODE_CSV ){
        if( i ) fputc(',', out);
        printCsvField(out, azCol[i] ? azCol[i] : "");
      }else{
        fprintf(out, "%s%s", i ? g_zSep : "", azCol[i] ? azCol[i] : "");
      }
    }
    fputc('\n', out);
    *pFirst = 0;
  }

  for(i=0; i<nCol; i++){
    const char *v = azVal[i] ? azVal[i] : g_zNull;
    if( g_mode == MODE_CSV ){
      if( i ) fputc(',', out);
      printCsvField(out, v);
    }else{
      fprintf(out, "%s%s", i ? g_zSep : "", v);
    }
  }
  fputc('\n', out);
  return 0;
}

static void runSql(sqlite3 *db, const char *zSql){
  char *zErr = 0;
  int firstRow = 1;
  unsigned long t0 = g_timer ? getTicks() : 0;
  int rc;
  if( g_echo ) fprintf(g_out ? g_out : stdout, "%s\n", zSql);
  rc = sqlite3_exec(db, zSql, printCallback, &firstRow, &zErr);
  if( rc != SQLITE_OK ){
    printf("Error (%d): %s\n", rc, zErr ? zErr : sqlite3_errmsg(db));
    sqlite3_free(zErr);
  }
  sqlite3_db_release_memory(db);
  if( g_timer ){
    unsigned long dt = getTicks() - t0;
    unsigned long ms = (dt * 55UL);
    printf("Run Time: ~%lu.%03lu s (%lu ticks)\n", ms / 1000UL, ms % 1000UL, dt);
  }
}

static void dumpTable(sqlite3 *db, const char *zTbl){
  sqlite3_stmt *stmt = 0;
  FILE *out = g_out ? g_out : stdout;
  int nCol, i;

  snprintf(g_scratch, sizeof(g_scratch), "SELECT * FROM \"%s\";", zTbl);
  if( sqlite3_prepare_v2(db, g_scratch, -1, &stmt, 0) != SQLITE_OK ) return;
  nCol = sqlite3_column_count(stmt);
  while( sqlite3_step(stmt) == SQLITE_ROW ){
    fprintf(out, "INSERT INTO \"%s\" VALUES(", zTbl);
    for(i=0; i<nCol; i++){
      int t = sqlite3_column_type(stmt, i);
      if( i ) fputc(',', out);
      if( t == SQLITE_NULL ){
        fputs("NULL", out);
      }else if( t == SQLITE_INTEGER ){
        fprintf(out, "%ld", (long)sqlite3_column_int64(stmt, i));
      }else if( t == SQLITE_BLOB ){
        const unsigned char *b = (const unsigned char*)sqlite3_column_blob(stmt, i);
        int n = sqlite3_column_bytes(stmt, i), j;
        fputs("X'", out);
        for(j=0; j<n; j++) fprintf(out, "%02X", b[j]);
        fputc('\'', out);
      }else{
        const unsigned char *txt = sqlite3_column_text(stmt, i);
        fputc('\'', out);
        for(; txt && *txt; txt++){
          if( *txt == '\'' ) fputc('\'', out);
          fputc(*txt, out);
        }
        fputc('\'', out);
      }
    }
    fputs(");\n", out);
  }
  sqlite3_finalize(stmt);
}

static void runDump(sqlite3 *db, const char *zFilter){
  sqlite3_stmt *stmt = 0;
  FILE *out = g_out ? g_out : stdout;
  const char *sql = "SELECT name, type, sql FROM sqlite_master WHERE sql IS NOT NULL ORDER BY rowid;";
  fputs("BEGIN TRANSACTION;\n", out);
  if( sqlite3_prepare_v2(db, sql, -1, &stmt, 0) == SQLITE_OK ){
    while( sqlite3_step(stmt) == SQLITE_ROW ){
      const char *name = (const char*)sqlite3_column_text(stmt, 0);
      const char *type = (const char*)sqlite3_column_text(stmt, 1);
      const char *ddl  = (const char*)sqlite3_column_text(stmt, 2);
      if( zFilter && *zFilter && strcmp(name, zFilter) != 0 ) continue;
      fprintf(out, "%s;\n", ddl);
      if( strcmp(type, "table") == 0 ) dumpTable(db, name);
    }
    sqlite3_finalize(stmt);
  }
  fputs("COMMIT;\n", out);
}

static void trimRight(char *s){
  size_t n = strlen(s);
  while( n > 0 && (s[n-1]=='\n' || s[n-1]=='\r' || s[n-1]==' ' || s[n-1]=='\t') ){
    s[--n] = 0;
  }
}

static const char *skipSpace(const char *p){
  while( *p == ' ' || *p == '\t' ) p++;
  return p;
}

static int processStream(sqlite3 **pDb, FILE *in, int interactive){
  static char sqlBuf[512];
  char lineBuf[160];
  size_t sqlLen = 0;
  sqlBuf[0] = 0;

  while( 1 ){
    if( interactive ){
      printf(sqlLen == 0 ? "sqlite> " : "   ...> ");
      fflush(stdout);
    }
    if( !fgets(lineBuf, sizeof(lineBuf), in) ) break;
    trimRight(lineBuf);
    if( lineBuf[0] == 0 ) continue;

    if( sqlLen == 0 && lineBuf[0] == '.' ){
      if( strcmp(lineBuf, ".quit")==0 || strcmp(lineBuf, ".exit")==0 ){
        return 1;
      }else if( strcmp(lineBuf, ".help")==0 ){
        printf(".open [FILE]  .databases  .tables  .indices [TBL]  .schema  .dump [TBL]\n"
               ".headers on|off  .mode list|csv|line  .separator S  .nullvalue S\n"
               ".output [FILE]  .read FILE  .echo on|off  .timer on|off  .show  .mem  .quit\n");
      }else if( strcmp(lineBuf, ".open")==0 || strncmp(lineBuf, ".open ", 6)==0 ){
        const char *zFile = (lineBuf[5] == ' ') ? skipSpace(lineBuf + 6) : ":memory:";
        sqlite3 *newDb = 0;
        if( *zFile == 0 ) zFile = ":memory:";
        sqlite3_close(*pDb);
        *pDb = 0;
        if( sqlite3_open(zFile, &newDb) == SQLITE_OK ){
          *pDb = newDb;
          strncpy(g_zDb, zFile, sizeof(g_zDb) - 1);
          g_zDb[sizeof(g_zDb) - 1] = 0;
          printf("Connected to %s\n", g_zDb);
        }else{
          printf("Cannot open %s: rc=%d\n", zFile, newDb ? sqlite3_errcode(newDb) : 7);
          if( newDb ) sqlite3_close(newDb);
          sqlite3_open(":memory:", pDb);
          strcpy(g_zDb, ":memory:");
        }
      }else if( strcmp(lineBuf, ".databases")==0 || strcmp(lineBuf, ".database")==0 ){
        printf("main: %s\n", g_zDb);
      }else if( strcmp(lineBuf, ".tables")==0 ){
        runSql(*pDb, "SELECT name FROM sqlite_master WHERE type='table' ORDER BY name;");
      }else if( strcmp(lineBuf, ".indices")==0 || strncmp(lineBuf, ".indices ", 9)==0 ){
        const char *zTbl = (lineBuf[8] == ' ') ? skipSpace(lineBuf + 9) : "";
        if( *zTbl ){
          snprintf(g_scratch, sizeof(g_scratch), "SELECT name FROM sqlite_master WHERE type='index' AND tbl_name='%s';", zTbl);
          runSql(*pDb, g_scratch);
        }else{
          runSql(*pDb, "SELECT name FROM sqlite_master WHERE type='index' ORDER BY name;");
        }
      }else if( strcmp(lineBuf, ".schema")==0 ){
        runSql(*pDb, "SELECT sql FROM sqlite_master WHERE sql IS NOT NULL;");
      }else if( strcmp(lineBuf, ".dump")==0 || strncmp(lineBuf, ".dump ", 6)==0 ){
        const char *zTbl = (lineBuf[5] == ' ') ? skipSpace(lineBuf + 6) : "";
        runDump(*pDb, zTbl);
      }else if( strncmp(lineBuf, ".headers ", 9)==0 ){
        const char *v = skipSpace(lineBuf + 9);
        g_headers = (strcmp(v, "on")==0 || strcmp(v, "1")==0 || strcmp(v, "yes")==0);
      }else if( strncmp(lineBuf, ".mode ", 6)==0 ){
        const char *v = skipSpace(lineBuf + 6);
        if( strcmp(v, "csv")==0 ) g_mode = MODE_CSV;
        else if( strcmp(v, "line")==0 ) g_mode = MODE_LINE;
        else g_mode = MODE_LIST;
      }else if( strncmp(lineBuf, ".separator ", 11)==0 ){
        const char *v = (lineBuf[10]==' ') ? skipSpace(lineBuf + 11) : "";
        strncpy(g_zSep, v, sizeof(g_zSep) - 1);
        g_zSep[sizeof(g_zSep) - 1] = 0;
      }else if( strcmp(lineBuf, ".nullvalue")==0 || strncmp(lineBuf, ".nullvalue ", 11)==0 ){
        const char *v = skipSpace(lineBuf + 11);
        strncpy(g_zNull, v, sizeof(g_zNull) - 1);
        g_zNull[sizeof(g_zNull) - 1] = 0;
      }else if( strcmp(lineBuf, ".output")==0 || strncmp(lineBuf, ".output ", 8)==0 ){
        const char *v = (lineBuf[7] == ' ') ? skipSpace(lineBuf + 8) : "";
        if( g_out ){ fclose(g_out); g_out = 0; }
        if( *v == 0 || strcmp(v, "stdout")==0 ){
          strcpy(g_zOut, "stdout");
        }else{
          g_out = fopen(v, "w");
          if( !g_out ){
            printf("Cannot open output %s\n", v);
            strcpy(g_zOut, "stdout");
          }else{
            strncpy(g_zOut, v, sizeof(g_zOut) - 1);
            g_zOut[sizeof(g_zOut) - 1] = 0;
          }
        }
      }else if( strncmp(lineBuf, ".echo ", 6)==0 ){
        const char *v = skipSpace(lineBuf + 6);
        g_echo = (strcmp(v, "on")==0 || strcmp(v, "1")==0);
      }else if( strncmp(lineBuf, ".timer ", 7)==0 ){
        const char *v = skipSpace(lineBuf + 7);
        g_timer = (strcmp(v, "on")==0 || strcmp(v, "1")==0);
      }else if( strcmp(lineBuf, ".mem")==0 ){
#ifdef __MSDOS__
        unsigned int cs_r, ds_r, ss_r, sp_r, maxp = 0;
        __asm__ volatile ("mov %%cs,%0; mov %%ds,%1; mov %%ss,%2; mov %%sp,%3"
                          : "=r"(cs_r), "=r"(ds_r), "=r"(ss_r), "=r"(sp_r));
        _dos_allocmem(0xFFFF, &maxp);
        printf("CS=%04X DS=%04X SS=%04X SP=%04X sbrk=%04X freeDS=%uB farFree=%luKB\n",
               cs_r, ds_r, ss_r, sp_r, (unsigned int)sbrk(0),
               sp_r - (unsigned int)sbrk(0), ((unsigned long)maxp * 16UL) >> 10);
#endif
      }else if( strcmp(lineBuf, ".show")==0 ){
        printf("  database: %s\n"
               "      mode: %s\n"
               "   headers: %s\n"
               " separator: \"%s\"\n"
               " nullvalue: \"%s\"\n"
               "    output: %s\n"
               "      echo: %s\n"
               "     timer: %s\n",
               g_zDb,
               g_mode==MODE_CSV ? "csv" : (g_mode==MODE_LINE ? "line" : "list"),
               g_headers ? "on" : "off",
               g_zSep, g_zNull, g_zOut,
               g_echo ? "on" : "off",
               g_timer ? "on" : "off");
      }else if( strncmp(lineBuf, ".read ", 6)==0 ){
        const char *zFile = skipSpace(lineBuf + 6);
        FILE *fp = fopen(zFile, "r");
        if( !fp ){
          printf("Cannot open %s\n", zFile);
        }else{
          setvbuf(fp, 0, _IONBF, 0);
          processStream(pDb, fp, 0);
          fclose(fp);
        }
      }else{
        printf("Unknown command: %s (try .help)\n", lineBuf);
      }
      continue;
    }

    size_t addLen = strlen(lineBuf);
    if( sqlLen + addLen + 2 >= sizeof(sqlBuf) ){
      printf("Error: SQL buffer overflow (>511 bytes)\n");
      sqlLen = 0;
      sqlBuf[0] = 0;
      continue;
    }
    if( sqlLen > 0 ) sqlBuf[sqlLen++] = ' ';
    memcpy(sqlBuf + sqlLen, lineBuf, addLen);
    sqlLen += addLen;
    sqlBuf[sqlLen] = 0;

    if( sqlBuf[sqlLen - 1] == ';' ){
      runSql(*pDb, sqlBuf);
      sqlLen = 0;
      sqlBuf[0] = 0;
    }
  }
  if( sqlLen > 0 ){
    runSql(*pDb, sqlBuf);
  }
  return 0;
}

int main(int argc, char **argv){
  sqlite3 *db = 0;
  const char *zDb = (argc >= 2) ? argv[1] : ":memory:";
  int rc;

  strncpy(g_zDb, zDb, sizeof(g_zDb) - 1);
  g_zDb[sizeof(g_zDb) - 1] = 0;
  setvbuf(stdout, 0, _IONBF, 0);
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3RegisterDosPCache();
  rc = sqlite3_open(zDb, &db);
  if( rc != SQLITE_OK ){
    printf("Cannot open %s: rc=%d\n", zDb, rc);
    if( db ) sqlite3_close(db);
    return 1;
  }

  if( argc >= 3 ){
    runSql(db, argv[2]);
    sqlite3_close(db);
    return 0;
  }

  int isTTY = isatty(fileno(stdin));
  if( isTTY ){
    printf("SQLite %s (16-bit Real-Mode DOS)\n", sqlite3_libversion());
    printf("Connected to %s - Enter \".help\" or SQL ending with \";\"\n", zDb);
  }
  processStream(&db, stdin, isTTY);
  if( g_out ) fclose(g_out);
  sqlite3_close(db);
  return 0;
}
