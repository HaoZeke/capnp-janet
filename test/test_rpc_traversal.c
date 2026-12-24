/* SPDX-License-Identifier: MIT */
/* A Bootstrap object id of 67108864 bytes (8388608 words) fits in its
 * segment and still exceeds the 8Mi-word traversal limit. C++ 1.4.0
 * answers with a failed Return and does not restore. The frame is built
 * here so the suite does not keep a 64MiB file. */
#include "harness.h"

#include <capnp-janet/capnp_pointer.h>
#include <capnp-janet/capnp_rpc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_box;

typedef struct {
  uint8_t *data;
  size_t n;
  size_t cap;
} buf_t;

static int send_fn(void *ctx, const uint8_t *data, size_t len) {
  buf_t *b = ctx;
  if (b->n + len > b->cap) {
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < b->n + len)
      ncap *= 2;
    uint8_t *p = (uint8_t *)realloc(b->data, ncap);
    if (!p)
      return -1;
    b->data = p;
    b->cap = ncap;
  }
  memcpy(b->data + b->n, data, len);
  b->n += len;
  return 0;
}

static int box_get(void *server, uint64_t interface_id, uint16_t method_id,
                   const capnp_ptr_t *params, const capnp_bptr_t *results) {
  (void)server;
  (void)interface_id;
  (void)method_id;
  (void)params;
  (void)results;
  return 0;
}

typedef struct {
  int saw;
} restore_ctx_t;

static capnp_rpc_capability_t restore_any(void *v, const capnp_ptr_t *object_id) {
  restore_ctx_t *ctx = v;
  capnp_rpc_capability_t cap;
  (void)object_id;
  memset(&cap, 0, sizeof cap);
  ctx->saw++;
  cap.server = &g_box;
  cap.dispatch = box_get;
  return cap;
}

static int read_file(const char *name, uint8_t **out, size_t *n) {
  const char *root = getenv("CAPNP_JANET_SOURCE_ROOT");
  char path[1024];
  FILE *f;
  long sz;
  uint8_t *buf;
  if (root == NULL || root[0] == '\0')
    root = ".";
  snprintf(path, sizeof path, "%s/test/fixtures/%s", root, name);
  f = fopen(path, "rb");
  if (!f)
    return -1;
  if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 ||
      fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  buf = (uint8_t *)malloc((size_t)sz ? (size_t)sz : 1);
  if (buf == NULL || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  *out = buf;
  *n = (size_t)sz;
  return 0;
}

/* Segment: root, Message, Bootstrap, then 8388608 words of zeroes.
 * The list pointer is a byte list of 67108864, so the last byte is NUL. */
static uint8_t *traversal_frame(size_t *n_out) {
  const uint32_t list_bytes = 67108864u;
  const uint32_t seg_words = 5u + list_bytes / 8u;
  size_t n = 8u + (size_t)seg_words * 8u;
  uint8_t *frame = (uint8_t *)calloc(1, n);
  if (frame == NULL)
    return NULL;
  capnp_store_le32(frame + 4, seg_words);
  frame[12] = 1;
  frame[14] = 1;
  frame[16] = 8;
  frame[28] = 1;
  frame[30] = 1;
  frame[40] = 1;
  frame[44] = 2;
  frame[47] = 0x20;
  *n_out = n;
  return frame;
}

static void expect_zero(void) {
  uint8_t *bad = NULL, *golden = NULL, *named = NULL, *hosted = NULL;
  size_t nbad = 0, ngolden = 0, nnamed = 0, nhosted = 0;
  restore_ctx_t ctx;
  buf_t b;
  capnp_rpc_conn_t *c;
  CHECK(read_file("rpc-bootstrap-zero-text.bin", &bad, &nbad) == 0, "zero frame");
  CHECK(read_file("rpc-restore-zero-text.bin", &golden, &ngolden) == 0,
        "zero golden");
  CHECK(read_file("rpc-bootstrap-named.bin", &named, &nnamed) == 0, "later named");
  CHECK(read_file("rpc-restore-hosted.bin", &hosted, &nhosted) == 0, "hosted");
  if (bad == NULL || golden == NULL || named == NULL || hosted == NULL ||
      nnamed < 36 || nhosted < 33) {
    free(bad);
    free(golden);
    free(named);
    free(hosted);
    return;
  }
  named[32] = 1;
  hosted[32] = 1;
  memset(&ctx, 0, sizeof ctx);
  memset(&b, 0, sizeof b);
  c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
  if (c != NULL) {
    capnp_rpc_init(c, send_fn, &b);
    capnp_rpc_set_restorer(c, &ctx, restore_any);
    CHECK(capnp_rpc_handle(c, bad, nbad) == 0, "zero handle");
    CHECK(ctx.saw == 0, "zero restorer not called");
    CHECK(b.n == ngolden && memcmp(b.data, golden, ngolden) == 0, "zero bytes");
    b.n = 0;
    CHECK(capnp_rpc_handle(c, named, nnamed) == 0, "zero later question");
    CHECK(ctx.saw == 1, "zero later restored");
    CHECK(b.n == nhosted && memcmp(b.data, hosted, nhosted) == 0,
          "zero later bytes");
    capnp_rpc_free(c);
    free(c);
    free(b.data);
  }
  free(bad);
  free(golden);
  free(named);
  free(hosted);
}

/* Far and double-far object ids. hasDeprecatedObjectId charges the
 * landing pad; getAs<Text> charges that pad again and the body. The
 * sizes that exceed the limit throw the traversal error, and the
 * Return is the same bytes as any other traversal failure. One word
 * under the limit is restored. */
static uint8_t *far_id_frame(int double_far, uint32_t nbytes, size_t *n_out) {
  uint32_t body_words = nbytes / 8u;
  uint32_t header = double_far ? 7u : 6u;
  uint32_t seg_words = header + body_words;
  size_t n = 8u + (size_t)seg_words * 8u;
  uint8_t *frame = (uint8_t *)calloc(1, n);
  uint8_t *seg;
  if (frame == NULL)
    return NULL;
  capnp_store_le32(frame + 4, seg_words);
  seg = frame + 8;
  capnp_store_le64(seg, capnp_wp_make_struct(0, 1, 1));
  capnp_store_le16(seg + 8, 8);
  capnp_store_le64(seg + 16, capnp_wp_make_struct(0, 1, 1));
  if (!double_far) {
    capnp_store_le64(seg + 32, capnp_wp_make_far(0, 5, 0));
    capnp_store_le64(seg + 40, capnp_wp_make_list(0, CAPNP_SZ_BYTE, nbytes));
  } else {
    capnp_store_le64(seg + 32, capnp_wp_make_far(1, 5, 0));
    capnp_store_le64(seg + 40, capnp_wp_make_far(0, 7, 0));
    capnp_store_le64(seg + 48, capnp_wp_make_list(0, CAPNP_SZ_BYTE, nbytes));
  }
  *n_out = n;
  return frame;
}

static void drive_far(const char *what, int double_far, uint32_t nbytes,
                      int expect_saw, const uint8_t *golden, size_t ngolden,
                      uint8_t *named, size_t nnamed, uint8_t *hosted,
                      size_t nhosted) {
  uint8_t *frame;
  size_t nframe = 0;
  restore_ctx_t ctx;
  buf_t b;
  capnp_rpc_conn_t *c;
  frame = far_id_frame(double_far, nbytes, &nframe);
  CHECK(frame != NULL, what);
  if (frame == NULL)
    return;
  memset(&ctx, 0, sizeof ctx);
  memset(&b, 0, sizeof b);
  c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
  CHECK(c != NULL, what);
  if (c != NULL) {
    capnp_rpc_init(c, send_fn, &b);
    capnp_rpc_set_restorer(c, &ctx, restore_any);
    CHECK(capnp_rpc_handle(c, frame, nframe) == 0, what);
    CHECK(ctx.saw == expect_saw, what);
    CHECK(b.n == ngolden && golden != NULL &&
              memcmp(b.data, golden, ngolden) == 0,
          what);
    if (!expect_saw && named != NULL && hosted != NULL && nnamed >= 36 &&
        nhosted >= 33) {
      named[32] = 1;
      hosted[32] = 1;
      b.n = 0;
      CHECK(capnp_rpc_handle(c, named, nnamed) == 0, what);
      CHECK(ctx.saw == 1, what);
      CHECK(b.n == nhosted && memcmp(b.data, hosted, nhosted) == 0, what);
      named[32] = 0;
      hosted[32] = 0;
    }
    capnp_rpc_free(c);
    free(c);
    free(b.data);
  }
  free(frame);
}

static void expect_far(void) {
  uint8_t *trav = NULL, *hosted = NULL, *named = NULL;
  size_t ntrav = 0, nhosted = 0, nnamed = 0;
  CHECK(read_file("rpc-restore-traversal.bin", &trav, &ntrav) == 0, "far golden");
  CHECK(read_file("rpc-restore-hosted.bin", &hosted, &nhosted) == 0, "far hosted");
  CHECK(read_file("rpc-bootstrap-named.bin", &named, &nnamed) == 0, "far later");
  if (trav == NULL || hosted == NULL || named == NULL) {
    free(trav);
    free(hosted);
    free(named);
    return;
  }
  /* 8388601 words. The has-check and the text read both have to charge
   * the pad; either one missing restores this id. */
  drive_far("single-far 67108808", 0, 67108808u, 0, trav, ntrav, named, nnamed,
            hosted, nhosted);
  drive_far("single-far 67108816", 0, 67108816u, 0, trav, ntrav, named, nnamed,
            hosted, nhosted);
  drive_far("double-far 67108792", 1, 67108792u, 0, trav, ntrav, named, nnamed,
            hosted, nhosted);
  drive_far("double-far 67108800", 1, 67108800u, 0, trav, ntrav, named, nnamed,
            hosted, nhosted);
  drive_far("single-far 67108800", 0, 67108800u, 1, hosted, nhosted, NULL, 0,
            NULL, 0);
  drive_far("double-far 67108784", 1, 67108784u, 1, hosted, nhosted, NULL, 0,
            NULL, 0);
  free(trav);
  free(hosted);
  free(named);
}

/* A segment of zero words is missing. The landing pad of a single far
 * and the object of a double far fail with the unknown-segment reason. */
static uint8_t *zero_seg_frame(int double_far, size_t *n_out) {
  uint32_t seg0_words = double_far ? 7u : 5u;
  size_t n = 16u + (size_t)seg0_words * 8u;
  uint8_t *frame = (uint8_t *)calloc(1, n);
  uint8_t *seg;
  if (frame == NULL)
    return NULL;
  capnp_store_le32(frame, 1);
  capnp_store_le32(frame + 4, seg0_words);
  capnp_store_le32(frame + 8, 0);
  seg = frame + 16;
  capnp_store_le64(seg, capnp_wp_make_struct(0, 1, 1));
  capnp_store_le16(seg + 8, 8);
  capnp_store_le64(seg + 16, capnp_wp_make_struct(0, 1, 1));
  if (!double_far) {
    capnp_store_le64(seg + 32, capnp_wp_make_far(0, 0, 1));
  } else {
    capnp_store_le64(seg + 32, capnp_wp_make_far(1, 5, 0));
    capnp_store_le64(seg + 40, capnp_wp_make_far(0, 0, 1));
    capnp_store_le64(seg + 48, capnp_wp_make_list(0, CAPNP_SZ_BYTE, 8));
  }
  *n_out = n;
  return frame;
}

static void drive_zero_seg(const char *what, int double_far, int use_restorer,
                           const uint8_t *golden, size_t ngolden,
                           uint8_t *named, size_t nnamed, uint8_t *hosted,
                           size_t nhosted) {
  uint8_t *frame;
  size_t nframe = 0;
  restore_ctx_t ctx;
  buf_t b;
  capnp_rpc_conn_t *c;
  frame = zero_seg_frame(double_far, &nframe);
  CHECK(frame != NULL, what);
  if (frame == NULL)
    return;
  memset(&ctx, 0, sizeof ctx);
  memset(&b, 0, sizeof b);
  c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
  CHECK(c != NULL, what);
  if (c != NULL) {
    capnp_rpc_init(c, send_fn, &b);
    if (use_restorer)
      capnp_rpc_set_restorer(c, &ctx, restore_any);
    CHECK(capnp_rpc_handle(c, frame, nframe) == 0, what);
    CHECK(ctx.saw == 0, what);
    CHECK(b.n == ngolden && golden != NULL &&
              memcmp(b.data, golden, ngolden) == 0,
          what);
    if (named != NULL && hosted != NULL && nnamed >= 36 && nhosted >= 33) {
      named[32] = 1;
      hosted[32] = 1;
      b.n = 0;
      if (!use_restorer)
        capnp_rpc_set_restorer(c, &ctx, restore_any);
      CHECK(capnp_rpc_handle(c, named, nnamed) == 0, what);
      CHECK(ctx.saw == 1, what);
      CHECK(b.n == nhosted && memcmp(b.data, hosted, nhosted) == 0, what);
      named[32] = 0;
      hosted[32] = 0;
    }
    capnp_rpc_free(c);
    free(c);
    free(b.data);
  }
  free(frame);
}

static void expect_zero_seg(void) {
  uint8_t *far_g = NULL, *dbl_g = NULL, *named = NULL, *hosted = NULL;
  size_t nfar = 0, ndbl = 0, nnamed = 0, nhosted = 0;
  CHECK(read_file("rpc-restore-unknown-far.bin", &far_g, &nfar) == 0,
        "zero-seg far golden");
  CHECK(read_file("rpc-restore-unknown-double.bin", &dbl_g, &ndbl) == 0,
        "zero-seg double golden");
  CHECK(read_file("rpc-restore-hosted.bin", &hosted, &nhosted) == 0,
        "zero-seg hosted");
  CHECK(read_file("rpc-bootstrap-named.bin", &named, &nnamed) == 0,
        "zero-seg later");
  if (far_g == NULL || dbl_g == NULL || hosted == NULL || named == NULL) {
    free(far_g);
    free(dbl_g);
    free(hosted);
    free(named);
    return;
  }
  drive_zero_seg("double-far zero restorer", 1, 1, dbl_g, ndbl, named, nnamed,
                 hosted, nhosted);
  drive_zero_seg("double-far zero no restorer", 1, 0, dbl_g, ndbl, named,
                 nnamed, hosted, nhosted);
  drive_zero_seg("single-far zero pad", 0, 1, far_g, nfar, named, nnamed,
                 hosted, nhosted);
  free(far_g);
  free(dbl_g);
  free(hosted);
  free(named);
}

int main(void) {
  uint8_t *frame = NULL, *golden = NULL, *named = NULL;
  size_t nframe = 0, ngolden = 0, nnamed = 0;
  restore_ctx_t ctx;
  buf_t b;
  capnp_rpc_conn_t *c;
  expect_zero();
  expect_far();
  expect_zero_seg();
  frame = traversal_frame(&nframe);
  CHECK(frame != NULL && nframe == 67108912u, "traversal frame");
  CHECK(read_file("rpc-restore-traversal.bin", &golden, &ngolden) == 0,
        "traversal golden");
  CHECK(read_file("rpc-bootstrap-named.bin", &named, &nnamed) == 0,
        "later named");
  if (frame == NULL || golden == NULL || named == NULL || nnamed < 36) {
    free(frame);
    free(golden);
    free(named);
    return 1;
  }
  named[32] = 1;
  memset(&ctx, 0, sizeof ctx);
  memset(&b, 0, sizeof b);
  c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
  CHECK(c != NULL, "conn");
  if (c != NULL) {
    capnp_rpc_init(c, send_fn, &b);
    capnp_rpc_set_restorer(c, &ctx, restore_any);
    CHECK(capnp_rpc_handle(c, frame, nframe) == 0, "traversal handle");
    CHECK(ctx.saw == 0, "traversal restorer not called");
    CHECK(b.n == ngolden && memcmp(b.data, golden, ngolden) == 0,
          "traversal bytes");
    b.n = 0;
    CHECK(capnp_rpc_handle(c, named, nnamed) == 0, "traversal later question");
    CHECK(ctx.saw == 1, "traversal later restored");
    capnp_rpc_free(c);
    free(c);
    free(b.data);
  }
  free(frame);
  free(golden);
  free(named);
  if (g_failures) {
    fprintf(stderr, "%d rpc traversal checks failed\n", g_failures);
    return 1;
  }
  printf("ok rpc_traversal\n");
  return 0;
}
