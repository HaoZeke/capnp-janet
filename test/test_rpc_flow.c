/* SPDX-License-Identifier: MIT */
/* capnp_rpc_set_flow_limit against RpcSystem::setFlowLimit of C++ 1.6.1.
 *
 * Each script is a run of framed messages written to a socket ahead of
 * time. A Bootstrap after each call shows whether the vat read on: its
 * Return comes out only while the calls not yet returned stay within
 * the limit. The expected lines are what interop/flow_peer prints for
 * the same frames and limits.
 *
 *   test_rpc_flow                         check every case below
 *   test_rpc_flow frames <script> <file>  write a script's frames
 *   test_rpc_flow run <limit> <file>      print what this vat sends
 */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_pointer.h>
#include <capnp-janet/capnp_rpc.h>
#include <capnp-janet/capnp_transport.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define ADDER_IFACE 0xea01e10cbc414411ull

typedef struct {
  uint8_t *data;
  size_t n;
  size_t cap;
} buf_t;

static int buf_add(buf_t *b, const uint8_t *data, size_t len) {
  if (b->n + len > b->cap) {
    size_t ncap = b->cap ? b->cap * 2 : 1024;
    uint8_t *p;
    while (ncap < b->n + len)
      ncap *= 2;
    p = (uint8_t *)realloc(b->data, ncap);
    if (!p)
      return -1;
    b->data = p;
    b->cap = ncap;
  }
  memcpy(b->data + b->n, data, len);
  b->n += len;
  return 0;
}

static int begin(capnp_builder_t *b, uint16_t tag, uint16_t dw, uint16_t pw,
                 capnp_bptr_t *body) {
  capnp_bptr_t root, msg, slot;
  return capnp_builder_root(b, &root) ||
         capnp_builder_struct(&root, 1, 1, &msg) ||
         capnp_builder_set_u16(&msg, 0, tag) ||
         capnp_builder_slot(&msg, 1, 0, &slot) ||
         capnp_builder_struct(&slot, dw, pw, body);
}

static int emit(capnp_builder_t *b, buf_t *out) {
  uint8_t *flat = NULL;
  size_t len = 0;
  int rc = capnp_builder_serialize(b, &flat, &len);
  if (rc == CAPNP_OK)
    rc = buf_add(out, flat, len);
  free(flat);
  capnp_builder_free(b);
  return rc;
}

static int put_bootstrap(buf_t *out, uint32_t qid) {
  capnp_builder_t b;
  capnp_bptr_t boot;
  capnp_builder_init(&b);
  if (begin(&b, CAPNP_RPC_MSG_BOOTSTRAP, 1, 1, &boot) ||
      capnp_builder_set_u32(&boot, 0, qid)) {
    capnp_builder_free(&b);
    return -1;
  }
  return emit(&b, out);
}

static int put_finish(buf_t *out, uint32_t qid) {
  capnp_builder_t b;
  capnp_bptr_t fin;
  capnp_builder_init(&b);
  if (begin(&b, CAPNP_RPC_MSG_FINISH, 1, 0, &fin) ||
      capnp_builder_set_u32(&fin, 0, qid)) {
    capnp_builder_free(&b);
    return -1;
  }
  return emit(&b, out);
}

/* A Return for `qid` that takes the results of this vat's answer `from`. */
static int put_take(buf_t *out, uint32_t qid, uint32_t from) {
  capnp_builder_t b;
  capnp_bptr_t ret;
  capnp_builder_init(&b);
  if (begin(&b, CAPNP_RPC_MSG_RETURN, 2, 1, &ret) ||
      capnp_builder_set_u32(&ret, 0, qid) ||
      capnp_builder_set_u16(&ret, 6, 4) ||
      capnp_builder_set_u32(&ret, 8, from)) {
    capnp_builder_free(&b);
    return -1;
  }
  return emit(&b, out);
}

enum { CALL_PLAIN, CALL_QUIET, CALL_YOURSELF };

/* add(a, b) on the bootstrap capability, export 0 on both vats, with
 * `pad` more data words in the params. */
static int put_call(buf_t *out, uint32_t qid, int how, uint16_t pad) {
  capnp_builder_t b;
  capnp_bptr_t call, slot, target, payload, params;
  capnp_builder_init(&b);
  if (begin(&b, CAPNP_RPC_MSG_CALL, 3, 3, &call) ||
      capnp_builder_set_u32(&call, 0, qid) ||
      capnp_builder_set_u16(&call, 4, 0) ||
      capnp_builder_set_u64(&call, 8, ADDER_IFACE) ||
      (how == CALL_YOURSELF && capnp_builder_set_u16(&call, 6, 1)) ||
      (how == CALL_QUIET && capnp_builder_set_bool(&call, 130, 1)) ||
      capnp_builder_slot(&call, 3, 0, &slot) ||
      capnp_builder_struct(&slot, 1, 1, &target) ||
      capnp_builder_set_u32(&target, 0, 0) ||
      capnp_builder_slot(&call, 3, 1, &slot) ||
      capnp_builder_struct(&slot, 0, 2, &payload) ||
      capnp_builder_slot(&payload, 0, 0, &slot) ||
      capnp_builder_struct(&slot, (uint16_t)(2 + pad), 0, &params) ||
      capnp_builder_set_u64(&params, 0, 20) ||
      capnp_builder_set_u64(&params, 8, 22)) {
    capnp_builder_free(&b);
    return -1;
  }
  return emit(&b, out);
}

static int script(const char *name, buf_t *out, int *nframes) {
  uint32_t i;
  int rc = 0, how;
  *nframes = 0;
  if (strcmp(name, "quiet") == 0 || strcmp(name, "yourself") == 0) {
    how = name[0] == 'q' ? CALL_QUIET : CALL_YOURSELF;
    rc |= put_bootstrap(out, 0);
    for (i = 1; i <= 4; i++) {
      rc |= put_call(out, i, how, (uint16_t)i);
      rc |= put_bootstrap(out, 100 + i);
    }
    *nframes = 9;
  } else if (strcmp(name, "finish") == 0) {
    rc |= put_bootstrap(out, 0);
    rc |= put_call(out, 1, CALL_QUIET, 0);
    rc |= put_finish(out, 1);
    rc |= put_bootstrap(out, 101);
    rc |= put_call(out, 2, CALL_YOURSELF, 0);
    rc |= put_bootstrap(out, 102);
    rc |= put_finish(out, 2);
    rc |= put_bootstrap(out, 103);
    rc |= put_call(out, 3, CALL_QUIET, 0);
    rc |= put_call(out, 4, CALL_QUIET, 0);
    rc |= put_bootstrap(out, 104);
    *nframes = 11;
  } else if (strcmp(name, "mixed") == 0) {
    rc |= put_bootstrap(out, 0);
    rc |= put_call(out, 1, CALL_QUIET, 0);
    rc |= put_bootstrap(out, 101);
    rc |= put_call(out, 2, CALL_PLAIN, 0);
    rc |= put_bootstrap(out, 102);
    rc |= put_call(out, 3, CALL_PLAIN, 10);
    rc |= put_bootstrap(out, 103);
    rc |= put_finish(out, 1);
    rc |= put_bootstrap(out, 104);
    *nframes = 9;
  } else if (strcmp(name, "plain") == 0) {
    rc |= put_bootstrap(out, 0);
    for (i = 1; i <= 3; i++) {
      rc |= put_call(out, i, CALL_PLAIN, 40);
      rc |= put_bootstrap(out, 100 + i);
    }
    *nframes = 7;
  } else {
    return -1;
  }
  return rc ? -1 : 0;
}

/* --- this vat, serving Adder ---------------------------------------- */

static int adder(void *server, uint64_t interface_id, uint16_t method_id,
                 const capnp_ptr_t *params, const capnp_bptr_t *results) {
  capnp_bptr_t body;
  (void)server;
  if (interface_id != ADDER_IFACE || method_id != 0)
    return 1;
  if (capnp_builder_struct(results, 1, 0, &body))
    return 1;
  return capnp_builder_set_u64(&body, 0,
                               capnp_get_u64(params, 0, 0) +
                                   capnp_get_u64(params, 8, 0));
}

static int g_server;

static int note_sent(void *ctx, const uint8_t *data, size_t len) {
  buf_t *lines = ctx;
  capnp_message_t m = {0};
  capnp_ptr_t root, body;
  char line[64];
  uint16_t which;
  if (capnp_message_from_flat(&m, data, len) != CAPNP_OK ||
      capnp_root(&m, &root) != CAPNP_OK) {
    capnp_message_free(&m);
    return -1;
  }
  which = capnp_get_u16(&root, 0, 0);
  if (capnp_getp(&root, 0, &body) != CAPNP_OK)
    memset(&body, 0, sizeof body);
  if (which == CAPNP_RPC_MSG_RETURN)
    snprintf(line, sizeof line, "return %u %u\n",
             (unsigned)capnp_get_u32(&body, 0, 0),
             (unsigned)capnp_get_u16(&body, 6, 0));
  else if (which == CAPNP_RPC_MSG_ABORT)
    snprintf(line, sizeof line, "abort\n");
  else
    snprintf(line, sizeof line, "message %u\n", (unsigned)which);
  capnp_message_free(&m);
  return buf_add(lines, (const uint8_t *)line, strlen(line));
}

/* Writes the frames to a socket and lets the vat read them, one
 * capnp_rpc_recv_fd per frame, until it reports the flow limit. The
 * lines the vat sent end up in `lines`, NUL-terminated. */
static int run(const buf_t *frames, int nframes, size_t limit, buf_t *lines) {
  capnp_rpc_conn_t *c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
  int sv[2], i, rc = 0;
  if (c == NULL || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
    free(c);
    return -1;
  }
  capnp_rpc_init(c, note_sent, lines);
  capnp_rpc_set_bootstrap(c, &g_server, adder);
  if (capnp_rpc_set_flow_limit(c, limit) != CAPNP_OK ||
      capnp_write_all(sv[1], frames->data, frames->n) != CAPNP_OK)
    rc = -1;
  for (i = 0; rc == 0 && i < nframes; i++) {
    int r = capnp_rpc_recv_fd(c, sv[0]);
    if (r == CAPNP_ERR_FLOW) {
      if (capnp_rpc_flow_check(c) != CAPNP_ERR_FLOW)
        rc = -1;
      break;
    }
    if (r != CAPNP_OK)
      rc = -1;
  }
  capnp_rpc_free(c);
  free(c);
  close(sv[0]);
  close(sv[1]);
  if (buf_add(lines, (const uint8_t *)"", 1) != 0)
    return -1;
  return rc;
}

/* --- recorded from interop/flow_peer --------------------------------- */

typedef struct {
  const char *script;
  size_t limit;
  const char *want;
} flow_case_t;

#include "rpc_flow_expected.h"

static int check_all(void) {
  size_t k;
  for (k = 0; k < sizeof flow_cases / sizeof flow_cases[0]; k++) {
    const flow_case_t *fc = &flow_cases[k];
    buf_t frames = {0}, lines = {0};
    int nframes;
    char what[96];
    snprintf(what, sizeof what, "%s at limit %zu", fc->script, fc->limit);
    if (script(fc->script, &frames, &nframes) != 0 ||
        run(&frames, nframes, fc->limit, &lines) != 0) {
      CHECK(0, what);
    } else if (strcmp((const char *)lines.data, fc->want) != 0) {
      fprintf(stderr, "%s:\n got:\n%s want:\n%s", what,
              (const char *)lines.data, fc->want);
      CHECK(0, what);
    }
    free(frames.data);
    free(lines.data);
  }
  return g_failures;
}

/* --- frames handed to capnp_rpc_handle -------------------------------- */

/* Hand the frame in `b` to the vat and empty `b`. */
static int fed(capnp_rpc_conn_t *c, buf_t *b, int built) {
  int rc = built == 0 ? capnp_rpc_handle(c, b->data, b->n) : -1;
  free(b->data);
  memset(b, 0, sizeof *b);
  return rc;
}

/* A caller of capnp_rpc_handle can pass on a Finish, or a Return that
 * takes redirected results, while the limit holds reading back. Once
 * that lowers the count below the limit the next check reads again, as
 * rpc.c++ fulfils its flowWaiter when a call's words go. */
static void check_resume(void) {
  static const char *const what[] = {
      "check after a Finish of a held answer",
      "check after a Return takes a held answer",
      "check after a Return takes a held answer for a finished question"};
  int how;
  for (how = 0; how < 3; how++) {
    capnp_rpc_conn_t *c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
    buf_t lines = {0}, f = {0};
    uint32_t q = 0;
    if (c == NULL) {
      CHECK(0, what[how]);
      continue;
    }
    capnp_rpc_init(c, note_sent, &lines);
    capnp_rpc_set_bootstrap(c, &g_server, adder);
    CHECK(capnp_rpc_set_flow_limit(c, 10) == CAPNP_OK, what[how]);
    if (how > 0)
      q = capnp_rpc_send_call(c, 0, ADDER_IFACE, 0, 0, 0, NULL, NULL);
    if (how == 2)
      CHECK(capnp_rpc_send_finish(c, q) == CAPNP_OK, what[how]);
    CHECK(fed(c, &f, put_bootstrap(&f, 0)) == CAPNP_OK, what[how]);
    CHECK(fed(c, &f, put_call(&f, 1, CALL_YOURSELF, 0)) == CAPNP_OK,
          what[how]);
    CHECK(capnp_rpc_flow_check(c) == CAPNP_ERR_FLOW, what[how]);
    CHECK(fed(c, &f, how == 0 ? put_finish(&f, 1) : put_take(&f, q, 1)) ==
              CAPNP_OK,
          what[how]);
    CHECK(capnp_rpc_flow_check(c) == CAPNP_OK, what[how]);
    capnp_rpc_free(c);
    free(c);
    free(lines.data);
  }
}

/* --- handlers that read while they run --------------------------------- */

/* Serves add, and first reads 1 more frame on the connection, so the next
 * Call runs inside this one, up to `depth_max` calls deep and for `reads`
 * frames in all. */
typedef struct {
  capnp_rpc_conn_t *c;
  int fd;
  size_t set_limit;
  int depth;
  int depth_max;
  int reads;
  int got[8];
} nest_t;

static int nest_serve(void *server, uint64_t interface_id, uint16_t method_id,
                      const capnp_ptr_t *params, const capnp_bptr_t *results) {
  nest_t *n = (nest_t *)server;
  int d = n->depth++;
  if (n->set_limit != SIZE_MAX) {
    capnp_rpc_set_flow_limit(n->c, n->set_limit);
    n->set_limit = SIZE_MAX;
  }
  if (d + 1 < n->depth_max && n->reads > 0) {
    n->reads--;
    n->got[d] = capnp_rpc_recv_fd(n->c, n->fd);
  }
  n->depth--;
  return adder(server, interface_id, method_id, params, results);
}

typedef struct {
  size_t limit;     /* set before the calls, SIZE_MAX for none */
  size_t in_call;   /* set by the outer handler, SIZE_MAX for none */
  int depth_max;
  const char *want; /* what each nested read returned, outer first */
} nest_case_t;

/* rpc.c++ counts a call until it returns, so each read inside a handler
 * sees the words of every call still running, as many levels deep as
 * there are, whether the limit was set before the call or inside it. */
static void check_nested(void) {
  buf_t call = {0};
  size_t w;
  size_t k;
  if (put_call(&call, 1, CALL_PLAIN, 0) != 0) {
    CHECK(0, "nested call frame");
    return;
  }
  /* 1 segment, so the words after the 8-byte header are the call's. */
  w = (call.n - 8) / 8;
  free(call.data);
  {
    const nest_case_t cases[] = {
        {SIZE_MAX, SIZE_MAX, 4, "ok ok ok"},
        {3 * w, SIZE_MAX, 4, "ok ok ok"},
        {3 * w - 1, SIZE_MAX, 4, "ok ok flow"},
        {w, SIZE_MAX, 4, "ok flow"},
        {w - 1, SIZE_MAX, 4, "flow"},
        {SIZE_MAX, w - 1, 2, "flow"},
        {SIZE_MAX, w, 3, "ok flow"},
    };
    for (k = 0; k < sizeof cases / sizeof cases[0]; k++) {
      const nest_case_t *nc = &cases[k];
      capnp_rpc_conn_t *c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
      buf_t frames = {0}, lines = {0};
      nest_t n;
      char what[96], got[64];
      size_t at = 0;
      int sv[2], i, rc = 0;
      snprintf(what, sizeof what, "nested reads, case %zu", k);
      if (c == NULL || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        free(c);
        CHECK(0, what);
        continue;
      }
      rc |= put_bootstrap(&frames, 0);
      for (i = 1; i <= 4; i++)
        rc |= put_call(&frames, (uint32_t)i, CALL_PLAIN, 0);
      memset(&n, 0, sizeof n);
      n.c = c;
      n.fd = sv[0];
      n.set_limit = nc->in_call;
      n.depth_max = nc->depth_max;
      n.reads = nc->depth_max;
      for (i = 0; i < 8; i++)
        n.got[i] = -1;
      capnp_rpc_init(c, note_sent, &lines);
      capnp_rpc_set_bootstrap(c, &n, nest_serve);
      if (nc->limit != SIZE_MAX)
        rc |= capnp_rpc_set_flow_limit(c, nc->limit);
      rc |= capnp_write_all(sv[1], frames.data, frames.n);
      rc |= capnp_rpc_recv_fd(c, sv[0]);
      rc |= capnp_rpc_recv_fd(c, sv[0]);
      got[0] = '\0';
      for (i = 0; i < 8 && n.got[i] != -1; i++)
        at += (size_t)snprintf(got + at, sizeof got - at, "%s%s",
                               i ? " " : "",
                               n.got[i] == CAPNP_OK         ? "ok"
                               : n.got[i] == CAPNP_ERR_FLOW ? "flow"
                                                            : "error");
      if (rc != 0 || strcmp(got, nc->want) != 0) {
        fprintf(stderr, "%s: got \"%s\" want \"%s\" (call %zu words)\n", what,
                got, nc->want, w);
        CHECK(0, what);
      }
      /* Every call has returned, so only the last one still counts, and
       * only at the next check. */
      snprintf(what, sizeof what, "check after nested reads, case %zu", k);
      CHECK(capnp_rpc_set_flow_limit(c, 1) == CAPNP_OK, what);
      CHECK(capnp_rpc_flow_check(c) == CAPNP_OK, what);
      capnp_rpc_free(c);
      free(c);
      close(sv[0]);
      close(sv[1]);
      free(frames.data);
      free(lines.data);
    }
  }
}

/* A Finish that the handler of its own call reads. rpc.c++ lets the call
 * run to its end and then drops its words, with or without the
 * cancellation workaround, and answers a redirected call with
 * resultsSentElsewhere then. The lines are what a C++ 1.6.1 RpcSystem
 * sends for the same order of messages when the call completes after
 * the Finish. */
static void check_finish_running(void) {
  static const struct {
    int how;
    int workaround;
    const char *want;
  } cases[] = {
      {CALL_QUIET, 1, "return 0 0\nreturn 101 0\n"},
      {CALL_QUIET, 0, "return 0 0\nreturn 101 0\n"},
      {CALL_YOURSELF, 1, "return 0 0\nreturn 1 3\nreturn 101 0\n"},
      {CALL_YOURSELF, 0, "return 0 0\nreturn 1 3\nreturn 101 0\n"},
  };
  buf_t call = {0};
  size_t w, k;
  if (put_call(&call, 1, CALL_QUIET, 0) != 0) {
    CHECK(0, "finish while running call frame");
    return;
  }
  w = (call.n - 8) / 8;
  free(call.data);
  for (k = 0; k < 2 * sizeof cases / sizeof cases[0]; k++) {
    size_t limit = k % 2 ? 2 * w - 1 : w;
    int how = cases[k / 2].how;
    capnp_rpc_conn_t *c = (capnp_rpc_conn_t *)calloc(1, sizeof *c);
    buf_t frames = {0}, lines = {0};
    nest_t n;
    char what[96];
    int sv[2], i, rc = 0;
    snprintf(what, sizeof what, "Finish read while its call runs, case %zu",
             k);
    if (c == NULL || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
      free(c);
      CHECK(0, what);
      continue;
    }
    rc |= put_bootstrap(&frames, 0);
    rc |= put_call(&frames, 1, how, 0);
    if (cases[k / 2].workaround) {
      rc |= put_finish(&frames, 1);
    } else {
      capnp_builder_t b;
      capnp_bptr_t fin;
      capnp_builder_init(&b);
      rc |= begin(&b, CAPNP_RPC_MSG_FINISH, 1, 0, &fin) ||
            capnp_builder_set_u32(&fin, 0, 1) ||
            capnp_builder_set_bool(&fin, 33, 1);
      rc |= emit(&b, &frames);
    }
    rc |= put_call(&frames, 2, how, 0);
    rc |= put_bootstrap(&frames, 101);
    memset(&n, 0, sizeof n);
    n.c = c;
    n.fd = sv[0];
    n.set_limit = SIZE_MAX;
    n.depth_max = 2;
    n.reads = 1;
    capnp_rpc_init(c, note_sent, &lines);
    capnp_rpc_set_bootstrap(c, &n, nest_serve);
    rc |= capnp_rpc_set_flow_limit(c, limit);
    rc |= capnp_write_all(sv[1], frames.data, frames.n);
    for (i = 0; rc == 0 && i < 4; i++)
      if (capnp_rpc_recv_fd(c, sv[0]) != CAPNP_OK)
        break;
    rc |= n.got[0] != CAPNP_OK;
    capnp_rpc_free(c);
    free(c);
    close(sv[0]);
    close(sv[1]);
    if (rc != 0 || buf_add(&lines, (const uint8_t *)"", 1) != 0) {
      CHECK(0, what);
    } else if (strcmp((const char *)lines.data, cases[k / 2].want) != 0) {
      fprintf(stderr, "%s at limit %zu:\n got:\n%s want:\n%s", what, limit,
              (const char *)lines.data, cases[k / 2].want);
      CHECK(0, what);
    }
    free(frames.data);
    free(lines.data);
  }
}

static int read_file(const char *path, buf_t *out) {
  FILE *f = fopen(path, "rb");
  uint8_t chunk[4096];
  size_t n;
  if (f == NULL)
    return -1;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
    if (buf_add(out, chunk, n) != 0) {
      fclose(f);
      return -1;
    }
  fclose(f);
  return 0;
}

/* Frames in a file written by `frames`. */
static int count_frames(const buf_t *b) {
  size_t at = 0;
  int n = 0;
  while (at + 8 <= b->n) {
    uint32_t nsegs = capnp_load_le32(b->data + at) + 1, i;
    size_t table = 4 + 4 * (size_t)nsegs, words = 0;
    if (table % 8)
      table += 4;
    if (at + table > b->n)
      return -1;
    for (i = 0; i < nsegs; i++)
      words += capnp_load_le32(b->data + at + 4 + 4 * i);
    at += table + words * 8;
    n++;
  }
  return at == b->n ? n : -1;
}

int main(int argc, char **argv) {
  if (argc == 4 && strcmp(argv[1], "frames") == 0) {
    buf_t frames = {0};
    int nframes;
    FILE *f;
    if (script(argv[2], &frames, &nframes) != 0)
      return 2;
    f = fopen(argv[3], "wb");
    if (f == NULL || fwrite(frames.data, 1, frames.n, f) != frames.n)
      return 2;
    fclose(f);
    free(frames.data);
    return 0;
  }
  if (argc == 4 && strcmp(argv[1], "run") == 0) {
    buf_t frames = {0}, lines = {0};
    int nframes, rc;
    if (read_file(argv[3], &frames) != 0 ||
        (nframes = count_frames(&frames)) < 0)
      return 2;
    rc = run(&frames, nframes,
             strcmp(argv[2], "max") == 0 ? SIZE_MAX
                                         : (size_t)strtoull(argv[2], NULL, 10),
             &lines);
    fputs((const char *)lines.data, stdout);
    free(frames.data);
    free(lines.data);
    return rc ? 1 : 0;
  }
  if (argc != 1) {
    fprintf(stderr, "usage: test_rpc_flow [frames <script> <file> | run "
                    "<limit> <file>]\n");
    return 2;
  }
  check_all();
  check_resume();
  check_nested();
  check_finish_running();
  if (g_failures != 0)
    return 1;
  printf("ok rpc flow limit\n");
  return 0;
}
