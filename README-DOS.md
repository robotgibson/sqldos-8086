# sqldos-8086 — SQLite 3.56.0 for 16-Bit Real-Mode MS-DOS (Intel 8086/8088)

A 16-bit real-mode port of **SQLite 3.56.0** targeting original **Intel 8086/8088** processors (`-march=i8086 -mcmodel=medium`) under MS-DOS 3.31+ and FreeDOS 1.4.

---

> **Disclaimer:** This is an independent, unofficial port of SQLite to 16-bit real-mode MS-DOS. SQLite is a trademark of Hipp, Wyrick & Company, Inc. (Hwaci), and this project is not affiliated with or endorsed by Hwaci.

---

## Key Features & Verification

* **100% Pure Intel 8086/8088 Machine Code:** Verified by an automated instruction-level disassembler audit (`tool/check_8086.py`) across all 80 object files (`148,704` decoded instructions, `0` 186/286/386+ opcodes).
* **Full Relational SQL & ACID Transactions:** Supports `CREATE TABLE`, `CREATE INDEX`, `INSERT`, `UPDATE`, `DELETE`, multi-table `JOIN`s, unindexed `ORDER BY` (via disk-backed external merge sort), `BLOB`s (`X'...'`), `ROLLBACK`, and multi-page B-tree splits.
* **Interactive & Batch DOS CLI (`SQLITE16.EXE`):** Supports one-shot queries (`SQLITE16.EXE DEMO.DB "SELECT ..."`), stdin/stdout redirection (`SQLITE16.EXE DEMO.DB < DEMO.SQL`), and dot-commands (`.open`, `.databases`, `.tables`, `.indices`, `.schema`, `.dump`, `.headers`, `.mode list|csv|line`, `.separator`, `.nullvalue`, `.output`, `.read`, `.echo`, `.timer`, `.show`, `.mem`, `.quit`).
* **Cross-Architecture Database Compatibility:** Reads and writes standard SQLite 3 `.DB` files interchangeably with 64-bit Linux, macOS, and Windows builds.
* **48 Automated DOSBox Tests:**
  * **20/20** CLI & dot-command tests (`test/test_shell_dos.py`)
  * **28/28** C engine unit & stress tests (`test/dos_unit_test.c`, including 2,000-row bulk loads, unindexed `ORDER BY`, and 3-table `JOIN`s)

---

## Architecture Overview

Because `ia16-elf-gcc -mcmodel=medium` places code in multiple far `CS` segments (up to 1 MB conventional/UMB space) while keeping all data pointers 16-bit offsets inside a single **64 KB `DS` data segment**, this port separates bulk storage and page caches from near `DS` memory:

1. **Custom DOS VFS (`src/os_dos.c`):**
   * Implements `sqlite3_vfs` directly over MS-DOS `INT 21h` file I/O (`AH=3Ch/3Dh/3Eh/3Fh/40h/41h/42h/5Ch/68h`) with DOS 8.3 short filename support (`SQLITE_ENABLE_8_3_NAMES=2`).
2. **Far-Memory Page Cache (`src/pcache_dos.c`):**
   * Allocates up to **384 pages** (`192 KB` at 512 bytes/page) in DOS conventional memory via `_dos_allocmem()` (`INT 21h AH=48h`), auto-scaling down on low-RAM 256 KB systems while preserving 32 KB for `COMMAND.COM`.
   * Stores all 384-page lookup tables (`pgno`, `inUse`, `dirty` flags) inside the far segment (`~40 bytes` per `DosPCache` handle in `DS`).
   * Streams active pages into `DS` through a single global **8-slot shared near window** (`8 x 592 = 4,736 bytes` total in `DS`) with `pOwner` tracking across main and temp pagers.
3. **Near (`DS`) Footprint Tuning (`Makefile.dos`, `src/func.c`, `tool/shell_dos.c`):**
   * Uses `512`-byte pages (`SQLITE_DEFAULT_PAGE_SIZE=512`), `cache_size=6`, disk-backed temp store (`SQLITE_TEMP_STORE=0`), disabled lookaside buffers (`SQLITE_DEFAULT_LOOKASIDE=0,0`), unbuffered `stdio` (`setvbuf(..., _IONBF, 0)`), and trimmed unused built-in SQL functions (`SQLITE_16BIT_SMALL`), leaving **~9.5 KB of free `DS` heap** at runtime.

---

## Prerequisites

See **[INSTALL-DOS.md](INSTALL-DOS.md)** for full Ubuntu/Debian `apt` setup, PPA instructions (`ppa:tkchia/build-ia16`), and headless CI tips.

* **Cross-Compiler & Binary Tools:** `gcc-ia16-elf` (`ia16-elf-gcc`, `ia16-elf-objdump`, `ia16-elf-strip`), host `gcc`, `tclsh`, `python3`
* **Emulator & Floppy Packaging Tools:** `dosbox` (and/or `qemu-system-i386`), `nasm`, `mkfs.fat` (`dosfstools`), `mcopy`/`mdir` (`mtools`), `unzip`, `/usr/libexec/dosemu/dosemu-downloaddos`

---

## Build & Test Commands

```bash
# Build SQLITE16.EXE (CLI shell) and TEST16.EXE (C unit test binary)
make -f Makefile.dos all

# Run the 8086 opcode audit + 20 CLI tests + 28 C engine unit tests in DOSBox
make -f Makefile.dos test

# Build a bootable 1.44 MB FreeDOS 1.4 + SQLite 3.56.0 floppy image (build-dos/SQLITE16.IMG)
# (FreeDOS packages are cached in .floppy_cache/ across clean builds)
make -f Makefile.floppy

# Boot the floppy image in DOSBox or QEMU
make -f Makefile.floppy boot
make -f Makefile.floppy qemu

# Clean build artifacts
make -f Makefile.dos clean
```

---

## Practical Runtime & Database Limits

| Resource | Limit | Notes |
| :--- | :--- | :--- |
| **Floppy Disk Storage (`A:\`)** | **~825 KB free** | `SQLITE16.EXE` is `488,512` bytes on the 1.44 MB FAT12 image. |
| **Hard Drive Storage (`C:\`)** | **Up to 2 GB** | Limited by DOS FAT16 volume size and 32-bit `INT 21h/42h` `long` file offsets. |
| **Rows per Table** | **10,000+ rows** | Tested at 2,000+ rows; far page cache streams cold pages to disk automatically. |
| **Tables / Indexes per `.DB`** | **~8-12 tables** | Each open table/index keeps ~0.8-1.4 KB of schema metadata in `DS`; use `.open` to switch between sharded `.DB` files. |
| **Max SQL Statement Length** | **1,024 bytes** | Configured via `SQLITE_MAX_SQL_LENGTH=1024`. |
| **Max Column / BLOB Length** | **4,096 bytes** | Configured via `SQLITE_MAX_LENGTH=4096`. |
