/* Malformed-message and nesting-limit regressions. */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__SANITIZE_ADDRESS__)
size_t __sanitizer_get_current_allocated_bytes(void);
#else
#include <malloc.h>
#endif

static void test_truncated_framing(void) {
  capnp_message_t m = {0};
  uint8_t tiny[4] = {0, 0, 0, 0};
  uint8_t short_table[8] = {1, 0, 0, 0, 1, 0, 0, 0};

  CHECK(capnp_message_from_flat(&m, tiny, sizeof(tiny)) == CAPNP_ERR_FRAMING,
        "four bytes is not a frame");
  capnp_message_free(&m);
  /* segmentCountMinusOne = 1 claims two segments but the size table is short. */
  CHECK(capnp_message_from_flat(&m, short_table, sizeof(short_table)) ==
            CAPNP_ERR_FRAMING,
        "truncated segment table");
  capnp_message_free(&m);
}

static void test_inline_struct_out_of_bounds(void) {
  uint8_t seg[8];
  capnp_segment_t s;
  capnp_message_t m = {0};
  capnp_ptr_t root;

  /* Offset 0 puts a 4-word body past this one-word segment. */
  capnp_store_le64(seg, capnp_wp_make_struct(0, 4, 0));
  s.data = seg;
  s.words = 1;
  CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "view");
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_BOUNDS, "struct body past end");
  capnp_message_free(&m);
}

static void test_double_far_struct_out_of_bounds(void) {
  uint8_t seg0[8], seg1[16], seg2[8];
  capnp_segment_t segs[3];
  capnp_message_t m = {0};
  capnp_ptr_t root;

  capnp_store_le64(seg0, capnp_wp_make_far(1, 0, 1));
  capnp_store_le64(seg1, capnp_wp_make_far(0, 5, 2));
  capnp_store_le64(seg1 + 8, capnp_wp_make_struct(0, 1, 0));
  capnp_store_le64(seg2, 1);
  segs[0].data = seg0;
  segs[0].words = 1;
  segs[1].data = seg1;
  segs[1].words = 2;
  segs[2].data = seg2;
  segs[2].words = 1;
  CHECK(capnp_message_from_segments(&m, segs, 3) == CAPNP_OK, "view");
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_BOUNDS,
        "double-far body past the target segment");
  capnp_message_free(&m);
}

static void test_double_far_list_out_of_bounds(void) {
  uint8_t seg0[8], seg1[16], seg2[8];
  capnp_segment_t segs[3];
  capnp_message_t m = {0};
  capnp_ptr_t root;

  capnp_store_le64(seg0, capnp_wp_make_far(1, 0, 1));
  capnp_store_le64(seg1, capnp_wp_make_far(0, 4, 2));
  capnp_store_le64(seg1 + 8, capnp_wp_make_list(0, CAPNP_SZ_BYTE, 32));
  memset(seg2, 0, sizeof(seg2));
  segs[0].data = seg0;
  segs[0].words = 1;
  segs[1].data = seg1;
  segs[1].words = 2;
  segs[2].data = seg2;
  segs[2].words = 1;
  CHECK(capnp_message_from_segments(&m, segs, 3) == CAPNP_OK, "view");
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_BOUNDS,
        "double-far list past the target segment");
  capnp_message_free(&m);
}

static void test_negative_composite_count(void) {
  uint8_t seg[16];
  capnp_segment_t s;
  capnp_message_t m = {0};
  capnp_ptr_t root;

  /* List of 1 word whose composite tag claims a negative element count. */
  capnp_store_le64(seg, capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, 1));
  capnp_store_le64(seg + 8, capnp_wp_make_struct(-1, 1, 0));
  s.data = seg;
  s.words = 2;
  CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "view");
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_BOUNDS, "negative element count");
  capnp_message_free(&m);
}

static void test_depth_limit_and_cycle(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body, slot, cur;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t p;
  int i, rc;
  uint8_t cycle[16];
  capnp_segment_t s;

  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK, "top");
  cur = body;
  for (i = 0; i < 6; i++) {
    capnp_bptr_t next;
    CHECK(capnp_builder_slot(&cur, 0, 0, &slot) == CAPNP_OK, "slot");
    CHECK(capnp_builder_struct(&slot, 0, 1, &next) == CAPNP_OK, "next");
    cur = next;
  }
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "parse");
  free(flat);
  m.depth_limit = 4;
  CHECK(capnp_root(&m, &p) == CAPNP_OK, "root read");
  for (i = 0; i < 3; i++) {
    rc = capnp_getp(&p, 0, &p);
    CHECK(rc == CAPNP_OK, "follow within limit");
  }
  CHECK(capnp_getp(&p, 0, &p) == CAPNP_ERR_DEPTH, "follow past limit");
  capnp_message_free(&m);

  /* A struct pointer whose body is its own word. Walking it must stop. */
  capnp_store_le64(cycle, capnp_wp_make_struct(0, 0, 1));
  capnp_store_le64(cycle + 8, capnp_wp_make_struct(-1, 0, 1));
  s.data = cycle;
  s.words = 2;
  CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "cycle view");
  m.depth_limit = 8;
  CHECK(capnp_root(&m, &p) == CAPNP_OK, "cycle root");
  for (i = 0; i < 16; i++) {
    rc = capnp_getp(&p, 0, &p);
    if (rc == CAPNP_ERR_DEPTH)
      break;
  }
  CHECK(rc == CAPNP_ERR_DEPTH, "cycle hits the depth limit");
  capnp_message_free(&m);
}

/* C++ checks the nesting limit only when it lands a struct or a list.
 * A struct that may follow nothing further still reads a null pointer and
 * its Text, directly or through a far pointer. */
static void test_blob_at_depth_limit(void) {
  uint8_t near_seg[32], far0[24], far1[16];
  capnp_segment_t segs[2];
  capnp_message_t m = {0};
  capnp_ptr_t root, next, list;
  const char *t = NULL;
  size_t n = 0;

  capnp_store_le64(near_seg, capnp_wp_make_struct(0, 0, 2));
  capnp_store_le64(near_seg + 8, 0);
  capnp_store_le64(near_seg + 16, capnp_wp_make_list(0, CAPNP_SZ_BYTE, 4));
  memcpy(near_seg + 24, "end\0\0\0\0\0", 8);
  segs[0].data = near_seg;
  segs[0].words = 4;
  CHECK(capnp_message_from_segments(&m, segs, 1) == CAPNP_OK, "near view");
  m.depth_limit = 1;
  CHECK(capnp_root(&m, &root) == CAPNP_OK && root.depth_left == 0,
        "near root at the limit");
  CHECK(capnp_getp(&root, 0, &next) == CAPNP_OK &&
            next.kind == CAPNP_PK_NULL,
        "null pointer at the limit");
  CHECK(capnp_get_text(&root, 1, &t, &n) == CAPNP_OK && n == 3 &&
            memcmp(t, "end", 3) == 0,
        "text at the limit");
  CHECK(capnp_getp(&root, 1, &list) == CAPNP_ERR_DEPTH,
        "a list past the limit still fails");
  capnp_message_free(&m);

  capnp_store_le64(far0, capnp_wp_make_struct(0, 0, 2));
  capnp_store_le64(far0 + 8, 0);
  capnp_store_le64(far0 + 16, capnp_wp_make_far(0, 0, 1));
  capnp_store_le64(far1, capnp_wp_make_list(0, CAPNP_SZ_BYTE, 4));
  memcpy(far1 + 8, "end\0\0\0\0\0", 8);
  segs[0].data = far0;
  segs[0].words = 3;
  segs[1].data = far1;
  segs[1].words = 2;
  CHECK(capnp_message_from_segments(&m, segs, 2) == CAPNP_OK, "far view");
  m.depth_limit = 1;
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "far root");
  t = NULL;
  CHECK(capnp_get_text(&root, 1, &t, &n) == CAPNP_OK && n == 3 &&
            memcmp(t, "end", 3) == 0,
        "far text at the limit");
  capnp_message_free(&m);
}

static void test_builder_offset_overflow(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r;

  capnp_builder_init_sized(&b, 2);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 1, 0, &body) == CAPNP_OK, "struct");
  CHECK(capnp_builder_set_u8(&body, UINT32_MAX, 0x11) == CAPNP_ERR_BOUNDS,
        "u8 offset wraps");
  CHECK(capnp_builder_set_u32(&body, UINT32_MAX - 2u, 1) == CAPNP_ERR_BOUNDS,
        "u32 offset wraps");
  CHECK(capnp_builder_set_u64(&body, UINT32_MAX, 1) == CAPNP_ERR_BOUNDS,
        "u64 offset wraps");
  CHECK(capnp_builder_set_bool(&body, UINT32_MAX, 1) == CAPNP_ERR_BOUNDS,
        "bool offset wraps");
  CHECK(capnp_builder_set_u32(&body, 0, 0x11223344u) == CAPNP_OK, "in range");
  CHECK(capnp_builder_set_u8(&body, 7, 0xab) == CAPNP_OK, "last byte");
  CHECK(capnp_builder_set_u8(&body, 8, 1) == CAPNP_ERR_BOUNDS, "past segment");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "parse");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "read");
  CHECK(capnp_get_u32(&r, 0, 0) == 0x11223344u, "low word kept");
  CHECK(capnp_get_u8(&r, 7, 0) == 0xab, "last byte kept");
  capnp_message_free(&m);
}

static void test_many_segments_roundtrip(void) {
  capnp_builder_t b;
  capnp_bptr_t root, cur, slot, next;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t p;
  uint32_t nsegs;
  int i;
  uint8_t huge[16];

  capnp_builder_init_sized(&b, 1);
  capnp_builder_set_max_seg_words(&b, 1);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 0, 1, &cur) == CAPNP_OK, "first");
  for (i = 0; i < 20; i++) {
    CHECK(capnp_builder_slot(&cur, 0, 0, &slot) == CAPNP_OK, "slot");
    CHECK(capnp_builder_struct(&slot, 0, 1, &next) == CAPNP_OK, "next");
    cur = next;
  }
  nsegs = capnp_builder_nsegs(&b);
  CHECK(nsegs > 16, "builder passed the old 16 segment cap");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK,
        "reader accepts the segments");
  free(flat);
  CHECK(m.nsegs == nsegs, "segment count preserved");
  CHECK(capnp_root(&m, &p) == CAPNP_OK, "root");
  CHECK(p.kind == CAPNP_PK_STRUCT, "root struct");
  capnp_message_free(&m);

  memset(huge, 0, sizeof(huge));
  capnp_store_le32(huge, 1);
  capnp_store_le32(huge + 4, 0xffffffffu);
  capnp_store_le32(huge + 8, 0xffffffffu);
  CHECK(capnp_message_from_flat(&m, huge, sizeof(huge)) == CAPNP_ERR_FRAMING,
        "segment sizes do not wrap into a short body");
  capnp_message_free(&m);
}

static void test_text_requires_nul(void) {
  uint8_t seg[32];
  capnp_segment_t s;
  capnp_message_t m = {0};
  capnp_ptr_t root;
  const char *text = NULL;
  size_t n = 99;

  memset(seg, 0, sizeof(seg));
  /* Root struct: 0 data, 1 pointer. Pointer targets a 4-byte list "abcd" with no NUL. */
  capnp_store_le64(seg, capnp_wp_make_struct(0, 0, 1));
  capnp_store_le64(seg + 8, capnp_wp_make_list(0, CAPNP_SZ_BYTE, 4));
  memcpy(seg + 16, "abcd", 4);
  s.data = seg;
  s.words = 3;
  CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "view");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "root");
  CHECK(capnp_get_text(&root, 0, &text, &n) == CAPNP_ERR_KIND,
        "text without NUL");
  capnp_message_free(&m);

  memset(seg, 0, sizeof(seg));
  capnp_store_le64(seg, capnp_wp_make_struct(0, 0, 1));
  capnp_store_le64(seg + 8, capnp_wp_make_list(0, CAPNP_SZ_BYTE, 5));
  memcpy(seg + 16, "abcd", 5); /* fourth payload byte plus NUL in the word */
  seg[20] = 0;
  s.words = 3;
  CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "view nul");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "root nul");
  CHECK(capnp_get_text(&root, 0, &text, &n) == CAPNP_OK, "terminated text");
  CHECK(n == 4 && text && memcmp(text, "abcd", 4) == 0, "abcd");
  capnp_message_free(&m);

  /* Empty byte lists are valid Data but never valid Text. */
  memset(seg, 0, sizeof(seg));
  capnp_store_le64(seg, capnp_wp_make_struct(0, 0, 1));
  capnp_store_le64(seg + 8, capnp_wp_make_list(0, CAPNP_SZ_BYTE, 0));
  s.words = 2;
  CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "empty bytes view");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "empty bytes root");
  CHECK(capnp_get_text(&root, 0, &text, &n) == CAPNP_ERR_KIND,
        "empty bytes are not text");
  capnp_message_free(&m);

  /* A composite text upgrade needs its field-zero pointer section. */
  memset(seg, 0, sizeof(seg));
  capnp_store_le64(seg, capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, 1));
  capnp_store_le64(seg + 8, capnp_wp_make_struct(1, 1, 0));
  capnp_store_le64(seg + 16, 0);
  s.words = 3;
  CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "data-only list");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "data-only root");
  CHECK(capnp_list_get_text(&root, 0, &text, &n) == CAPNP_ERR_KIND,
        "data-only composite is not text");
  capnp_message_free(&m);
}

/* C++ ReaderOptions.traversalLimitInWords: each pointer and its body is
 * charged, and a read past the budget fails instead of walking the rest. */
static void test_traversal_budget(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body, slot, child;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r, k;

  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 4, 1, &body) == CAPNP_OK, "body");
  CHECK(capnp_builder_set_u64(&body, 0, 1) == CAPNP_OK, "word");
  CHECK(capnp_builder_slot(&body, 4, 0, &slot) == CAPNP_OK, "slot");
  CHECK(capnp_builder_struct(&slot, 2, 0, &child) == CAPNP_OK, "child");
  CHECK(capnp_builder_set_u64(&child, 0, 9) == CAPNP_OK, "child word");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);

  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "parse");
  /* Two root charges plus a 5-word body (4 data + 1 pointer) is more than 3. */
  m.traversal_left = 3;
  CHECK(capnp_root(&m, &r) == CAPNP_ERR_TRAVERSAL, "root over budget");
  capnp_message_free(&m);

  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "parse again");
  free(flat);
  m.traversal_left = 8;
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root within budget");
  CHECK(capnp_getp(&r, 0, &k) == CAPNP_ERR_TRAVERSAL, "child over budget");
  capnp_message_free(&m);
}

/* C++ charges the root pointer twice and each object it lands, but not the
 * pointer words inside a parent. Reading every name of
 * (items = [(name = "abc"), (name = "def")]) costs 2 + 1 + 3 + 2 = 8. */
static void test_traversal_matches_cpp(void) {
  static const uint8_t flat[] = {
      0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00,
      0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x05, 0x00, 0x00, 0x00,
      0x22, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x22, 0x00, 0x00, 0x00,
      0x61, 0x62, 0x63, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x65, 0x66, 0x00,
      0x00, 0x00, 0x00, 0x00};
  uint64_t budget;
  for (budget = 7; budget <= 8; budget++) {
    capnp_message_t m = {0};
    capnp_ptr_t r, items, item;
    const char *t;
    size_t n;
    uint32_t i;
    int rc;
    CHECK(capnp_message_from_flat(&m, flat, sizeof flat) == CAPNP_OK, "parse");
    m.traversal_left = budget;
    rc = capnp_root(&m, &r);
    if (!rc)
      rc = capnp_getp(&r, 0, &items);
    for (i = 0; !rc && i < 2; i++) {
      rc = capnp_list_get_struct(&items, i, &item);
      if (!rc)
        rc = capnp_get_text(&item, 0, &t, &n);
    }
    if (budget == 8)
      CHECK(rc == CAPNP_OK && m.traversal_left == 0, "C++ budget suffices");
    else
      CHECK(rc == CAPNP_ERR_TRAVERSAL, "one word less runs out");
    capnp_message_free(&m);
  }
}

/* A root with 6 lists: 130 bits, 17 bytes, 9 two-byte and 5 four-byte
 * elements, 2 words, and 2 pointers whose first is the text "ab". 1.6.1
 * reads every list and the text, or copies the root, in 25 words and not
 * in 24. */
static void test_traversal_lists_read_and_copy(void) {
  static const uint64_t lists[24] = {
      (uint64_t)6 << 48,
      1 | (5u << 2) | (1ull << 32) | (130ull << 35),
      1 | (7u << 2) | (2ull << 32) | (17ull << 35),
      1 | (9u << 2) | (3ull << 32) | (9ull << 35),
      1 | (11u << 2) | (4ull << 32) | (5ull << 35),
      1 | (13u << 2) | (5ull << 32) | (2ull << 35),
      1 | (14u << 2) | (6ull << 32) | (2ull << 35),
      [21] = 1 | (1u << 2) | (2ull << 32) | (3ull << 35),
      [23] = 0x6261};
  uint8_t seg[sizeof lists];
  uint64_t budget;
  int copy, i;
  for (i = 0; i < 24; i++)
    capnp_store_le64(seg + 8 * i, lists[i]);
  for (copy = 0; copy < 2; copy++) {
    for (budget = 24; budget <= 25; budget++) {
      capnp_segment_t s = {seg, 24};
      capnp_message_t m = {0};
      capnp_ptr_t r, p;
      int rc;
      CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "lists");
      m.traversal_left = budget;
      rc = capnp_root(&m, &r);
      if (copy && !rc) {
        capnp_builder_t b;
        capnp_bptr_t slot;
        capnp_builder_init(&b);
        rc = capnp_builder_root(&b, &slot);
        if (!rc)
          rc = capnp_builder_copy_ptr(&slot, &r);
        capnp_builder_free(&b);
      }
      for (i = 0; !copy && !rc && i < 6; i++)
        rc = capnp_getp(&r, (uint16_t)i, &p);
      if (!copy && !rc)
        rc = capnp_list_getp(&p, 0, &r);
      if (!copy && !rc)
        rc = capnp_list_getp(&p, 1, &r);
      if (budget == 25)
        CHECK(rc == CAPNP_OK && m.traversal_left == 0,
              copy ? "list copy spends 25" : "list read spends 25");
      else
        CHECK(rc == CAPNP_ERR_TRAVERSAL,
              copy ? "list copy needs 25" : "list read needs 25");
      capnp_message_free(&m);
    }
  }
}

/* FlatArrayMessageReader and SegmentArrayMessageReader take any segment
 * count; only stream readers stop at 511. */
static void test_flat_many_segments(void) {
  enum { NSEG = 600, TABLE = (4 + 4 * NSEG + 7) / 8 * 8 };
  static uint8_t flat[TABLE + 8 * (NSEG + 1)];
  static capnp_segment_t segs[NSEG];
  capnp_message_t m = {0};
  capnp_ptr_t r;
  uint32_t i;

  memset(flat, 0, sizeof flat);
  capnp_store_le32(flat, NSEG - 1);
  capnp_store_le32(flat + 4, 2);
  for (i = 1; i < NSEG; i++)
    capnp_store_le32(flat + 4 + 4 * i, 1);
  capnp_store_le64(flat + TABLE, capnp_wp_make_struct(0, 1, 0));
  capnp_store_le64(flat + TABLE + 8, 7);
  CHECK(capnp_message_from_flat(&m, flat, sizeof flat) == CAPNP_OK &&
            m.nsegs == NSEG,
        "flat array with 600 segments");
  CHECK(capnp_root(&m, &r) == CAPNP_OK && capnp_get_u64(&r, 0, 0) == 7,
        "flat root");
  capnp_message_free(&m);

  segs[0].data = flat + TABLE;
  segs[0].words = 2;
  for (i = 1; i < NSEG; i++) {
    segs[i].data = flat + TABLE + 8 * (1 + i);
    segs[i].words = 1;
  }
  CHECK(capnp_message_from_segments(&m, segs, NSEG) == CAPNP_OK,
        "segment array with 600 segments");
  capnp_message_free(&m);
}

static void test_zero_size_and_far_validation(void) {
  uint8_t seg0[8], seg1[16], seg2[32];
  capnp_segment_t segs[3];
  capnp_message_t m = {0};
  capnp_ptr_t root;

  /* A zero-byte list still has to name an existing segment. */
  capnp_store_le64(seg0, capnp_wp_make_far(1, 0, 1));
  capnp_store_le64(seg1, capnp_wp_make_far(0, 0, 2));
  capnp_store_le64(seg1 + 8, capnp_wp_make_list(0, CAPNP_SZ_BYTE, 0));
  segs[0] = (capnp_segment_t){seg0, 1};
  segs[1] = (capnp_segment_t){seg1, 2};
  CHECK(capnp_message_from_segments(&m, segs, 2) == CAPNP_OK, "zero list view");
  CHECK(capnp_root(&m, &root) != CAPNP_OK, "zero list validates far segment");
  capnp_message_free(&m);

  /* A single-far landing pad is an object pointer, never another far. */
  capnp_store_le64(seg0, capnp_wp_make_far(0, 0, 1));
  capnp_store_le64(seg1, capnp_wp_make_far(0, 0, 0));
  segs[0] = (capnp_segment_t){seg0, 1};
  segs[1] = (capnp_segment_t){seg1, 1};
  CHECK(capnp_message_from_segments(&m, segs, 2) == CAPNP_OK, "far chain view");
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_KIND, "far chain rejected");
  capnp_message_free(&m);

  /* A zero pad is the canonical empty struct, not a null pointer. */
  capnp_store_le64(seg1, 0);
  CHECK(capnp_message_from_segments(&m, segs, 2) == CAPNP_OK, "zero pad view");
  CHECK(capnp_root(&m, &root) == CAPNP_OK && root.kind == CAPNP_PK_STRUCT,
        "zero far pad is empty struct");
  capnp_message_free(&m);

  /* Reserved OTHER encodings are not capability pointers. */
  capnp_store_le64(seg0, 7);
  segs[0] = (capnp_segment_t){seg0, 1};
  CHECK(capnp_message_from_segments(&m, segs, 1) == CAPNP_OK, "other view");
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_KIND, "reserved other rejected");
  capnp_message_free(&m);

  /* Over-allocated composite payload words are valid non-canonical input. */
  capnp_store_le64(seg2, capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, 2));
  capnp_store_le64(seg2 + 8, capnp_wp_make_struct(1, 1, 0));
  capnp_store_le64(seg2 + 16, 0);
  segs[0] = (capnp_segment_t){seg2, 4};
  CHECK(capnp_message_from_segments(&m, segs, 1) == CAPNP_OK, "composite view");
  CHECK(capnp_root(&m, &root) == CAPNP_OK && capnp_list_len(&root) == 1,
        "over-allocated composite accepted");
  capnp_message_free(&m);
}

static void test_virtual_traversal_charge(void) {
  uint8_t seg[8];
  capnp_segment_t s = {seg, 1};
  capnp_message_t m = {0};
  capnp_ptr_t root;
  capnp_store_le64(seg, capnp_wp_make_list(0, CAPNP_SZ_VOID, 0x1fffffffu));
  CHECK(capnp_message_from_segments(&m, &s, 1) == CAPNP_OK, "void list view");
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_TRAVERSAL,
        "void list consumes traversal budget");
  capnp_message_free(&m);
}

/* 1 when *out is the allocator's in-use byte count. AddressSanitizer,
 * mallinfo2, and mallinfo each cover a toolchain the others miss. */
static int heap_now(size_t *out) {
#if defined(__SANITIZE_ADDRESS__)
  *out = (size_t)__sanitizer_get_current_allocated_bytes();
  return 1;
#elif defined(CAPNP_HAS_MALLINFO2)
  struct mallinfo2 info = mallinfo2();
  *out = (size_t)info.uordblks;
  return 1;
#elif defined(CAPNP_HAS_MALLINFO)
  struct mallinfo info;
  {
    const char *preload = getenv("LD_PRELOAD");
    if (preload && strstr(preload, "valgrind") != NULL)
      return 0;
  }
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
  info = mallinfo();
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
  *out = (size_t)info.uordblks;
  return 1;
#else
  (void)out;
  return 0;
#endif
}

static void test_reparse_releases_storage(void) {
  uint8_t flat[16];
  uint8_t body[8];
  capnp_segment_t seg;
  capnp_message_t m = {0};
  size_t before = 0, after = 0;
  int i, measured;
  memset(&m, 0, sizeof(m));
  memset(flat, 0, sizeof(flat));
  capnp_store_le32(flat, 0);
  capnp_store_le32(flat + 4, 1);
  capnp_store_le64(flat + 8, capnp_wp_make_struct(-1, 0, 0));
  memset(body, 0, sizeof(body));
  capnp_store_le64(body, capnp_wp_make_struct(-1, 0, 0));
  seg.data = body;
  seg.words = 1;
  measured = heap_now(&before);
  for (i = 0; i < 200; i++) {
    CHECK(capnp_message_from_flat(&m, flat, sizeof(flat)) == CAPNP_OK,
          "reparse flat");
    CHECK(capnp_message_from_flat(&m, flat, sizeof(flat)) == CAPNP_OK,
          "reparse flat again");
    CHECK(capnp_message_view_flat(&m, flat, sizeof(flat)) == CAPNP_OK,
          "reparse view");
    CHECK(capnp_message_from_segments(&m, &seg, 1) == CAPNP_OK, "reparse segs");
    capnp_message_free(&m);
    capnp_message_free(&m);
  }
  if (!measured) {
    fprintf(stderr, "SKIP: reparse heap check\n");
    return;
  }
  CHECK(heap_now(&after), "heap measure");
  CHECK(after <= before + 4096, "reparse does not leak");
}

/* The documented contract: a zeroed message is not live, so free is a
 * no-op and the first view does not release garbage. */
static void test_zero_init_message(void) {
  uint8_t flat[16];
  capnp_message_t m = {0};
  capnp_ptr_t root;
  memset(flat, 0, sizeof(flat));
  capnp_store_le32(flat, 0);
  capnp_store_le32(flat + 4, 1);
  capnp_store_le64(flat + 8, capnp_wp_make_struct(-1, 0, 0));
  capnp_message_free(&m);
  CHECK(capnp_message_view_flat(&m, flat, sizeof(flat)) == CAPNP_OK,
        "zeroed view");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "zeroed root");
  capnp_message_free(&m);
  capnp_message_free(&m);
}

static void test_u32_grow(void) {
  uint32_t ncap = 1;
  size_t nbytes = 1;
  CHECK(capnp_u32_grow(0x80000000u, sizeof(void *), &ncap, &nbytes) ==
            CAPNP_ERR_BOUNDS,
        "cap cannot double");
  CHECK(ncap == 1 && nbytes == 1, "outputs unchanged on failure");
  CHECK(capnp_u32_grow(4, sizeof(void *), &ncap, &nbytes) == CAPNP_OK,
        "small cap doubles");
  CHECK(ncap == 8 && nbytes == 8u * sizeof(void *), "8 slots");
  CHECK(capnp_u32_grow(0, sizeof(void *), &ncap, &nbytes) == CAPNP_OK,
        "empty starts at 4");
  CHECK(ncap == 4, "first cap");
  CHECK(capnp_u32_grow(4, SIZE_MAX, &ncap, &nbytes) == CAPNP_ERR_BOUNDS,
        "byte size overflow");
}

/* Flat messages written by Cap'n Proto C++ 1.6.1. Text and Data report
 * length 2 at nesting limits 0 and 1. A UInt32 list and a one-word struct
 * throw at limit 0 and read at limit 1. Text in a struct field does too. */
static const uint8_t k_root_text[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x1a, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_root_data[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x12, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_root_u32[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x14, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00};
static const uint8_t k_root_struct[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_field_text[] = {
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00,
    0x68, 0x69, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_far_text[] = {
    0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00};
static const uint8_t k_dfar_data[] = {
    0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x12, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

static int read_flat_root(const uint8_t *bytes, size_t n, int lim,
                          capnp_message_t *m, capnp_ptr_t *root) {
  int rc;
  memset(m, 0, sizeof(*m));
  rc = capnp_message_from_flat(m, bytes, n);
  if (rc)
    return rc;
  m->depth_limit = lim;
  return capnp_root(m, root);
}

static int byte_list_is(const capnp_ptr_t *p, const void *want, size_t n) {
  const uint8_t *b;
  if (p->kind != CAPNP_PK_LIST || p->esize != CAPNP_SZ_BYTE ||
      (size_t)p->count != n || p->depth_left != 0)
    return 0;
  b = p->msg->segs[p->seg].data + p->word * CAPNP_WORD_BYTES;
  return memcmp(b, want, n) == 0;
}

static void test_root_nesting_limits(void) {
  capnp_message_t m;
  capnp_ptr_t root, nested;
  const char *text = NULL;
  size_t text_len = 0;
  int rc;
  static const uint8_t hi[3] = {0x68, 0x69, 0x00};
  static const uint8_t raw[2] = {0x00, 0xff};

  rc = read_flat_root(k_root_text, sizeof k_root_text, 0, &m, &root);
  CHECK(rc == CAPNP_OK && byte_list_is(&root, hi, 3),
        "root text at nesting 0 is \"hi\"");
  capnp_message_free(&m);
  rc = read_flat_root(k_root_text, sizeof k_root_text, 1, &m, &root);
  CHECK(rc == CAPNP_OK && byte_list_is(&root, hi, 3),
        "root text at nesting 1 is \"hi\"");
  capnp_message_free(&m);

  rc = read_flat_root(k_root_data, sizeof k_root_data, 0, &m, &root);
  CHECK(rc == CAPNP_OK && byte_list_is(&root, raw, 2),
        "root data at nesting 0 has length 2");
  capnp_message_free(&m);
  rc = read_flat_root(k_root_data, sizeof k_root_data, 1, &m, &root);
  CHECK(rc == CAPNP_OK && byte_list_is(&root, raw, 2),
        "root data at nesting 1 has length 2");
  capnp_message_free(&m);

  rc = read_flat_root(k_far_text, sizeof k_far_text, 0, &m, &root);
  CHECK(rc == CAPNP_OK && byte_list_is(&root, hi, 3),
        "far root text at nesting 0 is \"hi\"");
  capnp_message_free(&m);
  rc = read_flat_root(k_far_text, sizeof k_far_text, 1, &m, &root);
  CHECK(rc == CAPNP_OK && byte_list_is(&root, hi, 3),
        "far root text at nesting 1 is \"hi\"");
  capnp_message_free(&m);

  rc = read_flat_root(k_dfar_data, sizeof k_dfar_data, 0, &m, &root);
  CHECK(rc == CAPNP_OK && byte_list_is(&root, raw, 2),
        "double-far root data at nesting 0 has length 2");
  capnp_message_free(&m);
  rc = read_flat_root(k_dfar_data, sizeof k_dfar_data, 1, &m, &root);
  CHECK(rc == CAPNP_OK && byte_list_is(&root, raw, 2),
        "double-far root data at nesting 1 has length 2");
  capnp_message_free(&m);

  rc = read_flat_root(k_root_u32, sizeof k_root_u32, 0, &m, &root);
  CHECK(rc == CAPNP_ERR_DEPTH, "root list at nesting 0 is too deep");
  capnp_message_free(&m);
  rc = read_flat_root(k_root_u32, sizeof k_root_u32, 1, &m, &root);
  CHECK(rc == CAPNP_OK && root.kind == CAPNP_PK_LIST &&
            root.esize == CAPNP_SZ_FOUR && root.count == 2 &&
            root.depth_left == 0 && capnp_list_get_u32(&root, 0, 0) == 7 &&
            capnp_list_get_u32(&root, 1, 0) == 8,
        "root list at nesting 1 is 7, 8");
  capnp_message_free(&m);

  rc = read_flat_root(k_root_struct, sizeof k_root_struct, 0, &m, &root);
  CHECK(rc == CAPNP_ERR_DEPTH, "root struct at nesting 0 is too deep");
  capnp_message_free(&m);
  rc = read_flat_root(k_root_struct, sizeof k_root_struct, 1, &m, &root);
  CHECK(rc == CAPNP_OK && root.kind == CAPNP_PK_STRUCT && root.depth_left == 0 &&
            capnp_get_u32(&root, 0, 0) == 1,
        "root struct at nesting 1 has x=1");
  capnp_message_free(&m);

  rc = read_flat_root(k_field_text, sizeof k_field_text, 0, &m, &root);
  CHECK(rc == CAPNP_ERR_DEPTH, "text field at nesting 0 is too deep");
  capnp_message_free(&m);
  rc = read_flat_root(k_field_text, sizeof k_field_text, 1, &m, &root);
  CHECK(rc == CAPNP_OK && root.depth_left == 0 &&
            capnp_get_text(&root, 0, &text, &text_len) == CAPNP_OK &&
            text_len == 2 && memcmp(text, "hi", 2) == 0 &&
            capnp_getp(&root, 0, &nested) == CAPNP_ERR_DEPTH,
        "text field at nesting 1 is \"hi\"");
  capnp_message_free(&m);
}

/* Eighty nested structs: C++ reads the leaf at nesting limit 80 and
 * rejects the same message at 79. */
static void test_nest_chain_80(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body, cur, slot, next;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t p;
  int i, rc;
  uint8_t v = 0;

  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "chain root");
  CHECK(capnp_builder_struct(&root, 1, 1, &body) == CAPNP_OK, "chain top");
  cur = body;
  for (i = 0; i < 79; i++) {
    CHECK(capnp_builder_slot(&cur, 1, 0, &slot) == CAPNP_OK, "chain slot");
    CHECK(capnp_builder_struct(&slot, 1, 1, &next) == CAPNP_OK, "chain next");
    cur = next;
  }
  CHECK(capnp_builder_set_u8(&cur, 0, 7) == CAPNP_OK, "chain leaf");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "chain ser");
  capnp_builder_free(&b);

  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "chain parse");
  m.depth_limit = 79;
  rc = capnp_root(&m, &p);
  for (i = 0; rc == CAPNP_OK && i < 79; i++)
    rc = capnp_getp(&p, 0, &p);
  CHECK(rc == CAPNP_ERR_DEPTH, "80-deep struct chain fails at nesting 79");
  capnp_message_free(&m);

  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "chain parse 80");
  free(flat);
  m.depth_limit = 80;
  rc = capnp_root(&m, &p);
  for (i = 0; rc == CAPNP_OK && i < 79; i++)
    rc = capnp_getp(&p, 0, &p);
  if (rc == CAPNP_OK)
    v = capnp_get_u8(&p, 0, 0);
  CHECK(rc == CAPNP_OK && v == 7, "80-deep struct chain reads 7 at nesting 80");
  capnp_message_free(&m);
}

/* Limit 40. Root is charged twice and the two-pointer struct costs 2,
 * so 25 words are spent once a 20-word composite body is charged with
 * its tag. A following void list of 15 (near), 14 (far) or 13
 * (double-far) stays inside the limit. 16, 15 and 14 exceed it.
 * Cap'n Proto C++ 1.6.1 readListPointer, traversalLimitInWords 40.
 * A struct tag has the same limits. */
static int read_tag_pair(int route, uint32_t n, int valid, int *first,
                         int *second) {
  uint8_t s0[(4 + 20) * 8];
  uint8_t s1[16];
  uint8_t s2[8];
  capnp_segment_t segs[3];
  capnp_message_t m = {0};
  capnp_ptr_t root, slot;
  int nseg = 1;
  uint64_t tag;

  memset(s0, 0, sizeof s0);
  memset(s1, 0, sizeof s1);
  memset(s2, 0, sizeof s2);
  tag = valid ? capnp_wp_make_struct(20, 1, 0)
              : capnp_wp_make_list(0, CAPNP_SZ_VOID, 0);
  capnp_store_le64(s0, capnp_wp_make_struct(0, 0, 2));
  capnp_store_le64(s0 + 8, capnp_wp_make_list(1, CAPNP_SZ_COMPOSITE, 20));
  if (route == 0)
    capnp_store_le64(s0 + 16, capnp_wp_make_list(0, CAPNP_SZ_VOID, n));
  else if (route == 1)
    capnp_store_le64(s0 + 16, capnp_wp_make_far(0, 0, 1));
  else
    capnp_store_le64(s0 + 16, capnp_wp_make_far(1, 0, 1));
  capnp_store_le64(s0 + 24, tag);
  if (route == 1) {
    capnp_store_le64(s1, capnp_wp_make_list(0, CAPNP_SZ_VOID, n));
    nseg = 2;
  } else if (route == 2) {
    capnp_store_le64(s1, capnp_wp_make_far(0, 0, 2));
    capnp_store_le64(s1 + 8, capnp_wp_make_list(0, CAPNP_SZ_VOID, n));
    nseg = 3;
  }
  segs[0] = (capnp_segment_t){s0, 4 + 20};
  segs[1] = (capnp_segment_t){s1, route == 1 ? 1u : 2u};
  segs[2] = (capnp_segment_t){s2, 1};
  if (capnp_message_from_segments(&m, segs, (uint32_t)nseg) != CAPNP_OK)
    return -1;
  m.traversal_left = 40;
  *first = capnp_root(&m, &root);
  if (*first == CAPNP_OK)
    *first = capnp_getp(&root, 0, &slot);
  if (valid && *first == CAPNP_OK && capnp_list_len(&slot) != 20)
    *first = -2;
  *second = CAPNP_ERR_ARG;
  if (*first == CAPNP_OK || *first == CAPNP_ERR_KIND)
    *second = capnp_getp(&root, 1, &slot);
  capnp_message_free(&m);
  return 0;
}

static void test_composite_tag_charge(void) {
  static const struct {
    int route;
    uint32_t keep;
    uint32_t drop;
    const char *keep_msg;
    const char *drop_msg;
  } rows[] = {
      {0, 15, 16, "near void 15 inside limit", "near void 16 over limit"},
      {1, 14, 15, "far void 14 inside limit", "far void 15 over limit"},
      {2, 13, 14, "double-far void 13 inside limit",
       "double-far void 14 over limit"},
  };
  size_t i;
  for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
    int first, second, valid;
    for (valid = 0; valid < 2; valid++) {
      CHECK(read_tag_pair(rows[i].route, rows[i].keep, valid, &first,
                          &second) == 0,
            "tag message");
      CHECK(first == (valid ? CAPNP_OK : CAPNP_ERR_KIND), rows[i].keep_msg);
      CHECK(second == CAPNP_OK, rows[i].keep_msg);
      CHECK(read_tag_pair(rows[i].route, rows[i].drop, valid, &first,
                          &second) == 0,
            "tag message");
      CHECK(first == (valid ? CAPNP_OK : CAPNP_ERR_KIND), rows[i].drop_msg);
      CHECK(second == CAPNP_ERR_TRAVERSAL, rows[i].drop_msg);
    }
  }
}

int main(void) {
  test_truncated_framing();
  test_reparse_releases_storage();
  test_zero_init_message();
  test_u32_grow();
  test_inline_struct_out_of_bounds();
  test_double_far_struct_out_of_bounds();
  test_double_far_list_out_of_bounds();
  test_negative_composite_count();
  test_depth_limit_and_cycle();
  test_blob_at_depth_limit();
  test_root_nesting_limits();
  test_nest_chain_80();
  test_text_requires_nul();
  test_builder_offset_overflow();
  test_many_segments_roundtrip();
  test_traversal_budget();
  test_traversal_matches_cpp();
  test_traversal_lists_read_and_copy();
  test_flat_many_segments();
  test_zero_size_and_far_validation();
  test_virtual_traversal_charge();
  test_composite_tag_charge();
  return harness_finish();
}
