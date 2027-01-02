/* SPDX-License-Identifier: MIT */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_message.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int load_file(const char *path, uint8_t **out, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *buf;
  if (!f)
    return -1;
  if (fseek(f, 0, SEEK_END) || (sz = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
    fclose(f);
    return -1;
  }
  buf = malloc((size_t)sz);
  if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  *out = buf;
  *out_len = (size_t)sz;
  return 0;
}

/* Trailing unset fields truncated; re-read still works. */
static void test_truncate_defaults(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint8_t *flat = NULL, *canon = NULL, *framed = NULL;
  size_t flen = 0, clen = 0, frlen = 0;
  capnp_message_t m = {0}, m2 = {0};
  capnp_ptr_t r;

  /* Struct with 2 data words but only first used; second stays zero → truncate. */
  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 2, 0, &body);
  capnp_builder_set_u32(&body, 0, 7);
  /* word 1 remains zero */
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat");
  free(flat);
  CHECK(capnp_canonicalize(&m, &canon, &clen) == CAPNP_OK, "canon");
  /* Canonical should be smaller than 2-data-word form (root + 1 data word). */
  CHECK(clen == 16, "root+1 data word"); /* 2 words */
  CHECK(capnp_canonicalize_framed(&m, &framed, &frlen) == CAPNP_OK, "framed");
  capnp_message_free(&m);
  CHECK(capnp_message_from_flat(&m2, framed, frlen) == CAPNP_OK, "reopen");
  free(framed);
  free(canon);
  CHECK(capnp_root(&m2, &r) == CAPNP_OK, "root");
  CHECK_EQ_U32(capnp_get_u32(&r, 0, 0), 7, "value");
  /* past end default still works on truncated wire */
  CHECK_EQ_U32(capnp_get_u32(&r, 8, 99), 99, "default past end");
  capnp_message_free(&m2);
}

static void test_addressbook_canonical_readable(void) {
  const char *src = getenv("CAPNP_JANET_SOURCE_ROOT");
  char path[1024];
  uint8_t *bin = NULL, *canon = NULL, *framed = NULL;
  size_t blen = 0, clen = 0, frlen = 0;
  capnp_message_t m = {0}, m2 = {0};
  capnp_ptr_t book, people, alice;
  const char *s;
  size_t n;

  if (!src || !src[0])
    src = ".";
  snprintf(path, sizeof(path), "%s/test/fixtures/addressbook_alice_bob.bin",
           src);
  if (load_file(path, &bin, &blen) != 0) {
    fprintf(stderr, "SKIP addressbook canonical\n");
    return;
  }
  CHECK(capnp_message_from_flat(&m, bin, blen) == CAPNP_OK, "flat");
  free(bin);
  CHECK(capnp_canonicalize(&m, &canon, &clen) == CAPNP_OK, "canon");
  CHECK(clen > 0 && clen % 8 == 0, "aligned");
  CHECK(capnp_canonicalize_framed(&m, &framed, &frlen) == CAPNP_OK, "framed");
  capnp_message_free(&m);

  /* Compare to official golden if present */
  {
    char gpath[1024];
    uint8_t *golden = NULL;
    size_t glen = 0;
    snprintf(gpath, sizeof(gpath),
             "%s/test/fixtures/addressbook_alice_bob.canonical", src);
    if (load_file(gpath, &golden, &glen) == 0) {
      CHECK(glen == clen && memcmp(golden, canon, clen) == 0,
            "matches official canonical");
      free(golden);
    }
  }

  free(canon);
  CHECK(capnp_message_from_flat(&m2, framed, frlen) == CAPNP_OK, "reopen");
  free(framed);
  CHECK(capnp_root(&m2, &book) == CAPNP_OK, "root");
  CHECK(capnp_getp(&book, 0, &people) == CAPNP_OK, "people");
  CHECK_EQ_U32(capnp_list_len(&people), 2, "2");
  CHECK(capnp_list_getp(&people, 0, &alice) == CAPNP_OK, "alice");
  CHECK(capnp_get_text(&alice, 0, &s, &n) == CAPNP_OK, "name");
  CHECK_STREQ(s, n, "Alice", "Alice");
  capnp_message_free(&m2);
}

struct oracle_row {
  unsigned long long trav;
  int nest;
  const char *in;
  const char *path;
  int canon_rc;
  const char *canon;
  int is_rc;
  int is_canon;
  /* Words isCanonical reads at 8 Mi words and the row's nesting limit,
   * and its result there. -1 when it throws there. */
  long long is_words;
  int is_big;
};

static const struct oracle_row oracle[] = {
#include "canonical_oracle.inc"
};

static uint8_t *unhex(const char *h, size_t *n) {
  size_t len = strlen(h) / 2, i;
  /* FlatArrayMessageReader reads whole words, so the oracle zero-pads. */
  size_t padded = (len + 7) / 8 * 8;
  uint8_t *b = calloc(padded ? padded : 1, 1);
  for (i = 0; b && i < len; i++) {
    unsigned v = 0;
    sscanf(h + 2 * i, "%2x", &v);
    b[i] = (uint8_t)v;
  }
  *n = padded;
  return b;
}

static void tohex(const uint8_t *b, size_t n, char *out) {
  size_t i;
  for (i = 0; i < n; i++)
    snprintf(out + 2 * i, 3, "%02x", b[i]);
  out[2 * n] = 0;
}

/* The struct a path names, read as scripts/canonical-probe.cc reads it:
 * `pK` is pointer K as a struct, `lK.I` is element I of pointer K. */
static int walk_path(capnp_message_t *m, const char *path, capnp_ptr_t *out) {
  capnp_ptr_t cur, next;
  int rc = capnp_root(m, &cur);
  while (rc == CAPNP_OK && *path) {
    char *end;
    unsigned long k = strtoul(path + 1, &end, 10);
    rc = capnp_getp(&cur, (uint16_t)k, &next);
    if (rc == CAPNP_OK && path[0] == 'l') {
      unsigned long i = strtoul(end + 1, &end, 10);
      capnp_ptr_t list = next;
      rc = capnp_list_get_struct(&list, (uint32_t)i, &next);
    }
    cur = next;
    path = *end == '/' ? end + 1 : end;
  }
  *out = cur;
  return rc;
}

/* capnp_canonicalize, capnp_canonicalize_struct and
 * capnp_message_is_canonical against AnyStruct::canonicalize and
 * MessageReader::isCanonical. */
static void test_oracle(void) {
  size_t r;
  for (r = 0; r < sizeof oracle / sizeof oracle[0]; r++) {
    const struct oracle_row *o = &oracle[r];
    size_t n = 0, clen = 0;
    uint8_t *in = unhex(o->in, &n), *canon = NULL;
    capnp_message_t m = {0};
    char msg[64];
    int rc, yes = -1;
    snprintf(msg, sizeof msg, "oracle row %zu", r);
    CHECK(in != NULL, msg);
    if (!in)
      continue;
    rc = capnp_message_from_flat(&m, in, n);
    CHECK_EQ_U32(rc, CAPNP_OK, msg);
    if (rc != CAPNP_OK) {
      free(in);
      continue;
    }
    m.traversal_left = o->trav;
    m.depth_limit = o->nest;
    if (o->path[0]) {
      capnp_ptr_t s;
      rc = walk_path(&m, o->path, &s);
      CHECK_EQ_U32(rc, CAPNP_OK, msg);
      if (rc == CAPNP_OK)
        rc = capnp_canonicalize_struct(&s, &canon, &clen);
    } else {
      rc = capnp_canonicalize(&m, &canon, &clen);
    }
    CHECK_EQ_U32(rc, o->canon_rc, msg);
    if (rc == CAPNP_OK && o->canon_rc == CAPNP_OK) {
      char *got = malloc(2 * clen + 1);
      CHECK(got != NULL, msg);
      if (got) {
        tohex(canon, clen, got);
        CHECK_STREQ(got, strlen(got), o->canon, msg);
        free(got);
      }
    }
    free(canon);
    m.traversal_left = o->trav;
    m.depth_limit = o->nest;
    rc = capnp_message_is_canonical(&m, &yes);
    CHECK_EQ_U32(rc, o->is_rc, msg);
    if (rc == CAPNP_OK)
      CHECK_EQ_U32(yes, o->is_canon, msg);
    {
      capnp_canonical_fault_t f;
      int yes2 = -1;
      CHECK_EQ_U32(capnp_message_is_canonical_ex(&m, &yes2, &f), rc, msg);
      CHECK_EQ_U32(yes2, yes, msg);
      if (rc == CAPNP_OK && yes)
        CHECK_EQ_U64(f.word, m.segs[0].words, msg);
      CHECK(f.traversal_left <= o->trav, msg);
      if (o->is_words >= 0) {
        m.traversal_left = 8388608u;
        CHECK_EQ_U32(capnp_message_is_canonical_ex(&m, &yes2, &f), CAPNP_OK,
                     msg);
        CHECK_EQ_U32(yes2, o->is_big, msg);
        CHECK_EQ_U64(f.traversal_left, 8388608u - (uint64_t)o->is_words, msg);
        CHECK_EQ_U64(m.traversal_left, 8388608u, msg);
      }
    }
    capnp_message_free(&m);
    free(in);
  }
}

/* The word capnp_message_is_canonical_ex stops at, for oracle rows
 * whose layout names it. C++ reports no position, so these words follow
 * from the layouts. */
static void test_is_canonical_stop_word(void) {
  static const struct {
    const char *name;
    const char *in;
    int rc;
    int yes;
    size_t word;
  } rows[] = {
      /* pointer 0 at word 1 targets word 4, read head is at word 3 */
      {"two child structs out of order",
       "000000000500000000000000000002000800000001000000000000000100000005"
       "000000000000000600000000000000",
       CAPNP_OK, 0, 1},
      /* the root's objects end at word 2 of 3 */
      {"word after the message",
       "0000000003000000000000000100000001000000000000000000000000000000",
       CAPNP_OK, 0, 2},
      /* the root struct keeps a zero data word */
      {"trailing zero data word",
       "0000000003000000000000000200000001000000000000000000000000000000",
       CAPNP_OK, 0, 0},
      /* the last pointer, at word 1, is a far pointer to segment 5 */
      {"last pointer far to missing segment",
       "000000000200000000000000000001000200000005000000", CAPNP_ERR_KIND, 0,
       1},
      {"child struct in preorder",
       "0000000003000000000000000000010000000000010000000500000000000000",
       CAPNP_OK, 1, 3},
  };
  size_t r;
  for (r = 0; r < sizeof rows / sizeof rows[0]; r++) {
    size_t n = 0;
    uint8_t *in = unhex(rows[r].in, &n);
    capnp_message_t m = {0};
    capnp_canonical_fault_t f;
    int yes = -1;
    CHECK(in && capnp_message_from_flat(&m, in, n) == CAPNP_OK, rows[r].name);
    CHECK_EQ_U32(capnp_message_is_canonical_ex(&m, &yes, &f), rows[r].rc,
                 rows[r].name);
    CHECK_EQ_U32(yes, rows[r].yes, rows[r].name);
    CHECK_EQ_U64(f.word, rows[r].word, rows[r].name);
    CHECK_EQ_U32(capnp_message_is_canonical_ex(&m, &yes, NULL), rows[r].rc,
                 rows[r].name);
    capnp_message_free(&m);
    free(in);
  }
}

/* The canonical form of any message is canonical. */
static void test_canonical_output_is_canonical(void) {
  size_t r;
  for (r = 0; r < sizeof oracle / sizeof oracle[0]; r++) {
    const struct oracle_row *o = &oracle[r];
    size_t n = 0;
    uint8_t *in;
    capnp_segment_t seg;
    capnp_message_t m = {0};
    int yes = 0;
    if (o->canon_rc != CAPNP_OK)
      continue;
    in = unhex(o->canon, &n);
    seg.data = in;
    seg.words = n / CAPNP_WORD_BYTES;
    CHECK(in && capnp_message_from_segments(&m, &seg, 1) == CAPNP_OK, "load");
    CHECK(capnp_message_is_canonical(&m, &yes) == CAPNP_OK && yes,
          "canonical output is canonical");
    capnp_message_free(&m);
    free(in);
  }
}

/* 20000 structs, each with 1 pointer to the next, then a struct with
 * data word 1. Cap'n Proto 1.6.1 isCanonical gives 1 at nesting limit
 * 20001 and traversal limit 20002, and throws at 20000 and 20001. */
#define DEEP_LINKS 20000u

struct deep_run {
  capnp_message_t *m;
  int rc[4];
  int yes[4];
  capnp_canonical_fault_t fault;
};

static void *deep_check(void *arg) {
  struct deep_run *d = arg;
  static const struct {
    uint64_t trav;
    int nest;
  } lim[4] = {{8388608u, DEEP_LINKS + 1},
              {8388608u, DEEP_LINKS},
              {DEEP_LINKS + 2u, DEEP_LINKS + 2},
              {DEEP_LINKS + 1u, DEEP_LINKS + 2}};
  int i;
  for (i = 0; i < 4; i++) {
    d->m->traversal_left = lim[i].trav;
    d->m->depth_limit = lim[i].nest;
    d->yes[i] = -1;
    d->rc[i] = capnp_message_is_canonical(d->m, &d->yes[i]);
  }
  d->m->traversal_left = 8388608u;
  d->m->depth_limit = DEEP_LINKS + 1;
  capnp_message_is_canonical_ex(d->m, &d->yes[0], &d->fault);
  return NULL;
}

/* The check keeps its nesting off the C stack, so a deep message passes
 * on a 256 KiB thread stack. */
static void test_is_canonical_deep_small_stack(void) {
  size_t nwords = DEEP_LINKS + 2u, i;
  uint8_t *buf = calloc(nwords, CAPNP_WORD_BYTES);
  capnp_segment_t seg;
  capnp_message_t m = {0};
  struct deep_run d;
  pthread_attr_t attr;
  pthread_t th;
  CHECK(buf != NULL, "deep alloc");
  if (!buf)
    return;
  for (i = 0; i < DEEP_LINKS; i++)
    capnp_store_le64(buf + i * CAPNP_WORD_BYTES, 0x0001000000000000ull);
  capnp_store_le64(buf + DEEP_LINKS * CAPNP_WORD_BYTES, 0x0000000100000000ull);
  capnp_store_le64(buf + (DEEP_LINKS + 1u) * CAPNP_WORD_BYTES, 1u);
  seg.data = buf;
  seg.words = nwords;
  CHECK(capnp_message_from_segments(&m, &seg, 1) == CAPNP_OK, "deep load");
  memset(&d, 0, sizeof d);
  d.m = &m;
  CHECK(pthread_attr_init(&attr) == 0, "attr");
  CHECK(pthread_attr_setstacksize(&attr, 256 * 1024) == 0, "stack size");
  CHECK(pthread_create(&th, &attr, deep_check, &d) == 0, "thread");
  pthread_join(th, NULL);
  pthread_attr_destroy(&attr);
  CHECK(d.rc[0] == CAPNP_OK && d.yes[0] == 1, "deep chain canonical");
  CHECK_EQ_U32(d.rc[1], CAPNP_ERR_DEPTH, "deep chain nesting limit");
  CHECK(d.rc[2] == CAPNP_OK && d.yes[2] == 1, "deep chain traversal");
  CHECK_EQ_U32(d.rc[3], CAPNP_ERR_TRAVERSAL, "deep chain traversal limit");
  CHECK_EQ_U64(d.fault.word, DEEP_LINKS + 2u, "deep chain stop word");
  CHECK_EQ_U64(d.fault.traversal_left, 8388608u - (DEEP_LINKS + 2u),
               "deep chain words read");
  capnp_message_free(&m);
  free(buf);
}

int main(void) {
  test_truncate_defaults();
  test_addressbook_canonical_readable();
  test_oracle();
  test_canonical_output_is_canonical();
  test_is_canonical_stop_word();
  test_is_canonical_deep_small_stack();
  return harness_finish();
}
