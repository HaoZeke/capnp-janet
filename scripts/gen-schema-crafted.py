#!/usr/bin/env python3
"""Write the hand-built schema requests in test/fixtures/schema-crafted/.

Each request is a CodeGeneratorRequest laid out word by word, in shapes
the schema compiler does not write. The expected result of each one is
the Cap'n Proto 1.6.1 SchemaLoader result that scripts/gen-load-161.sh
records in test/fixtures/load-161.tsv. Pass --check to compare the files.
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "test", "fixtures", "schema-crafted")

# Element sizes.
VOID, BIT, BYTE, TWO, FOUR, EIGHT, PTR, COMP = range(8)
# Node kinds.
ND_FILE, ND_STRUCT, ND_ENUM, ND_IFACE, ND_CONST, ND_ANN = range(6)
# Type kinds.
TY_LIST, TY_ENUM, TY_STRUCT = 14, 15, 16

NODE = (5, 6)
FIELD = (3, 4)
TYPE = (3, 1)
VALUE = (2, 1)
ENUMERANT = (1, 2)
METHOD = (3, 5)


class Msg:
    def __init__(self):
        self.b = bytearray(8)

    def alloc(self, n):
        at = len(self.b) // 8
        self.b += bytes(8 * n)
        return at

    def put(self, word, v):
        struct.pack_into("<Q", self.b, 8 * word, v & 0xFFFFFFFFFFFFFFFF)

    def put_at(self, base, byte, fmt, v):
        struct.pack_into("<" + fmt, self.b, 8 * base + byte, v)

    def sptr(self, at, target, dw, pw):
        off = (target - at - 1) & 0x3FFFFFFF
        self.put(at, (off << 2) | (dw << 32) | (pw << 48))

    def lptr(self, at, target, es, count):
        off = (target - at - 1) & 0x3FFFFFFF
        self.put(at, 1 | (off << 2) | (es << 32) | (count << 35))

    def struct(self, at, size):
        dw, pw = size
        t = self.alloc(dw + pw)
        self.sptr(at, t, dw, pw)
        return t

    def text(self, at, s, nul=True):
        raw = s.encode() + (b"\0" if nul else b"")
        t = self.alloc((len(raw) + 7) // 8)
        self.b[8 * t:8 * t + len(raw)] = raw
        self.lptr(at, t, BYTE, len(raw))
        return t

    def comp(self, at, n, size):
        dw, pw = size
        step = dw + pw
        t = self.alloc(1 + n * step)
        self.put(t, ((n & 0x3FFFFFFF) << 2) | (dw << 32) | (pw << 48))
        self.lptr(at, t, COMP, n * step)
        return [t + 1 + i * step for i in range(n)]

    def bytes(self):
        words = len(self.b) // 8
        return struct.pack("<II", 0, words) + bytes(self.b)


class Req:
    """A request whose root holds a composite list of n nodes."""

    def __init__(self, n):
        self.m = Msg()
        root = self.m.struct(0, (0, 2))
        self.nodes = self.m.comp(root, n, NODE)

    def ptr(self, s, size, i):
        return s + size[0] + i

    def node(self, i, nid, name, which, scope=0):
        s = self.nodes[i]
        m = self.m
        m.put_at(s, 0, "Q", nid)
        m.put_at(s, 8, "I", name.rfind(":") + 1)
        m.put_at(s, 12, "H", which)
        m.put_at(s, 16, "Q", scope)
        m.text(self.ptr(s, NODE, 0), name)
        return s

    def set_group(self, s):
        self.m.put_at(s, 28, "B", 1)

    def members(self, s, n, size):
        return self.m.comp(self.ptr(s, NODE, 3), n, size)

    def field_name(self, f, name, code_order):
        self.m.put_at(f, 0, "H", code_order)
        self.m.text(self.ptr(f, FIELD, 0), name)

    def group_field(self, f, name, code_order, gid):
        self.field_name(f, name, code_order)
        self.m.put_at(f, 8, "H", 1)
        self.m.put_at(f, 16, "Q", gid)

    def bytes(self):
        return self.m.bytes()


def ref_group_enum():
    # Enum E, struct P with group g1 -> G, group G with group badg -> E.
    # G is already referenced when its own bad group field is read.
    r = Req(3)
    r.node(0, 0x1001, "t:E", ND_ENUM)
    p = r.node(1, 0x1002, "t:P", ND_STRUCT)
    g = r.node(2, 0x1003, "t:P.g1", ND_STRUCT, scope=0x1002)
    r.set_group(g)
    (f,) = r.members(p, 1, FIELD)
    r.group_field(f, "g1", 0, 0x1003)
    (f,) = r.members(g, 1, FIELD)
    r.group_field(f, "badg", 0, 0x1001)
    return r.bytes()


def list_of_struct(r, at, depth, sid):
    """Type List^depth(Struct sid) at pointer word at."""
    for _ in range(depth):
        t = r.m.struct(at, TYPE)
        r.m.put_at(t, 0, "H", TY_LIST)
        at = r.ptr(t, TYPE, 0)
    t = r.m.struct(at, TYPE)
    r.m.put_at(t, 0, "H", TY_STRUCT)
    r.m.put_at(t, 8, "Q", sid)


def deep_list_kind(depth):
    # Struct S has 1 pointer field of type List^depth(Struct E), and E is
    # an enum. The default value is a null list.
    def make():
        r = Req(2)
        r.node(0, 0xA001, "l:E", ND_ENUM)
        s = r.node(1, 0xA002, "l:S", ND_STRUCT)
        r.m.put_at(s, 24, "H", 1)
        (f,) = r.members(s, 1, FIELD)
        r.field_name(f, "x", 0)
        list_of_struct(r, r.ptr(f, FIELD, 2), depth, 0xA001)
        v = r.m.struct(r.ptr(f, FIELD, 3), VALUE)
        r.m.put_at(v, 0, "H", TY_LIST)
        return r.bytes()
    return make


def const_deep_list_kind(depth):
    # Const c has type List^depth(Struct E) and a null list value.
    def make():
        r = Req(2)
        r.node(0, 0xA001, "l:E", ND_ENUM)
        c = r.node(1, 0xA003, "l:c", ND_CONST)
        list_of_struct(r, r.ptr(c, NODE, 3), depth, 0xA001)
        v = r.m.struct(r.ptr(c, NODE, 4), VALUE)
        r.m.put_at(v, 0, "H", TY_LIST)
        return r.bytes()
    return make


def wide_list_kind_near_limit():
    # Struct S has 1 field of type List(Struct E), and E is an enum. Both
    # Type structs have 20 data words. A void list of 8388520 elements
    # under E spends the traversal limit down to 88 words more than the
    # load needs, fewer than 1 more read of a 21-word Type.
    r = Req(2)
    e = r.node(0, 0xA001, "l:E", ND_ENUM)
    r.m.lptr(r.ptr(e, NODE, 1), r.m.alloc(0), VOID, 8388608 - 88)
    s = r.node(1, 0xA002, "l:S", ND_STRUCT)
    r.m.put_at(s, 24, "H", 1)
    (f,) = r.members(s, 1, FIELD)
    r.field_name(f, "x", 0)
    t = r.m.struct(r.ptr(f, FIELD, 2), (20, 1))
    r.m.put_at(t, 0, "H", TY_LIST)
    t = r.m.struct(t + 20, (20, 1))
    r.m.put_at(t, 0, "H", TY_STRUCT)
    r.m.put_at(t, 8, "Q", 0xA001)
    v = r.m.struct(r.ptr(f, FIELD, 3), VALUE)
    r.m.put_at(v, 0, "H", TY_LIST)
    return r.bytes()


CASES = {
    "ref-group-enum": ref_group_enum,
    "list70-struct-is-enum": deep_list_kind(70),
    "const-list70-struct-is-enum": const_deep_list_kind(70),
    "list-struct-is-enum-near-limit": wide_list_kind_near_limit,
}


def main():
    check = len(sys.argv) > 1 and sys.argv[1] == "--check"
    os.makedirs(OUT, exist_ok=True)
    bad = 0
    for name, make in sorted(CASES.items()):
        path = os.path.join(OUT, name + ".bin")
        data = make()
        if check:
            with open(path, "rb") as f:
                if f.read() != data:
                    print("FAIL %s differs" % path, file=sys.stderr)
                    bad = 1
        else:
            with open(path, "wb") as f:
                f.write(data)
    if check and not bad:
        print("ok   %d schema-crafted fixtures match" % len(CASES))
    return bad


if __name__ == "__main__":
    sys.exit(main())
