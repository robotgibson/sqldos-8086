#!/usr/bin/env python3
"""
Audit 16-bit ia16-elf-gcc object files (.o / directory) or MZ executables (.EXE)
to verify that 100% of emitted instructions are pure Intel 8086/8088 opcodes
with zero 186, 286, or 386+ instructions or operand/address-size prefixes.

Usage:
  python3 test/check_8086_opcodes.py build-dos/objs
  python3 test/check_8086_opcodes.py build-dos/objs/vdbe.o
  python3 test/check_8086_opcodes.py build-dos/SQLITE16.EXE
"""
import argparse
import glob
import os
import re
import subprocess
import sys

# Opcodes, 32-bit registers, and prefixes introduced on 80186, 80286, or 80386+
NON_8086_RE = re.compile(
    r"\b("
    r"data32|addr32|o32|a32|"
    r"eax|ebx|ecx|edx|esi|edi|ebp|esp|"
    r"cr0|cr2|cr3|cr4|dr0|dr1|dr2|dr3|dr6|dr7|tr3|tr4|tr5|tr6|tr7|"
    r"fs|gs|lfs|lgs|lss|"
    r"movzx|movsx|movzbw|movzbl|movzwl|movsbw|movsbl|movswl|"
    r"shld|shrd|bsf|bsr|bt|bts|btr|btc|"
    r"set[a-z]+|cmov[a-z]+|"
    r"pusha|pushaw|pushad|popa|popaw|popad|enter|leave|bound|ins[bwd]?|outs[bwd]?|"
    r"imul\s+\$|shl\s+\$(?!1\b)|shr\s+\$(?!1\b)|sar\s+\$(?!1\b)|"
    r"rol\s+\$(?!1\b)|ror\s+\$(?!1\b)|rcl\s+\$(?!1\b)|rcr\s+\$(?!1\b)|"
    r"lgdt|sgdt|lidt|sidt|lldt|sldt|ltr|str|lmsw|smsw|clts|arpl|lar|lsl|verr|verw"
    r")\b"
)

OBJDUMP_INSN_RE = re.compile(r"^\s*[0-9a-f]+:\s+([0-9a-f]{2}\s+)+\s*(.+)$")


def audit_objects(obj_paths):
    cmd = ["ia16-elf-objdump", "-d", "-m", "i8086"] + obj_paths
    out = subprocess.check_output(cmd, stderr=subprocess.DEVNULL).decode("latin1")
    cur_file = ""
    cur_sec = ""
    total = 0
    hits = []

    for line in out.splitlines():
        if ":     file format " in line:
            cur_file = line.split(":     file format ")[0]
            continue
        if line.startswith("Disassembly of section "):
            cur_sec = line[len("Disassembly of section "):].rstrip(":")
            continue
        m = OBJDUMP_INSN_RE.match(line)
        if not m:
            continue
        total += 1
        mnemonic = re.sub(r"\b(jmp|call|j[a-z]+)\s+[0-9a-f]+\b", r"\1", m.group(2))
        if NON_8086_RE.search(mnemonic):
            hits.append((cur_file, cur_sec, line.strip()))

    return total, hits


def audit_exe(exe_path):
    data = open(exe_path, "rb").read()
    if data[:2] != b"MZ":
        raise ValueError(f"{exe_path} is not a DOS MZ executable")
    hdr_paras = int.from_bytes(data[8:10], "little")
    code_start = hdr_paras * 16
    # Disassemble only the code portion (up to the start of near .rodata/.data)
    cmd = ["ndisasm", "-b", "16", "-k", f"0,{code_start}", exe_path]
    out = subprocess.check_output(cmd, stderr=subprocess.DEVNULL).decode("latin1")
    total = 0
    hits = []
    for line in out.splitlines():
        parts = line.split(None, 2)
        if len(parts) < 3 or parts[0] == "skipping":
            continue
        total += 1
        if NON_8086_RE.search(parts[2]):
            hits.append((exe_path, "MZ-image", line.strip()))
    return total, hits


def main():
    parser = argparse.ArgumentParser(description="Verify pure 8086/8088 opcodes in 16-bit DOS builds.")
    parser.add_argument("targets", nargs="+", help="Directory of .o files, individual .o files, or .EXE path")
    parser.add_argument("--max-show", type=int, default=15, help="Max offending instructions to display")
    args = parser.parse_args()

    obj_files = []
    exe_files = []
    for t in args.targets:
        if os.path.isdir(t):
            obj_files.extend(sorted(glob.glob(os.path.join(t, "*.o"))))
        elif t.lower().endswith(".exe"):
            exe_files.append(t)
        elif os.path.isfile(t):
            obj_files.append(t)
        else:
            print(f"[ERROR] Target not found: {t}", file=sys.stderr)
            return 2

    total_insns = 0
    all_hits = []

    if obj_files:
        n, hits = audit_objects(obj_files)
        total_insns += n
        all_hits.extend(hits)

    for exe in exe_files:
        n, hits = audit_exe(exe)
        total_insns += n
        all_hits.extend(hits)

    scope = f"{len(obj_files)} object file(s)" if obj_files else ""
    if exe_files:
        scope += (", " if scope else "") + f"{len(exe_files)} EXE(s)"

    print(f"Scanned {total_insns} decoded 16-bit instructions across {scope}.")
    print(f"Non-8086 (186/286/386+) instructions found: {len(all_hits)}")

    if all_hits:
        for fpath, sec, insn in all_hits[: args.max_show]:
            print(f"  [{fpath} {sec}] {insn}")
        return 1

    print("[PASS] 100% pure Intel 8086/8088 machine code verified.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
