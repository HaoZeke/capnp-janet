/* SPDX-License-Identifier: MIT */
/*
 * Struct-list views against the per-element calls.
 *
 * Every case prints one line per element read through
 * capnp_list_get_struct and capnp_get_*. Those lines are stdout. Built
 * with -DBASE_ONLY the file needs only the per-element calls, so the same
 * stdout can be taken from a library that has no views and compared.
 * Without BASE_ONLY each line is made a second time through the view and
 * the two must be equal. Stale views and the poisoned message have no
 * per-element equivalent; they are checked here and print nothing.
 */
#define _POSIX_C_SOURCE 200809L
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#ifndef BASE_ONLY
#include <capnp-janet/capnp_view.h>
#include "capnp_internal.h"
#if !defined(_WIN32)
#include <sys/mman.h>
#include <unistd.h>
#endif
#if !defined(_WIN32) && !defined(__APPLE__)
#include <pthread.h>
#endif
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                     \
      fprintf(stderr, __VA_ARGS__);                                            \
      fputc('\n', stderr);                                                     \
      g_fail++;                                                                \
    }                                                                          \
  } while (0)

typedef struct {
  char *p;
  size_t len, cap;
} text_t;

static void put(text_t *t, const char *fmt, ...) {
  va_list ap;
  int n;
  for (;;) {
    va_start(ap, fmt);
    n = vsnprintf(t->p ? t->p + t->len : NULL, t->p ? t->cap - t->len : 0,
                  fmt, ap);
    va_end(ap);
    if (n < 0)
      abort();
    if (t->p && t->len + (size_t)n < t->cap) {
      t->len += (size_t)n;
      return;
    }
    t->cap = (t->cap + (size_t)n + 1) * 2;
    t->p = realloc(t->p, t->cap);
    if (!t->p)
      abort();
    t->p[t->len] = '\0';
  }
}

static const uint32_t k_offsets[] = {0, 1, 2, 4, 6, 7, 8, 12, 15, 16, 17,
                                     23, 24, 100, 0xFFFFFFF0u, 0xFFFFFFFFu};
static const uint32_t k_bits[] = {0, 1, 7, 8, 63, 64, 127, 128, 191, 192,
                                  1000, 0xFFFFFFFFu};
#define NOFF (sizeof(k_offsets) / sizeof(k_offsets[0]))
#define NBITS (sizeof(k_bits) / sizeof(k_bits[0]))

static uint64_t f64_bits(double d) {
  uint64_t u;
  memcpy(&u, &d, sizeof(u));
  return u;
}
static uint32_t f32_bits(float f) {
  uint32_t u;
  memcpy(&u, &f, sizeof(u));
  return u;
}

static void put_elem(text_t *t, const capnp_ptr_t *el) {
  const char *s = NULL;
  size_t n = 0;
  int trc;
  put(t, " el=%u/%zu/%d/%u/%u/%d/%u/%zu/%u/%u/%d", el->seg, el->word,
      el->kind, el->dwords, el->pwords, el->esize, el->count, el->step_words,
      el->body_byte, el->data_bits, el->depth_left);
  if (el->pwords > 0) {
    trc = capnp_get_text(el, 0, &s, &n);
    put(t, " text=%d:%.*s", trc, trc ? 0 : (int)n, trc ? "" : s);
  }
}

/* One element read through capnp_list_get_struct and capnp_get_*. */
static void base_line(text_t *t, const char *name, const capnp_ptr_t *l,
                      uint32_t i) {
  capnp_ptr_t el;
  size_t k;
  int rc;
  memset(&el, 0, sizeof(el));
  rc = capnp_list_get_struct(l, i, &el);
  put(t, "%s i=%u rc=%d", name, i, rc);
  if (rc == CAPNP_OK)
    put_elem(t, &el);
  for (k = 0; k < NOFF; k++) {
    uint32_t o = k_offsets[k];
    int ok = rc == CAPNP_OK;
    put(t, " o%u=%x/%x/%x/%llx/%x/%llx", o,
        ok ? capnp_get_u8(&el, o, 0xA5) : 0xA5,
        ok ? capnp_get_u16(&el, o, 0xA5A5) : 0xA5A5,
        ok ? capnp_get_u32(&el, o, 0xA5A5A5A5u) : 0xA5A5A5A5u,
        (unsigned long long)(ok ? capnp_get_u64(&el, o, 0xA5ull) : 0xA5ull),
        f32_bits(ok ? capnp_get_f32(&el, o, -1.5f) : -1.5f),
        (unsigned long long)f64_bits(ok ? capnp_get_f64(&el, o, -2.5) : -2.5));
  }
  for (k = 0; k < NBITS; k++) {
    uint32_t bt = k_bits[k];
    int ok = rc == CAPNP_OK;
    put(t, " b%u=%d%d", bt, ok ? capnp_get_bool(&el, bt, 0) : 0,
        ok ? capnp_get_bool(&el, bt, 1) : 1);
  }
  put(t, "\n");
}

#ifndef BASE_ONLY
/* The code capnp_list_get_struct returns at index i when the view's
 * open failed with open_rc. */
static int failed_open_rc(int open_rc, const capnp_ptr_t *l, uint32_t i) {
  if (open_rc == CAPNP_ERR_KIND)
    return CAPNP_ERR_KIND;
  return i >= capnp_list_len(l) ? CAPNP_ERR_BOUNDS : open_rc;
}

static void view_line(text_t *t, const char *name, const capnp_ptr_t *l,
                      const capnp_struct_list_view_t *v, int open_rc,
                      uint32_t i) {
  capnp_ptr_t el;
  size_t k;
  int rc;
  memset(&el, 0, sizeof(el));
  rc = open_rc == CAPNP_OK ? capnp_struct_list_view_get(v, i, &el)
                           : failed_open_rc(open_rc, l, i);
  put(t, "%s i=%u rc=%d", name, i, rc);
  if (rc == CAPNP_OK)
    put_elem(t, &el);
  for (k = 0; k < NOFF; k++) {
    uint32_t o = k_offsets[k];
    put(t, " o%u=%x/%x/%x/%llx/%x/%llx", o,
        capnp_struct_list_view_get_u8(v, i, o, 0xA5),
        capnp_struct_list_view_get_u16(v, i, o, 0xA5A5),
        capnp_struct_list_view_get_u32(v, i, o, 0xA5A5A5A5u),
        (unsigned long long)capnp_struct_list_view_get_u64(v, i, o, 0xA5ull),
        f32_bits(capnp_struct_list_view_get_f32(v, i, o, -1.5f)),
        (unsigned long long)f64_bits(
            capnp_struct_list_view_get_f64(v, i, o, -2.5)));
  }
  for (k = 0; k < NBITS; k++) {
    uint32_t bt = k_bits[k];
    put(t, " b%u=%d%d", bt, capnp_struct_list_view_get_bool(v, i, bt, 0),
        capnp_struct_list_view_get_bool(v, i, bt, 1));
  }
  put(t, "\n");
}
#endif

/* Every index up to count + 2, and UINT32_MAX. Returns the view's open
 * code, or -1 under BASE_ONLY. */
static int sweep(const char *name, const capnp_ptr_t *l) {
  text_t base = {0};
  uint32_t n = capnp_list_len(l), i;
  int open_rc = -1;
  for (i = 0; i <= n + 2; i++)
    base_line(&base, name, l, i);
  base_line(&base, name, l, UINT32_MAX);
  fputs(base.p, stdout);
#ifndef BASE_ONLY
  {
    text_t view = {0};
    capnp_struct_list_view_t v;
    open_rc = capnp_struct_list_view_open(l, &v);
    for (i = 0; i <= n + 2; i++)
      view_line(&view, name, l, &v, open_rc, i);
    view_line(&view, name, l, &v, open_rc, UINT32_MAX);
    CHECK(strcmp(base.p, view.p) == 0, "%s: view differs (open %d)\n%s---\n%s",
          name, open_rc, base.p, view.p);
    CHECK(capnp_struct_list_view_len(&v) == (open_rc ? 0 : n),
          "%s: view len", name);
    free(view.p);
  }
#endif
  free(base.p);
  printf("%s done\n", name);
  return open_rc;
}

/* Root: 12 pointers. 0 List(S) of 5, S = 2 data words and 1 Text.
 * 1 to 4 List(UInt8/16/32/64). 5 List(Bool) of 13. 6 List(Void) of 4.
 * 7 List(Text) of 3. 8 null. 9 struct of 1 data word. 10 List(S) of 0.
 * 11 List(S) of 3 with 0 data words and 1 pointer. */
static void build_shapes(capnp_builder_t *b) {
  capnp_bptr_t root, body, first, e, child;
  uint8_t u8s[11];
  uint16_t u16s[5];
  uint32_t u32s[5];
  uint64_t u64s[5];
  uint8_t bools[13];
  const char *texts[3] = {"alpha", "", "gamma"};
  char tbuf[8];
  uint32_t i;
  if (capnp_builder_root(b, &root) || capnp_builder_struct(&root, 0, 12, &body))
    abort();
  if (capnp_builder_set_list_struct(&body, 0, 0, 5, 2, 1, &first))
    abort();
  for (i = 0; i < 5; i++) {
    e = capnp_bptr_add(first, (size_t)i * 3u);
    capnp_builder_set_u64(&e, 0, 0x0102030405060708ull * (i + 1u));
    capnp_builder_set_f64(&e, 8, 1.25 * i);
    snprintf(tbuf, sizeof tbuf, "t%u", i);
    capnp_builder_set_text(&e, 2, 0, tbuf, strlen(tbuf));
  }
  for (i = 0; i < 11; i++)
    u8s[i] = (uint8_t)(0x90u + i);
  for (i = 0; i < 5; i++) {
    u16s[i] = (uint16_t)(0xB000u + i);
    u32s[i] = 0xC0000000u + i;
    u64s[i] = 0xD000000000000000ull + i;
  }
  for (i = 0; i < 13; i++)
    bools[i] = (uint8_t)(i % 3 == 0);
  if (capnp_builder_set_list_u8(&body, 0, 1, u8s, 11) ||
      capnp_builder_set_list_u16(&body, 0, 2, u16s, 5) ||
      capnp_builder_set_list_u32(&body, 0, 3, u32s, 5) ||
      capnp_builder_set_list_u64(&body, 0, 4, u64s, 5) ||
      capnp_builder_set_list_bool(&body, 0, 5, bools, 13) ||
      capnp_builder_set_list_void(&body, 0, 6, 4) ||
      capnp_builder_set_list_text(&body, 0, 7, texts, 3))
    abort();
  if (capnp_builder_slot(&body, 0, 9, &child) ||
      capnp_builder_struct(&child, 1, 0, &e))
    abort();
  capnp_builder_set_u64(&e, 0, 77);
  if (capnp_builder_set_list_struct(&body, 0, 10, 0, 2, 1, &first) ||
      capnp_builder_set_list_struct(&body, 0, 11, 3, 0, 1, &first))
    abort();
  for (i = 0; i < 3; i++) {
    e = capnp_bptr_add(first, i);
    snprintf(tbuf, sizeof tbuf, "p%u", i);
    capnp_builder_set_text(&e, 0, 0, tbuf, strlen(tbuf));
  }
}

static void shapes_bytes(size_t first_words, uint8_t **out, size_t *len) {
  capnp_builder_t b;
  capnp_builder_init_sized(&b, first_words);
  build_shapes(&b);
  if (capnp_builder_serialize(&b, out, len))
    abort();
  capnp_builder_free(&b);
}

static const char *const k_names[12] = {
    "composite", "u8", "u16", "u32", "u64", "bit", "void",
    "ptr", "null", "struct", "empty", "ptronly"};

static void read_shapes(const char *tag, size_t first_words) {
  uint8_t *bytes;
  size_t len;
  capnp_message_t m;
  capnp_ptr_t root, l;
  char name[64];
  int p;
  shapes_bytes(first_words, &bytes, &len);
  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, bytes, len) || capnp_root(&m, &root))
    abort();
  printf("%s nsegs=%u\n", tag, m.nsegs);
  for (p = 0; p < 12; p++) {
    int rc = capnp_getp(&root, (uint16_t)p, &l);
    snprintf(name, sizeof name, "%s.%s", tag, k_names[p]);
    printf("%s getp=%d kind=%d seg=%u\n", name, rc, l.kind, l.seg);
    sweep(name, &l);
  }
  /* The root struct itself is not a list. */
  snprintf(name, sizeof name, "%s.root", tag);
  sweep(name, &root);

  /* A composite list whose element count runs past the segment. Its
   * span record is cleared, as for a handle not made by readListPointer. */
  if (capnp_getp(&root, 0, &l) == CAPNP_OK) {
    capnp_ptr_t big = l;
    big.count = l.count + 4096u;
    big.body_byte = 0;
    snprintf(name, sizeof name, "%s.overrun", tag);
    {
      capnp_ptr_t el;
      int last = capnp_list_get_struct(&big, big.count - 1u, &el);
      printf("%s last_rc=%d\n", name, last);
#ifndef BASE_ONLY
      {
        capnp_struct_list_view_t v;
        int orc = capnp_struct_list_view_open(&big, &v);
        CHECK(orc == CAPNP_ERR_BOUNDS, "%s open %d", name, orc);
        CHECK(last == CAPNP_ERR_BOUNDS, "%s last %d", name, last);
        CHECK(capnp_struct_list_view_get_u64(&v, 0, 0, 9) == 9, "%s get", name);
      }
#endif
    }
  }
  capnp_message_free(&m);

  /* depth_limit 2: the root has 1 level, so each list has 0. */
  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, bytes, len))
    abort();
  m.depth_limit = 2;
  if (capnp_root(&m, &root))
    abort();
  for (p = 0; p < 12; p++) {
    if (capnp_getp(&root, (uint16_t)p, &l) != CAPNP_OK)
      continue;
    snprintf(name, sizeof name, "%s.depth0.%s", tag, k_names[p]);
    printf("%s depth_left=%d\n", name, l.depth_left);
    {
      int orc = sweep(name, &l);
      (void)orc;
#ifndef BASE_ONLY
      if (l.kind == CAPNP_PK_LIST && l.count > 0)
        CHECK(orc == CAPNP_ERR_DEPTH, "%s open %d", name, orc);
#endif
    }
  }
  capnp_message_free(&m);
  free(bytes);
}

#ifndef BASE_ONLY
/* ---- stale reader views --------------------------------------------- */

static void stale_reads(void) {
  uint8_t *bytes, *copy2, *other;
  size_t len, olen;
  capnp_message_t m;
  capnp_ptr_t root, l, el;
  capnp_struct_list_view_t v;
  uint64_t want;

  shapes_bytes(1024, &bytes, &len);
  shapes_bytes(4, &other, &olen);

  /* Freed: from_flat owns a copy, which capnp_message_free releases. */
  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, bytes, len) || capnp_root(&m, &root) ||
      capnp_getp(&root, 0, &l) || capnp_struct_list_view_open(&l, &v))
    abort();
  want = capnp_struct_list_view_get_u64(&v, 1, 0, 0);
  CHECK(want == 0x0102030405060708ull * 2u, "live read %llx",
        (unsigned long long)want);
  CHECK(capnp_struct_list_view_live(&v) == 1, "live");
  capnp_message_free(&m);
  CHECK(capnp_struct_list_view_live(&v) == 0, "freed live");
  CHECK(capnp_struct_list_view_get_u64(&v, 1, 0, 7) == 7, "freed u64");
  CHECK(capnp_struct_list_view_get_bool(&v, 1, 0, 1) == 1, "freed bool");
  CHECK(capnp_struct_list_view_get(&v, 1, &el) == CAPNP_ERR_ARG, "freed get");

  /* Re-parsed with from_flat of the same size: the owned copy may land
   * at the same address, and ready still changes. */
  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, bytes, len) || capnp_root(&m, &root) ||
      capnp_getp(&root, 0, &l) || capnp_struct_list_view_open(&l, &v))
    abort();
  copy2 = malloc(len);
  memcpy(copy2, bytes, len);
  copy2[len - 1] ^= 0x55;
  if (capnp_message_from_flat(&m, copy2, len))
    abort();
  CHECK(capnp_struct_list_view_live(&v) == 0, "reparsed live");
  CHECK(capnp_struct_list_view_get_u64(&v, 1, 0, 7) == 7, "reparsed u64");
  CHECK(capnp_struct_list_view_get_f64(&v, 1, 8, 3.0) == 3.0, "reparsed f64");
  free(copy2);

  /* Re-parsed with view_flat of a different buffer, the first freed. */
  {
    uint8_t *buf = malloc(len);
    memcpy(buf, bytes, len);
    if (capnp_message_view_flat(&m, buf, len) || capnp_root(&m, &root) ||
        capnp_getp(&root, 0, &l) || capnp_struct_list_view_open(&l, &v))
      abort();
    CHECK(capnp_struct_list_view_live(&v) == 1, "view live");
    if (capnp_message_view_flat(&m, other, olen))
      abort();
    free(buf);
    CHECK(capnp_struct_list_view_live(&v) == 0, "view reparsed live");
    CHECK(capnp_struct_list_view_get_u64(&v, 0, 0, 7) == 7, "view reparsed");
    CHECK(capnp_struct_list_view_get(&v, 0, &el) == CAPNP_ERR_ARG,
          "view reparsed get");
  }

  /* The same bytes parsed again: a new ready value, so still stale. */
  if (capnp_root(&m, &root) || capnp_getp(&root, 0, &l) ||
      capnp_struct_list_view_open(&l, &v))
    abort();
  if (capnp_message_view_flat(&m, other, olen))
    abort();
  CHECK(capnp_struct_list_view_live(&v) == 0, "same bytes reparsed");
  capnp_message_free(&m);

  /* A struct copy whose ready is 0: the segment check alone. */
  {
    capnp_message_t src, cp;
    capnp_message_init(&src);
    if (capnp_message_from_flat(&src, bytes, len))
      abort();
    cp = src;
    cp.ready = 0;
    if (capnp_root(&cp, &root) || capnp_getp(&root, 0, &l) ||
        capnp_struct_list_view_open(&l, &v))
      abort();
    CHECK(capnp_struct_list_view_live(&v) == 1, "copy live");
    cp.nsegs = 0;
    CHECK(capnp_struct_list_view_get_u64(&v, 0, 0, 7) == 7, "copy emptied");
    capnp_message_free(&src);
  }
  free(bytes);
  free(other);
}

#if !defined(_WIN32) && !defined(__APPLE__)
typedef struct {
  pthread_barrier_t *bar;
  const capnp_ptr_t *list;
  capnp_struct_list_view_t *view;
} opener_t;

static void *open_after_barrier(void *arg) {
  opener_t *o = arg;
  pthread_barrier_wait(o->bar);
  if (capnp_struct_list_view_open(o->list, o->view) == CAPNP_OK)
    (void)capnp_struct_list_view_get_u64(o->view, 0, 0, 0);
  return NULL;
}

/* 2 threads open views on one newly parsed message. Both views must be
 * live with no data race. */
static void concurrent_open(void) {
  uint8_t *bytes;
  size_t len;
  capnp_message_t m;
  capnp_ptr_t root, l;
  capnp_struct_list_view_t v[2];
  int iter, stale = 0;

  shapes_bytes(4, &bytes, &len);
  capnp_message_init(&m);
  for (iter = 0; iter < 2000; iter++) {
    pthread_barrier_t bar;
    pthread_t t[2];
    opener_t o[2];
    int i;
    if (capnp_message_from_flat(&m, bytes, len) || capnp_root(&m, &root) ||
        capnp_getp(&root, 0, &l))
      abort();
    pthread_barrier_init(&bar, NULL, 2);
    for (i = 0; i < 2; i++) {
      o[i].bar = &bar;
      o[i].list = &l;
      o[i].view = &v[i];
      if (pthread_create(&t[i], NULL, open_after_barrier, &o[i]))
        abort();
    }
    for (i = 0; i < 2; i++)
      pthread_join(t[i], NULL);
    pthread_barrier_destroy(&bar);
    if (!capnp_struct_list_view_live(&v[0]) ||
        !capnp_struct_list_view_live(&v[1]))
      stale++;
  }
  CHECK(stale == 0, "%d of 2000 concurrent opens gave a stale view", stale);
  capnp_message_free(&m);
  free(bytes);
}
#endif

#if !defined(_WIN32)
/* Opening and reading a view only reads the capnp_message_t, so a message
 * in read-only memory works, as capnp_list_get_struct does. */
static void read_only_message(void) {
  uint8_t *bytes;
  size_t len, page;
  capnp_message_t m, *ro;
  capnp_ptr_t root, l, el;
  capnp_struct_list_view_t v;
  void *mem;

  shapes_bytes(4, &bytes, &len);
  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, bytes, len) || capnp_root(&m, &root) ||
      capnp_getp(&root, 0, &l))
    abort();
  page = (size_t)sysconf(_SC_PAGESIZE);
  if (page < sizeof(*ro) || posix_memalign(&mem, page, page))
    abort();
  ro = (capnp_message_t *)mem;
  *ro = m;
  if (mprotect(mem, page, PROT_READ))
    abort();
  l.msg = ro;
  CHECK(capnp_struct_list_view_open(&l, &v) == CAPNP_OK, "read-only open");
  CHECK(capnp_struct_list_view_live(&v) == 1, "read-only live");
  CHECK(capnp_list_get_struct(&l, 0, &el) == CAPNP_OK &&
            capnp_struct_list_view_get_u64(&v, 0, 0, 7) ==
                capnp_get_u64(&el, 0, 7),
        "read-only read");
  if (mprotect(mem, page, PROT_READ | PROT_WRITE))
    abort();
  free(mem);
  capnp_message_free(&m);
  free(bytes);
}
#endif

static void poisoned(void) {
  capnp_ptr_t p;
  capnp_struct_list_view_t v;
  capnp_ptr_t el;
  memset(&p, 0, sizeof(p));
  p.msg = &capnp_poison_msg;
  p.kind = CAPNP_PK_NULL;
  capnp_poison_read = 0;
  CHECK(capnp_list_get_struct(&p, 0, &el) == CAPNP_ERR_KIND, "poison base");
  capnp_poison_read = 0;
  CHECK(capnp_struct_list_view_open(&p, &v) == CAPNP_ERR_KIND, "poison open");
  CHECK(capnp_poison_read == 1, "poison flag");
  CHECK(capnp_struct_list_view_get_u64(&v, 0, 0, 3) == 3, "poison read");
  capnp_poison_read = 0;
}
#endif

int main(void) {
  read_shapes("one", 1024);
  read_shapes("multi", 4);
#ifndef BASE_ONLY
  stale_reads();
#if !defined(_WIN32) && !defined(__APPLE__)
  concurrent_open();
#endif
#if !defined(_WIN32)
  read_only_message();
#endif
  poisoned();
#endif
  if (g_fail) {
    fprintf(stderr, "%d failure(s)\n", g_fail);
    return 1;
  }
  return 0;
}
