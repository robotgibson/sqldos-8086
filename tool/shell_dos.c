/*
** Full-featured 16-bit Real-Mode MS-DOS CLI Shell for SQLite 3.56.0
** Zero stdio (printf/fprintf/FILE) overhead: uses direct DOS INT 21h handles.
*/
#include "sqlite3.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __MSDOS__
#include <dos.h>
#include <fcntl.h>
#else
#include <fcntl.h>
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
static int g_outFd = 1;
static int g_headers = 1;
static int g_mode = MODE_LIST;
static int g_echo = 0;
static int g_timer = 0;
static unsigned int g_stmtNum = 0;
static char g_outBuf[128];
static unsigned int g_outLen = 0;
static int g_outBufFd = 1;

static void flushOut(void){
  if( g_outLen == 0 ) return;
#ifdef __MSDOS__
  {
    unsigned int w = 0;
    _dos_write(g_outBufFd, g_outBuf, g_outLen, &w);
  }
#else
  (void)write(g_outBufFd, g_outBuf, g_outLen);
#endif
  g_outLen = 0;
}

static void dosWriteBytes(int fd, const void *buf, unsigned int len){
  const char *p = (const char *)buf;
  unsigned int i;
  if( len == 0 ) return;
  if( g_outLen > 0 && g_outBufFd != fd ) flushOut();
  g_outBufFd = fd;
  for(i=0; i<len; i++){
#ifdef __MSDOS__
    if( p[i] == '\n' ){
      if( g_outLen + 2 > sizeof(g_outBuf) ) flushOut();
      g_outBuf[g_outLen++] = '\r';
      g_outBuf[g_outLen++] = '\n';
      flushOut();
      continue;
    }
#endif
    if( g_outLen >= sizeof(g_outBuf) ) flushOut();
    g_outBuf[g_outLen++] = p[i];
  }
}

static void outStr(int fd, const char *s){
  if( s ) dosWriteBytes(fd, s, (unsigned int)strlen(s));
}

static void outChr(int fd, char c){
  dosWriteBytes(fd, &c, 1);
}

static void outULong(int fd, unsigned long v){
  char tmp[16];
  int n = 0;
  if( v == 0 ){
    outChr(fd, '0');
    return;
  }
  while( v > 0 ){
    tmp[n++] = (char)('0' + (v % 10UL));
    v /= 10UL;
  }
  while( n > 0 ) outChr(fd, tmp[--n]);
}

static void outInt64(int fd, sqlite3_int64 v){
  if( v < 0 ){
    outChr(fd, '-');
    outULong(fd, (unsigned long)(-(v + 1)) + 1UL);
  }else{
    outULong(fd, (unsigned long)v);
  }
}

static void outHexByte(int fd, unsigned char b){
  static const char hex[] = "0123456789ABCDEF";
  char out[2];
  out[0] = hex[(b >> 4) & 0x0F];
  out[1] = hex[b & 0x0F];
  dosWriteBytes(fd, out, 2);
}

static void outHex16(int fd, unsigned int v){
  outHexByte(fd, (unsigned char)(v >> 8));
  outHexByte(fd, (unsigned char)(v & 0xFF));
}

static void outPadRight12(int fd, const char *s){
  size_t len = s ? strlen(s) : 0;
  while( len < 12 ){
    outChr(fd, ' ');
    len++;
  }
  if( s ) outStr(fd, s);
}

static void strAppend(char *dst, size_t maxDst, const char *src){
  size_t d = strlen(dst);
  size_t s = src ? strlen(src) : 0;
  if( d + 1 >= maxDst ) return;
  if( s > maxDst - d - 1 ) s = maxDst - d - 1;
  if( s > 0 ) memcpy(dst + d, src, s);
  dst[d + s] = 0;
}

static unsigned long getTicks(void){
#ifdef __MSDOS__
  unsigned long __far *pTicks = (unsigned long __far *)0x0040006CUL;
  return *pTicks;
#else
  return 0;
#endif
}

static void printCsvField(int fd, const char *s){
  int needQuote = 0;
  const char *p;
  if( !s ) s = g_zNull;
  for(p=s; *p; p++){
    if( *p=='"' || *p==',' || *p=='\n' || *p=='\r' ){ needQuote = 1; break; }
  }
  if( !needQuote ){
    outStr(fd, s);
    return;
  }
  outChr(fd, '"');
  for(p=s; *p; p++){
    if( *p=='"' ) outChr(fd, '"');
    outChr(fd, *p);
  }
  outChr(fd, '"');
}

static int printCallback(void *pArg, int nCol, char **azVal, char **azCol){
  int *pFirst = (int*)pArg;
  int fd = g_outFd;
  int i;

  if( g_mode == MODE_LINE ){
    if( pFirst && !(*pFirst) ) outChr(fd, '\n');
    if( pFirst ) *pFirst = 0;
    for(i=0; i<nCol; i++){
      outPadRight12(fd, azCol[i] ? azCol[i] : "");
      outStr(fd, " = ");
      outStr(fd, azVal[i] ? azVal[i] : g_zNull);
      outChr(fd, '\n');
    }
    return 0;
  }

  if( g_headers && pFirst && *pFirst ){
    for(i=0; i<nCol; i++){
      if( g_mode == MODE_CSV ){
        if( i ) outChr(fd, ',');
        printCsvField(fd, azCol[i] ? azCol[i] : "");
      }else{
        if( i ) outStr(fd, g_zSep);
        outStr(fd, azCol[i] ? azCol[i] : "");
      }
    }
    outChr(fd, '\n');
    *pFirst = 0;
  }

  for(i=0; i<nCol; i++){
    const char *v = azVal[i] ? azVal[i] : g_zNull;
    if( g_mode == MODE_CSV ){
      if( i ) outChr(fd, ',');
      printCsvField(fd, v);
    }else{
      if( i ) outStr(fd, g_zSep);
      outStr(fd, v);
    }
  }
  outChr(fd, '\n');
  return 0;
}

static void runSql(sqlite3 **pDb, const char *zSql){
  sqlite3 *db = *pDb;
  char *zErr = 0;
  int firstRow = 1;
  unsigned long t0 = g_timer ? getTicks() : 0;
  int rc;
  if( g_echo ){
    outStr(g_outFd, zSql);
    outChr(g_outFd, '\n');
  }
  g_stmtNum++;
  rc = sqlite3_exec(db, zSql, printCallback, &firstRow, &zErr);
  if( rc != SQLITE_OK ){
    outStr(1, "Error (");
    outInt64(1, rc);
    outStr(1, ") [stmt #");
    outULong(1, (unsigned long)g_stmtNum);
    outStr(1, "]: ");
    outStr(1, zErr ? zErr : sqlite3_errmsg(db));
    outChr(1, '\n');
    if( zErr && (rc & 0xff) != SQLITE_NOMEM ) sqlite3_free(zErr);
    if( (rc & 0xff) == SQLITE_NOMEM ){
      sqlite3_close(db);
      *pDb = 0;
      sqlite3_open(g_zDb, pDb);
      db = *pDb;
    }
  }
  sqlite3_db_release_memory(db);
  if( g_timer ){
    unsigned long dt = getTicks() - t0;
    unsigned long ms = dt * 55UL;
    unsigned long frac = ms % 1000UL;
    outStr(1, "Run Time: ~");
    outULong(1, ms / 1000UL);
    outChr(1, '.');
    if( frac < 100UL ) outChr(1, '0');
    if( frac < 10UL ) outChr(1, '0');
    outULong(1, frac);
    outStr(1, " s (");
    outULong(1, dt);
    outStr(1, " ticks)\n");
  }
}

static void dumpTable(sqlite3 *db, const char *zTbl){
  sqlite3_stmt *stmt = 0;
  int fd = g_outFd;
  int nCol, i;

  g_scratch[0] = 0;
  strAppend(g_scratch, sizeof(g_scratch), "SELECT * FROM \"");
  strAppend(g_scratch, sizeof(g_scratch), zTbl);
  strAppend(g_scratch, sizeof(g_scratch), "\";");
  if( sqlite3_prepare_v2(db, g_scratch, -1, &stmt, 0) != SQLITE_OK ) return;
  nCol = sqlite3_column_count(stmt);
  while( sqlite3_step(stmt) == SQLITE_ROW ){
    outStr(fd, "INSERT INTO \"");
    outStr(fd, zTbl);
    outStr(fd, "\" VALUES(");
    for(i=0; i<nCol; i++){
      int t = sqlite3_column_type(stmt, i);
      if( i ) outChr(fd, ',');
      if( t == SQLITE_NULL ){
        outStr(fd, "NULL");
      }else if( t == SQLITE_INTEGER ){
        outInt64(fd, sqlite3_column_int64(stmt, i));
      }else if( t == SQLITE_BLOB ){
        const unsigned char *b = (const unsigned char*)sqlite3_column_blob(stmt, i);
        int n = sqlite3_column_bytes(stmt, i), j;
        outStr(fd, "X'");
        for(j=0; j<n; j++) outHexByte(fd, b[j]);
        outChr(fd, '\'');
      }else{
        const unsigned char *txt = sqlite3_column_text(stmt, i);
        outChr(fd, '\'');
        for(; txt && *txt; txt++){
          if( *txt == '\'' ) outChr(fd, '\'');
          outChr(fd, (char)*txt);
        }
        outChr(fd, '\'');
      }
    }
    outStr(fd, ");\n");
  }
  sqlite3_finalize(stmt);
}

static void runDump(sqlite3 *db, const char *zFilter){
  sqlite3_stmt *stmt = 0;
  int fd = g_outFd;
  const char *sql = "SELECT name, type, sql FROM sqlite_master WHERE sql IS NOT NULL ORDER BY rowid;";
  outStr(fd, "BEGIN TRANSACTION;\n");
  if( sqlite3_prepare_v2(db, sql, -1, &stmt, 0) == SQLITE_OK ){
    while( sqlite3_step(stmt) == SQLITE_ROW ){
      const char *name = (const char*)sqlite3_column_text(stmt, 0);
      const char *type = (const char*)sqlite3_column_text(stmt, 1);
      const char *ddl  = (const char*)sqlite3_column_text(stmt, 2);
      if( zFilter && *zFilter && strcmp(name, zFilter) != 0 ) continue;
      outStr(fd, ddl);
      outStr(fd, ";\n");
      if( strcmp(type, "table") == 0 ) dumpTable(db, name);
    }
    sqlite3_finalize(stmt);
  }
  outStr(fd, "COMMIT;\n");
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

typedef struct DosLineReader DosLineReader;
struct DosLineReader {
  int fd;
  unsigned int chunk;
  unsigned int pos;
  unsigned int len;
  char buf[128];
};

static int dosReadLine(DosLineReader *r, char *buf, int maxLen){
#ifdef __MSDOS__
  if( r->chunk == 1U && r->fd == 0 ){
    unsigned char kbuf[162];
    union REGS regs;
    unsigned int got;
    kbuf[0] = (unsigned char)(maxLen > 160 ? 159 : maxLen - 1);
    kbuf[1] = 0;
    memset(&regs, 0, sizeof(regs));
    regs.h.ah = 0x0A;
    regs.x.dx = (unsigned int)(uintptr_t)kbuf;
    intdos(&regs, &regs);
    outChr(1, '\n');
    flushOut();
    got = (unsigned int)kbuf[1];
    if( got > 0 && kbuf[2] == 0x1A ) return 0;
    if( got >= (unsigned int)maxLen ) got = (unsigned int)maxLen - 1U;
    if( got > 0 ) memcpy(buf, &kbuf[2], got);
    buf[got] = 0;
    return 1;
  }
#endif
  {
    int n = 0;
    while( n + 1 < maxLen ){
      char ch;
      if( r->pos >= r->len ){
        r->pos = 0;
        r->len = 0;
#ifdef __MSDOS__
        if( _dos_read(r->fd, r->buf, r->chunk, &r->len) != 0 || r->len == 0 ) break;
#else
        {
          int got = (int)read(r->fd, r->buf, r->chunk);
          if( got <= 0 ) break;
          r->len = (unsigned int)got;
        }
#endif
      }
      ch = r->buf[r->pos++];
      if( ch == 0x1A ){
        r->pos = r->len;
        break;
      }
      if( ch == '\r' ){
        buf[n] = 0;
        if( r->pos < r->len && r->buf[r->pos] == '\n' ) r->pos++;
        break;
      }
      buf[n++] = ch;
      if( ch == '\n' ) break;
    }
    buf[n] = 0;
    return n > 0;
  }
}

static int dosIsConsole(int fd){
#ifdef __MSDOS__
  union REGS r;
  memset(&r, 0, sizeof(r));
  r.x.ax = 0x4400;
  r.x.bx = (unsigned int)fd;
  intdos(&r, &r);
  if( r.x.cflag ) return 0;
  return (r.x.dx & 0x0080) ? 1 : 0;
#else
  return isatty(fd);
#endif
}

static int processStream(sqlite3 **pDb, int inFd, int interactive){
  static char sqlBuf[512];
  DosLineReader reader;
  char lineBuf[160];
  size_t sqlLen = 0;
  sqlBuf[0] = 0;
  reader.fd = inFd;
  reader.chunk = interactive ? 1U : (unsigned int)sizeof(reader.buf);
  reader.pos = 0;
  reader.len = 0;

  while( 1 ){
    if( interactive ){
      outStr(1, sqlLen == 0 ? "sqlite> " : "   ...> ");
      flushOut();
    }
    if( !dosReadLine(&reader, lineBuf, sizeof(lineBuf)) ) break;
    trimRight(lineBuf);
    if( lineBuf[0] == 0 ) continue;

    if( sqlLen == 0 && lineBuf[0] == '.' ){
      if( strcmp(lineBuf, ".quit")==0 || strcmp(lineBuf, ".exit")==0 ){
        return 1;
      }else if( strcmp(lineBuf, ".help")==0 ){
        outStr(1, ".open [FILE]  .databases  .tables  .indices [TBL]  .schema  .dump [TBL]\n"
                  ".headers on|off  .mode list|csv|line  .separator S  .nullvalue S\n"
                  ".output [FILE]  .read FILE  .echo on|off  .timer on|off  .show  .mem  .dbinfo  .quit\n");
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
          outStr(1, "Connected to ");
          outStr(1, g_zDb);
          outChr(1, '\n');
        }else{
          outStr(1, "Cannot open ");
          outStr(1, zFile);
          outStr(1, ": rc=");
          outInt64(1, newDb ? sqlite3_errcode(newDb) : 7);
          outChr(1, '\n');
          if( newDb ) sqlite3_close(newDb);
          sqlite3_open(":memory:", pDb);
          strcpy(g_zDb, ":memory:");
        }
      }else if( strcmp(lineBuf, ".databases")==0 || strcmp(lineBuf, ".database")==0 ){
        outStr(1, "main: ");
        outStr(1, g_zDb);
        outChr(1, '\n');
      }else if( strcmp(lineBuf, ".tables")==0 ){
        runSql(pDb, "SELECT name FROM sqlite_master WHERE type='table' ORDER BY name;");
      }else if( strcmp(lineBuf, ".indices")==0 || strncmp(lineBuf, ".indices ", 9)==0 ){
        const char *zTbl = (lineBuf[8] == ' ') ? skipSpace(lineBuf + 9) : "";
        if( *zTbl ){
          g_scratch[0] = 0;
          strAppend(g_scratch, sizeof(g_scratch), "SELECT name FROM sqlite_master WHERE type='index' AND tbl_name='");
          strAppend(g_scratch, sizeof(g_scratch), zTbl);
          strAppend(g_scratch, sizeof(g_scratch), "';");
          runSql(pDb, g_scratch);
        }else{
          runSql(pDb, "SELECT name FROM sqlite_master WHERE type='index' ORDER BY name;");
        }
      }else if( strcmp(lineBuf, ".schema")==0 ){
        runSql(pDb, "SELECT sql FROM sqlite_master WHERE sql IS NOT NULL;");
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
        flushOut();
        flushOut();
  if( g_outFd != 1 ){
#ifdef __MSDOS__
          _dos_close(g_outFd);
#else
          close(g_outFd);
#endif
          g_outFd = 1;
        }
        if( *v == 0 || strcmp(v, "stdout")==0 ){
          strcpy(g_zOut, "stdout");
        }else{
          int newFd = -1;
#ifdef __MSDOS__
          if( _dos_creat(v, _A_NORMAL, &newFd) != 0 ) newFd = -1;
#else
          newFd = open(v, O_WRONLY | O_CREAT | O_TRUNC, 0666);
#endif
          if( newFd < 0 ){
            outStr(1, "Cannot open output ");
            outStr(1, v);
            outChr(1, '\n');
            strcpy(g_zOut, "stdout");
          }else{
            g_outFd = newFd;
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
        outStr(1, "CS="); outHex16(1, cs_r);
        outStr(1, " DS="); outHex16(1, ds_r);
        outStr(1, " SS="); outHex16(1, ss_r);
        outStr(1, " SP="); outHex16(1, sp_r);
        outStr(1, " sbrk="); outHex16(1, (unsigned int)sbrk(0));
        outStr(1, " freeDS="); outULong(1, (unsigned long)(sp_r - (unsigned int)sbrk(0)));
        outStr(1, "B farFree="); outULong(1, ((unsigned long)maxp * 16UL) >> 10);
        outStr(1, "KB\n");
#endif
      }else if( strcmp(lineBuf, ".dbinfo")==0 ){
        sqlite3_file *pFile = 0;
        sqlite3_int64 dbBytes = 0;
        if( *pDb && sqlite3_file_control(*pDb, "main", SQLITE_FCNTL_FILE_POINTER, &pFile) == SQLITE_OK
         && pFile && pFile->pMethods && pFile->pMethods->xFileSize ){
          pFile->pMethods->xFileSize(pFile, &dbBytes);
        }
        outStr(1, "db="); outStr(1, g_zDb);
        outStr(1, " size="); outInt64(1, dbBytes);
        outStr(1, "B ("); outInt64(1, dbBytes >> 9);
        outStr(1, " pages)");
#ifdef __MSDOS__
        {
          union REGS dr;
          memset(&dr, 0, sizeof(dr));
          dr.h.ah = 0x36;
          dr.h.dl = 0;
          intdos(&dr, &dr);
          if( dr.x.ax != 0xFFFFU ){
            unsigned long freeKB = (((unsigned long)dr.x.bx * (unsigned long)dr.x.ax) * ((unsigned long)dr.x.cx >> 9)) >> 1;
            outStr(1, " diskFree="); outULong(1, freeKB); outStr(1, "KB");
          }
        }
#endif
        outChr(1, '\n');
        runSql(pDb, "SELECT type, COUNT(*) AS cnt FROM sqlite_master GROUP BY type;");
      }else if( strcmp(lineBuf, ".show")==0 ){
        outStr(1, "  database: "); outStr(1, g_zDb); outChr(1, '\n');
        outStr(1, "      mode: "); outStr(1, g_mode==MODE_CSV ? "csv" : (g_mode==MODE_LINE ? "line" : "list")); outChr(1, '\n');
        outStr(1, "   headers: "); outStr(1, g_headers ? "on" : "off"); outChr(1, '\n');
        outStr(1, " separator: \""); outStr(1, g_zSep); outStr(1, "\"\n");
        outStr(1, " nullvalue: \""); outStr(1, g_zNull); outStr(1, "\"\n");
        outStr(1, "    output: "); outStr(1, g_zOut); outChr(1, '\n');
        outStr(1, "      echo: "); outStr(1, g_echo ? "on" : "off"); outChr(1, '\n');
        outStr(1, "     timer: "); outStr(1, g_timer ? "on" : "off"); outChr(1, '\n');
      }else if( strncmp(lineBuf, ".read ", 6)==0 ){
        const char *zFile = skipSpace(lineBuf + 6);
        int readFd = -1;
#ifdef __MSDOS__
        if( _dos_open(zFile, O_RDONLY, &readFd) != 0 ) readFd = -1;
#else
        readFd = open(zFile, O_RDONLY);
#endif
        if( readFd < 0 ){
          outStr(1, "Cannot open ");
          outStr(1, zFile);
          outChr(1, '\n');
        }else{
          processStream(pDb, readFd, 0);
#ifdef __MSDOS__
          _dos_close(readFd);
#else
          close(readFd);
#endif
        }
      }else{
        outStr(1, "Unknown command: ");
        outStr(1, lineBuf);
        outStr(1, " (try .help)\n");
      }
      continue;
    }

    size_t addLen = strlen(lineBuf);
    if( sqlLen + addLen + 2 >= sizeof(sqlBuf) ){
      outStr(1, "Error: SQL buffer overflow (>511 bytes)\n");
      sqlLen = 0;
      sqlBuf[0] = 0;
      continue;
    }
    if( sqlLen > 0 ) sqlBuf[sqlLen++] = ' ';
    memcpy(sqlBuf + sqlLen, lineBuf, addLen);
    sqlLen += addLen;
    sqlBuf[sqlLen] = 0;

    if( sqlBuf[sqlLen - 1] == ';' ){
      runSql(pDb, sqlBuf);
      sqlLen = 0;
      sqlBuf[0] = 0;
    }
  }
  if( sqlLen > 0 ){
    runSql(pDb, sqlBuf);
  }
  return 0;
}

int main(int argc, char **argv){
  sqlite3 *db = 0;
  const char *zDb = (argc >= 2) ? argv[1] : ":memory:";
  int rc;

  strncpy(g_zDb, zDb, sizeof(g_zDb) - 1);
  g_zDb[sizeof(g_zDb) - 1] = 0;
  sqlite3RegisterDosPCache();
  rc = sqlite3_open(zDb, &db);
  if( rc != SQLITE_OK ){
    outStr(1, "Cannot open ");
    outStr(1, zDb);
    outStr(1, ": rc=");
    outInt64(1, rc);
    outChr(1, '\n');
    if( db ) sqlite3_close(db);
    return 1;
  }

  if( argc >= 3 ){
    runSql(&db, argv[2]);
    sqlite3_close(db);
    return 0;
  }

  int isTTY = dosIsConsole(0);
  if( isTTY ){
    outStr(1, "SQLite ");
    outStr(1, sqlite3_libversion());
    outStr(1, " (16-bit Real-Mode DOS)\nConnected to ");
    outStr(1, zDb);
    outStr(1, " - Enter \".help\" or SQL ending with \";\"\n");
  }
  processStream(&db, 0, isTTY);
  if( g_outFd != 1 ){
#ifdef __MSDOS__
    _dos_close(g_outFd);
#else
    close(g_outFd);
#endif
  }
  flushOut();
  sqlite3_close(db);
  return 0;
}
