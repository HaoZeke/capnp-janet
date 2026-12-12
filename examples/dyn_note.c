#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <capnp-janet/capnp_dyn.h>
#include <capnp-janet/capnp_message.h>

static int load_file(const char *path, uint8_t **out, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *buf;

  if (!f)
    return -1;
  if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 ||
      fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  buf = (uint8_t *)malloc((size_t)sz ? (size_t)sz : 1);
  if (!buf || (sz && fread(buf, 1, (size_t)sz, f) != (size_t)sz)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  *out = buf;
  *out_len = (size_t)sz;
  return 0;
}

int main(int argc, char **argv) {
  uint8_t *request = NULL;
  uint8_t *encoded = NULL;
  size_t request_len = 0;
  size_t encoded_len = 0;
  capnp_dyn_t *dyn = NULL;
  capnp_message_t message = {0};
  capnp_ptr_t root;
  uint64_t id = 0;
  const char *body = NULL;
  size_t body_len = 0;
  char *json = NULL;
  size_t json_len = 0;
  const char *text = "(id = 7, body = \"hello\")";

  if (argc != 2) {
    fprintf(stderr, "usage: dyn_note REQUEST\n");
    return 2;
  }
  if (load_file(argv[1], &request, &request_len) != 0) {
    fprintf(stderr, "dyn_note: could not read the request\n");
    return 1;
  }
  if (capnp_dyn_init(&dyn, request, request_len) != CAPNP_OK) {
    fprintf(stderr, "dyn_note: schema rejected\n");
    free(request);
    return 1;
  }
  free(request);
  if (capnp_dyn_decode_text(dyn, "Note", text, strlen(text), &encoded,
                           &encoded_len) != CAPNP_OK) {
    fprintf(stderr, "dyn_note: %s\n", capnp_dyn_error(dyn));
    capnp_dyn_free(dyn);
    return 1;
  }
  if (capnp_message_from_flat(&message, encoded, encoded_len) != CAPNP_OK ||
      capnp_root(&message, &root) != CAPNP_OK) {
    fprintf(stderr, "dyn_note: decoded message rejected\n");
    free(encoded);
    capnp_dyn_free(dyn);
    return 1;
  }
  free(encoded);
  if (capnp_dyn_get_u64(dyn, &root, "Note", "id", &id) != CAPNP_OK || id != 7 ||
      capnp_dyn_get_text(dyn, &root, "Note", "body", &body, &body_len) !=
          CAPNP_OK ||
      body_len != 5 || memcmp(body, "hello", 5) != 0) {
    fprintf(stderr, "dyn_note: field mismatch\n");
    capnp_message_free(&message);
    capnp_dyn_free(dyn);
    return 1;
  }
  if (capnp_dyn_encode_json_short(dyn, "Note", &root, &json, &json_len) !=
      CAPNP_OK) {
    fprintf(stderr, "dyn_note: %s\n", capnp_dyn_error(dyn));
    capnp_message_free(&message);
    capnp_dyn_free(dyn);
    return 1;
  }
  fwrite(json, 1, json_len, stdout);
  fputc('\n', stdout);
  free(json);
  capnp_message_free(&message);
  capnp_dyn_free(dyn);
  return 0;
}
