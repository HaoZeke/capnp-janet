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

static int fill_n(void *ctx, const capnp_bptr_t *params)
{
  return capnp_builder_set_u32(params, 0, *(const uint32_t *)ctx);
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

static void answer_ok(capnp_rpc_conn_t *c, uint32_t q)
{
  capnp_builder_t b;
  capnp_bptr_t root, msg, slot, ret;
  uint8_t *flat = NULL;
  size_t len = 0;
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK &&
            capnp_builder_struct(&root, 1, 1, &msg) == CAPNP_OK &&
            capnp_builder_set_u16(&msg, 0, CAPNP_RPC_MSG_RETURN) == CAPNP_OK &&
            capnp_builder_slot(&msg, 1, 0, &slot) == CAPNP_OK &&
            capnp_builder_struct(&slot, 2, 1, &ret) == CAPNP_OK &&
            capnp_builder_set_u32(&ret, 0, q) == CAPNP_OK &&
            capnp_builder_set_u16(&ret, 6, 0) == CAPNP_OK &&
            capnp_builder_serialize(&b, &flat, &len) == CAPNP_OK &&
            capnp_rpc_handle(c, flat, len) == CAPNP_OK &&
            capnp_rpc_is_answered(c, q),
        "stream return");
  free(flat);
  capnp_builder_free(&b);
}

static int push_one(capnp_rpc_conn_t *c, capnp_rpc_stream_t *s, uint32_t n,
                    uint32_t *qid)
{
  int rc = capnp_rpc_stream_send(c, s, 4, BOX_IFACE, 1, 1, 0, fill_n, &n);
  if (rc == CAPNP_OK && s->nout > 0)
    *qid = s->qids[s->nout - 1];
  return rc;
}

static void check_stream(void)
{
  capnp_rpc_conn_t conn;
  capnp_rpc_stream_t stream;
  box_t box;
  uint8_t *frames[3] = {NULL, NULL, NULL};
  size_t flen[3] = {0, 0, 0};
  uint32_t qid[3], n;
  int i;
  const char *names[3] = {
      "rpc-cpp14-push-0.bin", "rpc-cpp14-push-1.bin", "rpc-cpp14-push-2.bin"};
  memset(&conn, 0, sizeof conn);
  memset(&box, 0, sizeof box);
  capnp_rpc_init(&conn, on_send, &box);

  capnp_rpc_stream_init(&stream, 65536);
  CHECK(stream.window == 65536, "default-sized window is bytes");
  for (i = 0; i < 3; i++) {
    n = (uint32_t)(i + 1);
    CHECK(push_one(&conn, &stream, n, &qid[i]) == CAPNP_OK, "push inside the window");
    frames[i] = load_frame(names[i], &flen[i]);
  }
  CHECK(stream.nout == 3 && stream.failed == 0, "three pushes stay outstanding");
  CHECK(box.n == 3, "no finish before a return");
  for (i = 0; i < 3 && box.n == 3; i++)
    if (frames[i])
      CHECK(same_call(box.data[i], box.len[i], frames[i], flen[i], qid[i]),
            "push bytes");
  for (i = 0; i < 3; i++)
    free(frames[i]);
  capnp_rpc_free(&conn);
  box_reset(&box);

  memset(&conn, 0, sizeof conn);
  memset(&box, 0, sizeof box);
  capnp_rpc_init(&conn, on_send, &box);
  capnp_rpc_stream_init(&stream, 1);
  n = 1;
  CHECK(push_one(&conn, &stream, n, &qid[0]) == CAPNP_OK, "first push");
  n = 2;
  CHECK(push_one(&conn, &stream, n, &qid[1]) == CAPNP_OK, "second push still fits");
  CHECK(stream.failed == 0 && stream.nout == 2, "one-byte window holds two");
  CHECK(box.n == 2, "unanswered calls are not finished");
  n = 3;
  CHECK(capnp_rpc_stream_send(&conn, &stream, 4, BOX_IFACE, 1, 1, 0, fill_n, &n) ==
            CAPNP_ERR_ARG,
        "third push waits");
  CHECK(stream.failed == 0 && stream.nout == 2 && box.n == 2,
        "a full window does not finish or fail the stream");
  capnp_rpc_free(&conn);
  box_reset(&box);

  /* 112 is one push body. 120 is that body plus framing, and must still
   * accept a third push: the window counts segment bytes, and the first
   * message extends the ready range by the largest body seen. */
  memset(&conn, 0, sizeof conn);
  memset(&box, 0, sizeof box);
  capnp_rpc_init(&conn, on_send, &box);
  capnp_rpc_stream_init(&stream, 120);
  for (i = 0; i < 3; i++) {
    n = (uint32_t)(i + 1);
    CHECK(push_one(&conn, &stream, n, &qid[i]) == CAPNP_OK,
          "120-byte window accepts three");
  }
  capnp_rpc_free(&conn);
  box_reset(&box);
  memset(&conn, 0, sizeof conn);
  memset(&box, 0, sizeof box);
  capnp_rpc_init(&conn, on_send, &box);
  capnp_rpc_stream_init(&stream, 112);
  n = 1;
  CHECK(push_one(&conn, &stream, n, &qid[0]) == CAPNP_OK, "112 first");
  n = 2;
  CHECK(push_one(&conn, &stream, n, &qid[1]) == CAPNP_OK, "112 second");
  n = 3;
  CHECK(capnp_rpc_stream_send(&conn, &stream, 4, BOX_IFACE, 1, 1, 0, fill_n, &n) ==
            CAPNP_ERR_ARG,
        "112-byte window blocks the third");
  CHECK(stream.failed == 0 && box.n == 2, "112-byte window sends no finish");
  capnp_rpc_free(&conn);
  box_reset(&box);

  /* A larger body stays the max after it is answered, so later small
   * calls still fit under inFlight <= maxMessageSize. */
  memset(&conn, 0, sizeof conn);
  memset(&box, 0, sizeof box);
  capnp_rpc_init(&conn, on_send, &box);
  capnp_rpc_stream_init(&stream, 1);
  n = 1;
  CHECK(capnp_rpc_stream_send(&conn, &stream, 4, BOX_IFACE, 1, 25, 0, fill_n, &n) ==
                CAPNP_OK &&
            stream.nout == 1,
        "large push");
  answer_ok(&conn, stream.qids[0]);
  for (i = 0; i < 3; i++) {
    n = (uint32_t)(i + 1);
    CHECK(push_one(&conn, &stream, n, &qid[0]) == CAPNP_OK,
          "max message size survives the answer");
  }
  n = 4;
  CHECK(capnp_rpc_stream_send(&conn, &stream, 4, BOX_IFACE, 1, 1, 0, fill_n, &n) ==
            CAPNP_ERR_ARG,
        "small pushes still stop at the surviving max");
  CHECK(stream.failed == 0, "blocking on the window is not a failure");
  capnp_rpc_free(&conn);
  box_reset(&box);
}

int main(void)
{
  check_hosted(1, 9, CAPNP_RPC_CAP_IMPORT, "senderHosted");
  check_hosted(2, 11, CAPNP_RPC_CAP_IMPORT, "senderPromise");
  check_hosted(3, 6, CAPNP_RPC_CAP_EXPORT, "receiverHosted");
  check_vine();
  check_stream();
  return harness_finish();
}
