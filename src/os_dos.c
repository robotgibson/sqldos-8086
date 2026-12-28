/*
** Minimal MS-DOS VFS for SQLite (ia16-elf-gcc + DOSBox).
** Uses unbuffered O_BINARY open/read/write/lseek for reliable DOS FAT16 I/O.
*/
#if SQLITE_OS_OTHER

#include "sqliteInt.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef O_BINARY
# define O_BINARY 0
#endif

typedef struct DosFile DosFile;
struct DosFile {
  sqlite3_file base;
  int fd;
  char *zPath;
  int eFileLock;
  int deleteOnClose;
};

static int dosClose(sqlite3_file *id){
  DosFile *p = (DosFile*)id;
  if( p->fd >= 0 ){
    close(p->fd);
    p->fd = -1;
  }
  if( p->deleteOnClose && p->zPath ){
    unlink(p->zPath);
  }
  sqlite3_free(p->zPath);
  p->zPath = 0;
  return SQLITE_OK;
}

static int dosRead(sqlite3_file *id, void *pBuf, int iAmt, sqlite3_int64 iOfst){
  DosFile *p = (DosFile*)id;
  int got;
  if( lseek(p->fd, (off_t)iOfst, SEEK_SET) < 0 ) return SQLITE_IOERR_READ;
  got = read(p->fd, pBuf, (unsigned int)iAmt);
  if( got == iAmt ) return SQLITE_OK;
  if( got < 0 ) return SQLITE_IOERR_READ;
  memset(((char*)pBuf) + got, 0, (size_t)(iAmt - got));
  return SQLITE_IOERR_SHORT_READ;
}

static int dosWrite(sqlite3_file *id, const void *pBuf, int iAmt, sqlite3_int64 iOfst){
  DosFile *p = (DosFile*)id;
  int wrote;
  if( lseek(p->fd, (off_t)iOfst, SEEK_SET) < 0 ) return SQLITE_IOERR_WRITE;
  wrote = write(p->fd, pBuf, (unsigned int)iAmt);
  if( wrote != iAmt ) return SQLITE_IOERR_WRITE;
  return SQLITE_OK;
}

static int dosTruncate(sqlite3_file *id, sqlite3_int64 nByte){
  DosFile *p = (DosFile*)id;
  if( ftruncate(p->fd, (off_t)nByte) != 0 ) return SQLITE_IOERR_TRUNCATE;
  return SQLITE_OK;
}

static int dosSync(sqlite3_file *id, int flags){
  (void)id; (void)flags;
  return SQLITE_OK;
}

static int dosFileSize(sqlite3_file *id, sqlite3_int64 *pSize){
  DosFile *p = (DosFile*)id;
  off_t end = lseek(p->fd, 0L, SEEK_END);
  if( end < 0 ) return SQLITE_IOERR_FSTAT;
  *pSize = (sqlite3_int64)end;
  return SQLITE_OK;
}

static int dosLock(sqlite3_file *id, int eFileLock){
  DosFile *p = (DosFile*)id;
  p->eFileLock = eFileLock;
  return SQLITE_OK;
}

static int dosUnlock(sqlite3_file *id, int eFileLock){
  DosFile *p = (DosFile*)id;
  p->eFileLock = eFileLock;
  return SQLITE_OK;
}

static int dosCheckReservedLock(sqlite3_file *id, int *pResOut){
  DosFile *p = (DosFile*)id;
  *pResOut = (p->eFileLock >= SQLITE_LOCK_RESERVED);
  return SQLITE_OK;
}

static int dosFileControl(sqlite3_file *id, int op, void *pArg){
  (void)id; (void)op; (void)pArg;
  return SQLITE_NOTFOUND;
}

static int dosSectorSize(sqlite3_file *id){
  (void)id;
  return 512;
}

static int dosDeviceCharacteristics(sqlite3_file *id){
  (void)id;
  return 0;
}

static const sqlite3_io_methods dosIoMethods = {
  1,
  dosClose,
  dosRead,
  dosWrite,
  dosTruncate,
  dosSync,
  dosFileSize,
  dosLock,
  dosUnlock,
  dosCheckReservedLock,
  dosFileControl,
  dosSectorSize,
  dosDeviceCharacteristics,
  0, 0, 0, 0, 0, 0
};

static int dosOpen(
  sqlite3_vfs *pVfs,
  const char *zName,
  sqlite3_file *id,
  int flags,
  int *pOutFlags
){
  DosFile *p = (DosFile*)id;
  char zTmp[32];
  const char *zPath = zName;
  int oflags = O_BINARY;
  int fd;

  (void)pVfs;
  memset(p, 0, sizeof(*p));
  p->fd = -1;

  if( !zPath ){
    static unsigned int tmpSeq = 0;
    sqlite3_snprintf(sizeof(zTmp), zTmp, "SQTMP%03u.TMP", (++tmpSeq) & 0x3FF);
    zPath = zTmp;
  }

  if( flags & SQLITE_OPEN_READWRITE ){
    oflags |= O_RDWR;
  }else{
    oflags |= O_RDONLY;
  }
  if( flags & SQLITE_OPEN_CREATE ){
    oflags |= O_CREAT;
  }

  fd = open(zPath, oflags, 0666);
  if( fd < 0 ){
    return SQLITE_CANTOPEN;
  }

  p->base.pMethods = &dosIoMethods;
  p->fd = fd;
  p->zPath = sqlite3_mprintf("%s", zPath);
  p->deleteOnClose = (flags & SQLITE_OPEN_DELETEONCLOSE) ? 1 : 0;
  if( pOutFlags ) *pOutFlags = flags;
  return SQLITE_OK;
}

static int dosDelete(sqlite3_vfs *pVfs, const char *zPath, int dirSync){
  (void)pVfs; (void)dirSync;
  unlink(zPath);
  return SQLITE_OK;
}

static int dosAccess(sqlite3_vfs *pVfs, const char *zPath, int flags, int *pResOut){
  (void)pVfs; (void)flags;
  *pResOut = (access(zPath, F_OK) == 0) ? 1 : 0;
  return SQLITE_OK;
}

static int dosFullPathname(sqlite3_vfs *pVfs, const char *zPath, int nOut, char *zOut){
  (void)pVfs;
  sqlite3_snprintf(nOut, zOut, "%s", zPath);
  return SQLITE_OK;
}

static int dosRandomness(sqlite3_vfs *pVfs, int nByte, char *zBuf){
  int i;
  (void)pVfs;
  for(i=0; i<nByte; i++){
    zBuf[i] = (char)(rand() & 0xff);
  }
  return nByte;
}

static int dosSleep(sqlite3_vfs *pVfs, int microseconds){
  (void)pVfs;
  usleep((unsigned int)microseconds);
  return microseconds;
}

static int dosCurrentTimeInt64(sqlite3_vfs *pVfs, sqlite3_int64 *piNow){
  (void)pVfs;
#ifdef SQLITE_16BIT_SMALL
  *piNow = (sqlite3_int64)(time(0) & 0x7fff);
#else
  {
    static const sqlite3_int64 unixEpoch = 24405875 * (sqlite3_int64)8640000;
    *piNow = unixEpoch + (sqlite3_int64)time(0) * 1000;
  }
#endif
  return SQLITE_OK;
}

static int dosCurrentTime(sqlite3_vfs *pVfs, double *prNow){
  sqlite3_int64 iNow = 0;
  dosCurrentTimeInt64(pVfs, &iNow);
  *prNow = iNow / 86400000.0;
  return SQLITE_OK;
}

static sqlite3_vfs dosVfs = {
  1,
  sizeof(DosFile),
  64,
  0,
  "dos",
  0,
  dosOpen,
  dosDelete,
  dosAccess,
  dosFullPathname,
  0, 0, 0, 0,
  dosRandomness,
  dosSleep,
  dosCurrentTime,
  0,
  dosCurrentTimeInt64,
  0, 0, 0
};

int sqlite3_os_init(void){
  sqlite3_vfs_register(&dosVfs, 1);
  return SQLITE_OK;
}

int sqlite3_os_end(void){
  return SQLITE_OK;
}

#endif /* SQLITE_OS_OTHER */
