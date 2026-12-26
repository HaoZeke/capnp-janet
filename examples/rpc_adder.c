/* Two vats in one process. The server is schema/adder.capnp Adder.
 * add(20, 22) prints 42. The connection is about a megabyte, so both
 * live on the heap. The vat owns no socket: each send callback queues
 * one framed message and main moves the queues. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_rpc.h>

/* schema/adder.capnp Adder. */
#define ADDER_IFACE 0xea01e10cbc414411ULL

#define MAX_Q 8

typedef struct {
  uint8_t *data[MAX_Q];
  size_t len[MAX_Q];
  int n;
} queue_t;

static int enqueue(void *ctx, const uint8_t *data, size_t len) {
  queue_t *q = (queue_t *)ctx;
  uint8_t *copy;
  if (q->n >= MAX_Q)
    return -1;
  copy = (uint8_t *)malloc(len ? len : 1);
  if (!copy)
    return -1;
  if (len)
    memcpy(copy, data, len);
  q->data[q->n] = copy;
  q->len[q->n] = len;
  q->n++;
  return 0;
}

static void queue_clear(queue_t *q) {
  while (q->n > 0)
    free(q->data[--q->n]);
}

static int pump(capnp_rpc_conn_t *dst, queue_t *q) {
  int i;
  for (i = 0; i < q->n; i++) {
    if (capnp_rpc_handle(dst, q->data[i], q->len[i]) != 0) {
      queue_clear(q);
      return -1;
    }
    free(q->data[i]);
  }
  q->n = 0;
  return 0;
}

/* Handle what each side just queued. A reply can itself queue another
 * frame, so repeat until both queues stay empty. */
static int exchange(capnp_rpc_conn_t *client, queue_t *to_server,
                    capnp_rpc_conn_t *server, queue_t *to_client) {
  int i;
  for (i = 0; i < 4; i++) {
    if (pump(server, to_server) || pump(client, to_client))
      return -1;
    if (to_server->n == 0 && to_client->n == 0)
      return 0;
  }
  return -1;
}

static int on_add(void *server, uint64_t interface_id, uint16_t method_id,
                  const capnp_ptr_t *params, const capnp_bptr_t *results) {
  capnp_bptr_t body;
  uint64_t a, b;
  (void)server;
  if (interface_id != ADDER_IFACE || method_id != 0) {
    capnp_rpc_unimplemented("adder.capnp:Adder", interface_id, method_id);
    return 1;
  }
  a = capnp_get_u64(params, 0, 0);
  b = capnp_get_u64(params, 8, 0);
  if (capnp_builder_struct(results, 1, 0, &body) != CAPNP_OK)
    return 1;
  return capnp_builder_set_u64(&body, 0, a + b) != CAPNP_OK;
}

static int fill_add(void *ctx, const capnp_bptr_t *params) {
  const uint64_t *ab = (const uint64_t *)ctx;
  if (capnp_builder_set_u64(params, 0, ab[0]) != CAPNP_OK)
    return 1;
  return capnp_builder_set_u64(params, 8, ab[1]) != CAPNP_OK;
}

int main(void) {
  capnp_rpc_conn_t *client = (capnp_rpc_conn_t *)calloc(1, sizeof *client);
  capnp_rpc_conn_t *server = (capnp_rpc_conn_t *)calloc(1, sizeof *server);
  queue_t to_server;
  queue_t to_client;
  uint64_t ab[2];
  uint32_t boot, call;
  int cap_id;
  capnp_message_t message = {0};
  capnp_ptr_t content;
  uint64_t sum = 0;
  int rc = 1;

  memset(&to_server, 0, sizeof to_server);
  memset(&to_client, 0, sizeof to_client);
  ab[0] = 20;
  ab[1] = 22;
  if (!client || !server) {
    fprintf(stderr, "rpc_adder: out of memory\n");
    goto done;
  }
  capnp_rpc_init(client, enqueue, &to_server);
  capnp_rpc_init(server, enqueue, &to_client);
  /* A null server pointer is no bootstrap. The vat does not free it. */
  capnp_rpc_set_bootstrap(server, server, on_add);

  boot = capnp_rpc_send_bootstrap(client);
  if (boot == (uint32_t)-1 || exchange(client, &to_server, server, &to_client))
    goto done;
  if (!capnp_rpc_is_answered(client, boot) || capnp_rpc_is_failed(client, boot))
    goto done;
  cap_id = capnp_rpc_answer_cap_id(client, boot);
  if (cap_id < 0)
    goto done;

  /* add @0 (a :Int64, b :Int64): 2 data words, 0 pointer words. */
  call = capnp_rpc_send_call(client, (uint32_t)cap_id, ADDER_IFACE, 0, 2, 0,
                             fill_add, ab);
  if (call == (uint32_t)-1 ||
      exchange(client, &to_server, server, &to_client) ||
      capnp_rpc_answer_content(client, call, &message, &content) != CAPNP_OK)
    goto done;
  sum = capnp_get_u64(&content, 0, 0);
  capnp_message_free(&message);
  memset(&message, 0, sizeof message);
  if (sum != 42 || capnp_rpc_send_finish(client, call) != 0 ||
      exchange(client, &to_server, server, &to_client))
    goto done;
  printf("%llu\n", (unsigned long long)sum);
  rc = 0;

done:
  queue_clear(&to_server);
  queue_clear(&to_client);
  if (client) {
    capnp_rpc_free(client);
    free(client);
  }
  if (server) {
    capnp_rpc_free(server);
    free(server);
  }
  if (rc)
    fprintf(stderr, "rpc_adder: call failed\n");
  return rc;
}
