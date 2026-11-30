/* Return and stream frames checked against Cap'n Proto C++ 1.4.0.
 *
 * The Call builder does not set noPromisePipelining. Generated C++ sets
 * that bit when the result has no capabilities, so byte 48 of a Call is
 * 0 here and 2 in the C++ frame. Question ids are not recycled, so a
 * Call that follows a finished bootstrap carries the next id; the
 * comparison accepts that word and requires every other byte to match.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_rpc.h>

#include "harness.h"

#define BOX_IFACE 0xba31950ab3c58aa9ULL
#define MAXF 8

typedef struct {
  uint8_t *data[MAXF];
  size_t len[MAXF];
  int n;
} box_t;

static int on_send(void *ctx, const uint8_t *d, size_t n)
{
  box_t *b = (box_t *)ctx;
  if (b->n >= MAXF)
    return 0;
  b->data[b->n] = (uint8_t *)malloc(n);
  if (b->data[b->n] == NULL)
    return CAPNP_ERR_ALLOC;
  memcpy(b->data[b->n], d, n);
  b->len[b->n++] = n;
  return 0;
}

static void box_reset(box_t *b)
{
  int i;
  for (i = 0; i < b->n; i++)
    free(b->data[i]);
  b->n = 0;
}

static uint8_t *load_frame(const char *name, size_t *len)
{
  const char *src = getenv("CAPNP_JANET_SOURCE_ROOT");
  char path[1024];
  FILE *f;
  long sz;
  uint8_t *buf;
  if (!src || !src[0])
    src = ".";
  snprintf(path, sizeof path, "%s/test/fixtures/%s", src, name);
  f = fopen(path, "rb");
  CHECK(f != NULL, name);
  if (!f)
    return NULL;
  if (fseek(f, 0, SEEK_END) || (sz = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
    fclose(f);
    CHECK(0, "golden frame seeks");
    return NULL;
  }
  buf = (uint8_t *)malloc((size_t)sz);
  if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    CHECK(0, "golden frame reads");
    return NULL;
  }
  fclose(f);
  *len = (size_t)sz;
  return buf;
}

static int same_bytes(const uint8_t *a, size_t an, const uint8_t *b, size_t bn)
{
  return an == bn && memcmp(a, b, an) == 0;
}

/* `qid` is the question id this library assigned. Byte 48 is the schema hint. */
static int same_call(const uint8_t *got, size_t glen, const uint8_t *want,
                     size_t wlen, uint32_t qid)
{
  size_t i;
  if (glen != wlen || glen < 49 || want[48] != 2)
    return 0;
  for (i = 0; i < glen; i++) {
    if (i >= 32 && i < 36) {
      if (got[i] != (uint8_t)(qid >> (8 * (i - 32))))
        return 0;
      continue;
    }
    if (i == 48) {
      if (got[i] != 0)
        return 0;
      continue;
    }
    if (got[i] != want[i])
      return 0;
  }
  return 1;
}

static void feed_hosted(capnp_rpc_conn_t *c, uint32_t q, uint16_t tag, uint32_t id)
{
  capnp_builder_t b;
  capnp_bptr_t root, msg, slot, ret, payload, desc;
  uint8_t *flat = NULL;
  size_t len = 0;
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK &&
            capnp_builder_struct(&root, 1, 1, &msg) == CAPNP_OK &&
            capnp_builder_set_u16(&msg, 0, CAPNP_RPC_MSG_RETURN) == CAPNP_OK &&
            capnp_builder_slot(&msg, 1, 0, &slot) == CAPNP_OK &&
            capnp_builder_struct(&slot, 2, 1, &ret) == CAPNP_OK &&
            capnp_builder_set_u32(&ret, 0, q) == CAPNP_OK &&
            capnp_builder_slot(&ret, 2, 0, &slot) == CAPNP_OK &&
            capnp_builder_struct(&slot, 0, 2, &payload) == CAPNP_OK &&
            capnp_builder_set_cap(&payload, 0, 0, 0) == CAPNP_OK &&
            capnp_builder_set_list_struct(&payload, 0, 1, 1, 1, 1, &desc) ==
                CAPNP_OK &&
            capnp_builder_set_u16(&desc, 0, tag) == CAPNP_OK &&
            capnp_builder_set_u32(&desc, 4, id) == CAPNP_OK &&
            capnp_builder_serialize(&b, &flat, &len) == CAPNP_OK,
        "hosted return built");
  if (flat)
    CHECK(capnp_rpc_handle(c, flat, len) == CAPNP_OK, "hosted return handled");
  free(flat);
  capnp_builder_free(&b);
}

static void check_hosted(uint16_t tag, uint32_t id, int kind, const char *msg)
{
  capnp_rpc_conn_t conn;
  box_t box;
  capnp_rpc_cap_ref_t ref;
  uint32_t q;
  memset(&conn, 0, sizeof conn);
  memset(&box, 0, sizeof box);
  capnp_rpc_init(&conn, on_send, &box);
  q = capnp_rpc_send_bootstrap(&conn);
  box_reset(&box);
  feed_hosted(&conn, q, tag, id);
  memset(&ref, 0, sizeof ref);
  CHECK(capnp_rpc_answer_cap(&conn, q, 0, &ref) == 0, msg);
  CHECK(ref.kind == kind && ref.id == id, msg);
  capnp_rpc_free(&conn);
  box_reset(&box);
}

static void check_vine(void)
{
  capnp_rpc_conn_t conn;
  box_t box;
  capnp_rpc_cap_ref_t ref;
  uint8_t *ret = NULL, *fin = NULL, *call = NULL, *rel = NULL;
  size_t ret_n = 0, fin_n = 0, call_n = 0, rel_n = 0;
  uint32_t q, getq;
  memset(&conn, 0, sizeof conn);
  memset(&box, 0, sizeof box);
  capnp_rpc_init(&conn, on_send, &box);
  q = capnp_rpc_send_bootstrap(&conn);
  CHECK(q == 0, "bootstrap question");
  box_reset(&box);
  ret = load_frame("rpc-cpp14-return.bin", &ret_n);
  if (ret)
    CHECK(capnp_rpc_handle(&conn, ret, ret_n) == CAPNP_OK, "vine return handled");
  CHECK(capnp_rpc_pending_introductions(&conn, NULL, 0) == 0,
        "null third-party id records nothing");
  memset(&ref, 0, sizeof ref);
  CHECK(capnp_rpc_answer_cap(&conn, q, 0, &ref) == 0, "vine descriptor");
  CHECK(ref.kind == CAPNP_RPC_CAP_IMPORT && ref.id == 4, "vine is import 4");
  CHECK(capnp_rpc_answer_cap_id(&conn, q) == 4, "content cap is the vine");
  CHECK(capnp_rpc_send_finish(&conn, q) == CAPNP_OK, "finish bootstrap");
  getq = capnp_rpc_send_call(&conn, 4, BOX_IFACE, 0, 0, 0, NULL, NULL);
  CHECK(getq != (uint32_t)-1, "get sent");
  CHECK(capnp_rpc_send_release(&conn, 4, 1) == CAPNP_OK, "release vine");
  fin = load_frame("rpc-cpp14-finish.bin", &fin_n);
  call = load_frame("rpc-cpp14-get-call.bin", &call_n);
  rel = load_frame("rpc-cpp14-release.bin", &rel_n);
  CHECK(box.n == 3, "finish, call, release");
  if (box.n == 3 && fin && call && rel) {
    CHECK(same_bytes(box.data[0], box.len[0], fin, fin_n), "finish bytes");
    CHECK(same_call(box.data[1], box.len[1], call, call_n, getq), "get call bytes");
    CHECK(same_bytes(box.data[2], box.len[2], rel, rel_n), "release bytes");
  }
  free(ret);
  free(fin);
  free(call);
  free(rel);
  capnp_rpc_free(&conn);
  box_reset(&box);
}

int main(void)
{
  check_hosted(1, 9, CAPNP_RPC_CAP_IMPORT, "senderHosted");
  check_hosted(2, 11, CAPNP_RPC_CAP_IMPORT, "senderPromise");
  check_hosted(3, 6, CAPNP_RPC_CAP_EXPORT, "receiverHosted");
  check_vine();
  return harness_finish();
}
