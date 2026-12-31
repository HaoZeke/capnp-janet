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

    def __init__(self, n, pad=0):
        # A pad is a list of pad null pointers in a root slot past the
        # fields CodeGeneratorRequest has, which no reader follows.
        self.m = Msg()
        root = self.m.struct(0, (0, 5 if pad else 2))
        self.nodes = self.m.comp(root, n, NODE)
        if pad:
            self.m.lptr(root + 4, self.m.alloc(pad), PTR, pad)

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


def members_void_huge():
    # Struct S's fields pointer is a void list of 2^29 - 1 elements, 8
    # bytes on the wire. 1.6.1 charges it in totalSize() and fails on the
    # traversal limit before it validates a member.
    r = Req(1)
    s = r.node(0, 0xA001, "v:S", ND_STRUCT)
    r.m.lptr(r.ptr(s, NODE, 3), r.m.alloc(0), VOID, (1 << 29) - 1)
    return r.bytes()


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


def members_as(which, es, elems, disc=0):
    # A struct, enum or interface whose member list is a list of es
    # elements. Pointer elements are texts, or a struct pointer for None.
    # Data elements are the given integers. disc is the struct's
    # discriminantCount.
    def make():
        r = Req(1)
        s = r.node(0, 0x5555, "a:B", which)
        if disc:
            r.m.put_at(s, 30, "H", disc)
        at = r.ptr(s, NODE, 3)
        if es == PTR:
            t = r.m.alloc(len(elems))
            r.m.lptr(at, t, PTR, len(elems))
            for i, e in enumerate(elems):
                if e is None:
                    r.m.struct(t + i, (1, 0))
                else:
                    r.m.text(t + i, e[0], nul=e[1])
        else:
            width = {BYTE: 1, TWO: 2, FOUR: 4, EIGHT: 8}[es]
            t = r.m.alloc((len(elems) * width + 7) // 8)
            for i, e in enumerate(elems):
                r.m.put_at(t, i * width, {1: "B", 2: "H", 4: "I", 8: "Q"}[width], e)
            r.m.lptr(at, t, es, len(elems))
        return r.bytes()
    return make


def bad_second_name(which, size, first_code, disc=0):
    # 2 members. The first has codeOrder first_code and name "a". The
    # second has codeOrder 1 and a name with no NUL. 1.6.1 checks the
    # discriminant count and the first member's codeOrder before it reads
    # the second name.
    def make():
        r = Req(1)
        s = r.node(0, 0x5555, "a:B", which)
        if disc:
            r.m.put_at(s, 30, "H", disc)
        a, b = r.members(s, 2, size)
        r.m.put_at(a, 0, "H", first_code)
        r.m.text(r.ptr(a, size, 0), "a")
        r.m.put_at(b, 0, "H", 1)
        r.m.text(r.ptr(b, size, 0), "bad", nul=False)
        if which == ND_IFACE:
            for m in (a, b):
                r.m.put_at(m, 8, "Q", 0x5555)
                r.m.put_at(m, 16, "Q", 0x5555)
        return r.bytes()
    return make


def many_members(which, n):
    # A struct, enum or interface with n members named m0, m1, ... in
    # code order. Fields are Void, and methods take and return struct S.
    def make():
        r = Req(2)
        r.node(0, 0x5554, "a:S", ND_STRUCT)
        s = r.node(1, 0x5555, "a:B", which)
        size = {ND_STRUCT: FIELD, ND_ENUM: ENUMERANT, ND_IFACE: METHOD}[which]
        for i, m in enumerate(r.members(s, n, size)):
            r.m.put_at(m, 0, "H", i)
            r.m.text(r.ptr(m, size, 0), "m%d" % i)
            if which == ND_IFACE:
                r.m.put_at(m, 8, "Q", 0x5554)
                r.m.put_at(m, 16, "Q", 0x5554)
        return r.bytes()
    return make


def many_nodes(shape, n):
    # Struct S, then n structs or consts with distinct ids. A "groups"
    # struct has 1 group field naming a group id no node has, and a
    # "disc-groups" struct also puts $Json.discriminator on that field. A
    # "structs" struct has 1 pointer field whose type names the last
    # struct. An "orphan" request puts a group whose scope no node has
    # before n empty structs.
    def make():
        r = Req(n + 1)
        r.node(0, 0x5554, "a:S", ND_STRUCT)
        for k in range(n):
            if shape == "orphan":
                s = r.node(k + 1, 0xE000 + k, "h:P%d" % k, ND_STRUCT,
                           scope=0 if k else 0xFFFF0)
                if not k:
                    r.set_group(s)
                continue
            if shape == "consts":
                c = r.node(k + 1, 0xD000 + k, "h:C%d" % k, ND_CONST)
                r.m.struct(r.ptr(c, NODE, 3), TYPE)
                r.m.struct(r.ptr(c, NODE, 4), VALUE)
                continue
            s = r.node(k + 1, 0xE000 + k, "h:G%d" % k, ND_STRUCT)
            (f,) = r.members(s, 1, FIELD)
            if shape in ("groups", "disc-groups"):
                r.group_field(f, "g", 0, 0x100000 + k)
                if shape == "disc-groups":
                    json_ann_list(r, r.ptr(f, FIELD, 1), "list", JSON_DISC,
                                  "opts")
                continue
            r.m.put_at(s, 24, "H", 1)
            r.m.text(r.ptr(f, FIELD, 0), "f")
            t = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
            r.m.put_at(t, 0, "H", TY_STRUCT)
            r.m.put_at(t, 8, "Q", 0xE000 + n - 1)
            r.m.put_at(r.m.struct(r.ptr(f, FIELD, 3), VALUE), 0, "H", TY_STRUCT)
        return r.bytes()
    return make


def pending_groups(n, dup):
    # n groups whose scope no node has, 1 group scoped to struct 0xE0000,
    # then n structs. With dup set, each of them has id 0xE0000, so each
    # one's load looks for the groups scoped to it. Otherwise their ids
    # differ and no group names them.
    def make():
        r = Req(2 * n + 1)
        for k in range(n):
            r.set_group(r.node(k, 0x100000 + k, "p:O%d" % k, ND_STRUCT,
                               scope=0xFFFF0))
        r.set_group(r.node(n, 0x200000, "p:G", ND_STRUCT, scope=0xE0000))
        for k in range(n):
            r.node(n + 1 + k, 0xE0000 if dup else 0x300000 + k, "p:S%d" % k,
                   ND_STRUCT, scope=0xE0001)
        return r.bytes()
    return make


def ann_alias(nf, na):
    # Struct B has nf Void fields. Each field's annotation pointer aliases
    # 1 list of na $Json.name("j") annotations. 1.6.1 reads annotations
    # from its unchecked copy, so only the request size spends the
    # traversal limit.
    def make():
        r = Req(3)
        r.node(0, 0x5554, "a:S", ND_STRUCT)
        r.node(1, 0x7777, "a:ann", ND_ANN)
        s = r.node(2, 0x5555, "a:B", ND_STRUCT)
        tag = None
        for i, f in enumerate(r.members(s, nf, FIELD)):
            r.m.put_at(f, 0, "H", i)
            r.m.text(r.ptr(f, FIELD, 0), "f%d" % i)
            r.m.struct(r.ptr(f, FIELD, 2), TYPE)
            r.m.struct(r.ptr(f, FIELD, 3), VALUE)
            at = r.ptr(f, FIELD, 1)
            if tag is None:
                anns = r.m.comp(at, na, (1, 2))
                for a in anns:
                    r.m.put_at(a, 0, "Q", JSON_NAME)
                    val = r.m.struct(a + 1, VALUE)
                    r.m.put_at(val, 0, "H", 12)
                    r.m.text(val + 2, "j")
                tag = anns[0] - 1
            else:
                r.m.lptr(at, tag, COMP, na * 3)
        return r.bytes()
    return make


def unfmix64(k):
    # Inverse of the murmur3 fmix64 finalizer.
    m = (1 << 64) - 1
    k ^= k >> 33
    k = (k * pow(0xc4ceb9fe1a85ec53, -1, 1 << 64)) & m
    k ^= k >> 33
    k = (k * pow(0xff51afd7ed558ccd, -1, 1 << 64)) & m
    return k ^ (k >> 33)


def flood_ids(n, hostile):
    # n structs shaped as many_nodes("structs", n). Hostile ids all give
    # 0 in the low 32 bits of an unseeded fmix64, so they share 1 probe
    # chain in such an index. Plain ids are 0xE000 + k.
    def make():
        ids = [unfmix64((k + 1) << 32) if hostile else 0xE000 + k
               for k in range(n)]
        r = Req(n + 1)
        r.node(0, 0x5554, "a:S", ND_STRUCT)
        for k, sid in enumerate(ids):
            s = r.node(k + 1, sid, "h:G%d" % k, ND_STRUCT)
            (f,) = r.members(s, 1, FIELD)
            r.m.put_at(s, 24, "H", 1)
            r.m.text(r.ptr(f, FIELD, 0), "f")
            t = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
            r.m.put_at(t, 0, "H", TY_STRUCT)
            r.m.put_at(t, 8, "Q", ids[-1])
            r.m.put_at(r.m.struct(r.ptr(f, FIELD, 3), VALUE), 0, "H", TY_STRUCT)
        return r.bytes()
    return make


def flood_names(n, hostile):
    # Struct B with n Void fields. Hostile names have an unseeded 64-bit
    # FNV-1a whose low bits, masked to a table of 2n to 4n slots, fall in
    # the first 256 slots. Plain names are the first n candidates.
    def make():
        cap = 16
        while cap // 2 < n:
            cap *= 2
        names, i = [], 0
        while len(names) < n:
            nm = "n%x" % i
            i += 1
            h = 14695981039346656037
            for c in nm.encode():
                h = ((h ^ c) * 1099511628211) & ((1 << 64) - 1)
            if not hostile or h & (cap - 1) < 256:
                names.append(nm)
        r = Req(2)
        r.node(0, 0x5554, "a:S", ND_STRUCT)
        s = r.node(1, 0x5555, "a:B", ND_STRUCT)
        for k, f in enumerate(r.members(s, n, FIELD)):
            r.m.put_at(f, 0, "H", k)
            r.m.text(r.ptr(f, FIELD, 0), names[k])
        return r.bytes()
    return make


def nodes_as_pointers(elems):
    # The request's node list is a list of pointers.
    def make():
        m = Msg()
        root = m.struct(0, (0, 2))
        t = m.alloc(len(elems))
        m.lptr(root, t, PTR, len(elems))
        for i, e in enumerate(elems):
            if e is None:
                m.struct(t + i, (1, 0))
            else:
                m.text(t + i, e[0], nul=e[1])
        return m.bytes()
    return make


JSON_NAME, JSON_BASE64 = 0xFA5B1FD61C2E7C3D, 0xD7D879450A253E4B


def name_ann_ptr(r, at):
    # A pointer list whose 1 element is a struct pointer to an Annotation
    # $Json.name("zz"). Read as a struct list, the element has id 0.
    t = r.m.alloc(1)
    r.m.lptr(at, t, PTR, 1)
    a = r.m.struct(t, (1, 1))
    r.m.put_at(a, 0, "Q", JSON_NAME)
    v = r.m.struct(a + 1, VALUE)
    r.m.put_at(v, 0, "H", 12)
    r.m.text(r.ptr(v, VALUE, 0), "zz")


def field_ann(es):
    # Struct S has 1 Data field d whose annotation list has es elements.
    # An EIGHT list holds the $Json.base64 id as the Annotation id.
    def make():
        r = Req(1)
        s = r.node(0, 0x6001, "j:S", ND_STRUCT)
        r.m.put_at(s, 24, "H", 1)
        (f,) = r.members(s, 1, FIELD)
        r.field_name(f, "d", 0)
        t = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
        r.m.put_at(t, 0, "H", 13)
        v = r.m.struct(r.ptr(f, FIELD, 3), VALUE)
        r.m.put_at(v, 0, "H", 13)
        at = r.ptr(f, FIELD, 1)
        if es == EIGHT:
            t = r.m.alloc(1)
            r.m.put_at(t, 0, "Q", JSON_BASE64)
            r.m.lptr(at, t, EIGHT, 1)
        else:
            name_ann_ptr(r, at)
        return r.bytes()
    return make


def enumerant_ann_ptr():
    # Enum E has 1 enumerant aa whose annotation list is name_ann_ptr.
    # Struct S has 1 field e of type E.
    r = Req(2)
    e = r.node(0, 0x6002, "j:E", ND_ENUM)
    (t,) = r.members(e, 1, ENUMERANT)
    r.m.text(r.ptr(t, ENUMERANT, 0), "aa")
    name_ann_ptr(r, r.ptr(t, ENUMERANT, 1))
    s = r.node(1, 0x6001, "j:S", ND_STRUCT)
    r.m.put_at(s, 14, "H", 1)
    (f,) = r.members(s, 1, FIELD)
    r.field_name(f, "e", 0)
    ty = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
    r.m.put_at(ty, 0, "H", TY_ENUM)
    r.m.put_at(ty, 8, "Q", 0x6002)
    v = r.m.struct(r.ptr(f, FIELD, 3), VALUE)
    r.m.put_at(v, 0, "H", TY_ENUM)
    return r.bytes()


JSON_FLATTEN, JSON_DISC = 0x82D3E852AF0336BF, 0xCFA794E8D19A0162
JSON_HEX = 0xF061E22F0AE5C7B5


def json_ann_list(r, at, shape, aid=0, value=None):
    # An annotation list in the given shape: a struct pointer, a bit list,
    # or 1 annotation aid whose value is a text pointer ("valtext"), null,
    # a Value with a struct at pointer 0 ("ptr0struct"), a Value with a
    # text at pointer 0 ("ptr0text"), or a Value whose pointer 0 is an
    # options struct with a struct pointer ("optname-struct") or an
    # out-of-bounds list pointer ("optname-oob") as its name.
    # A Value with "prefix" holds FlattenOptions(prefix = "p_") under the
    # Void union member.
    if shape == "struct":
        r.m.struct(at, (1, 0))
        return
    if shape == "bit":
        r.m.lptr(at, r.m.alloc(1), BIT, 3)
        return
    (a,) = r.m.comp(at, 1, (1, 1))
    r.m.put_at(a, 0, "Q", aid)
    if value == "valtext":
        r.m.text(a + 1, "zz")
        return
    if value is None:
        return
    v = r.m.struct(a + 1, VALUE)
    p0 = r.ptr(v, VALUE, 0)
    if value == "ptr0struct":
        r.m.put_at(v, 0, "H", 12)
        r.m.struct(p0, (1, 0))
    elif value == "ptr0text":
        r.m.put_at(v, 0, "H", TY_STRUCT)
        r.m.text(p0, "zz")
    elif value == "optname-struct":
        r.m.put_at(v, 0, "H", TY_STRUCT)
        o = r.m.struct(p0, (0, 2))
        r.m.struct(o, (1, 0))
    elif value == "optname-oob":
        r.m.put_at(v, 0, "H", TY_STRUCT)
        o = r.m.struct(p0, (0, 2))
        r.m.lptr(o, 0x100000, BYTE, 8)
    elif value == "prefix":
        o = r.m.struct(p0, (0, 1))
        r.m.text(o, "p_")
    elif value == "opts":
        r.m.put_at(v, 0, "H", TY_STRUCT)
        r.m.struct(p0, (1, 0))


def json_ann(field=None, node=None, enumerant=None, flat=False):
    # Enum E has enumerant aa. Struct T has n :Int32. Struct S has d and
    # e :E, where d is Data, or T when flat is set. The given annotation
    # lists (json_ann_list arguments) go on d, on S and on aa.
    def make():
        r = Req(3)
        e = r.node(0, 0x6002, "j:E", ND_ENUM)
        (t,) = r.members(e, 1, ENUMERANT)
        r.m.text(r.ptr(t, ENUMERANT, 0), "aa")
        if enumerant:
            json_ann_list(r, r.ptr(t, ENUMERANT, 1), *enumerant)
        s = r.node(1, 0x6001, "j:S", ND_STRUCT)
        r.m.put_at(s, 14, "H", 1)
        r.m.put_at(s, 24, "H", 1)
        if node:
            json_ann_list(r, r.ptr(s, NODE, 2), *node)
        tn = r.node(2, 0x6003, "j:T", ND_STRUCT)
        r.m.put_at(tn, 14, "H", 1)
        (n,) = r.members(tn, 1, FIELD)
        r.field_name(n, "n", 0)
        for idx, size in ((2, TYPE), (3, VALUE)):
            r.m.put_at(r.m.struct(r.ptr(n, FIELD, idx), size), 0, "H", 6)
        d, ef = r.members(s, 2, FIELD)
        r.field_name(d, "d", 0)
        ty = r.m.struct(r.ptr(d, FIELD, 2), TYPE)
        v = r.m.struct(r.ptr(d, FIELD, 3), VALUE)
        kind = TY_STRUCT if flat else 13
        r.m.put_at(ty, 0, "H", kind)
        r.m.put_at(v, 0, "H", kind)
        if flat:
            r.m.put_at(ty, 8, "Q", 0x6003)
        if field:
            json_ann_list(r, r.ptr(d, FIELD, 1), *field)
        r.field_name(ef, "e", 1)
        ty = r.m.struct(r.ptr(ef, FIELD, 2), TYPE)
        r.m.put_at(ty, 0, "H", TY_ENUM)
        r.m.put_at(ty, 8, "Q", 0x6002)
        r.m.put_at(r.m.struct(r.ptr(ef, FIELD, 3), VALUE), 0, "H", TY_ENUM)
        return r.bytes()
    return make


def not_struct(r, at, kind):
    # A text or a list of 1 EIGHT element at pointer word at.
    if kind == "text":
        r.m.text(at, "zz")
    else:
        r.m.lptr(at, r.m.alloc(1), EIGHT, 1)


def slot_ptrs(typ, val):
    # Struct S has 1 slot field. A type or value of None is a Void
    # struct; otherwise it is the not_struct kind.
    def make():
        r = Req(1)
        s = r.node(0, 0x7001, "a:S", ND_STRUCT)
        (f,) = r.members(s, 1, FIELD)
        r.field_name(f, "x", 0)
        for idx, kind in ((2, typ), (3, val)):
            at = r.ptr(f, FIELD, idx)
            if kind is None:
                r.m.struct(at, TYPE if idx == 2 else VALUE)
            else:
                not_struct(r, at, kind)
        return r.bytes()
    return make


def blob_default(which, kind):
    # Struct S has 1 pointer field x of type Text (12) or Data (13).
    # The default value has the same tag, and its pointer is an empty
    # struct or the not_struct kind. 1.6.1 reads that default on each
    # get of x.
    def make():
        r = Req(1)
        n = r.node(0, 0x7001, "a:S", ND_STRUCT)
        r.m.put_at(n, 24, "H", 1)
        (f,) = r.members(n, 1, FIELD)
        r.field_name(f, "x", 0)
        t = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
        r.m.put_at(t, 0, "H", which)
        v = r.m.struct(r.ptr(f, FIELD, 3), VALUE)
        r.m.put_at(v, 0, "H", which)
        if kind == "struct":
            r.m.sptr(r.ptr(v, VALUE, 0), r.m.alloc(1), 1, 0)
        else:
            not_struct(r, r.ptr(v, VALUE, 0), kind)
        return r.bytes()
    return make


def ann_type(kind):
    # Annotation A whose type pointer is the not_struct kind.
    def make():
        r = Req(1)
        n = r.node(0, 0x7001, "a:A", ND_ANN)
        not_struct(r, r.ptr(n, NODE, 3), kind)
        return r.bytes()
    return make


def list_elem(kind, node, which=0):
    # A field or const of type List(x) whose element type pointer is the
    # not_struct kind. which sets the field's union tag; 1.6.1 validates
    # neither the slot nor the group of a tag past 1.
    def make():
        r = Req(1)
        n = r.node(0, 0x7001, "a:S", node)
        if node == ND_STRUCT:
            r.m.put_at(n, 24, "H", 1)
            (f,) = r.members(n, 1, FIELD)
            r.field_name(f, "x", 0)
            r.m.put_at(f, 8, "H", which)
            tat, vat = r.ptr(f, FIELD, 2), r.ptr(f, FIELD, 3)
        else:
            tat, vat = r.ptr(n, NODE, 3), r.ptr(n, NODE, 4)
        t = r.m.struct(tat, TYPE)
        r.m.put_at(t, 0, "H", TY_LIST)
        not_struct(r, r.ptr(t, TYPE, 0), kind)
        v = r.m.struct(vat, VALUE)
        r.m.put_at(v, 0, "H", TY_LIST)
        return r.bytes()
    return make


def unknown_which_offset():
    # Struct S has no data words. Field x has union tag 0x3900, offset
    # 1000 and type UInt64. 1.6.1 checks the offset of slot fields only.
    def make():
        r = Req(1)
        n = r.node(0, 0x7001, "a:S", ND_STRUCT)
        r.m.put_at(n, 24, "H", 1)
        (f,) = r.members(n, 1, FIELD)
        r.field_name(f, "x", 0)
        r.m.put_at(f, 4, "I", 1000)
        r.m.put_at(f, 8, "H", 0x3900)
        t = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
        r.m.put_at(t, 0, "H", 9)
        v = r.m.struct(r.ptr(f, FIELD, 3), VALUE)
        r.m.put_at(v, 0, "H", 9)
        return r.bytes()
    return make


def super_list_elem(kind):
    # Interface I1 extends I0 with a brand that binds List(x), where the
    # element type pointer is the not_struct kind, or null for None.
    def make():
        r = Req(2)
        r.node(0, 0x7002, "a:I0", ND_IFACE)
        i1 = r.node(1, 0x7003, "a:I1", ND_IFACE)
        (sup,) = r.m.comp(r.ptr(i1, NODE, 4), 1, (1, 1))
        r.m.put_at(sup, 0, "Q", 0x7002)
        b = r.m.struct(sup + 1, (0, 1))
        (sc,) = r.m.comp(b, 1, (2, 1))
        r.m.put_at(sc, 0, "Q", 0x7002)
        (bd,) = r.m.comp(sc + 2, 1, (1, 1))
        r.m.put_at(bd, 0, "H", 1)
        t = r.m.struct(bd + 1, TYPE)
        r.m.put_at(t, 0, "H", TY_LIST)
        if kind is not None:
            not_struct(r, r.ptr(t, TYPE, 0), kind)
        return r.bytes()
    return make


def generic_list_chain(levels, per, pad=0):
    # Struct R holds S0(Text). Each Sk(T) holds S(k+1)(List^per(T)), and
    # the last one holds T, so the binding at level k has k * per lists.
    def make():
        r = Req(levels + 2, pad)
        ids = [0x9100 + k for k in range(levels + 1)]

        def slot(n, name):
            r.m.put_at(n, 24, "H", 1)
            (f,) = r.members(n, 1, FIELD)
            r.field_name(f, name, 0)
            return r.m.struct(r.ptr(f, FIELD, 2), TYPE), f

        def bind(t, sid, elem):
            r.m.put_at(t, 0, "H", TY_STRUCT)
            r.m.put_at(t, 8, "Q", sid)
            b = r.m.struct(r.ptr(t, TYPE, 0), (0, 1))
            (sc,) = r.m.comp(b, 1, (2, 1))
            r.m.put_at(sc, 0, "Q", sid)
            (bd,) = r.m.comp(sc + 2, 1, (1, 1))
            r.m.put_at(bd, 0, "H", 1)
            return r.m.struct(bd + 1, TYPE) if elem else bd

        n = r.node(0, 0x9000, "g:R", ND_STRUCT)
        t, f = slot(n, "r")
        bt = bind(t, ids[0], True)
        r.m.put_at(bt, 0, "H", 12)
        r.m.put_at(r.m.struct(r.ptr(f, FIELD, 3), VALUE), 0, "H", TY_STRUCT)
        for k, sid in enumerate(ids):
            n = r.node(k + 1, sid, "g:S%d" % k, ND_STRUCT)
            r.m.put_at(n, 36, "B", 1)
            (p,) = r.m.comp(r.ptr(n, NODE, 5), 1, (0, 1))
            r.m.text(p, "T")
            t, f = slot(n, "f")
            v = r.m.struct(r.ptr(f, FIELD, 3), VALUE)
            if k < levels:
                r.m.put_at(v, 0, "H", TY_STRUCT)
                t = bind(t, ids[k + 1], True)
                for _ in range(per):
                    r.m.put_at(t, 0, "H", TY_LIST)
                    t = r.m.struct(r.ptr(t, TYPE, 0), TYPE)
            else:
                r.m.put_at(v, 0, "H", 18)
            r.m.put_at(t, 0, "H", 18)
            r.m.put_at(t, 8, "H", 1)
            r.m.put_at(t, 16, "Q", sid)
        return r.bytes()
    return make


ALIAS_WORDS = 65536


def alias_object(m, at, kind):
    # 1 object of about ALIAS_WORDS words at pointer word at.
    n = ALIAS_WORDS
    if kind == "struct":
        m.struct(at, (n - 1, 0))
    elif kind == "comp":
        m.comp(at, 8, (n // 8, 0))
    elif kind == "far":
        pad = m.alloc(1)
        m.lptr(pad, m.alloc(n), BYTE, 8 * n)
        m.put(at, 2 | (pad << 3))
    elif kind == "text":
        t = m.alloc(n)
        m.b[8 * t:8 * (t + n) - 1] = b"a" * (8 * n - 1)
        m.lptr(at, t, BYTE, 8 * n)
    else:
        es, per = {"void": (VOID, 1), "bit": (BIT, 64), "byte": (BYTE, 8),
                   "two": (TWO, 4), "four": (FOUR, 2), "eight": (EIGHT, 1),
                   "ptr": (PTR, 1)}[kind]
        m.lptr(at, m.alloc(0 if es == VOID else n), es, per * n)


def alias_ann_value(kind, k):
    # k structs share 1 annotation whose id no reader knows. Its value
    # holds an alias_object that the loader does not read. 1.6.1 copies
    # the object with each node, so 128 structs pass the traversal limit.
    def make():
        r = Req(k)
        tag = None
        for i in range(k):
            s = r.node(i, 0xB000 + i, "z:S%d" % i, ND_STRUCT)
            at = r.ptr(s, NODE, 2)
            if tag is None:
                (a,) = r.m.comp(at, 1, (1, 2))
                r.m.put_at(a, 0, "Q", 0x5A5A5A5A5A5A5A5A)
                v = r.m.struct(a + 1, VALUE)
                alias_object(r.m, r.ptr(v, VALUE, 0), kind)
                tag = a - 1
            else:
                r.m.lptr(at, tag, COMP, 3)
        return r.bytes()
    return make


def alias_ann_bits(k):
    # k structs whose annotation lists are 1 shared bit list of
    # ALIAS_WORDS words. The loader's annotation read fails on the bit
    # list and spends nothing.
    def make():
        r = Req(k)
        t = r.m.alloc(ALIAS_WORDS)
        for i in range(k):
            s = r.node(i, 0xB000 + i, "z:S%d" % i, ND_STRUCT)
            r.m.lptr(r.ptr(s, NODE, 2), t, BIT, 64 * ALIAS_WORDS)
        return r.bytes()
    return make


def alias_file_name(k):
    # k file nodes share 1 display name of ALIAS_WORDS words, which the
    # loader reads only to check it.
    def make():
        r = Req(k)
        n = ALIAS_WORDS
        t = r.m.alloc(n)
        r.m.b[8 * t:8 * (t + n) - 1] = b"a" * (8 * n - 1)
        for i, s in enumerate(r.nodes):
            r.m.put_at(s, 0, "Q", 0xB000 + i)
            r.m.lptr(r.ptr(s, NODE, 0), t, BYTE, 8 * n)
        return r.bytes()
    return make


ALIAS_KINDS = ("struct", "comp", "void", "bit", "byte", "two", "four",
               "eight", "ptr", "text", "far")

TAIL_ALIAS = 126
LONG = "n" * 150
HUGE = "n" * 8000


def tail_req(tail, pad):
    # TAIL_ALIAS structs that each copy 1 shared alias byte object, struct
    # z:P whose unread annotation value is an EIGHT list of pad words, then
    # the tail nodes. Each pad word costs 1.6.1 1 word, so the largest pad
    # it loads leaves no traversal limit past the tail, and 1 more fails.
    def make():
        nt = {"enum": 2, "slots": 1, "dup-method": 2, "kind": 2,
              "scope-kind": 2, "group-scope": 2, "ph-kind": 2}[tail]
        r = Req(TAIL_ALIAS + 1 + nt)
        tag = None
        for i in range(TAIL_ALIAS):
            s = r.node(i, 0xB000 + i, "z:S%d" % i, ND_STRUCT)
            at = r.ptr(s, NODE, 2)
            if tag is None:
                (a,) = r.m.comp(at, 1, (1, 2))
                r.m.put_at(a, 0, "Q", 0x5A5A5A5A5A5A5A5A)
                v = r.m.struct(a + 1, VALUE)
                alias_object(r.m, r.ptr(v, VALUE, 0), "byte")
                tag = a - 1
            else:
                r.m.lptr(at, tag, COMP, 3)
        s = r.node(TAIL_ALIAS, 0xBFFF, "z:P", ND_STRUCT)
        (a,) = r.m.comp(r.ptr(s, NODE, 2), 1, (1, 2))
        r.m.put_at(a, 0, "Q", 0x5A5A5A5A5A5A5A5A)
        v = r.m.struct(a + 1, VALUE)
        r.m.lptr(r.ptr(v, VALUE, 0), r.m.alloc(pad), EIGHT, pad)
        i = TAIL_ALIAS + 1
        if tail == "enum":
            # Enum E with 20 enumerants e<k><HUGE>, and struct T with 1
            # field of type E.
            e = r.node(i, 0xC001, "z:E", ND_ENUM)
            for k, ev in enumerate(r.members(e, 20, ENUMERANT)):
                r.m.put_at(ev, 0, "H", k)
                r.m.text(r.ptr(ev, ENUMERANT, 0), "e%d" % k + HUGE)
            t = r.node(i + 1, 0xC002, "z:T", ND_STRUCT)
            r.m.put_at(t, 14, "H", 1)
            (f,) = r.members(t, 1, FIELD)
            r.field_name(f, "e", 0)
            ty = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
            r.m.put_at(ty, 0, "H", TY_ENUM)
            r.m.put_at(ty, 8, "Q", 0xC001)
            r.m.put_at(r.m.struct(r.ptr(f, FIELD, 3), VALUE), 0, "H", TY_ENUM)
        elif tail == "slots":
            # Struct T with 200 Void slot fields.
            t = r.node(i, 0xC002, "z:T", ND_STRUCT)
            for k, f in enumerate(r.members(t, 200, FIELD)):
                r.field_name(f, "f%d" % k, k)
                r.m.struct(r.ptr(f, FIELD, 2), TYPE)
                r.m.struct(r.ptr(f, FIELD, 3), VALUE)
        elif tail == "dup-method":
            # Interface I with 2 methods named m<LONG> that take and
            # return struct z:T.
            r.node(i, 0xC002, "z:T", ND_STRUCT)
            n = r.node(i + 1, 0xC004, "z:I", ND_IFACE)
            for k, m in enumerate(r.members(n, 2, METHOD)):
                r.m.put_at(m, 0, "H", k)
                r.m.text(r.ptr(m, METHOD, 0), "m" + LONG)
                r.m.put_at(m, 8, "Q", 0xC002)
                r.m.put_at(m, 16, "Q", 0xC002)
        elif tail == "group-scope":
            # Struct T with a group field naming C003, then group z:<LONG>
            # whose scope is z:P instead of T.
            t = r.node(i, 0xC002, "z:T", ND_STRUCT)
            (f,) = r.members(t, 1, FIELD)
            r.field_name(f, "g", 0)
            r.m.put_at(f, 8, "H", 1)
            r.m.put_at(f, 16, "Q", 0xC003)
            r.set_group(r.node(i + 1, 0xC003, "z:" + LONG, ND_STRUCT,
                               scope=0xBFFF))
        elif tail == "ph-kind":
            # Struct T whose field type names C001 before it loads, then
            # C001 as enum z:<LONG>.
            t = r.node(i, 0xC002, "z:T", ND_STRUCT)
            r.m.put_at(t, 24, "H", 1)
            (f,) = r.members(t, 1, FIELD)
            r.field_name(f, "s", 0)
            ty = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
            r.m.put_at(ty, 0, "H", TY_STRUCT)
            r.m.put_at(ty, 8, "Q", 0xC001)
            r.m.put_at(r.m.struct(r.ptr(f, FIELD, 3), VALUE), 0, "H",
                       TY_STRUCT)
            r.node(i + 1, 0xC001, "z:" + LONG, ND_ENUM)
        elif tail == "scope-kind":
            # Enum z:<LONG>, then group z:G whose scope id names it.
            r.node(i, 0xC001, "z:" + LONG, ND_ENUM)
            r.set_group(r.node(i + 1, 0xC003, "z:G", ND_STRUCT, scope=0xC001))
        else:
            # Enum z:<LONG>, then struct T with 1 field whose struct type
            # names that enum.
            r.node(i, 0xC001, "z:" + LONG, ND_ENUM)
            t = r.node(i + 1, 0xC002, "z:T", ND_STRUCT)
            r.m.put_at(t, 24, "H", 1)
            (f,) = r.members(t, 1, FIELD)
            r.field_name(f, "s", 0)
            ty = r.m.struct(r.ptr(f, FIELD, 2), TYPE)
            r.m.put_at(ty, 0, "H", TY_STRUCT)
            r.m.put_at(ty, 8, "Q", 0xC001)
            r.m.put_at(r.m.struct(r.ptr(f, FIELD, 3), VALUE), 0, "H",
                       TY_STRUCT)
        return r.bytes()
    return make


BRAND = (0, 1)
SCOPE = (2, 1)
BINDING = (1, 1)
TY_IFACE, TY_ANY = 17, 18


def odd_type(r, t, how):
    # Fill Type struct t. "tag" is a Type kind past anyPointer, "any" an
    # AnyPointer kind past implicitMethodParameter. "<kind>-<ptr>" is a
    # struct, enum or interface type whose brand pointer is the not_struct
    # ptr. "bind-<how>" is a struct type whose brand binds 1 type of how.
    m = r.m
    if how == "tag":
        m.put_at(t, 0, "H", 55)
    elif how == "any":
        m.put_at(t, 0, "H", TY_ANY)
        m.put_at(t, 8, "H", 7)
    elif how.startswith("bind-"):
        m.put_at(t, 0, "H", TY_STRUCT)
        m.put_at(t, 8, "Q", 0x7777)
        bind_brand(r, r.ptr(t, TYPE, 0), how[5:])
    else:
        kind, ptr = how.split("-")
        m.put_at(t, 0, "H", {"enum": TY_ENUM, "struct": TY_STRUCT,
                             "iface": TY_IFACE}[kind])
        m.put_at(t, 8, "Q", 0x7778)
        not_struct(r, r.ptr(t, TYPE, 0), ptr)


PRIMS = ("void", "bool", "int8", "int16", "int32", "int64", "uint8",
         "uint16", "uint32", "uint64", "float32", "float64")


def bind_brand(r, at, how):
    # A brand at pointer word at with 1 scope that binds 1 type of how,
    # or the not_struct how itself.
    if how in ("text", "eight"):
        not_struct(r, at, how)
        return
    b = r.m.struct(at, BRAND)
    (sc,) = r.m.comp(b, 1, SCOPE)
    r.m.put_at(sc, 0, "Q", 0x7777)
    (bd,) = r.m.comp(r.ptr(sc, SCOPE, 0), 1, BINDING)
    r.m.put_at(bd, 0, "H", 1)
    t = r.m.struct(r.ptr(bd, BINDING, 0), TYPE)
    if how in PRIMS:
        r.m.put_at(t, 0, "H", PRIMS.index(how))
    elif how == "data":
        r.m.put_at(t, 0, "H", 13)
    elif how == "enum":
        r.m.put_at(t, 0, "H", TY_ENUM)
        r.m.put_at(t, 8, "Q", 0x7778)
    elif how == "enum-brand":
        r.m.put_at(t, 0, "H", TY_ENUM)
        r.m.put_at(t, 8, "Q", 0x7778)
        r.m.struct(r.ptr(t, TYPE, 0), BRAND)
    elif how == "enum-scopes0":
        r.m.put_at(t, 0, "H", TY_ENUM)
        r.m.put_at(t, 8, "Q", 0x7778)
        r.m.comp(r.m.struct(r.ptr(t, TYPE, 0), BRAND), 0, SCOPE)
    elif how.startswith("enum-bind-"):
        r.m.put_at(t, 0, "H", TY_ENUM)
        r.m.put_at(t, 8, "Q", 0x7778)
        bind_brand(r, r.ptr(t, TYPE, 0), how[10:])
    else:
        odd_type(r, t, how)


def odd_slot(node, how, lists=0, which=0, dwords=1):
    # A field, const or annotation whose type, under lists List levels,
    # is the odd_type how. The value matches the outer type.
    def make():
        r = Req(1)
        if node == ND_STRUCT:
            n = r.node(0, 0x7001, "a:S", ND_STRUCT)
            r.m.put_at(n, 14, "H", dwords)
            r.m.put_at(n, 24, "H", 1)
            (f,) = r.members(n, 1, FIELD)
            r.field_name(f, "x", 0)
            r.m.put_at(f, 8, "H", which)
            tat, vat = r.ptr(f, FIELD, 2), r.ptr(f, FIELD, 3)
        else:
            n = r.node(0, 0x7001, "a:N", node)
            tat = r.ptr(n, NODE, 3)
            vat = r.ptr(n, NODE, 4) if node == ND_CONST else None
        t = r.m.struct(tat, TYPE)
        for _ in range(lists):
            r.m.put_at(t, 0, "H", TY_LIST)
            t = r.m.struct(r.ptr(t, TYPE, 0), TYPE)
        odd_type(r, t, how)
        if vat is not None:
            tw = TY_LIST if lists else struct.unpack_from("<H", r.m.b, 8 * t)[0]
            v = r.m.struct(vat, VALUE)
            r.m.put_at(v, 0, "H", tw if tw <= TY_ANY else 0)
        return r.bytes()
    return make


def iface_brand(where, how):
    # Interface I1 whose superclass brand, or whose 1 method's param or
    # result brand, is the bind_brand how.
    def make():
        r = Req(2)
        r.node(0, 0x7002, "a:I0", ND_IFACE)
        i1 = r.node(1, 0x7003, "a:I1", ND_IFACE)
        if where == "super":
            (sup,) = r.m.comp(r.ptr(i1, NODE, 4), 1, (1, 1))
            r.m.put_at(sup, 0, "Q", 0x7002)
            bind_brand(r, sup + 1, how)
        else:
            (mt,) = r.members(i1, 1, METHOD)
            r.m.text(r.ptr(mt, METHOD, 0), "m")
            r.m.put_at(mt, 8, "Q", 0x7101)
            r.m.put_at(mt, 16, "Q", 0x7102)
            bind_brand(r, r.ptr(mt, METHOD, 2 if where == "param" else 3), how)
        return r.bytes()
    return make


def cap_slot(where):
    # A capability pointer in a node slot the loader does not validate:
    # a nested node name, a parameter name, a method implicit parameter
    # name, an annotation value or brand, a pointer inside an annotation
    # value, or the parameter list of a file node. "then-oob" puts an
    # out-of-bounds list after the capability in the nested node list.
    def cap(at):
        r.m.put(at, 3)

    r = Req(1)
    if where == "implicit-name":
        i = r.node(0, 0x7003, "a:I", ND_IFACE)
        (mt,) = r.members(i, 1, METHOD)
        r.m.text(r.ptr(mt, METHOD, 0), "m")
        r.m.put_at(mt, 8, "Q", 0x7101)
        r.m.put_at(mt, 16, "Q", 0x7102)
        (p,) = r.m.comp(r.ptr(mt, METHOD, 4), 1, (0, 1))
        cap(p)
        return r.bytes()
    if where == "file-params":
        f = r.node(0, 0x7001, "a:F", ND_FILE)
        cap(r.ptr(f, NODE, 5))
        return r.bytes()
    n = r.node(0, 0x7001, "a:S", ND_STRUCT)
    if where in ("nested-name", "then-oob"):
        nn = r.m.comp(r.ptr(n, NODE, 1), 2 if where == "then-oob" else 1, (1, 1))
        r.m.put_at(nn[0], 0, "Q", 0x7009)
        cap(nn[0] + 1)
        if where == "then-oob":
            r.m.lptr(nn[1] + 1, 0x100000, BYTE, 8)
    elif where == "param-name":
        r.m.put_at(n, 36, "B", 1)
        (p,) = r.m.comp(r.ptr(n, NODE, 5), 1, (0, 1))
        cap(p)
    else:
        (a,) = r.m.comp(r.ptr(n, NODE, 2), 1, (1, 2))
        r.m.put_at(a, 0, "Q", 0x7777)
        if where == "ann-value":
            cap(a + 1)
        elif where == "ann-brand":
            cap(a + 2)
        else:
            v = r.m.struct(a + 1, VALUE)
            r.m.put_at(v, 0, "H", 18)
            cap(r.ptr(v, VALUE, 0))
    return r.bytes()


VAL_AT = {"bool": ("B", 2), "int8": ("b", 2), "int16": ("h", 2),
          "int32": ("i", 4), "int64": ("q", 8), "uint8": ("B", 2),
          "uint16": ("H", 2), "uint32": ("I", 4), "uint64": ("Q", 8),
          "enum": ("H", 2)}


def dup_type(r, at, typ):
    # Type typ at pointer word at: a PRIMS name, "text", "data", "any",
    # "list-<typ>", or "<enum|struct|iface>:<id>". Returns the kind.
    t = r.m.struct(at, TYPE)
    if typ.startswith("list-"):
        r.m.put_at(t, 0, "H", TY_LIST)
        dup_type(r, r.ptr(t, TYPE, 0), typ[5:])
        return TY_LIST
    if ":" in typ:
        kind, tid = typ.split(":")
        w = {"enum": TY_ENUM, "struct": TY_STRUCT, "iface": TY_IFACE}[kind]
        r.m.put_at(t, 8, "Q", int(tid, 16))
    else:
        w = (PRIMS + ("text", "data", None, None, None, None, "any")).index(typ)
    r.m.put_at(t, 0, "H", w)
    return w


def dup_struct(r, i, nid, spec):
    # Struct node i from spec: dw, pw, dc and do (discriminant count and
    # offset), np (parameter count), group (scope id) and fields. Each
    # field is (type or "group:<id>", offset, discriminant, default).
    n = r.node(i, nid, spec.get("name", "a:S"), ND_STRUCT,
               scope=spec.get("group", 0))
    r.m.put_at(n, 14, "H", spec.get("dw", 1))
    r.m.put_at(n, 24, "H", spec.get("pw", 1))
    r.m.put_at(n, 30, "H", spec.get("dc", 0))
    r.m.put_at(n, 32, "I", spec.get("do", 0))
    if "group" in spec:
        r.set_group(n)
    if spec.get("np"):
        r.m.put_at(n, 36, "B", 1)
        ps = r.m.comp(r.ptr(n, NODE, 5), spec["np"], (0, 1))
        for k, p in enumerate(ps):
            r.m.text(p, "T%d" % k)
    fs = spec.get("fields", [])
    for k, (f, (typ, off, disc, dv)) in enumerate(
            zip(r.members(n, len(fs), FIELD), fs)):
        r.field_name(f, "f%d" % k, k)
        r.m.put_at(f, 2, "H", 0xFFFF ^ disc)
        if typ.startswith("group:"):
            r.m.put_at(f, 8, "H", 1)
            r.m.put_at(f, 16, "Q", int(typ[6:], 16))
            continue
        r.m.put_at(f, 4, "I", off)
        w = dup_type(r, r.ptr(f, FIELD, 2), typ)
        v = r.m.struct(r.ptr(f, FIELD, 3), VALUE)
        r.m.put_at(v, 0, "H", w)
        kind = typ.split(":")[0]
        if dv and kind in VAL_AT:
            fmt, byte = VAL_AT[kind]
            r.m.put_at(v, byte, fmt, dv)


def dup_iface(r, i, nid, spec):
    # Interface node i from spec: np, supers (ids) and methods, each
    # (param struct id, result struct id).
    n = r.node(i, nid, "a:I", ND_IFACE)
    if spec.get("np"):
        r.m.put_at(n, 36, "B", 1)
        ps = r.m.comp(r.ptr(n, NODE, 5), spec["np"], (0, 1))
        for k, p in enumerate(ps):
            r.m.text(p, "T%d" % k)
    sups = spec.get("supers", [])
    for s, sid in zip(r.m.comp(r.ptr(n, NODE, 4), len(sups), (1, 1)), sups):
        r.m.put_at(s, 0, "Q", sid)
    ms = spec.get("methods", [])
    for k, (mt, (ps, rs)) in enumerate(zip(r.members(n, len(ms), METHOD), ms)):
        r.m.text(r.ptr(mt, METHOD, 0), "m%d" % k)
        r.m.put_at(mt, 0, "H", k)
        r.m.put_at(mt, 8, "Q", ps)
        r.m.put_at(mt, 16, "Q", rs)


def dup_enum(r, i, nid, spec):
    n = r.node(i, nid, "a:E", ND_ENUM)
    if spec.get("np"):
        r.m.put_at(n, 36, "B", 1)
        ps = r.m.comp(r.ptr(n, NODE, 5), spec["np"], (0, 1))
        for k, p in enumerate(ps):
            r.m.text(p, "T%d" % k)
    es = r.members(n, spec.get("n", 1), ENUMERANT)
    for k, e in enumerate(es):
        r.m.put_at(e, 0, "H", k)
        r.m.text(r.ptr(e, ENUMERANT, 0), "e%d" % k)


def dup_node(a, b, kind="struct", extra=()):
    # 2 nodes with id 0x7001 from specs a and b, then the struct specs in
    # extra with ids 0x7011 and up.
    def make():
        r = Req(2 + len(extra))
        mk = {"struct": dup_struct, "iface": dup_iface, "enum": dup_enum}[kind]
        mk(r, 0, 0x7001, a)
        mk(r, 1, 0x7001, b)
        for k, s in enumerate(extra):
            dup_struct(r, 2 + k, 0x7011 + k, s)
        return r.bytes()
    return make


def fld(typ, dv=0, off=0, disc=0xFFFF):
    return (typ, off, disc, dv)


CASES = {
    "ref-group-enum": ref_group_enum,
    "list70-struct-is-enum": deep_list_kind(70),
    "const-list70-struct-is-enum": const_deep_list_kind(70),
    "list-struct-is-enum-near-limit": wide_list_kind_near_limit,
    "fields-void-huge": members_void_huge,
    "fields-ptr-name-no-nul": members_as(ND_STRUCT, PTR, [("abc", False)]),
    # Member names are checked in member order, after the struct checks
    # and the codeOrder of each earlier member, as in 1.6.1.
    "fields-ptr-name-no-nul-disc": members_as(ND_STRUCT, PTR, [("abc", False)],
                                              disc=256),
    "order-field-codeorder": bad_second_name(ND_STRUCT, FIELD, 5),
    "order-struct-disccount": bad_second_name(ND_STRUCT, FIELD, 0, disc=5),
    "order-enumerant-codeorder": bad_second_name(ND_ENUM, ENUMERANT, 5),
    "order-method-codeorder": bad_second_name(ND_IFACE, METHOD, 5),
    "fields-ptr-dup": members_as(ND_STRUCT, PTR, [("a", True), ("a", True)]),
    "fields-ptr-struct": members_as(ND_STRUCT, PTR, [None]),
    "fields-four-dup": members_as(ND_STRUCT, FOUR, [0, 1]),
    "fields-four-codeorder": members_as(ND_STRUCT, FOUR, [5]),
    "enumerants-ptr-name-no-nul": members_as(ND_ENUM, PTR, [("abc", False)]),
    "enumerants-ptr-dup": members_as(ND_ENUM, PTR, [("a", True), ("a", True)]),
    "enumerants-two-dup": members_as(ND_ENUM, TWO, [0, 1]),
    "enumerants-two-codeorder": members_as(ND_ENUM, TWO, [5]),
    "enumerants-ptr-codeorder": members_as(ND_ENUM, PTR, [("a", True), ("b", True)]),
    "methods-ptr-name-no-nul": members_as(ND_IFACE, PTR, [("abc", False)]),
    "methods-ptr-dup": members_as(ND_IFACE, PTR, [("m", True), ("m", True)]),
    "methods-eight-dup": members_as(ND_IFACE, EIGHT, [0, 1]),
    "methods-eight-codeorder": members_as(ND_IFACE, EIGHT, [0x7]),
    "nodes-ptr-struct": nodes_as_pointers([None]),
    "nodes-ptr-name-no-nul": nodes_as_pointers([("f.capnp", False)]),
    "nodes-ptr-files": nodes_as_pointers([("f.capnp", True), ("g.capnp", True)]),
    "field-ann-eight-base64": field_ann(EIGHT),
    "field-ann-ptr-name": field_ann(PTR),
    "enumerant-ann-ptr-name": enumerant_ann_ptr,
    "slot-type-text": slot_ptrs("text", None),
    "slot-type-eight-list": slot_ptrs("eight", None),
    "slot-value-text": slot_ptrs(None, "text"),
    "slot-value-eight-list": slot_ptrs(None, "eight"),
    "text-default-struct": blob_default(12, "struct"),
    "text-default-eight-list": blob_default(12, "eight"),
    "data-default-struct": blob_default(13, "struct"),
    "data-default-eight-list": blob_default(13, "eight"),
    "ann-type-text": ann_type("text"),
    "ann-type-eight-list": ann_type("eight"),
    "field-list-elem-text": list_elem("text", ND_STRUCT),
    "field-list-elem-eight-list": list_elem("eight", ND_STRUCT),
    "field-unknown-which-list-elem-eight-list": list_elem("eight", ND_STRUCT, 0x3900),
    "field-unknown-which-offset": unknown_which_offset(),
    "const-list-elem-text": list_elem("text", ND_CONST),
    "super-list-elem-text": super_list_elem("text"),
    "super-list-elem-eight-list": super_list_elem("eight"),
    "super-list-elem-null": super_list_elem(None),
    "json-field-anns-struct": json_ann(field=("struct",)),
    "json-field-anns-bit": json_ann(field=("bit",)),
    "json-field-name-valtext": json_ann(field=("comp", JSON_NAME, "valtext")),
    "json-field-name-ptr0struct": json_ann(field=("comp", JSON_NAME, "ptr0struct")),
    "json-field-flatten-ptr0text": json_ann(field=("comp", JSON_FLATTEN, "ptr0text"), flat=True),
    "json-field-flatten-void": json_ann(field=("comp", JSON_FLATTEN, "prefix"), flat=True),
    # JsonCodec checks the field type of these annotations at each call.
    "json-field-disc-data": json_ann(field=("comp", JSON_DISC, None)),
    "json-field-base64-struct": json_ann(field=("comp", JSON_BASE64, None), flat=True),
    "json-field-hex-struct": json_ann(field=("comp", JSON_HEX, None), flat=True),
    "json-node-anns-struct": json_ann(node=("struct",)),
    "json-node-disc-optname-struct": json_ann(node=("comp", JSON_DISC, "optname-struct")),
    # The size walk of the load rejects this name before the options are read.
    "json-node-disc-optname-oob": json_ann(node=("comp", JSON_DISC, "optname-oob")),
    "json-enumerant-anns-struct": json_ann(enumerant=("struct",)),
    "json-enumerant-name-valtext": json_ann(enumerant=("comp", JSON_NAME, "valtext")),
    "json-enumerant-name-null": json_ann(enumerant=("comp", JSON_NAME, None)),
    "generic-list-chain": generic_list_chain(3, 250),
    # 1.6.1 builds the dependencies of a validated node and stops on a
    # Type or AnyPointer kind it does not know. An annotation has none,
    # and a field past group has neither type nor dependency.
    "dep-field-tag": odd_slot(ND_STRUCT, "tag"),
    "dep-field-list-tag": odd_slot(ND_STRUCT, "tag", lists=1),
    "dep-field-any-kind": odd_slot(ND_STRUCT, "any"),
    "dep-field-bind-tag": odd_slot(ND_STRUCT, "bind-tag"),
    "dep-field-which2-tag": odd_slot(ND_STRUCT, "tag", which=2),
    "dep-const-list-tag": odd_slot(ND_CONST, "tag", lists=1),
    "dep-const-bind-any": odd_slot(ND_CONST, "bind-any"),
    "dep-ann-tag": odd_slot(ND_ANN, "tag"),
    "dep-super-bind-tag": iface_brand("super", "tag"),
    "dep-param-bind-any": iface_brand("param", "any"),
    "dep-result-bind-tag": iface_brand("result", "tag"),
    # validate(Type) reads the brand of a struct, enum or interface type.
    "brand-field-enum-eight-list": odd_slot(ND_STRUCT, "enum-eight"),
    "brand-field-list-struct-text": odd_slot(ND_STRUCT, "struct-text", lists=1),
    "brand-field-bind-enum-eight-list": odd_slot(ND_STRUCT, "bind-enum-eight"),
    "brand-const-iface-text": odd_slot(ND_CONST, "iface-text"),
    "brand-ann-enum-text": odd_slot(ND_ANN, "enum-text"),
    "brand-ann-list-bind-struct-eight-list": odd_slot(ND_ANN, "bind-struct-eight", lists=1),
    "brand-param-text": iface_brand("param", "text"),
    "brand-result-eight-list": iface_brand("result", "eight"),
    "brand-param-bind-enum-text": iface_brand("param", "enum-text"),
    # Listed in load-161-gaps.tsv.
    "brand-field-enum-eight-list-offset": odd_slot(ND_STRUCT, "enum-eight", dwords=0),
    "brand-result-bind-int32": iface_brand("result", "int32"),
    # A non-pointer type bound to a generic parameter. 1.6.1 prints the
    # bound type after the check.
    "bind-field-void": odd_slot(ND_STRUCT, "bind-void"),
    "bind-field-float64": odd_slot(ND_STRUCT, "bind-float64"),
    "bind-field-enum": odd_slot(ND_STRUCT, "bind-enum"),
    "bind-const-list-uint16": odd_slot(ND_CONST, "bind-uint16", lists=1),
    "bind-ann-bool": odd_slot(ND_ANN, "bind-bool"),
    "bind-super-int8": iface_brand("super", "int8"),
    "bind-param-enum": iface_brand("param", "enum"),
    "bind-param-enum-brand": iface_brand("param", "enum-brand"),
    "bind-param-enum-scopes0": iface_brand("param", "enum-scopes0"),
    "bind-field-enum-bind-int16": odd_slot(ND_STRUCT, "bind-enum-bind-int16"),
    "bind-field-enum-bind-text": odd_slot(ND_STRUCT, "bind-enum-bind-text"),
    # Listed in load-161-gaps.tsv.
    "bind-field-enum-bind-data": odd_slot(ND_STRUCT, "bind-enum-bind-data"),
    # The node copy in 1.6.1 rejects a capability pointer anywhere in a
    # node, after totalSize has passed every pointer.
    "cap-nested-name": lambda: cap_slot("nested-name"),
    "cap-param-name": lambda: cap_slot("param-name"),
    "cap-implicit-name": lambda: cap_slot("implicit-name"),
    "cap-ann-value": lambda: cap_slot("ann-value"),
    "cap-ann-brand": lambda: cap_slot("ann-brand"),
    "cap-ann-value-ptr": lambda: cap_slot("ann-value-ptr"),
    "cap-file-params": lambda: cap_slot("file-params"),
    "cap-then-oob": lambda: cap_slot("then-oob"),
    # 2 nodes with 1 id. 1.6.1 keeps the first unless the second is newer
    # and fails when the 2 are not compatible.
    "dup-same": dup_node({"fields": [fld("int32")]}, {"fields": [fld("int32")]}),
    "dup-newer": dup_node({"fields": [fld("int32")]},
                          {"fields": [fld("int32"), fld("int32", off=1)]}),
    "dup-older": dup_node({"fields": [fld("int32"), fld("int32", off=1)]},
                          {"fields": [fld("int32")]}),
    "dup-type-changed": dup_node({"fields": [fld("int32")]},
                                 {"fields": [fld("int64")]}),
    "dup-mixed": dup_node({"dw": 1, "pw": 1, "fields": [fld("int32")]},
                          {"dw": 2, "pw": 0, "fields": [fld("int32")]}),
    "dup-params-mixed": dup_node({"fields": [fld("int32"), fld("int32", off=1)]},
                                 {"np": 1, "fields": [fld("int32")]}),
    "dup-disc-pos": dup_node(
        {"dc": 2, "do": 2, "fields": [fld("int32", disc=0), fld("int32", disc=1)]},
        {"dc": 2, "do": 3, "fields": [fld("int32", disc=0), fld("int32", disc=1)]}),
    "dup-field-disc": dup_node(
        {"dc": 2, "do": 2, "fields": [fld("int32", disc=0), fld("int32", disc=1)]},
        {"dc": 2, "do": 2, "fields": [fld("int32", disc=1), fld("int32", disc=0)]}),
    "dup-field-to-union": dup_node(
        {"fields": [fld("int32")]},
        {"dc": 2, "do": 2, "fields": [fld("int32", disc=0), fld("int32", disc=1)]}),
    "dup-field-pos": dup_node({"fields": [fld("int32")]},
                              {"fields": [fld("int32", off=1)]}),
    "dup-default": dup_node({"fields": [fld("int32", 1)]},
                            {"fields": [fld("int32", 2)]}),
    "dup-default-bool": dup_node({"fields": [fld("bool", 1)]},
                                 {"fields": [fld("bool", 0)]}),
    "dup-enum-type": dup_node({"fields": [fld("enum:7011")]},
                              {"fields": [fld("enum:7012")]}),
    "dup-struct-type": dup_node({"fields": [fld("struct:7011")]},
                                {"fields": [fld("struct:7012")]}),
    "dup-iface-type": dup_node({"fields": [fld("iface:7011")]},
                               {"fields": [fld("iface:7012")]}),
    "dup-list-type": dup_node({"fields": [fld("list-int32")]},
                              {"fields": [fld("list-int64")]}),
    "dup-text-to-data": dup_node({"fields": [fld("text")]},
                                 {"fields": [fld("data")]}),
    "dup-data-to-text": dup_node({"fields": [fld("data")]},
                                 {"fields": [fld("text")]}),
    "dup-bytes-to-data": dup_node({"fields": [fld("list-uint8")]},
                                  {"fields": [fld("data")]}),
    "dup-text-to-any": dup_node({"fields": [fld("text")]},
                                {"fields": [fld("any")]}),
    "dup-int-to-any": dup_node({"fields": [fld("int32")]},
                               {"fields": [fld("any")]}),
    "dup-text-to-data-older": dup_node(
        {"fields": [fld("text"), fld("int32")]},
        {"fields": [fld("data")]}),
    "dup-group-id": dup_node({"fields": [fld("group:7011")]},
                             {"fields": [fld("group:7012")]}),
    "dup-group-to-slot": dup_node({"fields": [fld("group:7011")]},
                                  {"fields": [fld("int32")]}),
    "dup-list-to-struct": dup_node({"fields": [fld("list-int32")]},
                                   {"fields": [fld("list-struct:7011")]}),
    "dup-group-scope": dup_node({"group": 0x7011, "fields": [fld("int32")]},
                                {"group": 0x7012, "fields": [fld("int32")]}),
    "dup-to-group": dup_node({"fields": [fld("int32")]},
                             {"group": 0x7011, "fields": [fld("int32")]}),
    "dup-enum-newer": dup_node({"n": 1}, {"n": 2}, kind="enum"),
    "dup-enum-mixed": dup_node({"n": 2}, {"n": 1, "np": 1}, kind="enum"),
    "dup-iface-params": dup_node({"methods": [(0x7011, 0x7012)]},
                                 {"methods": [(0x7013, 0x7012)]}, kind="iface"),
    "dup-iface-results": dup_node({"methods": [(0x7011, 0x7012)]},
                                  {"methods": [(0x7011, 0x7013)]}, kind="iface"),
    "dup-iface-mixed": dup_node({"methods": [(0x7011, 0x7012)] * 2},
                                {"supers": [0x7021],
                                 "methods": [(0x7011, 0x7012)]}, kind="iface"),
    "dup-iface-supers": dup_node({"supers": [0x7021, 0x7023]},
                                 {"supers": [0x7022]}, kind="iface"),
}


# Too large to keep in the tree. test_dyn.sh writes them with --write.
LARGE = {
    # The JSON walk reads about 8.6 million types to reach level 262,
    # where the binding passes 65535 lists. The pad raises the walk
    # budget past that.
    "generic-list-chain-wrap": generic_list_chain(263, 250, pad=9000000),
    # 1.6.1 loads each of these. A duplicate name check that read every
    # earlier name on the counter spent the traversal limit on them.
    "many-fields": many_members(ND_STRUCT, 8000),
    "many-enumerants": many_members(ND_ENUM, 8000),
    "many-methods": many_members(ND_IFACE, 4000),
    # 1.6.1 finds a node by id in a map and loads each of these in under
    # 4 seconds. A scan per lookup took 166 seconds on the groups request.
    "many-groups": many_nodes("groups", 64000),
    "many-consts": many_nodes("consts", 64000),
    "many-structs": many_nodes("structs", 64000),
    "many-after-orphan": many_nodes("orphan", 256000),
    "many-disc-groups": many_nodes("disc-groups", 40000),
    "many-groups-40000": many_nodes("groups", 40000),
    "pending-groups-dup": pending_groups(25000, True),
    "pending-groups-plain": pending_groups(25000, False),
    # 1.6.1 loads the first and fails the second on the traversal limit.
    "ann-alias-json-3964": ann_alias(3964, 300),
    "ann-alias-json-3965": ann_alias(3965, 300),
    # 1.6.1 loads each of these in time linear in its size. Each hostile
    # request is built against an unseeded index hash.
    "flood-ids": flood_ids(16000, True),
    "plain-ids": flood_ids(16000, False),
    "flood-names": flood_names(8000, True),
    "plain-names": flood_names(8000, False),
}
# 1.6.1 loads 127 nodes of each and fails 128 on the traversal limit.
for _k in (127, 128):
    for _kind in ALIAS_KINDS:
        LARGE["alias-%s-%d" % (_kind, _k)] = alias_ann_value(_kind, _k)
    LARGE["alias-ann-bits-%d" % _k] = alias_ann_bits(_k)
    LARGE["alias-file-name-%d" % _k] = alias_file_name(_k)
# The largest pad at which 1.6.1 loads the tail or gives its own error.
# Each tail-<name>-over request has 1 more pad word and fails on the
# traversal limit.
TAIL_PAD = {"enum": 109941, "slots": 127038, "dup-method": 129983,
            "kind": 130003, "scope-kind": 130009, "group-scope": 130010,
            "ph-kind": 130003}
for _t, _p in TAIL_PAD.items():
    LARGE["tail-%s" % _t] = tail_req(_t, _p)
    LARGE["tail-%s-over" % _t] = tail_req(_t, _p + 1)
# 1.6.1 still fails the copy of the group node 8 pad words past the limit.
LARGE["tail-group-scope-over8"] = tail_req("group-scope", 130018)


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--write":
        with open(sys.argv[3], "wb") as f:
            f.write(LARGE[sys.argv[2]]())
        return 0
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
