/* Decode 1 JSON value from a CodeGeneratorRequest.
 * argv[2] is the type name. argv[3] is the JSON text.
 * argv[4] receives the decoded bytes, or an empty file on error.
 * argv[5] short writes the short JSON text instead.
 * stdout is "rc N" and "err ...". */
#include <capnp-janet/capnp_dyn.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_file(const char *path, uint8_t **out, size_t *n) {
  FILE *fp = fopen(path, "rb");
  long sz;
  if (!fp)
    return -1;
  if (fseek(fp, 0, SEEK_END) != 0) {
    fclose(fp);
    return -1;
  }
  sz = ftell(fp);
  if (sz < 0) {
    fclose(fp);
    return -1;
  }
  rewind(fp);
  *out = (uint8_t *)malloc((size_t)sz ? (size_t)sz : 1u);
  if (!*out || (sz && fread(*out, 1, (size_t)sz, fp) != (size_t)sz)) {
    fclose(fp);
    return -1;
  }
  fclose(fp);
  *n = (size_t)sz;
  return 0;
}

int main(int argc, char **argv) {
  uint8_t *req = NULL, *msg = NULL;
  size_t rn = 0, mn = 0;
  capnp_dyn_t *d = NULL;
  FILE *out;
  int rc;
  if (argc != 5 && argc != 6)
    return 2;
  if (read_file(argv[1], &req, &rn) || capnp_dyn_init(&d, req, rn) != CAPNP_OK) {
    fprintf(stderr, "flat-names init\n");
    free(req);
    capnp_dyn_free(d);
    return 1;
  }
  free(req);
  rc = capnp_dyn_decode_json(d, argv[2], argv[3], strlen(argv[3]), &msg, &mn);
  printf("rc %d\nerr %s\n", rc, capnp_dyn_error(d) ? capnp_dyn_error(d) : "");
  if (argc == 6 && strcmp(argv[5], "short") == 0) {
    capnp_message_t m;
    capnp_ptr_t root;
    char *json = NULL;
    size_t jn = 0;
    int erc = -1;
    memset(&m, 0, sizeof(m));
    if (rc == CAPNP_OK && msg && capnp_message_from_flat(&m, msg, mn) == CAPNP_OK &&
        capnp_root(&m, &root) == CAPNP_OK)
      erc = capnp_dyn_encode_json_short(d, argv[2], &root, &json, &jn);
    out = fopen(argv[4], "wb");
    if (!out || (erc == CAPNP_OK && jn && fwrite(json, 1, jn, out) != jn)) {
      fprintf(stderr, "flat-names short\n");
      if (out)
        fclose(out);
      free(json);
      capnp_message_free(&m);
      free(msg);
      capnp_dyn_free(d);
      return 1;
    }
    fclose(out);
    free(json);
    capnp_message_free(&m);
    free(msg);
    capnp_dyn_free(d);
    return 0;
  }
  out = fopen(argv[4], "wb");
  if (!out || (mn && fwrite(msg, 1, mn, out) != mn)) {
    fprintf(stderr, "flat-names write\n");
    if (out)
      fclose(out);
    free(msg);
    capnp_dyn_free(d);
    return 1;
  }
  fclose(out);
  free(msg);
  capnp_dyn_free(d);
  return 0;
}
