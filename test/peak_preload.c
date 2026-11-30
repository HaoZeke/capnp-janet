/* Counts power-of-two allocations while a caller asks. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

extern size_t malloc_usable_size(void *);

static void *(*real_malloc)(size_t);
static void *(*real_calloc)(size_t, size_t);
static void *(*real_realloc)(void *, size_t);
static void (*real_free)(void *);
static size_t pow2_n;

static void remember(void *p) {
  size_t n, p2;
  if (!p)
    return;
  n = malloc_usable_size(p);
  /* A per-node open-addressed table grows by doubling 16-byte slots.
   * glibc's usable size sits a few bytes above the request. */
  for (p2 = 256; p2 <= 8192; p2 *= 2) {
    if (n >= p2 && n <= p2 + 64) {
      pow2_n++;
      break;
    }
  }
}

static char boot[8192];
static size_t boot_used;

static int in_boot(void *p) {
  return p >= (void *)boot && p < (void *)(boot + sizeof(boot));
}

static void *boot_alloc(size_t n) {
  size_t align = (n + 15u) & ~(size_t)15u;
  void *p;
  if (boot_used + align > sizeof(boot))
    return NULL;
  p = boot + boot_used;
  boot_used += align;
  return p;
}

void *malloc(size_t n) {
  void *p;
  if (!real_malloc)
    real_malloc = (void *(*)(size_t))dlsym(RTLD_NEXT, "malloc");
  p = real_malloc(n);
  remember(p);
  return p;
}

void *calloc(size_t a, size_t b) {
  void *p;
  size_t n = a * b;
  if (!real_calloc) {
    static int busy;
    if (busy)
      return boot_alloc(n);
    busy = 1;
    real_calloc = (void *(*)(size_t, size_t))dlsym(RTLD_NEXT, "calloc");
    busy = 0;
    if (!real_calloc)
      return boot_alloc(n);
  }
  p = real_calloc(a, b);
  remember(p);
  return p;
}

void *realloc(void *p, size_t n) {
  void *q;
  if (!real_realloc)
    real_realloc = (void *(*)(void *, size_t))dlsym(RTLD_NEXT, "realloc");
  q = real_realloc(p, n);
  remember(q);
  return q;
}

void free(void *p) {
  if (!p || in_boot(p))
    return;
  if (!real_free)
    real_free = (void (*)(void *))dlsym(RTLD_NEXT, "free");
  real_free(p);
}

void peak_reset(void) { pow2_n = 0; }

size_t peak_pow2(void) { return pow2_n; }
