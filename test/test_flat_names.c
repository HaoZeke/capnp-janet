/* Decode 1 JSON value from a CodeGeneratorRequest.
 * argv[2] is the type name. argv[3] is the JSON text.
 * argv[4] receives the decoded bytes, or an empty file on error.
 * argv[5] short writes the short JSON text instead.
 * argv[5] deep does the same, and reads the decoded message with no
 * nesting limit first.
 * stdout is "rc N" and "err ...".
 * For alloc, argv[5] is how many malloc and calloc calls succeed.
 * realloc uses that same count.
 * The next call fails, and every later call fails.
 * The count covers capnp_dyn_init and capnp_dyn_decode_json.
 * capnp_dyn_free stays in that count.
 * stdout for alloc is "rc N" and "live N". */
#define _GNU_SOURCE
#if defined(__SANITIZE_ADDRESS__)
#define CAPNP_ASAN 1
#endif
#ifdef __has_feature
#if __has_feature(address_sanitizer)
#define CAPNP_ASAN 1
#endif
#endif
#include <capnp-janet/capnp_dyn.h>

/* Loads each node as its own SchemaLoader::load call would, so every
 * node's check can be read. capnp_dyn_init fails on the first. */
int capnp_dyn_init_copy(capnp_dyn_t **out, const uint8_t *request, size_t len,
                        int copy_on);

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef CAPNP_ASAN
#include <dlfcn.h>

/* The enum queue failure is 1 allocation past the field brand.
 * 1 counter covers malloc and calloc while armed.
 * realloc uses that same counter. */
static void *(*real_malloc)(size_t);
static void *(*real_calloc)(size_t, size_t);
static void *(*real_realloc)(void *, size_t);
static void (*real_free)(void *);
static char boot[8192];
static size_t boot_used;
static volatile int alloc_arm;
static unsigned long nalloc;
static unsigned long fail_at;
static int fail_on;
static int track_fail;
static void **livep;
static size_t nlive, clive;

static int in_boot(const void *p) {
  return p >= (const void *)boot && p < (const void *)(boot + sizeof(boot));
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

static int ensure_alloc(void) {
  static int busy;
  if (real_malloc && real_calloc && real_realloc && real_free)
    return 1;
  if (busy)
    return 0;
  busy = 1;
  if (!real_malloc)
    real_malloc = (void *(*)(size_t))dlsym(RTLD_NEXT, "malloc");
  if (!real_calloc)
    real_calloc = (void *(*)(size_t, size_t))dlsym(RTLD_NEXT, "calloc");
  if (!real_realloc)
    real_realloc = (void *(*)(void *, size_t))dlsym(RTLD_NEXT, "realloc");
  if (!real_free)
    real_free = (void (*)(void *))dlsym(RTLD_NEXT, "free");
  busy = 0;
  return real_malloc && real_calloc && real_realloc && real_free;
}

static int push_live(void *p) {
  if (nlive == clive) {
    size_t nc = clive ? clive * 2u : 32u;
    void **ni = (void **)real_realloc(livep, nc * sizeof(void *));
    if (!ni) {
      track_fail = 1;
      return -1;
    }
    livep = ni;
    clive = nc;
  }
  livep[nlive++] = p;
  return 0;
}

static int take_live(void *p) {
  size_t i;
  for (i = 0; i < nlive; i++) {
    if (livep[i] == p) {
      livep[i] = livep[--nlive];
      return 1;
    }
  }
  return 0;
}

static int budget_fail(void) {
  if (!alloc_arm || !fail_on)
    return 0;
  if (nalloc >= fail_at)
    return 1;
  nalloc++;
  return 0;
}

void *malloc(size_t n) {
  void *p;
  if (!ensure_alloc())
    return boot_alloc(n ? n : 1u);
  if (budget_fail())
    return NULL;
  p = real_malloc(n);
  if (alloc_arm && p)
    push_live(p);
  return p;
}

void *calloc(size_t a, size_t b) {
  void *p;
  if (!ensure_alloc())
    return boot_alloc((a && b) ? a * b : 1u);
  if (budget_fail())
    return NULL;
  p = real_calloc(a, b);
  if (alloc_arm && p)
    push_live(p);
  return p;
}

void *realloc(void *p, size_t n) {
  void *q;
  int was;
  if (!p)
    return malloc(n);
  if (in_boot(p))
    return malloc(n);
  if (!ensure_alloc())
    return NULL;
  if (budget_fail())
    return NULL;
  was = alloc_arm && take_live(p);
  q = real_realloc(p, n);
  if (!q) {
    if (was)
      push_live(p);
    return NULL;
  }
  if (alloc_arm)
    push_live(q);
  return q;
}

void free(void *p) {
  if (!p || in_boot(p))
    return;
  if (!ensure_alloc())
    return;
  if (alloc_arm)
    take_live(p);
  real_free(p);
}

static void alloc_reset(unsigned long at) {
  nlive = 0;
  nalloc = 0;
  track_fail = 0;
  fail_at = at;
  fail_on = 1;
}
#endif

static int read_file(const char *path, uint8_t **out, size_t *n) {
  FILE *fp = fopen(path, "rb");
  long sz;
  if (!fp)
    return -1;
  if (fseek(fp, 0, SEEK_END) != 0) {
    fclose(fp);
    return -1;
  }
  sz = ftell(fp);
  if (sz < 0) {
    fclose(fp);
    return -1;
  }
  rewind(fp);
  *out = (uint8_t *)malloc((size_t)sz ? (size_t)sz : 1u);
  if (!*out || (sz && fread(*out, 1, (size_t)sz, fp) != (size_t)sz)) {
    fclose(fp);
    return -1;
  }
  fclose(fp);
  *n = (size_t)sz;
  return 0;
}

/* The failing allocation is the enum queue.
 * 0 live blocks remain after the dyn object is freed. */
static int cmd_alloc(const char *req_path, const char *type, const char *json,
                     const char *at_text) {
#ifdef CAPNP_ASAN
  (void)req_path;
  (void)type;
  (void)json;
  (void)at_text;
  return 77;
#else
  uint8_t *req = NULL, *msg = NULL;
  size_t rn = 0, mn = 0;
  capnp_dyn_t *d = NULL;
  char *end = NULL;
  unsigned long at;
  int rc;
  if (!at_text || !at_text[0])
    return 2;
  at = strtoul(at_text, &end, 10);
  if (!end || *end)
    return 2;
  if (read_file(req_path, &req, &rn))
    return 1;
  alloc_reset(at);
  alloc_arm = 1;
  rc = capnp_dyn_init_copy(&d, req, rn, 1);
  free(req);
  if (rc == CAPNP_OK)
    rc = capnp_dyn_decode_json(d, type, json, strlen(json), &msg, &mn);
  free(msg);
  capnp_dyn_free(d);
  alloc_arm = 0;
  printf("rc %d\nlive %zu\n", rc, nlive);
  return track_fail ? 1 : 0;
#endif
}

int main(int argc, char **argv) {
  uint8_t *req = NULL, *msg = NULL;
  size_t rn = 0, mn = 0;
  capnp_dyn_t *d = NULL;
  FILE *out;
  int rc;
  if (argc == 6 && strcmp(argv[1], "alloc") == 0)
    return cmd_alloc(argv[2], argv[3], argv[4], argv[5]);
  if (argc == 5 && strcmp(argv[1], "evaljson") == 0) {
    char *json = NULL;
    size_t jn = 0;
    if (read_file(argv[2], &req, &rn) || capnp_dyn_init_copy(&d, req, rn, 1) != CAPNP_OK) {
      fprintf(stderr, "flat-names init\n");
      free(req);
      capnp_dyn_free(d);
      return 1;
    }
    free(req);
    rc = capnp_dyn_eval_ex(d, argv[3], 1, 1, &json, &jn);
    printf("rc %d\nerr %s\n", rc, capnp_dyn_error(d) ? capnp_dyn_error(d) : "");
    out = fopen(argv[4], "wb");
    if (!out || (jn && fwrite(json, 1, jn, out) != jn)) {
      fprintf(stderr, "flat-names write\n");
      if (out)
        fclose(out);
      free(json);
      capnp_dyn_free(d);
      return 1;
    }
    fclose(out);
    free(json);
    capnp_dyn_free(d);
    return 0;
  }
  if (argc == 5 && strcmp(argv[1], "evalkeep") == 0) {
    char *json = NULL;
    size_t jn = 0;
    uint8_t *bin = NULL;
    size_t bn = 0;
    const char *err;
    if (read_file(argv[2], &req, &rn) || capnp_dyn_init_copy(&d, req, rn, 1) != CAPNP_OK) {
      fprintf(stderr, "flat-names init\n");
      free(req);
      capnp_dyn_free(d);
      return 1;
    }
    free(req);
    rc = capnp_dyn_eval_ex(d, argv[3], 1, 1, &json, &jn);
    err = capnp_dyn_error(d);
    printf("rc %d\nerr %s\n", rc, err ? err : "");
    free(json);
    bin = NULL;
    bn = 0;
    rc = capnp_dyn_eval_struct(d, argv[3], &bin, &bn);
    err = capnp_dyn_error(d);
    printf("struct_rc %d\nstruct_err %s\n", rc, err ? err : "");
    out = fopen(argv[4], "wb");
    if (!out || (bn && fwrite(bin, 1, bn, out) != bn)) {
      fprintf(stderr, "flat-names write\n");
      if (out)
        fclose(out);
      free(bin);
      capnp_dyn_free(d);
      return 1;
    }
    fclose(out);
    free(bin);
    bin = NULL;
    bn = 0;
    rc = capnp_dyn_eval_struct(d, "missing", &bin, &bn);
    err = capnp_dyn_error(d);
    printf("miss_rc %d\nmiss_err %s\n", rc, err ? err : "");
    free(bin);
    capnp_dyn_free(d);
    return 0;
  }
  if (argc != 5 && argc != 6)
    return 2;
  if (read_file(argv[1], &req, &rn) || capnp_dyn_init_copy(&d, req, rn, 1) != CAPNP_OK) {
    fprintf(stderr, "flat-names init\n");
    free(req);
    capnp_dyn_free(d);
    return 1;
  }
  free(req);
  rc = capnp_dyn_decode_json(d, argv[2], argv[3], strlen(argv[3]), &msg, &mn);
  printf("rc %d\nerr %s\n", rc, capnp_dyn_error(d) ? capnp_dyn_error(d) : "");
  if (argc == 6 && (strcmp(argv[5], "short") == 0 || strcmp(argv[5], "deep") == 0)) {
    capnp_message_t m;
    capnp_ptr_t root;
    char *json = NULL;
    size_t jn = 0;
    int erc = -1;
    memset(&m, 0, sizeof(m));
    if (rc == CAPNP_OK && msg && capnp_message_from_flat(&m, msg, mn) == CAPNP_OK &&
        (strcmp(argv[5], "deep") != 0 || (m.depth_limit = INT_MAX, 1)) &&
        capnp_root(&m, &root) == CAPNP_OK)
      erc = capnp_dyn_encode_json_short(d, argv[2], &root, &json, &jn);
    out = fopen(argv[4], "wb");
    if (!out || (erc == CAPNP_OK && jn && fwrite(json, 1, jn, out) != jn)) {
      fprintf(stderr, "flat-names short\n");
      if (out)
        fclose(out);
      free(json);
      capnp_message_free(&m);
      free(msg);
      capnp_dyn_free(d);
      return 1;
    }
    fclose(out);
    free(json);
    capnp_message_free(&m);
    free(msg);
    capnp_dyn_free(d);
    return 0;
  }
  out = fopen(argv[4], "wb");
  if (!out || (mn && fwrite(msg, 1, mn, out) != mn)) {
    fprintf(stderr, "flat-names write\n");
    if (out)
      fclose(out);
    free(msg);
    capnp_dyn_free(d);
    return 1;
  }
  fclose(out);
  free(msg);
  capnp_dyn_free(d);
  return 0;
}
