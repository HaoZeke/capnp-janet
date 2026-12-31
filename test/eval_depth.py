#!/usr/bin/env python3
"""capnp-eval on deep and cyclic messages with a lifted nesting limit.

Usage: eval_depth.py BUILD_DIR

capnp 1.6.1 lifts the nesting limit for every conversion. On a message
whose pointer refers back to its own struct it recurses until the stack
overflows and prints "*** Received signal #11: Segmentation fault" (exit
status 1), for decode, decode --short, convert binary:json, binary:packed
and binary:canonical alike. capnp-eval reports a nesting error there
instead. The acyclic outputs below match capnp 1.6.1: 4000 levels with the
default 8 MiB stack, and 50000 levels with `ulimit -s unlimited`, where
1.6.1 crashes at about 8300 levels with 8 MiB. The exit status is the
number of failing cases.

A message decoded from JSON can nest deeper than its input is long:
$Json.flatten turns {"x": 5} into a chain of Wrap(T) structs. Those
cases compare with `capnp convert json:binary` 1.6.1 output.
"""
import hashlib
import os
import resource
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCHEMA = os.path.join(ROOT, "test", "fixtures", "eval-depth", "deep.capnp")
NEST = ("Message is too deeply-nested or contains cycles.  "
        "See capnp::ReaderOptions.")
BLOCK = ("*** ERROR CONVERTING PREVIOUS MESSAGE ***\n"
         "The following error occurred while converting the message above.\n"
         "This probably means the input data is invalid/corrupted.\n"
         "Exception description: " + NEST + "\n"
         "Code location: capnp/layout.c++\n"
         "*** END ERROR ***\n")


def sp(off, dw, pw):
    return ((off & 0x3FFFFFFF) << 2) | (dw << 32) | (pw << 48)


def frame(words):
    return struct.pack("<II", 0, len(words)) + b"".join(
        struct.pack("<Q", w) for w in words)


def chain(n, via_list):
    """n levels of N, linked through `c` or through a 1-element `l`."""
    words = [sp(0, 1, 2)]
    for i in range(n):
        last = i == n - 1
        words.append(i & 0xFF)
        if not via_list:
            words += [0 if last else sp(1, 1, 2), 0]
        elif last:
            words += [0, 0]
        else:
            words += [0, 1 | (7 << 32) | (3 << 35), sp(1, 1, 2)]
    return frame(words)


def chain_text(n, via_list):
    out = ""
    for i in range(n):
        out += "(v = %d" % (i & 0xFF)
        if i < n - 1:
            out += ", l = [" if via_list else ", c = "
    for i in range(n - 1):
        out += ")]" if via_list else ")"
    return out + ")\n"


# The root struct's `c` points back at the root.
CYCLE = frame([sp(0, 1, 2), 7, sp(-2, 1, 2), 0])


def flat_wrap_schema(n):
    """Root flattens a chain of n Wrap(T) structs, each flattening the next."""
    lines = ["@0xd4c4b1d9b1c0a006;",
             'using Json = import "/capnp/compat/json.capnp";',
             "struct Leaf {", "  x @0 :Int32;", "}",
             "struct Wrap(T) {", "  v @0 :T $Json.flatten();", "}",
             "using W0 = Leaf;"]
    lines += ["using W%d = Wrap(W%d);" % (i, i - 1) for i in range(1, n + 1)]
    lines += ["struct Root {", "  f @0 :W%d $Json.flatten();" % n, "}"]
    return "\n".join(lines) + "\n"


# sha256 of `capnp convert json:binary` 1.6.1 output on {"x": 5}. The
# message nests n + 2 levels from an 8 byte input.
FLAT_WRAP_SHA256 = {
    9: "68d7e3da7d68a6224c3cb7f5d9d5c577298aa366d678f768ee43e420d88b2d90",
    300: "ac212fea6920404120b7021c38292cfbb4a0e424c7db2b18983f78702680c2ab",
}


def limit_stack(kib):
    def f():
        resource.setrlimit(resource.RLIMIT_STACK, (kib * 1024, kib * 1024))
    return f


def limit_vm(kib):
    def f():
        resource.setrlimit(resource.RLIMIT_AS, (kib * 1024, kib * 1024))
    return f


failures = 0


def run(name, argv, data, pre=None):
    p = subprocess.run(argv, input=data, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, preexec_fn=pre)
    return p.returncode, p.stdout, p.stderr.decode("utf-8", "replace")


def check(name, ok, detail=""):
    global failures
    if ok:
        print("ok   %s" % name)
    else:
        failures += 1
        print("FAIL %s %s" % (name, detail))


def main():
    build = sys.argv[1]
    ev = os.path.join(build, "capnp-eval")
    short = [ev, "decode", "--short", SCHEMA, "N"]

    for via_list in (False, True):
        kind = "list" if via_list else "struct"
        msg = chain(4000, via_list)
        want = chain_text(4000, via_list).encode()
        for kib in (8192, 256):
            rc, out, err = run("", short, msg, limit_stack(kib))
            check("deep-%s-4000-stack-%d" % (kind, kib),
                  rc == 0 and out == want and err == "", err[:200])

    msg = chain(50000, False)
    rc, out, err = run("", short, msg, limit_stack(256))
    check("deep-struct-50000-stack-256",
          rc == 0 and out == chain_text(50000, False).encode(), err[:200])

    for args in (["decode", "--short"], ["decode"], ["convert", "binary:json"],
                 ["convert", "binary:packed"], ["convert", "binary:text"]):
        for kib in (8192, 256):
            rc, out, err = run("", [ev] + args + [SCHEMA, "N"], CYCLE,
                               limit_stack(kib))
            check("cycle-%s-stack-%d" % ("-".join(args), kib),
                  rc == 1 and err == BLOCK, err[:200])
    rc, out, err = run("", [ev, "convert", "binary:canonical", SCHEMA, "N"],
                       CYCLE, limit_stack(256))
    check("cycle-canonical", rc == 1 and out == b"" and
          err == "capnp-eval: capnp/layout.c++: failed: " + NEST + "\n",
          err[:200])

    inc = os.path.join(os.path.dirname(os.path.dirname(
        shutil.which("capnp"))), "include")
    with tempfile.TemporaryDirectory() as tmp:
        for n, want in sorted(FLAT_WRAP_SHA256.items()):
            path = os.path.join(tmp, "wrap%d.capnp" % n)
            with open(path, "w") as f:
                f.write(flat_wrap_schema(n))
            rc, out, err = run("", [ev, "convert", "-I" + inc, "json:binary",
                                    path, "Root"], b'{"x": 5}')
            check("flat-wrap-%d-json" % n,
                  rc == 0 and hashlib.sha256(out).hexdigest() == want and
                  err == "", err[:200])

    # Without the address space for a stack that deep, the conversion
    # ends with the nesting error, or with the 1.6.1 out-of-memory line
    # when the heap runs out first, as under a user-mode emulator.
    # Sanitizer builds reserve more address space than this, which the
    # probe run detects.
    vm = 1536 * 1024
    probe = run("", short, chain(10, False), limit_vm(vm))
    if probe[0] != 0:
        print("skip deep-struct-50000-vm (capnp-eval needs more than "
              "%d KiB of address space)" % vm)
    else:
        rc, out, err = run("", short, msg, limit_vm(vm))
        oom = ("capnp-eval: (unknown):-1: overloaded: std::bad_alloc: "
               "std::bad_alloc\n")
        check("deep-struct-50000-vm", rc == 1 and err in (BLOCK, oom),
              err[:200])
    return failures


if __name__ == "__main__":
    sys.exit(main())
