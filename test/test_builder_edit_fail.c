/* SPDX-License-Identifier: MIT
 *
 * Allocation failures while a builder upgrade or an orphan truncate moves
 * pointers to another segment. The source segment is full, so each moved
 * pointer needs a landing pad from a new segment. The Nth allocation
 * after the call starts fails, for each N until the call succeeds. A
 * failed call must return CAPNP_ERR_ALLOC and leave the old object
 * reachable with all of its children, and the same call must then
 * succeed.
 */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_message.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int g_fail_at;

static int fail_now(void) {
  return g_fail_at > 0 && --g_fail_at == 0;
}

void *__real_calloc(size_t n, size_t size);
void *__real_malloc(size_t size);
void *__real_realloc(void *p, size_t size);

void *__wrap_calloc(size_t n, size_t size) {
  return fail_now() ? NULL : __real_calloc(n, size);
}

void *__wrap_malloc(size_t size) {
  return fail_now() ? NULL : __real_malloc(size);
}

void *__wrap_realloc(void *p, size_t size) {
  return fail_now() ? NULL : __real_realloc(p, size);
}

#define SEG_WORDS 12u

static void start(capnp_builder_t *b, capnp_bptr_t *slot) {
  capnp_bptr_t root, body;
  capnp_builder_init_sized(b, SEG_WORDS);
  capnp_builder_set_max_seg_words(b, SEG_WORDS);
  CHECK(capnp_builder_root(b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK, "root struct");
  CHECK(capnp_builder_slot(&body, 0, 0, slot) == CAPNP_OK, "slot");
}

/* Fill segment 0 to SEG_WORDS with a byte list in pointer `p` of `body`. */
static void fill(capnp_builder_t *b, const capnp_bptr_t *body, uint16_t dw,
                 uint16_t p) {
  size_t used = capnp_builder_seg_words(b, 0);
  uint8_t v[64] = {0};
  CHECK(used < SEG_WORDS, "room to fill");
  CHECK(capnp_builder_set_list_u8(body, dw, p, v,
                                  (SEG_WORDS - used) * 8u) == CAPNP_OK,
        "fill");
  CHECK(capnp_builder_nsegs(b) == 1 &&
            capnp_builder_seg_words(b, 0) == SEG_WORDS,
        "segment 0 full");
}

static int text_is(const capnp_bptr_t *body, uint16_t dw, uint16_t p,
                   const char *want) {
  capnp_bptr_t s;
  char *t = NULL;
  size_t len = 0;
  if (capnp_builder_slot(body, dw, p, &s) != CAPNP_OK)
    return 0;
  if (capnp_builder_get_text(&s, NULL, 0, &t, &len) != CAPNP_OK)
    return 0;
  return t && len == strlen(want) && memcmp(t, want, len) == 0;
}

/* The flat message reads back and canonicalizes. */
static void message_ok(capnp_builder_t *b, const char *name) {
  uint8_t *flat = NULL, *canon = NULL;
  size_t flen = 0, clen = 0;
  capnp_message_t m;
  memset(&m, 0, sizeof(m));
  CHECK(capnp_builder_serialize(b, &flat, &flen) == CAPNP_OK, name);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, name);
  CHECK(capnp_canonicalize(&m, &canon, &clen) == CAPNP_OK, name);
  free(canon);
  capnp_message_free(&m);
  free(flat);
}

struct scenario {
  const char *name;
  void (*build)(capnp_builder_t *b, capnp_bptr_t *slot, capnp_orphan_t *o);
  int (*run)(capnp_bptr_t *slot, capnp_orphan_t *o);
  /* 1 when the old object is intact, 0 when it has the new shape. */
  int (*check)(capnp_bptr_t *slot, capnp_orphan_t *o, int old);
};

/* A struct (1 data word, 3 pointers) upgraded to 2 data words. */
static void build_struct(capnp_builder_t *b, capnp_bptr_t *slot,
                         capnp_orphan_t *o) {
  capnp_bptr_t s;
  (void)o;
  start(b, slot);
  CHECK(capnp_builder_struct(slot, 1, 3, &s) == CAPNP_OK, "struct");
  capnp_builder_set_u64(&s, 0, 77);
  capnp_builder_set_text(&s, 1, 0, "a", 1);
  capnp_builder_set_text(&s, 1, 1, "b", 1);
  fill(b, &s, 1, 2);
}

static int run_struct(capnp_bptr_t *slot, capnp_orphan_t *o) {
  capnp_bptr_t n;
  (void)o;
  return capnp_builder_get_struct(slot, 2, 3, NULL, &n, NULL, NULL);
}

static int check_struct(capnp_bptr_t *slot, capnp_orphan_t *o, int old) {
  capnp_bptr_t s;
  uint16_t dw = 0, pw = 0;
  uint64_t v = 0;
  (void)o;
  if (capnp_builder_get_struct(slot, 0, 0, NULL, &s, &dw, &pw) != CAPNP_OK)
    return 0;
  if (dw != (old ? 1 : 2) || pw != 3)
    return 0;
  if (capnp_builder_get_u64(&s, 0, &v) != CAPNP_OK || v != 77)
    return 0;
  return text_is(&s, dw, 0, "a") && text_is(&s, dw, 1, "b");
}

/* A composite list of 2 (1 data word, 1 pointer) upgraded to 2 data
 * words. */
static void build_comp(capnp_builder_t *b, capnp_bptr_t *slot,
                       capnp_orphan_t *o) {
  capnp_bptr_t body, first, e;
  (void)o;
  capnp_builder_init_sized(b, SEG_WORDS);
  capnp_builder_set_max_seg_words(b, SEG_WORDS);
  {
    capnp_bptr_t root;
    CHECK(capnp_builder_root(b, &root) == CAPNP_OK, "root");
    CHECK(capnp_builder_struct(&root, 0, 2, &body) == CAPNP_OK, "root");
  }
  CHECK(capnp_builder_slot(&body, 0, 0, slot) == CAPNP_OK, "slot");
  CHECK(capnp_builder_set_list_struct(&body, 0, 0, 2, 1, 1, &first) ==
            CAPNP_OK,
        "list");
  capnp_builder_set_u64(&first, 0, 5);
  capnp_builder_set_text(&first, 1, 0, "a", 1);
  e = first;
  e.word += 2;
  capnp_builder_set_u64(&e, 0, 6);
  capnp_builder_set_text(&e, 1, 0, "b", 1);
  fill(b, &body, 0, 1);
}

static int run_comp(capnp_bptr_t *slot, capnp_orphan_t *o) {
  capnp_blist_t l;
  (void)o;
  return capnp_builder_get_struct_list(slot, 2, 1, NULL, &l);
}

static int check_comp(capnp_bptr_t *slot, capnp_orphan_t *o, int old) {
  capnp_blist_t l;
  capnp_bptr_t e;
  uint64_t v = 0;
  uint32_t i;
  uint16_t dw = old ? 1 : 2;
  (void)o;
  if (capnp_builder_get_struct_list(slot, 0, 0, NULL, &l) != CAPNP_OK)
    return 0;
  if (l.count != 2 || l.data_bits != 64u * dw || l.pwords != 1)
    return 0;
  for (i = 0; i < 2; i++) {
    if (capnp_builder_list_elem(&l, i, &e, NULL) != CAPNP_OK)
      return 0;
    if (capnp_builder_get_u64(&e, 0, &v) != CAPNP_OK || v != 5 + i)
      return 0;
    if (!text_is(&e, dw, 0, i ? "b" : "a"))
      return 0;
  }
  return 1;
}

/* A pointer list of 2 texts upgraded to a composite list. */
static void build_ptrs(capnp_builder_t *b, capnp_bptr_t *slot,
                       capnp_orphan_t *o) {
  capnp_bptr_t body, start_el;
  (void)o;
  capnp_builder_init_sized(b, SEG_WORDS);
  capnp_builder_set_max_seg_words(b, SEG_WORDS);
  {
    capnp_bptr_t root;
    CHECK(capnp_builder_root(b, &root) == CAPNP_OK, "root");
    CHECK(capnp_builder_struct(&root, 0, 2, &body) == CAPNP_OK, "root");
  }
  CHECK(capnp_builder_slot(&body, 0, 0, slot) == CAPNP_OK, "slot");
  CHECK(capnp_builder_init_ptr_list(&body, 0, 0, 2, &start_el) == CAPNP_OK,
        "ptr list");
  capnp_builder_set_text(&start_el, 0, 0, "a", 1);
  capnp_builder_set_text(&start_el, 0, 1, "b", 1);
  fill(b, &body, 0, 1);
}

static int run_ptrs(capnp_bptr_t *slot, capnp_orphan_t *o) {
  capnp_blist_t l;
  (void)o;
  return capnp_builder_get_struct_list(slot, 1, 1, NULL, &l);
}

static int check_ptrs(capnp_bptr_t *slot, capnp_orphan_t *o, int old) {
  capnp_blist_t l;
  capnp_bptr_t e;
  uint32_t i;
  (void)o;
  if (old) {
    if (capnp_builder_get_list(slot, CAPNP_SZ_PTR, NULL, &l) != CAPNP_OK ||
        l.esize != CAPNP_SZ_PTR || l.count != 2)
      return 0;
    return text_is(&l.start, 0, 0, "a") && text_is(&l.start, 0, 1, "b");
  }
  if (capnp_builder_get_struct_list(slot, 0, 0, NULL, &l) != CAPNP_OK ||
      l.esize != CAPNP_SZ_COMPOSITE || l.count != 2)
    return 0;
  for (i = 0; i < 2; i++) {
    if (capnp_builder_list_elem(&l, i, &e, NULL) != CAPNP_OK ||
        !text_is(&e, 1, 0, i ? "b" : "a"))
      return 0;
  }
  return 1;
}

/* A pointer list orphan of 2 texts grown to 3 elements. */
static void build_tr_ptrs(capnp_builder_t *b, capnp_bptr_t *slot,
                          capnp_orphan_t *o) {
  capnp_bptr_t body, s;
  capnp_builder_init_sized(b, SEG_WORDS);
  capnp_builder_set_max_seg_words(b, SEG_WORDS);
  {
    capnp_bptr_t root;
    CHECK(capnp_builder_root(b, &root) == CAPNP_OK, "root");
    CHECK(capnp_builder_struct(&root, 0, 2, &body) == CAPNP_OK, "root");
  }
  CHECK(capnp_builder_slot(&body, 0, 0, slot) == CAPNP_OK, "slot");
  CHECK(capnp_builder_new_orphan_list(b, CAPNP_SZ_PTR, 2, o, &s) == CAPNP_OK,
        "orphan");
  capnp_builder_set_text(&s, 0, 0, "a", 1);
  capnp_builder_set_text(&s, 0, 1, "b", 1);
  fill(b, &body, 0, 1);
}

static int run_tr_ptrs(capnp_bptr_t *slot, capnp_orphan_t *o) {
  (void)slot;
  return capnp_builder_orphan_truncate(o, 3, 0, 0, 0);
}

static int check_tr_ptrs(capnp_bptr_t *slot, capnp_orphan_t *o, int old) {
  capnp_blist_t l;
  if (capnp_builder_adopt(slot, o) != CAPNP_OK)
    return 0;
  if (capnp_builder_get_list(slot, CAPNP_SZ_PTR, NULL, &l) != CAPNP_OK ||
      l.count != (old ? 2u : 3u))
    return 0;
  if (capnp_builder_disown(slot, o) != CAPNP_OK)
    return 0;
  {
    capnp_bptr_t s = l.start;
    return text_is(&s, 0, 0, "a") && text_is(&s, 0, 1, "b");
  }
}

/* A composite orphan of 2 (0 data words, 1 pointer) grown to 3. */
static void build_tr_comp(capnp_builder_t *b, capnp_bptr_t *slot,
                          capnp_orphan_t *o) {
  capnp_bptr_t body, first, e;
  capnp_builder_init_sized(b, SEG_WORDS);
  capnp_builder_set_max_seg_words(b, SEG_WORDS);
  {
    capnp_bptr_t root;
    CHECK(capnp_builder_root(b, &root) == CAPNP_OK, "root");
    CHECK(capnp_builder_struct(&root, 0, 2, &body) == CAPNP_OK, "root");
  }
  CHECK(capnp_builder_slot(&body, 0, 0, slot) == CAPNP_OK, "slot");
  CHECK(capnp_builder_new_orphan_struct_list(b, 2, 0, 1, o, &first) ==
            CAPNP_OK,
        "orphan");
  capnp_builder_set_text(&first, 0, 0, "a", 1);
  e = first;
  e.word += 1;
  capnp_builder_set_text(&e, 0, 0, "b", 1);
  fill(b, &body, 0, 1);
}

static int run_tr_comp(capnp_bptr_t *slot, capnp_orphan_t *o) {
  (void)slot;
  return capnp_builder_orphan_truncate(o, 3, 0, 0, 0);
}

static int check_tr_comp(capnp_bptr_t *slot, capnp_orphan_t *o, int old) {
  capnp_blist_t l;
  capnp_bptr_t e;
  uint32_t i;
  if (capnp_builder_adopt(slot, o) != CAPNP_OK)
    return 0;
  if (capnp_builder_get_struct_list(slot, 0, 1, NULL, &l) != CAPNP_OK ||
      l.count != (old ? 2u : 3u))
    return 0;
  for (i = 0; i < 2; i++) {
    if (capnp_builder_list_elem(&l, i, &e, NULL) != CAPNP_OK ||
        !text_is(&e, 0, 0, i ? "b" : "a"))
      return 0;
  }
  return capnp_builder_disown(slot, o) == CAPNP_OK;
}

static const struct scenario k_scenarios[] = {
    {"get_struct", build_struct, run_struct, check_struct},
    {"get_struct_list composite", build_comp, run_comp, check_comp},
    {"get_struct_list pointers", build_ptrs, run_ptrs, check_ptrs},
    {"truncate pointers", build_tr_ptrs, run_tr_ptrs, check_tr_ptrs},
    {"truncate composite", build_tr_comp, run_tr_comp, check_tr_comp},
};

static void run_scenario(const struct scenario *sc) {
  int n, failed = 0, rc = CAPNP_ERR_ALLOC;
  char msg[128];
  for (n = 1; n < 64 && rc != CAPNP_OK; n++) {
    capnp_builder_t b;
    capnp_bptr_t slot;
    capnp_orphan_t o;
    memset(&o, 0, sizeof(o));
    sc->build(&b, &slot, &o);
    g_fail_at = n;
    rc = sc->run(&slot, &o);
    g_fail_at = 0;
    if (rc != CAPNP_OK) {
      failed++;
      snprintf(msg, sizeof(msg), "%s: allocation %d fails with ALLOC",
               sc->name, n);
      CHECK(rc == CAPNP_ERR_ALLOC, msg);
      snprintf(msg, sizeof(msg), "%s: allocation %d keeps the old object",
               sc->name, n);
      CHECK(sc->check(&slot, &o, 1), msg);
      message_ok(&b, msg);
      snprintf(msg, sizeof(msg), "%s: retry after allocation %d", sc->name,
               n);
      CHECK(sc->run(&slot, &o) == CAPNP_OK, msg);
    }
    snprintf(msg, sizeof(msg), "%s: new shape after allocation %d", sc->name,
             n);
    CHECK(sc->check(&slot, &o, 0), msg);
    message_ok(&b, msg);
    capnp_builder_free(&b);
  }
  snprintf(msg, sizeof(msg), "%s: some allocation failed", sc->name);
  CHECK(failed >= 2, msg);
  snprintf(msg, sizeof(msg), "%s: the call succeeds without a failure",
           sc->name);
  CHECK(rc == CAPNP_OK, msg);
}

int main(void) {
  size_t i;
  for (i = 0; i < sizeof(k_scenarios) / sizeof(k_scenarios[0]); i++)
    run_scenario(&k_scenarios[i]);
  if (g_failures) {
    fprintf(stderr, "%d failures\n", g_failures);
    return 1;
  }
  printf("ok\n");
  return 0;
}
