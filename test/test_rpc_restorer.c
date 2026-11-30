/* SPDX-License-Identifier: MIT */
/* A Bootstrap carrying deprecatedObjectId is a Cap'n Proto 0.4 named
 * export. Cap'n Proto C++ 1.4.0 calls the vat restorer and returns that
 * capability; a call on it yields 7. With no restorer, or when the
 * callback declines, the reply is the exception C++ sends for a vat
 * that has a bootstrap interface and no restorer. */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_rpc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_box;
static int g_boot;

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

static int boot_dispatch(void *server, uint64_t interface_id, uint16_t method_id,
                         const capnp_ptr_t *params, const capnp_bptr_t *results) {
  (void)server;
  (void)interface_id;
  (void)method_id;
  (void)params;
  (void)results;
  return -1;
}

static int box_get(void *server, uint64_t interface_id, uint16_t method_id,
                   const capnp_ptr_t *params, const capnp_bptr_t *results) {
  capnp_bptr_t body;
  (void)server;
  (void)interface_id;
  (void)method_id;
  (void)params;
  if (capnp_builder_struct(results, 1, 0, &body))
    return -1;
  return capnp_builder_set_u32(&body, 0, 7);
}

static int bytes_are_box(const capnp_ptr_t *p) {
  const uint8_t *b;
  if (p == NULL || p->kind != CAPNP_PK_LIST || p->esize != CAPNP_SZ_BYTE ||
      p->count != 4 || p->msg == NULL || p->seg >= p->msg->nsegs)
    return 0;
  b = p->msg->segs[p->seg].data + p->word * CAPNP_WORD_BYTES;
  return memcmp(b, "box", 4) == 0;
}

static int id_is_box(const capnp_ptr_t *p) {
  return bytes_are_box(p);
}

typedef struct {
  int saw;
  int is_box;
} restore_ctx_t;

static capnp_rpc_capability_t restore_box(void *v, const capnp_ptr_t *object_id) {
  restore_ctx_t *ctx = v;
  capnp_rpc_capability_t cap;
  memset(&cap, 0, sizeof cap);
  ctx->saw++;
  ctx->is_box = id_is_box(object_id);
  if (!ctx->is_box)
    return cap;
  cap.server = &g_box;
  cap.dispatch = box_get;
  return cap;
}

static capnp_rpc_capability_t restore_decline(void *v,
                                              const capnp_ptr_t *object_id) {
  capnp_rpc_capability_t cap;
  (void)v;
  (void)object_id;
  memset(&cap, 0, sizeof cap);
  return cap;
}

typedef struct {
  int type;
  const char *reason;
} fail_spec_t;

static capnp_rpc_capability_t restore_fail(void *v, const capnp_ptr_t *object_id) {
  fail_spec_t *spec = v;
  capnp_rpc_capability_t cap;
  (void)object_id;
  memset(&cap, 0, sizeof cap);
  capnp_rpc_fail(spec->type, spec->reason);
  return cap;
}

/* Returns a capability whether or not the object id can be read. */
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
  if (!f) {
    fprintf(stderr, "FAIL open %s\n", path);
    return -1;
  }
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

static capnp_rpc_conn_t *open_vat(buf_t *b, int with_boot, capnp_rpc_restorer_fn fn,
                                  void *ctx) {
  capnp_rpc_conn_t *c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
  memset(b, 0, sizeof *b);
  if (c == NULL)
    return NULL;
  capnp_rpc_init(c, send_fn, b);
  if (with_boot)
    capnp_rpc_set_bootstrap(c, &g_boot, boot_dispatch);
  if (fn != NULL)
    capnp_rpc_set_restorer(c, ctx, fn);
  return c;
}

static void close_vat(capnp_rpc_conn_t *c, buf_t *b) {
  capnp_rpc_free(c);
  free(c);
  free(b->data);
}

static void expect_refused(const char *what, int with_boot, capnp_rpc_restorer_fn fn,
                           void *ctx, const uint8_t *frame, size_t nframe,
                           const uint8_t *golden, size_t ngolden) {
  buf_t b;
  capnp_rpc_conn_t *c = open_vat(&b, with_boot, fn, ctx);
  int rc;
  CHECK(c != NULL, what);
  if (c == NULL)
    return;
  rc = capnp_rpc_handle(c, frame, nframe);
  CHECK(rc == 0, what);
  CHECK(b.n == ngolden, what);
  if (b.n == ngolden && memcmp(b.data, golden, ngolden) != 0) {
    fprintf(stderr, "FAIL %s: refused reply differs\n", what);
    g_failures++;
  }
  close_vat(c, &b);
}

static int hosted_cap(const uint8_t *frame, size_t n, uint16_t *tag, uint32_t *id) {
  capnp_message_t m;
  capnp_ptr_t root, ret, payload, table, desc;
  int rc = -1;
  memset(&m, 0, sizeof m);
  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, frame, n) != CAPNP_OK)
    goto done;
  if (capnp_root(&m, &root) != CAPNP_OK || capnp_get_u16(&root, 0, 0xffff) != 3)
    goto done;
  if (capnp_getp(&root, 0, &ret) != CAPNP_OK ||
      capnp_get_u16(&ret, 6, 0xffff) != 0)
    goto done;
  if (capnp_getp(&ret, 0, &payload) != CAPNP_OK ||
      capnp_getp(&payload, 1, &table) != CAPNP_OK || capnp_list_len(&table) != 1)
    goto done;
  if (capnp_list_get_struct(&table, 0, &desc) != CAPNP_OK)
    goto done;
  *tag = capnp_get_u16(&desc, 0, 0);
  *id = capnp_get_u32(&desc, 4, 0);
  rc = 0;
done:
  capnp_message_free(&m);
  return rc;
}

static int result_u32(const uint8_t *frame, size_t n, uint32_t *out) {
  capnp_message_t m;
  capnp_ptr_t root, ret, payload, content;
  int rc = -1;
  memset(&m, 0, sizeof m);
  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, frame, n) != CAPNP_OK)
    goto done;
  if (capnp_root(&m, &root) != CAPNP_OK || capnp_get_u16(&root, 0, 0xffff) != 3)
    goto done;
  if (capnp_getp(&root, 0, &ret) != CAPNP_OK ||
      capnp_get_u16(&ret, 6, 0xffff) != 0)
    goto done;
  if (capnp_getp(&ret, 0, &payload) != CAPNP_OK ||
      capnp_getp(&payload, 0, &content) != CAPNP_OK)
    goto done;
  *out = capnp_get_u32(&content, 0, 0);
  rc = 0;
done:
  capnp_message_free(&m);
  return rc;
}

static int build_call(uint32_t qid, uint32_t import_id, uint8_t **out, size_t *n) {
  capnp_builder_t b;
  capnp_bptr_t root, msg, slot, call, target, payload, params;
  int rc = -1;
  capnp_builder_init(&b);
  if (capnp_builder_root(&b, &root) == CAPNP_OK &&
      capnp_builder_struct(&root, 1, 1, &msg) == CAPNP_OK &&
      capnp_builder_set_u16(&msg, 0, CAPNP_RPC_MSG_CALL) == CAPNP_OK &&
      capnp_builder_slot(&msg, 1, 0, &slot) == CAPNP_OK &&
      capnp_builder_struct(&slot, 3, 3, &call) == CAPNP_OK &&
      capnp_builder_set_u32(&call, 0, qid) == CAPNP_OK &&
      capnp_builder_set_u16(&call, 4, 0) == CAPNP_OK &&
      capnp_builder_set_u64(&call, 8, 0x8a1e3c2b9d004001ULL) == CAPNP_OK &&
      capnp_builder_slot(&call, 3, 0, &slot) == CAPNP_OK &&
      capnp_builder_struct(&slot, 1, 1, &target) == CAPNP_OK &&
      capnp_builder_set_u16(&target, 4, 0) == CAPNP_OK &&
      capnp_builder_set_u32(&target, 0, import_id) == CAPNP_OK &&
      capnp_builder_slot(&call, 3, 1, &slot) == CAPNP_OK &&
      capnp_builder_struct(&slot, 0, 2, &payload) == CAPNP_OK &&
      capnp_builder_slot(&payload, 0, 0, &slot) == CAPNP_OK &&
      capnp_builder_struct(&slot, 0, 0, &params) == CAPNP_OK &&
      capnp_builder_serialize(&b, out, n) == CAPNP_OK)
    rc = 0;
  capnp_builder_free(&b);
  return rc;
}

static void expect_restored(const uint8_t *frame, size_t nframe) {
  buf_t b;
  restore_ctx_t ctx;
  capnp_rpc_conn_t *c;
  uint8_t *call = NULL;
  size_t ncall = 0;
  uint16_t tag = 0;
  uint32_t id = 0, got = 0;
  int rc;
  memset(&ctx, 0, sizeof ctx);
  c = open_vat(&b, 1, restore_box, &ctx);
  CHECK(c != NULL, "restorer vat");
  if (c == NULL)
    return;
  rc = capnp_rpc_handle(c, frame, nframe);
  CHECK(rc == 0, "named bootstrap handled");
  CHECK(ctx.saw == 1, "restorer called once");
  CHECK(ctx.is_box == 1, "restorer saw box");
  CHECK(hosted_cap(b.data, b.n, &tag, &id) == 0, "results capTable");
  CHECK(tag == 1, "senderHosted");
  b.n = 0;
  CHECK(build_call(1, id, &call, &ncall) == 0, "call frame");
  if (call != NULL) {
    rc = capnp_rpc_handle(c, call, ncall);
    CHECK(rc == 0, "get handled");
    CHECK(result_u32(b.data, b.n, &got) == 0, "get results");
    CHECK(got == 7, "get yields 7");
  }
  free(call);
  close_vat(c, &b);
}

/* A Bootstrap with no object id still answers the bootstrap capability
 * and does not call the restorer. */
static void expect_plain_bootstrap(void) {
  buf_t b;
  restore_ctx_t ctx;
  capnp_rpc_conn_t *c;
  capnp_builder_t builder;
  capnp_bptr_t root, msg, slot, boot;
  uint8_t *frame = NULL;
  size_t n = 0;
  uint16_t tag = 0;
  uint32_t id = 0;
  memset(&ctx, 0, sizeof ctx);
  capnp_builder_init(&builder);
  CHECK(capnp_builder_root(&builder, &root) == CAPNP_OK &&
            capnp_builder_struct(&root, 1, 1, &msg) == CAPNP_OK &&
            capnp_builder_set_u16(&msg, 0, CAPNP_RPC_MSG_BOOTSTRAP) == CAPNP_OK &&
            capnp_builder_slot(&msg, 1, 0, &slot) == CAPNP_OK &&
            capnp_builder_struct(&slot, 1, 1, &boot) == CAPNP_OK &&
            capnp_builder_set_u32(&boot, 0, 2) == CAPNP_OK &&
            capnp_builder_serialize(&builder, &frame, &n) == CAPNP_OK,
        "plain bootstrap");
  capnp_builder_free(&builder);
  c = open_vat(&b, 1, restore_box, &ctx);
  if (c != NULL && frame != NULL) {
    CHECK(capnp_rpc_handle(c, frame, n) == 0, "plain bootstrap handled");
    CHECK(ctx.saw == 0, "restorer not used");
    CHECK(hosted_cap(b.data, b.n, &tag, &id) == 0, "plain bootstrap cap");
  }
  free(frame);
  if (c != NULL)
    close_vat(c, &b);
}

static void expect_typed(const uint8_t *frame, size_t nframe, int type,
                        const char *reason, const char *file) {
  fail_spec_t spec;
  uint8_t *golden = NULL;
  size_t n = 0;
  spec.type = type;
  spec.reason = reason;
  CHECK(read_file(file, &golden, &n) == 0, file);
  if (golden != NULL)
    expect_refused(file, 1, restore_fail, &spec, frame, nframe, golden, n);
  free(golden);
}

/* Text that is not in the segment. C++ getAs<Text>() throws the bounds
 * exception and does not call restore(). */
static void expect_oob(const uint8_t *frame, size_t nframe) {
  uint8_t *bad, *golden = NULL;
  size_t ngolden = 0;
  restore_ctx_t ctx;
  CHECK(nframe >= 48, "oob frame");
  CHECK(read_file("rpc-restore-oob.bin", &golden, &ngolden) == 0, "oob golden");
  bad = (uint8_t *)malloc(nframe);
  if (bad == NULL || golden == NULL) {
    free(golden);
    free(bad);
    return;
  }
  memcpy(bad, frame, nframe);
  bad[40] = 0x01;
  bad[41] = 0x00;
  bad[42] = 0x00;
  bad[43] = 0x00;
  bad[44] = 0x42;
  bad[45] = 0x1f;
  bad[46] = 0x00;
  bad[47] = 0x00;
  memset(&ctx, 0, sizeof ctx);
  expect_refused("oob object id", 0, restore_any, &ctx, bad, nframe, golden,
                 ngolden);
  CHECK(ctx.saw == 0, "oob restorer not called");
  free(bad);
  free(golden);
}

/* A struct where text was expected. getAs<Text>() throws the schema
 * mismatch and does not call restore(). */
static void expect_schema(const uint8_t *frame, size_t nframe) {
  uint8_t *bad, *golden = NULL;
  size_t ngolden = 0;
  restore_ctx_t ctx;
  CHECK(nframe >= 56, "schema frame");
  CHECK(read_file("rpc-restore-schema.bin", &golden, &ngolden) == 0,
        "schema golden");
  bad = (uint8_t *)malloc(nframe);
  if (bad == NULL || golden == NULL) {
    free(golden);
    free(bad);
    return;
  }
  memcpy(bad, frame, nframe);
  memset(bad + 40, 0, 16);
  bad[44] = 1;
  bad[48] = 0x44;
  bad[49] = 0x33;
  bad[50] = 0x22;
  bad[51] = 0x11;
  memset(&ctx, 0, sizeof ctx);
  expect_refused("struct object id", 0, restore_any, &ctx, bad, nframe, golden,
                 ngolden);
  CHECK(ctx.saw == 0, "struct restorer not called");
  free(bad);
  free(golden);
}

/* Last byte is not NUL. C++ 1.4.0 returns the read failure and does not
 * restore; the question stays answered. */
static void expect_unterminated(const uint8_t *frame, size_t nframe) {
  uint8_t *bad, *golden = NULL;
  size_t ngolden = 0;
  restore_ctx_t ctx;
  buf_t b;
  capnp_rpc_conn_t *c;
  CHECK(nframe > 51, "unterminated frame");
  CHECK(read_file("rpc-restore-unterminated.bin", &golden, &ngolden) == 0,
        "unterminated golden");
  bad = (uint8_t *)malloc(nframe);
  if (bad == NULL || golden == NULL) {
    free(golden);
    free(bad);
    return;
  }
  memcpy(bad, frame, nframe);
  bad[51] = 0x58;
  memset(&ctx, 0, sizeof ctx);
  c = open_vat(&b, 0, restore_any, &ctx);
  if (c != NULL) {
    CHECK(capnp_rpc_handle(c, bad, nframe) == 0, "unterminated handle");
    CHECK(ctx.saw == 0, "unterminated restorer not called");
    CHECK(b.n == ngolden && memcmp(b.data, golden, ngolden) == 0,
          "unterminated bytes");
    b.n = 0;
    CHECK(capnp_rpc_handle(c, frame, nframe) != 0, "unterminated kept question");
    CHECK(ctx.saw == 0, "kept question did not restore");
    close_vat(c, &b);
  }
  free(bad);
  free(golden);
}

static int id_is_empty(const capnp_ptr_t *p) {
  const uint8_t *b;
  if (p == NULL || p->kind != CAPNP_PK_LIST || p->esize != CAPNP_SZ_BYTE ||
      p->count != 1 || p->msg == NULL || p->seg >= p->msg->nsegs)
    return 0;
  b = p->msg->segs[p->seg].data + p->word * 8;
  return b[0] == 0;
}

static capnp_rpc_capability_t restore_empty(void *v, const capnp_ptr_t *object_id) {
  restore_ctx_t *ctx = v;
  capnp_rpc_capability_t cap;
  memset(&cap, 0, sizeof cap);
  ctx->saw++;
  ctx->is_box = id_is_empty(object_id);
  if (!ctx->is_box)
    return cap;
  cap.server = &g_box;
  cap.dispatch = box_get;
  return cap;
}

/* No object id, and a null one, with a restorer and no bootstrap.
 * C++ calls restore("") and a returned cap is the hosted results Return. */
static void expect_default_id(const uint8_t *hosted, size_t nhosted) {
  static const uint16_t pointers[] = {1, 0};
  size_t i;
  for (i = 0; i < 2; i++) {
    buf_t b;
    restore_ctx_t ctx;
    capnp_rpc_conn_t *c;
    capnp_builder_t builder;
    capnp_bptr_t root, msg, slot, boot;
    uint8_t *frame = NULL;
    size_t n = 0;
    char what[32];
    snprintf(what, sizeof what, "default id pwords %u", (unsigned)pointers[i]);
    memset(&ctx, 0, sizeof ctx);
    capnp_builder_init(&builder);
    CHECK(capnp_builder_root(&builder, &root) == CAPNP_OK &&
              capnp_builder_struct(&root, 1, 1, &msg) == CAPNP_OK &&
              capnp_builder_set_u16(&msg, 0, CAPNP_RPC_MSG_BOOTSTRAP) == CAPNP_OK &&
              capnp_builder_slot(&msg, 1, 0, &slot) == CAPNP_OK &&
              capnp_builder_struct(&slot, 1, pointers[i], &boot) == CAPNP_OK &&
              capnp_builder_set_u32(&boot, 0, 0) == CAPNP_OK &&
              capnp_builder_serialize(&builder, &frame, &n) == CAPNP_OK,
          what);
    capnp_builder_free(&builder);
    c = open_vat(&b, 0, restore_empty, &ctx);
    if (c != NULL && frame != NULL) {
      CHECK(capnp_rpc_handle(c, frame, n) == 0, what);
      CHECK(ctx.saw == 1, what);
      CHECK(ctx.is_box == 1, what);
      CHECK(b.n == nhosted, what);
      if (b.n == nhosted && memcmp(b.data, hosted, nhosted) != 0) {
        fprintf(stderr, "FAIL %s: reply differs\n", what);
        g_failures++;
      }
    }
    free(frame);
    if (c != NULL)
      close_vat(c, &b);
  }
}

int main(void) {
  uint8_t *frame = NULL, *golden = NULL, *hosted = NULL;
  size_t nframe = 0, ngolden = 0, nhosted = 0;
  restore_ctx_t ctx;
  CHECK(read_file("rpc-bootstrap-named.bin", &frame, &nframe) == 0, "frame");
  CHECK(read_file("rpc-named-export-refused.bin", &golden, &ngolden) == 0,
        "golden");
  CHECK(read_file("rpc-restore-hosted.bin", &hosted, &nhosted) == 0, "hosted");
  if (frame != NULL && golden != NULL) {
    expect_refused("bootstrap, no restorer", 1, NULL, NULL, frame, nframe, golden,
                   ngolden);
    expect_refused("no bootstrap, no restorer", 0, NULL, NULL, frame, nframe,
                   golden, ngolden);
    expect_refused("restorer declines", 1, restore_decline, NULL, frame, nframe,
                   golden, ngolden);
    expect_restored(frame, nframe);
    expect_plain_bootstrap();
    memset(&ctx, 0, sizeof ctx);
    if (hosted != NULL)
      expect_refused("named restore bytes", 1, restore_box, &ctx, frame, nframe,
                     hosted, nhosted);
    expect_typed(frame, nframe, CAPNP_RPC_EXCEPTION_UNIMPLEMENTED, "no such name",
                 "rpc-restore-unimplemented.bin");
    expect_typed(frame, nframe, CAPNP_RPC_EXCEPTION_DISCONNECTED, "peer gone",
                 "rpc-restore-disconnected.bin");
    expect_typed(frame, nframe, CAPNP_RPC_EXCEPTION_OVERLOADED, "busy",
                 "rpc-restore-overloaded.bin");
    expect_oob(frame, nframe);
    expect_schema(frame, nframe);
    expect_unterminated(frame, nframe);
    if (hosted != NULL)
      expect_default_id(hosted, nhosted);
  }
  free(frame);
  free(golden);
  free(hosted);
  if (g_failures) {
    fprintf(stderr, "%d rpc restorer checks failed\n", g_failures);
    return 1;
  }
  printf("ok rpc_restorer\n");
  return 0;
}
