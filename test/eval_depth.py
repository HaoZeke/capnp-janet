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


# sha256 of `capnp convert json:binary` 1.6.1 output on {"x": 5} with
# 1000 flattened Wrap(T), also under a 256 MiB RLIMIT_AS.
FLAT_WRAP_1000_SHA256 = (
    "436fd0570e052436f094a38dd8ae29a6b6d99cee5a7ee3e62798aec20c6df56d")


def nest_input(json, via_list, n):
    """n nested braces, brackets or parentheses around the last N."""
    if json:
        if via_list:
            k = n // 2 - 1
            return ('{"l": [' * k + '{"v": 1}' + ']}' * k + "\n").encode()
        return ('{"c": ' * (n - 1) + '{"v": 1}' + "}" * (n - 1) +
                "\n").encode()
    if via_list:
        k = n // 2 - 1
        return ("(l = [" * k + "(v = 1)" + "])" * k + "\n").encode()
    return ("(c = " * (n - 1) + "(v = 1)" + ")" * (n - 1) + "\n").encode()


# sha256 of `capnp convert json:binary` and `capnp convert text:binary`
# 1.6.1 output on nest_input(); the list chains build the same message.
# 64 parentheses differ from 1.6.1 on the base too, so text stops at 63.
NEST_SHA256 = {
    (True, False, 64):
        "745cf8c8b1a1e44d2dc1008b81df1339485ba60e8e0281441a6eb0d21233dae8",
    (True, True, 64):
        "59d4a8c15ea4c9132a31c8eedb2bc4a6e76ac9387fbe46a2e05f5d8d087331bf",
    (False, False, 63):
        "736a6054a46f74a6b2a6607ee5bd469c524e18bfe0326b589d37e5ba02b8d40c",
    (False, True, 64):
        "59d4a8c15ea4c9132a31c8eedb2bc4a6e76ac9387fbe46a2e05f5d8d087331bf",
}


def limit_stack(kib):
    def f():
        resource.setrlimit(resource.RLIMIT_STACK, (kib * 1024, kib * 1024))
    return f


def limit_vm(kib):
    def f():
        resource.setrlimit(resource.RLIMIT_AS, (kib * 1024, kib * 1024))
    return f


def limit_res(res, kib):
    def f():
        resource.setrlimit(res, (kib * 1024, kib * 1024))
    return f


# sha256 of `capnp convert json:binary` and `capnp convert text:binary`
# 1.6.1 output on 1 N holding a list of 300000 N, from big_input(); both
# write 7200064 bytes.
FLAT_300K_SHA256 = (
    "ac845bfa2564dc75463f88a9ad5d5aaf3859be0e91f5c987dabdae2674e94481")


def big_input(json):
    if json:
        return (b'{"v": 1, "l": [' + b",".join([b'{"v": 1}'] * 300000) +
                b"]}\n")
    return b"(v = 1, l = [" + b", ".join([b"(v = 1)"] * 300000) + b"])\n"


def elf_machine(path):
    with open(path, "rb") as f:
        head = f.read(20)
    if head[:4] != b"\x7fELF":
        return None
    return struct.unpack(">H" if head[5] == 2 else "<H", head[18:20])[0]


def tiny_runs(ev, res, kib):
    rc, out, err = run("", [ev, "convert", "binary:binary", SCHEMA, "N"],
                       frame([sp(0, 1, 2), 1, 0, 0]), limit_res(res, kib))
    return rc == 0


def limit_unenforced(res, kib):
    """None when a child of this process runs under kib KiB of res.

    Otherwise the reason it does not. macOS accepts RLIMIT_AS without
    enforcing it. qemu-user accepts RLIMIT_AS and RLIMIT_DATA from the
    program it runs and ignores them, so inside a container where qemu
    runs every program, Python and capnp-eval alike, no limit applies.
    """
    name = "RLIMIT_AS" if res == resource.RLIMIT_AS else "RLIMIT_DATA"
    probe = ("import resource, sys\n"
             "try:\n"
             "    resource.setrlimit(%d, (%d, %d))\n"
             "except (OSError, ValueError):\n"
             "    sys.exit(4)\n"
             "try:\n"
             "    b = bytearray(%d)\n"
             "except MemoryError:\n"
             "    sys.exit(3)\n" % (res, kib * 1024, kib * 1024,
                                    2 * kib * 1024))
    rc = subprocess.run([sys.executable, "-c", probe]).returncode
    if rc == 4:
        return "%s cannot be set here" % name
    if rc != 3:
        return "%s is not enforced here" % name
    return None


def bounded_limit(ev, res, kib):
    """The limit in KiB that tests capnp-eval as kib KiB would natively.

    Returns (limit, None), or (None, why) when no limit says anything
    about capnp-eval here. AddressSanitizer maps terabytes of shadow
    memory at startup, which counts against RLIMIT_AS and RLIMIT_DATA.
    A user-mode emulator that enforces the limit runs capnp-eval inside
    its own process, so the limit also covers the emulator's own
    mappings; the smallest limit under which the emulator converts 1
    small binary message, which needs no thread stack, is added to kib.
    The ELF machines of Python and capnp-eval match under an emulator
    that runs both, so a native run must also convert that message
    within 32 MiB, where capnp-eval needs 9 MiB of RLIMIT_AS and
    qemu-s390x needs 216 MiB.
    """
    with open(ev, "rb") as f:
        if b"__asan_init" in f.read():
            return None, ("AddressSanitizer maps more address space than "
                          "any limit this test can set")
    why = limit_unenforced(res, kib)
    if why:
        return None, why
    name = "RLIMIT_AS" if res == resource.RLIMIT_AS else "RLIMIT_DATA"
    host = elf_machine(sys.executable)
    guest = elf_machine(ev)
    if ((host is None or guest is None or host == guest)
            and tiny_runs(ev, res, 32 * 1024)):
        return kib, None
    lo, hi = 0, 8 * 1024 * 1024
    if not tiny_runs(ev, res, hi):
        return None, ("capnp-eval runs under an emulator that needs more "
                      "than %d KiB of %s" % (hi, name))
    while hi - lo > 1024:
        mid = (lo + hi) // 2
        if tiny_runs(ev, res, mid):
            hi = mid
        else:
            lo = mid
    print("note %s for capnp-eval under an emulator: %d KiB plus the %d KiB "
          "it needs for 1 small message" % (name, kib, hi))
    return kib + hi, None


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

        # The message is 1002 levels deep, and its stack is sized from that
        # depth after decoding, within a quarter of the limit.
        path = os.path.join(tmp, "wrap1000.capnp")
        with open(path, "w") as f:
            f.write(flat_wrap_schema(1000))
        lim, why = bounded_limit(ev, resource.RLIMIT_AS, 256 * 1024)
        if why:
            print("skip flat-wrap-1000-json-vm-256m (%s)" % why)
        else:
            rc, out, err = run("", [ev, "convert", "-I" + inc, "json:binary",
                                    path, "Root"], b'{"x": 5}',
                               limit_res(resource.RLIMIT_AS, lim))
            check("flat-wrap-1000-json-vm-256m",
                  rc == 0 and err == "" and
                  hashlib.sha256(out).hexdigest() == FLAT_WRAP_1000_SHA256,
                  "rc=%d %s" % (rc, err[:200]))

        # Binary input sizes its stack from the input length, which passes
        # 1002 levels here, so the stack takes its full share of the limit.
        # 1.6.1 converts the message to {"x": 5} under either limit.
        rc, msg1000, err = run("", [ev, "convert", "-I" + inc, "json:binary",
                                    path, "Root"], b'{"x": 5}')
        check("flat-wrap-1000-binary-input",
              rc == 0 and
              hashlib.sha256(msg1000).hexdigest() == FLAT_WRAP_1000_SHA256,
              "rc=%d %s" % (rc, err[:200]))
        for name, res in (
                ("flat-wrap-1000-binary-json-vm-256m", resource.RLIMIT_AS),
                ("flat-wrap-1000-binary-json-data-256m",
                 resource.RLIMIT_DATA)):
            lim, why = bounded_limit(ev, res, 256 * 1024)
            if why:
                print("skip %s (%s)" % (name, why))
                continue
            rc, out, err = run("", [ev, "convert", "-I" + inc, "binary:json",
                                    path, "Root"], msg1000,
                               limit_res(res, lim))
            check(name, rc == 0 and err == "" and out == b'{"x": 5}\n',
                  "rc=%d %s" % (rc, err[:200]))

    # Text and JSON decode no more levels than their parsers allow, which
    # sizes the decode stack whatever the input length.
    for (json, via_list, n), want in sorted(NEST_SHA256.items()):
        fmt = "json:binary" if json else "text:binary"
        rc, out, err = run("", [ev, "convert", fmt, SCHEMA, "N"],
                           nest_input(json, via_list, n))
        check("nest-%s-%s-%d" % ("json" if json else "text",
                                 "list" if via_list else "struct", n),
              rc == 0 and err == "" and
              hashlib.sha256(out).hexdigest() == want, err[:200])

    # Without the address space for a stack that deep, the conversion
    # ends with the nesting error, or with the 1.6.1 out-of-memory line
    # when the heap runs out first, as under a user-mode emulator.
    # Sanitizer builds reserve more address space than this, which the
    # probe run detects.
    vm = 1536 * 1024
    why = limit_unenforced(resource.RLIMIT_AS, vm)
    if why:
        print("skip deep-struct-50000-vm (%s)" % why)
    elif run("", short, chain(10, False), limit_vm(vm))[0] != 0:
        print("skip deep-struct-50000-vm (capnp-eval needs more than "
              "%d KiB of address space)" % vm)
    else:
        rc, out, err = run("", short, msg, limit_vm(vm))
        oom = ("capnp-eval: (unknown):-1: overloaded: std::bad_alloc: "
               "std::bad_alloc\n")
        check("deep-struct-50000-vm", rc == 1 and err in (BLOCK, oom),
              err[:200])

    # Under a finite RLIMIT_AS or RLIMIT_DATA the conversion thread stack
    # takes a part of the limit and leaves the heap enough for a message
    # that capnp 1.6.1 converts under the same limit.
    for name, json, res, kib in (
            ("flat-json-300k-vm-256m", True, resource.RLIMIT_AS, 256 * 1024),
            ("flat-json-300k-data-128m", True, resource.RLIMIT_DATA,
             128 * 1024),
            ("flat-text-300k-vm-384m", False, resource.RLIMIT_AS,
             384 * 1024)):
        lim, why = bounded_limit(ev, res, kib)
        if why:
            print("skip %s (%s)" % (name, why))
            continue
        fmt = "json:binary" if json else "text:binary"
        rc, out, err = run("", [ev, "convert", fmt, SCHEMA, "N"],
                           big_input(json), limit_res(res, lim))
        check(name, rc == 0 and err == "" and len(out) == 7200064 and
              hashlib.sha256(out).hexdigest() == FLAT_300K_SHA256,
              "rc=%d len=%d %s" % (rc, len(out), err[:200]))
    return failures


if __name__ == "__main__":
    sys.exit(main())
