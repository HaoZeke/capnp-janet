#!/usr/bin/env python3
"""capnp-eval against outputs recorded from `capnp` 1.6.1.

Usage:
  cli_161.py BUILD_DIR             compare with test/fixtures/cli-161/expected.json
  cli_161.py --record CAPNP_1_6_1  rewrite expected.json from that binary

Each case runs one subcommand on one stdin. "exact" cases compare stdout,
stderr and whether the exit status is 0. "status" cases end in an uncaught
kj exception in `capnp`, whose text carries C++ source lines and a stack;
they compare stdout and the exit status, and capnp-eval's stderr must
contain the listed token. "uncaught" cases record the "<location>: failed:
<description>" line of that exception, which capnp-eval must print after
"capnp-eval: ", with the error blocks of earlier messages before it. The exit status is the number of failing cases.
"""
import difflib
import json
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIX = os.path.join(ROOT, "test", "fixtures", "cli-161")
SCHEMA = os.path.join(FIX, "root.capnp")
ANN = os.path.join(FIX, "ann.capnp")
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

ENCODE = ["encode", SCHEMA, "Root"]
FROM_JSON = ["convert", "json:binary", SCHEMA, "Root"]

# Errors that `capnp` recovers from: it writes the message, then reports
# the first error under it and fails the run.
for _name, _text in [
    ("unknown-field", b"(x = 1)"),
    ("u8-256", b"(u8 = 256)"),
    ("u8-negative", b"(u8 = -1)"),
    ("u8-hex", b"(u8 = 0x100)"),
    ("second-line", b"(\n  u8 = 300,\n  i16 = 1)"),
    ("u8-string", b'(u8 = "a")'),
    ("bool-int", b"(b = 1)"),
    ("text-int", b"(text = 5)"),
    ("list-int", b"(ints = 5)"),
    ("enum-int", b"(color = 5)"),
    ("struct-int", b"(child = 5)"),
    ("data-list", b"(data = [1])"),
    ("void-int", b"(none = 1)"),
    ("nested-list", b"(nested = [5])"),
    ("texts-int", b"(texts = [5])"),
    ("empty-item", b"(ints = [1, , 2])"),
    ("two-tokens", b"(ints = [1 2])"),
    ("field-two-tokens", b"(u8 = 1 2)"),
    ("empty-value", b"(u8 = )"),
    ("bad-exponent", b"(f64 = 1e)"),
    ("not-a-struct", b"(5)"),
    ("missing-name", b"(1, 2)"),
    ("u8-float", b"(u8 = -1.5)"),
    ("too-negative", b"(i64 = -99999999999999999999)"),
    ("i16-too-small", b"(i16 = -40000)"),
    ("nested-unknown", b"(child = (x = 1))"),
    ("first-error-only", b"(x = 1, u8 = 256)"),
    ("second-message", b"(u8 = 1)\n(u8 = 256)\n(\n  x = 2)"),
    ("backtick-wrong-type", b"(u8 = `1\n)"),
    ("trailing-space", b"(u8 = 300 )"),
    ("concat", b'(u8 = "a" "b")'),
    ("after-comment", b"# c\n(u8 = 256)"),
    ("list-element", b"(bools = [true, 1])"),
]:
    CASES.append(("text-error-" + _name, "exact", ENCODE, _text, None))

for _name, _text in [
    ("u8-256", b'{"u8": 256}'),
    ("u8-negative", b'{"u8": -1}'),
    ("u8-fraction", b'{"u8": 1.5}'),
    ("u8-word", b'{"u8": "x"}'),
    ("i64-word", b'{"i64": "x"}'),
    ("f32-word", b'{"f32": "x"}'),
    ("u8-empty", b'{"u8": ""}'),
    ("f32-empty", b'{"f32": ""}'),
    ("i16-empty", b'{"i16": ""}'),
    ("u8-string-300", b'{"u8": "300"}'),
    ("u8-string-negative", b'{"u8": "-1"}'),
    ("i64-string-huge", b'{"i64": "99999999999999999999"}'),
    ("i64-string-2p63", b'{"i64": "9223372036854775808"}'),
    ("i16-string-40000", b'{"i16": "40000"}'),
    ("i16-string-tail", b'{"i16": "12abc"}'),
    ("u32-string-2p32", b'{"u32": "4294967296"}'),
    ("u8-string-tail", b'{"u8": "12abc"}'),
    ("i64-1e19", b'{"i64": 1e19}'),
    # A C++ cast of these doubles has no defined result. The expectation
    # is what 1.6.1 gives on x86-64, which capnp-eval gives on every CPU.
    ("i64-2p63", b'{"i64": 9223372036854775808}'),
    ("u64-2p64", b'{"num": 18446744073709551616}'),
    ("u64-2p63", b'{"num": 9223372036854775808}'),
    ("color-70000", b'{"color": 70000}'),
    ("color-negative", b'{"color": -1}'),
    ("color-2p31", b'{"color": 2147483648}'),
    ("color-minus-2p31", b'{"color": -2147483648.5}'),
    ("color-1e300", b'{"color": 1e300}'),
    ("i64-minus-1e19", b'{"i64": -1e19}'),
    ("u32-1e300", b'{"u32": 1e300}'),
    ("i16-40000", b'{"i16": 40000}'),
    ("i16-fraction", b'{"i16": -2.25}'),
    ("u32-small-fraction", b'{"u32": 0.000001}'),
    ("f64-bad-exponent", b'{"f64": 1e}'),
    ("texts-number", b'{"texts": 5}'),
    ("ints-word", b'{"ints": ["x"]}'),
    ("nested-child", b'{"child": {"u8": 999}}'),
    ("first-error-only", b'{"u8": 256, "i16": 1.5}'),
    ("second-message", b'{"u8": 1}\n{"u8": -1}\n{"i16": 0.5}'),
]:
    CASES.append(("json-error-" + _name, "exact", FROM_JSON, _text, None))

CASES += [
    ("binary-512-segments", "exact", ["convert", "--quiet", "binary:json", SCHEMA, "Root"],
     frame_segments(512), None),
    ("binary-empty-segment", "exact", ["convert", "binary:json", SCHEMA, "Root"],
     frame(), None),
    ("binary-truncated", "exact", ["convert", "--quiet", "binary:json", SCHEMA, "Root"],
     struct.pack("<II", 0, 2) + b"\0" * 8, None),
    ("binary-list-root", "exact", ["convert", "--quiet", "binary:json", SCHEMA, "Root"],
     frame(1), None),
    ("binary-root-out-of-bounds", "exact",
     ["convert", "--quiet", "binary:json", SCHEMA, "Root"], frame(1 << 32), None),
    ("packed-truncated", "status", ["convert", "--quiet", "packed:json", SCHEMA, "Root"],
     b"\x10\x01\x00", "premature EOF"),
    ("flat-list-root", "exact", ["convert", "--quiet", "flat:json", SCHEMA, "Root"],
     struct.pack("<Q", 1), None),
    ("eval-index", "exact", ["eval", SCHEMA, "nums[1]"], b"", None),
    ("eval-index-2p32", "status", ["eval", SCHEMA, "nums[4294967296]"], b"",
     "nums[4294967296]"),
    ("eval-index-2p32-plus-1", "status", ["eval", SCHEMA, "nums[4294967297]"], b"",
     "nums[4294967297]"),
    ("eval-index-2p64-plus-1", "exact", ["eval", SCHEMA, "nums[18446744073709551617]"], b"",
     None),
    ("eval-bare-nested-const", "status", ["eval", SCHEMA, "k"], b"", "'k' is not defined"),
    ("eval-interface-scope", "exact", ["eval", SCHEMA, "Iface.Sub.sc"], b"", None),
    ("eval-scoped-const", "exact", ["eval", SCHEMA, "Holder.k"], b"", None),
    ("encode-bare-nested-type", "status", ENCODE[:2] + ["Inner"], b"(a = 1)",
     "Not defined: Inner"),
    ("encode-scoped-type", "exact", ENCODE[:2] + ["Holder.Inner"], b"(a = 1)", None),
    ("eval-binary-not-struct", "status", ["eval", "-obinary", SCHEMA, "nums"], b"",
     "nums: not a struct; binary output is only available on structs"),
    ("eval-packed-not-struct", "status", ["eval", "-p", SCHEMA, "Holder.k"], b"",
     "Holder.k: not a struct; binary output is only available on structs"),
    ("eval-flat-not-struct", "status", ["eval", "--flat", SCHEMA, "nums[0]"], b"",
     "nums[0]: not a struct; binary output is only available on structs"),
    ("eval-json-not-struct", "status", ["eval", "-ojson", SCHEMA, "nums"], b"",
     "nums: not a struct; binary output is only available on structs"),
    ("eval-index-hex", "exact", ["eval", SCHEMA, "nums[0x1]"], b"", None),
    ("eval-index-hex-padded", "exact", ["eval", SCHEMA, "nums[0x00000002]"], b"", None),
    ("eval-index-hex-letter-wrap", "exact", ["eval", SCHEMA, "nums[0xA0000000000000002]"], b"",
     None),
    ("eval-index-hex-wrap", "exact", ["eval", SCHEMA, "nums[0x10000000000000002]"], b"", None),
    ("eval-index-octal", "exact", ["eval", SCHEMA, "nums[02]"], b"", None),
    ("eval-index-zero-zero", "exact", ["eval", SCHEMA, "nums[00]"], b"", None),
    ("eval-index-octal-8", "status", ["eval", SCHEMA, "nums[08]"], b"", "nums[08]"),
    ("eval-index-hex-x-upper", "status", ["eval", SCHEMA, "nums[0X2]"], b"", "nums[0X2]"),
    ("eval-index-hex-empty", "status", ["eval", SCHEMA, "nums[0x]"], b"", "nums[0x]"),
    ("eval-index-octal-past", "status", ["eval", SCHEMA, "nums[010]"], b"", "nums[010]"),
    ("eval-index-2p64-minus-1", "status", ["eval", SCHEMA, "nums[18446744073709551615]"], b"",
     "nums[18446744073709551615]"),
]

for _name, _text in [
    ("b64-array", b'{"b64": [1, 2]}'),
    ("b64-empty-array", b'{"b64": []}'),
    ("b64-object", b'{"b64": {"a": 1}}'),
    ("b64-number", b'{"b64": 5}'),
    ("b64-null", b'{"b64": null}'),
    ("b64-bool", b'{"b64": true}'),
    ("hex-array", b'{"hex": [1]}'),
    ("hex-number", b'{"hex": 7}'),
    ("b64-array-then-text", b'{"b64": [1], "plain": "t"}'),
]:
    CASES.append(("json-ann-" + _name, "exact", ["convert", "json:binary", ANN, "Ann"], _text, None))
    CASES.append(("json-ann-" + _name + "-json", "exact",
                  ["convert", "--short", "json:json", ANN, "Ann"], _text, None))

CASES += [
    ("abort-json-anypointer", "status", ["convert", "binary:json", ANN, "Opaque"],
     frame(2 << 48, (1 << 2) | (1 << 32), 0, 0),
     "capnp/compat/json.c++:363: failed: don't know how to JSON-encode AnyPointer"),
    ("abort-text-capability", "status", ["convert", "binary:text", ANN, "Opaque"],
     frame(2 << 48, 0, 3), "capnp/layout.c++:2226: failed: expected brokenCapFactory"),
    ("abort-json-capability", "status", ["convert", "binary:json", ANN, "Opaque"],
     frame(2 << 48, 0, 3), "capnp/layout.c++:2226: failed: expected brokenCapFactory"),
    ("abort-canonical-copy", "status", ["convert", "binary:canonical", SCHEMA, "Root"],
     frame(1 << 48, 1 | (2 << 32) | (100 << 35)),
     "capnp/layout.c++:2998: failed: expected builder.isCanonical()"),
    ("abort-canonical-input", "status", ["convert", "canonical:text", SCHEMA, "Root"],
     frame(1 << 48, 0)[8:] + b"\0" * 8,
     "capnp/compiler/capnp.c++:1059: failed: expected message.isCanonical()"),
]

for _name, _text in [
    ("bool-number", b'{"b": 1}'),
    ("bool-string", b'{"b": "true"}'),
    ("u8-bool", b'{"u8": true}'),
    ("u8-list", b'{"u8": [1]}'),
    ("i64-object", b'{"i64": {}}'),
    ("u64-null", b'{"num": null}'),
    ("f64-bool", b'{"f64": true}'),
    ("f32-list", b'{"f32": []}'),
    ("text-number", b'{"text": 5}'),
    ("text-list", b'{"text": []}'),
    ("texts-element", b'{"texts": ["a", 1]}'),
    ("bools-element", b'{"bools": [true, 1]}'),
    ("ints-element", b'{"ints": [1, "x", true]}'),
    ("nested-element", b'{"nested": [[true]]}'),
    ("data-number", b'{"data": 5}'),
    ("data-256", b'{"data": [256]}'),
    ("data-fraction", b'{"data": [255.5]}'),
    ("data-negative", b'{"data": [-1]}'),
    ("data-huge", b'{"data": [1e300]}'),
    ("data-3e9", b'{"data": [3e9]}'),
    ("datas-element", b'{"datas": [[1], 5]}'),  # codespell:ignore datas
    ("datas-byte", b'{"datas": [[300]]}'),  # codespell:ignore datas
    ("enum-unknown", b'{"color": "pink"}'),
    ("enum-bool", b'{"color": true}'),
    ("enum-list", b'{"color": []}'),
    ("struct-number", b'{"child": 5}'),
    ("struct-list", b'{"child": []}'),
    ("items-element", b'{"items": [{"id": 1}, 2]}'),
    ("soft-then-fatal", b'{"u8": 256, "text": 5}'),
    ("second-message-fatal", b'{"u8": 256}\n{"text": 5}'),
    ("ends-early", b'{"u8": 1'),
    ("ends-after-key", b'{"u8"'),
    ("ends-in-string", b'{"text": "abc'),
    ("leading-zero", b'{"u8": 01}'),
    ("plus-sign", b'{"u8": +1}'),
    ("trailing-comma", b'{"u8": 1,}'),
    ("single-quotes", b"{'u8': 1}"),
    ("bare-key", b'{u8: 1}'),
    ("missing-colon", b'{"u8" 1}'),
    ("input-remains", b'{"u8": 1} x'),
    ("extra-brace", b'{"u8": 1}}'),
    ("bad-escape", b'{"text": "a\\x"}'),
    ("bad-unicode", b'{"text": "\\u12g4"}'),
    ("short-unicode", b'{"text": "\\u12"}'),
    ("unicode-at-end", b'{"text": "\\u1'),
    ("lone-minus", b'{"u8": -}'),
    ("minus-dot", b'{"u8": -.5}'),
    ("dot", b'{"u8": .5}'),
    ("tru", b'{"u8": tru}'),  # codespell:ignore tru
    ("nul", b'{"u8": nul}'),
    ("short-true", b'{"u8": t'),
    ("nested-65", b'{"child": ' * 65 + b'{}' + b'}' * 65),
    ("array-65", b'{"nested": ' + b'[' * 64 + b']' * 64 + b'}'),
]:
    CASES.append(("json-fatal-" + _name, "uncaught", FROM_JSON, _text, None))

for _name, _text in [
    ("anypointer", b'{"any": {}}'),
    ("anypointer-null", b'{"any": null}'),
    ("capability", b'{"cap": null}'),
]:
    CASES.append(("json-fatal-" + _name, "uncaught",
                  ["convert", "json:binary", ANN, "Opaque"], _text, None))

for _name, _text in [
    ("tag-number", b'{"kind": 5}'),
    ("tag-null", b'{"kind": null, "x": 1}'),
]:
    CASES.append(("json-fatal-" + _name, "uncaught",
                  ["convert", "json:binary", ANN, "Tagged"], _text, None))


def run(argv, stdin):
    p = subprocess.run(argv, input=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.returncode, p.stdout, p.stderr.decode("utf-8", "replace")


def uncaught_line(stderr):
    head, sep, tail = stderr.partition("*** Uncaught exception ***\n")
    if not sep or not tail:
        raise SystemExit("no uncaught exception: %r" % stderr)
    return head + "capnp-eval: " + tail.splitlines()[0] + "\n"


def record(capnp):
    out = {}
    for name, mode, args, stdin, _ in CASES:
        rc, so, se = run([capnp] + args, stdin)
        if mode == "status":
            se = ""
        elif mode == "uncaught":
            se = uncaught_line(se)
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
        if mode in ("exact", "uncaught") and se != e["stderr"]:
            diff = list(difflib.unified_diff(
                e["stderr"].splitlines(), se.splitlines(), "1.6.1", "capnp-eval", lineterm=""))
            why.append("stderr differs:\n" + "\n".join(diff[:24]))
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
