#define _GNU_SOURCE
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_dyn.h>
#include "capnp_internal.h"
#include <dlfcn.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
/* Wires are the Cap'n Proto 1.4.0 TextCodec / JsonCodec bytes, including
 * the zero words an orphan leaves behind. */
static int g_fail;
#if defined(__SANITIZE_ADDRESS__)
size_t __sanitizer_get_current_allocated_bytes(void);
#endif
static size_t heap_bytes(void) {
#if defined(__SANITIZE_ADDRESS__)
  return (size_t)__sanitizer_get_current_allocated_bytes();
#elif defined(CAPNP_HAS_MALLINFO2)
  return (size_t)mallinfo2().uordblks;
#elif defined(CAPNP_HAS_MALLINFO)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  return (size_t)mallinfo().uordblks;
#pragma GCC diagnostic pop
#else
  return (size_t)-1;
#endif
}
static void fail(const char *name, const char *why) {
  fprintf(stderr, "%s FAIL %s\n", name, why);
  g_fail = 1;
}
static int read_file(const char *path, uint8_t **out, size_t *n) {
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *buf;
  if (!f)
    return -1;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  rewind(f);
  buf = (uint8_t *)malloc((size_t)sz + 1);
  if (!buf) {
    fclose(f);
    return -1;
  }
  if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  *out = buf;
  *n = (size_t)sz;
  return 0;
}
static void join_path(char *dst, size_t n, const char *dir, const char *name) {
  snprintf(dst, n, "%s/%s", dir, name);
}
static void dump_hex(const char *name, const uint8_t *p, size_t n) {
  size_t i;
  fprintf(stderr, "%s %zu", name, n);
  for (i = 0; i < n && i < 160; i++)
    fprintf(stderr, " %02x", p[i]);
  fprintf(stderr, "\n");
}
static void expect_err(const char *name, int rc, const char *err,
                       const char *want) {
  if (rc == 0 || !err || strcmp(err, want) != 0)
    fail(name, err && err[0] ? err : "missing error");
}
static void expect_wire(const char *name, int rc, const char *err,
                        const uint8_t *got, size_t n, const uint8_t *exp,
                        size_t en) {
  char why[96];
  if (rc != 0) {
    fail(name, err && err[0] ? err : "decode failed");
    return;
  }
  if (!got || n != en || memcmp(got, exp, en) != 0) {
    dump_hex(name, got, n);
    snprintf(why, sizeof(why), "wire %zu bytes, want %zu", n, en);
    fail(name, why);
  }
}
static const uint8_t k_row_text[] = {
    0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_row_json[] = {
    0x00, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
static const uint8_t k_flat_text[] = {
    0x00, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x27, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_flat_json[] = {
    0x00, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x27, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
static const uint8_t k_boxok[] = {
    0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x05, 0x00, 0x00, 0x00, 0x52, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x22, 0x00, 0x00, 0x00, 0x4e, 0x45, 0x49, 0x47, 0x48, 0x42, 0x4f, 0x52, 0x21, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x50, 0x57, 0x4e, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_boxok_json[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x05, 0x00, 0x00, 0x00, 0x52, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00, 0x22, 0x00, 0x00, 0x00, 0x4e, 0x45, 0x49, 0x47, 0x48, 0x42, 0x4f, 0x52, 0x21, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x57, 0x4e, 0x00, 0x00, 0x00, 0x00, 0x00};
/* C++ text is these 32 bytes. The last word is the list pointer setBlob
 * wrote over itself; the reader reports g2 empty. */
static const uint8_t k_og1[] = {
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0xff, 0xff, 0xff, 0x1a, 0x00, 0x00, 0x00};
static const char *k_unknown = "Unknown pointer type.";
static const char *k_seg =
    "invalid segment id; id.value = 1380926024";
static const char *k_cap =
    "expected index < capTable.size() [0 < 0]; "
    "Invalid capability descriptor in message.";
static const char *k_list =
    "expected ref->kind() == WirePointer::LIST [0 == 1]; "
    "Schema mismatch: Called getData{Field,Element}() but existing pointer "
    "is not a list.";
static const char *k_nox =
    "6-7: Struct has no field named 'x'.";
/* C++ 1.4.0 text and JSON for the data pad, 32 bytes. */
static const uint8_t k_pad[] = {
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_wide_text[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_wide_both[] = {
    0x00, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
static const uint8_t k_wide_x[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
static const uint8_t k_og1_json[] = {
    0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_empty_json[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t k_gap_json[] = {
    0x00, 0x00, 0x00, 0x00, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
/* Flat message: one full 1024-word segment and a second segment of
 * `extra` words. Word 0 is the 1023-data struct pointer. `tail` is the
 * second segment. */
static uint8_t *full_wire(const uint8_t *tail, size_t extra, size_t *n) {
  size_t total = 16u + 1024u * 8u + extra * 8u;
  uint8_t *p = (uint8_t *)calloc(1, total);
  if (!p)
    return NULL;
  p[0] = 1;
  p[4] = 0x00;
  p[5] = 0x04;
  p[8] = (uint8_t)extra;
  p[16] = 0x00;
  p[17] = 0x00;
  p[18] = 0x00;
  p[19] = 0x00;
  p[20] = 0xff;
  p[21] = 0x03;
  memcpy(p + 16 + 1024u * 8u, tail, extra * 8u);
  *n = total;
  return p;
}
static int load_dyn(const char *path, capnp_dyn_t **out) {
  uint8_t *buf = NULL;
  size_t n = 0;
  int rc;
  *out = NULL;
  if (read_file(path, &buf, &n))
    return -1;
  rc = capnp_dyn_init(out, buf, n);
  free(buf);
  return rc;
}
static void run_one(capnp_dyn_t *d, const char *name, int json, const char *in,
                    const char *want_err, const uint8_t *want, size_t wn);
static int parse_hex(const char *hex, uint8_t *out, size_t cap, size_t *n) {
  size_t i = 0;
  if (!hex)
    return -1;
  while (*hex) {
    unsigned v = 0;
    if (hex[0] == ' ') {
      hex++;
      continue;
    }
    if (!hex[1] || sscanf(hex, "%2x", &v) != 1 || i >= cap)
      return -1;
    out[i++] = (uint8_t)v;
    hex += 2;
  }
  *n = i;
  return 0;
}
static void run_hex(capnp_dyn_t *d, const char *name, int json, const char *in,
                    const char *want_err, const char *hex) {
  uint8_t buf[256];
  size_t n = 0;
  if (!want_err && parse_hex(hex, buf, sizeof(buf), &n)) {
    fail(name, "hex");
    return;
  }
  run_one(d, name, json, in, want_err, want_err ? NULL : buf, n);
}
static void expect_round(capnp_dyn_t *d, const char *name, const char *in,
                         const char *want_t, const char *want_j) {
  uint8_t *msg = NULL;
  size_t mn = 0;
  capnp_message_t m;
  memset(&m, 0, sizeof(m));
  capnp_ptr_t root;
  char *s = NULL;
  size_t sl = 0;
  int er;
  if (capnp_dyn_decode_text(d, name, in, strlen(in), &msg, &mn) || !msg) {
    fail(name, capnp_dyn_error(d));
    free(msg);
    return;
  }
  if (capnp_message_from_flat(&m, msg, mn) || capnp_root(&m, &root)) {
    fail(name, "flat");
    free(msg);
    return;
  }
  er = capnp_dyn_encode_text_short(d, name, &root, &s, &sl);
  if (er || !s || strcmp(s, want_t) != 0)
    fail(name, s && s[0] ? s : "text encode");
  free(s);
  s = NULL;
  er = capnp_dyn_encode_json_short(d, name, &root, &s, &sl);
  if (er || !s || strcmp(s, want_j) != 0)
    fail(name, s && s[0] ? s : "json encode");
  free(s);
  capnp_message_free(&m);
  free(msg);
}
static void run_one(capnp_dyn_t *d, const char *name, int json, const char *in,
                    const char *want_err, const uint8_t *want, size_t wn) {
  uint8_t *msg = NULL;
  size_t mn = 0;
  int rc;
  const char *err;
  char label[80];
  snprintf(label, sizeof(label), "%s%s", name, json ? "/json" : "/text");
  if (json)
    rc = capnp_dyn_decode_json(d, name, in, strlen(in), &msg, &mn);
  else
    rc = capnp_dyn_decode_text(d, name, in, strlen(in), &msg, &mn);
  err = capnp_dyn_error(d);
  if (!err)
    err = "";
  if (want_err)
    expect_err(label, rc, err, want_err);
  else
    expect_wire(label, rc, err, msg, mn, want, wn);
  free(msg);
}
/* Malloc mode adopt then clear. Landing pad words in the shared block
 * are zeroed. The block is released with the builder. */
static void malloc_pad_clear(void) {
  int s;
  for (s = 0; s < 2; s++) {
    capnp_builder_t b;
    capnp_bptr_t root, body, slot, start;
    capnp_orphan_t byte_o, ptr_o, st_o, comp_o, near_o;
    capnp_builder_init_malloc(&b, 8, s);
    if (capnp_builder_root(&b, &root) ||
        capnp_builder_struct(&root, 0, 1, &body) ||
        capnp_builder_slot(&body, 0, 0, &slot) ||
        capnp_builder_new_orphan_list(&b, CAPNP_SZ_BYTE, 20000, &byte_o,
                                      &start) ||
        capnp_builder_adopt(&slot, &byte_o) ||
        capnp_builder_clear_ptr(&body, 0, 0) ||
        capnp_builder_new_orphan_list(&b, CAPNP_SZ_BYTE, 56, &byte_o, &start) ||
        capnp_builder_adopt(&slot, &byte_o) ||
        capnp_builder_clear_ptr(&body, 0, 0) ||
        capnp_builder_new_orphan_list(&b, CAPNP_SZ_PTR, 7, &ptr_o, &start) ||
        capnp_builder_adopt(&slot, &ptr_o) ||
        capnp_builder_clear_ptr(&body, 0, 0) ||
        capnp_builder_new_orphan_list(&b, CAPNP_SZ_BYTE, 8, &near_o, &start) ||
        capnp_builder_adopt(&slot, &near_o) ||
        capnp_builder_clear_ptr(&body, 0, 0) ||
        capnp_builder_new_orphan_struct(&b, 7, 0, &st_o, &start) ||
        capnp_builder_adopt(&slot, &st_o) ||
        capnp_builder_clear_ptr(&body, 0, 0) ||
        capnp_builder_new_orphan_struct(&b, 2000, 1, &st_o, &start) ||
        capnp_builder_adopt(&slot, &st_o) ||
        capnp_builder_clear_ptr(&body, 0, 0) ||
        capnp_builder_new_orphan_struct_list(&b, 3, 2, 1, &comp_o, &start) ||
        capnp_builder_adopt(&slot, &comp_o) ||
        capnp_builder_clear_ptr(&body, 0, 0))
      fail("pad", "clear");
    capnp_builder_free(&b);
  }
}
/* The serialized frame is its own allocation of the frame size. */
static void check_frame_alloc(capnp_dyn_t *d, const char *text) {
  uint8_t *msg = NULL;
  size_t n = 0;
  void *probe;
  size_t allow, got;
  if (capnp_dyn_decode_text(d, "Hold", text, strlen(text), &msg, &n) || !msg) {
    fail("frame", capnp_dyn_error(d));
    free(msg);
    return;
  }
  probe = malloc(n);
  if (!probe) {
    fail("frame", "malloc");
    free(msg);
    return;
  }
  allow = malloc_usable_size(probe);
  got = malloc_usable_size(msg);
  free(probe);
  free(msg);
  if (got > allow)
    fail("frame", "usable");
}
static void cmp_encode(const char *dir) {
  static const struct { const char *req, *type, *in, *file; } c[] = {
    {"encode-conform.req", "Conform", "(flag = false, tiny = 3, wide = 99, ratio = 2.5, title = \"hi\", blob = \"abc\", inner = (n = 8, label = \"in\"), buckets = [(name = \"a\", scores = [1, 2]), (name = \"b\", scores = [3])], matrix = [[\"x\", \"yy\"], [\"z\"]], note = \"hey\", meta = (rev = 9, comment = \"c\"))", "encode-conform.bin"},
    {"group-write-kinds.bin", "Hold", "(items = [(mid = (inner = (child = (x = 2)))), ()])", "encode-kinds-x2.bin"},
    {"group-write-kinds.bin", "Hold", "(items = [(mid = (inner = (child = ()))), ()])", "encode-kinds-child.bin"},
    {"schema-loader-probe.bin", "WideParent", "(g = (x = 7))", "encode-wide.bin"},
    {"schema-loader-probe.bin", "NestOuter", "(mid = (inner = (x = 7)))", "encode-nest.bin"},
  };
  size_t i;
  for (i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
    char rp[512], fp[512]; capnp_dyn_t *d = NULL; uint8_t *want = NULL, *got = NULL; size_t wn = 0, gn = 0; int rc;
    join_path(rp, sizeof(rp), dir, c[i].req); join_path(fp, sizeof(fp), dir, c[i].file);
    if (load_dyn(rp, &d) || read_file(fp, &want, &wn)) fail(c[i].type, "fixture");
    else { rc = capnp_dyn_decode_text(d, c[i].type, c[i].in, strlen(c[i].in), &got, &gn); expect_wire(c[i].type, rc, rc ? capnp_dyn_error(d) : "", got, gn, want, wn); }
    free(want); free(got); capnp_dyn_free(d);
  }
}
/* 8200 a's in a group text field. JsonCodec::decode leaves three
 * segments: 3 words, 1026 words, and a 2 word pad. */
static void check_long_group_json(const char *dir) {
  char path[512];
  char *json;
  const char *prefix = "{\"g\":{\"t\":\"";
  const char *suffix = "\"}}";
  size_t plen = strlen(prefix);
  size_t slen = strlen(suffix);
  size_t n = 8200;
  capnp_dyn_t *d = NULL;
  uint8_t *want = NULL;
  size_t wn = 0;
  join_path(path, sizeof(path), dir, "group-write-long.req");
  if (load_dyn(path, &d) != 0) {
    fail("long", "init");
    return;
  }
  json = (char *)malloc(plen + n + slen + 1u);
  if (!json) {
    fail("long", "alloc");
    capnp_dyn_free(d);
    return;
  }
  memcpy(json, prefix, plen);
  memset(json + plen, 'a', n);
  memcpy(json + plen + n, suffix, slen + 1u);
  join_path(path, sizeof(path), dir, "group-write-long.wire");
  if (read_file(path, &want, &wn))
    fail("long", "wire");
  else
    run_one(d, "Grouped", 1, json, NULL, want, wn);
  free(want);
  free(json);
  capnp_dyn_free(d);
}

static uint32_t oracle_u32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

/* setRoot copy of a JsonCodec message. capnp convert json:binary writes
 * this shape for a single segment. */
static void oracle_setroot(const char *name, const uint8_t *msg, size_t mn,
                           const uint8_t *want, size_t wn) {
  capnp_message_t m;
  uint8_t *flat = NULL;
  size_t fn = 0;
  memset(&m, 0, sizeof(m));
  if (!msg || capnp_message_from_flat(&m, msg, mn) ||
      capnp_message_set_root_flat(&m, &flat, &fn))
    fail(name, "setRoot");
  else
    expect_wire(name, 0, "", flat, fn, want, wn);
  free(flat);
  capnp_message_free(&m);
}

/* Pointer index 0..17 at first segment sizes 5, 8 and 64, Hold JSON y
 * from 0 to 16 as JsonCodec::decode and as setRoot, WideParent group
 * JSON the same way, and Keep where both copies match. Bytes are
 * group-byte-oracle.bin, written by scripts/gen-group-byte-oracle.sh
 * from Cap'n Proto 1.4.0. A sized row with no bytes has no 1.4.0
 * message: the pointer slot is outside the first segment. */
static void check_byte_oracle(const char *dir) {
  char path[512];
  char label[64];
  uint8_t *buf = NULL;
  size_t n = 0, off;
  uint32_t magic, count, i;
  capnp_dyn_t *hold = NULL, *probe = NULL;
  join_path(path, sizeof(path), dir, "group-byte-oracle.bin");
  if (read_file(path, &buf, &n) || n < 8) {
    fail("oracle", "fixture");
    free(buf);
    return;
  }
  magic = oracle_u32(buf);
  count = oracle_u32(buf + 4);
  if (magic != 0x34475043u || count == 0) {
    fail("oracle", "header");
    free(buf);
    return;
  }
  join_path(path, sizeof(path), dir, "group-write-y.bin");
  if (load_dyn(path, &hold)) {
    fail("oracle", "y schema");
    free(buf);
    return;
  }
  join_path(path, sizeof(path), dir, "schema-loader-probe.bin");
  if (load_dyn(path, &probe)) {
    fail("oracle", "probe schema");
    free(buf);
    capnp_dyn_free(hold);
    return;
  }
  off = 8;
  for (i = 0; i < count; i++) {
    uint32_t kind, a, b, nb;
    const uint8_t *bytes;
    if (off + 16 > n) {
      fail("oracle", "short");
      break;
    }
    kind = oracle_u32(buf + off);
    a = oracle_u32(buf + off + 4);
    b = oracle_u32(buf + off + 8);
    nb = oracle_u32(buf + off + 12);
    off += 16;
    if (off + nb > n) {
      fail("oracle", "short body");
      break;
    }
    bytes = buf + off;
    off += nb;
    if (kind == 1) {
      capnp_builder_t bld;
      capnp_bptr_t root, body;
      uint8_t *got = NULL;
      size_t gn = 0;
      int rc;
      snprintf(label, sizeof(label), "sized %u %u", a, b);
      capnp_builder_init_sized(&bld, a);
      if (capnp_builder_root(&bld, &root) ||
          capnp_builder_struct(&root, 3, 0, &body))
        fail(label, "struct");
      else {
        rc = capnp_builder_set_text(&body, 3, (uint16_t)b, "hi", 2);
        if (rc != CAPNP_OK)
          fail(label, "set_text");
        else if (nb != 0) {
          if (capnp_builder_serialize(&bld, &got, &gn))
            fail(label, "serialize");
          else
            expect_wire(label, 0, "", got, gn, bytes, nb);
        }
      }
      free(got);
      capnp_builder_free(&bld);
    } else if (kind == 2 || kind == 3) {
      char js[80];
      uint8_t *got = NULL;
      size_t gn = 0;
      int rc;
      snprintf(js, sizeof(js),
               "{\"items\":[{\"mid\":{\"inner\":{\"y\":%u}}},{}]}", a);
      if (kind == 2)
        snprintf(label, sizeof(label), "y codec %u", a);
      else
        snprintf(label, sizeof(label), "y setRoot %u", a);
      rc = capnp_dyn_decode_json(hold, "Hold", js, strlen(js), &got, &gn);
      if (rc)
        fail(label, capnp_dyn_error(hold));
      else if (kind == 2)
        expect_wire(label, 0, "", got, gn, bytes, nb);
      else
        oracle_setroot(label, got, gn, bytes, nb);
      free(got);
    } else if (kind == 4 || kind == 5) {
      const char *js = "{\"g\":{\"x\":7}}";
      uint8_t *got = NULL;
      size_t gn = 0;
      int rc;
      if (kind == 4)
        snprintf(label, sizeof(label), "wide codec");
      else
        snprintf(label, sizeof(label), "wide convert");
      rc = capnp_dyn_decode_json(probe, "WideParent", js, strlen(js), &got,
                                 &gn);
      if (rc)
        fail(label, capnp_dyn_error(probe));
      else if (kind == 4)
        expect_wire(label, 0, "", got, gn, bytes, nb);
      else
        oracle_setroot(label, got, gn, bytes, nb);
      free(got);
    } else if (kind == 6) {
      const char *js = "{\"x\":1}";
      uint8_t *got = NULL;
      size_t gn = 0;
      int rc;
      rc = capnp_dyn_decode_json(probe, "Keep", js, strlen(js), &got, &gn);
      if (rc)
        fail("keep codec", capnp_dyn_error(probe));
      else {
        expect_wire("keep codec", 0, "", got, gn, bytes, nb);
        oracle_setroot("keep convert", got, gn, bytes, nb);
      }
      free(got);
    } else {
      fail("oracle", "kind");
    }
  }
  free(buf);
  capnp_dyn_free(hold);
  capnp_dyn_free(probe);
}

/* Group schemas as a codec root, and the Wrap text whose child word
 * overlaps that child's pointer. Bytes and errors are Cap'n Proto 1.4.0. */
static void check_root_table(const char *dir) {
  static const char *k_group =
      "expected !schema.getProto().getStruct().getIsGroup(); "
      "Cannot form pointer to group type.";
  static const struct {
    const char *file;
    const char *name;
  } rows[] = {
      {"schema-loader-probe.bin", "WideParent.g"},
      {"schema-loader-probe.bin", "PtrParent.g"},
      {"schema-loader-probe.bin", "NestOuter.mid.inner"},
      {"schema-loader-probe.bin", "DataPtr.g"},
      {"group-write-late.bin", "Holder.g"},
  };
  static const char *k_wrap =
      "0000000004000000000000000000010000000000000001000000000000000000"
      "fcffffff01000000";
  char path[512];
  capnp_dyn_t *d = NULL;
  const char *loaded = NULL;
  size_t i;
  for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    int json, enc;
    if (!loaded || strcmp(loaded, rows[i].file) != 0) {
      capnp_dyn_free(d);
      d = NULL;
      join_path(path, sizeof(path), dir, rows[i].file);
      if (load_dyn(path, &d) != 0) {
        fail(rows[i].name, "init");
        continue;
      }
      loaded = rows[i].file;
    }
    for (json = 0; json < 2; json++) {
      for (enc = 0; enc < 2; enc++) {
        char label[96];
        snprintf(label, sizeof(label), "%s/%s/%s", rows[i].name,
                 json ? "json" : "text", enc ? "encode" : "decode");
        if (enc) {
          capnp_ptr_t root;
          char *s = NULL;
          size_t n = 0;
          int rc;
          memset(&root, 0, sizeof(root));
          rc = json ? capnp_dyn_encode_json(d, rows[i].name, &root, &s, &n)
                    : capnp_dyn_encode_text(d, rows[i].name, &root, &s, &n);
          if (rc == 0 || s || n || !capnp_dyn_error(d) ||
              strcmp(capnp_dyn_error(d), k_group) != 0)
            fail(label, capnp_dyn_error(d) ? capnp_dyn_error(d) : "root");
          free(s);
        } else {
          uint8_t *msg = NULL;
          size_t n = 0;
          int rc;
          const char *in = json ? "{}" : "()";
          rc = json ? capnp_dyn_decode_json(d, rows[i].name, in, strlen(in),
                                           &msg, &n)
                    : capnp_dyn_decode_text(d, rows[i].name, in, strlen(in),
                                           &msg, &n);
          if (rc == 0 || msg || n || !capnp_dyn_error(d) ||
              strcmp(capnp_dyn_error(d), k_group) != 0)
            fail(label, capnp_dyn_error(d) ? capnp_dyn_error(d) : "root");
          free(msg);
        }
      }
    }
  }
  capnp_dyn_free(d);
  d = NULL;
  join_path(path, sizeof(path), dir, "group-write-kinds.bin");
  if (load_dyn(path, &d) != 0) {
    fail("Wrap", "init");
    return;
  }
  run_hex(d, "Wrap", 0, "(e = (mid = (inner = (child = (x = 10)))))", NULL,
          k_wrap);
  run_hex(d, "Wrap", 0, "(e = (mid = (inner = (child = (x = 14)))))", NULL,
          k_wrap);
  expect_round(d, "Wrap", "(e = (mid = (inner = (child = (x = 10)))))",
               "(e = (mid = (inner = ())))",
               "{\"e\":{\"mid\":{\"inner\":{}}}}");
  capnp_dyn_free(d);
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "test/fixtures/schema-parity";
  const char *peak_so = getenv("CAPNP_PEAK_SO");
  if (peak_so && !getenv("CAPNP_PEAK_ON")) {
    setenv("LD_PRELOAD", peak_so, 1);
    setenv("CAPNP_PEAK_ON", "1", 1);
    execv("/proc/self/exe", argv);
    perror("exec");
    return 1;
  }
  malloc_pad_clear();
  char path[512];
  capnp_dyn_t *d = NULL;
  const char *row_t = "(items = [(mid = (inner = (x = 99))), ()])";
  const char *row_j = "{\"items\":[{\"mid\":{\"inner\":{\"x\":99}}},{}]}";
  const char *row_js = "{\"items\":[{\"mid\":{\"inner\":{\"x\":\"99\"}}},{}]}";
  const char *box_t = "(pad = \"NEIGHBOR!\", mid = (inner = (t = \"PWN\")))";
  const char *box_j = "{\"pad\":\"NEIGHBOR!\",\"mid\":{\"inner\":{\"t\":\"PWN\"}}}";
  const char *flat_t = "(items = [(g = (x = 99)), ()])";
  const char *flat_j = "{\"items\":[{\"g\":{\"x\":99}},{}]}";
  const char *ok_t = "(pad = \"NEIGHBOR!\", g = (t = \"PWN\"))";
  const char *ok_j = "{\"pad\":\"NEIGHBOR!\",\"g\":{\"t\":\"PWN\"}}";
  const char *out_t = "(mid = (g1 = (x = 7), g2 = (t = \"hi\")))";
  const char *out_j = "{\"mid\":{\"g1\":{\"x\":7},\"g2\":{\"t\":\"hi\"}}}";
  const char *out_js = "{\"mid\":{\"g1\":{\"x\":\"7\"},\"g2\":{\"t\":\"hi\"}}}";
  const char *deep_t = "(mid = (inner = (x = 7, t = \"hi\")))";
  const char *deep_j = "{\"mid\":{\"inner\":{\"x\":7,\"t\":\"hi\"}}}";
  const char *deep_js = "{\"mid\":{\"inner\":{\"x\":\"7\",\"t\":\"hi\"}}}";
  join_path(path, sizeof(path), dir, "group-write-row.bin");
  if (load_dyn(path, &d) != 0) {
    fail("row", "init");
  } else {
    run_one(d, "Hold", 0, row_t, NULL, k_row_text, sizeof(k_row_text));
    run_one(d, "Hold", 1, row_j, NULL, k_row_json, sizeof(k_row_json));
    run_one(d, "Hold", 1, row_js, NULL, k_row_json, sizeof(k_row_json));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-box.bin");
  if (load_dyn(path, &d) != 0) {
    fail("box", "init");
  } else {
    run_one(d, "Box", 0, box_t, k_seg, NULL, 0);
    run_one(d, "Box", 1, box_j, k_seg, NULL, 0);
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-flat.bin");
  if (load_dyn(path, &d) != 0) {
    fail("flat", "init");
  } else {
    run_one(d, "HoldFlat", 0, flat_t, NULL, k_flat_text, sizeof(k_flat_text));
    run_one(d, "HoldFlat", 1, flat_j, NULL, k_flat_json, sizeof(k_flat_json));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-boxok.bin");
  if (load_dyn(path, &d) != 0) {
    fail("boxok", "init");
  } else {
    run_one(d, "BoxOk", 0, ok_t, NULL, k_boxok, sizeof(k_boxok));
    run_one(d, "BoxOk", 1, ok_j, NULL, k_boxok_json, sizeof(k_boxok_json));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-outer-mid.bin");
  if (load_dyn(path, &d) != 0) {
    fail("outer-mid", "init");
  } else {
    run_one(d, "Outer", 0, out_t, k_unknown, NULL, 0);
    run_one(d, "Outer", 1, out_j, k_unknown, NULL, 0);
    run_one(d, "Outer", 1, out_js, k_unknown, NULL, 0);
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-outer-g2.bin");
  if (load_dyn(path, &d) != 0) {
    fail("outer-g2", "init");
  } else {
    run_one(d, "Outer", 0, out_t, k_unknown, NULL, 0);
    run_one(d, "Outer", 1, out_j, k_unknown, NULL, 0);
    run_one(d, "Outer", 1, out_js, k_unknown, NULL, 0);
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-outer-g1.bin");
  if (load_dyn(path, &d) != 0) {
    fail("outer-g1", "init");
  } else {
    run_one(d, "Outer", 0, out_t, NULL, k_og1, sizeof(k_og1));
    run_one(d, "Outer", 1, out_j, k_unknown, NULL, 0);
    run_one(d, "Outer", 1, out_js, k_unknown, NULL, 0);
    run_one(d, "Outer", 1, "{\"mid\":{\"g1\":{\"x\":4},\"g2\":{\"t\":\"hi\"}}}",
            NULL, k_og1_json, sizeof(k_og1_json));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-deep.bin");
  if (load_dyn(path, &d) != 0) {
    fail("deep", "init");
  } else {
    run_one(d, "Deep", 0, deep_t, k_unknown, NULL, 0);
    run_one(d, "Deep", 1, deep_j, k_unknown, NULL, 0);
    run_one(d, "Deep", 1, deep_js, k_unknown, NULL, 0);
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-pad.bin");
  if (load_dyn(path, &d) != 0) {
    fail("pad", "init");
  } else {
    const char *alone_t = "(pad = 0x\"0300000000000000\")";
    const char *alone_j = "{\"pad\":[3,0,0,0,0,0,0,0]}";
    const char *both_t =
        "(pad = 0x\"0300000000000000\", mid = (inner = (t = \"PWN\")))";
    const char *both_j =
        "{\"pad\":[3,0,0,0,0,0,0,0],\"mid\":{\"inner\":{\"t\":\"PWN\"}}}";
    run_one(d, "Box", 0, alone_t, NULL, k_pad, sizeof(k_pad));
    run_one(d, "Box", 1, alone_j, NULL, k_pad, sizeof(k_pad));
    run_one(d, "Box", 0, both_t, k_cap, NULL, 0);
    run_one(d, "Box", 1, both_j, k_cap, NULL, 0);
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-wide.bin");
  if (load_dyn(path, &d) != 0) {
    fail("wide", "init");
  } else {
    const char *both_t = "(mid = (g1 = (x = 7), g2 = (y = 8)))";
    const char *only_t = "(mid = (g1 = (x = 7)))";
    const char *both_j = "{\"mid\":{\"g1\":{\"x\":7},\"g2\":{\"y\":8}}}";
    const char *only_j = "{\"mid\":{\"g1\":{\"x\":7}}}";
    run_one(d, "Outer", 0, both_t, NULL, k_wide_text, sizeof(k_wide_text));
    run_one(d, "Outer", 0, only_t, NULL, k_wide_text, sizeof(k_wide_text));
    run_one(d, "Outer", 1, both_j, NULL, k_wide_both, sizeof(k_wide_both));
    run_one(d, "Outer", 1, only_j, NULL, k_wide_x, sizeof(k_wide_x));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-full.bin");
  if (load_dyn(path, &d) != 0) {
    fail("full", "init");
  } else {
    static const uint8_t text_tail[] = {
    0x68, 0x69, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf9, 0xff, 0xff, 0xff, 0x1a, 0x00, 0x00, 0x00};
    static const uint8_t json_tail[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf5, 0xff, 0xff, 0xff, 0x1a, 0x00, 0x00, 0x00};
    uint8_t *want;
    size_t wn = 0;
    want = full_wire(text_tail, 2, &wn);
    run_one(d, "Full", 0, "(mid = (inner = (t = \"hi\")))", NULL, want, wn);
    free(want);
    want = full_wire(json_tail, 5, &wn);
    run_one(d, "Full", 1, "{\"mid\":{\"inner\":{\"t\":\"hi\"}}}", NULL, want, wn);
    free(want);
    capnp_dyn_free(d);
  }
  {
    capnp_builder_t b;
    capnp_bptr_t root, body;
    int rc;
    capnp_builder_init_sized(&b, 4);
    if (capnp_builder_root(&b, &root) ||
        capnp_builder_struct(&root, 3, 0, &body))
      fail("bounds", "struct");
    else {
      rc = capnp_builder_set_text(&body, 3, 0, "hi", 2);
      /* The slot is outside the segment. The text is kept in a new
       * segment and the slot is not written. */
      if (rc != CAPNP_OK || capnp_builder_seg_words(&b, 0) != 4 ||
          capnp_builder_nsegs(&b) != 2)
        fail("bounds", "text past the segment was not kept");
    }
    capnp_builder_free(&b);
    capnp_builder_init_sized(&b, 8);
    if (capnp_builder_root(&b, &root) ||
        capnp_builder_struct(&root, 3, 0, &body))
      fail("bounds8", "struct");
    else {
      rc = capnp_builder_set_text(&body, 3, 0, "hi", 2);
      /* The slot is inside the allocation, so the write succeeds. */
      if (rc != CAPNP_OK || capnp_builder_seg_words(&b, 0) < 5)
        fail("bounds8", "set_text refused a slot inside the allocation");
    }
    capnp_builder_free(&b);
  }
  join_path(path, sizeof(path), dir, "group-write-empty.bin");
  if (load_dyn(path, &d) != 0) {
    fail("empty", "init");
  } else {
    static const uint8_t yonly[] = {
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t x7[] = {
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    run_one(d, "Outer", 0, "(mid = (g2 = (y = 8)))", NULL, yonly, sizeof(yonly));
    run_one(d, "Outer", 0, "(mid = (g1 = (x = 7), g2 = (y = 8)))", NULL, x7,
            sizeof(x7));
    run_one(d, "Outer", 0, "(mid = (g1 = (x = 7)))", NULL, x7, sizeof(x7));
    run_one(d, "Outer", 1, "{\"mid\":{\"g2\":{\"y\":8}}}", NULL, k_empty_json,
            sizeof(k_empty_json));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-zd.bin");
  if (load_dyn(path, &d) != 0) {
    fail("zd", "init");
  } else {
    static const uint8_t zd[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    run_one(d, "Zd", 0, "(mid = (inner = (y = 9)))", NULL, zd, sizeof(zd));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-union.bin");
  if (load_dyn(path, &d) != 0) {
    fail("union", "init");
  } else {
    static const uint8_t avoid[] = {
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t bhi[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    run_one(d, "Outer", 0, "(mid = (inner = (a = void)))", NULL, avoid,
            sizeof(avoid));
    run_one(d, "Outer", 0, "(mid = (inner = (b = 9, t = \"hi\")))", NULL, bhi,
            sizeof(bhi));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-elem.bin");
  if (load_dyn(path, &d) != 0) {
    fail("elem", "init");
  } else {
    const char *et =
        "(items = [(keep = \"SAFE\", mid = (inner = (t = \"PWN\"))), ()])";
    const char *ej =
        "{\"items\":[{\"keep\":\"SAFE\",\"mid\":{\"inner\":{\"t\":\"PWN\"}}},{}]}";
    run_one(d, "Hold", 0, et, k_unknown, NULL, 0);
    run_one(d, "Hold", 1, ej, k_unknown, NULL, 0);
    static const uint8_t k_elem_b[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0xff, 0xff, 0xff, 0x22, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t k_elem_bj[] = {
    0x00, 0x00, 0x00, 0x00, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (t = \"PWN\"))), ()])", NULL,
            k_elem_b, sizeof(k_elem_b));
    run_one(d, "Hold", 1,
            "{\"items\":[{\"mid\":{\"inner\":{\"t\":\"PWN\"}}},{}]}",
            NULL, k_elem_bj, sizeof(k_elem_bj));
    static const uint8_t k_elem_a[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0xff, 0xff, 0xff, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (t = \"c\"))), ()])", k_unknown, NULL, 0);
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (t = \"a\"))), ()])", NULL, k_elem_a,
            sizeof(k_elem_a));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-gap.bin");
  if (load_dyn(path, &d) != 0) {
    fail("gap", "init");
  } else {
    static const uint8_t gap_t[] = {
    0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    run_one(d, "Gap", 0, "(mid = (g1 = (x = 7), g2 = (z = 5, y = 9)))", NULL,
            gap_t, sizeof(gap_t));
    run_one(d, "Gap", 1, "{\"mid\":{\"g1\":{\"x\":7}}}", NULL, k_gap_json,
            sizeof(k_gap_json));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-kinds.bin");
  if (load_dyn(path, &d) != 0) {
    fail("kinds", "init");
  } else {
    static const uint8_t k_blob[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0xff, 0xff, 0xff, 0x1a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    run_one(d, "Hold", 0,
            "(items = [(keep = \"SAFE\", mid = (inner = (blob = 0x\"50574e\"))), ()])",
            k_unknown, NULL, 0);
    run_one(d, "Hold", 0,
            "(items = [(keep = \"SAFE\", mid = (inner = (child = (x = 7)))), ()])",
            k_unknown, NULL, 0);
    run_one(d, "Hold", 0,
            "(items = [(keep = \"SAFE\", mid = (inner = (xs = [1, 2, 3]))), ()])",
            k_unknown, NULL, 0);
    run_one(d, "Hold", 0,
            "(items = [(keep = \"SAFE\", mid = (inner = (d = 0x\"aa\"))), ()])",
            k_unknown, NULL, 0);
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (blob = 0x\"50574e\"))), ()])", NULL,
            k_blob, sizeof(k_blob));
    run_one(d, "Hold", 1,
            "{\"items\":[{\"keep\":\"SAFE\",\"mid\":{\"inner\":{\"blob\":\"UFdO\"}}},{}]}",
            "Expected data value", NULL, 0);
    run_one(d, "Hold", 1,
            "{\"items\":[{\"keep\":\"SAFE\",\"mid\":{\"inner\":{\"d\":\"qg==\"}}},{}]}",
            "Expected data value", NULL, 0);
    static const uint8_t k_child[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfc, 0xff, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (child = (x = 0)))), ()])", NULL,
            k_child, sizeof(k_child));
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (child = ()))), ()])", NULL, k_child,
            sizeof(k_child));
    expect_round(d, "Hold", "(items = [(mid = (inner = (child = ()))), ()])",
                 "(items = [(mid = (inner = ())), (mid = (inner = ()))])",
                 "{\"items\":[{\"mid\":{\"inner\":{}}},{\"mid\":{\"inner\":{}}}]}");
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (child = (x = 1)))), ()])", NULL,
            k_child, sizeof(k_child));
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (d = 0x\"63\"))), ()])", k_unknown, NULL,
            0);
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (d = 0x\"ff\"))), ()])", k_unknown, NULL,
            0);
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (xs = [3]))), ()])", k_cap, NULL, 0);
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (xs = [7]))), ()])", k_unknown, NULL, 0);
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (xs = [255]))), ()])", k_unknown, NULL,
            0);
    run_one(d, "Hold", 1,
            "{\"items\":[{\"mid\":{\"inner\":{\"child\":{\"x\":7}}}},{}]}",
            k_list, NULL, 0);
    check_frame_alloc(
        d, "(items = [(mid = (inner = (child = (x = 2)))), ()])");
    run_hex(d, "Hold", 0,
            "(items = [(mid = (inner = (child = (x = 2)))), ()])", NULL,
            "0000000008000000000000000000000001000000170000000800000000000100"
            "000000000000000000000000000000000000000000000000fcffffff01000000"
            "0000000000000000");
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (child = (x = 6)))), ()])",
            "invalid segment id; id.value = 65536", NULL, 0);
    run_hex(d, "Hold", 0,
            "(items = [(mid = (inner = (child = (x = 7)))), ()])", k_unknown,
            NULL);
    run_hex(d, "Hold", 0,
            "(items = [(mid = (inner = (child = (x = 3)))), ()])", k_cap,
            NULL);
    run_hex(d, "Hold", 0,
            "(items = [(mid = (inner = (child = (x = 14)))), ()])", NULL,
            "0000000009000000000000000000000019000000070000000000000000000000"
            "000000000000000000000000000000000000000000000000fcffffff01000000"
            "00000000000000000000000000000100");
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-y.bin");
  if (load_dyn(path, &d) != 0) {
    fail("y", "init");
  } else {
    static const uint8_t k_ykeep[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x09, 0x00, 0x00, 0x00, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t k_ynokeep[] = {
    0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t k_yjson[] = {
    0x00, 0x00, 0x00, 0x00, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x09, 0x00, 0x00, 0x00, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t k_yjson0[] = {
    0x00, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    run_one(d, "Hold", 0,
            "(items = [(keep = \"SAFE\", mid = (inner = (y = 9))), ()])", NULL,
            k_ykeep, sizeof(k_ykeep));
    run_one(d, "Hold", 0,
            "(items = [(mid = (inner = (y = 9))), ()])", NULL, k_ynokeep,
            sizeof(k_ynokeep));
    run_hex(d, "Hold", 0,
            "(items = [(mid = (inner = (y = 8))), ()])", NULL,
            "0000000007000000000000000000010001000000170000000800000000000100"
            "0000000000000000fcffffff0000000000000000000000000000000000000000");
    run_one(d, "Hold", 1,
            "{\"items\":[{\"keep\":\"SAFE\",\"mid\":{\"inner\":{\"y\":9}}},{}]}",
            NULL, k_yjson, sizeof(k_yjson));
    run_one(d, "Hold", 1,
            "{\"items\":[{\"mid\":{\"inner\":{\"y\":9}}},{}]}",
            NULL, k_yjson0, sizeof(k_yjson0));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-ptr2.bin");
  if (load_dyn(path, &d) != 0) {
    fail("ptr2", "init");
  } else {
    static const uint8_t k_ptr_t[] = {
    0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x63, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t k_ptr_j[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    run_one(d, "Ptr2", 0, "(g = (t2 = \"c\"))", NULL, k_ptr_t, sizeof(k_ptr_t));
    run_one(d, "Ptr2", 1, "{\"g\":{\"t2\":\"c\"}}", NULL, k_ptr_j,
            sizeof(k_ptr_j));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-edge.bin");
  if (load_dyn(path, &d) != 0) {
    fail("edge", "init");
  } else {
    static const uint8_t ej[] = {
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t et[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00};
    run_one(d, "Edge", 1, "{\"g\":{\"a\":3,\"b\":7}}", NULL, ej, sizeof(ej));
    run_one(d, "Edge", 0, "(g = (a = 3, b = 7))", NULL, et, sizeof(et));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-tail.bin");
  if (load_dyn(path, &d) != 0) {
    fail("tail", "init");
  } else {
    static const uint8_t tj[] = {
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t tt[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    run_one(d, "Tail8", 1, "{\"g\":{\"a\":1,\"b\":2}}", NULL, tj, sizeof(tj));
    run_one(d, "Tail8", 0, "(g = (a = 1, b = 2))", NULL, tt, sizeof(tt));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-bit.bin");
  if (load_dyn(path, &d) != 0) {
    fail("bit", "init");
  } else {
    static const uint8_t bj[] = {
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t bt[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    run_one(d, "Bit8", 1, "{\"g\":{\"flag\":true}}", NULL, bj, sizeof(bj));
    run_one(d, "Bit8", 0, "(g = (flag = true))", NULL, bt, sizeof(bt));
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-scope.bin");
  if (load_dyn(path, &d) != 0) {
    fail("scope", "init");
  } else {
    static const uint8_t empty[] = {
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xfc, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00};
    static const char *k_scope =
        "expected node.which() == expectedKind [3 == 1]; "
        "expected a different kind of node for this ID; id = 273; "
        "(uint)expectedKind = 1; (uint)node.which() = 3; "
        "node.getDisplayName() = Iface";
    run_one(d, "Parent", 0, "(g = (x = 7))", k_nox, NULL, 0);
    run_one(d, "Parent", 0, "(g = ())", NULL, empty, sizeof(empty));
    run_one(d, "Parent", 1, "{\"g\":{}}", NULL, empty, sizeof(empty));
    run_one(d, "Parent.g", 0, "(x = 7)", k_scope, NULL, 0);
    run_one(d, "Parent.g", 1, "{\"x\":7}", k_scope, NULL, 0);
    expect_round(d, "Parent", "(g = ())", "(g = ())", "{\"g\":{}}");
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-late.bin");
  if (load_dyn(path, &d) != 0) {
    fail("late", "init");
  } else {
    static const char *k_changed =
        "expected node.which() == replacement.which() [1 == 3]; "
        "kind of declaration changed";
    run_hex(d, "Holder", 0, "(g = (x = 7))", NULL,
            "000000000200000000000000010000000700000000000000");
    expect_round(d, "Holder", "(g = (x = 7))", "(g = (x = 7))",
                 "{\"g\":{\"x\":\"7\"}}");
    run_one(d, "Late", 0, "(x = 0)", k_changed, NULL, 0);
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-bad.bin");
  if (load_dyn(path, &d) != 0) {
    fail("bad", "init");
  } else {
    static const char *k_bad =
        "no schema node loaded for id; kj::hex(id) = b87b96661fafaf82";
    run_one(d, "Parent", 0, "(g = (x = 7))", k_bad, NULL, 0);
    run_one(d, "Parent", 0, "(g = ())", k_bad, NULL, 0);
    capnp_dyn_free(d);
  }
  join_path(path, sizeof(path), dir, "group-write-bag.bin");
  if (load_dyn(path, &d) != 0) {
    fail("bag", "init");
  } else {
    char json[2048];
    char wirep[512];
    uint8_t *want = NULL;
    size_t wn = 0, before;
    int i, o = 0;
    o += snprintf(json + o, sizeof(json) - (size_t)o, "{");
    for (i = 0; i < 32; i++)
      o += snprintf(json + o, sizeof(json) - (size_t)o,
                    "%s\"g%d\":{\"x\":%d,\"t\":\"ab\"}", i ? "," : "", i, i);
    snprintf(json + o, sizeof(json) - (size_t)o, "}");
    join_path(wirep, sizeof(wirep), dir, "group-write-bag.wire");
    before = heap_bytes();
    if (before == (size_t)-1)
      fail("bag", "heap");
    if (read_file(wirep, &want, &wn))
      fail("bag", "wire");
    else
      run_one(d, "Bag", 1, json, NULL, want, wn);
    free(want);
    want = NULL;
    if (heap_bytes() > before + 4096)
      fail("bag", "decode kept heap");
    capnp_dyn_free(d);
  }
  {
    void (*reset)(void) = dlsym(RTLD_DEFAULT, "peak_reset");
    size_t (*pow2)(void) = dlsym(RTLD_DEFAULT, "peak_pow2");
    size_t plain_p = 0, group_p = 0;
    char plainp[512], groupp[512];
    uint8_t *buf = NULL;
    size_t n = 0;
    if (getenv("CAPNP_PEAK_ON") && (!reset || !pow2))
      fail("peak", "preload missing");
    if (reset && pow2) {
      join_path(plainp, sizeof(plainp), dir, "group-write-plain.bin");
      join_path(groupp, sizeof(groupp), dir, "group-write-grouped.bin");
      if (read_file(plainp, &buf, &n) == 0) {
        reset();
        if (capnp_dyn_init(&d, buf, n) != 0)
          fail("peak", "plain init");
        else {
          plain_p = pow2();
          capnp_dyn_free(d);
        }
        free(buf);
      }
      buf = NULL;
      if (read_file(groupp, &buf, &n) == 0) {
        reset();
        if (capnp_dyn_init(&d, buf, n) != 0)
          fail("peak", "grouped init");
        else {
          group_p = pow2();
          capnp_dyn_free(d);
        }
        free(buf);
      }
      /* A per-node table grows through several power-of-two allocations.
       * Loading groups does not. */
      if (group_p > plain_p + 2)
        fail("peak", "group init allocated a side table");
    }
  }
  check_long_group_json(dir);
  cmp_encode(dir);
  check_byte_oracle(dir);
  check_root_table(dir);
  if (g_fail) {
    fprintf(stderr, "schema group write failed\n");
    return 1;
  }
  printf("schema group write ok\n");
  return 0;
}
