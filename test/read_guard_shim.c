/* LD_PRELOAD shim for test_read_guard.sh. Standard input never ends, and
 * realloc grants any size above FAKE_LIMIT without memory behind it, so a
 * stdin reader grows its buffer until its size arithmetic runs out. A read
 * or free that leaves the granted block prints "read_guard:" and exits 99.
 * The bytes of the large block past FAKE_LIMIT are never stored, so the
 * shim only suits a reader that gives up before it uses the buffer. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FAKE_LIMIT ((size_t)1 << 20)

extern void *__libc_realloc(void *p, size_t n);
extern void __libc_free(void *p);

static _Alignas(16) unsigned char fake_base[FAKE_LIMIT];
static int fake_live;
static size_t fake_size;

static void fail(const char *what) {
  static const char pre[] = "read_guard: ";
  if (write(2, pre, sizeof(pre) - 1) < 0 || write(2, what, strlen(what)) < 0 ||
      write(2, "\n", 1) < 0)
    _exit(98);
  _exit(99);
}

void *realloc(void *p, size_t n) {
  if (p == (void *)fake_base) {
    if (!fake_live)
      fail("realloc after free");
    if (n == 0) {
      fake_live = 0;
      return NULL;
    }
    fake_size = n;
    return fake_base;
  }
  if (n > FAKE_LIMIT && !fake_live) {
    if (p) {
      size_t old = malloc_usable_size(p);
      memcpy(fake_base, p, old < FAKE_LIMIT ? old : FAKE_LIMIT);
      __libc_free(p);
    }
    fake_live = 1;
    fake_size = n;
    return fake_base;
  }
  return __libc_realloc(p, n);
}

void free(void *p) {
  if (p == (void *)fake_base) {
    if (!fake_live)
      fail("double free");
    fake_live = 0;
    return;
  }
  __libc_free(p);
}

static size_t fake_read(void *ptr, size_t size, size_t count) {
  size_t bytes;
  if (size && count > SIZE_MAX / size)
    fail("fread size overflow");
  bytes = size * count;
  if (fake_live) {
    size_t off = (size_t)((uintptr_t)ptr - (uintptr_t)fake_base);
    if (off > fake_size || bytes > fake_size - off)
      fail("fread past the end of the buffer");
    if (off < FAKE_LIMIT)
      memset(ptr, 0, bytes < FAKE_LIMIT - off ? bytes : FAKE_LIMIT - off);
  } else {
    memset(ptr, 0, bytes);
  }
  return count;
}

typedef size_t (*fread_fn)(void *, size_t, size_t, FILE *);

size_t fread(void *ptr, size_t size, size_t count, FILE *f) {
  static fread_fn real;
  if (f == stdin)
    return fake_read(ptr, size, count);
  if (!real)
    real = (fread_fn)dlsym(RTLD_NEXT, "fread");
  return real(ptr, size, count, f);
}

size_t __fread_chk(void *ptr, size_t ptrlen, size_t size, size_t count,
                   FILE *f) {
  (void)ptrlen;
  return fread(ptr, size, count, f);
}
