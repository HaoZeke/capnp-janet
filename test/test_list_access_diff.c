/* SPDX-License-Identifier: MIT */
/*
 * Struct-list access, struct field reads and data-section stores, run
 * once through calls of the public names (the inline bodies when the
 * headers have them) and once through pointers to the exported symbols.
 * Both runs print the same lines, and those lines must equal
 * test/fixtures/list-access-diff/expected.txt, which is the output of
 * this file built against capnp-janet 0.3.4, before the
 * inline bodies existed.
 *
 * Cases: composite lists, wrong-kind handles, indexes and offsets past
 * the end, primitive, bit, void and pointer lists read as structs, a
 * composite handle without the span record, nesting limits, handles
 * kept after their message was freed and after it was parsed again,
 * multi-segment messages, the poisoned message, and stores at the edge
 * of the segment capacity.
 *
 * Usage: test_list_access_diff [expected.txt]. Without an argument the
 * lines go to stdout.
 */
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>

#include "capnp_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  uint8_t (*u8)(const capnp_ptr_t *, uint32_t, uint8_t);
  uint16_t (*u16)(const capnp_ptr_t *, uint32_t, uint16_t);
  uint32_t (*u32)(const capnp_ptr_t *, uint32_t, uint32_t);
  uint64_t (*u64)(const capnp_ptr_t *, uint32_t, uint64_t);
  float (*f32)(const capnp_ptr_t *, uint32_t, float);
  double (*f64)(const capnp_ptr_t *, uint32_t, double);
  int (*boolean)(const capnp_ptr_t *, uint32_t, int);
  int (*get_struct)(const capnp_ptr_t *, uint32_t, capnp_ptr_t *);
  int (*getp)(const capnp_ptr_t *, uint32_t, capnp_ptr_t *);
  int (*set_u8)(const capnp_bptr_t *, uint32_t, uint8_t);
  int (*set_u16)(const capnp_bptr_t *, uint32_t, uint16_t);
  int (*set_u32)(const capnp_bptr_t *, uint32_t, uint32_t);
  int (*set_u64)(const capnp_bptr_t *, uint32_t, uint64_t);
  int (*set_f32)(const capnp_bptr_t *, uint32_t, float);
  int (*set_f64)(const capnp_bptr_t *, uint32_t, double);
  int (*set_bool)(const capnp_bptr_t *, uint32_t, int);
} ops_t;

static uint8_t m_get_u8(const capnp_ptr_t *s, uint32_t o, uint8_t d) {
  return capnp_get_u8(s, o, d);
}
static uint16_t m_get_u16(const capnp_ptr_t *s, uint32_t o, uint16_t d) {
  return capnp_get_u16(s, o, d);
}
static uint32_t m_get_u32(const capnp_ptr_t *s, uint32_t o, uint32_t d) {
  return capnp_get_u32(s, o, d);
}
static uint64_t m_get_u64(const capnp_ptr_t *s, uint32_t o, uint64_t d) {
  return capnp_get_u64(s, o, d);
}
static float m_get_f32(const capnp_ptr_t *s, uint32_t o, float d) {
  return capnp_get_f32(s, o, d);
}
static double m_get_f64(const capnp_ptr_t *s, uint32_t o, double d) {
  return capnp_get_f64(s, o, d);
}
static int m_get_bool(const capnp_ptr_t *s, uint32_t o, int d) {
  return capnp_get_bool(s, o, d);
}
static int m_list_get_struct(const capnp_ptr_t *l, uint32_t i,
                             capnp_ptr_t *out) {
  return capnp_list_get_struct(l, i, out);
}
static int m_list_getp(const capnp_ptr_t *l, uint32_t i, capnp_ptr_t *out) {
  return capnp_list_getp(l, i, out);
}
static int m_set_u8(const capnp_bptr_t *b, uint32_t o, uint8_t v) {
  return capnp_builder_set_u8(b, o, v);
}
static int m_set_u16(const capnp_bptr_t *b, uint32_t o, uint16_t v) {
  return capnp_builder_set_u16(b, o, v);
}
static int m_set_u32(const capnp_bptr_t *b, uint32_t o, uint32_t v) {
  return capnp_builder_set_u32(b, o, v);
}
static int m_set_u64(const capnp_bptr_t *b, uint32_t o, uint64_t v) {
  return capnp_builder_set_u64(b, o, v);
}
static int m_set_f32(const capnp_bptr_t *b, uint32_t o, float v) {
  return capnp_builder_set_f32(b, o, v);
}
static int m_set_f64(const capnp_bptr_t *b, uint32_t o, double v) {
  return capnp_builder_set_f64(b, o, v);
}
static int m_set_bool(const capnp_bptr_t *b, uint32_t o, int v) {
  return capnp_builder_set_bool(b, o, v);
}

static const ops_t mapped_ops = {
    m_get_u8,  m_get_u16, m_get_u32,  m_get_u64,         m_get_f32,
    m_get_f64, m_get_bool, m_list_get_struct, m_list_getp, m_set_u8,
    m_set_u16, m_set_u32, m_set_u64,  m_set_f32,         m_set_f64,
    m_set_bool,
};

static const ops_t exported_ops = {
    capnp_get_u8,          capnp_get_u16,         capnp_get_u32,
    capnp_get_u64,         capnp_get_f32,         capnp_get_f64,
    capnp_get_bool,        capnp_list_get_struct, capnp_list_getp,
    capnp_builder_set_u8,  capnp_builder_set_u16, capnp_builder_set_u32,
    capnp_builder_set_u64, capnp_builder_set_f32, capnp_builder_set_f64,
    capnp_builder_set_bool,
};

static char *out_buf;
static size_t out_len, out_cap;

static void say(const char *fmt, ...) {
  va_list ap;
  int n;
  for (;;) {
    va_start(ap, fmt);
    n = vsnprintf(out_buf ? out_buf + out_len : NULL,
                  out_buf ? out_cap - out_len : 0, fmt, ap);
    va_end(ap);
    if (n < 0)
      exit(2);
    if (out_buf && out_len + (size_t)n < out_cap) {
      out_len += (size_t)n;
      return;
    }
    out_cap = out_cap ? out_cap * 2 + (size_t)n : 65536;
    out_buf = realloc(out_buf, out_cap);
    if (!out_buf)
      exit(2);
  }
}

static void die(const char *what) {
  fprintf(stderr, "setup failed: %s\n", what);
  exit(2);
}

static const capnp_message_t *cur_msg;

static const char *msg_name(const capnp_message_t *m) {
  if (!m)
    return "null";
  if (m == &capnp_poison_msg)
    return "poison";
  if (m == cur_msg)
    return "cur";
  return "other";
}

static void dump_ptr(const char *label, int rc, const capnp_ptr_t *p) {
  say("%s rc=%d", label, rc);
  if (rc == CAPNP_OK)
    say(" msg=%s seg=%u word=%zu kind=%d dw=%u pw=%u es=%d n=%u step=%zu "
        "bb=%u bits=%u depth=%d",
        msg_name(p->msg), p->seg, p->word, p->kind, p->dwords, p->pwords,
        p->esize, p->count, p->step_words, p->body_byte, p->data_bits,
        p->depth_left);
  say("\n");
}

static const uint32_t byte_offs[] = {0u,  1u,  2u,  4u,  7u,   8u,  12u,
                                     13u, 14u, 15u, 16u, 100u, UINT32_MAX - 3u,
                                     UINT32_MAX};
static const uint32_t bit_offs[] = {0u,  1u,   7u,   8u,   63u,        64u,
                                    65u, 127u, 128u, 130u, UINT32_MAX};
#define N_OF(a) (sizeof(a) / sizeof((a)[0]))

static void dump_fields(const ops_t *o, const char *label,
                        const capnp_ptr_t *s) {
  size_t i;
  for (i = 0; i < N_OF(byte_offs); i++) {
    uint32_t off = byte_offs[i];
    float f = o->f32(s, off, 1.5f);
    double d = o->f64(s, off, -2.25);
    uint32_t fb;
    uint64_t db;
    memcpy(&fb, &f, sizeof fb);
    memcpy(&db, &d, sizeof db);
    say("%s off=%u u8=%u u16=%u u32=%u u64=%llu f32=%08x f64=%016llx\n", label,
        off, o->u8(s, off, 0xa5), o->u16(s, off, 0xbeef),
        o->u32(s, off, 0xdeadbeefu),
        (unsigned long long)o->u64(s, off, 0x1122334455667788ull), fb,
        (unsigned long long)db);
  }
  for (i = 0; i < N_OF(bit_offs); i++)
    say("%s bit=%u b0=%d b1=%d\n", label, bit_offs[i],
        o->boolean(s, bit_offs[i], 0), o->boolean(s, bit_offs[i], 1));
}

static void dump_element(const ops_t *o, const char *label,
                         const capnp_ptr_t *list, uint32_t index, int fields) {
  capnp_ptr_t el, gp;
  char sub[160];
  int rc;
  memset(&el, 0x5a, sizeof el);
  rc = o->get_struct(list, index, &el);
  snprintf(sub, sizeof sub, "%s[%u] get_struct", label, index);
  dump_ptr(sub, rc, &el);
  if (rc == CAPNP_OK && fields) {
    capnp_ptr_t child;
    const char *text = NULL;
    size_t len = 0;
    snprintf(sub, sizeof sub, "%s[%u]", label, index);
    dump_fields(o, sub, &el);
    rc = capnp_getp(&el, 0, &child);
    snprintf(sub, sizeof sub, "%s[%u] getp0", label, index);
    dump_ptr(sub, rc, &child);
    rc = capnp_get_text(&el, 0, &text, &len);
    say("%s[%u] text rc=%d len=%zu s=%s\n", label, index, rc, len,
        rc == CAPNP_OK && text ? text : "-");
  }
  memset(&gp, 0x5a, sizeof gp);
  rc = o->getp(list, index, &gp);
  snprintf(sub, sizeof sub, "%s[%u] getp", label, index);
  dump_ptr(sub, rc, &gp);
}

static const uint32_t indexes[] = {0u, 1u, 2u, 3u, 4u, 5u, 6u, 1000u,
                                   UINT32_MAX};

static void dump_list(const ops_t *o, const char *label,
                      const capnp_ptr_t *list) {
  size_t i;
  dump_ptr(label, CAPNP_OK, list);
  for (i = 0; i < N_OF(indexes); i++)
    dump_element(o, label, list, indexes[i], 1);
}

/* Root: struct with 1 data word and 3 pointers. Pointer 0 is a
 * composite List(Item) of 5 elements with 2 data words and 1 pointer,
 * pointer 1 is a List(Text) and pointer 2 is a struct. */
static void build_items(capnp_builder_t *b, uint32_t n) {
  capnp_bptr_t root, body, first, e, inner;
  uint32_t i;
  if (capnp_builder_root(b, &root) || capnp_builder_struct(&root, 1, 3, &body))
    die("root");
  capnp_builder_set_u64(&body, 0, 0x0102030405060708ull);
  if (capnp_builder_set_list_struct(&body, 1, 0, n, 2, 1, &first))
    die("items");
  for (i = 0; i < n; i++) {
    char t[32];
    e = first;
    e.word = first.word + (size_t)i * 3u;
    capnp_builder_set_u64(&e, 0, 0x8070605040302010ull + i);
    capnp_builder_set_u8(&e, 8, (uint8_t)(0xf0u + i));
    capnp_builder_set_u16(&e, 10, (uint16_t)(0x1234u + i));
    capnp_builder_set_f32(&e, 12, 0.5f + (float)i);
    capnp_builder_set_bool(&e, 127, (int)(i & 1u));
    snprintf(t, sizeof t, "item-%u", i);
    if (i != 2 && capnp_builder_set_text(&e, 2, 0, t, strlen(t)))
      die("item text");
  }
  {
    const char *texts[] = {"a", "bc", "def"};
    if (capnp_builder_set_list_text(&body, 1, 1, texts, 3))
      die("text list");
  }
  if (capnp_builder_slot(&body, 1, 2, &inner) ||
      capnp_builder_struct(&inner, 1, 0, &e))
    die("inner");
  capnp_builder_set_f64(&e, 0, 3.75);
}

static uint8_t *serialize(capnp_builder_t *b, size_t *len) {
  uint8_t *out = NULL;
  if (capnp_builder_serialize(b, &out, len))
    die("serialize");
  capnp_builder_free(b);
  return out;
}

static void case_composite(const ops_t *o, const char *tag, size_t first_words) {
  capnp_builder_t b;
  capnp_message_t m;
  capnp_ptr_t root, list, texts, inner, copy;
  uint8_t *flat;
  size_t len;
  char label[96];
  int rc, limit;

  capnp_builder_init_sized(&b, first_words);
  build_items(&b, 5);
  flat = serialize(&b, &len);
  capnp_message_init(&m);
  cur_msg = &m;
  if (capnp_message_view_flat(&m, flat, len) || capnp_root(&m, &root))
    die("view");
  say("%s nsegs=%u\n", tag, m.nsegs);
  snprintf(label, sizeof label, "%s root", tag);
  dump_ptr(label, CAPNP_OK, &root);
  dump_fields(o, label, &root);
  rc = capnp_getp(&root, 0, &list);
  snprintf(label, sizeof label, "%s items", tag);
  if (rc)
    die("items getp");
  dump_list(o, label, &list);

  snprintf(label, sizeof label, "%s texts", tag);
  if (capnp_getp(&root, 1, &texts))
    die("texts getp");
  dump_list(o, label, &texts);

  /* Wrong kinds: a struct used as a list, a list used as a struct, a
   * null pointer, a capability-free null slot and NULL handles. */
  rc = capnp_getp(&root, 2, &inner);
  snprintf(label, sizeof label, "%s inner", tag);
  dump_ptr(label, rc, &inner);
  dump_element(o, label, &inner, 0, 0);
  snprintf(label, sizeof label, "%s list-as-struct", tag);
  dump_fields(o, label, &list);
  {
    capnp_ptr_t nul;
    rc = capnp_getp(&root, 7, &nul);
    snprintf(label, sizeof label, "%s nullslot", tag);
    dump_ptr(label, rc, &nul);
    dump_fields(o, label, &nul);
    dump_element(o, label, &nul, 0, 0);
  }
  {
    capnp_ptr_t el;
    int r0, r1, r2, r3;
    snprintf(label, sizeof label, "%s nullhandle", tag);
    dump_fields(o, label, NULL);
    r0 = o->get_struct(NULL, 0, &el);
    r1 = o->getp(NULL, 0, &el);
    r2 = o->get_struct(&list, 0, NULL);
    r3 = o->getp(&list, 0, NULL);
    say("%s get_struct(NULL)=%d getp(NULL)=%d get_struct(out NULL)=%d "
        "getp(out NULL)=%d\n",
        label, r0, r1, r2, r3);
  }

  /* The same list without the span record, then with a word past the
   * segment, a step of zero and a segment index past the table. */
  copy = list;
  copy.body_byte = 0;
  snprintf(label, sizeof label, "%s nospan", tag);
  dump_list(o, label, &copy);
  copy = list;
  copy.body_byte = 0;
  copy.word = m.segs[list.seg].words - 2u;
  snprintf(label, sizeof label, "%s nospan-tail", tag);
  dump_list(o, label, &copy);
  copy = list;
  copy.step_words = 0;
  snprintf(label, sizeof label, "%s step0", tag);
  dump_list(o, label, &copy);
  copy = list;
  copy.body_byte = 0;
  copy.seg = m.nsegs;
  snprintf(label, sizeof label, "%s badseg", tag);
  dump_list(o, label, &copy);
  {
    capnp_ptr_t el;
    if (o->get_struct(&list, 1, &el))
      die("el");
    el.seg = m.nsegs;
    snprintf(label, sizeof label, "%s el-badseg", tag);
    dump_fields(o, label, &el);
    if (o->get_struct(&list, 1, &el))
      die("el");
    el.word = m.segs[el.seg].words - 1u;
    snprintf(label, sizeof label, "%s el-tail", tag);
    dump_fields(o, label, &el);
    el.word = m.segs[el.seg].words;
    snprintf(label, sizeof label, "%s el-end", tag);
    dump_fields(o, label, &el);
    el.word = SIZE_MAX / 2u;
    snprintf(label, sizeof label, "%s el-far", tag);
    dump_fields(o, label, &el);
    el.word = SIZE_MAX;
    snprintf(label, sizeof label, "%s el-max", tag);
    dump_fields(o, label, &el);
    if (o->get_struct(&list, 1, &el))
      die("el");
    el.body_byte = 5;
    snprintf(label, sizeof label, "%s el-bb5", tag);
    dump_fields(o, label, &el);
    el.word = m.segs[el.seg].words - 1u;
    snprintf(label, sizeof label, "%s el-tail-bb5", tag);
    dump_fields(o, label, &el);
    if (o->get_struct(&list, 1, &el))
      die("el");
    el.data_bits = 12;
    snprintf(label, sizeof label, "%s el-bits12", tag);
    dump_fields(o, label, &el);
    if (o->get_struct(&list, 1, &el))
      die("el");
    el.msg = NULL;
    snprintf(label, sizeof label, "%s el-nomsg", tag);
    dump_fields(o, label, &el);
  }

  /* Nesting: a smaller depth_limit leaves the list with less depth. */
  capnp_message_free(&m);
  for (limit = 0; limit <= 3; limit++) {
    capnp_message_init(&m);
    if (capnp_message_view_flat(&m, flat, len))
      die("view depth");
    m.depth_limit = limit;
    rc = capnp_root(&m, &root);
    snprintf(label, sizeof label, "%s depth%d root", tag, limit);
    dump_ptr(label, rc, &root);
    if (rc == CAPNP_OK) {
      rc = capnp_getp(&root, 0, &list);
      snprintf(label, sizeof label, "%s depth%d items", tag, limit);
      dump_ptr(label, rc, &list);
      if (rc == CAPNP_OK) {
        dump_element(o, label, &list, 0, 1);
        dump_element(o, label, &list, 9, 0);
        copy = list;
        copy.body_byte = 0;
        snprintf(label, sizeof label, "%s depth%d nospan", tag, limit);
        dump_element(o, label, &copy, 0, 0);
      }
    }
    capnp_message_free(&m);
  }
  free(flat);
  cur_msg = NULL;
}

/* Lists of each element size read as structs. */
static void case_upgrade(const ops_t *o) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  capnp_message_t m;
  capnp_ptr_t r, l;
  uint8_t *flat;
  size_t len;
  uint16_t i;
  static const uint8_t u8s[] = {1, 2, 3, 0xff, 0x80, 7, 9, 11, 13};
  static const uint16_t u16s[] = {0x0102, 0xfffe, 3, 4, 5};
  static const uint32_t u32s[] = {0x01020304u, 0xfffffffeu, 5u, 6u, 7u};
  static const uint64_t u64s[] = {0x0102030405060708ull, 2u, 3u, 4u, 5u};
  static const uint8_t bits[] = {1, 0, 1, 1, 0, 0, 0, 1, 1, 0, 1};
  static const char *const texts[] = {"x", "yz", "", "w", "v"};
  static const char *const names[] = {"u8",   "u16",  "u32", "u64",
                                      "bool", "void", "text"};

  capnp_builder_init(&b);
  if (capnp_builder_root(&b, &root) || capnp_builder_struct(&root, 0, 7, &body))
    die("upgrade root");
  if (capnp_builder_set_list_u8(&body, 0, 0, u8s, N_OF(u8s)) ||
      capnp_builder_set_list_u16(&body, 0, 1, u16s, N_OF(u16s)) ||
      capnp_builder_set_list_u32(&body, 0, 2, u32s, N_OF(u32s)) ||
      capnp_builder_set_list_u64(&body, 0, 3, u64s, N_OF(u64s)) ||
      capnp_builder_set_list_bool(&body, 0, 4, bits, N_OF(bits)) ||
      capnp_builder_set_list_void(&body, 0, 5, 4) ||
      capnp_builder_set_list_text(&body, 0, 6, texts, N_OF(texts)))
    die("upgrade lists");
  flat = serialize(&b, &len);
  capnp_message_init(&m);
  cur_msg = &m;
  if (capnp_message_view_flat(&m, flat, len) || capnp_root(&m, &r))
    die("upgrade view");
  for (i = 0; i < 7; i++) {
    char label[32];
    if (capnp_getp(&r, i, &l))
      die("upgrade getp");
    snprintf(label, sizeof label, "up-%s", names[i]);
    dump_list(o, label, &l);
  }
  capnp_message_free(&m);
  free(flat);
  cur_msg = NULL;
}

/* Handles kept after capnp_message_free, then after the same message
 * struct parses a smaller and then a larger message. */
static void case_stale(const ops_t *o) {
  capnp_builder_t b;
  capnp_message_t m;
  capnp_ptr_t root, list, el, el4;
  uint8_t *big, *small;
  size_t big_len, small_len;

  capnp_builder_init(&b);
  build_items(&b, 5);
  big = serialize(&b, &big_len);
  capnp_builder_init(&b);
  build_items(&b, 1);
  small = serialize(&b, &small_len);

  capnp_message_init(&m);
  cur_msg = &m;
  if (capnp_message_from_flat(&m, big, big_len) || capnp_root(&m, &root) ||
      capnp_getp(&root, 0, &list) || o->get_struct(&list, 1, &el) ||
      o->get_struct(&list, 4, &el4))
    die("stale setup");
  dump_fields(o, "stale-live el1", &el);
  capnp_message_free(&m);
  dump_list(o, "stale-freed items", &list);
  dump_fields(o, "stale-freed el1", &el);
  dump_fields(o, "stale-freed el4", &el4);
  dump_fields(o, "stale-freed root", &root);

  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, small, small_len))
    die("stale small");
  dump_list(o, "stale-small items", &list);
  dump_fields(o, "stale-small el1", &el);
  dump_fields(o, "stale-small el4", &el4);
  if (capnp_message_view_flat(&m, big, big_len))
    die("stale big");
  dump_list(o, "stale-big items", &list);
  dump_fields(o, "stale-big el4", &el4);
  capnp_message_free(&m);
  free(big);
  free(small);
  cur_msg = NULL;
}

/* A list in segment 1 behind a far pointer, and the same words given to
 * capnp_message_from_segments. */
static void case_multiseg(const ops_t *o) {
  capnp_builder_t b;
  capnp_bptr_t root, body, first, e;
  capnp_message_t m;
  capnp_ptr_t r, l;
  capnp_segment_t segs[4];
  uint8_t *flat;
  size_t len;
  uint32_t i, n;

  capnp_builder_init_sized(&b, 2);
  if (capnp_builder_root(&b, &root) || capnp_builder_struct(&root, 0, 1, &body) ||
      capnp_builder_set_list_struct(&body, 0, 0, 6, 1, 0, &first))
    die("multiseg build");
  for (i = 0; i < 6; i++) {
    e = first;
    e.word = first.word + i;
    capnp_builder_set_u64(&e, 0, 1000u + i);
  }
  n = capnp_builder_nsegs(&b);
  if (n > 4)
    die("multiseg nsegs");
  flat = serialize(&b, &len);
  capnp_message_init(&m);
  cur_msg = &m;
  if (capnp_message_view_flat(&m, flat, len) || capnp_root(&m, &r) ||
      capnp_getp(&r, 0, &l))
    die("multiseg view");
  say("multiseg nsegs=%u\n", m.nsegs);
  dump_list(o, "multiseg items", &l);
  for (i = 0; i < m.nsegs; i++)
    segs[i] = m.segs[i];
  n = m.nsegs;
  {
    capnp_message_t m2;
    capnp_message_init(&m2);
    cur_msg = &m2;
    if (capnp_message_from_segments(&m2, segs, n) || capnp_root(&m2, &r) ||
        capnp_getp(&r, 0, &l))
      die("multiseg segments");
    dump_list(o, "segments items", &l);
    capnp_message_free(&m2);
  }
  capnp_message_free(&m);
  free(flat);
  cur_msg = NULL;
}

/* rpc.c++ refuses a call's params; the read sets capnp_poison_read. */
static void case_poison(const ops_t *o) {
  capnp_ptr_t p, el;
  int kinds[] = {CAPNP_PK_NULL, CAPNP_PK_STRUCT, CAPNP_PK_LIST};
  size_t k;
  for (k = 0; k < N_OF(kinds); k++) {
    char label[48];
    memset(&p, 0, sizeof p);
    p.msg = &capnp_poison_msg;
    p.kind = kinds[k];
    p.dwords = 1;
    p.esize = CAPNP_SZ_COMPOSITE;
    p.count = 2;
    p.step_words = 1;
    p.body_byte = 1;
    p.depth_left = 4;
#define POISON_READ(expr)                                                      \
  do {                                                                         \
    unsigned long long v_;                                                     \
    capnp_poison_read = 0;                                                     \
    v_ = (unsigned long long)(expr);                                           \
    say("%s %s -> %llu flag=%d\n", label, #expr, v_, capnp_poison_read);      \
  } while (0)
    snprintf(label, sizeof label, "poison kind%d", kinds[k]);
    POISON_READ(o->u8(&p, 0, 3));
    POISON_READ(o->u16(&p, 0, 3));
    POISON_READ(o->u32(&p, 0, 3));
    POISON_READ(o->u64(&p, 0, 3));
    POISON_READ((uint64_t)o->f32(&p, 0, 3.0f));
    POISON_READ((uint64_t)o->f64(&p, 0, 3.0));
    POISON_READ(o->boolean(&p, 0, 1));
    POISON_READ(o->get_struct(&p, 0, &el));
    POISON_READ(o->getp(&p, 0, &el));
    POISON_READ(capnp_getp(&p, 0, &el));
#undef POISON_READ
  }
}

static void dump_bytes(const char *label, const uint8_t *p, size_t n) {
  size_t i;
  say("%s len=%zu ", label, n);
  for (i = 0; i < n; i++)
    say("%02x", p[i]);
  say("\n");
}

static void case_build(const ops_t *o) {
  capnp_builder_t b;
  capnp_bptr_t root, body, bad, first, e;
  uint8_t *flat;
  size_t len, i;
  int r[6];
  static const uint32_t offs[] = {0u,  1u,  4u,  8u,  9u,          16u,
                                  24u, 28u, 29u, 30u, 31u,         32u,
                                  40u, 100u, UINT32_MAX - 7u, UINT32_MAX};
  static const uint32_t bitv[] = {0u, 5u, 63u, 64u, 190u, 255u, 256u,
                                  UINT32_MAX};

  /* 4 words of capacity: root pointer, 2-word body, 1 spare word. */
  capnp_builder_init_sized(&b, 4);
  if (capnp_builder_root(&b, &root) || capnp_builder_struct(&root, 2, 0, &body))
    die("build root");
  /* Arguments are evaluated in an unspecified order, so every store
   * runs in its own statement. */
  for (i = 0; i < N_OF(offs); i++) {
    uint32_t off = offs[i];
    r[0] = o->set_u8(&body, off, (uint8_t)(0x10u + i));
    r[1] = o->set_u16(&body, off, (uint16_t)(0x2000u + i));
    r[2] = o->set_u32(&body, off, 0x30000000u + (uint32_t)i);
    r[3] = o->set_u64(&body, off, 0x4000000000000000ull + i);
    r[4] = o->set_f32(&body, off, 1.25f + (float)i);
    r[5] = o->set_f64(&body, off, -0.5 - (double)i);
    say("set off=%u u8=%d u16=%d u32=%d u64=%d f32=%d f64=%d\n", off, r[0],
        r[1], r[2], r[3], r[4], r[5]);
  }
  for (i = 0; i < N_OF(bitv); i++) {
    r[0] = o->set_bool(&body, bitv[i], 1);
    r[1] = o->set_bool(&body, bitv[i], 0);
    r[2] = o->set_bool(&body, bitv[i], 1);
    say("set bit=%u t=%d f=%d t=%d\n", bitv[i], r[0], r[1], r[2]);
  }
  say("seg0 used=%zu cap=%zu\n", b.segs[0].words, b.segs[0].cap);
  dump_bytes("seg0 raw", b.segs[0].data, b.segs[0].cap * CAPNP_WORD_BYTES);

  bad = body;
  bad.b = NULL;
  r[0] = o->set_u64(&bad, 0, 1);
  r[1] = o->set_u8(&bad, 0, 1);
  r[2] = o->set_bool(&bad, 0, 1);
  say("bad b=NULL %d %d %d\n", r[0], r[1], r[2]);
  r[0] = o->set_u64(NULL, 0, 1);
  r[1] = o->set_u32(NULL, 0, 1);
  r[2] = o->set_bool(NULL, 0, 1);
  say("bad body=NULL %d %d %d\n", r[0], r[1], r[2]);
  bad = body;
  bad.seg = 1;
  r[0] = o->set_u64(&bad, 0, 1);
  r[1] = o->set_u16(&bad, 0, 1);
  say("bad seg=1 %d %d\n", r[0], r[1]);
  bad = body;
  bad.word = 3;
  r[0] = o->set_u64(&bad, 0, 1);
  r[1] = o->set_u64(&bad, 1, 1);
  r[2] = o->set_u8(&bad, 7, 1);
  say("bad word=3 %d %d %d\n", r[0], r[1], r[2]);
  bad.word = 4;
  r[0] = o->set_u64(&bad, 0, 1);
  r[1] = o->set_u8(&bad, 0, 1);
  say("bad word=4 %d %d\n", r[0], r[1]);
  bad.word = 5;
  say("bad word=5 %d\n", o->set_u8(&bad, 0, 1));
  bad.word = SIZE_MAX / 8u;
  say("bad word=max/8 %d\n", o->set_u64(&bad, 0, 1));
  bad.word = SIZE_MAX;
  r[0] = o->set_u64(&bad, 0, 1);
  r[1] = o->set_f64(&bad, 8, 1.0);
  say("bad word=max %d %d\n", r[0], r[1]);
  flat = serialize(&b, &len);
  dump_bytes("build scalars", flat, len);
  free(flat);

  /* Struct list in segment 1, one store per element. */
  capnp_builder_init_sized(&b, 2);
  if (capnp_builder_root(&b, &root) || capnp_builder_struct(&root, 0, 1, &body) ||
      capnp_builder_set_list_struct(&body, 0, 0, 9, 1, 0, &first))
    die("build items");
  e = first;
  for (i = 0; i < 9; i++) {
    e.word = first.word + i;
    say("item %zu rc=%d\n", i, o->set_u64(&e, 0, (uint64_t)i * 3u + 1u));
  }
  e.word = first.word + 9;
  say("item 9 rc=%d\n", o->set_u64(&e, 0, 99));
  e.word = first.word + 1000;
  say("item 1000 rc=%d\n", o->set_u64(&e, 0, 99));
  flat = serialize(&b, &len);
  dump_bytes("build items", flat, len);
  free(flat);
}

static void run_all(const ops_t *o) {
  case_composite(o, "flat", 1024);
  case_composite(o, "far", 3);
  case_upgrade(o);
  case_stale(o);
  case_multiseg(o);
  case_poison(o);
  case_build(o);
}

static char *slurp(const char *path, size_t *n) {
  FILE *f = fopen(path, "rb");
  char *buf;
  long len;
  if (!f)
    return NULL;
  fseek(f, 0, SEEK_END);
  len = ftell(f);
  fseek(f, 0, SEEK_SET);
  buf = malloc((size_t)len + 1);
  if (!buf || fread(buf, 1, (size_t)len, f) != (size_t)len) {
    fclose(f);
    free(buf);
    return NULL;
  }
  fclose(f);
  buf[len] = 0;
  *n = (size_t)len;
  return buf;
}

static void first_diff(const char *a, size_t na, const char *b, size_t nb) {
  size_t i = 0, line = 1, start = 0;
  while (i < na && i < nb && a[i] == b[i]) {
    if (a[i] == '\n') {
      line++;
      start = i + 1;
    }
    i++;
  }
  fprintf(stderr, "first difference at line %zu:\n  got:  %.*s\n", line,
          (int)strcspn(a + start, "\n"), a + start);
  if (start < nb)
    fprintf(stderr, "  want: %.*s\n", (int)strcspn(b + start, "\n"), b + start);
}

int main(int argc, char **argv) {
  char *mapped, *exported, *want;
  size_t mapped_len, exported_len, want_len = 0;

  run_all(&mapped_ops);
  mapped = out_buf;
  mapped_len = out_len;
  out_buf = NULL;
  out_len = out_cap = 0;
  run_all(&exported_ops);
  exported = out_buf;
  exported_len = out_len;

  if (mapped_len != exported_len || memcmp(mapped, exported, mapped_len)) {
    fprintf(stderr, "inline and exported paths differ\n");
    first_diff(mapped, mapped_len, exported, exported_len);
    return 1;
  }
  if (argc < 2) {
    fwrite(mapped, 1, mapped_len, stdout);
    free(mapped);
    free(exported);
    return 0;
  }
  want = slurp(argv[1], &want_len);
  if (!want) {
    fprintf(stderr, "cannot read %s\n", argv[1]);
    return 1;
  }
  if (want_len != mapped_len || memcmp(want, mapped, mapped_len)) {
    fprintf(stderr, "output differs from %s\n", argv[1]);
    first_diff(mapped, mapped_len, want, want_len);
    return 1;
  }
  printf("%zu bytes match\n", mapped_len);
  free(mapped);
  free(exported);
  free(want);
  return 0;
}
