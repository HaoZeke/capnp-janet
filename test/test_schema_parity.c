#include <capnp-janet/capnp_dyn.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void fail(const char *name, const char *why) {
  fprintf(stderr, "%s FAIL %s\n", name, why);
  g_fail = 1;
}

static int read_file(const char *path, uint8_t **out, size_t *n) {
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *buf;
  if (!f)
    return -1;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  rewind(f);
  buf = (uint8_t *)malloc((size_t)sz + 1);
  if (!buf) {
    fclose(f);
    return -1;
  }
  if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  *out = buf;
  *n = (size_t)sz;
  return 0;
}

static int load_dyn(const char *path, capnp_dyn_t **out) {
  uint8_t *buf = NULL;
  size_t n = 0;
  int rc;
  *out = NULL;
  if (read_file(path, &buf, &n))
    return -1;
  rc = capnp_dyn_init(out, buf, n);
  free(buf);
  return rc;
}

static int decode(capnp_dyn_t *d, const char *type, const char *text, int *rc,
                  const char **err) {
  uint8_t *msg = NULL;
  size_t mn = 0;
  *rc = capnp_dyn_decode_text(d, type, text, strlen(text), &msg, &mn);
  free(msg);
  *err = capnp_dyn_error(d);
  if (!*err)
    *err = "";
  return 0;
}

static int unknown_type(int rc, const char *err) {
  return rc != 0 && err && strstr(err, "unknown type") != NULL;
}

static void expect_ok(const char *name, int rc, const char *err) {
  if (rc != 0)
    fail(name, err && err[0] ? err : "decode failed");
}

static void expect_unknown(const char *name, int rc, const char *err) {
  if (!unknown_type(rc, err))
    fail(name, err && err[0] ? err : "node still loaded");
}

static void join_path(char *dst, size_t n, const char *dir, const char *file) {
  snprintf(dst, n, "%s/%s", dir, file);
}

/* G1: wrapped discriminant offset loads, and SlotS still decodes. */
static void check_g1(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "g1-disc.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("g1", "init rejected wrapped discriminant");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "SlotS", "(x = 1, y = 2)", &rc, &err);
  expect_ok("g1 slots", rc, err);
  decode(d, "UnionU", "(a = 1)", &rc, &err);
  if (unknown_type(rc, err))
    fail("g1", "UnionU absent");
  capnp_dyn_free(d);
}

/* G2: one-member union is absent. SlotS still decodes. */
static void check_g2(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "g2-count.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("g2", "init failed");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "UnionU", "(a = 1)", &rc, &err);
  expect_unknown("g2 union", rc, err);
  decode(d, "SlotS", "(x = 1, y = 2)", &rc, &err);
  expect_ok("g2 slots", rc, err);
  capnp_dyn_free(d);
}

/* G3: duplicate field names drop SlotS. UnionU still decodes. */
static void check_g3(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "g3-dup.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("g3", "init failed");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "SlotS", "(x = 1)", &rc, &err);
  expect_unknown("g3 slots", rc, err);
  decode(d, "UnionU", "(a = 1)", &rc, &err);
  expect_ok("g3 union", rc, err);
  capnp_dyn_free(d);
}

/* G4: codeOrder 9 drops SlotS. UnionU still decodes. */
static void check_g4(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "g4-codeorder.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("g4", "init failed");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "SlotS", "(x = 1, y = 2)", &rc, &err);
  expect_unknown("g4 slots", rc, err);
  decode(d, "UnionU", "(a = 1)", &rc, &err);
  expect_ok("g4 union", rc, err);
  capnp_dyn_free(d);
}

/* G5: slot offset 100 drops SlotS at load. */
static void check_g5(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "g5-oob.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("g5", "init failed");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "SlotS", "(x = 1, y = 2)", &rc, &err);
  expect_unknown("g5 slots", rc, err);
  decode(d, "UnionU", "(a = 1)", &rc, &err);
  expect_ok("g5 union", rc, err);
  capnp_dyn_free(d);
}

/* G6: duplicate enumerant names drop Hue. SlotS still decodes. */
static void check_g6(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "g6-enumdup.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("g6", "init failed");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "Just", "(e = cyan)", &rc, &err);
  if (rc == 0)
    fail("g6", "Just decoded with duplicate enumerants");
  decode(d, "SlotS", "(x = 1, y = 2)", &rc, &err);
  expect_ok("g6 slots", rc, err);
  capnp_dyn_free(d);
}

/* G10: wrapped field offset loads, and decode reports bad value. */
static void check_g10(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "g10-offset.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("g10", "init rejected wrapped field offset");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "UnionU", "(a = 1)", &rc, &err);
  expect_ok("g10 union", rc, err);
  decode(d, "SlotS", "(x = 1, y = 2)", &rc, &err);
  if (rc != CAPNP_ERR_KIND || !err || strcmp(err, "bad value: x") != 0)
    fail("g10", err && err[0] ? err : "missing bad value");
  capnp_dyn_free(d);
}

/* Nodes SchemaLoader::load leaves unloaded. Wording is the C++ text. */
static const struct {
  const char *name;
  const char *text;
  const char *wording;
} k_validate[] = {
    {"BadOrd", "(x = 1, y = 2)",
     "[1 >= 3]; fields were not ordered by ordinal"},
    {"BadDisc", "(a = 1)", "invalid discriminantValue"},
    {"BadValue", "(x = 1)", "[12 == 4]"},
    {"NotGeneric", "(x = 1)",
     "if parameter list is non-empty, isGeneric must be true"},
    {"LoneGroup", "(x = 1)", "group node missing scopeId"},
    {"DiscOnPlain", "(x = 1)", "invalid discriminantValue"},
};

static void check_validate(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  size_t i;
  join_path(path, sizeof(path), dir, "validate-probe.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("validate", "init failed");
    capnp_dyn_free(d);
    return;
  }
  for (i = 0; i < sizeof(k_validate) / sizeof(k_validate[0]); i++) {
    decode(d, k_validate[i].name, k_validate[i].text, &rc, &err);
    if (rc == 0 || !err || !strstr(err, "no schema node loaded") ||
        !strstr(err, k_validate[i].wording))
      fail(k_validate[i].name, err && err[0] ? err : "node still loaded");
  }
  decode(d, "HoldEnum", "(e = a)", &rc, &err);
  if (rc == 0 || !err || !strstr(err, "invalid codeOrder") ||
      !strstr(err, "enumerant.getName() = b"))
    fail("HoldEnum", err && err[0] ? err : "enum codeOrder accepted");
  decode(d, "HoldRange", "(e = b)", &rc, &err);
  if (rc == 0 || !err || !strstr(err, "invalid codeOrder") ||
      !strstr(err, "enumerant.getName() = b"))
    fail("HoldRange", err && err[0] ? err : "enum codeOrder accepted");
  capnp_dyn_free(d);
}

/* WideParent: one data word, value 7. Cap'n Proto C++ 1.4.0. */
static const uint8_t k_word7[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
/* NestOuter stays 0 words. The value 7 aliases the root pointer. */
static const uint8_t k_nest7[] = {
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00};
/* DataPtr: UInt64 4, then text "hi" in the parent's pointer section. */
static const uint8_t k_data_hi[] = {
    0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00};
/* Sib: data word 7, then text "hi". */
static const uint8_t k_sib_hi[] = {
    0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00};
/* GUnion: discriminant 1, then text "hi". The data word is not cleared. */
static const uint8_t k_union_hi[] = {
    0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00};
/* Hold: one List(Sib). TextCodec::decode keeps the unused element, 72 bytes. */
static const uint8_t k_hold_hi[] = {
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
/* Zero data words, one pointer, text "hi". */
static const uint8_t k_text_hi[] = {
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00,
    0x68, 0x69, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
/* One data word, UInt32 1. */
static const uint8_t k_keep[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
/* Empty struct. */
static const uint8_t k_empty[] = {0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
                                  0xfc, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00};

static int decode_buf(capnp_dyn_t *d, const char *type, const char *text,
                      int *rc, const char **err, uint8_t **msg, size_t *mn) {
  *msg = NULL;
  *mn = 0;
  *rc = capnp_dyn_decode_text(d, type, text, strlen(text), msg, mn);
  *err = capnp_dyn_error(d);
  if (!*err)
    *err = "";
  return 0;
}

static void expect_wire(const char *name, int rc, const char *err,
                        const uint8_t *got, size_t n, const uint8_t *exp,
                        size_t en) {
  char why[80];
  if (rc != 0) {
    fail(name, err && err[0] ? err : "decode failed");
    return;
  }
  if (!got || n != en || memcmp(got, exp, en) != 0) {
    snprintf(why, sizeof(why), "wire %zu bytes, want %zu", n, en);
    fail(name, why);
  }
}

/* Group counts wider than the parent. NotIface is id 12289. */
static void check_schema_loader(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  uint8_t *msg = NULL;
  size_t mn = 0;
  join_path(path, sizeof(path), dir, "schema-loader-probe.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("schema-loader", "init failed");
    capnp_dyn_free(d);
    return;
  }

  decode_buf(d, "WideParent", "(g = (x = 7))", &rc, &err, &msg, &mn);
  expect_wire("WideParent", rc, err, msg, mn, k_word7, sizeof(k_word7));
  free(msg);

  decode_buf(d, "PtrParent", "(g = (t = \"hi\"))", &rc, &err, &msg, &mn);
  expect_wire("PtrParent", rc, err, msg, mn, k_text_hi, sizeof(k_text_hi));
  free(msg);

  decode_buf(d, "NestOuter", "(mid = (inner = (x = 7)))", &rc, &err, &msg, &mn);
  expect_wire("NestOuter", rc, err, msg, mn, k_nest7, sizeof(k_nest7));
  free(msg);

  decode_buf(d, "DataPtr", "(a = 4, g = (t = \"hi\"))", &rc, &err, &msg, &mn);
  expect_wire("DataPtr", rc, err, msg, mn, k_data_hi, sizeof(k_data_hi));
  free(msg);

  decode_buf(d, "Sib", "(g1 = (x = 7), g2 = (t = \"hi\"))", &rc, &err, &msg,
             &mn);
  expect_wire("Sib", rc, err, msg, mn, k_sib_hi, sizeof(k_sib_hi));
  free(msg);

  decode_buf(d, "GUnion", "(g = (t = \"hi\"))", &rc, &err, &msg, &mn);
  expect_wire("GUnion", rc, err, msg, mn, k_union_hi, sizeof(k_union_hi));
  free(msg);

  decode_buf(d, "Deep", "(mid = (inner = (x = 7, t = \"hi\")))", &rc, &err,
             &msg, &mn);
  if (rc == 0 || !err || !strstr(err, "Unknown pointer type."))
    fail("Deep", err && err[0] ? err : "unknown pointer accepted");
  free(msg);

  decode_buf(d, "Hold", "(items = [(g1 = (x = 7), g2 = (t = \"hi\"))])", &rc,
             &err, &msg, &mn);
  expect_wire("Hold", rc, err, msg, mn, k_hold_hi, sizeof(k_hold_hi));
  free(msg);

  decode_buf(d, "Keep", "(x = 1)", &rc, &err, &msg, &mn);
  expect_wire("Keep", rc, err, msg, mn, k_keep, sizeof(k_keep));
  free(msg);

  decode_buf(d, "NotIface", "()", &rc, &err, &msg, &mn);
  expect_wire("NotIface", rc, err, msg, mn, k_empty, sizeof(k_empty));
  free(msg);

  decode(d, "GoodIface", "()", &rc, &err);
  expect_unknown("GoodIface", rc, err);

  capnp_dyn_free(d);
}

/* A valid sibling in the same request still loads. */
static void check_validate_keep(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "validate-probe.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("keep", "init failed");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "Keep", "(x = 1)", &rc, &err);
  expect_ok("keep", rc, err);
  capnp_dyn_free(d);
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "test/fixtures/schema-parity";
  check_g1(dir);
  check_g2(dir);
  check_g3(dir);
  check_g4(dir);
  check_g5(dir);
  check_g6(dir);
  check_g10(dir);
  check_validate(dir);
  check_validate_keep(dir);
  check_schema_loader(dir);
  if (g_fail) {
    fprintf(stderr, "schema parity failed\n");
    return 1;
  }
  printf("schema parity ok\n");
  return 0;
}
