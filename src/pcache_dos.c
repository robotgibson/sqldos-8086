/*
** Compact Real-Mode MS-DOS Page Cache (sqlite3_pcache_methods2).
** - Keeps all cached pages AND page-table metadata in DOS far memory (INT 21h AH=48h)
**   so each DosPCache handle uses only ~40 bytes in DS.
** - Shares a single global 8-slot near-heap working table (~4.7 KB) in DS across
**   all open pagers (main DB + temp sort DB) via explicit pOwner tracking.
*/
#include "sqlite3.h"
#include <stdlib.h>
#include <string.h>

#ifdef __MSDOS__
# include <dos.h>
# include <i86.h>
# include <unistd.h>
#endif

#define DOS_FAR_MAX_PAGES      384
#define DOS_FAR_MEM_PAGES       16
#define DOS_FAR_MIN_PAGES        8
#define DOS_FAR_RESERVE_PARAS 2048U
#define DOS_NEAR_SLOTS           8
#define DOS_NEAR_MIN_HEADROOM 256U

typedef struct DosPCache DosPCache;

typedef struct DosNearSlot {
  sqlite3_pcache_page page; /* Must be first: pBuf + pExtra */
  DosPCache *pOwner;        /* Owning DosPCache instance, or 0 if free */
  unsigned int pgno;        /* 0 if slot is free */
  unsigned char pinned;
  unsigned char dirty;
  int farIdx;               /* Index in owner's far pool, or -1 */
} DosNearSlot;

struct DosPCache {
  int szPage;
  int szExtra;
  int bPurgeable;
  int nFarMax;
  int evictCursor;
#ifdef __MSDOS__
  unsigned int farSeg;      /* Base paragraph segment: [meta 1KB | page 0 .. N-1] */
#else
  unsigned char *pHostPool;
#endif
};

static unsigned char *g_pSharedNearBuf = 0;
static int g_nSharedStride = 0;
static DosNearSlot g_aSharedNear[DOS_NEAR_SLOTS];

static unsigned int dosGetFarPgno(DosPCache *p, int idx){
#ifdef __MSDOS__
  const unsigned int __far *tbl = (const unsigned int __far *)MK_FP(p->farSeg, 0);
  return tbl[idx];
#else
  return ((unsigned int*)p->pHostPool)[idx];
#endif
}

static void dosSetFarPgno(DosPCache *p, int idx, unsigned int pgno){
#ifdef __MSDOS__
  unsigned int __far *tbl = (unsigned int __far *)MK_FP(p->farSeg, 0);
  tbl[idx] = pgno;
#else
  ((unsigned int*)p->pHostPool)[idx] = pgno;
#endif
}

static unsigned char dosGetFarFlag(DosPCache *p, int which, int idx){
  unsigned int off = (unsigned int)(768 + which * 384 + idx);
#ifdef __MSDOS__
  const unsigned char __far *tbl = (const unsigned char __far *)MK_FP(p->farSeg, off);
  return *tbl;
#else
  return p->pHostPool[off];
#endif
}

static void dosSetFarFlag(DosPCache *p, int which, int idx, unsigned char val){
  unsigned int off = (unsigned int)(768 + which * 384 + idx);
#ifdef __MSDOS__
  unsigned char __far *tbl = (unsigned char __far *)MK_FP(p->farSeg, off);
  *tbl = val;
#else
  p->pHostPool[off] = val;
#endif
}

static int dosHasSafeNearHeadroom(unsigned int needBytes){
#ifdef __MSDOS__
  unsigned int sp_val;
  unsigned int brk_val = (unsigned int)sbrk(0);
  __asm__ volatile ("mov %%sp, %0" : "=r"(sp_val));
  if( sp_val <= brk_val ) return 0;
  return (sp_val - brk_val) > (needBytes + DOS_NEAR_MIN_HEADROOM);
#else
  (void)needBytes;
  return 1;
#endif
}

static void dosCopyFromFar(DosPCache *p, int farIdx, void *pNearDst){
  unsigned long byteOfst = 2048UL + (unsigned long)farIdx * (unsigned long)p->szPage;
#ifdef __MSDOS__
  unsigned int srcSeg = p->farSeg + (unsigned int)(byteOfst >> 4);
  unsigned int srcOff = (unsigned int)(byteOfst & 0x0F);
  const unsigned char __far *src = (const unsigned char __far *)MK_FP(srcSeg, srcOff);
  unsigned char *dst = (unsigned char *)pNearDst;
  int i;
  for(i=0; i<p->szPage; i++) dst[i] = src[i];
#else
  memcpy(pNearDst, p->pHostPool + byteOfst, (size_t)p->szPage);
#endif
}

static void dosCopyToFar(DosPCache *p, int farIdx, const void *pNearSrc){
  unsigned long byteOfst = 2048UL + (unsigned long)farIdx * (unsigned long)p->szPage;
#ifdef __MSDOS__
  unsigned int dstSeg = p->farSeg + (unsigned int)(byteOfst >> 4);
  unsigned int dstOff = (unsigned int)(byteOfst & 0x0F);
  unsigned char __far *dst = (unsigned char __far *)MK_FP(dstSeg, dstOff);
  const unsigned char *src = (const unsigned char *)pNearSrc;
  int i;
  for(i=0; i<p->szPage; i++) dst[i] = src[i];
#else
  memcpy(p->pHostPool + byteOfst, pNearSrc, (size_t)p->szPage);
#endif
}

static void dosFlushSlot(DosNearSlot *s){
  if( s->pOwner && s->pgno != 0 && s->farIdx >= 0 ){
    dosCopyToFar(s->pOwner, s->farIdx, s->page.pBuf);
    if( s->dirty ) dosSetFarFlag(s->pOwner, 1, s->farIdx, 1);
    s->dirty = 0;
  }
}

static int dosEnsureSharedNear(int stride){
  int i;
  unsigned int needBytes = (unsigned int)(DOS_NEAR_SLOTS * stride);
  if( g_pSharedNearBuf && g_nSharedStride >= stride ) return 1;
  for(i=0; i<DOS_NEAR_SLOTS; i++){
    if( g_aSharedNear[i].pinned ) return 0;
  }
  for(i=0; i<DOS_NEAR_SLOTS; i++){
    dosFlushSlot(&g_aSharedNear[i]);
    g_aSharedNear[i].pOwner = 0;
    g_aSharedNear[i].pgno = 0;
    g_aSharedNear[i].farIdx = -1;
  }
  if( !dosHasSafeNearHeadroom(needBytes) ) return 0;
  if( g_pSharedNearBuf ) sqlite3_free(g_pSharedNearBuf);
  g_pSharedNearBuf = (unsigned char*)sqlite3_malloc((int)needBytes);
  if( !g_pSharedNearBuf ){
    g_nSharedStride = 0;
    return 0;
  }
  g_nSharedStride = stride;
  for(i=0; i<DOS_NEAR_SLOTS; i++){
    g_aSharedNear[i].page.pBuf = g_pSharedNearBuf + i * stride;
    g_aSharedNear[i].page.pExtra = 0;
  }
  return 1;
}

static int dosPcacheInit(void *pArg){
  (void)pArg;
  return SQLITE_OK;
}

static void dosPcacheShutdown(void *pArg){
  (void)pArg;
}

static sqlite3_pcache *dosPcacheCreate(int szPage, int szExtra, int bPurgeable){
  DosPCache *p;
  int i, targetPages;

  if( szPage <= 0 || szExtra < 0 ) return 0;
  if( !dosHasSafeNearHeadroom(sizeof(DosPCache)) ) return 0;

  p = (DosPCache*)sqlite3_malloc(sizeof(DosPCache));
  if( !p ) return 0;
  memset(p, 0, sizeof(*p));
  p->szPage = szPage;
  p->szExtra = szExtra;
  p->bPurgeable = bPurgeable;

  targetPages = bPurgeable ? DOS_FAR_MAX_PAGES : DOS_FAR_MEM_PAGES;
#ifdef __MSDOS__
  {
    unsigned int maxAvail = 0;
    unsigned int usableParas = 0;
    _dos_allocmem(0xFFFF, &maxAvail);
    if( maxAvail > DOS_FAR_RESERVE_PARAS ){
      usableParas = maxAvail - DOS_FAR_RESERVE_PARAS;
    }else if( maxAvail > 1024U ){
      usableParas = maxAvail / 2U;
    }
    while( targetPages >= DOS_FAR_MIN_PAGES ){
      unsigned long reqBytes = 2048UL + (unsigned long)targetPages * (unsigned long)szPage;
      unsigned int reqParas = (unsigned int)((reqBytes + 15UL) >> 4);
      if( reqParas <= usableParas && _dos_allocmem(reqParas, &p->farSeg) == 0 ){
        break;
      }
      targetPages >>= 1;
    }
    if( targetPages < DOS_FAR_MIN_PAGES ){
      sqlite3_free(p);
      return 0;
    }
  }
#else
  p->pHostPool = (unsigned char*)malloc(2048U + (size_t)targetPages * (size_t)szPage);
  if( !p->pHostPool ){
    sqlite3_free(p);
    return 0;
  }
#endif
  p->nFarMax = targetPages;
  for(i=0; i<targetPages; i++){
    dosSetFarPgno(p, i, 0);
    dosSetFarFlag(p, 0, i, 0);
    dosSetFarFlag(p, 1, i, 0);
  }
  return (sqlite3_pcache*)p;
}

static void dosPcacheCachesize(sqlite3_pcache *pCache, int nCachesize){
  (void)pCache; (void)nCachesize;
}

static int dosPcachePagecount(sqlite3_pcache *pCache){
  DosPCache *p = (DosPCache*)pCache;
  int i, n = 0;
  for(i=0; i<p->nFarMax; i++){
    if( dosGetFarFlag(p, 0, i) ) n++;
  }
  return n;
}

static int dosFindOrAllocFar(DosPCache *p, unsigned int pgno, int createFlag, int *pIsNew){
  int i, freeIdx = -1, pass;
  *pIsNew = 0;
  for(i=0; i<p->nFarMax; i++){
    if( dosGetFarFlag(p, 0, i) ){
      if( dosGetFarPgno(p, i) == pgno ) return i;
    }else if( freeIdx < 0 ){
      freeIdx = i;
    }
  }
  if( !createFlag ) return -1;
  for(pass=0; pass<2 && freeIdx < 0; pass++){
    int k;
    for(k=0; k<p->nFarMax; k++){
      int idx = (p->evictCursor + k) % p->nFarMax;
      int j, busy = 0;
      if( dosGetFarPgno(p, idx) == 1 ) continue;
      if( pass == 0 && dosGetFarFlag(p, 1, idx) ) continue;
      for(j=0; j<DOS_NEAR_SLOTS; j++){
        if( g_aSharedNear[j].pOwner == p && g_aSharedNear[j].farIdx == idx && g_aSharedNear[j].pinned ){
          busy = 1;
          break;
        }
      }
      if( !busy ){
        for(j=0; j<DOS_NEAR_SLOTS; j++){
          if( g_aSharedNear[j].pOwner == p && g_aSharedNear[j].farIdx == idx ){
            g_aSharedNear[j].pOwner = 0;
            g_aSharedNear[j].pgno = 0;
            g_aSharedNear[j].dirty = 0;
            g_aSharedNear[j].farIdx = -1;
          }
        }
        dosSetFarFlag(p, 1, idx, 0);
        freeIdx = idx;
        p->evictCursor = (idx + 1) % p->nFarMax;
        break;
      }
    }
  }
  if( freeIdx >= 0 ){
    dosSetFarFlag(p, 0, freeIdx, 1);
    dosSetFarPgno(p, freeIdx, pgno);
    *pIsNew = 1;
  }
  return freeIdx;
}

static sqlite3_pcache_page *dosPcacheFetch(sqlite3_pcache *pCache, unsigned int pgno, int createFlag){
  DosPCache *p = (DosPCache*)pCache;
  int i, slot = -1, farIdx, isNew = 0;

  if( !dosEnsureSharedNear(p->szPage + p->szExtra) ) return 0;

  for(i=0; i<DOS_NEAR_SLOTS; i++){
    if( g_aSharedNear[i].pOwner == p && g_aSharedNear[i].pgno == pgno ){
      g_aSharedNear[i].pinned = 1;
      return &g_aSharedNear[i].page;
    }
  }

  farIdx = dosFindOrAllocFar(p, pgno, createFlag, &isNew);
  if( farIdx < 0 ) return 0;

  for(i=0; i<DOS_NEAR_SLOTS; i++){
    if( g_aSharedNear[i].pinned == 0 ){
      slot = i;
      break;
    }
  }
  if( slot < 0 ) return 0;

  dosFlushSlot(&g_aSharedNear[slot]);

  g_aSharedNear[slot].pOwner = p;
  g_aSharedNear[slot].pgno = pgno;
  g_aSharedNear[slot].pinned = 1;
  g_aSharedNear[slot].dirty = (unsigned char)isNew;
  g_aSharedNear[slot].farIdx = farIdx;
  g_aSharedNear[slot].page.pExtra = (unsigned char*)g_aSharedNear[slot].page.pBuf + p->szPage;
  memset(g_aSharedNear[slot].page.pExtra, 0, (size_t)p->szExtra);
  if( isNew ){
    memset(g_aSharedNear[slot].page.pBuf, 0, (size_t)p->szPage);
  }else{
    dosCopyFromFar(p, farIdx, g_aSharedNear[slot].page.pBuf);
  }
  return &g_aSharedNear[slot].page;
}

static void dosPcacheUnpin(sqlite3_pcache *pCache, sqlite3_pcache_page *pPg, int discard){
  DosPCache *p = (DosPCache*)pCache;
  DosNearSlot *s = (DosNearSlot*)pPg;
  if( s->pinned > 0 ){
    s->pinned = 0;
  }
  if( discard ){
    if( s->farIdx >= 0 ){
      dosSetFarFlag(p, 0, s->farIdx, 0);
      dosSetFarPgno(p, s->farIdx, 0);
      dosSetFarFlag(p, 1, s->farIdx, 0);
    }
    s->pOwner = 0;
    s->pgno = 0;
    s->dirty = 0;
    s->farIdx = -1;
  }else if( s->farIdx >= 0 ){
    dosCopyToFar(p, s->farIdx, s->page.pBuf);
    if( s->dirty ) dosSetFarFlag(p, 1, s->farIdx, 1);
    s->dirty = 0;
  }
}

static void dosPcacheRekey(sqlite3_pcache *pCache, sqlite3_pcache_page *pPg, unsigned int oldKey, unsigned int newKey){
  DosPCache *p = (DosPCache*)pCache;
  DosNearSlot *s = (DosNearSlot*)pPg;
  int i;
  (void)oldKey;
  s->pgno = newKey;
  s->dirty = 1;
  if( s->farIdx >= 0 ){
    for(i=0; i<p->nFarMax; i++){
      if( i != s->farIdx && dosGetFarFlag(p, 0, i) && dosGetFarPgno(p, i) == newKey ){
        dosSetFarFlag(p, 0, i, 0);
      }
    }
    dosSetFarPgno(p, s->farIdx, newKey);
  }
}

static void dosPcacheTruncate(sqlite3_pcache *pCache, unsigned int iLimit){
  DosPCache *p = (DosPCache*)pCache;
  int i;
  for(i=0; i<DOS_NEAR_SLOTS; i++){
    if( g_aSharedNear[i].pOwner == p && g_aSharedNear[i].pgno >= iLimit ){
      g_aSharedNear[i].pOwner = 0;
      g_aSharedNear[i].pgno = 0;
      g_aSharedNear[i].pinned = 0;
      g_aSharedNear[i].dirty = 0;
      g_aSharedNear[i].farIdx = -1;
    }
  }
  for(i=0; i<p->nFarMax; i++){
    if( dosGetFarFlag(p, 0, i) && dosGetFarPgno(p, i) >= iLimit ){
      dosSetFarFlag(p, 0, i, 0);
      dosSetFarPgno(p, i, 0);
      dosSetFarFlag(p, 1, i, 0);
    }
  }
}

static void dosPcacheShrink(sqlite3_pcache *pCache){
  (void)pCache;
}

static void dosPcacheDestroy(sqlite3_pcache *pCache){
  DosPCache *p = (DosPCache*)pCache;
  int i;
  if( !p ) return;
  for(i=0; i<DOS_NEAR_SLOTS; i++){
    if( g_aSharedNear[i].pOwner == p ){
      g_aSharedNear[i].pOwner = 0;
      g_aSharedNear[i].pgno = 0;
      g_aSharedNear[i].pinned = 0;
      g_aSharedNear[i].dirty = 0;
      g_aSharedNear[i].farIdx = -1;
    }
  }
#ifdef __MSDOS__
  if( p->farSeg ) _dos_freemem(p->farSeg);
#else
  if( p->pHostPool ) free(p->pHostPool);
#endif
  sqlite3_free(p);
}

void sqlite3RegisterDosPCache(void){
  static const sqlite3_pcache_methods2 dosMethods = {
    1,
    0,
    dosPcacheInit,
    dosPcacheShutdown,
    dosPcacheCreate,
    dosPcacheCachesize,
    dosPcachePagecount,
    dosPcacheFetch,
    dosPcacheUnpin,
    dosPcacheRekey,
    dosPcacheTruncate,
    dosPcacheDestroy,
    dosPcacheShrink
  };
  sqlite3_config(SQLITE_CONFIG_PCACHE2, &dosMethods);
}
