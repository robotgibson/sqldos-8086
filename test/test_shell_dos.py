#!/usr/bin/env python3
"""
End-to-end headless DOSBox test suite for SQLITE16.EXE CLI arguments and dot-commands.
"""
import os
import subprocess
import sys

BUILD_DIR = "build-dos"

def run_dosbox(bat_lines):
    bat_path = os.path.join(BUILD_DIR, "CLITEST.BAT")
    with open(bat_path, "wb") as f:
        f.write(("\r\n".join(bat_lines) + "\r\n").encode("ascii"))

    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    subprocess.run(
        [
            "dosbox",
            "-c", "config -set cpu cycles=max",
            "-c", f"mount c {os.path.abspath(BUILD_DIR)}",
            "-c", "c:",
            "-c", "CALL CLITEST.BAT",
            "-c", "exit",
        ],
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=True,
        timeout=15,
    )

def read_dos_file(name):
    path = os.path.join(BUILD_DIR, name)
    if not os.path.exists(path):
        return ""
    return open(path, "rb").read().decode("latin1").replace("\r\n", "\n")

def main():
    # Clean any stale test artifacts
    for fn in [
        "CLI16.DB", "CLI16B.DB", "CLITEST.BAT", "SUB.SQL", "STDIN.SQL",
        "DUMP16.SQL", "OUT_ARG1.TXT", "OUT_ARG2.TXT", "OUT_ERR.TXT", "OUT_DOTS.TXT"
    ]:
        p = os.path.join(BUILD_DIR, fn)
        if os.path.exists(p):
            os.remove(p)

    # 1. Script for redirected stdin (< STDIN.SQL)
    stdin_sql = [
        "CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT, tag TEXT, raw BLOB);",
        "CREATE INDEX idx_items_name ON items(name);",
        "INSERT INTO items VALUES(1, 'Alpha, Inc.', 'O''Reilly', X'CAFE');",
        "INSERT INTO items VALUES(2, 'Beta', NULL, NULL);",
        "SELECT COUNT(*) FROM items;",
    ]
    with open(os.path.join(BUILD_DIR, "STDIN.SQL"), "wb") as f:
        f.write(("\r\n".join(stdin_sql) + "\r\n").encode("ascii"))

    # 2. Script for .read SUB.SQL
    sub_sql = [
        "CREATE TABLE extra(k INT PRIMARY KEY, v TEXT);",
        "INSERT INTO extra VALUES(10, 'from_read');",
    ]
    with open(os.path.join(BUILD_DIR, "SUB.SQL"), "wb") as f:
        f.write(("\r\n".join(sub_sql) + "\r\n").encode("ascii"))

    # 3. Script testing all dot-commands via stdin redirection
    dot_script = [
        ".help",
        ".databases",
        ".tables",
        ".indices",
        ".indices items",
        ".schema",
        ".headers off",
        "SELECT id, name FROM items ORDER BY id;",
        ".headers on",
        ".separator ::",
        ".nullvalue <NULL>",
        "SELECT id, tag FROM items ORDER BY id;",
        ".separator |",
        ".mode csv",
        "SELECT id, name, tag FROM items ORDER BY id;",
        ".mode line",
        "SELECT id, name FROM items WHERE id=1;",
        ".mode list",
        ".nullvalue ",
        ".echo on",
        "SELECT 40 + 2 AS answer;",
        ".echo off",
        ".timer on",
        "SELECT COUNT(*) FROM items;",
        ".timer off",
        ".read SUB.SQL",
        ".tables",
        ".show",
        ".output DUMP16.SQL",
        ".dump",
        ".output stdout",
        ".mem",
        ".open",
        ".mem",
        ".databases",
        ".tables",
        ".read DUMP16.SQL",
        ".tables",
        "SELECT id, name, tag, length(raw) FROM items ORDER BY id;",
        "SELECT k, v FROM extra;",
        ".open CLI16B.DB",
        ".databases",
        "CREATE TABLE b_only(x INT);",
        ".tables",
        ".open CLI16.DB",
        ".databases",
        ".exit",
    ]
    with open(os.path.join(BUILD_DIR, "DOTS.SQL"), "wb") as f:
        f.write(("\r\n".join(dot_script) + "\r\n").encode("ascii"))

    bat = [
        "@ECHO OFF",
        # Mode A: No arguments (:memory:) with redirected stdin
        "SQLITE16.EXE < SUB.SQL > OUT_ARG1.TXT",
        # Mode B: 1 argument (DB filename) + redirected stdin
        "SQLITE16.EXE CLI16.DB < STDIN.SQL > OUT_ARG2.TXT",
        # Mode C: 2 arguments (DB filename + inline SQL command)
        "SQLITE16.EXE CLI16.DB \"SELECT name FROM items WHERE id=2;\" >> OUT_ARG2.TXT",
        # Mode D: Invalid database path error check
        "SQLITE16.EXE Z:\\NO_SUCH_DIR\\BAD.DB \"SELECT 1;\" > OUT_ERR.TXT",
        # Mode E: Comprehensive dot-command script
        "SQLITE16.EXE CLI16.DB < DOTS.SQL > OUT_DOTS.TXT",
    ]
    run_dosbox(bat)

    out_arg1 = read_dos_file("OUT_ARG1.TXT")
    out_arg2 = read_dos_file("OUT_ARG2.TXT")
    out_err  = read_dos_file("OUT_ERR.TXT")
    out_dots = read_dos_file("OUT_DOTS.TXT")
    dump_sql = read_dos_file("DUMP16.SQL")

    checks = [
        ("No-arg :memory: execution succeeds without banner leak", "SQLite 3.56.0" not in out_arg1 and "sqlite>" not in out_arg1),
        ("1-arg DB + stdin redirection runs SQL cleanly", "COUNT(*)\n2\n" in out_arg2),
        ("2-arg one-shot SQL query outputs expected row", "name\nBeta\n" in out_arg2),
        ("Invalid DB path reports Cannot open error", "Cannot open Z:\\NO_SUCH_DIR\\BAD.DB" in out_err),
        (".help lists dot-commands", ".open [FILE]" in out_dots and ".dump [TBL]" in out_dots and ".timer on|off" in out_dots),
        (".databases reports main DB path", "main: CLI16.DB\n" in out_dots),
        (".indices lists index name", "idx_items_name\n" in out_dots),
        (".schema outputs DDL", "CREATE TABLE items" in out_dots and "CREATE INDEX idx_items_name" in out_dots),
        (".headers off suppresses header row", "\n1|Alpha, Inc.\n2|Beta\n" in out_dots),
        (".separator and .nullvalue format rows", "id::tag\n1::O'Reilly\n2::<NULL>\n" in out_dots),
        (".mode csv quotes commas and handles quotes", '1,"Alpha, Inc.",O\'Reilly\n' in out_dots),
        (".mode line outputs key = value pairs", "          id = 1\n        name = Alpha, Inc.\n" in out_dots),
        (".echo on echoes SQL before execution", "SELECT 40 + 2 AS answer;\nanswer\n42\n" in out_dots),
        (".timer on prints Run Time", "Run Time: ~" in out_dots),
        (".read executes external SQL file", "extra\nitems\n" in out_dots),
        (".show prints shell settings", "database: CLI16.DB" in out_dots and "separator: \"|\"" in out_dots),
        (".output + .dump exports full SQL with BLOB and escaping", "BEGIN TRANSACTION;" in dump_sql and "X'CAFE'" in dump_sql and "'O''Reilly'" in dump_sql),
        ("Bare .open switches to :memory:", "Connected to :memory:" in out_dots),
        (".read DUMP16.SQL restores BLOB and tables into :memory:", "1|Alpha, Inc.|O'Reilly|2" in out_dots and "10|from_read" in out_dots),
        (".open switches between disk DB files", "Connected to CLI16B.DB" in out_dots and "b_only\n" in out_dots),
    ]

    passed = 0
    failed = 0
    for label, ok in checks:
        if ok:
            print(f"[PASS] {label}")
            passed += 1
        else:
            print(f"[FAIL] {label}")
            failed += 1

    # Clean temporary test files
    for fn in [
        "CLI16.DB", "CLI16B.DB", "CLITEST.BAT", "SUB.SQL", "STDIN.SQL", "DOTS.SQL",
        "DUMP16.SQL", "OUT_ARG1.TXT", "OUT_ARG2.TXT", "OUT_ERR.TXT", "OUT_DOTS.TXT"
    ]:
        p = os.path.join(BUILD_DIR, fn)
        if os.path.exists(p):
            os.remove(p)

    print(f"=== CLI & DOT-COMMAND SUMMARY: {passed} passed, {failed} failed ===")
    return 0 if failed == 0 else 1

if __name__ == "__main__":
    sys.exit(main())
