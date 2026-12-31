/* SPDX-License-Identifier: MIT */
/*
 * Nesting against Cap'n Proto 1.6.1. scripts/gen-list-depth.sh prints
 * the rows, and test/list_depth_oracle.inc is that output. canonicalize
 * is getRoot<AnyStruct>().canonicalize, which rejects a list root. copy
 * is capnp_message_set_root_flat, setRoot of an AnyPointer for a list
 * root. get is the read named in each shape.
 *
 * A list root of every element size fails canonicalize and set_root_flat
 * at depth_limit 0. getRoot of Text or Data still succeeds there.
 * A composite upgrade read as List(Text), List(Data), List(List), or
 * List(AnyPointer) uses getPointerElement and does not call
 * getStructElement. text_comp is the struct-element read of the same
 * words as text_up. text_struct is getStructElement on those words.
 * byte_oob, far_text_trunc, dfar_oob, and neg_off are list roots whose
 * bodies do not fit: the copy fails nesting before bounds, and the
 * read reports bounds.
 *
 * dfar_pad_byte, dfar_pad_struct, and dfar_pad_comp are double-far
 * roots whose landing word is null. The tag is a one-byte list, a
 * struct, or a composite list. followFars requires that landing word
 * to be a far pointer before the nesting check, so capnp_root and
 * set_root_flat return CAPNP_ERR_KIND at every depth_limit.
 * getRoot<AnyStruct> checks nesting before followFars, so canonicalize
 * and the framed form return CAPNP_ERR_DEPTH at depth_limit 0.
 *
 * dfar_zbody, dfar_zbody0, dfar_pad_zseg, dfar_pad_zlist, far_missing,
 * far_empty, dfar_past, and dfar_pad_past name a segment that is
 * missing or has zero words. tryGetSegment returns nullptr for both.
 * A single far (far_missing, far_empty) throws expected segment !=
 * nullptr before the landing-pad bounds check. A double-far content
 * segment throws expected newSegment != nullptr after that bounds
 * check and before the pad kind check. classify() maps both texts to
 * 2, so every depth returns CAPNP_ERR_KIND from capnp_root,
 * canonicalize, the framed form, and set_root_flat. dfar_pad_short is
 * a double-far whose landing segment has one word. tryGetSegment
 * succeeds and the two-word pad returns CAPNP_ERR_BOUNDS.
 *
 * A struct view of a bit, byte, two-byte, four-byte, or eight-byte
 * element is copied with capnp_builder_copy_ptr and with
 * capnp_message_set_root_flat. Those bytes are the crow rows.
 *
 * A composite element whose pointer is capability index 4 is the krow
 * table. Canonical copy checks nesting before the capability kind.
 * setRoot of that element reports the capability.
 *
 * zrow is setRoot of a composite list root that ends in a zero data
 * word. drow is the composite List(Data) element at depth 2.
 */
#include "harness.h"
#include "wire_words.h"

#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>

#include "capnp_internal.h"

#include <stdlib.h>
#include <string.h>

#include "list_depth_oracle.inc"
#include "list_depth_bit_oracle.inc"
#include "list_depth_sweep_oracle.inc"
#include "list_depth_nest_oracle.inc"
#include "list_depth_copy_oracle.inc"
#include "list_depth_cap_oracle.inc"
#include "list_depth_zero_oracle.inc"
#include "list_depth_data_oracle.inc"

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

enum {
  G_STRUCT = 0,
  G_NULL = 3,
  G_NEST = 4,
  G_PTR = 5,
  G_PTR_UP = 6,
  G_PTR_COMP = 7,
  G_PTR_TEXT = 8,
  G_CHILD = 9,
  G_ELEM = 10,
  G_TEXT = 11,
  G_LEN = 14,
  G_ROOT = 16,
  G_TEXT_BLOB = 17,
  G_DATA_BLOB = 18,
  G_U16 = 19,
  G_U32 = 20,
  G_U64 = 21,
  G_BOOL = 22,
  G_VOID = 23,
  G_PTR_ROOT = 24,
  G_TEXT_UP = 25,
  G_DATA = 26,
  G_LIST_U8 = 27,
  G_LIST_ANY = 28,
  G_LIST_NEST = 29,
  G_I1 = 30
};

#define MAXW 8
#define MAXS 3

struct shape {
  const char *name;
  int nseg;
  int nwords[MAXS];
  uint64_t w[MAXS][MAXW];
  uint8_t encoded[MAXS][8 * MAXW];
  int kind;
  /* canonicalize, set_root_flat, get for depth_limit 0..6 */
  int exp[7][3];
};

static struct shape shapes[64];
static int nshapes;

static void add(struct shape s) {
  int i;
  for (i = 0; i < s.nseg; i++)
    store_words(s.encoded[i], s.w[i], (size_t)s.nwords[i]);
  shapes[nshapes++] = s;
}

static struct shape one(const char *name, int kind, int n, uint64_t a,
                        uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                        uint64_t f) {
  struct shape s;
  memset(&s, 0, sizeof s);
  s.name = name;
  s.kind = kind;
  s.nseg = 1;
  s.nwords[0] = n;
  s.w[0][0] = a;
  s.w[0][1] = b;
  s.w[0][2] = c;
  s.w[0][3] = d;
  s.w[0][4] = e;
  s.w[0][5] = f;
  return s;
}

static int oracle_col(const char *name, int depth, int col) {
  size_t i, n = sizeof depth_oracle / sizeof depth_oracle[0];
  for (i = 0; i < n; i++) {
    if (depth_oracle[i].depth != depth ||
        strcmp(depth_oracle[i].name, name) != 0)
      continue;
    if (col == 0)
      return depth_oracle[i].canon;
    if (col == 1)
      return depth_oracle[i].copy;
    return depth_oracle[i].get;
  }
  return -1;
}

static void expect(struct shape *s) {
  int d, k;
  for (d = 0; d < 7; d++)
    for (k = 0; k < 3; k++)
      s->exp[d][k] = oracle_col(s->name, d, k);
}

static void open_msg(const struct shape *s, int depth, capnp_message_t *m) {
  capnp_segment_t segs[MAXS];
  int i;
  capnp_message_init(m);
  for (i = 0; i < s->nseg; i++) {
    segs[i].data = s->encoded[i];
    segs[i].words = (size_t)s->nwords[i];
  }
  CHECK(capnp_message_from_segments(m, segs, (uint32_t)s->nseg) == CAPNP_OK,
        "segments");
  m->depth_limit = depth;
}

static int get_of(const struct shape *s, int depth) {
  capnp_message_t m;
  capnp_ptr_t root, list, el, child, inner;
  const char *t;
  size_t tn;
  int rc;

  open_msg(s, depth, &m);
  rc = capnp_root(&m, &root);
  if (rc) {
    capnp_message_free(&m);
    return rc;
  }
  switch (s->kind) {
  case G_STRUCT:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_struct(&list, 0, &el);
    break;
  case G_I1:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_struct(&list, 1, &el);
    break;
  case G_NULL:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_struct(&list, 0, &el);
    if (!rc)
      rc = capnp_getp(&el, 0, &child);
    if (!rc)
      rc = child.kind == CAPNP_PK_NULL ? 0 : 9;
    break;
  case G_NEST:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_struct(&list, 0, &el);
    if (!rc)
      rc = capnp_getp(&el, 0, &inner);
    if (!rc)
      rc = capnp_list_get_struct(&inner, 0, &child);
    if (!rc)
      rc = capnp_get_u64(&child, 0, 0) == 1 ? 0 : 9;
    break;
  case G_PTR:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_getp(&list, 0, &el);
    if (!rc)
      rc = capnp_get_u64(&el, 0, 0) == 7 ? 0 : 9;
    break;
  case G_PTR_UP:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_struct(&list, 0, &el);
    if (!rc)
      rc = capnp_getp(&el, 0, &child);
    if (!rc)
      rc = capnp_get_u64(&child, 0, 0) == 7 ? 0 : 9;
    break;
  case G_PTR_COMP:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_getp(&list, 0, &inner);
    if (!rc)
      rc = capnp_list_get_struct(&inner, 0, &el);
    if (!rc)
      rc = capnp_get_u64(&el, 0, 0) == 9 ? 0 : 9;
    break;
  case G_PTR_TEXT:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_text(&list, 0, &t, &tn);
    if (!rc)
      rc = (tn == 1 && t[0] == 'A') ? 0 : 9;
    break;
  case G_CHILD:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_struct(&list, 0, &el);
    if (!rc)
      rc = capnp_getp(&el, 0, &child);
    if (!rc)
      rc = capnp_get_u64(&child, 0, 0) == 4 ? 0 : 9;
    break;
  case G_ELEM:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_struct(&list, 0, &el);
    if (!rc)
      rc = el.pwords == 1 ? 0 : 9;
    break;
  case G_TEXT:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_struct(&list, 0, &el);
    if (!rc)
      rc = capnp_get_text(&el, 0, &t, &tn);
    if (!rc)
      rc = (tn == 2 && memcmp(t, "hi", 2) == 0) ? 0 : 9;
    break;
  case G_LEN:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_len(&list) == 1 ? 0 : 9;
    break;
  case G_ROOT:
    rc = capnp_list_get_struct(&root, 0, &el);
    if (!rc)
      rc = capnp_get_u64(&el, 0, 0) == 1 ? 0 : 9;
    break;
  case G_TEXT_BLOB:
    if (root.kind != CAPNP_PK_LIST || root.esize != SZ_BYTE || root.count != 3)
      rc = 9;
    else {
      const uint8_t *p =
          root.msg->segs[root.seg].data + root.word * CAPNP_WORD_BYTES;
      rc = (p[0] == 'h' && p[1] == 'i' && p[2] == 0) ? 0 : 9;
    }
    break;
  case G_DATA_BLOB:
    if (root.kind != CAPNP_PK_LIST || root.esize != SZ_BYTE || root.count != 2)
      rc = 9;
    else {
      const uint8_t *p =
          root.msg->segs[root.seg].data + root.word * CAPNP_WORD_BYTES;
      rc = (p[0] == 'A' && p[1] == 'B') ? 0 : 9;
    }
    break;
  case G_U16:
    rc = (root.kind == CAPNP_PK_LIST &&
          capnp_list_get_u16(&root, 0, 0) == 0x1234)
             ? 0
             : 9;
    break;
  case G_U32:
    rc = (root.kind == CAPNP_PK_LIST &&
          capnp_list_get_u32(&root, 0, 0) == 0x12345678u)
             ? 0
             : 9;
    break;
  case G_U64:
    rc = (root.kind == CAPNP_PK_LIST && capnp_list_get_u64(&root, 0, 0) == 42)
             ? 0
             : 9;
    break;
  case G_BOOL:
    rc = (root.kind == CAPNP_PK_LIST && capnp_list_get_bool(&root, 0, 0) == 1)
             ? 0
             : 9;
    break;
  case G_VOID:
    rc = (root.kind == CAPNP_PK_LIST && root.esize == SZ_VOID &&
          capnp_list_len(&root) == 1)
             ? 0
             : 9;
    break;
  case G_PTR_ROOT:
    rc = capnp_list_getp(&root, 0, &el);
    if (!rc)
      rc = capnp_get_u64(&el, 0, 0) == 7 ? 0 : 9;
    break;
  case G_TEXT_UP:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_text(&list, 0, &t, &tn);
    if (!rc)
      rc = (tn == 2 && memcmp(t, "hi", 2) == 0) ? 0 : 9;
    break;
  case G_DATA: {
    const uint8_t *p = NULL;
    size_t pn = 0;
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_get_elem_data(&list, 0, &p, &pn);
    if (!rc)
      rc = (pn == 2 && p && p[0] == 'A' && p[1] == 'B') ? 0 : 9;
    break;
  }
  case G_LIST_U8:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_follow_elem(&list, 0, &inner);
    if (!rc)
      rc = (inner.kind == CAPNP_PK_LIST &&
            capnp_list_get_u8(&inner, 0, 0) == 0x41)
               ? 0
               : 9;
    break;
  case G_LIST_ANY:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_follow_elem(&list, 0, &el);
    if (!rc)
      rc = capnp_get_u64(&el, 0, 0) == 7 ? 0 : 9;
    break;
  case G_LIST_NEST:
    rc = capnp_getp(&root, 0, &list);
    if (!rc)
      rc = capnp_list_follow_elem(&list, 0, &inner);
    if (!rc)
      rc = capnp_list_get_struct(&inner, 0, &el);
    if (!rc)
      rc = capnp_get_u64(&el, 0, 0) == 1 ? 0 : 9;
    break;
  default:
    rc = 9;
  }
  capnp_message_free(&m);
  return rc;
}

static int canon_of(const struct shape *s, int depth, uint8_t **out,
                    size_t *n) {
  capnp_message_t m;
  int rc;
  open_msg(s, depth, &m);
  rc = capnp_canonicalize(&m, out, n);
  capnp_message_free(&m);
  return rc;
}

static int copy_of(const struct shape *s, int depth) {
  capnp_message_t m;
  uint8_t *out = NULL;
  size_t n = 0;
  int rc;
  open_msg(s, depth, &m);
  rc = capnp_message_set_root_flat(&m, &out, &n);
  free(out);
  capnp_message_free(&m);
  return rc;
}

static int root_of(const struct shape *s, int depth) {
  capnp_message_t m;
  capnp_ptr_t root;
  int rc;
  open_msg(s, depth, &m);
  rc = capnp_root(&m, &root);
  capnp_message_free(&m);
  return rc;
}

static int root_is_list(const struct shape *s, int depth) {
  capnp_message_t m;
  capnp_ptr_t root;
  int yes;
  open_msg(s, depth, &m);
  yes = capnp_root(&m, &root) == CAPNP_OK && root.kind == CAPNP_PK_LIST;
  capnp_message_free(&m);
  return yes;
}

static int framed_of(const struct shape *s, int depth) {
  capnp_message_t m;
  uint8_t *out = NULL;
  size_t n = 0;
  int rc;
  open_msg(s, depth, &m);
  rc = capnp_canonicalize_framed(&m, &out, &n);
  free(out);
  capnp_message_free(&m);
  return rc;
}

static int recover_of(const struct shape *s, int depth) {
  capnp_message_t m;
  capnp_ptr_t root;
  uint8_t *out = NULL;
  size_t n = 0;
  int soft = 0;
  int rc;
  open_msg(s, depth, &m);
  rc = capnp_root(&m, &root);
  if (!rc)
    rc = capnp_canonicalize_recover(&root, &out, &n, &soft);
  free(out);
  capnp_message_free(&m);
  return rc;
}

static void build_shapes(void) {
  uint64_t S = make_struct(0, 0, 1);
  const uint64_t hi = 'h' | ((uint64_t)'i' << 8), A = 'A';
  struct shape s;
  static const uint64_t k_min[4] = {0x0001000000000000ull, 0x0000000f00000001ull,
                                    0x0000000100000004ull, 0x0000000000000001ull};

  s = one("data_comp", G_STRUCT, 4, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 1, 0), 1, 0, 0);
  CHECK(memcmp(s.w[0], k_min, sizeof k_min) == 0, "minimal composite words");
  expect(&s);
  add(s);
  s = one("data_comp_i1", G_I1, 4, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 1, 0), 1, 0, 0);
  expect(&s);
  add(s);

  s = one("empty_comp", G_STRUCT, 3, S, make_list(0, SZ_COMP, 0),
          make_struct(0, 1, 0), 0, 0, 0);
  expect(&s);
  add(s);

  s = one("zero_elem", G_STRUCT, 3, S, make_list(0, SZ_COMP, 0),
          make_struct(1, 0, 0), 0, 0, 0);
  expect(&s);
  add(s);

  s = one("null_ptr", G_NULL, 4, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), 0, 0, 0);
  expect(&s);
  add(s);

  s = one("nest_comp", G_NEST, 6, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_list(0, SZ_COMP, 1), make_struct(1, 1, 0),
          1);
  expect(&s);
  add(s);

  s = one("ptr_struct", G_PTR, 4, S, make_list(0, SZ_PTR, 1),
          make_struct(0, 1, 0), 7, 0, 0);
  expect(&s);
  add(s);

  s = one("ptr_struct_up", G_PTR_UP, 4, S, make_list(0, SZ_PTR, 1),
          make_struct(0, 1, 0), 7, 0, 0);
  expect(&s);
  add(s);

  s = one("ptr_comp", G_PTR_COMP, 5, S, make_list(0, SZ_PTR, 1),
          make_list(0, SZ_COMP, 1), make_struct(1, 1, 0), 9, 0);
  expect(&s);
  add(s);

  s = one("ptr_bytes", G_PTR_TEXT, 4, S, make_list(0, SZ_PTR, 1),
          make_list(0, SZ_BYTE, 2), A, 0, 0);
  expect(&s);
  add(s);

  s = one("far_comp", G_STRUCT, 2, S, make_far(0, 0, 1), 0, 0, 0, 0);
  s.nseg = 2;
  s.nwords[1] = 3;
  s.w[1][0] = make_list(0, SZ_COMP, 1);
  s.w[1][1] = make_struct(1, 1, 0);
  s.w[1][2] = 1;
  expect(&s);
  add(s);

  s = one("dfar_comp", G_STRUCT, 2, S, make_far(1, 0, 1), 0, 0, 0, 0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = make_far(0, 0, 2);
  s.w[1][1] = make_list(0, SZ_COMP, 1);
  s.nwords[2] = 2;
  s.w[2][0] = make_struct(1, 1, 0);
  s.w[2][1] = 1;
  expect(&s);
  add(s);

  s = one("nest_struct", G_CHILD, 5, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_struct(0, 1, 0), 4, 0);
  expect(&s);
  add(s);

  s = one("elem_only", G_ELEM, 5, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_struct(0, 1, 0), 4, 0);
  expect(&s);
  add(s);

  s = one("text_comp", G_TEXT, 5, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_list(0, SZ_BYTE, 3), hi, 0);
  expect(&s);
  add(s);

  s = one("u64_up", G_STRUCT, 3, S, make_list(0, SZ_EIGHT, 1), 42, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("void_up", G_STRUCT, 2, S, make_list(0, SZ_VOID, 1), 0, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("bit_list", G_STRUCT, 3, S, make_list(0, SZ_BIT, 1), 1, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("byte_up", G_STRUCT, 3, S, make_list(0, SZ_BYTE, 1), 0x41, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("two_up", G_STRUCT, 3, S, make_list(0, SZ_TWO, 1), 0x1234, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("four_up", G_STRUCT, 3, S, make_list(0, SZ_FOUR, 1), 0x12345678, 0, 0,
          0);
  expect(&s);
  add(s);

  s = one("list_root", G_ROOT, 3, make_list(0, SZ_COMP, 1), make_struct(1, 1, 0),
          1, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("byte_root", G_TEXT_BLOB, 2, make_list(0, SZ_BYTE, 3), hi, 0, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("data_root", G_DATA_BLOB, 2, make_list(0, SZ_BYTE, 2), 0x4241, 0, 0, 0,
          0);
  expect(&s);
  add(s);
  s = one("two_root", G_U16, 2, make_list(0, SZ_TWO, 1), 0x1234, 0, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("four_root", G_U32, 2, make_list(0, SZ_FOUR, 1), 0x12345678, 0, 0, 0,
          0);
  expect(&s);
  add(s);
  s = one("eight_root", G_U64, 2, make_list(0, SZ_EIGHT, 1), 42, 0, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("bit_root", G_BOOL, 2, make_list(0, SZ_BIT, 1), 1, 0, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("void_root", G_VOID, 1, make_list(0, SZ_VOID, 1), 0, 0, 0, 0, 0);
  expect(&s);
  add(s);
  s = one("ptr_root", G_PTR_ROOT, 3, make_list(0, SZ_PTR, 1), make_struct(0, 1, 0),
          7, 0, 0, 0);
  expect(&s);
  add(s);

  s = one("text_up", G_TEXT_UP, 5, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_list(0, SZ_BYTE, 3), hi, 0);
  {
    static const uint64_t k_text[5] = {
        0x0001000000000000ull, 0x0000000f00000001ull, 0x0001000000000004ull,
        0x0000001a00000001ull, 0x0000000000006968ull};
    CHECK(memcmp(s.w[0], k_text, sizeof k_text) == 0, "text upgrade words");
  }
  expect(&s);
  add(s);
  s = one("text_struct", G_STRUCT, 5, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_list(0, SZ_BYTE, 3), hi, 0);
  expect(&s);
  add(s);
  s = one("data_ptr", G_DATA, 4, S, make_list(0, SZ_PTR, 1),
          make_list(0, SZ_BYTE, 2), 0x4241, 0, 0);
  expect(&s);
  add(s);
  s = one("list_u8", G_LIST_U8, 5, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_list(0, SZ_BYTE, 1), 0x41, 0);
  expect(&s);
  add(s);
  s = one("list_any", G_LIST_ANY, 5, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_struct(0, 1, 0), 7, 0);
  expect(&s);
  add(s);
  s = one("list_nest", G_LIST_NEST, 6, S, make_list(0, SZ_COMP, 1),
          make_struct(1, 0, 1), make_list(0, SZ_COMP, 1), make_struct(1, 1, 0),
          1);
  expect(&s);
  add(s);

  s = one("cap_ptr", G_LEN, 3, S, make_list(0, SZ_PTR, 1), 3, 0, 0, 0);
  expect(&s);
  add(s);

  s = one("byte_oob", G_DATA_BLOB, 2, 0x0000008200000001ull, 0x0000000000006968ull,
          0, 0, 0, 0);
  CHECK(s.w[0][0] == make_list(0, SZ_BYTE, 16), "byte_oob list word");
  expect(&s);
  add(s);

  s = one("far_text_trunc", G_DATA_BLOB, 1, make_far(0, 0, 1), 0, 0, 0, 0, 0);
  s.nseg = 2;
  s.nwords[1] = 2;
  s.w[1][0] = make_list(0, SZ_BYTE, 16);
  s.w[1][1] = 0x6968ull;
  expect(&s);
  add(s);

  s = one("dfar_oob", G_DATA_BLOB, 1, make_far(1, 0, 1), 0, 0, 0, 0, 0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = make_far(0, 0, 2);
  s.w[1][1] = make_list(0, SZ_BYTE, 16);
  s.nwords[2] = 1;
  s.w[2][0] = 0x6968ull;
  expect(&s);
  add(s);

  s = one("neg_off", G_DATA_BLOB, 2, make_list(-2, SZ_BYTE, 3), 0x6968ull, 0, 0,
          0, 0);
  expect(&s);
  add(s);

  s = one("dfar_pad_byte", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0, 0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = 0;
  s.w[1][1] = 0x0000000a00000001ull;
  s.nwords[2] = 1;
  s.w[2][0] = 0x0000000000000041ull;
  expect(&s);
  add(s);

  s = one("dfar_pad_struct", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0,
          0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = 0;
  s.w[1][1] = make_struct(0, 1, 0);
  s.nwords[2] = 1;
  s.w[2][0] = 0x0000000000000041ull;
  CHECK(s.w[1][1] == 0x0000000100000000ull, "struct tag word");
  expect(&s);
  add(s);

  s = one("dfar_pad_comp", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0, 0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = 0;
  s.w[1][1] = make_list(0, SZ_COMP, 1);
  s.nwords[2] = 1;
  s.w[2][0] = 0x0000000000000041ull;
  CHECK(s.w[1][1] == 0x0000000f00000001ull, "composite tag word");
  expect(&s);
  add(s);

  s = one("dfar_zbody", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0, 0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = 0x0000000200000002ull;
  s.w[1][1] = 0x0000000a00000001ull;
  s.nwords[2] = 0;
  expect(&s);
  add(s);

  s = one("dfar_zbody0", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0, 0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = 0x0000000200000002ull;
  s.w[1][1] = 0x0000000200000001ull;
  s.nwords[2] = 0;
  expect(&s);
  add(s);

  s = one("dfar_pad_zseg", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0,
          0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = 0x0000000200000000ull;
  s.w[1][1] = 0x0000000a00000001ull;
  s.nwords[2] = 0;
  expect(&s);
  add(s);

  s = one("dfar_pad_zlist", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0,
          0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = 0x0000000200000001ull;
  s.w[1][1] = 0x0000000a00000001ull;
  s.nwords[2] = 0;
  expect(&s);
  add(s);

  s = one("far_missing", G_DATA_BLOB, 1, 0x0000000500000002ull, 0, 0, 0, 0, 0);
  expect(&s);
  add(s);

  s = one("far_empty", G_DATA_BLOB, 1, 0x0000000100000002ull, 0, 0, 0, 0, 0);
  s.nseg = 2;
  s.nwords[1] = 0;
  expect(&s);
  add(s);

  s = one("dfar_past", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0, 0);
  s.nseg = 3;
  s.nwords[1] = 2;
  s.w[1][0] = 0x0000000900000002ull;
  s.w[1][1] = 0x0000000a00000001ull;
  s.nwords[2] = 1;
  s.w[2][0] = 0x0000000000000041ull;
  expect(&s);
  add(s);

  s = one("dfar_pad_past", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0, 0);
  s.nseg = 2;
  s.nwords[1] = 2;
  s.w[1][0] = 0x0000000900000000ull;
  s.w[1][1] = 0x0000000a00000001ull;
  expect(&s);
  add(s);

  s = one("dfar_pad_short", G_DATA_BLOB, 1, 0x0000000100000006ull, 0, 0, 0, 0,
          0);
  s.nseg = 2;
  s.nwords[1] = 1;
  s.w[1][0] = 0x0000000200000002ull;
  expect(&s);
  add(s);
}

static const struct shape *find_shape(const char *name);

/* Unknown segment. tryGetSegment returns nullptr for a missing id and
 * for a zero-word segment. The 1.6.1 text classifies as CAPNP_ERR_KIND
 * at every depth. getRoot<AnyStruct> checks nesting before followFars,
 * so the canonical copy at depth_limit 0 returns CAPNP_ERR_DEPTH. */
static void test_far_seg(void) {
  static const char *names[] = {
      "dfar_zbody",    "dfar_zbody0", "dfar_pad_zseg", "dfar_pad_zlist",
      "far_missing",   "far_empty",   "dfar_past",     "dfar_pad_past"};
  int i, d;
  for (i = 0; i < 8; i++) {
    const struct shape *s = find_shape(names[i]);
    char msg[96];
    int k;
    CHECK(s != NULL, names[i]);
    if (!s)
      continue;
    for (d = 0; d <= 6; d++)
      for (k = 0; k < 3; k++) {
        int want = d == 0 && k == 0 ? CAPNP_ERR_DEPTH : CAPNP_ERR_KIND;
        snprintf(msg, sizeof msg, "%s depth %d col %d", names[i], d, k);
        CHECK(oracle_col(names[i], d, k) == want, msg);
      }
    for (d = 0; d <= 1; d++) {
      uint8_t *out = NULL;
      size_t n = 0;
      int got;
      int want = d == 0 ? CAPNP_ERR_DEPTH : CAPNP_ERR_KIND;
      snprintf(msg, sizeof msg, "%s depth %d canon", names[i], d);
      got = canon_of(s, d, &out, &n);
      free(out);
      CHECK(got == want, msg);
      snprintf(msg, sizeof msg, "%s depth %d flat", names[i], d);
      CHECK(copy_of(s, d) == CAPNP_ERR_KIND, msg);
      snprintf(msg, sizeof msg, "%s depth %d framed", names[i], d);
      CHECK(framed_of(s, d) == want, msg);
      snprintf(msg, sizeof msg, "%s depth %d root", names[i], d);
      CHECK(root_of(s, d) == CAPNP_ERR_KIND, msg);
    }
  }
  {
    const struct shape *s = find_shape("dfar_pad_short");
    int d, k;
    char msg[96];
    CHECK(s != NULL, "dfar_pad_short");
    CHECK(s->nseg == 2 && s->nwords[1] == 1, "one-word landing pad");
    for (d = 0; d <= 6; d++)
      for (k = 0; k < 3; k++) {
        int want = d == 0 && k == 0 ? CAPNP_ERR_DEPTH : CAPNP_ERR_BOUNDS;
        snprintf(msg, sizeof msg, "dfar_pad_short depth %d col %d", d, k);
        CHECK(oracle_col("dfar_pad_short", d, k) == want, msg);
      }
    for (d = 0; d <= 1; d++) {
      uint8_t *out = NULL;
      size_t n = 0;
      int got;
      int want = d == 0 ? CAPNP_ERR_DEPTH : CAPNP_ERR_BOUNDS;
      got = canon_of(s, d, &out, &n);
      free(out);
      snprintf(msg, sizeof msg, "dfar_pad_short depth %d canon", d);
      CHECK(got == want, msg);
      snprintf(msg, sizeof msg, "dfar_pad_short depth %d flat", d);
      CHECK(copy_of(s, d) == CAPNP_ERR_BOUNDS, msg);
      snprintf(msg, sizeof msg, "dfar_pad_short depth %d framed", d);
      CHECK(framed_of(s, d) == want, msg);
      snprintf(msg, sizeof msg, "dfar_pad_short depth %d root", d);
      CHECK(root_of(s, d) == CAPNP_ERR_BOUNDS, msg);
    }
  }
}

/* Null double-far landing pad. Words are
 * 0000000100000006 / 0000000000000000 tag / 0000000000000041.
 * All four entry points return CAPNP_ERR_KIND at depth_limit 1. At 0
 * the canonical copy returns CAPNP_ERR_DEPTH and the others
 * CAPNP_ERR_KIND. */
static void test_dfar_pad(void) {
  static const char *names[] = {"dfar_pad_byte", "dfar_pad_struct",
                                "dfar_pad_comp"};
  static const uint64_t tags[] = {0x0000000a00000001ull, 0x0000000100000000ull,
                                  0x0000000f00000001ull};
  int i, d;
  for (i = 0; i < 3; i++) {
    const struct shape *s = find_shape(names[i]);
    char msg[96];
    CHECK(s != NULL, names[i]);
    if (!s)
      continue;
    CHECK(s->nseg == 3, "three segments");
    CHECK(s->w[0][0] == 0x0000000100000006ull, "double-far root word");
    CHECK(s->w[1][0] == 0, "null landing word");
    CHECK(s->w[1][1] == tags[i], "tag word");
    CHECK(s->w[2][0] == 0x0000000000000041ull, "body word");
    for (d = 0; d <= 1; d++) {
      int want = d == 0 ? CAPNP_ERR_DEPTH : CAPNP_ERR_KIND;
      snprintf(msg, sizeof msg, "%s depth %d oracle canon", names[i], d);
      CHECK(oracle_col(names[i], d, 0) == want, msg);
      snprintf(msg, sizeof msg, "%s depth %d oracle copy", names[i], d);
      CHECK(oracle_col(names[i], d, 1) == CAPNP_ERR_KIND, msg);
      snprintf(msg, sizeof msg, "%s depth %d oracle get", names[i], d);
      CHECK(oracle_col(names[i], d, 2) == CAPNP_ERR_KIND, msg);
      {
        uint8_t *out = NULL;
        size_t n = 0;
        int got;
        snprintf(msg, sizeof msg, "%s depth %d canon", names[i], d);
        got = canon_of(s, d, &out, &n);
        free(out);
        CHECK(got == want, msg);
      }
      snprintf(msg, sizeof msg, "%s depth %d flat", names[i], d);
      CHECK(copy_of(s, d) == CAPNP_ERR_KIND, msg);
      snprintf(msg, sizeof msg, "%s depth %d framed", names[i], d);
      CHECK(framed_of(s, d) == want, msg);
      snprintf(msg, sizeof msg, "%s depth %d root", names[i], d);
      CHECK(root_of(s, d) == CAPNP_ERR_KIND, msg);
    }
  }
}

static const struct shape *find_shape(const char *name) {
  int i;
  for (i = 0; i < nshapes; i++)
    if (strcmp(shapes[i].name, name) == 0)
      return &shapes[i];
  return NULL;
}

static void test_table(void) {
  int i, d;
  char msg[96];
  size_t oi, on = sizeof depth_oracle / sizeof depth_oracle[0];
  for (oi = 0; oi < on; oi++)
    CHECK(find_shape(depth_oracle[oi].name) != NULL, depth_oracle[oi].name);
  for (i = 0; i < nshapes; i++) {
    for (d = 0; d < 7; d++) {
      uint8_t *out = NULL;
      size_t n = 0;
      int got;
      snprintf(msg, sizeof msg, "%s depth %d canon", shapes[i].name, d);
      got = canon_of(&shapes[i], d, &out, &n);
      free(out);
      CHECK(shapes[i].exp[d][0] >= 0, msg);
      CHECK_EQ_U32(got, shapes[i].exp[d][0], msg);
      snprintf(msg, sizeof msg, "%s depth %d framed", shapes[i].name, d);
      CHECK_EQ_U32(framed_of(&shapes[i], d), shapes[i].exp[d][0], msg);
      snprintf(msg, sizeof msg, "%s depth %d recover", shapes[i].name, d);
      /* canonicalize_recover needs a root pointer. When the read fails,
       * that pointer does not exist and the read error is the get column.
       * A capability word is KIND. Recovery stores null and continues,
       * so that copy is CAPNP_OK once the root itself can be read.
       * AnyStruct::canonicalize does not soften it: that result is the
       * canon column. A list root copies like setRoot of an AnyPointer,
       * which is the copy column. */
      if (root_of(&shapes[i], d))
        CHECK_EQ_U32(recover_of(&shapes[i], d), shapes[i].exp[d][2], msg);
      else if (root_is_list(&shapes[i], d))
        CHECK_EQ_U32(recover_of(&shapes[i], d), shapes[i].exp[d][1], msg);
      else if (strcmp(shapes[i].name, "cap_ptr") == 0 &&
               shapes[i].exp[d][2] == CAPNP_OK)
        CHECK_EQ_U32(recover_of(&shapes[i], d), CAPNP_OK, msg);
      else
        CHECK_EQ_U32(recover_of(&shapes[i], d), shapes[i].exp[d][0], msg);
      snprintf(msg, sizeof msg, "%s depth %d copy", shapes[i].name, d);
      CHECK_EQ_U32(copy_of(&shapes[i], d), shapes[i].exp[d][1], msg);
      snprintf(msg, sizeof msg, "%s depth %d get", shapes[i].name, d);
      CHECK_EQ_U32(get_of(&shapes[i], d), shapes[i].exp[d][2], msg);
    }
  }
}

static void test_depth_left_and_data(void) {
  const struct shape *s = find_shape("data_comp");
  capnp_message_t m;
  capnp_ptr_t root, list, el;
  uint8_t *out = NULL;
  size_t n = 0;
  capnp_segment_t seg;
  struct capnp_load_st st;

  CHECK(s != NULL, "data_comp present");
  open_msg(s, 2, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "root at 2");
  CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "list at nesting 0");
  CHECK(list.depth_left == 0, "list depth_left 0");
  CHECK(capnp_list_get_u64(&list, 0, 0) == 1, "data element ignores nesting");
  memset(&st, 0, sizeof st);
  capnp_load_bind(&m, &st);
  CHECK(oracle_col("data_comp", 2, 2) == CAPNP_ERR_DEPTH, "data element oracle is depth");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("data_comp", 2, 2),
        "struct element at 0");
  CHECK(capnp_load_fault(&m).what == CAPNP_FAULT_DEPTH, "depth fault");
  CHECK(capnp_list_getp(&list, 0, &el) == oracle_col("data_comp", 2, 2),
        "composite getp at 0");
  CHECK(oracle_col("data_comp_i1", 2, 2) == CAPNP_ERR_BOUNDS,
        "index 1 oracle is bounds");
  CHECK(capnp_list_get_struct(&list, 1, &el) == oracle_col("data_comp_i1", 2, 2),
        "index 1 at nesting 0");
  CHECK(capnp_list_getp(&list, 1, &el) == oracle_col("data_comp_i1", 2, 2),
        "composite getp index 1");
  capnp_message_free(&m);

  open_msg(s, 3, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "root at 3");
  CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "list at nesting 1");
  CHECK(list.depth_left == 1, "list depth_left 1");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("data_comp", 3, 2),
        "element at 3");
  CHECK(el.depth_left == 0, "element is one deeper");
  /* Minimal message, depth_limit 3. list depth_left is 1. The in-range
   * composite getp stores one less, so the element depth_left is 0. */
  CHECK(capnp_list_getp(&list, 0, &el) == CAPNP_OK, "getp at 3");
  CHECK(el.depth_left == 0, "getp element depth_left 0");
  CHECK(capnp_get_u64(&el, 0, 0) == 1, "element data");
  CHECK(oracle_col("data_comp_i1", 3, 2) == CAPNP_ERR_BOUNDS,
        "index 1 oracle is bounds with nesting left");
  CHECK(capnp_list_get_struct(&list, 1, &el) == oracle_col("data_comp_i1", 3, 2),
        "index 1 with nesting left");
  CHECK(capnp_list_getp(&list, 1, &el) == oracle_col("data_comp_i1", 3, 2),
        "composite getp index 1 with nesting left");
  CHECK(capnp_list_get_struct(&list, 0xfffffffeu, &el) == CAPNP_ERR_BOUNDS,
        "data-only composite index far past the end");
  CHECK(capnp_list_getp(&list, 0xfffffffeu, &el) == CAPNP_ERR_BOUNDS,
        "data-only composite getp far past the end");
  capnp_message_free(&m);

  CHECK(canon_of(s, 3, &out, &n) == oracle_col("data_comp", 3, 0), "canon at 3");
  seg.data = out;
  seg.words = n / 8;
  capnp_message_init(&m);
  CHECK(capnp_message_from_segments(&m, &seg, 1) == CAPNP_OK, "reopen canon");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "canon root");
  CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "canon list");
  CHECK(capnp_list_get_u64(&list, 0, 0) == 1, "canon kept the word");
  capnp_message_free(&m);
  free(out);

  CHECK(copy_of(s, 2) == oracle_col("data_comp", 2, 1),
        "non-canonical copy at list nesting 0");

  s = find_shape("list_root");
  CHECK(oracle_col("list_root", 1, 0) == CAPNP_ERR_KIND, "list root canon oracle");
  CHECK(canon_of(s, 1, &out, &n) == oracle_col("list_root", 1, 0),
        "list root canon at 1");
  CHECK(out == NULL && n == 0, "no list root canon bytes");
  open_msg(s, 1, &m);
  CHECK(capnp_message_set_root_flat(&m, &out, &n) == oracle_col("list_root", 1, 1),
        "list root copy at 1");
  capnp_message_free(&m);
  capnp_message_init(&m);
  CHECK(out != NULL && capnp_message_from_flat(&m, out, n) == CAPNP_OK,
        "reopen list root");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "list root");
  CHECK(root.kind == CAPNP_PK_LIST, "root stayed a list");
  CHECK(capnp_list_get_u64(&root, 0, 0) == 1, "list root kept the word");
  capnp_message_free(&m);
  free(out);

  s = find_shape("empty_comp");
  open_msg(s, 2, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "empty root");
  CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "empty list");
  CHECK(capnp_list_len(&list) == 0, "empty count");
  CHECK(oracle_col("empty_comp", 2, 2) == CAPNP_ERR_BOUNDS,
        "empty element oracle is bounds");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("empty_comp", 2, 2),
        "empty element at nesting 0");
  CHECK(capnp_list_getp(&list, 0, &el) == oracle_col("empty_comp", 2, 2),
        "empty getp at nesting 0");
  capnp_message_free(&m);
  open_msg(s, 3, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK && capnp_getp(&root, 0, &list) == CAPNP_OK,
        "empty list at 3");
  CHECK(oracle_col("empty_comp", 3, 2) == CAPNP_ERR_BOUNDS,
        "empty element oracle is bounds with nesting left");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("empty_comp", 3, 2),
        "empty element with nesting left");
  capnp_message_free(&m);

  s = find_shape("ptr_struct");
  open_msg(s, 3, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "ptr root");
  CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "ptr list");
  CHECK(list.depth_left == 1, "pointer list depth");
  CHECK(capnp_list_getp(&list, 0, &el) == oracle_col("ptr_struct", 3, 2),
        "one follow");
  CHECK(el.depth_left == 0, "pointer element decrements once");
  CHECK(capnp_get_u64(&el, 0, 0) == 7, "struct in a pointer list");
  capnp_message_free(&m);

  s = find_shape("byte_up");
  open_msg(s, 3, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "byte root");
  CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "byte list");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("byte_up", 3, 2),
        "byte upgrade");
  CHECK(el.data_bits == 8, "byte view width");
  CHECK(capnp_get_u8(&el, 0, 0) == 0x41, "byte value");
  capnp_message_free(&m);

  s = find_shape("two_up");
  open_msg(s, 3, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK && capnp_getp(&root, 0, &list) == CAPNP_OK,
        "two list");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("two_up", 3, 2),
        "two-byte view");
  CHECK(el.data_bits == 16, "two-byte width");
  capnp_message_free(&m);

  s = find_shape("four_up");
  open_msg(s, 3, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK && capnp_getp(&root, 0, &list) == CAPNP_OK,
        "four list");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("four_up", 3, 2),
        "four-byte view");
  CHECK(el.data_bits == 32, "four-byte width");
  capnp_message_free(&m);

  s = find_shape("bit_list");
  open_msg(s, 2, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK && capnp_getp(&root, 0, &list) == CAPNP_OK,
        "bit list kept");
  CHECK(oracle_col("bit_list", 2, 2) == CAPNP_ERR_DEPTH, "bit element oracle is depth");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("bit_list", 2, 2),
        "bit element at nesting 0");
  capnp_message_free(&m);
  open_msg(s, 3, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK && capnp_getp(&root, 0, &list) == CAPNP_OK,
        "bit list at 3");
  CHECK(oracle_col("bit_list", 3, 2) == CAPNP_OK, "bit element oracle succeeds");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("bit_list", 3, 2),
        "bit element with nesting left");
  CHECK(el.kind == CAPNP_PK_STRUCT && el.data_bits == 1, "one-bit struct");
  CHECK(capnp_list_get_struct(&list, 1, &el) == CAPNP_ERR_BOUNDS,
        "bit index past the end");
  CHECK(capnp_list_get_struct(&list, 64, &el) == CAPNP_ERR_BOUNDS,
        "bit index past the end and the segment");
  /* With the count widened by hand, index 64 is in range but addresses
   * a byte past this three-word segment. The struct is still returned.
   * The bit read uses the caller default and does not touch that byte. */
  {
    capnp_ptr_t wide = list;
    int d;
    wide.count = 65;
    CHECK(capnp_list_get_struct(&wide, 64, &el) == CAPNP_OK,
          "bit element past the segment still returns");
    for (d = 0; d < 2; d++)
      CHECK(capnp_get_bool(&el, 0, d) == d, "unreadable bit returns the caller default");
  }
  capnp_message_free(&m);

  s = find_shape("text_up");
  open_msg(s, 2, &m);
  CHECK(capnp_root(&m, &root) == CAPNP_OK && capnp_getp(&root, 0, &list) == CAPNP_OK,
        "text upgrade list");
  CHECK(list.depth_left == 0, "upgrade list nesting 0");
  CHECK(capnp_list_get_struct(&list, 0, &el) == oracle_col("text_struct", 2, 2),
        "struct read of the upgrade still charges");
  {
    const char *t = NULL;
    size_t tn = 0;
    CHECK(capnp_list_get_text(&list, 0, &t, &tn) == oracle_col("text_up", 2, 2),
          "List(Text) at 0");
    CHECK(tn == 2 && t && memcmp(t, "hi", 2) == 0, "upgrade text is hi");
  }
  capnp_message_free(&m);

  s = find_shape("byte_root");
  CHECK(canon_of(s, 0, &out, &n) == oracle_col("byte_root", 0, 0),
        "byte root canon at 0");
  CHECK(copy_of(s, 0) == oracle_col("byte_root", 0, 1), "byte root copy at 0");
  CHECK(get_of(s, 0) == oracle_col("byte_root", 0, 2), "byte root get at 0");
  free(out);
  out = NULL;

  s = find_shape("cap_ptr");
  CHECK(oracle_col("cap_ptr", 2, 1) == CAPNP_ERR_KIND,
        "capability copy oracle is kind");
  CHECK(copy_of(s, 2) == oracle_col("cap_ptr", 2, 1), "capability copy");
  CHECK(canon_of(s, 2, &out, &n) == oracle_col("cap_ptr", 2, 0),
        "capability canon");
  free(out);

  {
    static const char *oob[] = {"byte_oob", "far_text_trunc", "dfar_oob",
                                "neg_off"};
    int i;
    for (i = 0; i < 4; i++) {
      char msg[96];
      s = find_shape(oob[i]);
      snprintf(msg, sizeof msg, "%s copy oracle is depth", oob[i]);
      CHECK(oracle_col(oob[i], 0, 0) == CAPNP_ERR_DEPTH, msg);
      snprintf(msg, sizeof msg, "%s read oracle is bounds", oob[i]);
      CHECK(oracle_col(oob[i], 0, 2) == CAPNP_ERR_BOUNDS, msg);
      snprintf(msg, sizeof msg, "%s canon", oob[i]);
      CHECK(canon_of(s, 0, &out, &n) == oracle_col(oob[i], 0, 0), msg);
      free(out);
      out = NULL;
      snprintf(msg, sizeof msg, "%s framed", oob[i]);
      CHECK(framed_of(s, 0) == oracle_col(oob[i], 0, 0), msg);
      snprintf(msg, sizeof msg, "%s copy", oob[i]);
      CHECK(copy_of(s, 0) == oracle_col(oob[i], 0, 1), msg);
      snprintf(msg, sizeof msg, "%s read", oob[i]);
      CHECK(get_of(s, 0) == oracle_col(oob[i], 0, 2), msg);
    }
  }
}

/* The message borrows the caller's buffer until capnp_message_free. */
static int message_at(uint8_t *encoded, const uint64_t *w, size_t nw, int depth,
                      capnp_message_t *m) {
  capnp_segment_t seg;
  store_words(encoded, w, nw);
  seg.data = encoded;
  seg.words = nw;
  capnp_message_init(m);
  if (capnp_message_from_segments(m, &seg, 1) != CAPNP_OK)
    return -1;
  m->depth_limit = depth;
  return 0;
}

static int open_words(uint8_t *encoded, const uint64_t *w, size_t nw, int depth,
                      capnp_message_t *m, capnp_ptr_t *root) {
  if (message_at(encoded, w, nw, depth, m) != 0)
    return -1;
  if (capnp_root(m, root) != CAPNP_OK)
    return -1;
  return 0;
}

static int bit_words(uint32_t count, uint64_t p0, uint64_t *w) {
  /* The payload is one word. */
  w[0] = make_struct(0, 0, 1);
  w[1] = make_list(0, SZ_BIT, count);
  w[2] = p0;
  return 3;
}

static void test_bit_oracle(void) {
  size_t i, n = sizeof bit_oracle / sizeof bit_oracle[0];
  static const uint64_t patterns[] = {0x0000ull, 0xffffull, 0x00ffull,
                                      0xff00ull, 0x5555ull, 0xaaaaull};
  capnp_message_t m;
  capnp_ptr_t root, list;
  uint64_t w[4];
  uint8_t encoded[sizeof w];
  int nw = 0;
  int have = 0;
  int list_rc = -1;
  int cur_depth = -1, cur_count = -1;
  uint64_t cur_p0 = 1;
  unsigned one_seen[5][2][2];
  unsigned pat_seen[6][16][2];
  char msg[128];
  memset(one_seen, 0, sizeof one_seen);
  memset(pat_seen, 0, sizeof pat_seen);
  for (i = 0; i < n; i++) {
    const struct bit_row *r = &bit_oracle[i];
    capnp_ptr_t el;
    int rc, got;
    if (!have || r->depth != cur_depth || r->count != cur_count ||
        r->p0 != cur_p0) {
      if (have)
        capnp_message_free(&m);
      nw = bit_words((uint32_t)r->count, r->p0, w);
      CHECK(open_words(encoded, w, nw, r->depth, &m, &root) == 0, "bit message");
      list_rc = capnp_getp(&root, 0, &list);
      have = 1;
      cur_depth = r->depth;
      cur_count = r->count;
      cur_p0 = r->p0;
      if (r->count == 1) {
        CHECK(w[0] == 0x0001000000000000ull, "one-element struct word");
        CHECK(w[1] == 0x0000000900000001ull, "one-element list word");
        CHECK(w[2] == r->p0, "one-element payload");
      }
      if (r->count == 16)
        CHECK(w[1] == 0x0000008100000001ull, "sixteen-element list word");
    }
    if (r->count == 1 && r->index == 0 && r->field == 0 && r->depth >= 1 &&
        r->depth <= 4 && (r->p0 == 0 || r->p0 == 1) &&
        (r->dflt == 0 || r->dflt == 1))
      one_seen[r->depth][r->p0][r->dflt] = 1;
    if (r->count == 16 && r->field == 0 && r->depth == 3 && r->index >= 0 &&
        r->index < 16 && (r->dflt == 0 || r->dflt == 1)) {
      size_t p;
      for (p = 0; p < 6; p++) {
        if (r->p0 == patterns[p])
          pat_seen[p][r->index][r->dflt] = 1;
      }
    }
    if (r->call == 0) {
      snprintf(msg, sizeof msg, "bit list depth %d", r->depth);
      CHECK(list_rc == r->value, msg);
      continue;
    }
    snprintf(msg, sizeof msg, "bit list kept depth %d", r->depth);
    CHECK(list_rc == CAPNP_OK, msg);
    if (list_rc)
      continue;
    rc = capnp_list_get_struct(&list, (uint32_t)r->index, &el);
    if (r->call == 1) {
      snprintf(msg, sizeof msg, "bit struct depth %d", r->depth);
      CHECK(rc == r->value, msg);
      continue;
    }
    snprintf(msg, sizeof msg, "bit struct c=%d i=%d", r->count, r->index);
    CHECK(rc == CAPNP_OK, msg);
    if (rc)
      continue;
    CHECK(el.kind == CAPNP_PK_STRUCT && el.data_bits == 1, "bit section is one bit");
    got = capnp_get_bool(&el, (uint32_t)r->field, r->dflt);
    if (got != r->value) {
      snprintf(msg, sizeof msg,
               "bit c=%d i=%d f=%d dflt=%d got=%d want=%d", r->count, r->index,
               r->field, r->dflt, got, r->value);
      CHECK(0, msg);
    }
  }
  if (have)
    capnp_message_free(&m);
  for (i = 1; i <= 4; i++) {
    int wire, dflt;
    for (wire = 0; wire < 2; wire++) {
      for (dflt = 0; dflt < 2; dflt++) {
        snprintf(msg, sizeof msg, "one-element depth %zu wire %d default %d", i,
                 wire, dflt);
        CHECK(one_seen[i][wire][dflt], msg);
      }
    }
  }
  for (i = 0; i < 6; i++) {
    size_t k, dflt;
    static const int idx[] = {0, 1, 8, 9};
    for (k = 0; k < 4; k++) {
      for (dflt = 0; dflt < 2; dflt++) {
        snprintf(msg, sizeof msg, "16-bit pattern %zu index %d default %zu", i,
                 idx[k], dflt);
        CHECK(pat_seen[i][idx[k]][dflt], msg);
      }
    }
  }
}

static int sweep_words(int esize, uint64_t *w) {
  int n = 0;
  w[n++] = make_struct(0, 0, 1);
  if (esize == SZ_BYTE) {
    w[n++] = make_list(0, SZ_BYTE, 4);
    w[n++] = 0x44332211ull;
  } else if (esize == SZ_TWO) {
    w[n++] = make_list(0, SZ_TWO, 4);
    w[n++] = 0x4444333322221111ull;
  } else if (esize == SZ_FOUR) {
    w[n++] = make_list(0, SZ_FOUR, 2);
    w[n++] = 0x4444444022222221ull;
  } else if (esize == SZ_EIGHT) {
    w[n++] = make_list(0, SZ_EIGHT, 2);
    w[n++] = 0x1111111111111111ull;
    w[n++] = 0x2222222222222220ull;
  } else if (esize == SZ_PTR) {
    w[n++] = make_list(0, SZ_PTR, 2);
    w[n++] = make_struct(1, 1, 0);
    w[n++] = make_struct(1, 1, 0);
    w[n++] = 0x1111111111111111ull;
    w[n++] = 0x2222222222222220ull;
  } else {
    return -1;
  }
  return n;
}

static void test_sweep_oracle(void) {
  size_t i, n = sizeof sweep_oracle / sizeof sweep_oracle[0];
  capnp_message_t m;
  capnp_ptr_t root, list;
  uint64_t w[8];
  uint8_t encoded[sizeof w];
  int have = 0;
  int cur = -1;
  char msg[128];
  for (i = 0; i < n; i++) {
    const struct sweep_row *r = &sweep_oracle[i];
    capnp_ptr_t el, child;
    int rc, nw;
    uint64_t got = 0;
    if (!have || r->esize != cur) {
      if (have)
        capnp_message_free(&m);
      nw = sweep_words(r->esize, w);
      CHECK(nw > 0 && open_words(encoded, w, nw, 64, &m, &root) == 0,
            "sweep message");
      CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "sweep list");
      have = 1;
      cur = r->esize;
    }
    rc = capnp_list_get_struct(&list, (uint32_t)r->index, &el);
    snprintf(msg, sizeof msg, "sweep struct esize=%d i=%d", r->esize, r->index);
    CHECK(rc == CAPNP_OK, msg);
    if (rc)
      continue;
    if (r->op == 1)
      got = (uint64_t)capnp_get_bool(&el, 0, (int)r->cdflt);
    else if (r->op == 8)
      got = capnp_get_u8(&el, 0, (uint8_t)r->cdflt);
    else if (r->op == 16)
      got = capnp_get_u16(&el, 0, (uint16_t)r->cdflt);
    else if (r->op == 32)
      got = capnp_get_u32(&el, 0, (uint32_t)r->cdflt);
    else if (r->op == 64)
      got = capnp_get_u64(&el, 0, r->cdflt);
    else if (r->op == 80) {
      CHECK(capnp_getp(&el, 0, &child) == CAPNP_OK, "sweep pointer");
      got = capnp_get_u64(&child, 0, r->cdflt);
    } else {
      CHECK(0, "sweep op");
    }
    if (got != r->value) {
      snprintf(msg, sizeof msg, "sweep esize=%d i=%d op=%d got=%llu want=%llu",
               r->esize, r->index, r->op, (unsigned long long)got,
               (unsigned long long)r->value);
      CHECK(0, msg);
    }
  }
  if (have)
    capnp_message_free(&m);
}

static const struct nest_row *find_nest(const char *name, int depth) {
  size_t i, n = sizeof nest_oracle / sizeof nest_oracle[0];
  for (i = 0; i < n; i++) {
    if (nest_oracle[i].depth == depth && strcmp(nest_oracle[i].name, name) == 0)
      return &nest_oracle[i];
  }
  return NULL;
}

static void check_nest(const char *name, int depth, int root_list,
                       const char *shape) {
  const struct nest_row *row = find_nest(name, depth);
  uint64_t w[16];
  uint8_t encoded[sizeof w];
  int n = 0, i, rc;
  capnp_message_t m;
  capnp_ptr_t root, list, el;
  char msg[80];
  CHECK(row != NULL, name);
  if (!row)
    return;
  if (!root_list)
    w[n++] = make_struct(0, 0, 1);
  w[n++] = make_list(0, SZ_PTR, 1);
  for (i = 0; i < 8; i++)
    w[n++] = make_struct(0, 0, i == 7 ? 0 : 1);
  CHECK(open_words(encoded, w, n, depth, &m, &root) == 0, "nest message");
  if (root_list) {
    list = root;
  } else {
    CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "nest list");
  }
  snprintf(msg, sizeof msg, "%s depth %d list_left", name, depth);
  CHECK(list.depth_left == row->list_left, msg);
  rc = capnp_list_getp(&list, 0, &el);
  snprintf(msg, sizeof msg, "%s depth %d elem", name, depth);
  CHECK(rc == row->elem_rc, msg);
  if (rc == CAPNP_OK) {
    snprintf(msg, sizeof msg, "%s depth %d elem_left", name, depth);
    CHECK(el.depth_left == row->elem_left, msg);
  }
  CHECK(row->elem_rc == oracle_col(shape, depth, 2), "nest code matches get column");
  capnp_message_free(&m);
}

static int prim_is_one_word(int esize, int count);

static int seg_eq(const uint8_t *p, size_t n, const struct copy_row *r) {
  int i;
  if (!p || n != (size_t)r->nwords * 8 || r->nwords < 1 || r->nwords > 2)
    return 0;
  for (i = 0; i < r->nwords; i++) {
    uint64_t got = capnp_load_le64(p + (size_t)i * 8);
    uint64_t want = i == 0 ? r->w0 : r->w1;
    if (got != want)
      return 0;
  }
  return 1;
}

static void test_copy_oracle(void) {
  size_t i, n = sizeof copy_oracle / sizeof copy_oracle[0];
  unsigned seen[6][2][2];
  char msg[128];
  memset(seen, 0, sizeof seen);
  for (i = 0; i < n; i++) {
    const struct copy_row *r = &copy_oracle[i];
    uint64_t w[4];
    uint8_t encoded[sizeof w];
    capnp_message_t m, view;
    capnp_ptr_t root, list, el;
    capnp_builder_t b;
    capnp_bptr_t slot;
    uint8_t *raw = NULL, *flat = NULL;
    size_t raw_n = 0, flat_n = 0;
    capnp_segment_t seg;
    int nz;
    if (r->esize < SZ_BIT || r->esize > SZ_EIGHT)
      CHECK(0, "copy esize");
    nz = r->pay != 0;
    if (r->mode == 0 || r->mode == 1)
      seen[r->esize][nz][r->mode] = 1;
    CHECK(prim_is_one_word(r->esize, r->count), "copy payload fits one word");
    w[0] = make_struct(0, 0, 1);
    w[1] = make_list(0, r->esize, (uint32_t)r->count);
    w[2] = r->pay;
    CHECK(open_words(encoded, w, 3, 3, &m, &root) == 0, "copy message");
    CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "copy list");
    CHECK(capnp_list_get_struct(&list, 0, &el) == CAPNP_OK, "copy element");
    if (r->mode == 0) {
      capnp_builder_init(&b);
      CHECK(capnp_builder_root(&b, &slot) == CAPNP_OK, "copy root");
      CHECK(capnp_builder_copy_ptr(&slot, &el) == CAPNP_OK, "canonical copy");
      snprintf(msg, sizeof msg, "canon esize %d pay %llx", r->esize,
               (unsigned long long)r->pay);
      CHECK(seg_eq(b.segs[0].data, b.segs[0].words * 8, r), msg);
      capnp_builder_free(&b);
    } else {
      CHECK(capnp_copy_ptr_segment(&el, 1, &raw, &raw_n) == CAPNP_OK,
            "keep size copy");
      snprintf(msg, sizeof msg, "flat element esize %d pay %llx", r->esize,
               (unsigned long long)r->pay);
      CHECK(seg_eq(raw, raw_n, r), msg);
      capnp_message_init(&view);
      seg.data = raw;
      seg.words = raw_n / 8;
      CHECK(capnp_message_from_segments(&view, &seg, 1) == CAPNP_OK,
            "flat view");
      view.depth_limit = 64;
      CHECK(capnp_message_set_root_flat(&view, &flat, &flat_n) == CAPNP_OK,
            "set_root_flat");
      snprintf(msg, sizeof msg, "set_root_flat esize %d pay %llx", r->esize,
               (unsigned long long)r->pay);
      CHECK(flat_n >= 8 && seg_eq(flat + 8, flat_n - 8, r), msg);
      capnp_message_free(&view);
      free(raw);
      free(flat);
    }
    capnp_message_free(&m);
  }
  {
    int esize, nz, mode;
    for (esize = SZ_BIT; esize <= SZ_EIGHT; esize++) {
      for (nz = 0; nz < 2; nz++) {
        for (mode = 0; mode < 2; mode++) {
          snprintf(msg, sizeof msg, "copy coverage esize %d nz %d mode %d",
                   esize, nz, mode);
          CHECK(seen[esize][nz][mode], msg);
        }
      }
    }
  }
}

static int prim_is_one_word(int esize, int count) {
  size_t nbytes = 0;
  if (count < 1)
    return 0;
  if (esize == SZ_BIT)
    nbytes = ((size_t)count + 7u) / 8u;
  else if (esize == SZ_BYTE)
    nbytes = (size_t)count;
  else if (esize == SZ_TWO)
    nbytes = (size_t)count * 2u;
  else if (esize == SZ_FOUR)
    nbytes = (size_t)count * 4u;
  else if (esize == SZ_EIGHT)
    nbytes = (size_t)count * 8u;
  else
    return 0;
  return nbytes > 0 && nbytes <= 8;
}

static uint64_t make_cap(uint32_t index) {
  return 3ull | ((uint64_t)index << 32);
}

static void test_cap_oracle(void) {
  size_t i, n = sizeof cap_oracle / sizeof cap_oracle[0];
  int saw[5][2];
  memset(saw, 0, sizeof saw);
  CHECK(n == 6, "cap oracle rows");
  for (i = 0; i < n; i++) {
    const struct cap_row *r = &cap_oracle[i];
    uint64_t w[4];
    uint8_t encoded[sizeof w];
    capnp_message_t m;
    capnp_ptr_t root, list, el;
    int got;
    char msg[96];
    CHECK(r->depth >= 2 && r->depth <= 4, "cap depth");
    CHECK(r->mode == 0 || r->mode == 1, "cap mode");
    saw[r->depth][r->mode] = 1;
    w[0] = make_struct(0, 0, 1);
    w[1] = make_list(0, SZ_COMP, 1);
    w[2] = make_struct(1, 0, 1);
    w[3] = make_cap(4);
    CHECK(open_words(encoded, w, 4, r->depth, &m, &root) == 0, "cap message");
    CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "cap list");
    got = capnp_list_get_struct(&list, 0, &el);
    if (got != CAPNP_OK) {
      snprintf(msg, sizeof msg, "cap get depth %d mode %d", r->depth, r->mode);
      CHECK(got == r->code, msg);
    } else if (r->mode == 0) {
      capnp_builder_t b;
      capnp_bptr_t slot;
      capnp_builder_init(&b);
      CHECK(capnp_builder_root(&b, &slot) == CAPNP_OK, "cap canon root");
      got = capnp_builder_copy_ptr(&slot, &el);
      snprintf(msg, sizeof msg, "cap canon depth %d", r->depth);
      CHECK(got == r->code, msg);
      capnp_builder_free(&b);
    } else {
      uint8_t *raw = NULL;
      size_t raw_n = 0;
      got = capnp_copy_ptr_segment(&el, 1, &raw, &raw_n);
      snprintf(msg, sizeof msg, "cap setRoot depth %d", r->depth);
      CHECK(got == r->code, msg);
      free(raw);
    }
    capnp_message_free(&m);
  }
  {
    int d, mode;
    for (d = 2; d <= 4; d++) {
      for (mode = 0; mode < 2; mode++) {
        char msg[64];
        snprintf(msg, sizeof msg, "cap coverage depth %d mode %d", d, mode);
        CHECK(saw[d][mode], msg);
      }
    }
  }
}

/* 16-byte List(AnyPointer) and a 24-byte composite list. An element
 * whose word is outside the segment is BOUNDS before the nesting check.
 * Index 0 stays inside and the canonical copy is DEPTH. */
static void test_oob_elem(void) {
  uint64_t ptrw[2];
  uint64_t comp[3];
  uint8_t encoded[sizeof comp];
  capnp_message_t m;
  capnp_ptr_t root, el;
  capnp_builder_t b;
  capnp_bptr_t slot;

  ptrw[0] = 0x0000000e00000001ull;
  ptrw[1] = 0x0000000400000003ull;
  CHECK(ptrw[0] == make_list(0, SZ_PTR, 1), "oob pointer list word");
  CHECK(ptrw[1] == make_cap(4), "oob capability word");
  CHECK(message_at(encoded, ptrw, 2, 2, &m) == 0, "oob pointer message");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "oob pointer root");
  CHECK(capnp_list_get_struct(&root, 1, &el) == CAPNP_ERR_BOUNDS,
        "pointer index 1");
  CHECK(capnp_list_get_struct(&root, 0xffffffffu, &el) == CAPNP_ERR_BOUNDS,
        "pointer index 0xffffffff");
  CHECK(capnp_list_getp(&root, 1, &el) == CAPNP_ERR_BOUNDS, "pointer getp 1");
  CHECK(capnp_list_getp(&root, 0xffffffffu, &el) == CAPNP_ERR_BOUNDS,
        "pointer getp 0xffffffff");
  CHECK(capnp_list_get_struct(&root, 0, &el) == CAPNP_OK, "pointer index 0");
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &slot) == CAPNP_OK, "oob canon slot");
  CHECK(capnp_builder_copy_ptr(&slot, &el) == CAPNP_ERR_DEPTH,
        "pointer index 0 canon");
  el.kind = CAPNP_PK_STRUCT;
  el.word = 2;
  el.dwords = 0;
  el.pwords = 1;
  el.depth_left = 0;
  el.body_byte = 0;
  el.data_bits = 0;
  CHECK(capnp_builder_copy_ptr(&slot, &el) == CAPNP_ERR_BOUNDS,
        "pointer word past the segment");
  capnp_builder_free(&b);
  capnp_message_free(&m);

  comp[0] = make_list(0, SZ_COMP, 1);
  comp[1] = make_struct(1, 0, 1);
  comp[2] = make_cap(4);
  CHECK(comp[0] == 0x0000000f00000001ull, "oob composite list word");
  CHECK(comp[1] == 0x0001000000000004ull, "oob composite tag");
  CHECK(message_at(encoded, comp, 3, 2, &m) == 0, "oob composite message");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "oob composite root");
  CHECK(capnp_list_get_struct(&root, 1, &el) == CAPNP_ERR_BOUNDS,
        "composite index 1");
  CHECK(capnp_list_get_struct(&root, 0xffffffffu, &el) == CAPNP_ERR_BOUNDS,
        "composite index 0xffffffff");
  CHECK(capnp_list_getp(&root, 1, &el) == CAPNP_ERR_BOUNDS,
        "composite getp 1");
  CHECK(capnp_list_getp(&root, 0xffffffffu, &el) == CAPNP_ERR_BOUNDS,
        "composite getp 0xffffffff");
  CHECK(capnp_list_get_struct(&root, 0, &el) == CAPNP_OK, "composite index 0");
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &slot) == CAPNP_OK, "oob composite slot");
  CHECK(capnp_builder_copy_ptr(&slot, &el) == CAPNP_ERR_DEPTH,
        "composite index 0 canon");
  capnp_builder_free(&b);
  capnp_message_free(&m);
}

static void test_zero_oracle(void) {
  size_t i, n = sizeof zero_oracle / sizeof zero_oracle[0];
  uint64_t w[4] = {0x0000001700000001ull, 0x0000000200000004ull, 0x41ull, 0ull};
  uint8_t encoded[sizeof w];
  int saw[3];
  CHECK(n == 3, "zero oracle rows");
  memset(saw, 0, sizeof saw);
  for (i = 0; i < n; i++) {
    const struct zero_row *r = &zero_oracle[i];
    capnp_message_t m;
    uint8_t *canon = NULL;
    uint8_t *flat = NULL;
    size_t canon_n = 0, flat_n = 0;
    int rc;
    char msg[64];
    CHECK(r->depth >= 0 && r->depth <= 2, "zero depth");
    saw[r->depth] = 1;
    CHECK(message_at(encoded, w, 4, r->depth, &m) == 0, "zero message");
    /* A list root is not a struct, so getRoot<AnyStruct> fails as it
     * does for the list_root shape. */
    rc = capnp_canonicalize(&m, &canon, &canon_n);
    snprintf(msg, sizeof msg, "zero canon depth %d", r->depth);
    CHECK(rc == oracle_col("list_root", r->depth, 0), msg);
    CHECK(canon == NULL && canon_n == 0, "zero canon has no bytes");
    free(canon);
    capnp_message_free(&m);
    CHECK(message_at(encoded, w, 4, r->depth, &m) == 0, "zero flat message");
    rc = capnp_message_set_root_flat(&m, &flat, &flat_n);
    snprintf(msg, sizeof msg, "zero flat depth %d", r->depth);
    CHECK(rc == r->code, msg);
    if (rc == CAPNP_OK) {
      const uint64_t expect[4] = {r->w0, r->w1, r->w2, r->w3};
      size_t k;
      /* set_root_flat writes an 8-byte segment table in front of the body. */
      CHECK(flat_n == 8u + (size_t)r->nwords * 8u, "zero flat length");
      for (k = 0; k < (size_t)r->nwords && k < 4; k++) {
        snprintf(msg, sizeof msg, "zero flat word %zu depth %d", k, r->depth);
        CHECK(capnp_load_le64(flat + 8u + k * 8u) == expect[k], msg);
      }
    }
    free(flat);
    capnp_message_free(&m);
  }
  CHECK(saw[0] && saw[1] && saw[2], "zero depths");
}

static void test_data_oracle(void) {
  size_t i, n = sizeof data_oracle / sizeof data_oracle[0];
  uint64_t w[5] = {0x0001000000000000ull, 0x0000000f00000001ull,
                   0x0001000000000004ull, 0x0000001a00000001ull,
                   0x0000000000006968ull};
  uint8_t encoded[sizeof w];
  CHECK(n == 1, "data oracle rows");
  for (i = 0; i < n; i++) {
    const struct data_row *r = &data_oracle[i];
    capnp_message_t m;
    capnp_ptr_t root, list;
    const uint8_t *bytes = NULL;
    size_t len = 0;
    int rc;
    CHECK(message_at(encoded, w, 5, r->depth, &m) == 0, "data message");
    CHECK(capnp_root(&m, &root) == CAPNP_OK, "data root");
    CHECK(capnp_getp(&root, 0, &list) == CAPNP_OK, "data list");
    rc = capnp_list_get_elem_data(&list, 0, &bytes, &len);
    CHECK(rc == r->code, "data element code");
    if (rc == CAPNP_OK) {
      CHECK(len == (size_t)r->len, "data element length");
      CHECK(len > 0 && bytes != NULL && bytes[0] == (uint8_t)r->b0,
            "data element byte");
    }
    capnp_message_free(&m);
  }
}

/* One-word segment. The composite element has one data word and one
 * pointer word, so the pointer word sits past the segment.
 * capnp_list_get_struct returns CAPNP_ERR_BOUNDS before nesting.
 * An in-range capnp_list_getp checks nesting first. A bit list whose
 * word is SIZE_MAX checks nesting before the byte address. */
static void test_ptr_word_order(void) {
  const uint8_t word[8] = {0};
  capnp_segment_t seg;
  capnp_message_t m;
  capnp_ptr_t list, out;

  capnp_message_init(&m);
  seg.data = word;
  seg.words = 1;
  CHECK(capnp_message_from_segments(&m, &seg, 1) == CAPNP_OK, "one word");
  memset(&list, 0, sizeof list);
  list.msg = &m;
  list.kind = CAPNP_PK_LIST;
  list.esize = CAPNP_SZ_COMPOSITE;
  list.dwords = 1;
  list.pwords = 1;
  list.step_words = 2;
  list.count = 1;
  list.depth_left = 5;
  CHECK(capnp_list_get_struct(&list, 0, &out) == CAPNP_ERR_BOUNDS,
        "struct pointer word depth 5");
  CHECK(capnp_list_getp(&list, 0, &out) == CAPNP_OK, "getp pointer word depth 5");
  list.depth_left = 0;
  CHECK(capnp_list_get_struct(&list, 0, &out) == CAPNP_ERR_BOUNDS,
        "struct pointer word depth 0");
  CHECK(capnp_list_getp(&list, 0, &out) == CAPNP_ERR_DEPTH,
        "getp pointer word depth 0");
  list.depth_left = 5;
  CHECK(capnp_list_get_struct(&list, 1, &out) == CAPNP_ERR_BOUNDS,
        "struct index past end");
  CHECK(capnp_list_getp(&list, 1, &out) == CAPNP_ERR_BOUNDS, "getp index past end");

  memset(&list, 0, sizeof list);
  list.msg = &m;
  list.kind = CAPNP_PK_LIST;
  list.esize = CAPNP_SZ_BIT;
  list.word = SIZE_MAX;
  list.count = 1;
  list.depth_left = 0;
  CHECK(capnp_list_get_struct(&list, 0, &out) == CAPNP_ERR_DEPTH,
        "bit SIZE_MAX depth 0");
  list.depth_left = 4;
  CHECK(capnp_list_get_struct(&list, 0, &out) == CAPNP_ERR_BOUNDS,
        "bit SIZE_MAX depth 4");
  capnp_message_free(&m);
}

static void test_nest_oracle(void) {
  check_nest("field", 2, 0, "ptr_struct");
  check_nest("field", 4, 0, "ptr_struct");
  check_nest("root", 2, 1, "ptr_root");
  check_nest("root", 4, 1, "ptr_root");
}

/* setRoot of an AnyPointer copy of a root List(Void) and a root
 * zero-size composite at the default traversal limit of 8388608 words.
 * Cap'n Proto 1.4.0 and 1.6.1 MessageBuilder::setRoot write these
 * bytes, or throw Exceeded message traversal limit. */
static void root_list_set_root(const char *label, const uint8_t *in,
                               size_t in_words, int want,
                               const uint8_t *bytes, size_t nbytes) {
  capnp_segment_t seg;
  capnp_message_t m;
  uint8_t *out = NULL;
  size_t len = 0;
  int rc;
  seg.data = in;
  seg.words = in_words;
  capnp_message_init(&m);
  CHECK(capnp_message_from_segments(&m, &seg, 1) == CAPNP_OK, label);
  m.traversal_left = 8388608ull;
  rc = capnp_message_set_root_flat(&m, &out, &len);
  CHECK(rc == want, label);
  if (want == CAPNP_OK)
    CHECK(out != NULL && len == 8 + nbytes &&
              memcmp(out + 8, bytes, nbytes) == 0,
          label);
  free(out);
  capnp_message_free(&m);
}

static void test_root_list_set_root(void) {
  static const uint8_t void_ok[8] = {0x01, 0x00, 0x00, 0x00,
                                     0xf0, 0xff, 0xff, 0x03};
  static const uint8_t z_ok[16] = {0x01, 0x00, 0x00, 0x00, 0x07, 0x00,
                                   0x00, 0x00, 0xf4, 0xff, 0xff, 0x01,
                                   0x00, 0x00, 0x00, 0x00};
  uint8_t in[16];
  memset(in, 0, sizeof in);
  capnp_store_le64(in, capnp_wp_make_list(0, CAPNP_SZ_VOID, 8388606u));
  root_list_set_root("root void 8388606", in, 1, CAPNP_OK, void_ok,
                     sizeof void_ok);
  capnp_store_le64(in, capnp_wp_make_list(0, CAPNP_SZ_VOID, 8388607u));
  root_list_set_root("root void 8388607", in, 1, CAPNP_ERR_TRAVERSAL, NULL, 0);
  capnp_store_le64(in, capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, 0));
  capnp_store_le64(in + 8, capnp_wp_make_struct(8388605, 0, 0));
  root_list_set_root("root composite 8388605", in, 2, CAPNP_OK, z_ok,
                     sizeof z_ok);
  capnp_store_le64(in + 8, capnp_wp_make_struct(8388606, 0, 0));
  root_list_set_root("root composite 8388606", in, 2, CAPNP_ERR_TRAVERSAL,
                     NULL, 0);
}

int main(void) {
  build_shapes();
  test_root_list_set_root();
  test_table();
  test_dfar_pad();
  test_far_seg();
  test_ptr_word_order();
  test_depth_left_and_data();
  test_bit_oracle();
  test_sweep_oracle();
  test_nest_oracle();
  test_copy_oracle();
  test_cap_oracle();
  test_oob_elem();
  test_zero_oracle();
  test_data_oracle();
  return harness_finish();
}
