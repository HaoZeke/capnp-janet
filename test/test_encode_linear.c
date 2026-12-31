/* The text and JSON encoders copy each output byte a bounded number of
 * times, however deep the message nests. A chain of 100000 structs,
 * linked through a struct field and through a 1-element struct list,
 * must encode with at most 2 bytes appended or moved per output byte.
 *
 * Usage: test_encode_linear <CodeGeneratorRequest for deep.capnp>
 */
#include <capnp-janet/capnp_dyn.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>

#include "capnp_internal.h"

#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t sp(int64_t off, uint64_t dw, uint64_t pw) {
  return (((uint64_t)off & 0x3fffffffu) << 2) | (dw << 32) | (pw << 48);
}

/* The framed message of n levels of N (deep.capnp), as eval_depth.py
 * builds it. */
static uint8_t *chain(uint32_t n, int via_list, size_t *len) {
  size_t cap = 2 + (size_t)n * 4, w = 0, i;
  uint64_t *words = (uint64_t *)calloc(cap, sizeof(uint64_t));
  uint8_t *out;
  if (!words)
    return NULL;
  words[w++] = sp(0, 1, 2);
  for (i = 0; i < n; i++) {
    int last = i == (size_t)n - 1;
    words[w++] = i & 0xff;
    if (!via_list) {
      words[w++] = last ? 0 : sp(1, 1, 2);
      words[w++] = 0;
    } else if (last) {
      words[w++] = 0;
      words[w++] = 0;
    } else {
      words[w++] = 0;
      words[w++] = 1 | ((uint64_t)7 << 32) | ((uint64_t)3 << 35);
      words[w++] = sp(1, 1, 2);
    }
  }
  *len = 8 + w * 8;
  out = (uint8_t *)malloc(*len);
  if (!out) {
    free(words);
    return NULL;
  }
  memset(out, 0, 8);
  out[4] = (uint8_t)w;
  out[5] = (uint8_t)(w >> 8);
  out[6] = (uint8_t)(w >> 16);
  out[7] = (uint8_t)(w >> 24);
  for (i = 0; i < w; i++) {
    int k;
    for (k = 0; k < 8; k++)
      out[8 + i * 8 + (size_t)k] = (uint8_t)(words[i] >> (8 * k));
  }
  free(words);
  return out;
}

typedef struct {
  capnp_dyn_t *d;
  int fails;
} job_t;

static void check(job_t *j, uint32_t n, int via_list, int pretty,
                  int json) {
  size_t mlen = 0, olen = 0;
  uint8_t *msg = chain(n, via_list, &mlen);
  capnp_message_t m = {0};
  capnp_ptr_t root;
  char *out = NULL;
  uint64_t before;
  int rc;
  if (!msg || capnp_message_from_flat(&m, msg, mlen) != CAPNP_OK) {
    printf("FAIL n=%u list=%d: message\n", n, via_list);
    j->fails++;
    free(msg);
    return;
  }
  m.traversal_left = UINT64_MAX;
  m.depth_limit = INT_MAX;
  before = capnp_dyn_encode_bytes_copied();
  rc = capnp_root(&m, &root);
  if (rc == CAPNP_OK)
    rc = json ? (pretty ? capnp_dyn_encode_json(j->d, "N", &root, &out, &olen)
                        : capnp_dyn_encode_json_short(j->d, "N", &root, &out,
                                                      &olen))
         : pretty ? capnp_dyn_encode_text(j->d, "N", &root, &out, &olen)
                  : capnp_dyn_encode_text_short(j->d, "N", &root, &out, &olen);
  if (rc != CAPNP_OK) {
    printf("FAIL n=%u list=%d pretty=%d json=%d: rc %d\n", n, via_list,
           pretty, json, rc);
    j->fails++;
  } else {
    uint64_t copied = capnp_dyn_encode_bytes_copied() - before;
    int ok = copied <= 2 * (uint64_t)olen;
    printf("%s n=%u list=%d pretty=%d json=%d: %zu bytes out, %llu copied\n",
           ok ? "ok  " : "FAIL", n, via_list, pretty, json, olen,
           (unsigned long long)copied);
    if (!ok)
      j->fails++;
  }
  free(out);
  capnp_message_free(&m);
  free(msg);
}

static void *run(void *arg) {
  job_t *j = (job_t *)arg;
  int json;
  for (json = 0; json <= 1; json++) {
    check(j, 100000, 0, 0, json);
    check(j, 100000, 1, 0, json);
    check(j, 2000, 0, 1, json);
    check(j, 2000, 1, 1, json);
  }
  return NULL;
}

int main(int argc, char **argv) {
  FILE *f;
  uint8_t *req;
  long n;
  job_t j;
  pthread_attr_t attr;
  pthread_t th;
  size_t stack;
  int started = 0;
  if (argc != 2)
    return 2;
  f = fopen(argv[1], "rb");
  if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0 ||
      fseek(f, 0, SEEK_SET))
    return 2;
  req = (uint8_t *)malloc((size_t)n);
  if (!req || fread(req, 1, (size_t)n, f) != (size_t)n)
    return 2;
  fclose(f);
  memset(&j, 0, sizeof(j));
  if (capnp_dyn_init(&j.d, req, (size_t)n) != CAPNP_OK)
    return 2;
  free(req);
  capnp_dyn_set_max_depth(INT_MAX);
  /* 32 KiB per level covers sanitizer builds; the pages are committed
   * only as deep as the encoder goes. */
  for (stack = (size_t)1 << (sizeof(size_t) < 8 ? 30 : 33);
       !started && stack >= ((size_t)1 << 26); stack /= 2) {
    if (pthread_attr_init(&attr) != 0)
      break;
    if (pthread_attr_setstacksize(&attr, stack) == 0 &&
        pthread_create(&th, &attr, run, &j) == 0)
      started = 1;
    pthread_attr_destroy(&attr);
  }
  if (!started) {
    printf("SKIP: no thread stack large enough\n");
    capnp_dyn_free(j.d);
    return 77;
  }
  pthread_join(th, NULL);
  capnp_dyn_free(j.d);
  return j.fails ? 1 : 0;
}
