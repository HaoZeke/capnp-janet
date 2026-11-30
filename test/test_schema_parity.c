#include <capnp-janet/capnp_dyn.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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

/* Outcomes from scripts/probe-schemaloader-superclass.cc on Cap'n Proto
 * 1.4.0. A kept interface is not a struct, so decode reports unknown
 * type. kind 0 decodes, 1 is that unknown type, 2 must carry both
 * substrings plus the loader's "no schema node loaded" prefix. */
static int has_both(const char *err, const char *a, const char *b) {
  return err && strstr(err, a) && strstr(err, b);
}

static void check_super(const char *dir) {
  static const struct {
    const char *bin;
    const char *name;
    const char *text;
    int kind;
    const char *a;
    const char *b;
  } rows[] = {
      {"super-a.bin", "Broken", "(x = 1)", 2, "[0 == 8]",
       "Value did not match type"},
      {"super-a.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-b.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-b.bin", "NotIface", "()", 2, "[3 == 1]",
       "kind of declaration changed"},
      {"super-c.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-c.bin", "BadIface", "()", 2, "[1 == 3]",
       "node.getDisplayName() = probe.capnp:NotIface"},
      {"super-d.bin", "Base", "()", 1, NULL, NULL},
      {"super-d.bin", "Child", "()", 1, NULL, NULL},
      {"super-e.bin", "BadIface", "()", 2, "invalid codeOrder",
       "method.getCodeOrder()"},
      {"super-e.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-n.bin", "BadIface", "()", 2, "node.getIsGeneric()",
       "isGeneric must be true"},
      {"super-n.bin", "Later", "()", 0, NULL, NULL},
      {"super-f.bin", "BadIface", "()", 2, "[0 == 3]",
       "node.getDisplayName() = probe.capnp:FileN"},
      {"super-k.bin", "BadIface", "()", 2, "[4 == 3]",
       "node.getDisplayName() = probe.capnp:ConstN"},
      {"super-ann.bin", "BadIface", "()", 2, "[5 == 3]",
       "node.getDisplayName() = probe.capnp:AnnN"},
      {"super-u.bin", "BadIface", "()", 2, "[7 == 3]",
       "node.getDisplayName() = probe.capnp:UnkN"},
      {"super-p.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-p.bin", "BadIface", "()", 2, "out-of-bounds struct pointer",
       "boundsCheck(segment, ptr, ref->structRef.wordSize())"},
      {"super-t.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-t.bin", "BadIface", "()", 2, "[4 <= 2]",
       "elements overran size"},
      {"super-ib.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-ib.bin", "Broken", "(x = 1)", 2, "[0 == 8]",
       "Value did not match type"},
      {"super-br.bin", "BadIface", "()", 2, "[2 == 1]",
       "node.getDisplayName() = probe.capnp:OkEnum"},
      {"super-en.bin", "BadEnum", "(e = b)", 2, "invalid codeOrder",
       "enumerant.getName() = b"},
      {"super-en.bin", "Later", "()", 0, NULL, NULL},
      {"super-es.bin", "BadIface", "()", 2, "[2 == 3]",
       "node.getDisplayName() = probe.capnp:OkEnum"},
      {"super-cb.bin", "Child", "()", 1, NULL, NULL},
      {"super-cb.bin", "Base", "()", 1, NULL, NULL},
      {"super-ms.bin", "Real", "()", 0, NULL, NULL},
      {"super-ms.bin", "BadIface", "()", 2, "[1 == 3]",
       "node.getDisplayName() = probe.capnp:Real"},
      {"super-ms.bin", "Later", "()", 2, "[3 == 1]",
       "kind of declaration changed"},
      {"super-pad1.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-pad1.bin", "BadIface", "()", 2, "[1 == 0]",
       "struct pointerwas expected"},
      {"super-pad8.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-pad8.bin", "BadIface", "()", 2, "[1 == 0]",
       "struct pointerwas expected"},
      {"super-bit.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-bit.bin", "BadIface", "()", 2, "Found bit list",
       "no longer supported"},
      {"super-blat.bin", "Later", "()", 0, NULL, NULL},
      {"super-blat.bin", "BadIface", "()", 2, "Found bit list",
       "no longer supported"},
      {"super-w8.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-w8.bin", "BadIface", "()", 2, "[1 == 3]",
       "node.getDisplayName() = probe.capnp:NotIface"},
      {"super-loob.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-loob.bin", "BadIface", "()", 2, "out-of-bounds list pointer",
       "wordCount + POINTER_SIZE_IN_WORDS"},
      {"super-c1.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-c1.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-v2.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-v2.bin", "BadIface", "()", 2, "out-of-bounds struct pointer",
       "boundsCheck(segment, ptr, ref->structRef.wordSize())"},
      {"super-fmiss.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-fmiss.bin", "BadIface", "()", 2, "[0 != nullptr]",
       "far pointer to unknown segment"},
      {"super-fzero.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-fzero.bin", "BadIface", "()", 2, "[0 != nullptr]",
       "far pointer to unknown segment"},
      {"super-far.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-far.bin", "BadIface", "()", 2, "out-of-bounds struct pointer",
       "boundsCheck(segment, ptr, ref->structRef.wordSize())"},
      {"super-dfar.bin", "NotIface", "()", 0, NULL, NULL},
      {"super-dfar.bin", "BadIface", "()", 2, "out-of-bounds struct pointer",
       "boundsCheck(segment, ptr, ref->structRef.wordSize())"},
      {"super-n1025.bin", "S0", "()", 0, NULL, NULL},
      {"super-n1025.bin", "S1024", "()", 0, NULL, NULL},
      {"brand-oob.bin", "Later", "(x = 1)", 0, NULL, NULL},
      {"brand-oob.bin", "BadIface", "()", 2, "out-of-bounds list pointer",
       "wordCount + POINTER_SIZE_IN_WORDS"},
      {"brand-bit.bin", "Later", "(x = 1)", 0, NULL, NULL},
      {"brand-bit.bin", "BadIface", "()", 2, "Found bit list",
       "no longer supported"},
      {"brand-fzero.bin", "Later", "(x = 1)", 0, NULL, NULL},
      {"brand-fzero.bin", "BadIface", "()", 2, "[0 != nullptr]",
       "far pointer to unknown segment"},
      {"brand-depth-32.bin", "Later", "(x = 1)", 0, NULL, NULL},
      {"brand-depth-32.bin", "BadIface", "()", 2, "nestingLimit > 0",
       "too deeply-nested"},
      {"super-void4200000.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-void8388575.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-void8388576.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-void8388594.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-void8388597.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-void8388598.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-farvoid8388594.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-farvoid8388595.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-farvoid8388596.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-farvoid8388597.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-farvoid8388598.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-dfarvoid8388593.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-dfarvoid8388594.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-dfarvoid8388595.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-dfarvoid8388596.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-dfarvoid8388597.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-dfarvoid8388598.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-inact-oob.bin", "BadIface", "()", 2, "out-of-bounds struct pointer",
       "boundsCheck(segment, ptr, ref->structRef.wordSize())"},
      {"super-inact-far.bin", "BadIface", "()", 2, "[0 != nullptr]",
       "far pointer to unknown segment"},
      {"super-padvoid8388582.bin", "Pad", "()", 2, "out-of-bounds struct pointer",
       "boundsCheck(segment, ptr, ref->structRef.wordSize())"},
      {"super-padvoid8388582.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-padvoid8388583.bin", "Pad", "()", 2, "out-of-bounds struct pointer",
       "boundsCheck(segment, ptr, ref->structRef.wordSize())"},
      {"super-padvoid8388583.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-zcomp8388584.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-zcomp8388585.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-zcomp8388597.bin", "BadIface", "()", 2,
       "Exceeded message traversal limit", "ReaderOptions"},
      {"super-farzcomp8388584.bin", "BadIface", "()", 1, NULL, NULL},
      {"super-dfarzcomp8388583.bin", "BadIface", "()", 1, NULL, NULL},
      {"ann-nest20.bin", "BadIface", "()", 1, NULL, NULL},
      {"ann-nest21.bin", "BadIface", "()", 2, "nestingLimit > 0",
       "too deeply-nested"},
      {"super-self.bin", "BadIface", "()", 2, "nestingLimit > 0",
       "too deeply-nested"},
      {"super-self.bin", "Later", "(x = 1)", 0, NULL, NULL},
  };
  size_t i;
  for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    char path[512];
    char label[128];
    capnp_dyn_t *d = NULL;
    int rc;
    const char *err = "";
    snprintf(label, sizeof(label), "%s %s", rows[i].bin, rows[i].name);
    join_path(path, sizeof(path), dir, rows[i].bin);
    rc = load_dyn(path, &d);
    if (rc != 0) {
      fail(label, "init failed");
      capnp_dyn_free(d);
      continue;
    }
    decode(d, rows[i].name, rows[i].text, &rc, &err);
    if (rows[i].kind == 0)
      expect_ok(label, rc, err);
    else if (rows[i].kind == 1) {
      if (rc == 0 || !err || strcmp(err, "unknown type") != 0)
        fail(label, err && err[0] ? err : "interface omitted");
    } else if (rc == 0 || !has_both(err, rows[i].a, rows[i].b) ||
               !strstr(err, "no schema node loaded")) {
      fail(label, err && err[0] ? err : "missing error");
    }
    if (rows[i].kind == 2 && rows[i].bin[6] == 'i' &&
        strstr(err, "kind of declaration changed"))
      fail(label, err);
    if (rows[i].kind == 2 && rows[i].a && strstr(rows[i].a, "out-of-bounds") &&
        (!err || !strstr(err, "regardless of schema")))
      fail(label, "bounds text clipped");
    capnp_dyn_free(d);
  }
}

/* A short Brand.Scope is bind. The struct loaded beside it stays.
 * sameid gives both nodes one id; the struct is the node that remains. */
static void check_scope(const char *dir) {
  static const struct {
    const char *bin;
    const char *a;
    const char *b;
  } rows[] = {
      {"scope-d0-bit.bin", "Found bit list", "no longer supported"},
      {"scope-d1-bit.bin", "Found bit list", "no longer supported"},
      {"scope-d1-oob.bin", "out-of-bounds list pointer", "totalWords"},
      {"scope-d1-far0.bin", "[0 != nullptr]", "far pointer to unknown segment"},
      {"scope-d1-farbit.bin", "Found bit list", "no longer supported"},
      {"scope-far-bit.bin", "Found bit list", "no longer supported"},
      {"scope-dfar-bit.bin", "Found bit list", "no longer supported"},
      {"scope-sameid-bit.bin", "Found bit list", "no longer supported"},
      {"scope-inherit-oob.bin", "out-of-bounds struct pointer",
       "boundsCheck(segment, ptr, ref->structRef.wordSize())"},
      {"scope-inherit-far.bin", "out-of-bounds far pointer", "padWords"},
  };
  size_t i;
  for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    char path[512];
    char label[128];
    capnp_dyn_t *d = NULL;
    int rc;
    const char *err = "";
    snprintf(label, sizeof(label), "%s BadIface", rows[i].bin);
    join_path(path, sizeof(path), dir, rows[i].bin);
    if (load_dyn(path, &d) != 0) {
      fail(label, "init failed");
      capnp_dyn_free(d);
      continue;
    }
    decode(d, "BadIface", "()", &rc, &err);
    if (rc == 0 || !has_both(err, rows[i].a, rows[i].b) ||
        !strstr(err, "no schema node loaded"))
      fail(label, err && err[0] ? err : "missing error");
    if (rows[i].a && strstr(rows[i].a, "out-of-bounds") &&
        (!err || !strstr(err, "regardless of schema")))
      fail(label, "bounds text clipped");
    snprintf(label, sizeof(label), "%s Later", rows[i].bin);
    decode(d, "Later", "(x = 1)", &rc, &err);
    expect_ok(label, rc, err);
    capnp_dyn_free(d);
  }
}

/* Replace one word. More than one match is a different message than the
 * one measured against Cap'n Proto C++ 1.4.0. */
static int patch_exact(uint8_t *b, size_t n, uint64_t from, uint64_t to) {
  size_t i;
  int hits = 0;
  for (i = 0; i + 8 <= n; i += 8) {
    uint64_t w;
    memcpy(&w, b + i, 8);
    if (w != from)
      continue;
    if (hits == 0)
      memcpy(b + i, &to, 8);
    hits++;
  }
  return hits;
}

/* Void list pointer: kind 1, element size 0, count in bits 35 and up.
 * The low 35 bits (offset and kind) stay as they are in the file. */
static int patch_void(uint8_t *b, size_t n, uint32_t from, uint32_t to) {
  size_t i;
  int hits = 0;
  for (i = 0; i + 8 <= n; i += 8) {
    uint64_t w, nw;
    memcpy(&w, b + i, 8);
    if ((w & 7ull) != 1ull || ((w >> 32) & 7ull) != 0ull)
      continue;
    if (((w >> 35) & 0x1fffffffull) != from)
      continue;
    nw = (w & ((1ull << 35) - 1ull)) | ((uint64_t)to << 35);
    if (hits == 0)
      memcpy(b + i, &nw, 8);
    hits++;
  }
  return hits;
}

static int load_buf(const uint8_t *buf, size_t n, capnp_dyn_t **out) {
  *out = NULL;
  return capnp_dyn_init(out, buf, n);
}

/* drop is the first count SchemaLoader::load rejects at the default
 * limit of 8388608 words. Counts from drop minus 3 through drop plus 3
 * must keep or omit the interface the same way. A kept interface decodes
 * as unknown type. An omitted one reports the traversal limit. Annotation
 * values use the same rule at count 3 (kept) and 20000000 (omitted). */
static void check_sweep(const char *dir) {
  static const struct {
    const char *bin;
    uint32_t base;
    int zcomp;
    uint32_t drop;
    int later;
  } forms[] = {
      {"super-void8388597.bin", 8388597u, 0, 8388598u, 0},
      {"super-farvoid8388595.bin", 8388595u, 0, 8388596u, 0},
      {"super-dfarvoid8388593.bin", 8388593u, 0, 8388594u, 0},
      {"scope-inh-void8388577.bin", 8388577u, 0, 8388578u, 1},
      {"scope-inh-farvoid8388577.bin", 8388577u, 0, 8388576u, 1},
      {"super-zcomp8388584.bin", 8388584u, 1, 8388597u, 0},
      {"super-farzcomp8388584.bin", 8388584u, 1, 8388595u, 0},
      {"super-dfarzcomp8388583.bin", 8388583u, 1, 8388593u, 0},
      {"scope-inh-zcomp8388577.bin", 8388577u, 1, 8388577u, 1},
  };
  static const struct {
    const char *bin;
    uint32_t base;
    int zcomp;
  } anns[] = {
      {"ann-void.bin", 3u, 0},
      {"ann-farvoid.bin", 3u, 0},
      {"ann-dfarvoid.bin", 3u, 0},
      {"ann-farzcomp.bin", 3u, 1},
  };
  static const uint32_t ann_n[] = {3u, 20000000u};
  size_t i, a, k;
  for (i = 0; i < sizeof(forms) / sizeof(forms[0]); i++) {
    char path[512];
    uint8_t *orig = NULL;
    size_t n = 0;
    uint32_t c;
    join_path(path, sizeof(path), dir, forms[i].bin);
    if (read_file(path, &orig, &n)) {
      fail(forms[i].bin, "read");
      continue;
    }
    for (c = forms[i].drop - 3u; c <= forms[i].drop + 3u; c++) {
      char label[160];
      uint8_t *buf;
      capnp_dyn_t *d = NULL;
      int rc, hits;
      const char *err = "";
      int keep = c < forms[i].drop;
      snprintf(label, sizeof(label), "%s %u", forms[i].bin, c);
      buf = (uint8_t *)malloc(n);
      if (!buf) {
        fail(label, "alloc");
        break;
      }
      memcpy(buf, orig, n);
      if (forms[i].zcomp)
        hits = patch_exact(buf, n, (uint64_t)forms[i].base << 2,
                           (uint64_t)c << 2);
      else
        hits = patch_void(buf, n, forms[i].base, c);
      if (hits != 1) {
        fail(label, "patch");
        free(buf);
        break;
      }
      if (load_buf(buf, n, &d) != 0) {
        fail(label, "init failed");
        capnp_dyn_free(d);
        free(buf);
        continue;
      }
      decode(d, "BadIface", "()", &rc, &err);
      if (keep) {
        if (rc == 0 || !err || strcmp(err, "unknown type") != 0)
          fail(label, err && err[0] ? err : "interface omitted");
      } else if (rc == 0 ||
                 !has_both(err, "Exceeded message traversal limit",
                           "ReaderOptions") ||
                 !strstr(err, "no schema node loaded")) {
        fail(label, err && err[0] ? err : "missing error");
      }
      /* One limiter for the message. Keeping the interface spends the
       * amplification, and the struct beside it is then omitted. Dropping
       * the interface leaves that struct loaded. */
      if (forms[i].later) {
        char later[192];
        snprintf(later, sizeof(later), "%s Later", label);
        decode(d, "Later", "(x = 1)", &rc, &err);
        if (keep) {
          if (rc == 0)
            fail(later, "struct stayed loaded");
        } else {
          expect_ok(later, rc, err);
        }
      }
      capnp_dyn_free(d);
      free(buf);
    }
    free(orig);
  }
  for (a = 0; a < sizeof(anns) / sizeof(anns[0]); a++) {
    char path[512];
    uint8_t *orig = NULL;
    size_t n = 0;
    join_path(path, sizeof(path), dir, anns[a].bin);
    if (read_file(path, &orig, &n)) {
      fail(anns[a].bin, "read");
      continue;
    }
    for (k = 0; k < sizeof(ann_n) / sizeof(ann_n[0]); k++) {
      char label[160];
      uint8_t *buf;
      capnp_dyn_t *d = NULL;
      int rc, hits;
      const char *err = "";
      uint32_t c = ann_n[k];
      int keep = c == 3u;
      snprintf(label, sizeof(label), "%s %u", anns[a].bin, c);
      buf = (uint8_t *)malloc(n);
      if (!buf) {
        fail(label, "alloc");
        break;
      }
      memcpy(buf, orig, n);
      if (anns[a].zcomp)
        hits = patch_exact(buf, n, (uint64_t)anns[a].base << 2, (uint64_t)c << 2);
      else
        hits = patch_void(buf, n, anns[a].base, c);
      if (hits != 1) {
        fail(label, "patch");
        free(buf);
        break;
      }
      if (load_buf(buf, n, &d) != 0) {
        fail(label, "init failed");
        capnp_dyn_free(d);
        free(buf);
        continue;
      }
      decode(d, "BadIface", "()", &rc, &err);
      if (keep) {
        if (rc == 0 || !err || strcmp(err, "unknown type") != 0)
          fail(label, err && err[0] ? err : "interface omitted");
      } else if (rc == 0 ||
                 !has_both(err, "Exceeded message traversal limit",
                           "ReaderOptions") ||
                 !strstr(err, "no schema node loaded")) {
        fail(label, err && err[0] ? err : "missing error");
      }
      capnp_dyn_free(d);
      free(buf);
    }
    free(orig);
  }
}

static int proc_kb(const char *file, const char *tag, const char *key) {
  FILE *f = fopen(file, "r");
  char line[768];
  int on = tag == NULL, kb = -1;
  size_t kn;
  if (!f)
    return -1;
  kn = strlen(key);
  while (fgets(line, sizeof(line), f)) {
    if (tag && strstr(line, tag))
      on = 1;
    else if (on && strncmp(line, key, kn) == 0) {
      sscanf(line + kn, " %d", &kb);
      break;
    }
  }
  fclose(f);
  return kb;
}

/* Count in a child so the parent's pages stay out of the sample. */
static int load_rss(const char *path, int *stack, int *anon) {
  int fd[2], st = 0;
  pid_t pid;
  char buf[64];
  ssize_t n;
  *stack = *anon = -1;
  if (pipe(fd) != 0)
    return -1;
  if ((pid = fork()) < 0) {
    close(fd[0]);
    close(fd[1]);
    return -1;
  }
  if (pid == 0) {
    uint8_t *b = NULL;
    size_t bn = 0;
    capnp_dyn_t *d = NULL;
    int len;
    close(fd[0]);
    if (read_file(path, &b, &bn) != 0 || capnp_dyn_init(&d, b, bn) != 0)
      _exit(2);
    len = snprintf(buf, sizeof(buf), "%d %d\n",
                   proc_kb("/proc/self/smaps", "[stack]", "Rss:"),
                   proc_kb("/proc/self/status", NULL, "RssAnon:"));
    if (len < 1 || write(fd[1], buf, (size_t)len) < 0)
      _exit(2);
    capnp_dyn_free(d);
    free(b);
    _exit(0);
  }
  close(fd[1]);
  n = read(fd[0], buf, sizeof(buf) - 1);
  close(fd[0]);
  if (n > 0) {
    buf[n] = 0;
    sscanf(buf, "%d %d", stack, anon);
  }
  return waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) ? -1 : 0;
}

/* 32-deep brand nesting stays on the shallow stack and within one anonymous
 * page of it. A copied thread image shows up as those extra pages. */
static void check_brand_rss(const char *dir) {
  char deep[512], shallow[512], why[96];
  int dst, dan, sst, san;
  join_path(deep, sizeof(deep), dir, "brand-depth-32.bin");
  join_path(shallow, sizeof(shallow), dir, "super-c.bin");
  if (load_rss(deep, &dst, &dan) || load_rss(shallow, &sst, &san)) {
    fail("brand-rss", "sample");
    return;
  }
  if (dst <= 0 || sst <= 0 || dst > sst || dst > 32 || dan <= 0 || san <= 0 ||
      dan > san + 16) {
    snprintf(why, sizeof(why), "stack %d %d anon %d %d", dst, sst, dan, san);
    fail("brand-rss", why);
  }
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
  check_super(dir);
  check_scope(dir);
  check_sweep(dir);
  check_brand_rss(dir);
  if (g_fail) {
    fprintf(stderr, "schema parity failed\n");
    return 1;
  }
  printf("schema parity ok\n");
  return 0;
}
