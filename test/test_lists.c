/* SPDX-License-Identifier: MIT */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void test_list_u32(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint32_t items[] = {1, 2, 100};
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r, list;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  CHECK(capnp_builder_set_list_u32(&body, 0, 0, items, 3) == CAPNP_OK,
        "set list u32");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root");
  CHECK(capnp_getp(&r, 0, &list) == CAPNP_OK, "list");
  CHECK_EQ_U32(capnp_list_len(&list), 3, "len");
  CHECK_EQ_U32(capnp_list_get_u32(&list, 0, 0), 1, "e0");
  CHECK_EQ_U32(capnp_list_get_u32(&list, 1, 0), 2, "e1");
  CHECK_EQ_U32(capnp_list_get_u32(&list, 2, 0), 100, "e2");
  capnp_message_free(&m);
}

/* A primitive list is little-endian on the wire whatever the host is.
 *
 * The round-trip tests above pass on a little-endian host even when the
 * builder writes host order, because the reader undoes exactly what the
 * writer did. Pinning the bytes is what catches that: on s390x the
 * builder wrote 00 00 00 01 where the format says 01 00 00 00.
 */
static void test_list_u32_wire_bytes(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint32_t items[] = {1, 2, 100};
  uint8_t *flat = NULL;
  size_t flen = 0;
  /* Segment table (8) + root pointer (8) + struct body (8) + the list's
   * three u32 elements padded to two words. The elements start at byte
   * 24: 01 00 00 00  02 00 00 00  64 00 00 00. */
  static const uint8_t want[] = {0x01, 0x00, 0x00, 0x00, 0x02, 0x00,
                                 0x00, 0x00, 0x64, 0x00, 0x00, 0x00};
  size_t i, off = 24;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  CHECK(capnp_builder_set_list_u32(&body, 0, 0, items, 3) == CAPNP_OK,
        "set list u32");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(flen >= off + sizeof want, "frame long enough");
  if (flen >= off + sizeof want) {
    for (i = 0; i < sizeof want; i++)
      CHECK(flat[off + i] == want[i], "list element byte");
  }
  free(flat);
}

static void test_data_blob(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  const uint8_t blob[] = {0xde, 0xad, 0xbe, 0xef, 0x00, 0x01};
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r;
  const uint8_t *out;
  size_t n;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  CHECK(capnp_builder_set_data(&body, 0, 0, blob, sizeof(blob)) ==
            CAPNP_OK,
        "set data");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root");
  CHECK(capnp_get_data(&r, 0, &out, &n) == CAPNP_OK, "get data");
  CHECK(n == sizeof(blob) && memcmp(out, blob, n) == 0, "blob bytes");
  capnp_message_free(&m);
}

static void test_list_f64(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  double items[] = {1.5, -2.0, 3.25};
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r, list;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  CHECK(capnp_builder_set_list_f64(&body, 0, 0, items, 3) == CAPNP_OK,
        "set f64");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root");
  CHECK(capnp_getp(&r, 0, &list) == CAPNP_OK, "list");
  CHECK_NEAR(capnp_list_get_f64(&list, 0, 0), 1.5, 1e-12, "1.5");
  CHECK_NEAR(capnp_list_get_f64(&list, 1, 0), -2.0, 1e-12, "-2");
  CHECK_NEAR(capnp_list_get_f64(&list, 2, 0), 3.25, 1e-12, "3.25");
  capnp_message_free(&m);
}

static void test_f32(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  float items[] = {1.5f, -2.0f, 3.25f};
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r, list;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 1, 1, &body);
  CHECK(capnp_builder_set_f32(&body, 0, -7.25f) == CAPNP_OK, "set f32");
  CHECK(capnp_builder_set_list_f32(&body, 1, 0, items, 3) == CAPNP_OK,
        "set list f32");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root");
  CHECK_NEAR(capnp_get_f32(&r, 0, 0), -7.25, 1e-6, "struct f32");
  CHECK(capnp_getp(&r, 0, &list) == CAPNP_OK, "list");
  CHECK_NEAR(capnp_list_get_f32(&list, 0, 0), 1.5, 1e-6, "f32 1.5");
  CHECK_NEAR(capnp_list_get_f32(&list, 1, 0), -2.0, 1e-6, "f32 -2");
  CHECK_NEAR(capnp_list_get_f32(&list, 2, 0), 3.25, 1e-6, "f32 3.25");
  capnp_message_free(&m);
}

static void test_copy_flat(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint8_t *flat = NULL, *copy = NULL;
  size_t flen = 0, clen = 0;
  capnp_message_t m = {0}, m2 = {0};
  capnp_ptr_t r;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 1, 0, &body);
  capnp_builder_set_u32(&body, 0, 99);
  capnp_builder_serialize(&b, &flat, &flen);
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "m");
  free(flat);
  CHECK(capnp_message_copy_flat(&m, &copy, &clen) == CAPNP_OK, "copy");
  capnp_message_free(&m);
  CHECK(capnp_message_from_flat(&m2, copy, clen) == CAPNP_OK, "m2");
  free(copy);
  CHECK(capnp_root(&m2, &r) == CAPNP_OK, "root");
  CHECK_EQ_U32(capnp_get_u32(&r, 0, 0), 99, "99");
  capnp_message_free(&m2);
}

static void test_ptr_list_edges(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body, first;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t decoded, list;

  capnp_builder_init_sized(&b, 1);
  capnp_builder_set_max_seg_words(&b, 1);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "ptr root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK, "ptr body");
  CHECK(capnp_builder_init_ptr_list(&body, 0, 0, 0, &first) == CAPNP_OK,
        "empty ptr list");
  CHECK(first.b == &b, "empty first belongs to builder");
  CHECK(capnp_builder_init_ptr_list(&body, 0, 1, 1, NULL) == CAPNP_ERR_BOUNDS,
        "ptr index bounds");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ptr serialize");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "ptr parse");
  free(flat);
  CHECK(capnp_root(&m, &decoded) == CAPNP_OK, "ptr decoded root");
  CHECK(capnp_getp(&decoded, 0, &list) == CAPNP_OK, "ptr decoded list");
  CHECK(capnp_list_len(&list) == 0, "empty ptr list length");
  capnp_message_free(&m);

  /* Zero-word list before a second pointer must target the segment head. */
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "head root");
  CHECK(capnp_builder_struct(&root, 0, 2, &body) == CAPNP_OK, "head body");
  CHECK(capnp_builder_set_list_u32(&body, 0, 0, NULL, 0) == CAPNP_OK,
        "empty u32 list at slot 0");
  CHECK(capnp_builder_set_text(&body, 0, 1, "hi", 2) == CAPNP_OK, "text at 1");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "head ser");
  capnp_builder_free(&b);
  CHECK(capnp_wp_offset(capnp_load_le64(flat + 16)) == 1,
        "slot 0 empty list offset points to segment head");
  free(flat);
}


static void test_struct_u64(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r;
  const uint64_t want = 0x1122334455667788ULL;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  /* 1 data word holds one u64 at byte offset 0. */
  capnp_builder_struct(&root, 1, 0, &body);
  CHECK(capnp_builder_set_u64(&body, 0, want) == CAPNP_OK, "set u64");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root");
  CHECK_EQ_U64(capnp_get_u64(&r, 0, 0), want, "get u64");
  /* past-end default on empty struct */
  capnp_message_free(&m);

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 0, &body);
  capnp_builder_serialize(&b, &flat, &flen);
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat0");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root0");
  CHECK_EQ_U64(capnp_get_u64(&r, 0, 99), 99, "default past end");
  capnp_message_free(&m);
}

static void test_struct_offset_overflow(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 1, 0, &body);
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root");
  CHECK_EQ_U32(capnp_get_u8(&r, UINT32_MAX, 9), 9, "u8 offset overflow");
  CHECK_EQ_U32(capnp_get_u16(&r, UINT32_MAX, 99), 99,
               "u16 offset overflow");
  CHECK_EQ_U32(capnp_get_u32(&r, UINT32_MAX, 999), 999,
               "u32 offset overflow");
  CHECK_EQ_U64(capnp_get_u64(&r, UINT32_MAX, 9999), 9999,
               "u64 offset overflow");
  CHECK_NEAR(capnp_get_f32(&r, UINT32_MAX, 1.5f), 1.5, 1e-6,
             "f32 offset overflow");
  CHECK_NEAR(capnp_get_f64(&r, UINT32_MAX, 2.5), 2.5, 1e-12,
             "f64 offset overflow");
  capnp_message_free(&m);
}

static void test_list_u64(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint64_t items[] = {1ULL, 0x100000001ULL, 0xdeadbeefcafebabeULL};
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m = {0};
  capnp_ptr_t r, list;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  CHECK(capnp_builder_set_list_u64(&body, 0, 0, items, 3) == CAPNP_OK,
        "set list u64");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser");
  capnp_builder_free(&b);
  CHECK(capnp_message_from_flat(&m, flat, flen) == CAPNP_OK, "flat");
  free(flat);
  CHECK(capnp_root(&m, &r) == CAPNP_OK, "root");
  CHECK(capnp_getp(&r, 0, &list) == CAPNP_OK, "list");
  CHECK_EQ_U32(capnp_list_len(&list), 3, "len");
  CHECK_EQ_U64(capnp_list_get_u64(&list, 0, 0), items[0], "e0");
  CHECK_EQ_U64(capnp_list_get_u64(&list, 1, 0), items[1], "e1");
  CHECK_EQ_U64(capnp_list_get_u64(&list, 2, 0), items[2], "e2");
  capnp_message_free(&m);
}

/* First word xor length xor the last byte. The bench harness uses this
 * as the frame checksum. */
static uint64_t frame_sig(const uint8_t *p, size_t n) {
  uint64_t s = n;
  /* Little-endian first word, so the number matches the x86 harness
   * on a big-endian host too. */
  if (n >= 8)
    s ^= capnp_load_le64(p);
  if (n)
    s ^= p[n - 1];
  return s;
}

static void test_frame_checksums(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint64_t items[8];
  uint8_t le[64];
  uint8_t *flat = NULL;
  uint8_t *flat_wire = NULL;
  size_t flen = 0;
  size_t flen_wire = 0;
  uint32_t i;

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 3, 0, &body);
  CHECK(capnp_builder_set_u32(&body, 0, 42) == CAPNP_OK, "u32");
  CHECK(capnp_builder_set_u64(&body, 8, 99) == CAPNP_OK, "u64");
  CHECK(capnp_builder_set_f64(&body, 16, 1.5) == CAPNP_OK, "f64");
  CHECK(capnp_builder_set_bool(&body, 32, 1) == CAPNP_OK, "bool");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser scalar");
  capnp_builder_free(&b);
  CHECK_EQ_U64(frame_sig(flat, flen), 17179869207ull, "scalar frame");
  free(flat);

  for (i = 0; i < 8; i++) {
    items[i] = (uint64_t)i * 3u + 1u;
    capnp_store_le64(le + (size_t)i * 8u, items[i]);
  }
  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  CHECK(capnp_builder_set_list_u64(&body, 0, 0, items, 8) == CAPNP_OK,
        "set host list");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "ser list");
  capnp_builder_free(&b);
  CHECK_EQ_U64(frame_sig(flat, flen), 42949673048ull, "8-element list frame");

  capnp_builder_init(&b);
  capnp_builder_root(&b, &root);
  capnp_builder_struct(&root, 0, 1, &body);
  CHECK(capnp_builder_set_list_bytes(&body, 0, 0, CAPNP_SZ_EIGHT, le,
                                    sizeof le, 8) == CAPNP_OK,
        "set wire list");
  CHECK(capnp_builder_serialize(&b, &flat_wire, &flen_wire) == CAPNP_OK,
        "ser wire list");
  capnp_builder_free(&b);
  CHECK(flen == flen_wire && memcmp(flat, flat_wire, flen) == 0,
        "wire list matches host list");
  free(flat);
  free(flat_wire);
}

int main(void) {
  test_list_u32();
  test_list_u32_wire_bytes();
  test_struct_u64();
  test_struct_offset_overflow();
  test_list_u64();
  test_data_blob();
  test_f32();
  test_list_f64();
  test_copy_flat();
  test_ptr_list_edges();
  test_frame_checksums();
  return harness_finish();
}
