/* Independent check of the Cap'n Proto 1.6.1 cutoffs.
 *
 * Schema rows in fixtures/verify161/expect.txt were produced by
 * scripts/verify_161_oracle.cc against C++ 1.6.1. 64 empty parentheses
 * decode, and depth 65 is a parse error. A value token inside those
 * delimiters counts as 1 more level. (v = <62 parentheses around 1>)
 * is a leaf inside 63 groups and decodes. 63 parentheses around that
 * value are inside the outer group, so the leaf is inside 64 groups
 * and is a parse error. capnp encode sets the reader nesting limit
 * to the maximum, and the lexer still rejects that shape.
 * Cap'n Proto 1.4.0 accepts both shapes. 64 empty JSON objects
 * decode, and 65 fail. 63 JSON
 * arrays around a value are a type error. 64 arrays are inside 1
 * object, so the JSON depth is 65 and that input is rejected.
 */
#include <capnp-janet/capnp_dyn.h>

/* Loads each node as its own SchemaLoader::load call would, so every
 * node's check can be read. capnp_dyn_init fails on the first. */
int capnp_dyn_init_copy(capnp_dyn_t **out, const uint8_t *request, size_t len,
                        int copy_on);

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void fail(const char *name, const char *why) {
  fprintf(stderr, "%s FAIL %s\n", name, why ? why : "");
  g_fail = 1;
}

static int read_file(const char *path, uint8_t **out, size_t *n) {
  FILE *fp = fopen(path, "rb");
  long sz;
  uint8_t *p;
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
  p = (uint8_t *)malloc((size_t)sz + 1u);
  if (!p) {
    fclose(fp);
    return -1;
  }
  if (fread(p, 1, (size_t)sz, fp) != (size_t)sz) {
    free(p);
    fclose(fp);
    return -1;
  }
  fclose(fp);
  p[sz] = 0;
  *out = p;
  *n = (size_t)sz;
  return 0;
}

static int parse_hex(const char *hex, uint8_t **out, size_t *n) {
  size_t len = strlen(hex);
  size_t i;
  uint8_t *p;
  if (len % 2u)
    return -1;
  p = (uint8_t *)malloc(len / 2u + 1u);
  if (!p)
    return -1;
  for (i = 0; i < len; i += 2u) {
    unsigned v = 0;
    if (sscanf(hex + i, "%2x", &v) != 1) {
      free(p);
      return -1;
    }
    p[i / 2u] = (uint8_t)v;
  }
  *out = p;
  *n = len / 2u;
  return 0;
}

static void check_row(const char *dir, const char *file, const char *type,
                      const char *text, const char *kind, const char *hex) {
  char path[512];
  uint8_t *req = NULL;
  uint8_t *msg = NULL;
  uint8_t *want = NULL;
  size_t rn = 0, mn = 0, wn = 0;
  capnp_dyn_t *d = NULL;
  int rc;
  snprintf(path, sizeof(path), "%s/%s", dir, file);
  if (read_file(path, &req, &rn) || capnp_dyn_init_copy(&d, req, rn, 1) != CAPNP_OK) {
    fail(file, "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  rc = capnp_dyn_decode_text(d, type, text, strlen(text), &msg, &mn);
  if (strcmp(kind, "err") == 0) {
    if (rc == CAPNP_OK)
      fail(file, "accepted");
  } else if (rc != CAPNP_OK) {
    fail(file, capnp_dyn_error(d));
  } else if (parse_hex(hex, &want, &wn) || mn != wn || !msg ||
             memcmp(msg, want, wn) != 0) {
    fail(file, "wire");
  }
  free(want);
  free(msg);
  capnp_dyn_free(d);
}

static void check_expect(const char *dir) {
  char path[512];
  uint8_t *buf = NULL;
  size_t n = 0;
  char *p, *line;
  snprintf(path, sizeof(path), "%s/expect.txt", dir);
  if (read_file(path, &buf, &n)) {
    fail("expect", "read");
    return;
  }
  p = (char *)buf;
  while (p && *p) {
    char *file, *type, *text, *kind, *hex, *tab;
    line = p;
    p = strchr(p, '\n');
    if (p)
      *p++ = 0;
    if (!line[0] || line[0] == '#')
      continue;
    file = line;
    tab = strchr(line, '\t');
    if (!tab)
      break;
    *tab = 0;
    type = tab + 1;
    tab = strchr(type, '\t');
    if (!tab)
      break;
    *tab = 0;
    text = tab + 1;
    tab = strchr(text, '\t');
    if (!tab)
      break;
    *tab = 0;
    kind = tab + 1;
    tab = strchr(kind, '\t');
    if (tab) {
      *tab = 0;
      hex = tab + 1;
    } else {
      hex = "";
    }
    if (!file || !type || !text || !kind) {
      fail("expect", "row");
      break;
    }
    check_row(dir, file, type, text, kind, hex);
  }
  free(buf);
}

static char *wrap(char open, char close, int n, const char *leaf) {
  size_t leaf_n = leaf ? strlen(leaf) : 0;
  size_t total = (size_t)n * 2u + leaf_n + 1u;
  char *s = (char *)malloc(total);
  int i;
  if (!s)
    return NULL;
  for (i = 0; i < n; i++)
    s[i] = open;
  if (leaf_n)
    memcpy(s + n, leaf, leaf_n);
  for (i = 0; i < n; i++)
    s[n + (int)leaf_n + i] = close;
  s[total - 1u] = 0;
  return s;
}

static char *wrap_str(const char *open, const char *close, int n,
                      const char *leaf) {
  size_t on = strlen(open), cn = strlen(close), ln = strlen(leaf);
  size_t total = (size_t)n * (on + cn) + ln + 1u;
  char *s = (char *)malloc(total);
  char *p = s;
  int i;
  if (!s)
    return NULL;
  for (i = 0; i < n; i++, p += on)
    memcpy(p, open, on);
  memcpy(p, leaf, ln);
  p += ln;
  for (i = 0; i < n; i++, p += cn)
    memcpy(p, close, cn);
  *p = 0;
  return s;
}

static int is_parse(const char *err) {
  return err && (strncmp(err, "text:", 5) == 0 || strncmp(err, "json:", 5) == 0);
}

static void check_decode(capnp_dyn_t *d, const char *name, const char *type,
                         int json, const char *text, int want_ok,
                         int want_parse) {
  uint8_t *msg = NULL;
  size_t n = 0;
  int rc = json ? capnp_dyn_decode_json(d, type, text, strlen(text), &msg, &n)
                : capnp_dyn_decode_text(d, type, text, strlen(text), &msg, &n);
  const char *err = capnp_dyn_error(d);
  if (want_ok) {
    if (rc != CAPNP_OK)
      fail(name, err && err[0] ? err : "rejected");
  } else if (rc == CAPNP_OK) {
    fail(name, "accepted");
  } else if (want_parse) {
    if (!is_parse(err))
      fail(name, err && err[0] ? err : "not a parse error");
  } else if (is_parse(err)) {
    fail(name, err);
  }
  free(msg);
}

/* Encode the decoded message with the default reader limit. Cap'n Proto
 * 1.6.1 encodes 62 nested arrays in a Json.Value field and rejects 63.
 * A list element encodes 61 nested arrays, and 62 are too deep. */
static void check_encode(capnp_dyn_t *d, const char *name, const char *type,
                         const char *text, int want_ok) {
  uint8_t *msg = NULL;
  size_t n = 0;
  capnp_message_t m;
  capnp_ptr_t root;
  char *json = NULL;
  size_t jn = 0;
  int rc;
  if (capnp_dyn_decode_json(d, type, text, strlen(text), &msg, &n) != CAPNP_OK) {
    fail(name, capnp_dyn_error(d));
    free(msg);
    return;
  }
  memset(&m, 0, sizeof(m));
  if (capnp_message_from_flat(&m, msg, n) != CAPNP_OK ||
      capnp_root(&m, &root) != CAPNP_OK) {
    fail(name, "reread");
    free(msg);
    capnp_message_free(&m);
    return;
  }
  rc = capnp_dyn_encode_json(d, type, &root, &json, &jn);
  if (want_ok) {
    if (rc != CAPNP_OK)
      fail(name, "encode rejected");
  } else if (rc != CAPNP_ERR_DEPTH) {
    fail(name, rc == CAPNP_OK ? "encode accepted" : "not depth");
  }
  free(json);
  capnp_message_free(&m);
  free(msg);
}

static void check_nest(const char *dir) {
  char path[512];
  uint8_t *req = NULL;
  size_t n = 0;
  capnp_dyn_t *d = NULL;
  char *s;
  int i;
  snprintf(path, sizeof(path), "%s/nest.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("nest", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  s = wrap('(', ')', 64, NULL);
  check_decode(d, "bare64", "Box", 0, s, 1, 0);
  free(s);
  s = wrap('(', ')', 65, NULL);
  check_decode(d, "bare65", "Box", 0, s, 0, 1);
  free(s);
  s = wrap('(', ')', 4000, NULL);
  check_decode(d, "bare4000", "Box", 0, s, 0, 1);
  free(s);
  {
    char *inner = wrap('(', ')', 62, "1");
    char *text = (char *)malloc(strlen(inner) + 8u);
    snprintf(text, strlen(inner) + 8u, "(v = %s)", inner);
    check_decode(d, "paren62", "Scal", 0, text, 1, 0);
    free(text);
    free(inner);
    inner = wrap('(', ')', 63, "1");
    text = (char *)malloc(strlen(inner) + 8u);
    snprintf(text, strlen(inner) + 8u, "(v = %s)", inner);
    check_decode(d, "paren63", "Scal", 0, text, 0, 1);
    free(text);
    free(inner);
  }
  {
    char *inner = wrap('[', ']', 62, "1");
    char *text = (char *)malloc(strlen(inner) + 10u);
    snprintf(text, strlen(inner) + 10u, "(xs = %s)", inner);
    check_decode(d, "brack62", "Scal", 0, text, 0, 0);
    free(text);
    free(inner);
    inner = wrap('[', ']', 63, "1");
    text = (char *)malloc(strlen(inner) + 10u);
    snprintf(text, strlen(inner) + 10u, "(xs = %s)", inner);
    check_decode(d, "brack63", "Scal", 0, text, 0, 1);
    free(text);
    free(inner);
  }
  s = (char *)malloc(64u * 8u);
  s[0] = 0;
  strcpy(s, "()");
  for (i = 1; i < 64; i++) {
    char *next = (char *)malloc(strlen(s) + 8u);
    snprintf(next, strlen(s) + 8u, "(v = %s)", s);
    free(s);
    s = next;
  }
  check_decode(d, "box64", "Box", 0, s, 1, 0);
  {
    char *next = (char *)malloc(strlen(s) + 8u);
    snprintf(next, strlen(s) + 8u, "(v = %s)", s);
    free(s);
    s = next;
  }
  check_decode(d, "box65", "Box", 0, s, 0, 1);
  free(s);
  {
    char *inner = wrap('[', ']', 63, "1");
    char *text = (char *)malloc(strlen(inner) + 12u);
    snprintf(text, strlen(inner) + 12u, "{\"xs\": %s}", inner);
    check_decode(d, "json63", "Scal", 1, text, 0, 0);
    free(text);
    free(inner);
    inner = wrap('[', ']', 64, "1");
    text = (char *)malloc(strlen(inner) + 12u);
    snprintf(text, strlen(inner) + 12u, "{\"xs\": %s}", inner);
    check_decode(d, "json64", "Scal", 1, text, 0, 1);
    free(text);
    free(inner);
  }
  capnp_dyn_free(d);
}

/* union-chain.bin is `capnp compile -o-` of
 * struct Node { u :union { leaf @0 :Void; next @1 :Node; } }.
 * Each level is 2 parentheses or 2 JSON objects. Cap'n Proto 1.6.1
 * decodes 31 levels in text and in JSON, and 32 levels are a parse error.
 * A struct inside a union group is 1 step, as in text. */
static void check_union_chain(const char *dir) {
  char path[512];
  uint8_t *req = NULL;
  size_t n = 0;
  capnp_dyn_t *d = NULL;
  char *s;
  snprintf(path, sizeof(path), "%s/union-chain.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("union-chain", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  s = wrap_str("(u = (next = ", "))", 31, "()");
  check_decode(d, "union-text31", "Node", 0, s, 1, 0);
  free(s);
  s = wrap_str("(u = (next = ", "))", 32, "()");
  check_decode(d, "union-text32", "Node", 0, s, 0, 1);
  free(s);
  s = wrap_str("{\"u\": {\"next\": ", "}}", 31, "{}");
  check_decode(d, "union-json31", "Node", 1, s, 1, 0);
  free(s);
  s = wrap_str("{\"u\": {\"next\": ", "}}", 32, "{}");
  check_decode(d, "union-json32", "Node", 1, s, 0, 1);
  free(s);
  capnp_dyn_free(d);
}

/* json-value-field.bin is `capnp compile -o-` of
 * using Json = import "/capnp/compat/json.capnp";
 * struct Hold { v @0 :Json.Value; }.
 * A normal struct field passes its depth through. 63 nested arrays
 * decode. 64 nested arrays are a parse error, as in Cap'n Proto 1.6.1. */
static void check_json_value_field(const char *dir) {
  char path[512];
  uint8_t *req = NULL;
  size_t n = 0;
  capnp_dyn_t *d = NULL;
  char *inner, *s;
  snprintf(path, sizeof(path), "%s/json-value-field.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("json-value-field", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  inner = wrap_str("[", "]", 63, "null");
  s = (char *)malloc(strlen(inner) + 16u);
  if (!s) {
    free(inner);
    fail("json-value-field", "alloc");
    capnp_dyn_free(d);
    return;
  }
  sprintf(s, "{\"v\": %s}", inner);
  free(inner);
  check_decode(d, "json-value-field63", "Hold", 1, s, 1, 0);
  free(s);
  inner = wrap_str("[", "]", 62, "null");
  s = (char *)malloc(strlen(inner) + 16u);
  if (!s) {
    free(inner);
    fail("json-value-field", "alloc");
    capnp_dyn_free(d);
    return;
  }
  sprintf(s, "{\"v\": %s}", inner);
  free(inner);
  check_encode(d, "json-value-field62-enc", "Hold", s, 1);
  free(s);
  inner = wrap_str("[", "]", 63, "null");
  s = (char *)malloc(strlen(inner) + 16u);
  if (!s) {
    free(inner);
    fail("json-value-field", "alloc");
    capnp_dyn_free(d);
    return;
  }
  sprintf(s, "{\"v\": %s}", inner);
  free(inner);
  check_encode(d, "json-value-field63-enc", "Hold", s, 0);
  free(s);
  inner = wrap_str("[", "]", 64, "null");
  s = (char *)malloc(strlen(inner) + 16u);
  if (!s) {
    free(inner);
    fail("json-value-field", "alloc");
    capnp_dyn_free(d);
    return;
  }
  sprintf(s, "{\"v\": %s}", inner);
  free(inner);
  check_decode(d, "json-value-field64", "Hold", 1, s, 0, 1);
  free(s);
  capnp_dyn_free(d);
}

/* list-chain.bin is `capnp compile -o-` of
 * struct Node { kids @0 :List(Node); }.
 * Each level is 1 parenthesis and 1 bracket, or 1 JSON object and 1 JSON
 * array. Cap'n Proto 1.6.1 decodes 31 levels in text and in JSON, and 32
 * levels are a parse error. The list is 1 step and its struct element
 * adds 0 steps. */
static void check_list_chain(const char *dir) {
  char path[512];
  uint8_t *req = NULL;
  size_t n = 0;
  capnp_dyn_t *d = NULL;
  char *s;
  snprintf(path, sizeof(path), "%s/list-chain.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("list-chain", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  s = wrap_str("(kids = [", "])", 31, "()");
  check_decode(d, "list-text31", "Node", 0, s, 1, 0);
  free(s);
  s = wrap_str("(kids = [", "])", 32, "()");
  check_decode(d, "list-text32", "Node", 0, s, 0, 1);
  free(s);
  s = wrap_str("{\"kids\": [", "]}", 31, "{}");
  check_decode(d, "list-json31", "Node", 1, s, 1, 0);
  free(s);
  s = wrap_str("{\"kids\": [", "]}", 32, "{}");
  check_decode(d, "list-json32", "Node", 1, s, 0, 1);
  free(s);
  capnp_dyn_free(d);
}

/* json-value-list.bin is `capnp compile -o-` of
 * using Json = import "/capnp/compat/json.capnp";
 * struct Hold { kids @0 :List(Json.Value); }.
 * The element is 1 struct. The list already counted 1 step, so the
 * element adds 0 steps. 62 nested arrays decode. 63 nested arrays are a
 * parse error, as in Cap'n Proto 1.6.1. */
static void check_json_value_list(const char *dir) {
  char path[512];
  uint8_t *req = NULL;
  size_t n = 0;
  capnp_dyn_t *d = NULL;
  char *inner, *s;
  snprintf(path, sizeof(path), "%s/json-value-list.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("json-value-list", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  inner = wrap_str("[", "]", 62, "null");
  s = wrap_str("{\"kids\": [", "]}", 1, inner);
  free(inner);
  check_decode(d, "json-value-list62", "Hold", 1, s, 1, 0);
  free(s);
  inner = wrap_str("[", "]", 61, "null");
  s = wrap_str("{\"kids\": [", "]}", 1, inner);
  free(inner);
  check_encode(d, "json-value-list61-enc", "Hold", s, 1);
  free(s);
  inner = wrap_str("[", "]", 62, "null");
  s = wrap_str("{\"kids\": [", "]}", 1, inner);
  free(inner);
  check_encode(d, "json-value-list62-enc", "Hold", s, 0);
  free(s);
  inner = wrap_str("[", "]", 63, "null");
  s = wrap_str("{\"kids\": [", "]}", 1, inner);
  free(inner);
  check_decode(d, "json-value-list63", "Hold", 1, s, 0, 1);
  free(s);
  capnp_dyn_free(d);
}

/* json-value-flat.bin is `capnp compile -o-` of
 * using Json = import "/capnp/compat/json.capnp";
 * struct Hold { g :group $Json.flatten() { v @0 :Json.Value; } }.
 * The group adds 0 steps. 63 nested arrays decode. 64 nested arrays
 * are a parse error, as in Cap'n Proto 1.6.1. */
static void check_json_value_flat(const char *dir) {
  char path[512];
  uint8_t *req = NULL;
  size_t n = 0;
  capnp_dyn_t *d = NULL;
  char *inner, *s;
  snprintf(path, sizeof(path), "%s/json-value-flat.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("json-value-flat", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  inner = wrap_str("[", "]", 63, "null");
  s = (char *)malloc(strlen(inner) + 16u);
  if (!s) {
    free(inner);
    fail("json-value-flat", "alloc");
    capnp_dyn_free(d);
    return;
  }
  sprintf(s, "{\"v\": %s}", inner);
  free(inner);
  check_decode(d, "json-value-flat63", "Hold", 1, s, 1, 0);
  free(s);
  inner = wrap_str("[", "]", 64, "null");
  s = (char *)malloc(strlen(inner) + 16u);
  if (!s) {
    free(inner);
    fail("json-value-flat", "alloc");
    capnp_dyn_free(d);
    return;
  }
  sprintf(s, "{\"v\": %s}", inner);
  free(inner);
  check_decode(d, "json-value-flat64", "Hold", 1, s, 0, 1);
  free(s);
  capnp_dyn_free(d);
}

/* flat-chain.bin is the compiled request for 65 flattened structs.
 * S0 has field v as Int32.
 * Each later struct flattens the struct before it, and Hold flattens S64.
 * The chain adds 0 steps.
 * The value 1 and the value 2 both decode.
 * The 2 messages have different bytes.
 * The default reader limit returns CAPNP_ERR_DEPTH on encode.
 * Reader limit 66 encodes {"v":1} and {"v":2}. */
static void check_flat_chain(const char *dir) {
  char path[512];
  uint8_t *req = NULL, *a = NULL, *b = NULL;
  size_t n = 0, an = 0, bn = 0;
  capnp_dyn_t *d = NULL;
  const char *one = "{\"v\":1}";
  const char *two = "{\"v\":2}";
  snprintf(path, sizeof(path), "%s/flat-chain.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("flat-chain", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  if (capnp_dyn_decode_json(d, "Hold", one, strlen(one), &a, &an) != CAPNP_OK) {
    fail("flat-chain", capnp_dyn_error(d));
    capnp_dyn_free(d);
    free(a);
    return;
  }
  if (capnp_dyn_decode_json(d, "Hold", two, strlen(two), &b, &bn) != CAPNP_OK) {
    fail("flat-chain", capnp_dyn_error(d));
    capnp_dyn_free(d);
    free(a);
    free(b);
    return;
  }
  if (an == bn && an && memcmp(a, b, an) == 0)
    fail("flat-chain", "same bytes");
  if (an == 0 || bn == 0)
    fail("flat-chain", "empty");
  {
    capnp_message_t m;
    capnp_ptr_t root;
    char *json = NULL;
    size_t jn = 0;
    memset(&m, 0, sizeof(m));
    if (capnp_message_from_flat(&m, a, an) != CAPNP_OK ||
        capnp_root(&m, &root) != CAPNP_OK ||
        capnp_dyn_encode_json_short(d, "Hold", &root, &json, &jn) !=
            CAPNP_ERR_DEPTH)
      fail("flat-chain", "default encode");
    free(json);
    json = NULL;
    m.depth_limit = 66;
    if (capnp_root(&m, &root) != CAPNP_OK ||
        capnp_dyn_encode_json_short(d, "Hold", &root, &json, &jn) != CAPNP_OK ||
        !json || strcmp(json, "{\"v\":1}") != 0)
      fail("flat-chain", json ? json : "raised encode");
    free(json);
    capnp_message_free(&m);
    memset(&m, 0, sizeof(m));
    json = NULL;
    if (capnp_message_from_flat(&m, b, bn) != CAPNP_OK)
      fail("flat-chain", "reread 2");
    else {
      m.depth_limit = 66;
      if (capnp_root(&m, &root) != CAPNP_OK ||
          capnp_dyn_encode_json_short(d, "Hold", &root, &json, &jn) !=
              CAPNP_OK ||
          !json || strcmp(json, "{\"v\":2}") != 0)
        fail("flat-chain", json ? json : "raised encode 2");
      free(json);
      capnp_message_free(&m);
    }
  }
  free(a);
  free(b);
  capnp_dyn_free(d);
}

/* flat-cycle.bin is 1 request.
 * Cycle flattens Cycle. Sibling flattens Sibling and Box.
 * Dep points at DepItem, and DepItem flattens DepItem.
 * Plain points at Plain and has no flatten annotation.
 * Diamond reaches Mid through Left and through Right.
 * A repeated struct id on the handler stack is cyclic JSON flattening.
 * Cap'n Proto 1.6.1 returns that error and writes 0 bytes.
 * Plain and Diamond still decode. */
static void check_flat_cycle(const char *dir) {
  char path[512];
  uint8_t *req = NULL, *msg = NULL;
  size_t n = 0, mn = 0;
  capnp_dyn_t *d = NULL;
  const char *err;
  int rc;
  snprintf(path, sizeof(path), "%s/flat-cycle.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("flat-cycle", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  rc = capnp_dyn_decode_json(d, "Cycle", "{\"v\":1}", 7, &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc != CAPNP_ERR_KIND || mn != 0 || !err ||
      !strstr(err, "[(can't stringify) != nullptr]") ||
      !strstr(err, "cyclic JSON flattening detected") ||
      !strstr(err, "flat-cycle.capnp:Cycle"))
    fail("flat-cycle", err && err[0] ? err : "cycle");
  free(msg);
  msg = NULL;
  mn = 0;
  rc = capnp_dyn_decode_json(d, "Sibling", "{\"v\":1}", 7, &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc != CAPNP_ERR_KIND || mn != 0 || !err ||
      !strstr(err, "[(can't stringify) != nullptr]") ||
      !strstr(err, "cyclic JSON flattening detected") ||
      !strstr(err, "flat-cycle.capnp:Sibling"))
    fail("flat-cycle", err && err[0] ? err : "sibling");
  free(msg);
  msg = NULL;
  mn = 0;
  rc = capnp_dyn_decode_json(d, "Dep", "{\"v\":1}", 7, &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc != CAPNP_ERR_KIND || mn != 0 || !err ||
      !strstr(err, "[(can't stringify) != nullptr]") ||
      !strstr(err, "cyclic JSON flattening detected") ||
      !strstr(err, "flat-cycle.capnp:DepItem"))
    fail("flat-cycle", err && err[0] ? err : "dep");
  free(msg);
  msg = NULL;
  mn = 0;
  if (capnp_dyn_decode_json(d, "Plain", "{\"v\":1}", 7, &msg, &mn) != CAPNP_OK ||
      mn != 32)
    fail("flat-cycle", "plain");
  free(msg);
  msg = NULL;
  mn = 0;
  if (capnp_dyn_decode_json(d, "Diamond", "{\"lv\":1,\"rv\":2}", 16, &msg,
                            &mn) != CAPNP_OK ||
      mn != 64)
    fail("flat-cycle", "diamond");
  free(msg);
  capnp_dyn_free(d);
}

/* flat-union-chain.bin is 1 request.
 * Hold flattens Mid, and Mid flattens Box.
 * Each of those 3 structs has 1 union.
 * The 3 discriminants sit at byte 0 of 3 bodies.
 * Pair flattens 2 fields of 1 struct type.
 * Cap'n Proto 1.6.1 decodes both shapes.
 * A second tag for 1 discriminant is a parse error. */
static void check_flat_union_chain(const char *dir) {
  char path[512];
  uint8_t *req = NULL, *msg = NULL, *want = NULL;
  size_t n = 0, mn = 0, wn = 0;
  capnp_dyn_t *d = NULL;
  capnp_message_t m;
  capnp_ptr_t root;
  char *json = NULL;
  size_t jn = 0;
  const char *err;
  int rc;
  snprintf(path, sizeof(path), "%s/flat-union-chain.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("flat-union", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  if (capnp_dyn_decode_json(d, "Hold",
                            "{\"hold\":\"hgo\",\"mid\":\"mgo\",\"box\":\"v\",\"v\":1}",
                            42, &msg, &mn) != CAPNP_OK) {
    fail("flat-union", capnp_dyn_error(d));
    capnp_dyn_free(d);
    free(msg);
    return;
  }
  snprintf(path, sizeof(path), "%s/flat-union-hold.bin", dir);
  if (read_file(path, &want, &wn) || mn != wn || !msg ||
      memcmp(msg, want, wn) != 0)
    fail("flat-union", "hold wire");
  free(want);
  want = NULL;
  memset(&m, 0, sizeof(m));
  if (capnp_message_from_flat(&m, msg, mn) != CAPNP_OK ||
      capnp_root(&m, &root) != CAPNP_OK ||
      capnp_dyn_encode_json_short(d, "Hold", &root, &json, &jn) != CAPNP_OK ||
      !json || strcmp(json, "{\"hold\":\"hgo\",\"mid\":\"mgo\",\"box\":\"v\",\"v\":1}") != 0)
    fail("flat-union", json ? json : "hold encode");
  free(json);
  json = NULL;
  capnp_message_free(&m);
  free(msg);
  msg = NULL;
  if (capnp_dyn_decode_json(d, "Pair",
                            "{\"xtag\":\"a\",\"xa\":1,\"ytag\":\"b\",\"yb\":2}", 37,
                            &msg, &mn) != CAPNP_OK) {
    fail("flat-union", capnp_dyn_error(d));
    capnp_dyn_free(d);
    free(msg);
    return;
  }
  snprintf(path, sizeof(path), "%s/flat-union-pair.bin", dir);
  if (read_file(path, &want, &wn) || mn != wn || !msg ||
      memcmp(msg, want, wn) != 0)
    fail("flat-union", "pair wire");
  free(want);
  want = NULL;
  memset(&m, 0, sizeof(m));
  if (capnp_message_from_flat(&m, msg, mn) != CAPNP_OK ||
      capnp_root(&m, &root) != CAPNP_OK ||
      capnp_dyn_encode_json_short(d, "Pair", &root, &json, &jn) != CAPNP_OK ||
      !json || strcmp(json, "{\"xtag\":\"a\",\"xa\":1,\"ytag\":\"b\",\"yb\":2}") != 0)
    fail("flat-union", json ? json : "pair encode");
  free(json);
  json = NULL;
  capnp_message_free(&m);
  free(msg);
  msg = NULL;
  if (capnp_dyn_decode_json(d, "Once", "{\"tag\":\"a\",\"a\":1}", 17, &msg, &mn) !=
      CAPNP_OK) {
    fail("flat-union", capnp_dyn_error(d));
    capnp_dyn_free(d);
    free(msg);
    return;
  }
  snprintf(path, sizeof(path), "%s/flat-union-once.bin", dir);
  if (read_file(path, &want, &wn) || mn != wn || !msg ||
      memcmp(msg, want, wn) != 0)
    fail("flat-union", "once wire");
  free(want);
  free(msg);
  msg = NULL;
  rc = capnp_dyn_decode_json(d, "Once", "{\"tag\":\"a\",\"tag\":\"b\"}", 21, &msg,
                             &mn);
  err = capnp_dyn_error(d);
  if (rc == CAPNP_OK || mn != 0 || !err || !err[0])
    fail("flat-union", "repeat once");
  free(msg);
  msg = NULL;
  mn = 0;
  rc = capnp_dyn_decode_json(
      d, "Hold",
      "{\"hold\":\"hgo\",\"hold\":\"hskip\",\"mid\":\"mgo\",\"box\":\"v\",\"v\":1}",
      57, &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc == CAPNP_OK || mn != 0 || !err || !err[0])
    fail("flat-union", "repeat hold");
  free(msg);
  capnp_dyn_free(d);
}

/* flat-more.bin is 1 request.
 * Use holds Wrap(Wrap(Box)). The parameter is flattened.
 * Clash flattens 2 structs that both expose v.
 * BadList flattens a list.
 * Cap'n Proto 1.6.1 keeps v, rejects the shared name, and rejects the list. */
static void check_flat_more(const char *dir) {
  char path[512];
  uint8_t *req = NULL, *msg = NULL;
  size_t n = 0, mn = 0;
  capnp_dyn_t *d = NULL;
  const char *err;
  const char *use_json = "{\"w\":{\"v\":1}}";
  int rc;
  snprintf(path, sizeof(path), "%s/flat-more.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("flat-more", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  rc = capnp_dyn_decode_json(d, "Use", use_json, strlen(use_json), &msg, &mn);
  if (rc != CAPNP_OK || mn == 0)
    fail("flat-more", capnp_dyn_error(d));
  else {
    capnp_message_t m;
    capnp_ptr_t root;
    char *json = NULL;
    size_t jn = 0;
    memset(&m, 0, sizeof(m));
    if (capnp_message_from_flat(&m, msg, mn) != CAPNP_OK ||
        capnp_root(&m, &root) != CAPNP_OK ||
        capnp_dyn_encode_json_short(d, "Use", &root, &json, &jn) != CAPNP_OK ||
        !json || strcmp(json, use_json) != 0)
      fail("flat-more", json ? json : "use");
    free(json);
    capnp_message_free(&m);
  }
  free(msg);
  msg = NULL;
  mn = 0;
  rc = capnp_dyn_decode_json(d, "Clash", "{\"v\":1}", 7, &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc != CAPNP_ERR_KIND || mn != 0 || !err ||
      !strstr(err, "flattened members have the same name and are not mutually "
                   "exclusive"))
    fail("flat-more", err && err[0] ? err : "clash");
  free(msg);
  msg = NULL;
  mn = 0;
  rc = capnp_dyn_decode_json(d, "BadList", "{}", 2, &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc != CAPNP_ERR_KIND || mn != 0 || !err ||
      !strstr(err, "only struct types can be flattened") ||
      !strstr(err, "fieldName = xs") ||
      !strstr(err, "flat-more.capnp:BadList"))
    fail("flat-more", err && err[0] ? err : "list");
  free(msg);
  capnp_dyn_free(d);
}

/* flat-brand.bin is 1 request.
 * Hold flattens Box(Hold), and Box flattens its parameter.
 * Cap'n Proto 1.6.1 rejects {"v":1} and writes 0 bytes.
 * The display name is flat-brand.capnp:Hold.
 * The root Box(Hold) rejects {"v":1}.
 * The display name is flat-brand.capnp:Box.
 * Nest flattens Wrap(Wrap(Leaf)).
 * The 2 Wrap brands are 2 handlers, so {"v":1} is 48 bytes.
 * Pair flattens Box(Leaf) under prefix a and prefix b.
 * {"av":1,"bv":2} is 64 bytes. */
static void check_flat_brand(const char *dir) {
  char path[512];
  uint8_t *req = NULL, *msg = NULL;
  size_t n = 0, mn = 0;
  capnp_dyn_t *d = NULL;
  capnp_message_t m;
  capnp_ptr_t root;
  char *json = NULL;
  size_t jn = 0;
  const char *err;
  int rc;
  snprintf(path, sizeof(path), "%s/flat-brand.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("flat-brand", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  rc = capnp_dyn_decode_json(d, "Hold", "{\"v\":1}", 7, &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc != CAPNP_ERR_KIND || mn != 0 || !err ||
      !strstr(err, "cyclic JSON flattening detected") ||
      !strstr(err, "flat-brand.capnp:Hold"))
    fail("flat-brand", err && err[0] ? err : "hold");
  free(msg);
  msg = NULL;
  mn = 0;
  rc = capnp_dyn_decode_json(d, "Box(Hold)", "{\"v\":1}", 7, &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc != CAPNP_ERR_KIND || mn != 0 || !err ||
      !strstr(err, "cyclic JSON flattening detected") ||
      !strstr(err, "flat-brand.capnp:Box"))
    fail("flat-brand", err && err[0] ? err : "root");
  free(msg);
  msg = NULL;
  mn = 0;
  if (capnp_dyn_decode_json(d, "Nest", "{\"v\":1}", 7, &msg, &mn) != CAPNP_OK ||
      mn != 48)
    fail("flat-brand", "nest");
  memset(&m, 0, sizeof(m));
  if (msg && capnp_message_from_flat(&m, msg, mn) == CAPNP_OK &&
      capnp_root(&m, &root) == CAPNP_OK &&
      capnp_dyn_encode_json_short(d, "Nest", &root, &json, &jn) == CAPNP_OK) {
    if (!json || strcmp(json, "{\"v\":1}") != 0)
      fail("flat-brand", json ? json : "nest encode");
  } else {
    fail("flat-brand", "nest encode");
  }
  free(json);
  capnp_message_free(&m);
  free(msg);
  msg = NULL;
  mn = 0;
  if (capnp_dyn_decode_json(d, "Pair", "{\"av\":1,\"bv\":2}", 16, &msg, &mn) !=
          CAPNP_OK ||
      mn != 64)
    fail("flat-brand", "pair");
  free(msg);
  capnp_dyn_free(d);
}

/* flat-names.bin is 1 request.
 * Late flattens Leaf and then declares v.
 * Early declares v and then flattens Leaf.
 * UseList flattens List(Int32) through Box(T).
 * Nest flattens Wrap(Wrap(Leaf)). The 2 brands stay distinct.
 * NestClash adds v beside that flatten.
 * PairSame flattens Wrap(Leaf) twice.
 * DupName gives 2 fields the JSON name v.
 * DeepA64 flattens 2 chains of 64 structs that both expose v.
 * S64 decodes {"v":1} to 536 bytes.
 * Cap'n Proto 1.6.1 rejects the clashes and the list, and keeps v. */
static void expect_kind(capnp_dyn_t *d, const char *type, const char *json,
                        const char *a, const char *b) {
  uint8_t *msg = NULL;
  size_t mn = 0;
  const char *err;
  int rc = capnp_dyn_decode_json(d, type, json, strlen(json), &msg, &mn);
  err = capnp_dyn_error(d);
  if (rc != CAPNP_ERR_KIND || mn != 0 || !err || !strstr(err, a) ||
      (b && !strstr(err, b)))
    fail(type, err && err[0] ? err : "miss");
  free(msg);
}

static void check_flat_names(const char *dir) {
  char path[512];
  uint8_t *req = NULL, *msg = NULL;
  size_t n = 0, mn = 0;
  capnp_dyn_t *d = NULL;
  capnp_message_t m;
  capnp_ptr_t root;
  char *json = NULL;
  size_t jn = 0;
  const char *nest_json = "{\"v\":1}";
  const char *use_json = "{\"w\":{\"v\":1}}";

  snprintf(path, sizeof(path), "%s/flat-names.bin", dir);
  if (read_file(path, &req, &n) || capnp_dyn_init_copy(&d, req, n, 1) != CAPNP_OK) {
    fail("flat-names", "init");
    free(req);
    capnp_dyn_free(d);
    return;
  }
  free(req);
  expect_kind(d, "Late", "{}", "inserted row already exists in table", NULL);
  expect_kind(d, "Early", "{}",
              "flattened members have the same name and are not mutually "
              "exclusive",
              NULL);
  expect_kind(d, "UseList", "{}", "only struct types can be flattened",
              "fieldName = v");
  expect_kind(d, "UseList", "{}", "flat-names.capnp:Box", NULL);
  expect_kind(d, "NestClash", "{}", "inserted row already exists in table",
              NULL);
  expect_kind(d, "PairSame", "{}",
              "flattened members have the same name and are not mutually "
              "exclusive",
              NULL);
  expect_kind(d, "DupName", "{}", "inserted row already exists in table", NULL);
  expect_kind(d, "BadList", "{}", "only struct types can be flattened",
              "fieldName = xs");
  expect_kind(d, "BadList", "{}", "flat-names.capnp:BadList", NULL);
  expect_kind(d, "Self", "{\"v\":1}", "cyclic JSON flattening detected",
              "[(can't stringify) != nullptr]");
  expect_kind(d, "Self", "{\"v\":1}", "flat-names.capnp:Self", NULL);
  expect_kind(d, "DeepA64", "{}",
              "flattened members have the same name and are not mutually "
              "exclusive",
              NULL);
  if (capnp_dyn_decode_json(d, "UseLeaf", use_json, strlen(use_json), &msg,
                            &mn) != CAPNP_OK ||
      mn != 40)
    fail("flat-names", "use");
  memset(&m, 0, sizeof(m));
  if (msg && capnp_message_from_flat(&m, msg, mn) == CAPNP_OK &&
      capnp_root(&m, &root) == CAPNP_OK &&
      capnp_dyn_encode_json_short(d, "UseLeaf", &root, &json, &jn) ==
          CAPNP_OK) {
    if (!json || strcmp(json, use_json) != 0)
      fail("flat-names", json ? json : "use encode");
  } else {
    fail("flat-names", "use encode");
  }
  free(json);
  json = NULL;
  capnp_message_free(&m);
  free(msg);
  msg = NULL;
  mn = 0;
  if (capnp_dyn_decode_json(d, "Nest", nest_json, strlen(nest_json), &msg,
                            &mn) != CAPNP_OK ||
      mn != 48)
    fail("flat-names", "nest");
  memset(&m, 0, sizeof(m));
  if (msg && capnp_message_from_flat(&m, msg, mn) == CAPNP_OK &&
      capnp_root(&m, &root) == CAPNP_OK &&
      capnp_dyn_encode_json_short(d, "Nest", &root, &json, &jn) == CAPNP_OK) {
    if (!json || strcmp(json, nest_json) != 0)
      fail("flat-names", json ? json : "nest encode");
  } else {
    fail("flat-names", "nest encode");
  }
  free(json);
  json = NULL;
  capnp_message_free(&m);
  free(msg);
  msg = NULL;
  mn = 0;
  if (capnp_dyn_decode_json(d, "Plain", nest_json, strlen(nest_json), &msg,
                            &mn) != CAPNP_OK ||
      mn != 24)
    fail("flat-names", "plain");
  free(msg);
  msg = NULL;
  mn = 0;
  if (capnp_dyn_decode_json(d, "S64", nest_json, strlen(nest_json), &msg,
                            &mn) != CAPNP_OK ||
      mn != 536)
    fail("flat-names", "s64");
  free(msg);
  capnp_dyn_free(d);
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "test/fixtures/verify161";
  check_expect(dir);
  check_nest(dir);
  check_union_chain(dir);
  check_json_value_field(dir);
  check_list_chain(dir);
  check_json_value_list(dir);
  check_json_value_flat(dir);
  check_flat_chain(dir);
  check_flat_cycle(dir);
  check_flat_union_chain(dir);
  check_flat_brand(dir);
  check_flat_more(dir);
  check_flat_names(dir);
  return g_fail ? 1 : 0;
}
