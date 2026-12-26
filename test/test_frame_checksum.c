/* SPDX-License-Identifier: MIT */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>

#include <stdint.h>
#include <stdlib.h>

/* Length, xor of the first word, xor of the last byte. */
static uint64_t sig_flat(const uint8_t *p, size_t n) {
  uint64_t s = (uint64_t)n;
  /* Little-endian first word, so the locked values match the harness
   * on a big-endian host too. */
  if (n >= 8)
    s ^= capnp_load_le64(p);
  if (n)
    s ^= p[n - 1];
  return s;
}

static void test_scalar_frame(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint8_t *flat = NULL;
  size_t len = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r;
  uint32_t a;
  uint64_t word;
  double c;
  int d;

  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 3, 0, &body) == CAPNP_OK, "struct");
  CHECK(capnp_builder_set_u32(&body, 0, 42) == CAPNP_OK, "u32");
  CHECK(capnp_builder_set_u64(&body, 8, 99) == CAPNP_OK, "u64");
  CHECK(capnp_builder_set_f64(&body, 16, 1.5) == CAPNP_OK, "f64");
  CHECK(capnp_builder_set_bool(&body, 32, 1) == CAPNP_OK, "bool");
  CHECK(capnp_builder_serialize(&b, &flat, &len) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK_EQ_U64(sig_flat(flat, len), 17179869207ull, "scalar frame checksum");
  CHECK(capnp_message_view_flat(&m, flat, len) == CAPNP_OK, "view");
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "read root");
  a = capnp_get_u32(&r, 0, 0);
  word = capnp_get_u64(&r, 8, 0);
  c = capnp_get_f64(&r, 16, 0);
  d = capnp_get_bool(&r, 32, 0);
  CHECK_EQ_U32(a, 42, "scalar a");
  CHECK_EQ_U64(word, 99, "scalar b");
  CHECK_NEAR(c, 1.5, 0.0, "scalar c");
  CHECK(d == 1, "scalar d");
  capnp_message_free(&m);
  free(flat);
}

static void test_list8_frame(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint64_t items[8];
  uint8_t *flat = NULL;
  size_t len = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r, list;
  uint32_t i;
  uint64_t sum = 0;

  for (i = 0; i < 8; i++)
    items[i] = (uint64_t)i * 3u + 1u;
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK, "struct");
  CHECK(capnp_builder_set_list_u64(&body, 0, 0, items, 8) == CAPNP_OK, "list");
  CHECK(capnp_builder_serialize(&b, &flat, &len) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK_EQ_U64(sig_flat(flat, len), 42949673048ull, "8-element list checksum");
  CHECK(capnp_message_view_flat(&m, flat, len) == CAPNP_OK, "view");
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "read root");
  CHECK(capnp_getp(&r, 0, &list) == CAPNP_OK, "list ptr");
  CHECK_EQ_U32(capnp_list_len(&list), 8, "len");
  for (i = 0; i < 8; i++)
    sum += capnp_list_get_u64(&list, i, 0);
  CHECK_EQ_U64(sum, 92, "list sum");
  capnp_message_free(&m);
  free(flat);
}

int main(void) {
  test_scalar_frame();
  test_list8_frame();
  return harness_finish();
}
