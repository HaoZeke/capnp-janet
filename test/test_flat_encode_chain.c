/* Encode a flattened struct chain.
 * The default reader limit returns CAPNP_ERR_DEPTH.
 * The limit on argv[3] returns {"v":1}.
 * argv[2] receives the decoded bytes. */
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
  *out = (uint8_t *)malloc((size_t)sz);
  if (!*out || fread(*out, 1, (size_t)sz, fp) != (size_t)sz) {
    fclose(fp);
    return -1;
  }
  fclose(fp);
  *n = (size_t)sz;
  return 0;
}

static int encode_at(capnp_dyn_t *d, const uint8_t *msg, size_t n, int limit,
                     char **json, size_t *jn) {
  capnp_message_t m;
  capnp_ptr_t root;
  memset(&m, 0, sizeof(m));
  if (capnp_message_from_flat(&m, msg, n) != CAPNP_OK)
    return -1;
  if (limit)
    m.depth_limit = limit;
  if (capnp_root(&m, &root) != CAPNP_OK) {
    capnp_message_free(&m);
    return -1;
  }
  {
    int rc = capnp_dyn_encode_json_short(d, "Hold", &root, json, jn);
    capnp_message_free(&m);
    return rc;
  }
}

int main(int argc, char **argv) {
  uint8_t *req = NULL, *msg = NULL;
  size_t rn = 0, mn = 0;
  capnp_dyn_t *d = NULL;
  char *json = NULL;
  size_t jn = 0;
  int limit, rc;
  FILE *out;
  if (argc != 4)
    return 2;
  limit = atoi(argv[3]);
  if (read_file(argv[1], &req, &rn) || capnp_dyn_init(&d, req, rn) != CAPNP_OK) {
    fprintf(stderr, "flat-encode-chain init\n");
    free(req);
    return 1;
  }
  free(req);
  rc = capnp_dyn_decode_json(d, "Hold", "{\"v\":1}", 7, &msg, &mn);
  if (rc != CAPNP_OK || mn == 0) {
    fprintf(stderr, "flat-encode-chain decode %s\n", capnp_dyn_error(d));
    free(msg);
    capnp_dyn_free(d);
    return 1;
  }
  out = fopen(argv[2], "wb");
  if (!out || fwrite(msg, 1, mn, out) != mn) {
    fprintf(stderr, "flat-encode-chain write\n");
    if (out)
      fclose(out);
    free(msg);
    capnp_dyn_free(d);
    return 1;
  }
  fclose(out);
  rc = encode_at(d, msg, mn, 0, &json, &jn);
  if (rc != CAPNP_ERR_DEPTH) {
    fprintf(stderr, "flat-encode-chain default rc %d\n", rc);
    free(json);
    free(msg);
    capnp_dyn_free(d);
    return 1;
  }
  free(json);
  json = NULL;
  rc = encode_at(d, msg, mn, limit, &json, &jn);
  if (rc != CAPNP_OK || !json || strcmp(json, "{\"v\":1}") != 0) {
    fprintf(stderr, "flat-encode-chain raised %s\n", json ? json : "");
    free(json);
    free(msg);
    capnp_dyn_free(d);
    return 1;
  }
  free(json);
  free(msg);
  capnp_dyn_free(d);
  return 0;
}
