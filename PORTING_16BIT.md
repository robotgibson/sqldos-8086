# Porting SQLite 3.56.0 to 16-Bit Real-Mode x86 (8086 / MS-DOS)

This document catalogs the architectural constraints, subtle 16-bit C portability pitfalls, and minimal code changes required to run **SQLite 3.56.0** on a 16-bit real-mode x86 target (`ia16-elf-gcc -mcmodel=medium`, 16-bit `int`, 16-bit `size_t` / near data pointers, 32-bit `long`) while maintaining 100% binary compatibility with the standard SQLite 3 database file format.

---

## 1. Target Memory Model Constraints

In 16-bit real-mode x86 (`-mcmodel=medium`):
* **Code (`CS`):** Far function pointers (32-bit `seg:off`); executable code can span multiple 64 KB segments (~499 KB total across ~30 segments).
* **Data (`DS`):** Near data pointers (16-bit offsets); **all** `.rodata` string literals and lookup tables, `.data`, `.bss`, the C call stack, and standard `malloc()` heap must share a **single 64 KB (`0xFFFF`-byte) segment**.
* **Conventional RAM:** Real-mode DOS limits total addressable memory below the video/ROM hole to **640 KB**, accessed in 16-byte paragraphs via DOS `INT 21h AH=48h` (`_dos_allocmem`).

---

## 2. Core C Portability Pitfalls & Upstream-Relevant Fixes

### Pitfall 1: `sqlite3PendingByte` Truncated to `0x0000` (16-Bit `int` Overflow)
* **Location:** `src/global.c`, `src/sqliteInt.h`
* **Symptom:** Every database read/write failed with `SQLITE_CORRUPT` (`database disk image is malformed`) at the B-tree page-1 header check.
* **Root Cause:** `PENDING_BYTE` (`0x40000000`, 1 GB) was stored in `int sqlite3PendingByte`. On 16-bit `int` platforms, `0x40000000` truncates to `0x0000`, causing the pager (`pager_playback` / `sqlite3PagerGet`) to treat **offset 0 of Page 1** (the SQLite file header!) as the lock-byte page and skip/zero it.
* **Fix:** Change `sqlite3PendingByte` from `int` to `u32`.

### Pitfall 2: `db->aLimit[]` Array Truncated to Negative / Zero Values
* **Location:** `src/sqliteLimit.h`, `src/global.c`, `src/main.c`
* **Symptom:** `sqlite3_open()` and `sqlite3_prepare_v2()` immediately failed with `SQLITE_TOOBIG` or `SQLITE_NOMEM`.
* **Root Cause:** `db->aLimit[]` is an array of `int` (16-bit signed, max `32767`), initialized from constants such as `SQLITE_MAX_LENGTH` (`1000000000` -> truncates to `-13824`) and `SQLITE_MAX_SQL_LENGTH` (`1000000000` -> `-13824`).
* **Fix:** Under `SQLITE_16BIT_SMALL`, clamp all `SQLITE_MAX_*` defaults in `src/sqliteLimit.h` to `<= 32767` (e.g., `SQLITE_MAX_LENGTH=8192`, `SQLITE_MAX_SQL_LENGTH=2048`, `SQLITE_MAX_COLUMN=64`, `SQLITE_MAX_VARIABLE_NUMBER=64`).

### Pitfall 3: `SZ_VDBECURSOR(N)` Memory Overwrite When `sizeof(u64) != 8`
* **Location:** `src/vdbeInt.h` (`SZ_VDBECURSOR` macro)
* **Symptom:** `OP_Column` overwrote `pCur->eState` inside the adjacent `BtCursor` with column offset `12` (`0x0C`), causing `sqlite3BtreeMovetoUnpacked()` to skip rows on subsequent opcodes.
* **Root Cause:** `VdbeCursor.aType` and `aOffset` require `2*N + 1` entries of `u32` (`(N+1)*8` bytes), but `SZ_VDBECURSOR(N)` computed `((N)+1)*sizeof(u64)`. When `u64` is mapped to 32-bit `unsigned long` (`sizeof(u64) == 4`) to avoid 64-bit soft-float/long-long code bloat in `CS`, `SZ_VDBECURSOR(N)` under-allocated by half, placing `pCx->uc.pCursor` (`BtCursor`) directly on top of `pCx->aOffset[]`.
* **Fix:** Express the size explicitly as `((N)+1)*2*sizeof(u32)`, which is exact regardless of `sizeof(u64)`.

### Pitfall 4: Little-Endian Fast Paths Assuming 64-Bit `u64` (`>> 56` and `memcpy(..., 8)`)
* **Location:** `src/vdbe.c` (`OP_MakeRecord`), `src/util.c` (`sqlite3Get8byte`, `sqlite3BSwap64`)
* **Symptom:** Integer columns (including `rootpage` in `sqlite_master`) serialized as `0` on disk, and `sqlite3Get8byte()` overflowed a 4-byte stack variable by 4 bytes.
* **Root Cause:** Under `#if SQLITE_BYTEORDER==1234`, `OP_MakeRecord` executes `v = sqlite3BSwap64(v); v >>= aShift[serial_type];` (shifting a 32-bit `u64` right by up to 56 bits -> `0`), and `sqlite3Get8byte()` executes `memcpy(&x, p, 8)` into a 4-byte `u64 x`.
* **Fix:** Guard those 64-bit byte-swap fast paths with `&& !defined(SQLITE_16BIT_SMALL)` so SQLite falls back to its existing, clean portable byte-by-byte serializer/deserializer (`#else` limb).

### Pitfall 5: `MAX_ROWID` Evaluating to `-1` in `OP_NewRowid`
* **Location:** `src/vdbe.c` (`case OP_NewRowid:`)
* **Symptom:** Sequential rowid assignment (`1, 2, 3...`) triggered random negative 64-bit rowid generation on the very second insert into `sqlite_master`, causing `CREATE INDEX` to sort before `CREATE TABLE` on database reopen.
* **Root Cause:** `#define MAX_ROWID (i64)((((u64)0x7fffffff)<<32) | (u64)0xffffffff)` evaluates to `0xffffffff` (`-1` signed) when `u64` is 32-bit, making `v >= MAX_ROWID` always true.
* **Fix:** Enable the existing `#ifdef SQLITE_32BIT_ROWID` branch (`MAX_ROWID = 0x7fffffff`) when `SQLITE_16BIT_SMALL` is defined.

### Pitfall 6: Preserving 64-Bit `db->flags` Masks
* **Location:** `src/sqlite.h.in`, `src/sqliteInt.h`
* **Symptom:** Internal database flags shifted by `HI(X)` (`<< 32`) collided with low-word flags.
* **Fix:** Keep `sqlite3_uint64` / `u64` as true 64-bit `unsigned long long` for `db->flags` masks, or ensure flag bitmasks remain 64-bit wide while clamping runtime limits and rowids to 32-bit/16-bit bounds.

---

## 3. Fitting Within the 64 KB `DS` Near-Data Segment

1. **Far-Memory Page Cache (`src/pcache_dos.c`):**
   * Implements `sqlite3_pcache_methods2` backed by a **128 KB conventional far-segment pool** (`_dos_allocmem` / `INT 21h AH=48h`, accessed via `__far` pointers) paired with an **8-slot near-heap working window** (8 KB total in `DS`, allocated as a single contiguous block to avoid heap fragmentation).
   * Dynamically queries the largest free DOS MCB block on startup so it adapts cleanly when running under FreeDOS with or without `DOS=HIGH,UMB`.
2. **Slimmed Parser & Keyword Tables (`Makefile.dos`):**
   * Regenerates `parse.c` (`lemon -s`) and `keywordhash.h` (`mkkeywordhash`) with `SQLITE_OMIT_*` flags enabled and `-DNDEBUG=1` + `-fno-jump-tables`. This cuts static `.rodata` in `DS` by ~18 KB (removing `yyTokenName`, `yyRuleName`, assertion strings, and jump tables).
3. **Minimalist CLI (`tool/shell_dos.c`):**
   * Replaces upstream `shell.c` (~30 KB static `.rodata`) with a < 1 KB static-`DS` REPL supporting `.tables`, `.schema`, `.read`, and batch SQL execution.
4. **MS-DOS VFS (`src/os_dos.c`):**
   * Implements `SQLITE_OS_OTHER=1` with `SQLITE_ENABLE_8_3_NAMES=2` for FAT12/FAT16 8.3 rollback journals.

---

## 4. Verification Summary

* **24/24 Real-Mode DOS Unit Tests (`test/dos_unit_test.c`):** Covers DDL, B-tree indexes, 16-bit signed rowid boundaries (`-32768`, `0`, `32767`), transactional `ROLLBACK`, `UPDATE`/`DELETE`, multi-table `JOIN`s, `NULL`/`BLOB` values, 120-row multi-page far-memory splits, and bidirectional `.DB` file interchange with 64-bit SQLite 3.56.0 (`PRAGMA integrity_check: ok`).
* **Bootable 1.44 MB FreeDOS 1.4 Floppy (`Makefile.floppy`):** Boots FreeDOS 1.4 (`KERNL86.SYS` + `FDXMS.SYS` in HMA) and executes `SQLITE16.EXE` against a live FAT12 floppy database via `AUTOEXEC.BAT`.
