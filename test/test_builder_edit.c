/* SPDX-License-Identifier: MIT
 *
 * Builder read-back, list upgrade on write, setRoot and Orphan::truncate.
 * Each case repeats a case of a C++ 1.6.1 program over MallocMessageBuilder
 * and compares the flat bytes, or the error, with builder_edit_oracle.inc.
 */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_message.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct oracle_case {
  const char *name;
  const char *hex;
};

static const struct oracle_case k_oracle[] = {
#include "builder_edit_oracle.inc"
};

static const struct oracle_case k_bounds[] = {
#include "builder_get_bounds_oracle.inc"
};

static const struct oracle_case *oracle(const char *name) {
  size_t i;
  for (i = 0; i < sizeof(k_oracle) / sizeof(k_oracle[0]); i++)
    if (strcmp(k_oracle[i].name, name) == 0)
      return &k_oracle[i];
  for (i = 0; i < sizeof(k_bounds) / sizeof(k_bounds[0]); i++)
    if (strcmp(k_bounds[i].name, name) == 0)
      return &k_bounds[i];
  fprintf(stderr, "no oracle case %s\n", name);
  abort();
}

static uint8_t *unhex(const char *hex, size_t *len) {
  size_t n = strlen(hex) / 2, i;
  uint8_t *out = malloc(n ? n : 1);
  for (i = 0; i < n; i++) {
    unsigned v;
    sscanf(hex + 2 * i, "%2x", &v);
    out[i] = (uint8_t)v;
  }
  *len = n;
  return out;
}

static void print_hex(const char *label, const uint8_t *p, size_t n) {
  size_t i;
  fprintf(stderr, "  %s ", label);
  for (i = 0; i < n; i++)
    fprintf(stderr, "%02x", p[i]);
  fprintf(stderr, "\n");
}

/* Serialize `b`, free it, and compare with the C++ bytes. */
static void expect_bytes(capnp_builder_t *b, const char *name) {
  const struct oracle_case *c = oracle(name);
  uint8_t *flat = NULL, *want;
  size_t flen = 0, wlen;
  CHECK(c->hex != NULL, name);
  if (capnp_builder_serialize(b, &flat, &flen) != CAPNP_OK) {
    CHECK(0, name);
    capnp_builder_free(b);
    return;
  }
  capnp_builder_free(b);
  if (!c->hex) {
    free(flat);
    return;
  }
  want = unhex(c->hex, &wlen);
  if (flen != wlen || memcmp(flat, want, flen) != 0) {
    CHECK(0, name);
    print_hex("got ", flat, flen);
    print_hex("want", want, wlen);
  }
  free(flat);
  free(want);
}

/* C++ throws for `name`; the C call returned `rc`. */
static void expect_kind(int rc, const char *name) {
  CHECK(oracle(name)->hex == NULL, name);
  if (rc != CAPNP_ERR_KIND)
    fprintf(stderr, "  %s rc %d\n", name, rc);
  CHECK(rc == CAPNP_ERR_KIND, name);
}

/* Root struct with no data and 1 pointer, as every holder in the C++
 * schema; `slot` is that pointer. */
static void start(capnp_builder_t *b, capnp_bptr_t *body, capnp_bptr_t *slot) {
  capnp_bptr_t root;
  capnp_builder_init(b);
  CHECK(capnp_builder_root(b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 0, 1, body) == CAPNP_OK, "root struct");
  CHECK(capnp_builder_slot(body, 0, 0, slot) == CAPNP_OK, "slot");
}

static capnp_bptr_t elem(const capnp_blist_t *l, uint32_t i) {
  capnp_bptr_t e = {0};
  CHECK(capnp_builder_list_elem(l, i, &e, NULL) == CAPNP_OK, "elem");
  return e;
}

static capnp_bptr_t word_after(const capnp_bptr_t *p, size_t n) {
  capnp_bptr_t q = *p;
  q.word += n;
  return q;
}

/* New is (a :UInt64, t :Text, b :UInt64): 2 data words, 1 pointer. */
#define NEW_D 2
#define NEW_P 1

static void upgrade_case(capnp_builder_t *b, capnp_bptr_t *slot,
                         const char *name) {
  capnp_blist_t l;
  CHECK(capnp_builder_get_struct_list(slot, NEW_D, NEW_P, NULL, &l) ==
            CAPNP_OK,
        name);
  CHECK(l.esize == CAPNP_SZ_COMPOSITE, name);
  expect_bytes(b, name);
}

static void test_list_upgrade(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot, first;
  capnp_blist_t l;
  {
    uint8_t v[3] = {1, 2, 3};
    start(&b, &body, &slot);
    capnp_builder_set_list_u8(&body, 0, 0, v, 3);
    upgrade_case(&b, &slot, "up_u8");
  }
  {
    uint16_t v[2] = {0x1234, 0x5678};
    start(&b, &body, &slot);
    capnp_builder_set_list_u16(&body, 0, 0, v, 2);
    upgrade_case(&b, &slot, "up_u16");
  }
  {
    uint32_t v[2] = {1, 0xdeadbeefu};
    start(&b, &body, &slot);
    capnp_builder_set_list_u32(&body, 0, 0, v, 2);
    upgrade_case(&b, &slot, "up_u32");
  }
  {
    uint64_t v[2] = {1, 0x0102030405060708ull};
    start(&b, &body, &slot);
    capnp_builder_set_list_u64(&body, 0, 0, v, 2);
    upgrade_case(&b, &slot, "up_u64");
  }
  {
    const char *v[2] = {"a", "bc"};
    start(&b, &body, &slot);
    capnp_builder_set_list_text(&body, 0, 0, v, 2);
    upgrade_case(&b, &slot, "up_text");
  }
  start(&b, &body, &slot);
  capnp_builder_set_list_void(&body, 0, 0, 3);
  upgrade_case(&b, &slot, "up_void");
  {
    uint8_t v[3] = {1, 0, 1};
    start(&b, &body, &slot);
    capnp_builder_set_list_bool(&body, 0, 0, v, 3);
    expect_kind(capnp_builder_get_struct_list(&slot, NEW_D, NEW_P, NULL, &l),
                "up_bool");
    capnp_builder_free(&b);
  }
  start(&b, &body, &slot);
  capnp_builder_set_list_struct(&body, 0, 0, 2, 1, 0, &first);
  capnp_builder_set_u32(&first, 0, 7);
  first = word_after(&first, 1);
  capnp_builder_set_u32(&first, 0, 8);
  upgrade_case(&b, &slot, "up_old");

  start(&b, &body, &slot);
  capnp_builder_set_list_struct(&body, 0, 0, 2, 0, 1, &first);
  capnp_builder_set_text(&first, 0, 0, "p", 1);
  first = word_after(&first, 1);
  capnp_builder_set_text(&first, 0, 0, "q", 1);
  upgrade_case(&b, &slot, "up_oldt");

  start(&b, &body, &slot);
  capnp_builder_set_list_struct(&body, 0, 0, 2, NEW_D, NEW_P, &first);
  capnp_builder_set_u64(&first, 0, 1);
  first = word_after(&first, 3);
  capnp_builder_set_text(&first, NEW_D, 0, "s", 1);
  CHECK(capnp_builder_get_struct_list(&slot, 1, 0, NULL, &l) == CAPNP_OK,
        "up_same");
  CHECK(l.step_bits == 3 * 64 && l.data_bits == 128 && l.pwords == 1,
        "up_same keeps the larger elements");
  expect_bytes(&b, "up_same");

  start(&b, &body, &slot);
  capnp_builder_set_list_u8(&body, 0, 0, NULL, 0);
  upgrade_case(&b, &slot, "up_empty");

  {
    uint8_t v[3] = {1, 2, 3};
    capnp_bptr_t e;
    uint64_t got = 0;
    start(&b, &body, &slot);
    capnp_builder_set_list_u8(&body, 0, 0, v, 3);
    CHECK(capnp_builder_get_struct_list(&slot, NEW_D, NEW_P, NULL, &l) ==
              CAPNP_OK,
          "up_u8_edit");
    CHECK_EQ_U32(l.count, 3, "upgraded count");
    e = elem(&l, 2);
    CHECK(capnp_builder_get_u64(&e, 0, &got) == CAPNP_OK && got == 3,
          "old value moved to the first data bits");
    e = elem(&l, 1);
    capnp_builder_set_u64(&e, 8, 0x99);
    e = elem(&l, 0);
    capnp_builder_set_text(&e, NEW_D, 0, "zz", 2);
    expect_bytes(&b, "up_u8_edit");
  }
}

static void test_list_upgrade_far(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body, slot;
  capnp_blist_t l;
  uint8_t v[3] = {1, 2, 3};
  uint8_t *flat = NULL, *want, *c1 = NULL, *c2 = NULL;
  size_t flen = 0, wlen, n1 = 0, n2 = 0;
  capnp_message_t m1 = {0}, m2 = {0};

  capnp_builder_init_sized(&b, 2);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  capnp_builder_slot(&body, 0, 0, &slot);
  capnp_builder_set_list_u8(&body, 0, 0, v, 3);
  CHECK(b.nsegs > 1, "list behind a far pointer");
  CHECK(capnp_builder_get_struct_list(&slot, NEW_D, NEW_P, NULL, &l) ==
            CAPNP_OK,
        "far upgrade");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "far ser");
  capnp_builder_free(&b);
  want = unhex(oracle("up_u8")->hex, &wlen);
  CHECK(capnp_message_from_flat(&m1, flat, flen) == CAPNP_OK, "far read");
  CHECK(capnp_message_from_flat(&m2, want, wlen) == CAPNP_OK, "oracle read");
  CHECK(capnp_canonicalize(&m1, &c1, &n1) == CAPNP_OK, "far canon");
  CHECK(capnp_canonicalize(&m2, &c2, &n2) == CAPNP_OK, "oracle canon");
  CHECK(c1 && c2 && n1 == n2 && memcmp(c1, c2, n1) == 0,
        "far upgrade matches C++ canonically");
  free(c1);
  free(c2);
  free(flat);
  free(want);
  capnp_message_free(&m1);
  capnp_message_free(&m2);
}

static void test_get_list(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot, first, e;
  capnp_blist_t l;
  uint32_t bit = 1;

  start(&b, &body, &slot);
  capnp_builder_set_list_struct(&body, 0, 0, 2, NEW_D, NEW_P, &first);
  capnp_builder_set_u64(&first, 0, 5);
  e = word_after(&first, 3);
  capnp_builder_set_u64(&e, 0, 6);
  CHECK(capnp_builder_get_list(&slot, CAPNP_SZ_FOUR, NULL, &l) == CAPNP_OK,
        "gl_comp_u32");
  CHECK(capnp_builder_list_elem(&l, 1, &e, &bit) == CAPNP_OK && bit == 0,
        "composite elem");
  capnp_builder_set_u32(&e, bit / 8, 77);
  CHECK(capnp_builder_list_elem(&l, 2, &e, &bit) == CAPNP_ERR_BOUNDS,
        "elem past count");
  expect_bytes(&b, "gl_comp_u32");

  start(&b, &body, &slot);
  capnp_builder_set_list_struct(&body, 0, 0, 2, NEW_D, NEW_P, &first);
  capnp_builder_set_u64(&first, 0, 5);
  e = word_after(&first, 3);
  capnp_builder_set_u64(&e, 0, 6);
  CHECK(capnp_builder_get_list(&slot, CAPNP_SZ_PTR, NULL, &l) == CAPNP_OK,
        "gl_comp_text");
  e = elem(&l, 0);
  capnp_builder_set_text(&e, (uint16_t)(l.data_bits / 64), 0, "zz", 2);
  expect_bytes(&b, "gl_comp_text");

  {
    uint64_t v[2] = {0, 0x1111111111111111ull};
    start(&b, &body, &slot);
    capnp_builder_set_list_u64(&body, 0, 0, v, 2);
    CHECK(capnp_builder_get_list(&slot, CAPNP_SZ_FOUR, NULL, &l) == CAPNP_OK,
          "gl_u64_as_u32");
    CHECK(l.esize == CAPNP_SZ_EIGHT && l.step_bits == 64, "wire size kept");
    CHECK(capnp_builder_list_elem(&l, 1, &e, &bit) == CAPNP_OK, "u64 elem");
    capnp_builder_set_u32(&e, bit / 8, 5);
    expect_bytes(&b, "gl_u64_as_u32");
  }
  {
    uint32_t v[2] = {0, 0};
    start(&b, &body, &slot);
    capnp_builder_set_list_u32(&body, 0, 0, v, 2);
    expect_kind(capnp_builder_get_list(&slot, CAPNP_SZ_EIGHT, NULL, &l),
                "gl_u32_as_u64");
    capnp_builder_free(&b);
  }
  {
    uint8_t v[2] = {0, 0};
    start(&b, &body, &slot);
    capnp_builder_set_list_u8(&body, 0, 0, v, 2);
    expect_kind(capnp_builder_get_list(&slot, CAPNP_SZ_BIT, NULL, &l),
                "gl_u8_as_bool");
    capnp_builder_free(&b);
    start(&b, &body, &slot);
    capnp_builder_set_list_bool(&body, 0, 0, v, 2);
    expect_kind(capnp_builder_get_list(&slot, CAPNP_SZ_BYTE, NULL, &l),
                "gl_bool_as_u8");
    capnp_builder_free(&b);
  }
  start(&b, &body, &slot);
  capnp_builder_struct(&slot, 1, 0, &e);
  capnp_builder_set_u32(&e, 0, 1);
  expect_kind(capnp_builder_get_list(&slot, CAPNP_SZ_FOUR, NULL, &l),
              "gl_struct_as_list");
  capnp_builder_free(&b);

  start(&b, &body, &slot);
  capnp_builder_set_list_struct(&body, 0, 0, 1, NEW_D, NEW_P, &first);
  expect_kind(capnp_builder_get_list(&slot, CAPNP_SZ_BIT, NULL, &l),
              "gl_comp_bool");
  capnp_builder_free(&b);
  {
    const char *v[1] = {"x"};
    start(&b, &body, &slot);
    capnp_builder_set_list_text(&body, 0, 0, v, 1);
    expect_kind(capnp_builder_get_list(&slot, CAPNP_SZ_BYTE, NULL, &l),
                "gl_text_as_u8");
    capnp_builder_free(&b);
  }
  start(&b, &body, &slot);
  capnp_builder_set_list_struct(&body, 0, 0, 1, 1, 0, &first);
  expect_kind(capnp_builder_get_list(&slot, CAPNP_SZ_PTR, NULL, &l),
              "gl_old_as_text");
  capnp_builder_free(&b);

  start(&b, &body, &slot);
  CHECK(capnp_builder_get_list(&slot, CAPNP_SZ_FOUR, NULL, &l) == CAPNP_OK &&
            l.count == 0,
        "null slot is an empty list");
  CHECK(capnp_builder_get_list(&slot, CAPNP_SZ_COMPOSITE, NULL, &l) ==
            CAPNP_ERR_ARG,
        "composite needs get_struct_list");
  capnp_builder_free(&b);
}

static void test_get_struct(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot, s, n;
  capnp_blist_t l;
  uint16_t dw = 0, pw = 0;
  uint32_t got = 0;

  start(&b, &body, &slot);
  capnp_builder_struct(&slot, 1, 0, &s);
  capnp_builder_set_u32(&s, 0, 7);
  CHECK(capnp_builder_get_struct(&slot, NEW_D, NEW_P, NULL, &n, &dw, &pw) ==
            CAPNP_OK,
        "gs_up");
  CHECK(dw == NEW_D && pw == NEW_P, "gs_up sizes");
  CHECK(capnp_builder_get_u32(&n, 0, &got) == CAPNP_OK && got == 7,
        "gs_up keeps a");
  capnp_builder_set_u64(&n, 8, 3);
  expect_bytes(&b, "gs_up");

  start(&b, &body, &slot);
  capnp_builder_struct(&slot, 0, 1, &s);
  capnp_builder_set_text(&s, 0, 0, "hi", 2);
  CHECK(capnp_builder_get_struct(&slot, NEW_D, NEW_P, NULL, &n, NULL, NULL) ==
            CAPNP_OK,
        "gs_up_t");
  expect_bytes(&b, "gs_up_t");
  {
    uint32_t v[1] = {0};
    start(&b, &body, &slot);
    capnp_builder_set_list_u32(&body, 0, 0, v, 1);
    expect_kind(
        capnp_builder_get_struct(&slot, NEW_D, NEW_P, NULL, &n, NULL, NULL),
        "gs_list");
    capnp_builder_free(&b);
  }
  start(&b, &body, &slot);
  CHECK(capnp_builder_get_struct(&slot, NEW_D, NEW_P, NULL, &n, NULL, NULL) ==
            CAPNP_OK,
        "gs_null");
  capnp_builder_set_u64(&n, 0, 4);
  expect_bytes(&b, "gs_null");

  start(&b, &body, &slot);
  capnp_builder_struct(&slot, NEW_D, NEW_P, &s);
  capnp_builder_set_u64(&s, 0, 4);
  CHECK(capnp_builder_get_struct(&slot, 1, 0, NULL, &n, &dw, &pw) == CAPNP_OK,
        "gs_same");
  CHECK(dw == NEW_D && pw == NEW_P && n.word == s.word, "gs_same in place");
  capnp_builder_set_u32(&n, 0, 9);
  expect_bytes(&b, "gs_same");

  start(&b, &body, &slot);
  capnp_builder_struct(&slot, 0, 0, &s);
  CHECK(capnp_builder_get_struct(&slot, NEW_D, NEW_P, NULL, &n, NULL, NULL) ==
            CAPNP_OK,
        "gs_empty_up");
  capnp_builder_set_u64(&n, 0, 2);
  expect_bytes(&b, "gs_empty_up");

  start(&b, &body, &slot);
  s = slot;
  s.word = b.segs[0].words;
  CHECK(capnp_builder_get_struct(&s, 1, 0, NULL, &n, NULL, NULL) ==
            CAPNP_ERR_BOUNDS,
        "slot past the used words");
  CHECK(capnp_builder_get_struct_list(&s, 1, 0, NULL, &l) == CAPNP_ERR_BOUNDS,
        "list slot past the used words");
  capnp_builder_free(&b);
}

static void test_get_blob(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot;
  char *t = NULL;
  uint8_t *d = NULL;
  size_t len = 0;

  start(&b, &body, &slot);
  capnp_builder_set_text(&body, 0, 0, "hello", 5);
  CHECK(capnp_builder_get_text(&slot, NULL, 0, &t, &len) == CAPNP_OK &&
            len == 5,
        "gt_ok");
  CHECK_STREQ(t, len, "hello", "gt_ok text");
  t[0] = 'J';
  expect_bytes(&b, "gt_ok");
  {
    uint8_t v[3] = {1, 2, 3};
    start(&b, &body, &slot);
    capnp_builder_set_data(&body, 0, 0, v, 3);
    expect_kind(capnp_builder_get_text(&slot, NULL, 0, &t, &len),
                "gt_data_nonul");
    capnp_builder_free(&b);
  }
  {
    uint32_t v[1] = {0};
    start(&b, &body, &slot);
    capnp_builder_set_list_u32(&body, 0, 0, v, 1);
    expect_kind(capnp_builder_get_text(&slot, NULL, 0, &t, &len), "gt_u32");
    capnp_builder_free(&b);
  }
  start(&b, &body, &slot);
  capnp_builder_set_data(&body, 0, 0, NULL, 0);
  expect_kind(capnp_builder_get_text(&slot, NULL, 0, &t, &len),
              "gt_empty_data");
  capnp_builder_free(&b);

  start(&b, &body, &slot);
  capnp_builder_set_text(&body, 0, 0, "hi", 2);
  CHECK(capnp_builder_get_data(&slot, NULL, 0, &d, &len) == CAPNP_OK &&
            len == 3,
        "gd_text");
  d[2] = 'x';
  expect_bytes(&b, "gd_text");
  {
    uint16_t v[1] = {0};
    start(&b, &body, &slot);
    capnp_builder_set_list_u16(&body, 0, 0, v, 1);
    expect_kind(capnp_builder_get_data(&slot, NULL, 0, &d, &len), "gd_u16");
    capnp_builder_free(&b);
  }

  start(&b, &body, &slot);
  CHECK(capnp_builder_get_text(&slot, NULL, 0, &t, &len) == CAPNP_OK &&
            t == NULL && len == 0,
        "null text");
  CHECK(capnp_builder_get_text(&slot, "dflt", 4, &t, &len) == CAPNP_OK,
        "text default");
  CHECK_STREQ(t, len, "dflt", "default copied in");
  t[0] = 'D';
  CHECK(capnp_builder_get_text(&slot, "dflt", 4, &t, &len) == CAPNP_OK,
        "text default again");
  CHECK_STREQ(t, len, "Dflt", "copy is the one edited");
  capnp_builder_free(&b);
}

static void build_src(capnp_builder_t *src, uint8_t **flat, size_t *flen,
                      const char *t1) {
  capnp_bptr_t root, body, first, e;
  capnp_builder_root(src, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  capnp_builder_set_list_struct(&body, 0, 0, 2, NEW_D, NEW_P, &first);
  capnp_builder_set_u64(&first, 0, 1);
  capnp_builder_set_text(&first, NEW_D, 0, "one", 3);
  e = word_after(&first, 3);
  capnp_builder_set_u64(&e, 0, 2);
  if (t1)
    capnp_builder_set_text(&e, NEW_D, 0, t1, strlen(t1));
  else
    capnp_builder_set_u64(&e, 8, 3);
  CHECK(capnp_builder_serialize(src, flat, flen) == CAPNP_OK, "src ser");
  capnp_builder_free(src);
}

static void test_set_root(void) {
  capnp_builder_t src, b;
  capnp_bptr_t root, body, slot, e;
  capnp_blist_t l;
  capnp_message_t m = {0}, view = {0};
  capnp_ptr_t r, f, el;
  uint8_t *flat = NULL;
  size_t flen = 0;
  uint16_t dw = 0, pw = 0;

  capnp_builder_init(&src);
  build_src(&src, &flat, &flen, NULL);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "src read");
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "src root");
  capnp_builder_init(&b);
  CHECK(capnp_builder_set_root(&b, &r, &root) == CAPNP_OK, "sr_edit");
  capnp_message_free(&m);
  free(flat);
  CHECK(capnp_builder_get_struct(&root, 0, 1, NULL, &body, &dw, &pw) ==
            CAPNP_OK &&
            dw == 0 && pw == 1,
        "root struct");
  capnp_builder_slot(&body, dw, 0, &slot);
  CHECK(capnp_builder_get_struct_list(&slot, NEW_D, NEW_P, NULL, &l) ==
            CAPNP_OK,
        "copied list");
  e = elem(&l, 1);
  capnp_builder_set_u64(&e, 8, 42);
  e = elem(&l, 0);
  capnp_builder_set_text(&e, NEW_D, 0, "edited", 6);

  CHECK(capnp_builder_reader(&b, &view) == CAPNP_OK, "reader");
  CHECK(capnp_builder_reader_at(&view, &slot, &f) == CAPNP_OK &&
            f.kind == CAPNP_PK_LIST,
        "reader_at");
  CHECK(capnp_list_get_struct(&f, 1, &el) == CAPNP_OK, "reader elem");
  CHECK_EQ_U64(capnp_get_u64(&el, 8, 0), 42, "reader sees the edit");
  capnp_message_free(&view);
  expect_bytes(&b, "sr_edit");

  capnp_builder_init_sized(&src, 2);
  build_src(&src, &flat, &flen, "two");
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "multi read");
  CHECK(m.nsegs > 1, "source has more than 1 segment");
  capnp_root(&m, &r);
  capnp_builder_init(&b);
  CHECK(capnp_builder_set_root(&b, &r, &root) == CAPNP_OK, "sr_multiseg");
  capnp_message_free(&m);
  free(flat);
  capnp_builder_get_struct(&root, 0, 1, NULL, &body, NULL, NULL);
  capnp_builder_slot(&body, 0, 0, &slot);
  capnp_builder_get_struct_list(&slot, NEW_D, NEW_P, NULL, &l);
  e = elem(&l, 1);
  capnp_builder_set_u64(&e, 8, 7);
  expect_bytes(&b, "sr_multiseg");

  {
    const char *v[2] = {"a", "bc"};
    capnp_builder_init(&src);
    capnp_builder_root(&src, &root);
    capnp_builder_struct(&root, 0, 1, &body);
    capnp_builder_set_list_text(&body, 0, 0, v, 2);
    capnp_builder_serialize(&src, &flat, &flen);
    capnp_builder_free(&src);
  }
  capnp_message_from_flat(&m, flat, flen);
  capnp_root(&m, &r);
  capnp_builder_init(&b);
  CHECK(capnp_builder_set_root(&b, &r, &root) == CAPNP_OK,
        "sr_text_list_upgrade");
  capnp_message_free(&m);
  free(flat);
  capnp_builder_get_struct(&root, 0, 1, NULL, &body, NULL, NULL);
  capnp_builder_slot(&body, 0, 0, &slot);
  CHECK(capnp_builder_get_struct_list(&slot, NEW_D, NEW_P, NULL, &l) ==
            CAPNP_OK,
        "upgrade after setRoot");
  e = elem(&l, 1);
  capnp_builder_set_u64(&e, 0, 5);
  expect_bytes(&b, "sr_text_list_upgrade");
}

/* `m` holds a root struct whose pointer 0 is a New, or a List(New) of
 * a = 5, 6, as capnp compile encodes the schema defaults. */
static void default_msg(capnp_message_t *m, int list, capnp_ptr_t *out) {
  capnp_builder_t b;
  capnp_bptr_t root, body, s, e;
  capnp_ptr_t r;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  if (list) {
    capnp_builder_set_list_struct(&body, 0, 0, 2, NEW_D, NEW_P, &s);
    capnp_builder_set_u64(&s, 0, 5);
    e = word_after(&s, 3);
    capnp_builder_set_u64(&e, 0, 6);
  } else {
    capnp_builder_slot(&body, 0, 0, &e);
    capnp_builder_struct(&e, NEW_D, NEW_P, &s);
    capnp_builder_set_u64(&s, 0, 5);
  }
  capnp_builder_serialize(&b, &flat, &flen);
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(m, flat, flen) == CAPNP_OK, "default msg");
  free(flat);
  capnp_root(m, &r);
  CHECK(capnp_getp(&r, 0, out) == CAPNP_OK, "default ptr");
}

static void test_defaults(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot, n;
  capnp_message_t m = {0};
  capnp_ptr_t dflt;
  capnp_blist_t l;
  uint16_t dw = 0, pw = 0;
  uint64_t got = 0;
  char *t = NULL;
  size_t len = 0;

  default_msg(&m, 0, &dflt);
  start(&b, &body, &slot);
  CHECK(capnp_builder_get_struct(&slot, NEW_D, NEW_P, &dflt, &n, &dw, &pw) ==
            CAPNP_OK,
        "df_struct");
  CHECK(dw == NEW_D && pw == NEW_P, "default keeps its full size");
  CHECK(capnp_builder_get_u64(&n, 0, &got) == CAPNP_OK && got == 5,
        "default value");
  capnp_builder_set_u64(&n, 8, 1);
  expect_bytes(&b, "df_struct");
  capnp_message_free(&m);

  memset(&m, 0, sizeof m);
  default_msg(&m, 1, &dflt);
  start(&b, &body, &slot);
  CHECK(capnp_builder_get_struct_list(&slot, NEW_D, NEW_P, &dflt, &l) ==
            CAPNP_OK &&
            l.count == 2,
        "df_list");
  n = elem(&l, 1);
  capnp_builder_set_u64(&n, 8, 9);
  expect_bytes(&b, "df_list");
  capnp_message_free(&m);

  start(&b, &body, &slot);
  CHECK(capnp_builder_get_text(&slot, "dflt", 4, &t, &len) == CAPNP_OK,
        "df_text");
  CHECK_STREQ(t, len, "dflt", "df_text value");
  t[0] = 'D';
  expect_bytes(&b, "df_text");
}

static void u32_orphan(capnp_builder_t *b, uint32_t n, capnp_orphan_t *o) {
  capnp_bptr_t s;
  uint32_t i;
  CHECK(capnp_builder_new_orphan_list(b, CAPNP_SZ_FOUR, n, o, &s) == CAPNP_OK,
        "u32 orphan");
  for (i = 0; i < n; i++)
    capnp_builder_set_u32(&s, i * 4, i + 1);
}

static void text_orphan(capnp_builder_t *b, const char *t, capnp_orphan_t *o) {
  capnp_bptr_t s;
  uint32_t n = (uint32_t)strlen(t) + 1, i;
  CHECK(capnp_builder_new_orphan_list(b, CAPNP_SZ_BYTE, n, o, &s) == CAPNP_OK,
        "text orphan");
  for (i = 0; i + 1 < n; i++)
    capnp_builder_set_u8(&s, i, (uint8_t)t[i]);
}

static void test_truncate_flat(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot, s;
  capnp_orphan_t o, blocker, keep;
  uint32_t i;

  start(&b, &body, &slot);
  u32_orphan(&b, 5, &o);
  CHECK(capnp_builder_orphan_truncate(&o, 3, 0, 0, 0) == CAPNP_OK,
        "tr_u32_shrink");
  CHECK_EQ_U32(o.count, 3, "orphan count follows");
  CHECK(capnp_builder_adopt(&slot, &o) == CAPNP_OK, "adopt");
  expect_bytes(&b, "tr_u32_shrink");

  start(&b, &body, &slot);
  u32_orphan(&b, 3, &o);
  CHECK(capnp_builder_orphan_truncate(&o, 6, 0, 0, 0) == CAPNP_OK,
        "tr_u32_grow");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_u32_grow");

  start(&b, &body, &slot);
  u32_orphan(&b, 3, &o);
  capnp_builder_new_orphan_list(&b, CAPNP_SZ_FOUR, 2, &blocker, &s);
  capnp_builder_set_u32(&s, 0, 0xaaaa);
  CHECK(capnp_builder_orphan_truncate(&o, 6, 0, 0, 0) == CAPNP_OK,
        "tr_u32_grow_move");
  CHECK(capnp_builder_orphan_free(&blocker) == CAPNP_OK, "free blocker");
  CHECK(capnp_builder_adopt(&slot, &o) == CAPNP_OK, "adopt moved");
  expect_bytes(&b, "tr_u32_grow_move");

  start(&b, &body, &slot);
  u32_orphan(&b, 5, &o);
  capnp_builder_new_orphan_list(&b, CAPNP_SZ_FOUR, 1, &keep, &s);
  CHECK(capnp_builder_orphan_truncate(&o, 1, 0, 0, 0) == CAPNP_OK,
        "tr_u32_shrink_mid");
  capnp_builder_adopt(&slot, &o);
  capnp_builder_set_u32(&s, 0, 0xbbbb);
  CHECK(capnp_builder_adopt(&slot, &keep) == CAPNP_OK, "adopt keep");
  expect_bytes(&b, "tr_u32_shrink_mid");

  start(&b, &body, &slot);
  text_orphan(&b, "hello", &o);
  CHECK(capnp_builder_orphan_truncate_text(&o, 2) == CAPNP_OK,
        "tr_text_shrink");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_text_shrink");

  start(&b, &body, &slot);
  text_orphan(&b, "hi", &o);
  CHECK(capnp_builder_orphan_truncate_text(&o, 9) == CAPNP_OK, "tr_text_grow");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_text_grow");

  start(&b, &body, &slot);
  text_orphan(&b, "hi", &o);
  capnp_builder_new_orphan_list(&b, CAPNP_SZ_FOUR, 1, &blocker, NULL);
  CHECK(capnp_builder_orphan_truncate_text(&o, 12) == CAPNP_OK,
        "tr_text_grow_move");
  capnp_builder_orphan_free(&blocker);
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_text_grow_move");

  start(&b, &body, &slot);
  capnp_builder_new_orphan_list(&b, CAPNP_SZ_BYTE, 10, &o, &s);
  for (i = 0; i < 10; i++)
    capnp_builder_set_u8(&s, i, (uint8_t)(i + 1));
  CHECK(capnp_builder_orphan_truncate(&o, 4, 0, 0, 0) == CAPNP_OK,
        "tr_data_shrink");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_data_shrink");

  start(&b, &body, &slot);
  capnp_builder_new_orphan_list(&b, CAPNP_SZ_BIT, 10, &o, &s);
  for (i = 0; i < 10; i++)
    capnp_builder_set_bool(&s, i, 1);
  CHECK(capnp_builder_orphan_truncate(&o, 3, 0, 0, 0) == CAPNP_OK,
        "tr_bool_shrink");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_bool_shrink");
}

static void test_truncate_ptrs(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot, s, e;
  capnp_orphan_t o;
  capnp_blist_t l;
  uint32_t i;

  start(&b, &body, &slot);
  capnp_builder_new_orphan_list(&b, CAPNP_SZ_PTR, 3, &o, &s);
  capnp_builder_set_text(&s, 0, 0, "a", 1);
  capnp_builder_set_text(&s, 0, 1, "b", 1);
  capnp_builder_set_text(&s, 0, 2, "c", 1);
  CHECK(capnp_builder_orphan_truncate(&o, 1, 0, 0, 0) == CAPNP_OK,
        "tr_ptr_shrink");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_ptr_shrink");

  start(&b, &body, &slot);
  capnp_builder_new_orphan_list(&b, CAPNP_SZ_PTR, 1, &o, &s);
  capnp_builder_set_text(&s, 0, 0, "a", 1);
  CHECK(capnp_builder_orphan_truncate(&o, 3, 0, 0, 0) == CAPNP_OK,
        "tr_ptr_grow_move");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_ptr_grow_move");

  start(&b, &body, &slot);
  capnp_builder_new_orphan_list(&b, CAPNP_SZ_PTR, 2, &o, &s);
  CHECK(capnp_builder_orphan_truncate(&o, 4, 0, 0, 0) == CAPNP_OK,
        "tr_ptr_grow");
  capnp_builder_adopt(&slot, &o);
  CHECK(capnp_builder_get_list(&slot, CAPNP_SZ_PTR, NULL, &l) == CAPNP_OK &&
            l.count == 4,
        "grown pointer list");
  e = elem(&l, 3);
  capnp_builder_set_text(&e, 0, 0, "d", 1);
  expect_bytes(&b, "tr_ptr_grow");

  start(&b, &body, &slot);
  capnp_builder_new_orphan_struct_list(&b, 3, NEW_D, NEW_P, &o, &s);
  for (i = 0; i < 3; i++) {
    e = word_after(&s, 3 * i);
    capnp_builder_set_u64(&e, 0, i + 1);
  }
  capnp_builder_set_text(&e, NEW_D, 0, "gone", 4);
  CHECK(capnp_builder_orphan_truncate(&o, 1, 0, 0, 0) == CAPNP_OK,
        "tr_struct_shrink");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_struct_shrink");

  start(&b, &body, &slot);
  capnp_builder_new_orphan_struct_list(&b, 1, NEW_D, NEW_P, &o, &s);
  capnp_builder_set_u64(&s, 0, 1);
  CHECK(capnp_builder_orphan_truncate(&o, 3, 0, 0, 0) == CAPNP_OK,
        "tr_struct_grow");
  capnp_builder_adopt(&slot, &o);
  capnp_builder_get_struct_list(&slot, NEW_D, NEW_P, NULL, &l);
  CHECK_EQ_U32(l.count, 3, "grown struct list");
  e = elem(&l, 2);
  capnp_builder_set_u64(&e, 8, 5);
  expect_bytes(&b, "tr_struct_grow");

  start(&b, &body, &slot);
  capnp_builder_new_orphan_struct_list(&b, 2, NEW_D, NEW_P, &o, &s);
  capnp_builder_set_u64(&s, 0, 1);
  e = word_after(&s, 3);
  capnp_builder_set_text(&e, NEW_D, 0, "t", 1);
  CHECK(capnp_builder_orphan_truncate(&o, 3, 0, 0, 0) == CAPNP_OK,
        "tr_struct_grow_move");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_struct_grow_move");
}

static void test_truncate_other(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot;
  capnp_orphan_t o;

  start(&b, &body, &slot);
  capnp_builder_new_orphan_struct(&b, NEW_D, NEW_P, &o, NULL);
  expect_kind(capnp_builder_orphan_truncate(&o, 1, CAPNP_SZ_BYTE, 0, 0),
              "tr_struct_orphan");
  CHECK(o.live, "struct orphan untouched");
  capnp_builder_free(&b);

  start(&b, &body, &slot);
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK && o.kind == CAPNP_PK_NULL,
        "disown null");
  CHECK(capnp_builder_orphan_truncate(&o, 0, CAPNP_SZ_FOUR, 0, 0) == CAPNP_OK,
        "tr_null_zero");
  CHECK(capnp_builder_adopt(&slot, &o) == CAPNP_OK, "adopt null");
  expect_bytes(&b, "tr_null_zero");

  start(&b, &body, &slot);
  capnp_builder_disown(&slot, &o);
  CHECK(capnp_builder_orphan_truncate(&o, 2, CAPNP_SZ_FOUR, 0, 0) == CAPNP_OK,
        "tr_null_grow");
  CHECK(o.kind == CAPNP_PK_LIST && o.count == 2, "null orphan became a list");
  capnp_builder_adopt(&slot, &o);
  expect_bytes(&b, "tr_null_grow");

  start(&b, &body, &slot);
  u32_orphan(&b, 2, &o);
  capnp_builder_adopt(&slot, &o);
  CHECK(capnp_builder_orphan_truncate(&o, 1, 0, 0, 0) == CAPNP_ERR_ARG,
        "adopted orphan is not live");
  capnp_builder_free(&b);
}

static void test_body_getters(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot, s;
  uint8_t u8 = 0;
  uint16_t u16 = 0;
  uint64_t u64 = 0;
  float f32 = 0;
  double f64 = 0;
  int bit = -1;

  start(&b, &body, &slot);
  capnp_builder_struct(&slot, 2, 0, &s);
  capnp_builder_set_u8(&s, 0, 0xab);
  capnp_builder_set_u16(&s, 2, 0xbeef);
  capnp_builder_set_f32(&s, 4, 1.5f);
  capnp_builder_set_f64(&s, 8, -2.25);
  capnp_builder_set_bool(&s, 1, 1);
  CHECK(capnp_builder_get_u8(&s, 0, &u8) == CAPNP_OK && u8 == 0xab, "u8");
  CHECK(capnp_builder_get_u16(&s, 2, &u16) == CAPNP_OK && u16 == 0xbeef, "u16");
  CHECK(capnp_builder_get_f32(&s, 4, &f32) == CAPNP_OK && f32 == 1.5f, "f32");
  CHECK(capnp_builder_get_f64(&s, 8, &f64) == CAPNP_OK && f64 == -2.25, "f64");
  CHECK(capnp_builder_get_bool(&s, 1, &bit) == CAPNP_OK && bit == 1, "bool");
  CHECK(capnp_builder_get_bool(&s, 2, &bit) == CAPNP_OK && bit == 0, "bool 0");
  CHECK(capnp_builder_get_u64(&s, 8, &u64) == CAPNP_OK, "u64");
  s.word = b.segs[0].cap;
  CHECK(capnp_builder_get_u64(&s, 0, &u64) == CAPNP_ERR_BOUNDS,
        "read past the segment");
  capnp_builder_free(&b);
}

/* A read of `width` bytes returned `rc` and, on success, `v`. C++ reads
 * the same bytes or throws. */
static void expect_read(int rc, uint64_t v, size_t width, const char *name) {
  const struct oracle_case *c = oracle(name);
  uint8_t got[8], *want;
  size_t i, wlen;
  if (!c->hex) {
    if (rc != CAPNP_ERR_BOUNDS)
      fprintf(stderr, "  %s rc %d\n", name, rc);
    CHECK(rc == CAPNP_ERR_BOUNDS, name);
    return;
  }
  CHECK(rc == CAPNP_OK, name);
  for (i = 0; i < width; i++)
    got[i] = (uint8_t)(v >> (8 * i));
  want = unhex(c->hex, &wlen);
  CHECK(wlen == width && memcmp(got, want, width) == 0, name);
  free(want);
}

/* The struct ends the used words of a segment with room for 16 words, as
 * in the C++ case, so each read past its data section is past the used
 * words and inside the capacity. */
static void test_body_getter_bounds(void) {
  capnp_builder_t b;
  capnp_bptr_t root, s;
  uint8_t u8 = 0;
  uint32_t u32 = 0, i;
  uint64_t u64 = 0;
  double f64 = 0;
  int bit = 0, rc;

  capnp_builder_init_sized(&b, 16);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 2, 0, &s);
  for (i = 0; i < 16; i++)
    capnp_builder_set_u8(&s, i, (uint8_t)(i == 15 ? 0x80 : 0xa0 + i));
  CHECK(capnp_builder_seg_words(&b, 0) == 3 && b.segs[0].cap == 16,
        "struct ends the used words");
  rc = capnp_builder_get_u8(&s, 15, &u8);
  expect_read(rc, u8, 1, "rd_u8_last");
  rc = capnp_builder_get_u8(&s, 16, &u8);
  expect_read(rc, u8, 1, "rd_u8_past");
  rc = capnp_builder_get_u8(&s, 64, &u8);
  expect_read(rc, u8, 1, "rd_u8_far");
  rc = capnp_builder_get_u32(&s, 14, &u32);
  expect_read(rc, u32, 4, "rd_u32_straddle");
  rc = capnp_builder_get_u64(&s, 8, &u64);
  expect_read(rc, u64, 8, "rd_u64_last");
  rc = capnp_builder_get_u64(&s, 16, &u64);
  expect_read(rc, u64, 8, "rd_u64_past");
  rc = capnp_builder_get_f64(&s, 16, &f64);
  expect_read(rc, 0, 8, "rd_u64_past");
  rc = capnp_builder_get_bool(&s, 127, &bit);
  expect_read(rc, (uint64_t)bit, 1, "rd_bool_last");
  rc = capnp_builder_get_bool(&s, 128, &bit);
  expect_read(rc, (uint64_t)bit, 1, "rd_bool_past");
  capnp_builder_free(&b);
}

int main(void) {
  test_list_upgrade();
  test_list_upgrade_far();
  test_get_list();
  test_get_struct();
  test_get_blob();
  test_set_root();
  test_defaults();
  test_truncate_flat();
  test_truncate_ptrs();
  test_truncate_other();
  test_body_getters();
  test_body_getter_bounds();
  if (g_failures) {
    fprintf(stderr, "%d failures\n", g_failures);
    return 1;
  }
  printf("ok\n");
  return 0;
}
