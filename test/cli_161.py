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
"capnp-eval: ", with the error blocks of earlier messages before it.
"warning" cases record the "*** WARNING ***" block of the format check,
which capnp-eval's stderr must start with, or an empty block; they also
compare stdout and the exit status. "usage" cases record the usage error
of `capnp`, with the program name it was run as changed to "capnp-eval",
and compare like "exact" cases. "repeat" cases are packed streams on
which `capnp` writes the same message and error block without end; the
first REPEAT_CAP bytes of each stream are recorded. capnp-eval must end
with a nonzero status, its stdout must be a nonempty prefix of the recorded
one, and its stderr must be a prefix of the recorded one followed by a last
line that contains the listed token. The exit status is the number of
failing cases.
"""
import difflib
import json
import os
import selectors
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIX = os.path.join(ROOT, "test", "fixtures", "cli-161")
SCHEMA = os.path.join(FIX, "root.capnp")
ANN = os.path.join(FIX, "ann.capnp")
EXPECTED = os.path.join(FIX, "expected.json")
REPEAT_CAP = 4096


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
    ("text-backtick-unclosed", "uncaught", ["encode", SCHEMA, "Root"],
     b"(text = `abc)", None),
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
    ("packed-repeat-zero-run", "repeat", ["convert", "--quiet", "packed:text", SCHEMA, "Root"],
     b"\x00\x01", "the next message would repeat this one"),
    ("packed-repeat-zero-run-binary", "repeat",
     ["convert", "--quiet", "packed:binary", SCHEMA, "Root"],
     b"\x00\x01", "the next message would repeat this one"),
    ("packed-repeat-literal-run", "repeat",
     ["convert", "--quiet", "packed:json", SCHEMA, "Root"],
     b"\xff" + b"\x00\x00\x00\x00\x01\x00\x00\x00" + b"\x01" + bytes(range(1, 9)),
     "the next message would repeat this one"),
    ("packed-repeat-second-message", "repeat",
     ["convert", "--quiet", "packed:text", SCHEMA, "Root"],
     b"\x10\x01\x00\x00\x00\x00\x00\x01", "the next message would repeat this one"),
    ("flat-list-root", "exact", ["convert", "--quiet", "flat:json", SCHEMA, "Root"],
     struct.pack("<Q", 1), None),
    ("eval-index", "exact", ["eval", SCHEMA, "nums[1]"], b"", None),
    ("eval-index-2p32", "status", ["eval", SCHEMA, "nums[4294967296]"], b"",
     "nums[4294967296]: 'nums[4294967296]' is out-of-bounds."),
    ("eval-index-2p32-plus-1", "status", ["eval", SCHEMA, "nums[4294967297]"], b"",
     "nums[4294967297]: 'nums[4294967297]' is out-of-bounds."),
    ("eval-index-2p64-plus-1", "exact", ["eval", SCHEMA, "nums[18446744073709551617]"], b"",
     None),
    ("eval-bare-nested-const", "status", ["eval", SCHEMA, "k"], b"", "k: 'k' is not defined."),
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
    ("eval-index-octal-8", "status", ["eval", SCHEMA, "nums[08]"], b"",
     "nums[08]: invalid syntax"),
    ("eval-index-hex-x-upper", "status", ["eval", SCHEMA, "nums[0X2]"], b"",
     "nums[0X2]: invalid syntax"),
    ("eval-index-hex-empty", "status", ["eval", SCHEMA, "nums[0x]"], b"",
     "nums[0x]: invalid syntax"),
    ("eval-index-octal-past", "status", ["eval", SCHEMA, "nums[010]"], b"",
     "nums[010]: 'nums[8]' is out-of-bounds."),
    ("eval-index-2p64-minus-1", "status", ["eval", SCHEMA, "nums[18446744073709551615]"], b"",
     "nums[18446744073709551615]: 'nums[18446744073709551615]' is out-of-bounds."),
    ("eval-err-struct-type", "status", ["eval", SCHEMA, "Holder"], b"",
     "Holder: 'Holder' cannot be evaluated."),
    ("eval-err-nested-struct-type", "status", ["eval", SCHEMA, "Holder.Inner"], b"",
     "Holder.Inner: 'Inner' cannot be evaluated."),
    ("eval-err-enum-type", "status", ["eval", SCHEMA, "Color"], b"",
     "Color: 'Color' cannot be evaluated."),
    ("eval-err-interface-type", "status", ["eval", SCHEMA, "Iface.Sub"], b"",
     "Iface.Sub: 'Sub' cannot be evaluated."),
    ("eval-err-enumerant", "status", ["eval", SCHEMA, "Color.red"], b"",
     "Color.red: 'red' is not defined."),
    ("eval-err-interface-missing", "status", ["eval", SCHEMA, "Iface.zz"], b"",
     "Iface.zz: 'zz' is not defined."),
    ("eval-err-struct-not-list", "status", ["eval", SCHEMA, "Holder[0]"], b"",
     "Holder[0]: 'Holder' is not a list."),
    ("eval-err-const-not-list", "status", ["eval", SCHEMA, "Iface.Sub.sc[0]"], b"",
     "Iface.Sub.sc[0]: 'sc' is not a list."),
    ("eval-err-no-member", "status", ["eval", SCHEMA, "Holder.zz"], b"",
     "Holder.zz: 'Holder' has no member 'zz'."),
    ("eval-err-const-no-member", "status", ["eval", SCHEMA, "deep.child.zz"], b"",
     "deep.child.zz: 'child' has no member 'zz'."),
    ("eval-err-item-no-member", "status", ["eval", SCHEMA, "deep.items[0].zz"], b"",
     "deep.items[0].zz: 'items' has no member 'zz'."),
    ("eval-err-const-not-struct", "status", ["eval", SCHEMA, "Holder.k.x"], b"",
     "Holder.k.x: 'k' is not a struct."),
    ("eval-err-list-not-struct", "status", ["eval", SCHEMA, "nums.x"], b"",
     "nums.x: 'nums' is not a struct."),
    ("eval-err-text-not-struct", "status", ["eval", SCHEMA, "deep.text.x"], b"",
     "deep.text.x: 'text' is not a struct."),
    ("eval-err-text-not-list", "status", ["eval", SCHEMA, "deep.text[0]"], b"",
     "deep.text[0]: 'text' is not a list."),
    ("eval-err-data-not-list", "status", ["eval", SCHEMA, "deep.data[0]"], b"",
     "deep.data[0]: 'data' is not a list."),
    ("eval-err-elem-not-list", "status", ["eval", SCHEMA, "nums[1][0]"], b"",
     "nums[1][0]: 'nums[1]' is not a list."),
    ("eval-err-struct-elem-not-list", "status", ["eval", SCHEMA, "deep.items[0][0]"], b"",
     "deep.items[0][0]: 'items[0]' is not a list."),
    ("eval-err-nested-elem-not-list", "status", ["eval", SCHEMA, "deep.nested[0][1][2]"], b"",
     "deep.nested[0][1][2]: 'nested[0][1]' is not a list."),
    ("eval-err-nested-out-of-bounds", "status", ["eval", SCHEMA, "deep.nested[1][1]"], b"",
     "deep.nested[1][1]: 'nested[1][1]' is out-of-bounds."),
    ("eval-err-null-list-out-of-bounds", "status", ["eval", SCHEMA, "deep.child.ints[0]"], b"",
     "deep.child.ints[0]: 'ints[0]' is out-of-bounds."),
    ("eval-err-field-out-of-bounds", "status", ["eval", SCHEMA, "deep.ints[2]"], b"",
     "deep.ints[2]: 'ints[2]' is out-of-bounds."),
    ("eval-err-const-struct-not-list", "status", ["eval", SCHEMA, "deep[0][1]"], b"",
     "deep[0][1]: 'deep' is not a list."),
    ("eval-err-syntax-negative", "status", ["eval", SCHEMA, "nums[-1]"], b"",
     "nums[-1]: invalid syntax"),
    ("eval-err-syntax-trailing-dot", "status", ["eval", SCHEMA, "nums."], b"",
     "nums.: invalid syntax"),
    ("eval-err-syntax-leading-dot", "status", ["eval", SCHEMA, ".nums"], b"",
     ".nums: invalid syntax"),
    ("eval-err-syntax-empty-part", "status", ["eval", SCHEMA, "nums..x"], b"",
     "nums..x: invalid syntax"),
    ("eval-err-syntax-digit", "status", ["eval", SCHEMA, "1nums"], b"",
     "1nums: invalid syntax"),
    ("eval-err-syntax-after-subscript", "status", ["eval", SCHEMA, "nums[1]x"], b"",
     "nums[1]x: invalid syntax"),
    ("eval-err-syntax-space", "status", ["eval", SCHEMA, "nums[ 1]"], b"",
     "nums[ 1]: invalid syntax"),
    ("eval-err-octal-wrap", "status", ["eval", SCHEMA, "nums[0777777777777777777777]"], b"",
     "nums[0777777777777777777777]: 'nums[9223372036854775807]' is out-of-bounds."),
    ("eval-deep-path", "exact", ["eval", SCHEMA, "deep.nested[1][0]"], b"", None),
    ("eval-deep-item-label", "exact", ["eval", SCHEMA, "deep.items[0].label"], b"", None),
    ("eval-deep-child", "exact", ["eval", SCHEMA, "deep.child.u8"], b"", None),
    ("eval-union-inactive", "uncaught", ["eval", SCHEMA, "deep.name"], b"", None),
    ("json-array-void-no-landing-pad", "uncaught", ["convert", "binary:json", SCHEMA, "Root"],
     frame(*([0x000b000500000000] + [0] * 13 + [(178956970 << 35) | 1] + [0] * 2)),
     None),
    ("json-array-void-too-big", "uncaught", ["convert", "binary:json", SCHEMA, "Root"],
     frame(*([0x000b000500000000] + [0] * 13 + [(178956971 << 35) | 1] + [0] * 2)),
     None),
    ("json-array-zero-size-structs", "uncaught", ["convert", "binary:json", SCHEMA, "Root"],
     frame(*([0x000b000500000000] + [0] * 10 + [(7 << 32) | (5 << 2) | 1] + [0] * 5
             + [((1 << 29) - 1) << 2])), None),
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

# The compiler lexer fails past 64 levels of tokens, an operator or name
# inside 64 parentheses included, and then returns no tokens. 63 levels
# lex, and the empty value is a recoverable parse error.
for _n, _mode in [(63, "exact"), (64, "uncaught"), (65, "uncaught")]:
    CASES.append(("text-lex-empty-leaf-%d" % _n, _mode, ENCODE,
                  b"(child = " * _n + b")" * _n, None))
def _pack(data):
    out = b""
    for i in range(0, len(data), 8):
        w = data[i:i + 8]
        tag = sum(1 << k for k in range(8) if w[k])
        out += bytes([tag]) + bytes(b for b in w if b)
        if tag in (0, 0xff):
            out += b"\0"
    return out


# The format check on the first read buffer. A root struct of 1000 data
# words is the wrong type for Root, and also lexes as a 1-segment binary
# frame. A segment count of 257 is implausible for binary.
_WIDE = struct.pack("<QQ", 1000 << 32, 0)
_WIDE_FAR = struct.pack("<QQ", 0x100 | (1000 << 32), 0)
for _name, _fmt, _data, _quiet in [
    ("flat-wrong-type-binary", "flat", _WIDE, False),
    ("flat-wrong-type", "flat", _WIDE_FAR, False),
    ("flat-packed-wrong-type-packed", "flat-packed", _pack(_WIDE), False),
    ("flat-implausible", "flat", struct.pack("<QQ", 0x0001000120000000, 0),
     False),
    ("binary-implausible-flat", "binary",
     struct.pack("<QQ", 5 << 32, 0x001c000a67000000) + b"\0" * 40, False),
    ("quiet", "flat", _WIDE, True),
]:
    CASES.append(("format-warning-" + _name, "warning",
                  ["convert"] + (["--quiet"] if _quiet else []) +
                  [_fmt + ":text", SCHEMA, "Root"], _data, None))
# 2^21 runs of 256 zero words unpack to 1 segment of 2^29 words, 1 more
# than a segment may hold. Recording touches 4 GiB in capnp.
CASES.append(("flat-packed-segment-too-large", "uncaught",
              ["convert", "flat-packed:binary"], b"\0\xff" * (1 << 21), None))
# flat-packed input is sized by computeUnpackedSizeInWords before it is
# unpacked, and a too short result fails the first read. The checks on a
# tag at the end print 2 pointers, so only their text is compared. Without
# --quiet, the format check rejects input that starts with a full word.
FLAT_PACKED = ["convert", "flat-packed:text", SCHEMA, "Root"]
for _name, _mode, _loud, _data, _token in [
    ("text", "uncaught", "uncaught", b'(u8 = 1, text = "hi")', None),
    ("ascii", "uncaught", "uncaught", b"hello world\n" * 4, None),
    ("short-run", "uncaught", "usage",
     b"\xff" + b"\1" * 8 + b"\2" + b"\1" * 8, None),
    ("zero-tag-last", "status", "status", b"\0",
     "capnp/serialize-packed.c++:493: failed: expected ptr < end ["),
    ("full-tag-last", "status", "usage", b"\xff" + b"\1" * 8,
     "capnp/serialize-packed.c++:496: failed: expected ptr < end ["),
]:
    CASES.append(("flat-packed-invalid-" + _name, _loud, FLAT_PACKED, _data,
                  _token))
    CASES.append(("flat-packed-invalid-quiet-" + _name, _mode,
                  FLAT_PACKED[:1] + ["--quiet"] + FLAT_PACKED[1:], _data,
                  _token))
# A canonical message needs 1 word; `capnp` checks the empty one it reads
# from a shorter input.
CASES.append(("canonical-short", "uncaught",
              ["convert", "--quiet", "canonical:text", SCHEMA, "Root"], b"\1\2",
              None))
for _name, _text in [
    ("unclosed", b"(u8 = 1"),
    ("extra-close", b"(u8 = 1))"),
    ("blank", b"  \n"),
]:
    CASES.append(("text-lex-" + _name, "uncaught", ENCODE, _text, None))
# Input that cannot be in the requested format is a usage error, which
# names the format guessed from the first read buffer.
for _name, _args, _data in [
    ("text-assignment", ENCODE, b"u8 = 1"),
    ("text-json", ["convert", "text:binary", SCHEMA, "Root"], b'{"u8": 1}'),
    ("text-packed", ["convert", "text:binary", SCHEMA, "Root"], b"\xff" * 8),
    ("text-no-guess", ["convert", "text:binary", SCHEMA, "Root"],
     b"\xff\xff\xff\x7f" + b"\x01\x7f" * 40),
    ("json-array", FROM_JSON, b"[1]"),
    ("json-number", FROM_JSON, b"5"),
    ("json-string", FROM_JSON, b'"x"'),
    ("json-null", FROM_JSON, b"null"),
    ("json-text", FROM_JSON, b"(u8 = 1)"),
]:
    CASES.append(("format-impossible-" + _name, "usage", _args, _data, None))
# Without --quiet, the first read for the format check fails on empty
# input.
for _name, _args in [
    ("encode", ENCODE),
    ("json", FROM_JSON),
    ("decode", ["decode", SCHEMA, "Root"]),
    ("binary", ["convert", "binary:text", SCHEMA, "Root"]),
    ("packed", ["convert", "packed:json", SCHEMA, "Root"]),
]:
    CASES.append(("empty-input-" + _name, "uncaught", _args, b"", None))
# A bare name, member, application, import or embed in a value goes to
# the resolver of TextCodec, which throws.
for _name, _text in [
    ("enum-unknown", b"(color = pink)"),
    ("bool-word", b"(b = yes)"),
    ("enum-void", b"(color = void)"),
    ("member", b"(color = foo.bar)"),
    ("absolute", b"(color = .Foo)"),
    ("application", b"(u8 = f(1))"),
    ("import", b'(u8 = import "x")'),
    ("embed", b'(data = embed "x")'),
    ("embed-member", b'(text = embed "x".y)'),
    ("list-element", b"(ints = [x])"),
    ("nested", b"(child = (u8 = x))"),
    ("after-unknown-field", b"(nope = 1, u8 = x)"),
    ("second-message", b"(u8 = 1)\n(u8 = x)"),
]:
    CASES.append(("text-extern-" + _name, "uncaught", ENCODE, _text, None))
# TextCodec requires the root expression to take every token.
for _name, _text in [
    ("name", b"(u8 = 1) x"),
    ("number", b"(u8 = 1) 5"),
    ("after-bad-value", b"(u8 = x) y"),
    ("after-parse-error", b"(u8: 1) x"),
    ("second-message", b"(u8 = 1)\n(u8 = 2) zz"),
]:
    CASES.append(("text-extra-" + _name, "uncaught", ENCODE, _text, None))
QUIET_TEXT = ["convert", "--quiet", "text:binary", SCHEMA, "Root"]
CASES += [
    ("text-quiet-extra", "uncaught", QUIET_TEXT, b"u8 = 1", None),
    ("text-quiet-number", "exact", QUIET_TEXT, b"5", None),
    ("text-quiet-name", "exact", QUIET_TEXT, b"x", None),
    ("text-quiet-string", "exact", QUIET_TEXT, b'"a"', None),
    ("text-quiet-list", "exact", QUIET_TEXT, b"[1]", None),
]
# ParseListItems reports a parse error from the parser's best position,
# 1 past the furthest token it looked at, to the end of the item.
for _name, _text in [
    ("colon", b"(u8: 1)"),
    ("three-values", b"(u8 = 1 2 3)"),
    ("name-name", b"(x y = 1)"),
    ("negative", b"(u8 = 1 -2)"),
    ("operator", b"(u8 = 1 -- 2)"),
    ("string", b'(u8 = 1 "a" 3)'),
    ("bytes", b'(u8 = 1 0x"ab" 3)'),
    ("group", b"(u8 = 1 [2] 3)"),
    ("float", b"(u8 = 1 1.5e-3 x)"),
    ("comment", b"(u8 = 1 # c\n 2 3)"),
    ("list-item", b"(ints = [1, 2 3 4])"),
    ("nested", b"(child = (u8: 1))"),
]:
    CASES.append(("text-span-" + _name, "exact", ENCODE, _text, None))


def run(argv, stdin):
    p = subprocess.run(argv, input=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.returncode, p.stdout, p.stderr.decode("utf-8", "replace")


def run_capped(argv, stdin, cap=REPEAT_CAP, timeout=10):
    """The first `cap` bytes of each stream; the process is killed once both
    reach it or after `timeout` seconds. The status is None when killed."""
    with tempfile.TemporaryFile() as out_tmp, tempfile.TemporaryFile() as err_tmp:
        p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE)
        p.stdin.write(stdin)
        p.stdin.close()
        bufs = {p.stdout: out_tmp, p.stderr: err_tmp}
        sel = selectors.DefaultSelector()
        for s in bufs:
            sel.register(s, selectors.EVENT_READ)
        deadline = time.monotonic() + timeout
        killed = False
        while sel.get_map():
            left = deadline - time.monotonic()
            if left <= 0 or all(f.tell() >= cap for f in bufs.values()):
                p.kill()
                killed = True
                break
            for key, _ in sel.select(left):
                chunk = os.read(key.fileobj.fileno(), 65536)
                if not chunk:
                    sel.unregister(key.fileobj)
                else:
                    bufs[key.fileobj].write(chunk)
        rc = p.wait()
        out_tmp.seek(0)
        err_tmp.seek(0)
        so, se = out_tmp.read(cap), err_tmp.read(cap)
    return (None if killed else rc), so, se.decode("utf-8", "replace")


def uncaught_line(stderr):
    head, sep, tail = stderr.partition("*** Uncaught exception ***\n")
    if not sep or not tail:
        raise SystemExit("no uncaught exception: %r" % stderr)
    return head + "capnp-eval: " + tail.splitlines()[0] + "\n"


def warning_block(stderr):
    end = "*** END WARNING ***\n"
    if not stderr.startswith("*** WARNING ***\n") or end not in stderr:
        return ""
    return stderr[:stderr.index(end) + len(end)]


def record(capnp):
    out = {}
    for name, mode, args, stdin, _ in CASES:
        if mode == "repeat":
            rc, so, se = run_capped([capnp] + args, stdin)
            if rc is not None:
                raise SystemExit("%s: capnp ended with status %d" % (name, rc))
            out[name] = {"ok": False, "stdout": so.hex(), "stderr": se}
            continue
        rc, so, se = run([capnp] + args, stdin)
        if mode == "status":
            se = ""
        elif mode == "uncaught":
            se = uncaught_line(se)
        elif mode == "warning":
            se = warning_block(se)
        elif mode == "usage":
            se = se.replace(capnp + " " + args[0], "capnp-eval " + args[0])
        out[name] = {"ok": rc == 0, "stdout": so.hex(), "stderr": se}
    with open(EXPECTED, "w") as f:
        json.dump(out, f, indent=1, sort_keys=True)
        f.write("\n")


def check_repeat(cli, args, stdin, token, e):
    rc, so, se = run_capped([cli] + args, stdin)
    if rc is None:
        return ["did not end"]
    why = []
    if rc == 0:
        why.append("exit status 0, 1.6.1 repeats without end")
    if not so or not bytes.fromhex(e["stdout"]).startswith(so):
        why.append("stdout is not a nonempty prefix of the 1.6.1 stdout")
    head, _, last = se.rstrip("\n").rpartition("\n")
    if token not in last:
        why.append("last stderr line does not name %r: %r" % (token, last))
    if head and not e["stderr"].startswith(head + "\n"):
        why.append("stderr before the last line is not a prefix of the 1.6.1 stderr")
    return why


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
        if mode == "repeat":
            why = check_repeat(cli, args, stdin, token, e)
            if why:
                print("FAIL %s: %s" % (name, "; ".join(why)))
                fails += 1
            continue
        rc, so, se = run([cli] + args, stdin)
        why = []
        if (rc == 0) != e["ok"]:
            why.append("exit status %d, 1.6.1 %s" % (rc, "0" if e["ok"] else "nonzero"))
        if so.hex() != e["stdout"]:
            why.append("stdout differs")
        if mode in ("exact", "uncaught", "usage") and se != e["stderr"]:
            diff = list(difflib.unified_diff(
                e["stderr"].splitlines(), se.splitlines(), "1.6.1", "capnp-eval", lineterm=""))
            why.append("stderr differs:\n" + "\n".join(diff[:24]))
        if mode == "warning" and warning_block(se) != e["stderr"]:
            why.append("warning differs: %r" % warning_block(se))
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
