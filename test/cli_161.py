#!/usr/bin/env python3
"""capnp-eval against outputs recorded from `capnp` 1.6.1.

Usage:
  cli_161.py BUILD_DIR             compare with test/fixtures/cli-161/expected.json
  cli_161.py --record CAPNP_1_6_1  rewrite expected.json from that binary

Each case runs one subcommand on one stdin. "exact" cases compare stdout,
stderr and whether the exit status is 0. "status" cases end in an uncaught
kj exception in `capnp`, whose text carries C++ source lines and a stack;
they compare stdout and the exit status, and capnp-eval's stderr must
contain the listed token. The exit status is the number of failing cases.
"""
import json
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIX = os.path.join(ROOT, "test", "fixtures", "cli-161")
SCHEMA = os.path.join(FIX, "root.capnp")
EXPECTED = os.path.join(FIX, "expected.json")


def frame(*words):
    return struct.pack("<II", 0, len(words)) + b"".join(struct.pack("<Q", w) for w in words)


def frame_segments(n):
    sizes = [2] + [1] * (n - 1)
    hdr = struct.pack("<I", n - 1) + b"".join(struct.pack("<I", s) for s in sizes)
    if len(hdr) % 8:
        hdr += b"\0" * 4
    return hdr + struct.pack("<QQ", 1 << 32, 7) + b"\0" * 8 * (n - 1)


# (name, mode, argv after the program name, stdin, token for "status" cases)
CASES = [
    ("text-backtick-lines", "exact", ["encode", SCHEMA, "Root"],
     b"(text = `line one\n  `line two\n)", None),
    ("text-backtick-concat", "exact", ["encode", SCHEMA, "Root"],
     b"(text = \"x\" `y\n, texts = [`a\n, \"b\" `c\n])", None),
    ("text-backtick-crlf", "exact", ["encode", SCHEMA, "Root"],
     b"(text = `a\r\n`b\r)", None),
    ("text-backtick-blank-line", "exact", ["encode", SCHEMA, "Root"],
     b"(text = `a\n\n`b # kept\n)", None),
    ("text-backtick-data", "exact", ["encode", SCHEMA, "Root"],
     b"(data = `abc\n)", None),
    ("text-backtick-empty", "exact", ["encode", SCHEMA, "Root"],
     b"(text = `\n)", None),
    ("text-backtick-unclosed", "status", ["encode", SCHEMA, "Root"],
     b"(text = `abc)", "("),
    ("json-data-string-elements", "exact", ["convert", "json:binary", SCHEMA, "Root"],
     b'{"data": ["a", 7, "bb"]}', None),
    ("json-data-other-elements", "exact", ["convert", "json:binary", SCHEMA, "Root"],
     b'{"data": [true, false, null, {}, [1], 255]}', None),
    ("json-data-list-elements", "exact", ["convert", "json:binary", SCHEMA, "Root"],
     b'{"datas": [["x", 1], [null]]}', None),  # codespell:ignore datas
    ("json-data-fraction", "status", ["convert", "json:binary", SCHEMA, "Root"],
     b'{"data": ["a", 1.5]}', "1.5"),
    ("json-data-negative", "status", ["convert", "json:binary", SCHEMA, "Root"],
     b'{"data": [-1]}', "-1"),
]


def run(argv, stdin):
    p = subprocess.run(argv, input=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.returncode, p.stdout, p.stderr.decode("utf-8", "replace")


def record(capnp):
    out = {}
    for name, mode, args, stdin, _ in CASES:
        rc, so, se = run([capnp] + args, stdin)
        if mode == "status":
            se = ""
        out[name] = {"ok": rc == 0, "stdout": so.hex(), "stderr": se}
    with open(EXPECTED, "w") as f:
        json.dump(out, f, indent=1, sort_keys=True)
        f.write("\n")


def compare(build):
    cli = os.path.join(build, "capnp-eval")
    with open(EXPECTED) as f:
        exp = json.load(f)
    fails = 0
    for name, mode, args, stdin, token in CASES:
        if name not in exp:
            print("FAIL %s: no recorded output" % name)
            fails += 1
            continue
        e = exp[name]
        rc, so, se = run([cli] + args, stdin)
        why = []
        if (rc == 0) != e["ok"]:
            why.append("exit status %d, 1.6.1 %s" % (rc, "0" if e["ok"] else "nonzero"))
        if so.hex() != e["stdout"]:
            why.append("stdout differs")
        if mode == "exact" and se != e["stderr"]:
            why.append("stderr differs:\n--- 1.6.1\n%s--- capnp-eval\n%s" % (e["stderr"], se))
        if mode == "status" and token not in se:
            why.append("stderr does not name %r: %r" % (token, se))
        if why:
            print("FAIL %s: %s" % (name, "; ".join(why)))
            fails += 1
    print("%d of %d cases match capnp 1.6.1" % (len(CASES) - fails, len(CASES)))
    return fails


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--record":
        record(sys.argv[2])
        sys.exit(0)
    sys.exit(min(compare(sys.argv[1]), 125))
