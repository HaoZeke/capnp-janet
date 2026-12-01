/* SchemaLoader reads a request through capnp_message_from_flat. The
 * segment table is one malloc, as in Cap'n Proto 1.4.0. Nine segments
 * make that malloc 144 bytes, a 160-byte chunk. uordblks+hblkhd then
 * peaks at 7104. A second allocation of the table peaks at 7264. */
#define _GNU_SOURCE

#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>

#include <dlfcn.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__SANITIZE_ADDRESS__)
#define CAPNP_ASAN 1
#endif
#ifdef __has_feature
#if __has_feature(address_sanitizer)
#define CAPNP_ASAN 1
#endif
#endif
#ifdef CAPNP_ASAN
/* AddressSanitizer owns malloc. */
int main(void) {
  fprintf(stderr, "SKIP: segment table malloc hook\n");
  return 77;
}
#else

#include "harness.h"

static void *(*real_malloc)(size_t);
static void (*real_free)(void *);
static int booting;
static int noting;
static int track;
static char boot[65536];
static size_t boot_used;
static size_t hw;
static size_t n_alloc;
static size_t n_bytes;

static int in_boot(void *p) {
  return (char *)p >= boot && (char *)p < boot + sizeof boot;
}

static void *boot_alloc(size_t n) {
  size_t a;
  void *p;
  if (!n)
    n = 1;
  a = (n + 15u) & ~(size_t)15u;
  if (boot_used + a > sizeof boot)
    return NULL;
  p = boot + boot_used;
  boot_used += a;
  memset(p, 0, a);
  return p;
}

static void note(void) {
#if defined(CAPNP_HAS_MALLINFO2)
  struct mallinfo2 info;
  size_t sum;
  if (!track || noting)
    return;
  noting = 1;
  info = mallinfo2();
  sum = (size_t)info.uordblks + (size_t)info.hblkhd;
  if (sum > hw)
    hw = sum;
  noting = 0;
#else
  (void)track;
  (void)noting;
#endif
}

void *malloc(size_t n) {
  void *p;
  if (!real_malloc) {
    if (booting)
      return boot_alloc(n);
    booting = 1;
    real_malloc = (void *(*)(size_t))dlsym(RTLD_NEXT, "malloc");
    booting = 0;
  }
  p = real_malloc ? real_malloc(n) : boot_alloc(n);
  if (track) {
    n_alloc++;
    n_bytes += n;
  }
  note();
  return p;
}

void free(void *p) {
  if (!p || in_boot(p))
    return;
  if (!real_free) {
    if (booting)
      return;
    booting = 1;
    real_free = (void (*)(void *))dlsym(RTLD_NEXT, "free");
    booting = 0;
  }
  if (real_free)
    real_free(p);
  note();
}

/* 40-byte table, then 773 words: segment 0 holds 765, the other eight
 * hold one each. 6224 bytes on the wire. */
enum { MSG_BYTES = 6224, NSEGS = 9, SEG0_WORDS = 765 };

static uint8_t msg[MSG_BYTES];

static void fill_msg(void) {
  uint32_t i;
  memset(msg, 0, sizeof msg);
  capnp_store_le32(msg, NSEGS - 1);
  capnp_store_le32(msg + 4, SEG0_WORDS);
  for (i = 1; i < NSEGS; i++)
    capnp_store_le32(msg + 4 + 4 * i, 1);
}

static void test_segment_table(void) {
  capnp_message_t m;
  size_t base = 0;
  int rc;
  fill_msg();
  memset(&m, 0, sizeof m);
#if defined(CAPNP_HAS_MALLINFO2)
  {
    struct mallinfo2 before = mallinfo2();
    base = (size_t)before.uordblks + (size_t)before.hblkhd;
  }
#endif
  hw = base;
  n_alloc = 0;
  n_bytes = 0;
  track = 1;
  rc = capnp_message_from_flat(&m, msg, sizeof msg);
  track = 0;
  printf("high water %zu\n", hw);
  printf("allocations %zu\n", (size_t)n_alloc);
  printf("requested %zu\n", n_bytes);
  CHECK(rc == CAPNP_OK, "read");
  CHECK(m.nsegs == NSEGS, "nine segments");
  CHECK(m.segs && m.segs[0].words == SEG0_WORDS, "first segment");
  CHECK(m.segs[NSEGS - 1].words == 1, "last segment");
  /* Word-count array, owned body, and one segment table. */
  CHECK(n_alloc == 3, "one segment table allocation");
  CHECK(n_bytes == (size_t)NSEGS * sizeof(uint32_t) + sizeof msg +
                      (size_t)NSEGS * sizeof(capnp_segment_t),
        "requested bytes");
#if defined(CAPNP_HAS_MALLINFO2)
  CHECK(base == 0, "heap before read");
  CHECK(hw == 7104, "segment table high water");
#endif
  capnp_message_free(&m);
}

int main(void) {
  test_segment_table();
  return harness_finish();
}
#endif
