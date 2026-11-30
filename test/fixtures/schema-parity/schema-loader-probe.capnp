# Probe request: capnp 1.4.0 compile of this file, file node omitted, display name probe.capnp:<name>, prefix 12, implicit ordinals, empty preferredListEncoding, then the mutation. SchemaLoader checks follow schema-loader.c++.
# file omitted, valid Node::FILE.
# 0x1001 WideParent counts 0; requireStructSize raises dataWordCount to 1. 0x1002 WideParent.g group scope 0x1001 dw 1 pw 0 field x :UInt64.
# 0x2001 PtrParent counts 0; requireStructSize raises pointerCount to 1. 0x2002 PtrParent.g group scope 0x2001 dw 0 pw 1 field t :Text.
# 0x3001 NotIface empty struct, id 12289. 0x3002 BadIface superclass rewritten from GoodIface to 0x3001. validateTypeId(id, INTERFACE) fails: which() is STRUCT (1), expectedKind is INTERFACE (3). Display name probe.capnp:NotIface. 0x3003 GoodIface no superclass, not rejected.
# 0x4001 Keep dataWordCount 1, field x :UInt32.
# 0x5001 NestOuter counts stay 0 because mid loads with counts 0. 0x5002 NestOuter.mid group scope 0x5001 counts 0; inner raises dataWordCount to 1 and does not raise NestOuter. 0x5003 NestOuter.mid.inner group scope 0x5002 dw 1 pw 0 field x :UInt64.
# 0x6001 DataPtr dw 1 pw 0 field a :UInt64; the group raises pointerCount to 1. 0x6002 DataPtr.g group scope 0x6001 dw 0 pw 1 field t :Text.
# 0x7001 Sib counts 0; g1 raises dataWordCount to 1, then g2 raises pointerCount to 1. 0x7002 Sib.g1 group scope 0x7001 dw 1 pw 0 field x :UInt64. 0x7003 Sib.g2 group scope 0x7001 dw 0 pw 1 field t :Text.
# 0x8001 GUnion dw 1 pw 0 discriminantCount 2 discriminantOffset 0; the group raises pointerCount to 1. 0x8002 GUnion.g group scope 0x8001 dw 0 pw 1 field t :Text discriminantValue 1. Other arm is Void discriminantValue 0.
# 0x9001 Deep counts stay 0. 0x9002 Deep.mid group scope 0x9001 counts 0; inner raises dataWordCount 1 and pointerCount 1 and does not raise Deep. 0x9003 Deep.mid.inner group scope 0x9002 dw 1 pw 1 fields x :UInt64 and t :Text.
# 0xA001 Hold dw 0 pw 1 field items :List(Sib) element type id 0x7001.
@0xc4d18a27e5b0639f;

struct WideParent {
  g :group {
    x @0 :UInt64;
  }
}

struct PtrParent {
  g :group {
    t @0 :Text;
  }
}

struct NotIface {
}

interface GoodIface {
}

interface BadIface extends(GoodIface) {
}

struct Keep {
  x @0 :UInt32;
}

struct NestOuter {
  mid :group {
    inner :group {
      x @0 :UInt64;
    }
  }
}

struct DataPtr {
  a @0 :UInt64;
  g :group {
    t @1 :Text;
  }
}

struct Sib {
  g1 :group {
    x @0 :UInt64;
  }
  g2 :group {
    t @1 :Text;
  }
}

struct GUnion {
  union {
    n @0 :Void;
    g :group {
      t @1 :Text;
    }
  }
}

struct Deep {
  mid :group {
    inner :group {
      x @0 :UInt64;
      t @1 :Text;
    }
  }
}

struct Hold {
  items @0 :List(Sib);
}
