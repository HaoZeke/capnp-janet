#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>

int main(void) {
  capnp_builder_t builder;
  capnp_bptr_t root;
  capnp_bptr_t body;
  uint8_t *flat = NULL;
  size_t flat_len = 0;
  capnp_message_t message = {0};
  capnp_ptr_t decoded;
  const char *text = NULL;
  size_t text_len = 0;
  uint32_t id;
  uint64_t root_word;
  unsigned data_words;
  unsigned pointer_words;

  capnp_builder_init(&builder);
  if (capnp_builder_root(&builder, &root) != CAPNP_OK ||
      capnp_builder_struct(&root, 1, 1, &body) != CAPNP_OK ||
      capnp_builder_set_u32(&body, 0, 7) != CAPNP_OK ||
      capnp_builder_set_text(&body, 1, 0, "hello", 5) != CAPNP_OK ||
      capnp_builder_serialize(&builder, &flat, &flat_len) != CAPNP_OK) {
    fprintf(stderr, "hello: build failed\n");
    capnp_builder_free(&builder);
    free(flat);
    return 1;
  }
  root_word = capnp_load_le64(capnp_builder_seg_data(&builder, root.seg) +
                              root.word * CAPNP_WORD_BYTES);
  data_words = capnp_wp_struct_dwords(root_word);
  pointer_words = capnp_wp_struct_pwords(root_word);
  if (capnp_wp_kind(root_word) != CAPNP_WK_STRUCT || data_words != 1 ||
      pointer_words != 1) {
    fprintf(stderr, "hello: struct size\n");
    capnp_builder_free(&builder);
    free(flat);
    return 1;
  }
  capnp_builder_free(&builder);

  if (capnp_message_from_flat(&message, flat, flat_len) != CAPNP_OK ||
      capnp_root(&message, &decoded) != CAPNP_OK) {
    fprintf(stderr, "hello: read failed\n");
    capnp_message_free(&message);
    free(flat);
    return 1;
  }
  id = capnp_get_u32(&decoded, 0, 0);
  if (id != 7 || capnp_get_text(&decoded, 0, &text, &text_len) != CAPNP_OK ||
      text_len != 5 || memcmp(text, "hello", 5) != 0) {
    fprintf(stderr, "hello: value mismatch\n");
    capnp_message_free(&message);
    free(flat);
    return 1;
  }
  printf("data-words=%u pointer-words=%u\n", data_words, pointer_words);
  printf("%u\n%.*s\n", id, (int)text_len, text);
  capnp_message_free(&message);
  free(flat);
  return 0;
}
