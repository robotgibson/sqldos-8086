# Prerequisites & Installation Guide (`sqldos-8086`)

This guide covers setting up a Linux build host (Ubuntu / Debian) to cross-compile **SQLite 3.56.0** for 16-bit real-mode MS-DOS (`-march=i8086 -mcmodel=medium`), run the automated DOSBox test suite, and build the bootable 1.44 MB FreeDOS floppy image (`build-dos/SQLITE16.IMG`).

---

## 1. Install the 16-Bit IA-16 Cross-Compiler (`gcc-ia16-elf`)

On Ubuntu, install TK Chia's maintained `ia16-elf` toolchain PPA:

```bash
sudo add-apt-repository -y ppa:tkchia/build-ia16
sudo apt-get update
sudo apt-get install -y gcc-ia16-elf libi86-ia16-elf
```

Verify that `ia16-elf-gcc` and `ia16-elf-objdump` are on your `PATH`:

```bash
ia16-elf-gcc --version
ia16-elf-objdump --version
```

---

## 2. Install Host Build, Emulator, and Floppy Image Tools

Install the host C compiler, Tcl generator scripts, DOSBox/QEMU emulators, and FAT12 floppy packaging utilities:

```bash
sudo apt-get install -y   build-essential   tcl   python3   unzip   dosbox   qemu-system-x86   nasm   dosfstools   mtools   install-freedos
```

### What Each Package Provides

| Package | Role in Build / Test Pipeline |
| :--- | :--- |
| **`gcc-ia16-elf` / `libi86-ia16-elf`** | Cross-compiles SQLite (`-march=i8086 -mcmodel=medium`) and links DOS `INT 21h` / `_dos_allocmem` runtime support. |
| **`build-essential` / `tcl` / `python3`** | Builds host `lemon` & `mkkeywordhash`, generates `opcodes.h`/`opcodes.c`, and runs the 8086 instruction audit (`tool/check_8086.py`). |
| **`dosbox`** | Executes the headless automated test suite (`20` CLI tests + `28` C engine unit tests). |
| **`qemu-system-x86`** | Optional full-system x86 emulator (`make -f Makefile.floppy qemu`) for booting `SQLITE16.IMG`. |
| **`nasm` / `dosfstools` / `mtools` / `unzip`** | Assembles the FreeDOS FAT12 boot sector (`boot12.bin`) and packs `build-dos/SQLITE16.IMG`. |
| **`install-freedos`** | Provides `/usr/libexec/dosemu/dosemu-downloaddos` to fetch official FreeDOS 1.4 `KERNEL.SYS`, `COMMAND.COM`, and `FDXMS.SYS` (cached in `.floppy_cache/`). |

---

## 3. Build, Test, and Package

From the repository root (`sqldos-8086`):

```bash
# 1. Cross-compile SQLITE16.EXE and TEST16.EXE
make -f Makefile.dos all

# 2. Run the 8086 opcode audit + 20 CLI tests + 28 C unit tests
make -f Makefile.dos test

# 3. Package the bootable 1.44 MB FreeDOS + SQLite floppy image
make -f Makefile.floppy

# 4. Boot the floppy image in DOSBox or QEMU
make -f Makefile.floppy boot
make -f Makefile.floppy qemu
```

---

## 4. Troubleshooting

* **First-time `make -f Makefile.floppy` download:** On its first run, `Makefile.floppy` downloads FreeDOS 1.4 packages into `.floppy_cache/` (~2 MB). Subsequent `make -f Makefile.dos clean` and `make -f Makefile.floppy` runs reuse `.floppy_cache/` offline.
* **Headless CI / SSH servers without X11:** Prefix `make -f Makefile.dos test` with `SDL_VIDEODRIVER=dummy` if running DOSBox without a graphical display:
  ```bash
  SDL_VIDEODRIVER=dummy make -f Makefile.dos test
  ```
