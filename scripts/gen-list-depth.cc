/* SPDX-License-Identifier: MIT */
/* Cap'n Proto 1.4.0 nesting on the list shapes in test/test_list_depth.c.
 * scripts/gen-list-depth.sh generates the table from this file. Columns are
 * AnyStruct::canonicalize (setRoot of an AnyPointer when the root is not
 * a struct), setRoot of that struct, setRoot of the root AnyPointer, and
 * the element read. A bit list element is getStructElement. The data
 * pointer is byte index/8 and the section is one bit, so field 0 is the
 * low bit of that byte. stdout is `row`, `brow`, `srow`, `nrow`, and
 * `crow` lines, `krow` lines, `zrow` lines, and `drow` lines. `crow` is
 * the canonical copy and the setRoot copy of a struct view over a
 * primitive element. `krow` is the canonical copy and the setRoot copy
 * of a composite element that holds capability index 4. `zrow` is
 * setRoot of a composite list root that ends in a zero data word.
 * `drow` is List(Data) element 0 of a composite list at depth 2. */
#include "depth-probe.capnp.h"

#include <capnp/any.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <kj/exception.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using capnp::word;

// Encode the fixture independently of the C reader under test.
static void put_word(word& out, uint64_t value) {
  auto bytes = reinterpret_cast<unsigned char*>(&out);
  for (size_t i = 0; i < sizeof(word); i++)
    bytes[i] = static_cast<unsigned char>(value >> (8 * i));
}

static uint64_t read_bytes(const void* data, size_t n = sizeof(word)) {
  auto bytes = static_cast<const unsigned char*>(data);
  uint64_t value = 0;
  for (size_t i = 0; i < n; i++)
    value |= static_cast<uint64_t>(bytes[i]) << (8 * i);
  return value;
}

static uint64_t make_struct(int32_t off, uint16_t dw, uint16_t pw) {
  uint64_t w = (uint64_t)((uint32_t)off & 0x3fffffffu) << 2;
  w |= (uint64_t)dw << 32;
  w |= (uint64_t)pw << 48;
  return w;
}

static uint64_t make_list(int32_t off, int esize, uint32_t count) {
  uint64_t w = 1ull | ((uint64_t)((uint32_t)off & 0x3fffffffu) << 2);
  w |= ((uint64_t)(esize & 7) << 32);
  w |= ((uint64_t)(count & 0x1fffffffu) << 35);
  return w;
}

static uint64_t make_cap(uint32_t index) {
  return 3ull | ((uint64_t)index << 32);
}

static uint64_t make_far(int two, uint32_t off, uint32_t seg) {
  uint64_t w = 2ull;
  if (two)
    w |= 4ull;
  w |= ((uint64_t)(off & 0x1fffffffu) << 3);
  w |= ((uint64_t)seg << 32);
  return w;
}

enum {
  SZ_VOID = 0,
  SZ_BIT = 1,
  SZ_BYTE = 2,
  SZ_TWO = 3,
  SZ_FOUR = 4,
  SZ_EIGHT = 5,
  SZ_PTR = 6,
  SZ_COMP = 7
};

struct Msg {
  std::vector<std::vector<uint64_t>> segs;
};

static int classify(const kj::Exception& e) {
  std::string s(e.getDescription().cStr());
  if (s.find("deeply-nested") != std::string::npos ||
      s.find("nestingLimit") != std::string::npos)
    return 3;
  if (s.find("traversal") != std::string::npos)
    return 4;
  /* "expected boundsCheck" is the 1.4.0 bounds error. */
  if (s.find("bounds") != std::string::npos || s.find("out-of-bounds") != std::string::npos)
    return 1;
  if (s.find("capability") != std::string::npos)
    return 2;
  if (s.find("mismatch") != std::string::npos || s.find("expected") != std::string::npos)
    return 2;
  fprintf(stderr, "OTHER: %s\n", s.c_str());
  return 9;
}

struct View {
  std::vector<std::vector<word>> store;
  std::vector<kj::ArrayPtr<const word>> ptrs;
};

static View view_of(const Msg& m) {
  View v;
  for (auto& s : m.segs) {
    std::vector<word> w(s.size());
    for (size_t i = 0; i < s.size(); i++)
      put_word(w[i], s[i]);
    v.store.push_back(std::move(w));
  }
  for (auto& s : v.store)
    v.ptrs.push_back(kj::arrayPtr(s.data(), s.size()));
  return v;
}

static capnp::ReaderOptions opts_for(int depth) {
  capnp::ReaderOptions o;
  o.nestingLimit = depth;
  o.traversalLimitInWords = 8 * 1024 * 1024;
  return o;
}

template <typename F>
static int attempt(F&& fn) {
  try {
    fn();
    return 0;
  } catch (const kj::Exception& e) {
    return classify(e);
  }
}

static kj::ArrayPtr<const kj::ArrayPtr<const word>> segs_of(View& v) {
  return kj::arrayPtr(v.ptrs.data(), v.ptrs.size());
}

static capnp::List<capnp::AnyStruct>::Reader
as_structs(capnp::AnyPointer::Reader p) {
  return p.getAs<capnp::AnyList>().as<capnp::List<capnp::AnyStruct>>();
}

static capnp::List<capnp::AnyPointer>::Reader
as_ptrs(capnp::AnyPointer::Reader p) {
  return p.getAs<capnp::AnyList>().as<capnp::List<capnp::AnyPointer>>();
}

static int canon_struct(const Msg& m, int depth) {
  return attempt([&] {
    auto v = view_of(m);
    capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(depth));
    auto root = r.getRoot<capnp::AnyStruct>();
    (void)root.canonicalize();
  });
}

static int copy_anyptr(const Msg& m, int depth) {
  return attempt([&] {
    auto v = view_of(m);
    capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(depth));
    auto root = r.getRoot<capnp::AnyPointer>();
    capnp::MallocMessageBuilder b;
    b.setRoot(root);
  });
}

static int copy_struct(const Msg& m, int depth) {
  return attempt([&] {
    auto v = view_of(m);
    capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(depth));
    auto root = r.getRoot<capnp::AnyStruct>();
    capnp::MallocMessageBuilder b;
    b.setRoot(root);
  });
}

static uint64_t data0(capnp::AnyStruct::Reader s) {
  auto d = s.getDataSection();
  return d.size() >= 8 ? read_bytes(d.begin()) : 0;
}

using Getter = int (*)(capnp::MessageReader&);

static int get_data_comp(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  if (data0(el) != 1)
    return 9;
  return 0;
}

static int get_struct_at(capnp::MessageReader& r, int index) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  /* operator[] requires index < size() through KJ_IREQUIRE, which only
   * KJ_DEBUG builds keep. A release build reads past the list instead.
   * The C reader keeps the check, so it is made here before nesting. */
  KJ_REQUIRE((unsigned)index < list.size(), "index out-of-bounds");
  auto el = list[index];
  (void)el.getDataSection().size();
  return 0;
}

static int get_struct0(capnp::MessageReader& r) { return get_struct_at(r, 0); }

static int get_index1(capnp::MessageReader& r) { return get_struct_at(r, 1); }

static int get_zero_elem(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  if (el.getDataSection().size() != 0 || el.getPointerSection().size() != 0)
    return 9;
  return 0;
}

static int get_null_ptr(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  if (!el.getPointerSection()[0].isNull())
    return 9;
  return 0;
}

static int get_nest_comp(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto outer = as_structs(root.getPointerSection()[0]);
  auto el = outer[0];
  auto inner = as_structs(el.getPointerSection()[0]);
  if (data0(inner[0]) != 1)
    return 9;
  return 0;
}

static int get_ptr_struct(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_ptrs(root.getPointerSection()[0]);
  auto el = list[0].getAs<capnp::AnyStruct>();
  if (data0(el) != 7)
    return 9;
  return 0;
}

static int get_ptr_struct_up(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  auto child = el.getPointerSection()[0].getAs<capnp::AnyStruct>();
  if (data0(child) != 7)
    return 9;
  return 0;
}

static int get_ptr_comp(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_ptrs(root.getPointerSection()[0]);
  auto inner = as_structs(list[0]);
  if (data0(inner[0]) != 9)
    return 9;
  return 0;
}

static int get_ptr_bytes(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_ptrs(root.getPointerSection()[0]);
  auto bytes = list[0].getAs<capnp::Data>();
  if (bytes.size() != 2 || bytes[0] != 'A')
    return 9;
  return 0;
}

static int get_nest_struct(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  auto child = el.getPointerSection()[0].getAs<capnp::AnyStruct>();
  if (data0(child) != 4)
    return 9;
  return 0;
}

static int get_text_comp(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  auto t = el.getPointerSection()[0].getAs<capnp::Text>();
  if (t.size() != 2 || std::string(t.cStr()) != "hi")
    return 9;
  return 0;
}

static int get_u64_up(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  if (data0(el) != 42)
    return 9;
  return 0;
}

static int get_void_up(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  (void)el.getDataSection().size();
  return 0;
}

static int get_byte_up(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  auto d = el.getDataSection();
  if (d.size() < 1 || d[0] != 0x41)
    return 9;
  return 0;
}

static int get_two_up(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto d = list[0].getDataSection();
  if (d.size() < 2 || d[0] != 0x34 || d[1] != 0x12)
    return 9;
  return 0;
}

static int get_four_up(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto d = list[0].getDataSection();
  if (d.size() < 4 || d[0] != 0x78 || d[1] != 0x56 || d[2] != 0x34 ||
      d[3] != 0x12)
    return 9;
  return 0;
}

static int get_list_root(capnp::MessageReader& r) {
  auto list = r.getRoot<capnp::AnyList>().as<capnp::List<capnp::AnyStruct>>();
  if (data0(list[0]) != 1)
    return 9;
  return 0;
}

static int get_byte_root(capnp::MessageReader& r) {
  auto t = r.getRoot<capnp::Text>();
  if (t.size() != 2 || std::string(t.cStr()) != "hi")
    return 9;
  return 0;
}

static int get_oob_data(capnp::MessageReader& r) {
  auto d = r.getRoot<capnp::Data>();
  (void)d.size();
  return 0;
}

static int get_cap_list(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = root.getPointerSection()[0].getAs<capnp::AnyList>();
  if (list.size() != 1)
    return 9;
  return 0;
}

static int get_data_root(capnp::MessageReader& r) {
  auto d = r.getRoot<capnp::Data>();
  if (d.size() != 2 || d[0] != 'A' || d[1] != 'B')
    return 9;
  return 0;
}

static int get_u16_root(capnp::MessageReader& r) {
  auto list = r.getRoot<capnp::List<uint16_t>>();
  if (list.size() != 1 || list[0] != 0x1234)
    return 9;
  return 0;
}

static int get_u32_root(capnp::MessageReader& r) {
  auto list = r.getRoot<capnp::List<uint32_t>>();
  if (list.size() != 1 || list[0] != 0x12345678u)
    return 9;
  return 0;
}

static int get_u64_root(capnp::MessageReader& r) {
  auto list = r.getRoot<capnp::List<uint64_t>>();
  if (list.size() != 1 || list[0] != 42)
    return 9;
  return 0;
}

static int get_bit_root(capnp::MessageReader& r) {
  auto list = r.getRoot<capnp::List<bool>>();
  if (list.size() != 1 || list[0] != true)
    return 9;
  return 0;
}

static int get_void_root(capnp::MessageReader& r) {
  auto list = r.getRoot<capnp::List<capnp::Void>>();
  if (list.size() != 1)
    return 9;
  return 0;
}

static int get_ptr_root(capnp::MessageReader& r) {
  auto list = r.getRoot<capnp::AnyPointer>().getAs<capnp::AnyList>().as<capnp::List<capnp::AnyPointer>>();
  auto el = list[0].getAs<capnp::AnyStruct>();
  if (data0(el) != 7)
    return 9;
  return 0;
}

/* List<Text> on a composite upgrade uses getPointerElement. */
static int get_list_text(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = root.getPointerSection()[0].getAs<capnp::List<capnp::Text>>();
  auto t = list[0];
  if (t.size() != 2 || std::string(t.cStr()) != "hi")
    return 9;
  return 0;
}

static int get_list_data(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = root.getPointerSection()[0].getAs<capnp::List<capnp::Data>>();
  auto d = list[0];
  if (d.size() != 2 || d[0] != 'A' || d[1] != 'B')
    return 9;
  return 0;
}

static int get_list_u8s(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list =
      root.getPointerSection()[0].getAs<capnp::List<capnp::List<uint8_t>>>();
  auto inner = list[0];
  if (inner.size() != 1 || inner[0] != 0x41)
    return 9;
  return 0;
}

static int get_list_any(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = root.getPointerSection()[0].getAs<capnp::AnyList>().as<capnp::List<capnp::AnyPointer>>();
  auto el = list[0].getAs<capnp::AnyStruct>();
  if (data0(el) != 7)
    return 9;
  return 0;
}

static int get_list_list_struct(capnp::MessageReader& r) {
  auto root = r.getRoot<capnp::AnyStruct>();
  auto outer =
      root.getPointerSection()[0].getAs<capnp::AnyList>().as<capnp::List<capnp::AnyPointer>>();
  auto inner = outer[0].getAs<capnp::AnyList>().as<capnp::List<capnp::AnyStruct>>();
  if (data0(inner[0]) != 1)
    return 9;
  return 0;
}

static int get_elem_only(capnp::MessageReader& r) {
  /* Land the composite element and stop. Do not follow its child. */
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[0];
  if (el.getPointerSection().size() != 1)
    return 9;
  return 0;
}

struct Shape {
  const char* name;
  Msg msg;
  Getter get;
  int struct_root; /* 1: canon is AnyStruct::canonicalize */
};

static std::vector<uint64_t> bit_words(uint32_t count, uint64_t p0) {
  std::vector<uint64_t> w;
  w.push_back(make_struct(0, 0, 1));
  w.push_back(make_list(0, SZ_BIT, count));
  w.push_back(p0);
  return w;
}

/* Field 0 of getStructElement. The section is one bit at byte index/8,
 * so this is the low bit of that byte, for every index in the byte. */
static int bit_field(const Msg& m, uint32_t index) {
  auto v = view_of(m);
  capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(3));
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  auto el = list[index].as<DepthProbe>();
  return el.getB0() ? 1 : 0;
}

/* call 0 is the list pointer read, call 1 is getStructElement, and
 * call 2 is the bool. value is the error code for call 0 and call 1,
 * and the bool for call 2. */
static void emit_brow(int depth, uint32_t count, uint32_t index, int field,
                      int dflt, uint64_t p0, int call, int value) {
  printf("brow %d %u %u %d %d %llu %d %d\n", depth, count, index, field, dflt,
         (unsigned long long)p0, call, value);
}

static int bit_case(const Msg& m, int depth, uint32_t index, int* call,
                    int* value) {
  auto v = view_of(m);
  capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(depth));
  auto root = r.getRoot<capnp::AnyStruct>();
  auto p = root.getPointerSection()[0];
  int rc = attempt([&] { (void)p.getAs<capnp::AnyList>(); });
  if (rc) {
    *call = 0;
    *value = rc;
    return 0;
  }
  rc = attempt([&] {
    auto list = as_structs(p);
    auto el = list[index].as<DepthProbe>();
    (void)el.getB0();
  });
  if (rc) {
    *call = 1;
    *value = rc;
    return 0;
  }
  auto el = as_structs(p)[index].as<DepthProbe>();
  *call = 2;
  *value = el.getB0() ? 1 : 0;
  return 0;
}

static int emit_bits(void) {
  auto one = bit_words(1, 1);
  if (one.size() != 3 || one[0] != 0x0001000000000000ull ||
      one[1] != 0x0000000900000001ull || one[2] != 1ull) {
    fprintf(stderr, "one-element bit words\n");
    return 1;
  }
  auto sixteen = bit_words(16, 0x100);
  if (sixteen.size() != 3 || sixteen[1] != 0x0000008100000001ull ||
      sixteen[2] != 0x100ull) {
    fprintf(stderr, "sixteen-element bit words\n");
    return 1;
  }
  try {
    Msg m;
    m.segs.push_back(one);
    if (bit_field(m, 0) != 1) {
      fprintf(stderr, "one-element low bit\n");
      return 1;
    }
    m.segs.clear();
    m.segs.push_back(sixteen);
    if (bit_field(m, 8) != 1) {
      fprintf(stderr, "index 8 payload 0x100\n");
      return 1;
    }
    m.segs.clear();
    m.segs.push_back(bit_words(16, 1));
    if (bit_field(m, 1) != 1) {
      fprintf(stderr, "index 1 payload 1\n");
      return 1;
    }
    m.segs.clear();
    m.segs.push_back(bit_words(16, 2));
    if (bit_field(m, 1) != 0) {
      fprintf(stderr, "index 1 payload 2\n");
      return 1;
    }
  } catch (const kj::Exception& e) {
    fprintf(stderr, "bit sanity: %s\n", e.getDescription().cStr());
    return 1;
  }

  try {
    for (int depth = 1; depth <= 4; depth++) {
      for (uint64_t pay : {0ull, 1ull}) {
        Msg m;
        int call = 0, value = 0;
        m.segs.push_back(bit_words(1, pay));
        if (bit_case(m, depth, 0, &call, &value))
          return 1;
        if (depth <= 2 && (call != depth - 1 || value != 3)) {
          fprintf(stderr, "one-element depth %d call %d value %d\n", depth, call,
                  value);
          return 1;
        }
        if (depth >= 3 && (call != 2 || value != (pay ? 1 : 0))) {
          fprintf(stderr, "one-element depth %d pay %llu value %d\n", depth,
                  (unsigned long long)pay, value);
          return 1;
        }
        for (int dflt = 0; dflt < 2; dflt++)
          emit_brow(depth, 1, 0, 0, dflt, pay, call, value);
      }
    }
    static const uint64_t patterns[] = {0x0000ull, 0xffffull, 0x00ffull,
                                        0xff00ull, 0x5555ull, 0xaaaaull};
    for (uint64_t pay : patterns) {
      Msg m;
      m.segs.push_back(bit_words(16, pay));
      for (uint32_t i = 0; i < 16; i++) {
        int call = 0, value = 0;
        int low = (int)((pay >> ((i / 8u) * 8u)) & 1ull);
        if (bit_case(m, 3, i, &call, &value))
          return 1;
        if (call != 2 || value != low) {
          fprintf(stderr, "16-element pattern %llu index %u value %d\n",
                  (unsigned long long)pay, i, value);
          return 1;
        }
        /* Indices in one byte share the low bit. Keep 0 and 1 in each
         * of the two bytes so a bit-index read and a byte-0 read still
         * disagree with 1.4.0. */
        if (i == 0 || i == 1 || i == 8 || i == 9) {
          for (int dflt = 0; dflt < 2; dflt++)
            emit_brow(3, 16, i, 0, dflt, pay, call, value);
        }
      }
    }
  } catch (const kj::Exception& e) {
    fprintf(stderr, "bit rows: %s\n", e.getDescription().cStr());
    return 1;
  }
  return 0;
}

static void emit_srow(int esize, int count, int index, int op, uint64_t cdflt,
                      uint64_t value) {
  printf("srow %d %d %d %d %llu %llu\n", esize, count, index, op,
         (unsigned long long)cdflt, (unsigned long long)value);
}

static int emit_prim(int esize, int count, int nbytes, const std::vector<uint64_t>& body) {
  Msg m;
  std::vector<uint64_t> words;
  words.push_back(make_struct(0, 0, 1));
  words.push_back(make_list(0, esize, (uint32_t)count));
  words.insert(words.end(), body.begin(), body.end());
  m.segs.push_back(words);
  auto v = view_of(m);
  capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(64));
  auto root = r.getRoot<capnp::AnyStruct>();
  auto list = as_structs(root.getPointerSection()[0]);
  int op = nbytes * 8;
  for (int i = 0; i < count; i++) {
    auto el = list[i];
    auto d = el.getDataSection();
    if ((int)d.size() < nbytes) {
      fprintf(stderr, "short data esize %d index %d size %zu\n", esize, i, d.size());
      return 1;
    }
    uint64_t val = read_bytes(d.begin(), (size_t)nbytes);
    uint64_t cdflt = val ^ 0xa5u;
    emit_srow(esize, count, i, op, cdflt, val);
    int bit = el.as<DepthProbe>().getB0() ? 1 : 0;
    emit_srow(esize, count, i, 1, 0, (uint64_t)bit);
    emit_srow(esize, count, i, 1, 1, (uint64_t)bit);
  }
  return 0;
}

static int emit_sweep(void) {
  try {
    if (emit_prim(SZ_BYTE, 4, 1, {0x44332211ull}))
      return 1;
    if (emit_prim(SZ_TWO, 4, 2, {0x4444333322221111ull}))
      return 1;
    if (emit_prim(SZ_FOUR, 2, 4, {0x4444444022222221ull}))
      return 1;
    if (emit_prim(SZ_EIGHT, 2, 8,
                  {0x1111111111111111ull, 0x2222222222222220ull}))
      return 1;
    /* Pointer elements are packed. Each struct target sits after the list. */
    Msg m;
    m.segs.push_back({make_struct(0, 0, 1), make_list(0, SZ_PTR, 2),
                      make_struct(1, 1, 0), make_struct(1, 1, 0),
                      0x1111111111111111ull, 0x2222222222222220ull});
    auto v = view_of(m);
    capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(64));
    auto root = r.getRoot<capnp::AnyStruct>();
    auto list = as_structs(root.getPointerSection()[0]);
    for (int i = 0; i < 2; i++) {
      auto el = list[i];
      uint64_t val = data0(el.getPointerSection()[0].getAs<capnp::AnyStruct>());
      emit_srow(SZ_PTR, 2, i, 80, ~0ull, val);
      int bit = el.as<DepthProbe>().getB0() ? 1 : 0;
      emit_srow(SZ_PTR, 2, i, 1, 0, (uint64_t)bit);
    }
  } catch (const kj::Exception& e) {
    fprintf(stderr, "sweep: %s\n", e.getDescription().cStr());
    return 1;
  }
  return 0;
}

/* Eight nested pointer structs. successful getAs calls until nesting
 * fails are the list's depth_left. The element's is one less. */
static int emit_nest_one(const char *name, int depth, int root_list,
                         const std::vector<uint64_t>& words) {
  Msg m;
  m.segs.push_back(words);
  auto v = view_of(m);
  capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(depth));
  capnp::AnyPointer::Reader p;
  int successful = 0;
  int threw = 0;
  try {
    if (root_list) {
      auto list = r.getRoot<capnp::AnyPointer>().getAs<capnp::AnyList>().as<capnp::List<capnp::AnyPointer>>();
      p = list[0];
    } else {
      auto root = r.getRoot<capnp::AnyStruct>();
      auto list = root.getPointerSection()[0].getAs<capnp::AnyList>().as<capnp::List<capnp::AnyPointer>>();
      p = list[0];
    }
    while (successful < 32) {
      auto s = p.getAs<capnp::AnyStruct>();
      successful++;
      auto ps = s.getPointerSection();
      if (ps.size() < 1 || ps[0].isNull())
        break;
      p = ps[0];
    }
  } catch (const kj::Exception&) {
    threw = 1;
  }
  if (!threw) {
    fprintf(stderr, "nest %s depth %d did not hit the limit\n", name, depth);
    return 1;
  }
  int elem_rc = successful == 0 ? 3 : 0;
  int list_left = successful;
  int elem_left = successful == 0 ? -1 : successful - 1;
  printf("nrow %s %d %d %d %d\n", name, depth, list_left, elem_left, elem_rc);
  return 0;
}

static int emit_nest(void) {
  const int chain = 8;
  std::vector<uint64_t> field;
  std::vector<uint64_t> root;
  field.push_back(make_struct(0, 0, 1));
  field.push_back(make_list(0, SZ_PTR, 1));
  root.push_back(make_list(0, SZ_PTR, 1));
  for (int i = 0; i < chain; i++) {
    uint64_t s = make_struct(0, 0, i + 1 == chain ? 0 : 1);
    field.push_back(s);
    root.push_back(s);
  }
  if (emit_nest_one("field", 2, 0, field))
    return 1;
  if (emit_nest_one("field", 4, 0, field))
    return 1;
  if (emit_nest_one("root", 2, 1, root))
    return 1;
  if (emit_nest_one("root", 4, 1, root))
    return 1;
  return 0;
}

static void print_crow(int esize, uint32_t count, uint64_t pay, int mode,
                       kj::ArrayPtr<const word> words) {
  printf("crow %d %u %llu %d %zu", esize, count, (unsigned long long)pay, mode,
         words.size());
  for (size_t i = 0; i < words.size(); i++) {
    uint64_t v = read_bytes(&words[i]);
    printf(" %016llx", (unsigned long long)v);
  }
  printf("\n");
}

static int emit_copies(void) {
  struct Case {
    int esize;
    uint32_t count;
    uint64_t pay;
  };
  static const Case cases[] = {
      {SZ_BIT, 1, 0},
      {SZ_BIT, 1, 1},
      {SZ_BIT, 1, 3},
      {SZ_BIT, 1, 0xfe},
      {SZ_BYTE, 1, 0},
      {SZ_BYTE, 1, 0x41},
      {SZ_BYTE, 2, 0xff41},
      {SZ_TWO, 1, 0},
      {SZ_TWO, 1, 0x4241},
      {SZ_FOUR, 1, 0},
      {SZ_FOUR, 1, 0x44434241ull},
      {SZ_EIGHT, 1, 0},
      {SZ_EIGHT, 1, 0x4847464544434241ull},
  };
  try {
    for (const Case& c : cases) {
      Msg m;
      std::vector<uint64_t> raw;
      raw.push_back(make_struct(0, 0, 1));
      raw.push_back(make_list(0, c.esize, c.count));
      raw.push_back(c.pay);
      m.segs.push_back(raw);
      auto v = view_of(m);
      capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(3));
      auto root = r.getRoot<capnp::AnyStruct>();
      auto el = as_structs(root.getPointerSection()[0])[0];
      auto canon = el.canonicalize();
      capnp::MallocMessageBuilder b;
      b.setRoot(el);
      auto flat = b.getSegmentsForOutput()[0];
      if (c.esize == SZ_BIT && (c.pay == 3 || c.pay == 0xfe)) {
        uint64_t data = 0;
        int bit = (c.pay & 1ull) ? 1 : 0;
        if (bit) {
          if (canon.size() != 2)
            return 1;
          data = read_bytes(&canon[1]);
        } else if (canon.size() != 1) {
          return 1;
        }
        if (bit && data != 1) {
          fprintf(stderr, "bit mask copied %llx\n", (unsigned long long)data);
          return 1;
        }
        if (flat.size() != 2)
          return 1;
        data = read_bytes(&flat[1]);
        if (data != (uint64_t)bit) {
          fprintf(stderr, "bit mask setRoot %llx\n", (unsigned long long)data);
          return 1;
        }
      }
      print_crow(c.esize, c.count, c.pay, 0, canon);
      print_crow(c.esize, c.count, c.pay, 1, flat);
    }
  } catch (const kj::Exception& e) {
    fprintf(stderr, "copy rows: %s\n", e.getDescription().cStr());
    return 1;
  }
  return 0;
}

static int emit_cap_nest(void);
static int emit_zero_root(void);
static int emit_data_elem(void);

int main() {
  const uint64_t S01 = make_struct(0, 0, 1);
  std::vector<Shape> shapes;

  {
    Shape s{"data_comp", {{{0x0001000000000000ull, 0x0000000f00000001ull,
                            0x0000000100000004ull, 0x0000000000000001ull}}},
            get_data_comp, 1};
    /* The brief's words must be what the helpers build. */
    Msg built{{
        {S01, make_list(0, SZ_COMP, 1), make_struct(1, 1, 0), 1},
    }};
    if (built.segs != s.msg.segs) {
      fprintf(stderr, "minimal words disagree with helpers\n");
      return 1;
    }
    shapes.push_back(s);
    shapes.push_back(Shape{"data_comp_i1", s.msg, get_index1, 1});
  }
  shapes.push_back(Shape{
      "empty_comp",
      {{{S01, make_list(0, SZ_COMP, 0), make_struct(0, 1, 0)}}},
      get_struct0,
      1});
  shapes.push_back(Shape{
      "zero_elem",
      {{{S01, make_list(0, SZ_COMP, 0), make_struct(1, 0, 0)}}},
      get_zero_elem,
      1});
  shapes.push_back(Shape{
      "null_ptr",
      {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1), 0}}},
      get_null_ptr,
      1});
  shapes.push_back(Shape{
      "nest_comp",
      {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1), make_list(0, SZ_COMP, 1),
         make_struct(1, 1, 0), 1}}},
      get_nest_comp,
      1});
  shapes.push_back(Shape{
      "ptr_struct",
      {{{S01, make_list(0, SZ_PTR, 1), make_struct(0, 1, 0), 7}}},
      get_ptr_struct,
      1});
  shapes.push_back(Shape{
      "ptr_struct_up",
      {{{S01, make_list(0, SZ_PTR, 1), make_struct(0, 1, 0), 7}}},
      get_ptr_struct_up,
      1});
  shapes.push_back(Shape{
      "ptr_comp",
      {{{S01, make_list(0, SZ_PTR, 1), make_list(0, SZ_COMP, 1), make_struct(1, 1, 0), 9}}},
      get_ptr_comp,
      1});
  {
    uint64_t bytes = read_bytes("A\0", 2);
    shapes.push_back(Shape{
        "ptr_bytes",
        {{{S01, make_list(0, SZ_PTR, 1), make_list(0, SZ_BYTE, 2), bytes}}},
        get_ptr_bytes,
        1});
  }
  shapes.push_back(Shape{
      "far_comp",
      {{{S01, make_far(0, 0, 1)}, {make_list(0, SZ_COMP, 1), make_struct(1, 1, 0), 1}}},
      get_data_comp,
      1});
  shapes.push_back(Shape{
      "dfar_comp",
      {{{S01, make_far(1, 0, 1)},
        {make_far(0, 0, 2), make_list(0, SZ_COMP, 1)},
        {make_struct(1, 1, 0), 1}}},
      get_data_comp,
      1});
  shapes.push_back(Shape{
      "nest_struct",
      {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1), make_struct(0, 1, 0), 4}}},
      get_nest_struct,
      1});
  shapes.push_back(Shape{
      "elem_only",
      {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1), make_struct(0, 1, 0), 4}}},
      get_elem_only,
      1});
  {
    uint64_t bytes = read_bytes("hi", 2);
    shapes.push_back(Shape{
        "text_comp",
        {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1), make_list(0, SZ_BYTE, 3), bytes}}},
        get_text_comp,
        1});
  }
  shapes.push_back(Shape{
      "u64_up",
      {{{S01, make_list(0, SZ_EIGHT, 1), 42}}},
      get_u64_up,
      1});
  shapes.push_back(Shape{
      "void_up",
      {{{S01, make_list(0, SZ_VOID, 1)}}},
      get_void_up,
      1});
  shapes.push_back(Shape{
      "bit_list",
      {{{S01, make_list(0, SZ_BIT, 1), 1}}},
      get_struct0,
      1});
  {
    uint64_t bytes = 0x41;
    shapes.push_back(Shape{
        "byte_up",
        {{{S01, make_list(0, SZ_BYTE, 1), bytes}}},
        get_byte_up,
        1});
  }
  shapes.push_back(Shape{
      "two_up",
      {{{S01, make_list(0, SZ_TWO, 1), 0x1234}}},
      get_two_up,
      1});
  shapes.push_back(Shape{
      "four_up",
      {{{S01, make_list(0, SZ_FOUR, 1), 0x12345678}}},
      get_four_up,
      1});
  shapes.push_back(Shape{
      "list_root",
      {{{make_list(0, SZ_COMP, 1), make_struct(1, 1, 0), 1}}},
      get_list_root,
      0});
  {
    uint64_t bytes = read_bytes("hi", 2);
    shapes.push_back(Shape{
        "byte_root",
        {{{make_list(0, SZ_BYTE, 3), bytes}}},
        get_byte_root,
        0});
  }
  {
    uint64_t bytes = 0x4241;
    shapes.push_back(Shape{
        "data_root",
        {{{make_list(0, SZ_BYTE, 2), bytes}}},
        get_data_root,
        0});
  }
  shapes.push_back(Shape{
      "two_root",
      {{{make_list(0, SZ_TWO, 1), 0x1234}}},
      get_u16_root,
      0});
  shapes.push_back(Shape{
      "four_root",
      {{{make_list(0, SZ_FOUR, 1), 0x12345678}}},
      get_u32_root,
      0});
  shapes.push_back(Shape{
      "eight_root",
      {{{make_list(0, SZ_EIGHT, 1), 42}}},
      get_u64_root,
      0});
  shapes.push_back(Shape{
      "bit_root",
      {{{make_list(0, SZ_BIT, 1), 1}}},
      get_bit_root,
      0});
  shapes.push_back(Shape{
      "void_root",
      {{{make_list(0, SZ_VOID, 1)}}},
      get_void_root,
      0});
  shapes.push_back(Shape{
      "ptr_root",
      {{{make_list(0, SZ_PTR, 1), make_struct(0, 1, 0), 7}}},
      get_ptr_root,
      0});
  {
    uint64_t bytes = read_bytes("hi", 2);
    Shape s{"text_up",
            {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1),
               make_list(0, SZ_BYTE, 3), bytes}}},
            get_list_text,
            1};
    const uint64_t want[5] = {0x0001000000000000ull, 0x0000000f00000001ull,
                              0x0001000000000004ull, 0x0000001a00000001ull,
                              0x0000000000006968ull};
    if (s.msg.segs[0].size() != 5) {
      fprintf(stderr, "text upgrade width\n");
      return 1;
    }
    for (int i = 0; i < 5; i++) {
      if (s.msg.segs[0][i] != want[i]) {
        fprintf(stderr, "text upgrade word %d is %016llx\n", i,
                (unsigned long long)s.msg.segs[0][i]);
        return 1;
      }
    }
    shapes.push_back(s);
    shapes.push_back(Shape{"text_struct", s.msg, get_struct0, 1});
  }
  {
    uint64_t bytes = 0x4241;
    shapes.push_back(Shape{
        "data_ptr",
        {{{S01, make_list(0, SZ_PTR, 1), make_list(0, SZ_BYTE, 2), bytes}}},
        get_list_data,
        1});
  }
  {
    uint64_t bytes = 0x41;
    shapes.push_back(Shape{
        "list_u8",
        {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1),
           make_list(0, SZ_BYTE, 1), bytes}}},
        get_list_u8s,
        1});
  }
  shapes.push_back(Shape{
      "list_any",
      {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1),
         make_struct(0, 1, 0), 7}}},
      get_list_any,
      1});
  shapes.push_back(Shape{
      "list_nest",
      {{{S01, make_list(0, SZ_COMP, 1), make_struct(1, 0, 1),
         make_list(0, SZ_COMP, 1), make_struct(1, 1, 0), 1}}},
      get_list_list_struct,
      1});
  shapes.push_back(Shape{
      "cap_ptr",
      {{{S01, make_list(0, SZ_PTR, 1), make_cap(0)}}},
      get_cap_list,
      1});
  {
    Shape s{"byte_oob",
            {{{0x0000008200000001ull, 0x0000000000006968ull}}},
            get_oob_data,
            0};
    if (s.msg.segs[0][0] != make_list(0, SZ_BYTE, 16) ||
        s.msg.segs[0][1] != 0x6968ull) {
      fprintf(stderr, "byte_oob words\n");
      return 1;
    }
    shapes.push_back(s);
  }
  shapes.push_back(Shape{
      "far_text_trunc",
      {{{make_far(0, 0, 1)}, {make_list(0, SZ_BYTE, 16), 0x6968ull}}},
      get_oob_data,
      0});
  shapes.push_back(Shape{
      "dfar_oob",
      {{{make_far(1, 0, 1)},
        {make_far(0, 0, 2), make_list(0, SZ_BYTE, 16)},
        {0x6968ull}}},
      get_oob_data,
      0});
  shapes.push_back(Shape{
      "neg_off",
      {{{make_list(-2, SZ_BYTE, 3), 0x6968ull}}},
      get_oob_data,
      0});
  /* Double-far whose landing word is null. followFars requires that
   * word to be a far pointer before nestingLimit. The tag is a one-byte
   * list, a struct, or a composite list. */
  {
    const uint64_t far = 0x0000000100000006ull;
    const uint64_t byte_tag = 0x0000000a00000001ull;
    const uint64_t struct_tag = make_struct(0, 1, 0);
    const uint64_t comp_tag = make_list(0, SZ_COMP, 1);
    const uint64_t body = 0x0000000000000041ull;
    if (make_far(1, 0, 1) != far || make_list(0, SZ_BYTE, 1) != byte_tag ||
        struct_tag != 0x0000000100000000ull ||
        comp_tag != 0x0000000f00000001ull) {
      fprintf(stderr, "null double-far pad words\n");
      return 1;
    }
    shapes.push_back(Shape{"dfar_pad_byte",
                           {{{far}, {0ull, byte_tag}, {body}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"dfar_pad_struct",
                           {{{far}, {0ull, struct_tag}, {body}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"dfar_pad_comp",
                           {{{far}, {0ull, comp_tag}, {body}}},
                           get_oob_data,
                           0});
  }
  /* followFars calls tryGetSegment on the segment id. A zero-word
   * segment and an id past the end are both nullptr. A single far
   * throws expected segment != nullptr before the landing-pad bounds
   * check. A double-far content segment throws expected newSegment !=
   * nullptr after that bounds check and before the pad kind check.
   * classify() maps both texts to 2 (CAPNP_ERR_KIND). struct_root
   * stays 0 so the canon column is AnyPointer setRoot. */
  {
    const uint64_t far = 0x0000000100000006ull;
    const uint64_t land = 0x0000000200000002ull;
    const uint64_t byte_tag = 0x0000000a00000001ull;
    const uint64_t empty_tag = 0x0000000200000001ull;
    const uint64_t past = 0x0000000900000002ull;
    const uint64_t pad_struct = 0x0000000200000000ull;
    const uint64_t pad_list = 0x0000000200000001ull;
    const uint64_t pad_past = 0x0000000900000000ull;
    const uint64_t far_miss = 0x0000000500000002ull;
    const uint64_t far_empty = 0x0000000100000002ull;
    if (make_far(1, 0, 1) != far || make_far(0, 0, 2) != land ||
        make_list(0, SZ_BYTE, 1) != byte_tag ||
        make_list(0, SZ_BYTE, 0) != empty_tag || make_far(0, 0, 9) != past ||
        make_far(0, 0, 5) != far_miss || make_far(0, 0, 1) != far_empty) {
      fprintf(stderr, "unknown-segment words\n");
      return 1;
    }
    shapes.push_back(Shape{"dfar_zbody",
                           {{{far}, {land, byte_tag}, {}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"dfar_zbody0",
                           {{{far}, {land, empty_tag}, {}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"dfar_pad_zseg",
                           {{{far}, {pad_struct, byte_tag}, {}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"dfar_pad_zlist",
                           {{{far}, {pad_list, byte_tag}, {}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"far_missing",
                           {{{far_miss}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"far_empty",
                           {{{far_empty}, {}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"dfar_past",
                           {{{far}, {past, byte_tag}, {0x0000000000000041ull}}},
                           get_oob_data,
                           0});
    shapes.push_back(Shape{"dfar_pad_past",
                           {{{far}, {pad_past, byte_tag}}},
                           get_oob_data,
                           0});
    /* One word in the landing segment. tryGetSegment succeeds. The
     * two-word pad fails boundsCheck, which classifies as 1. */
    shapes.push_back(Shape{"dfar_pad_short",
                           {{{far}, {0x0000000200000002ull}}},
                           get_oob_data,
                           0});
  }

  for (auto& s : shapes) {
    for (int d = 0; d <= 6; d++) {
      int canon = s.struct_root ? canon_struct(s.msg, d) : copy_anyptr(s.msg, d);
      int copy = s.struct_root ? copy_struct(s.msg, d) : canon;
      int g = attempt([&] {
        auto v = view_of(s.msg);
        capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(d));
        int rc = s.get(r);
        if (rc)
          throw kj::Exception(kj::Exception::Type::FAILED, __FILE__, __LINE__,
                              kj::str("value"));
      });
      printf("row %s %d %d %d %d\n", s.name, d, canon, copy, g);
    }
  }
  if (emit_bits() || emit_sweep() || emit_nest() || emit_copies() ||
      emit_cap_nest() || emit_zero_root() || emit_data_elem())
    return 1;
  return 0;
}

/* Composite element whose one pointer is capability index 4.
 * Words 0001000000000000 0000000f00000001 0001000000000004
 * 0000000400000003. depth_limit 2 cannot read the element.
 * depth_limit 3 canonical copy fails nesting. setRoot reports the
 * capability. depth_limit 4 both copies report the capability. */
static int emit_cap_nest(void) {
  Msg m{{{make_struct(0, 0, 1), make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_cap(4)}}};
  int d;
  if (m.segs[0][0] != 0x0001000000000000ull ||
      m.segs[0][1] != 0x0000000f00000001ull ||
      m.segs[0][2] != 0x0001000000000004ull ||
      m.segs[0][3] != 0x0000000400000003ull) {
    fprintf(stderr, "cap element words\n");
    return 1;
  }
  for (d = 2; d <= 4; d++) {
    int canon = attempt([&] {
      auto v = view_of(m);
      capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(d));
      auto root = r.getRoot<capnp::AnyStruct>();
      auto list = as_structs(root.getPointerSection()[0]);
      auto el = list[0];
      (void)el.canonicalize();
    });
    int copy = attempt([&] {
      auto v = view_of(m);
      capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(d));
      auto root = r.getRoot<capnp::AnyStruct>();
      auto list = as_structs(root.getPointerSection()[0]);
      auto el = list[0];
      capnp::MallocMessageBuilder b;
      b.setRoot(el);
    });
    printf("krow %d 0 %d\n", d, canon);
    printf("krow %d 1 %d\n", d, copy);
  }
  return 0;
}

/* Composite list root: one element, two data words, the second word 0.
 * AnyPointer setRoot keeps all four words. depth_limit 0 is DEPTH. */
static int emit_zero_root(void) {
  Msg m{{{0x0000001700000001ull, 0x0000000200000004ull, 0x41ull, 0ull}}};
  int d;
  if (m.segs[0][0] != 0x0000001700000001ull ||
      m.segs[0][1] != 0x0000000200000004ull ||
      m.segs[0][2] != 0x41ull || m.segs[0][3] != 0ull) {
    fprintf(stderr, "zero tail words\n");
    return 1;
  }
  for (d = 0; d <= 2; d++) {
    std::vector<uint64_t> words;
    int code = attempt([&] {
      auto v = view_of(m);
      capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(d));
      auto root = r.getRoot<capnp::AnyPointer>();
      capnp::MallocMessageBuilder b;
      b.setRoot(root);
      auto segs = b.getSegmentsForOutput();
      if (segs.size() != 1)
        throw kj::Exception(kj::Exception::Type::FAILED, __FILE__, __LINE__,
                            kj::str("segs"));
      words.resize(segs[0].size());
      for (size_t i = 0; i < segs[0].size(); i++)
        words[i] = read_bytes(&segs[0][i]);
    });
    if (code)
      printf("zrow %d %d 0\n", d, code);
    else {
      printf("zrow %d 0 %zu", d, words.size());
      for (uint64_t w : words)
        printf(" %016llx", (unsigned long long)w);
      printf("\n");
    }
  }
  return 0;
}

/* Composite List(Data) at depth_limit 2. Element 0 is three bytes
 * starting with 'h'. The blob follow bumps a zero nesting limit. */
static int emit_data_elem(void) {
  Msg m{{{0x0001000000000000ull, 0x0000000f00000001ull,
          0x0001000000000004ull, 0x0000001a00000001ull,
          0x0000000000006968ull}}};
  size_t len = 0;
  unsigned b0 = 0;
  int code;
  if (m.segs[0].size() != 5 || m.segs[0][0] != 0x0001000000000000ull ||
      m.segs[0][1] != 0x0000000f00000001ull ||
      m.segs[0][2] != 0x0001000000000004ull ||
      m.segs[0][3] != 0x0000001a00000001ull ||
      m.segs[0][4] != 0x0000000000006968ull) {
    fprintf(stderr, "data element words\n");
    return 1;
  }
  code = attempt([&] {
    auto v = view_of(m);
    capnp::SegmentArrayMessageReader r(segs_of(v), opts_for(2));
    auto root = r.getRoot<capnp::AnyStruct>();
    auto list = root.getPointerSection()[0].getAs<capnp::List<capnp::Data>>();
    auto bytes = list[0];
    len = bytes.size();
    b0 = len ? bytes[0] : 0;
  });
  if (code)
    printf("drow 2 %d 0 0\n", code);
  else
    printf("drow 2 0 %zu %u\n", len, b0);
  return 0;
}
