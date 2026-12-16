#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_packed.h>
#include <capnp-janet/capnp_pointer.h>

static int fail(const char *what) {
  fprintf(stderr, "wire tour: %s\n", what);
  return 1;
}

static int tour_far(void) {
  capnp_builder_t builder;
  capnp_bptr_t root, body, slot, child;
  uint8_t *flat = NULL;
  uint8_t *packed = NULL;
  uint8_t *unpacked = NULL;
  uint8_t *canon = NULL;
  size_t flat_len = 0, packed_len = 0, unpacked_len = 0, canon_len = 0;
  capnp_message_t message = {0};
  capnp_message_t canonical = {0};
  capnp_ptr_t decoded, nested;
  uint64_t word;
  uint64_t target;
  const uint8_t *land;
  size_t first_words;
  size_t used_words;
  unsigned child_words;
  unsigned segments;

  capnp_builder_init_sized(&builder, 3);
  if (capnp_builder_root(&builder, &root) != CAPNP_OK ||
      capnp_builder_struct(&root, 0, 1, &body) != CAPNP_OK ||
      capnp_builder_slot(&body, 0, 0, &slot) != CAPNP_OK ||
      capnp_builder_struct(&slot, 2, 0, &child) != CAPNP_OK)
    return fail("far alloc");
  if (capnp_builder_nsegs(&builder) < 2 || child.seg == body.seg)
    return fail("expected another segment");
  if (capnp_builder_set_u64(&child, 0, 111) != CAPNP_OK ||
      capnp_builder_set_u64(&child, 8, 222) != CAPNP_OK)
    return fail("far fields");
  word = capnp_load_le64(capnp_builder_seg_data(&builder, slot.seg) +
                         slot.word * CAPNP_WORD_BYTES);
  if (capnp_wp_kind(word) != CAPNP_WK_FAR || capnp_wp_far_two(word) != 0)
    return fail("expected a single far pointer");
  land = capnp_builder_seg_data(&builder, capnp_wp_far_seg(word));
  if (!land)
    return fail("far landing");
  target = capnp_load_le64(land +
                           (size_t)capnp_wp_far_off(word) * CAPNP_WORD_BYTES);
  if (capnp_wp_kind(target) != CAPNP_WK_STRUCT)
    return fail("far target");
  first_words = builder.segs[0].cap;
  used_words = capnp_builder_seg_words(&builder, 0);
  child_words = capnp_wp_struct_dwords(target);
  segments = capnp_builder_nsegs(&builder);
  if (first_words != 3 || used_words != 2 || child_words != 2 || segments != 2)
    return fail("segment sizes");
  printf(
      "first-segment-words=%zu used-words=%zu child-data-words=%u segments=%u\n",
      first_words, used_words, child_words, segments);
  if (capnp_builder_serialize(&builder, &flat, &flat_len) != CAPNP_OK)
    return fail("serialize");
  capnp_builder_free(&builder);

  if (capnp_pack(flat, flat_len, &packed, &packed_len) != CAPNP_OK ||
      capnp_unpack(packed, packed_len, &unpacked, &unpacked_len) != CAPNP_OK ||
      unpacked_len != flat_len || memcmp(unpacked, flat, flat_len) != 0)
    return fail("pack round trip");
  if (capnp_message_from_flat(&message, flat, flat_len) != CAPNP_OK ||
      message.nsegs < 2 || capnp_root(&message, &decoded) != CAPNP_OK ||
      capnp_getp(&decoded, 0, &nested) != CAPNP_OK ||
      capnp_get_u64(&nested, 0, 0) != 111 ||
      capnp_get_u64(&nested, 8, 0) != 222)
    return fail("far read");
  if (capnp_canonicalize_framed(&message, &canon, &canon_len) != CAPNP_OK ||
      capnp_message_from_flat(&canonical, canon, canon_len) != CAPNP_OK ||
      canonical.nsegs != 1 || capnp_root(&canonical, &decoded) != CAPNP_OK ||
      capnp_getp(&decoded, 0, &nested) != CAPNP_OK ||
      capnp_get_u64(&nested, 0, 0) != 111)
    return fail("canonical");

  capnp_message_free(&canonical);
  capnp_message_free(&message);
  free(canon);
  free(unpacked);
  free(packed);
  free(flat);
  return 0;
}

static int tour_fields(void) {
  capnp_builder_t builder;
  capnp_bptr_t root, body, slot, orphan_body;
  capnp_orphan_t orphan;
  uint8_t *flat = NULL;
  size_t flat_len = 0;
  capnp_message_t message = {0};
  capnp_ptr_t decoded, list, element;
  const char *text = NULL;
  const uint8_t *data = NULL;
  size_t n = 0;
  const char *tags[] = {"a", "bb"};
  const uint8_t blob[] = {1, 2, 255};
  const uint8_t bits[] = {1, 0, 1};
  uint64_t word;
  const uint32_t schema_default = 3;
  const uint32_t logical = 11;

  capnp_builder_init(&builder);
  if (capnp_builder_root(&builder, &root) != CAPNP_OK ||
      capnp_builder_struct(&root, 1, 4, &body) != CAPNP_OK)
    return fail("struct");
  if (capnp_builder_set_u16(&body, 0, 1) != CAPNP_OK ||
      capnp_builder_set_u32(&body, 4, logical ^ schema_default) != CAPNP_OK)
    return fail("data fields");
  if (capnp_builder_set_text(&body, 1, 0, "hello", 5) != CAPNP_OK ||
      capnp_builder_set_data(&body, 1, 1, blob, 3) != CAPNP_OK ||
      capnp_builder_set_list_text(&body, 1, 2, tags, 2) != CAPNP_OK ||
      capnp_builder_set_list_void(&body, 1, 3, 4) != CAPNP_OK)
    return fail("pointers");
  if (capnp_builder_serialize(&builder, &flat, &flat_len) != CAPNP_OK)
    return fail("field serialize");
  capnp_builder_free(&builder);
  if (capnp_message_from_flat(&message, flat, flat_len) != CAPNP_OK ||
      capnp_root(&message, &decoded) != CAPNP_OK)
    return fail("field read");
  if (capnp_get_u16(&decoded, 0, 0) != 1 ||
      (capnp_get_u32(&decoded, 4, 0) ^ schema_default) != logical ||
      capnp_get_u32(&decoded, 8, 99) != 99)
    return fail("scalars");
  if (capnp_get_text(&decoded, 0, &text, &n) != CAPNP_OK || n != 5 ||
      memcmp(text, "hello", 5) != 0 ||
      capnp_get_data(&decoded, 1, &data, &n) != CAPNP_OK || n != 3 ||
      data[2] != 255)
    return fail("text or data");
  if (capnp_getp(&decoded, 2, &list) != CAPNP_OK || capnp_list_len(&list) != 2 ||
      capnp_list_get_text(&list, 1, &text, &n) != CAPNP_OK || n != 2)
    return fail("text list");
  if (capnp_getp(&decoded, 3, &list) != CAPNP_OK || capnp_list_len(&list) != 4 ||
      capnp_list_get_struct(&list, 0, &element) != CAPNP_OK ||
      element.dwords != 0 || element.pwords != 0)
    return fail("void list");
  capnp_message_free(&message);
  free(flat);

  capnp_builder_init(&builder);
  if (capnp_builder_root(&builder, &root) != CAPNP_OK ||
      capnp_builder_struct(&root, 0, 2, &body) != CAPNP_OK ||
      capnp_builder_set_list_bool(&body, 0, 0, bits, 3) != CAPNP_OK ||
      capnp_builder_slot(&body, 0, 1, &slot) != CAPNP_OK ||
      capnp_builder_struct(&slot, 0, 0, &orphan_body) != CAPNP_OK)
    return fail("bool alloc");
  word = capnp_load_le64(capnp_builder_seg_data(&builder, slot.seg) +
                         slot.word * CAPNP_WORD_BYTES);
  if (word != capnp_wp_make_struct(-1, 0, 0))
    return fail("empty struct word");
  if (capnp_builder_serialize(&builder, &flat, &flat_len) != CAPNP_OK)
    return fail("bool serialize");
  capnp_builder_free(&builder);
  if (capnp_message_from_flat(&message, flat, flat_len) != CAPNP_OK ||
      capnp_root(&message, &decoded) != CAPNP_OK ||
      capnp_getp(&decoded, 0, &list) != CAPNP_OK ||
      capnp_list_get_bool(&list, 0, 0) != 1 ||
      capnp_list_get_bool(&list, 1, 1) != 0 ||
      capnp_list_get_struct(&list, 0, &element) != CAPNP_OK ||
      element.kind != CAPNP_PK_STRUCT || element.data_bits != 1 ||
      capnp_get_bool(&element, 0, 0) != 1 ||
      capnp_get_bool(&element, 0, 1) != 1)
    return fail("bool list");
  capnp_message_free(&message);
  free(flat);
  flat = NULL;

  capnp_builder_init(&builder);
  if (capnp_builder_root(&builder, &root) != CAPNP_OK ||
      capnp_builder_struct(&root, 0, 1, &body) != CAPNP_OK ||
      capnp_builder_new_orphan_struct(&builder, 1, 0, &orphan, &orphan_body) !=
          CAPNP_OK ||
      capnp_builder_set_u64(&orphan_body, 0, 7) != CAPNP_OK ||
      capnp_builder_slot(&body, 0, 0, &slot) != CAPNP_OK ||
      capnp_builder_adopt(&slot, &orphan) != CAPNP_OK || orphan.live != 0)
    return fail("orphan");
  if (capnp_builder_serialize(&builder, &flat, &flat_len) != CAPNP_OK)
    return fail("orphan serialize");
  capnp_builder_free(&builder);
  if (capnp_message_from_flat(&message, flat, flat_len) != CAPNP_OK ||
      capnp_root(&message, &decoded) != CAPNP_OK ||
      capnp_getp(&decoded, 0, &element) != CAPNP_OK ||
      capnp_get_u64(&element, 0, 0) != 7)
    return fail("orphan read");
  capnp_message_free(&message);
  free(flat);
  return 0;
}

int main(void) {
  if (tour_far() != 0 || tour_fields() != 0)
    return 1;
  printf("wire tour ok\n");
  return 0;
}
