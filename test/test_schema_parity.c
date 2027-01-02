#include <capnp-janet/capnp_dyn.h>

/* Loads each node as its own SchemaLoader::load call would, so every
 * node's check can be read. capnp_dyn_init fails on the first. Zero
 * copy_on leaves out the copy's second charge of a composite list. */
int capnp_dyn_init_copy(capnp_dyn_t **out, const uint8_t *request, size_t len,
                        int copy_on);
int capnp_dyn_init_limit(capnp_dyn_t **out, const uint8_t *request, size_t len,
                         uint64_t traversal_words, int deep_values, char *err,
                         size_t err_len);
#include <capnp-janet/capnp_pointer.h>
#include <capnp-janet/capnp_transport.h>
#include "wire_words.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_fail;
static int count_void;
static uint64_t void_reads;
/* Superclass count of the first interface in check_super_dups. */
#define SUPERS_N 4093u
static int count_supers;
static uint64_t super_reads;

int __real_capnp_list_get_struct(const capnp_ptr_t *list, uint32_t index,
                                 capnp_ptr_t *out);

int __wrap_capnp_list_get_struct(const capnp_ptr_t *list, uint32_t index,
                                 capnp_ptr_t *out) {
  if (count_void && list && list->kind == CAPNP_PK_LIST &&
      list->esize == CAPNP_SZ_VOID && list->count == 4200000u)
    void_reads++;
  if (count_supers && list && list->kind == CAPNP_PK_LIST &&
      list->esize == CAPNP_SZ_COMPOSITE && list->count == SUPERS_N)
    super_reads++;
  return __real_capnp_list_get_struct(list, index, out);
}

static int count_calloc;
static uint64_t calloc_bytes;

void *__real_calloc(size_t n, size_t size);

void *__wrap_calloc(size_t n, size_t size) {
  if (count_calloc && size && n <= UINT64_MAX / size)
    calloc_bytes += (uint64_t)n * size;
  return __real_calloc(n, size);
}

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
  rc = capnp_dyn_init_copy(out, buf, n, 1);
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

/* The node failed SchemaLoader validation. @text is the 1.6.1
 * exception description, from loading the fixture node with
 * capnp::SchemaLoader::load in Cap'n Proto C++ 1.6.1. */
static void expect_reject(const char *name, int rc, const char *err,
                          const char *text) {
  static const char prefix[] = "no schema node loaded; ";
  if (rc == 0 || !err || strncmp(err, prefix, sizeof(prefix) - 1) != 0 ||
      strcmp(err + sizeof(prefix) - 1, text) != 0)
    fail(name, err && err[0] ? err : "node still loaded");
}

static void join_path(char *dst, size_t n, const char *dir, const char *file) {
  snprintf(dst, n, "%s/%s", dir, file);
}

/* G1: a wrapped discriminant offset is rejected. SlotS still decodes. */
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
  expect_reject("g1", rc, err,
                "expected (static_cast<uint64_t>(structNode."
                "getDiscriminantOffset()) + 1) * 16 <= dataSizeInBits "
                "[68719476736 <= 64]; union discriminant is out-of-bounds");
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
  expect_reject("g2 union", rc, err,
                "expected structNode.getDiscriminantCount() != 1 [1 != 1]; "
                "union must have at least two members");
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
  expect_reject("g3 slots", rc, err, "duplicate name; name = x");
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
  expect_reject("g4 slots", rc, err,
                "expected field.getCodeOrder() < sawCodeOrder.size() && "
                "!sawCodeOrder[field.getCodeOrder()]; invalid codeOrder");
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
  expect_reject("g5 slots", rc, err,
                "expected fieldBits * (offset + 1) <= dataSizeInBits && "
                "fieldIsPointer * (offset + 1) <= pointerCount; field offset "
                "out-of-bounds; offset = 100; dataSizeInBits = 64; "
                "pointerCount = 0");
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
  expect_reject("g6", rc, err, "duplicate name; name = cyan");
  decode(d, "SlotS", "(x = 1, y = 2)", &rc, &err);
  expect_ok("g6 slots", rc, err);
  capnp_dyn_free(d);
}

/* G10: a wrapped field offset is rejected. UnionU still decodes. */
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
  expect_reject("g10", rc, err,
                "expected fieldBits * (offset + 1) <= dataSizeInBits && "
                "fieldIsPointer * (offset + 1) <= pointerCount; field offset "
                "out-of-bounds; offset = 4294967295; dataSizeInBits = 64; "
                "pointerCount = 0");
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

/* WideParent: one data word, value 7. Cap'n Proto C++ 1.6.1. */
static const uint8_t k_word7[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
/* NestOuter grows to one data word so the value 7 stays in that word. */
static const uint8_t k_nest7[] = {
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
/* Deep grows to one data word and one pointer. The text is "hi". */
static const uint8_t k_deep_hi[] = {
    0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x68, 0x69, 0x00, 0x00,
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
  expect_wire("Deep", rc, err, msg, mn, k_deep_hi, sizeof(k_deep_hi));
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
 * 1.6.1. A kept interface is not a struct, so decode reports unknown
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
      /* SchemaLoader 1.6.1 over this request read with nestingLimit
       * 1 << 30 loads both nodes. */
      {"brand-depth-32.bin", "BadIface", "()", 1, NULL, NULL},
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
      /* SchemaLoader 1.6.1 over this request read with the default
       * ReaderOptions. */
      {"ann-nest21.bin", "BadIface", "()", 2, "nestingLimit > 0",
       "too deeply-nested"},
      {"super-self.bin", "BadIface", "()", 2, "nestingLimit > 0",
       "too deeply-nested"},
      {"super-self.bin", "Later", "(x = 1)", 0, NULL, NULL},
      {"synth-dfar-past.bin", "BadIface", "()", 1, NULL, NULL},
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
 * one measured against Cap'n Proto C++ 1.6.1. */
static int patch_exact(uint8_t *b, size_t n, uint64_t from, uint64_t to) {
  size_t i;
  int hits = 0;
  for (i = 0; i + 8 <= n; i += 8) {
    uint64_t w;
    w = capnp_load_le64(b + i);
    if (w != from)
      continue;
    if (hits == 0)
      capnp_store_le64(b + i, to);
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
    w = capnp_load_le64(b + i);
    if ((w & 7ull) != 1ull || ((w >> 32) & 7ull) != 0ull)
      continue;
    if (((w >> 35) & 0x1fffffffull) != from)
      continue;
    nw = (w & ((1ull << 35) - 1ull)) | ((uint64_t)to << 35);
    if (hits == 0)
      capnp_store_le64(b + i, nw);
    hits++;
  }
  return hits;
}

static int load_buf(const uint8_t *buf, size_t n, capnp_dyn_t **out) {
  *out = NULL;
  return capnp_dyn_init_copy(out, buf, n, 1);
}

static int load_buf_copy(const uint8_t *buf, size_t n, capnp_dyn_t **out,
                         int copy_on) {
  *out = NULL;
  return capnp_dyn_init_copy(out, buf, n, copy_on);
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
      {"ann-void.bin", 3u, 0, 8388590u, 0},
      {"ann-farvoid.bin", 3u, 0, 8388588u, 0},
      {"ann-dfarvoid.bin", 3u, 0, 8388586u, 0},
      {"ann-farzcomp.bin", 3u, 1, 8388587u, 0},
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
    if (read_file(path, &b, &bn) != 0 || capnp_dyn_init_copy(&d, b, bn, 1) != 0)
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

/* A kept struct decodes. A kept interface or const is exactly "unknown
 * type". A rejection carries both substrings and the loader prefix. */
static void expect_node_copy(const char *label, const uint8_t *buf, size_t n,
                             int mode, const char *a, const char *b,
                             int copy_on) {
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  if (load_buf_copy(buf, n, &d, copy_on) != 0) {
    fail(label, "init failed");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "BadIface", "()", &rc, &err);
  if (mode == 0)
    expect_ok(label, rc, err);
  else if (mode == 1) {
    if (rc == 0 || !err || strcmp(err, "unknown type") != 0)
      fail(label, err && err[0] ? err : "interface omitted");
  } else if (rc == 0 || !has_both(err, a, b) ||
             !strstr(err, "no schema node loaded")) {
    fail(label, err && err[0] ? err : "missing error");
  } else if (a && strstr(a, "out-of-bounds") &&
             !strstr(err, "regardless of schema")) {
    fail(label, "bounds text clipped");
  }
  capnp_dyn_free(d);
}

static void expect_node(const char *label, const uint8_t *buf, size_t n,
                        int mode, const char *a, const char *b) {
  expect_node_copy(label, buf, n, mode, a, b, 1);
}

/* Live 1.6.1 SchemaLoader::load on these bases. es < 0 is a struct
 * pointer (empty, then one data word). Element size 7 is the struct
 * list's own size, so only a struct slot and the nodes list include it. */
static void kind_outcome(int slot, int es, int count, int *mode, const char **a,
                         const char **b) {
  *a = NULL;
  *b = NULL;
  *mode = slot == 2 ? 0 : 1;
  if (slot == 4) {
    if (es < 0)
      return;
    *mode = 2;
    *a = "WirePointer::STRUCT";
    *b = "[1 == 0]";
    return;
  }
  if (es < 0) {
    *mode = 2;
    *a = "WirePointer::LIST";
    *b = "[0 == 1]";
    return;
  }
  if (es == CAPNP_SZ_BIT) {
    *mode = 2;
    *a = "Found bit list";
    *b = "no longer supported";
    return;
  }
  if (slot == 0 && es == CAPNP_SZ_PTR && count == 1) {
    *mode = 2;
    *a = "out-of-bounds struct pointer";
    *b = "boundsCheck(segment, ptr, ref->structRef.wordSize())";
    return;
  }
  if (slot == 3 && es == CAPNP_SZ_PTR && count == 1) {
    *mode = 2;
    *a = "out-of-bounds struct pointer";
    *b = "boundsCheck(segment, ptr, ref->structRef.wordSize())";
    return;
  }
  if (slot == 0 && count == 1) {
    *mode = 2;
    *a = "node.getIsGeneric()";
    *b = "isGeneric must be true";
  }
}

static void check_kind(const char *dir) {
  static const struct {
    const char *file;
    uint32_t at;
    uint64_t was;
    int slot;
  } slots[] = {
      {"kind-params.bin", 144u, 0x0000000700000011ull, 0},
      {"kind-methods.bin", 128u, 0x0000000700000015ull, 1},
      {"kind-fields.bin", 128u, 0x0000000700000015ull, 2},
      {"kind-scopes.bin", 200u, 0x0000000700000001ull, 3},
      {"kind-const.bin", 136u, 0ull, 4},
      {"kind-nodes.bin", 16u, 0x000000670000000dull, 5},
  };
  static const char *es_name[] = {"void", "bit", "byte", "two",
                                  "four", "eight", "ptr", "comp"};
  size_t s;
  for (s = 0; s < sizeof(slots) / sizeof(slots[0]); s++) {
    char path[512];
    uint8_t *orig = NULL;
    size_t n = 0, i;
    int es, count, hi;
    uint64_t was = 0;
    join_path(path, sizeof(path), dir, slots[s].file);
    if (read_file(path, &orig, &n) || n < (size_t)slots[s].at + 8u) {
      fail(slots[s].file, "read");
      free(orig);
      continue;
    }
    was = capnp_load_le64(orig + slots[s].at);
    if (was != slots[s].was) {
      fail(slots[s].file, "slot word");
      free(orig);
      continue;
    }
    hi = (slots[s].slot == 4 || slots[s].slot == 5) ? 8 : 7;
    for (es = 0; es < hi; es++) {
      for (count = 0; count <= 1; count++) {
        char label[96];
        uint8_t *buf = (uint8_t *)malloc(n);
        uint64_t w = capnp_wp_make_list(0, es, (uint32_t)count);
        int mode;
        const char *a, *b;
        snprintf(label, sizeof(label), "%s %s/%d", slots[s].file, es_name[es],
                 count);
        if (!buf) {
          fail(label, "alloc");
          continue;
        }
        memcpy(buf, orig, n);
        capnp_store_le64(buf + slots[s].at, w);
        kind_outcome(slots[s].slot, es, count, &mode, &a, &b);
        expect_node(label, buf, n, mode, a, b);
        free(buf);
      }
    }
    for (i = 0; i < 2; i++) {
      char label[96];
      uint8_t *buf = (uint8_t *)malloc(n);
      uint64_t w = i == 0 ? capnp_wp_make_struct(-1, 0, 0)
                          : capnp_wp_make_struct(0, 1, 0);
      int mode;
      const char *a, *b;
      snprintf(label, sizeof(label), "%s %s", slots[s].file,
               i == 0 ? "empty-struct" : "struct1");
      if (!buf) {
        fail(label, "alloc");
        continue;
      }
      memcpy(buf, orig, n);
      capnp_store_le64(buf + slots[s].at, w);
      kind_outcome(slots[s].slot, -1, 0, &mode, &a, &b);
      expect_node(label, buf, n, mode, a, b);
      free(buf);
    }
    free(orig);
  }
}

static uint64_t obj_at(const char *obj, int32_t off) {
  if (strcmp(obj, "zstruct") == 0)
    return capnp_wp_make_struct(off, 0, 0);
  if (strcmp(obj, "struct1") == 0)
    return capnp_wp_make_struct(off, 1, 0);
  if (strcmp(obj, "void1") == 0)
    return capnp_wp_make_list(off, CAPNP_SZ_VOID, 1);
  if (strcmp(obj, "byte0") == 0)
    return capnp_wp_make_list(off, CAPNP_SZ_BYTE, 0);
  return capnp_wp_make_list(off, CAPNP_SZ_COMPOSITE, 0);
}

static uint64_t dfar_tag(const char *obj) {
  if (strcmp(obj, "zstruct") == 0)
    return capnp_wp_make_struct(-1, 0, 0);
  if (strcmp(obj, "struct1") == 0)
    return capnp_wp_make_struct(0, 1, 0);
  return obj_at(obj, 0);
}

static uint8_t *flat_segs(const uint8_t *one, uint32_t n0,
                          const uint64_t *const *extra, const uint32_t *en,
                          unsigned nx, size_t *out_n) {
  unsigned nseg = 1u + nx, ntable = 1u + nseg, i;
  size_t body = n0, off;
  uint8_t *out;
  if (ntable % 2u)
    ntable++;
  for (i = 0; i < nx; i++)
    body += en[i];
  out = (uint8_t *)calloc(1, (size_t)ntable * 4u + body * 8u);
  if (!out)
    return NULL;
  capnp_store_le32(out, nseg - 1u);
  capnp_store_le32(out + 4, n0);
  for (i = 0; i < nx; i++)
    capnp_store_le32(out + (2u + i) * 4u, en[i]);
  off = (size_t)ntable * 4u;
  memcpy(out + off, one + 8, (size_t)n0 * 8u);
  off += (size_t)n0 * 8u;
  for (i = 0; i < nx; i++) {
    if (en[i])
      store_words(out + off, extra[i], en[i]);
    off += (size_t)en[i] * 8u;
  }
  *out_n = off;
  return out;
}

static void place_outcome(const char *obj, const char *pos, const char *kind,
                          const char **a, const char **b) {
  *a = NULL;
  *b = NULL;
  if (strcmp(pos, "zseg") == 0) {
    /* A single far and a double-far content segment use different
     * followFars phrases. Each phrase has to be the one for that case. */
    if (strcmp(kind, "dfar") == 0) {
      *a = "expected newSegment != nullptr";
      *b = "double-far pointer to unknown segment";
    } else {
      *a = "expected segment != nullptr";
      *b = "far pointer to unknown segment";
    }
    return;
  }
  if (strcmp(pos, "inside") == 0 || strcmp(pos, "max") == 0)
    return;
  if (strcmp(obj, "struct1") == 0) {
    *a = "out-of-bounds struct pointer";
    *b = "boundsCheck(segment, ptr, ref->structRef.wordSize())";
  } else if (strcmp(obj, "zcomp") == 0) {
    *a = "out-of-bounds list pointer";
    *b = "wordCount + POINTER_SIZE_IN_WORDS";
  }
}

/* Pointer kind by object size by position, on the annotation value of
 * kind-ann.bin. A zero-size object at the segment end and one word past
 * it is kept. A one-word struct or a composite tag there is not. A
 * content segment of zero words is an unknown segment. */
static void check_place(const char *dir) {
  static const char *kinds[] = {"near", "far", "dfar"};
  static const char *objs[] = {"zstruct", "struct1", "void1", "byte0", "zcomp"};
  static const char *poss[] = {"inside", "end", "past"};
  char path[512];
  uint8_t *base = NULL;
  size_t n = 0;
  uint32_t n0 = 0, vp, at = 200;
  uint64_t was = 0;
  size_t k, o, p;
  join_path(path, sizeof(path), dir, "kind-ann.bin");
  if (read_file(path, &base, &n) || n < at + 8u) {
    fail("kind-ann", "read");
    free(base);
    return;
  }
  n0 = capnp_load_le32(base + 4);
  was = capnp_load_le64(base + at);
  vp = (at - 8u) / 8u;
  if (was != 0x0001000200000004ull || n0 <= vp) {
    fail("kind-ann", "slot word");
    free(base);
    return;
  }
  for (k = 0; k < 3; k++) {
    for (o = 0; o < 5; o++) {
      for (p = 0; p < 3; p++) {
        char label[96];
        uint8_t *msg = NULL;
        size_t mn = 0;
        int mode;
        const char *a, *b;
        int zcomp = strcmp(objs[o], "zcomp") == 0;
        int32_t off;
        snprintf(label, sizeof(label), "%s %s %s", kinds[k], objs[o], poss[p]);
        place_outcome(objs[o], poss[p], kinds[k], &a, &b);
        mode = a ? 2 : 1;
        if (strcmp(kinds[k], "near") == 0) {
          uint32_t seglen = (uint32_t)vp + (zcomp && p != 0 ? 1u : 2u);
          off = zcomp ? (p == 2 ? 1 : 0) : (p == 0 ? -1 : (int32_t)p);
          msg = (uint8_t *)calloc(1, 8u + (size_t)seglen * 8u);
          if (!msg) {
            fail(label, "alloc");
            continue;
          }
          mn = 8u + (size_t)seglen * 8u;
          memcpy(msg, base, mn < n ? mn : n);
          capnp_store_le32(msg + 4, seglen);
          {
            uint64_t w = obj_at(objs[o], off);
            capnp_store_le64(msg + at, w);
          }
          if (zcomp && p == 0) {
            uint64_t z = 0;
            capnp_store_le64(msg + 8u + ((size_t)vp + 1u) * 8u, z);
          }
        } else if (strcmp(kinds[k], "far") == 0) {
          uint64_t seg[3];
          uint32_t sn;
          const uint64_t *ep[1];
          uint32_t en[1];
          uint8_t *patched = (uint8_t *)malloc(n);
          uint64_t slot = capnp_wp_make_far(0, 0, 1);
          if (!patched) {
            fail(label, "alloc");
            continue;
          }
          memcpy(patched, base, n);
          capnp_store_le64(patched + at, slot);
          if (zcomp) {
            seg[0] = obj_at(objs[o], p == 2 ? 1 : 0);
            seg[1] = 0;
            sn = p == 0 ? 2u : 1u;
          } else {
            off = p == 0 ? 1 : (int32_t)p;
            seg[0] = obj_at(objs[o], off);
            seg[1] = 0;
            seg[2] = 0;
            sn = p == 0 ? 3u : 2u;
          }
          ep[0] = seg;
          en[0] = sn;
          msg = flat_segs(patched, n0, ep, en, 1, &mn);
          free(patched);
        } else {
          uint64_t pad[2];
          uint64_t content = 0;
          uint32_t coff = p == 0 ? 0u : p == 1 ? 1u : 2u;
          const uint64_t *ep[2];
          uint32_t en[2];
          uint8_t *patched = (uint8_t *)malloc(n);
          uint64_t slot = capnp_wp_make_far(1, 0, 1);
          if (!patched) {
            fail(label, "alloc");
            continue;
          }
          memcpy(patched, base, n);
          capnp_store_le64(patched + at, slot);
          pad[0] = capnp_wp_make_far(0, coff, 2);
          pad[1] = dfar_tag(objs[o]);
          ep[0] = pad;
          en[0] = 2;
          ep[1] = &content;
          en[1] = 1;
          msg = flat_segs(patched, n0, ep, en, 2, &mn);
          free(patched);
        }
        if (!msg) {
          fail(label, "build");
          continue;
        }
        expect_node(label, msg, mn, mode, a, b);
        free(msg);
      }
    }
  }
  for (k = 1; k < 3; k++) {
    for (o = 0; o < 5; o++) {
      char label[96];
      uint8_t *patched = (uint8_t *)malloc(n);
      uint8_t *msg;
      size_t mn = 0;
      const char *a, *b;
      uint64_t slot = capnp_wp_make_far(k == 2, 0, 1);
      snprintf(label, sizeof(label), "%s %s zseg", kinds[k], objs[o]);
      place_outcome(objs[o], "zseg", kinds[k], &a, &b);
      if (!patched) {
        fail(label, "alloc");
        continue;
      }
      memcpy(patched, base, n);
      capnp_store_le64(patched + at, slot);
      if (k == 1) {
        const uint64_t *ep[1];
        uint32_t en[1];
        uint64_t dummy = 0;
        ep[0] = &dummy;
        en[0] = 0;
        msg = flat_segs(patched, n0, ep, en, 1, &mn);
      } else {
        uint64_t pad[2];
        const uint64_t *ep[2];
        uint32_t en[2];
        uint64_t dummy = 0;
        pad[0] = capnp_wp_make_far(0, 0, 2);
        pad[1] = dfar_tag(objs[o]);
        ep[0] = pad;
        en[0] = 2;
        ep[1] = &dummy;
        en[1] = 0;
        msg = flat_segs(patched, n0, ep, en, 2, &mn);
      }
      free(patched);
      if (!msg) {
        fail(label, "build");
        continue;
      }
      expect_node(label, msg, mn, 2, a, b);
      free(msg);
    }
  }
  for (o = 0; o < 5; o++) {
    char label[96];
    uint8_t *patched;
    uint8_t *msg;
    size_t mn = 0;
    uint64_t pad[2], content = 0;
    const uint64_t *ep[2];
    uint32_t en[2];
    const char *a, *b;
    if (strcmp(objs[o], "zstruct") != 0 && strcmp(objs[o], "byte0") != 0)
      continue;
    snprintf(label, sizeof(label), "dfar %s max", objs[o]);
    patched = (uint8_t *)malloc(n);
    if (!patched) {
      fail(label, "alloc");
      continue;
    }
    memcpy(patched, base, n);
    {
      uint64_t slot = capnp_wp_make_far(1, 0, 1);
      capnp_store_le64(patched + at, slot);
    }
    pad[0] = capnp_wp_make_far(0, 0x1fffffffu, 2);
    pad[1] = dfar_tag(objs[o]);
    ep[0] = pad;
    en[0] = 2;
    ep[1] = &content;
    en[1] = 1;
    msg = flat_segs(patched, n0, ep, en, 2, &mn);
    free(patched);
    place_outcome(objs[o], "max", "dfar", &a, &b);
    if (!msg) {
      fail(label, "build");
      continue;
    }
    expect_node(label, msg, mn, 1, a, b);
    free(msg);
  }
  free(base);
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

/* The annotation value in ann-farvoid.bin is the far pointer whose
 * landing word is a list. A node id can share those low bits, so the
 * landing is checked. Returns the word index in segment 0. */
static int value_far(const uint8_t *buf, size_t n, uint64_t **seg0, uint32_t *n0) {
  uint32_t nseg_m1, nseg, sizes[8], i, j;
  size_t off = 4, data;
  *seg0 = NULL;
  if (n < 8)
    return -1;
  nseg_m1 = capnp_load_le32(buf);
  nseg = nseg_m1 + 1u;
  if (nseg < 1u || nseg > 8u)
    return -1;
  for (i = 0; i < nseg; i++) {
    if (off + 4 > n)
      return -1;
    sizes[i] = capnp_load_le32(buf + off);
    off += 4;
  }
  if ((nseg % 2u) == 0)
    off += 4;
  data = off;
  if (sizes[0] == 0 || data + (size_t)sizes[0] * 8u > n)
    return -1;
  *n0 = sizes[0];
  *seg0 = (uint64_t *)malloc((size_t)sizes[0] * 8u);
  if (!*seg0)
    return -1;
  for (i = 0; i < sizes[0]; i++)
    (*seg0)[i] = capnp_load_le64(buf + data + (size_t)i * 8u);
  for (i = 0; i < sizes[0]; i++) {
    uint64_t w = (*seg0)[i], land = 0, tag = 0;
    uint32_t id, woff, need;
    int two;
    size_t land_off;
    if ((w & 3ull) != 2ull)
      continue;
    id = (uint32_t)(w >> 32);
    woff = (uint32_t)((w >> 3) & 0x1fffffffu);
    two = (int)((w >> 2) & 1ull);
    if (id == 0 || id >= nseg)
      continue;
    need = woff + (two ? 2u : 1u);
    if (need > sizes[id])
      continue;
    land_off = data;
    for (j = 0; j < id; j++)
      land_off += (size_t)sizes[j] * 8u;
    land_off += (size_t)woff * 8u;
    if (land_off + (two ? 16u : 8u) > n)
      continue;
    land = capnp_load_le64(buf + land_off);
    if (two)
      tag = capnp_load_le64(buf + land_off + 8);
    if (!two && (land & 3ull) == 1ull)
      return (int)i;
    if (two && (land & 3ull) == 2ull && (tag & 3ull) == 1ull)
      return (int)i;
  }
  free(*seg0);
  *seg0 = NULL;
  return -1;
}

/* Flat message: segment 0 from the fixture, then a far or double-far
 * list whose body is `words` zero words. The list count is the element
 * count for that body. */
static uint8_t *pack_body(uint64_t *seg0, uint32_t n0, int at, int mode, int es,
                          uint32_t words, size_t *out_n) {
  uint32_t count = words, n1, n2 = 0, nseg, ntable;
  size_t bytes, off;
  uint8_t *out;
  uint64_t slot, list;
  if (es == CAPNP_SZ_BYTE)
    count = words * 8u;
  else if (es == CAPNP_SZ_BIT)
    count = words * 64u;
  if (mode == 1) {
    nseg = 2;
    n1 = 1u + words;
    slot = capnp_wp_make_far(0, 0, 1);
    list = capnp_wp_make_list(0, es, count);
  } else {
    nseg = 3;
    n1 = 2;
    n2 = words;
    slot = capnp_wp_make_far(1, 0, 1);
    list = capnp_wp_make_list(0, es, count);
  }
  seg0[at] = slot;
  ntable = 1u + nseg;
  if (ntable % 2u)
    ntable++;
  bytes = (size_t)ntable * 4u + ((size_t)n0 + n1 + n2) * 8u;
  out = (uint8_t *)calloc(1, bytes);
  if (!out)
    return NULL;
  capnp_store_le32(out, nseg - 1u);
  capnp_store_le32(out + 4, n0);
  capnp_store_le32(out + 8, n1);
  if (nseg == 3)
    capnp_store_le32(out + 12, n2);
  off = (size_t)ntable * 4u;
  store_words(out + off, seg0, n0);
  off += (size_t)n0 * 8u;
  if (mode == 1) {
    capnp_store_le64(out + off, list);
  } else {
    uint64_t pad[2];
    pad[0] = capnp_wp_make_far(0, 0, 2);
    pad[1] = list;
    store_words(out + off, pad, 2);
  }
  *out_n = bytes;
  return out;
}

/* Cap'n Proto C++ 1.6.1 SchemaLoader::load on ann-farvoid.bin, with the
 * annotation value replaced by a far or double-far list. The first body
 * length it omits is 8388577 words for a far list and 8388576 words for
 * a double-far list. Byte, pointer, u64, and bit lists share that length.
 * The word under it is kept. The word over it is omitted. */
static void check_far_body(const char *dir) {
  static const struct {
    const char *name;
    int es;
  } kinds[] = {
      {"byte", CAPNP_SZ_BYTE},
      {"ptr", CAPNP_SZ_PTR},
      {"u64", CAPNP_SZ_EIGHT},
      {"bit", CAPNP_SZ_BIT},
  };
  char path[512];
  uint8_t *base = NULL;
  size_t n = 0;
  uint64_t *seg0 = NULL;
  uint32_t n0 = 0;
  int at, mode, k, step;
  join_path(path, sizeof(path), dir, "ann-farvoid.bin");
  if (read_file(path, &base, &n)) {
    fail("far-body", "read");
    return;
  }
  at = value_far(base, n, &seg0, &n0);
  if (at < 0 || !seg0) {
    fail("far-body", "value pointer");
    free(seg0);
    free(base);
    return;
  }
  for (mode = 1; mode <= 2; mode++) {
    uint32_t drop = mode == 1 ? 8388577u : 8388576u;
    for (k = 0; k < 4; k++) {
      for (step = -1; step <= 1; step++) {
        char label[96];
        uint32_t words = (uint32_t)((int)drop + step);
        uint8_t *msg;
        size_t mn = 0;
        snprintf(label, sizeof(label), "%s %s %u", mode == 1 ? "far" : "dfar",
                 kinds[k].name, words);
        msg = pack_body(seg0, n0, at, mode, kinds[k].es, words, &mn);
        if (!msg) {
          fail(label, "alloc");
          continue;
        }
        expect_node(label, msg, mn, step < 0 ? 1 : 2,
                    "Exceeded message traversal limit", "ReaderOptions");
        free(msg);
      }
    }
  }
  free(seg0);
  free(base);
}

/* Inline composite on the annotation value of ann-farvoid.bin. One data
 * word per element, element count 1, and `words` claimed body words.
 * mode 0 is near, 1 is far, 2 is double-far. */
static uint8_t *pack_comp(uint64_t *seg0, uint32_t n0, int at, int mode,
                          uint32_t words, size_t *out_n) {
  uint32_t nseg, n1 = 0, n2 = 0, ntable, seglen;
  size_t bytes, off;
  uint8_t *out;
  uint64_t list = capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, words);
  uint64_t tag = capnp_wp_make_struct(1, 1, 0);
  if (mode == 0) {
    nseg = 1;
    seglen = n0 + 1u + words;
    seg0[at] = list;
  } else if (mode == 1) {
    nseg = 2;
    n1 = 2u + words;
    seglen = n0;
    seg0[at] = capnp_wp_make_far(0, 0, 1);
  } else {
    nseg = 3;
    n1 = 2;
    n2 = 1u + words;
    seglen = n0;
    seg0[at] = capnp_wp_make_far(1, 0, 1);
  }
  ntable = 1u + nseg;
  if (ntable % 2u)
    ntable++;
  bytes = (size_t)ntable * 4u + ((size_t)seglen + n1 + n2) * 8u;
  out = (uint8_t *)calloc(1, bytes);
  if (!out)
    return NULL;
  capnp_store_le32(out, nseg - 1u);
  capnp_store_le32(out + 4, mode == 0 ? seglen : n0);
  if (nseg > 1)
    capnp_store_le32(out + 8, n1);
  if (nseg == 3)
    capnp_store_le32(out + 12, n2);
  off = (size_t)ntable * 4u;
  store_words(out + off, seg0, n0);
  off += (size_t)n0 * 8u;
  if (mode == 0) {
    capnp_store_le64(out + off, tag);
  } else if (mode == 1) {
    uint64_t head[2];
    head[0] = list;
    head[1] = tag;
    store_words(out + off, head, 2);
  } else {
    uint64_t pad[2];
    pad[0] = capnp_wp_make_far(0, 0, 2);
    pad[1] = list;
    store_words(out + off, pad, 2);
    off += 16;
    capnp_store_le64(out + off, tag);
  }
  *out_n = bytes;
  return out;
}

/* SchemaLoader::load keeps the lower claimed word count and omits the
 * next one. Near 4194294/4194295, far 4194293/4194294, double-far
 * 4194292/4194293. The omit row stays loaded when the copy's second
 * charge is removed. */
static void check_comp_slack(const char *dir) {
  static const struct {
    const char *name;
    int mode;
    uint32_t keep;
    uint32_t omit;
  } rows[] = {
      {"near", 0, 4194294u, 4194295u},
      {"far", 1, 4194293u, 4194294u},
      {"dfar", 2, 4194292u, 4194293u},
  };
  char path[512];
  uint8_t *base = NULL;
  size_t n = 0;
  uint64_t *seg0 = NULL;
  uint32_t n0 = 0;
  int at, i, pass;
  join_path(path, sizeof(path), dir, "ann-farvoid.bin");
  if (read_file(path, &base, &n)) {
    fail("comp-slack", "read");
    return;
  }
  at = value_far(base, n, &seg0, &n0);
  if (at < 0 || !seg0) {
    fail("comp-slack", "value pointer");
    free(seg0);
    free(base);
    return;
  }
  for (pass = 0; pass < 2; pass++) {
    for (i = 0; i < 3; i++) {
      uint32_t counts[2];
      int c;
      counts[0] = rows[i].keep;
      counts[1] = rows[i].omit;
      for (c = 0; c < 2; c++) {
        char label[96];
        uint8_t *msg;
        size_t mn = 0;
        int omit = c == 1 && pass == 0;
        snprintf(label, sizeof(label), "%s %u%s", rows[i].name, counts[c],
                 pass == 0 ? "" : " copy-off");
        msg = pack_comp(seg0, n0, at, rows[i].mode, counts[c], &mn);
        if (!msg) {
          fail(label, "alloc");
          continue;
        }
        expect_node_copy(label, msg, mn, omit ? 2 : 1,
                         "Exceeded message traversal limit", "ReaderOptions",
                         pass == 0);
        free(msg);
      }
    }
  }
  free(seg0);
  free(base);
}

/* Zero-size inline composite. `words` is the claimed word count and
 * `elems` is the element count in the tag. The segment holds the tag
 * and the claimed words. */
static uint8_t *pack_zcomp(uint64_t *seg0, uint32_t n0, int at, int mode,
                           uint32_t words, uint32_t elems, size_t *out_n) {
  uint32_t nseg, n1 = 0, n2 = 0, ntable, seglen;
  size_t bytes, off;
  uint8_t *out;
  uint64_t list = capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, words);
  uint64_t tag = capnp_wp_make_struct((int32_t)elems, 0, 0);
  if (mode == 0) {
    nseg = 1;
    seglen = n0 + 1u + words;
    seg0[at] = list;
  } else if (mode == 1) {
    nseg = 2;
    n1 = 2u + words;
    seglen = n0;
    seg0[at] = capnp_wp_make_far(0, 0, 1);
  } else {
    nseg = 3;
    n1 = 2;
    n2 = 1u + words;
    seglen = n0;
    seg0[at] = capnp_wp_make_far(1, 0, 1);
  }
  ntable = 1u + nseg;
  if (ntable % 2u)
    ntable++;
  bytes = (size_t)ntable * 4u + ((size_t)seglen + n1 + n2) * 8u;
  out = (uint8_t *)calloc(1, bytes);
  if (!out)
    return NULL;
  capnp_store_le32(out, nseg - 1u);
  capnp_store_le32(out + 4, mode == 0 ? seglen : n0);
  if (nseg > 1)
    capnp_store_le32(out + 8, n1);
  if (nseg == 3)
    capnp_store_le32(out + 12, n2);
  off = (size_t)ntable * 4u;
  store_words(out + off, seg0, n0);
  off += (size_t)n0 * 8u;
  if (mode == 0) {
    capnp_store_le64(out + off, tag);
  } else if (mode == 1) {
    uint64_t head[2];
    head[0] = list;
    head[1] = tag;
    store_words(out + off, head, 2);
  } else {
    uint64_t pad[2];
    pad[0] = capnp_wp_make_far(0, 0, 2);
    pad[1] = list;
    store_words(out + off, pad, 2);
    off += 16;
    capnp_store_le64(out + off, tag);
  }
  *out_n = bytes;
  return out;
}

/* SchemaLoader::load on 1.6.1 rejects a zero-size composite annotation
 * at these element counts, and loads the count one below. Each extra
 * claimed word moves the drop down by two. Near starts at 8388589, far
 * at 8388587, double-far at 8388585. */
static void check_zcomp_words(const char *dir) {
  static const struct {
    const char *name;
    int mode;
    uint32_t drop0;
  } rows[] = {
      {"near", 0, 8388589u},
      {"far", 1, 8388587u},
      {"dfar", 2, 8388585u},
  };
  char path[512];
  uint8_t *base = NULL;
  size_t n = 0;
  uint64_t *seg0 = NULL;
  uint32_t n0 = 0;
  int at, i;
  uint32_t w;
  join_path(path, sizeof(path), dir, "ann-farvoid.bin");
  if (read_file(path, &base, &n)) {
    fail("zcomp-words", "read");
    return;
  }
  at = value_far(base, n, &seg0, &n0);
  if (at < 0 || !seg0) {
    fail("zcomp-words", "value pointer");
    free(seg0);
    free(base);
    return;
  }
  for (w = 0; w <= 3u; w++) {
    for (i = 0; i < 3; i++) {
      uint32_t drop = rows[i].drop0 - 2u * w;
      uint32_t counts[2];
      int c;
      counts[0] = drop - 1u;
      counts[1] = drop;
      for (c = 0; c < 2; c++) {
        char label[96];
        uint8_t *msg;
        size_t mn = 0;
        snprintf(label, sizeof(label), "%s W%u E%u", rows[i].name, w, counts[c]);
        msg = pack_zcomp(seg0, n0, at, rows[i].mode, w, counts[c], &mn);
        if (!msg) {
          fail(label, "alloc");
          continue;
        }
        expect_node(label, msg, mn, c == 0 ? 1 : 2,
                    "Exceeded message traversal limit", "ReaderOptions");
        free(msg);
      }
    }
  }
  free(seg0);
  free(base);
}

/* The 4200000-element void superclass list reads one empty body. */
/* scripts/gen-struct-reject-probe.sh writes the fixture and prints these
 * descriptions from Cap'n Proto C++ 1.6.1. */
static void check_struct_reject(const char *dir) {
  char path[512];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";
  join_path(path, sizeof(path), dir, "struct-reject.bin");
  rc = load_dyn(path, &d);
  if (rc != 0) {
    fail("struct-reject", "init failed");
    capnp_dyn_free(d);
    return;
  }
  decode(d, "Keep", "(a = 1, b = 2)", &rc, &err);
  expect_ok("struct-reject keep", rc, err);
  decode(d, "TooMany", "(a = 1)", &rc, &err);
  expect_reject("TooMany", rc, err,
                "expected structNode.getDiscriminantCount() <= fields.size() "
                "[3 <= 2]; struct can't have more union fields than total "
                "fields");
  decode(d, "Mismatch", "(a = 1)", &rc, &err);
  expect_reject("Mismatch", rc, err,
                "expected nonDiscriminantPos < fields.size() [2 < 2]; "
                "discriminantCount did not match fields");
  decode(d, "DupMethod", "()", &rc, &err);
  expect_reject("DupMethod", rc, err, "duplicate name; name = ping");
  capnp_dyn_free(d);
}

static void check_void_charge(const char *dir) {
  char path[512];
  char why[80];
  capnp_dyn_t *d = NULL;
  int rc;
  const char *err = "";

  join_path(path, sizeof(path), dir, "super-void4200000.bin");
  void_reads = 0;
  count_void = 1;
  rc = load_dyn(path, &d);
  count_void = 0;
  if (rc != 0) {
    fail("void4200000", "init failed");
  } else {
    decode(d, "BadIface", "()", &rc, &err);
    if (!unknown_type(rc, err))
      fail("void4200000", err && err[0] ? err : "interface omitted");
  }
  if (void_reads != 1) {
    snprintf(why, sizeof(why), "void body reads %llu",
             (unsigned long long)void_reads);
    fail("void4200000", why);
  }
  capnp_dyn_free(d);
}

/* SchemaLoader 1.6.1 over super-void8388598 read with
 * traversalLimitInWords 8388608 fails with the traversal limit, and at
 * 8388609 or 1 << 30 it loads. */
static void check_init_limit(const char *dir) {
  static const struct {
    uint64_t words;
    int rc;
  } rows[] = {
      {8388608u, CAPNP_ERR_SCHEMA},
      {8388609u, CAPNP_OK},
      {1ull << 30, CAPNP_OK},
  };
  char path[512], label[64], err[512];
  uint8_t *buf = NULL;
  size_t n = 0, i;
  join_path(path, sizeof(path), dir, "super-void8388598.bin");
  if (read_file(path, &buf, &n)) {
    fail("init-limit", "unreadable");
    return;
  }
  for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    capnp_dyn_t *d = NULL;
    int rc = capnp_dyn_init_limit(&d, buf, n, rows[i].words, 0, err, sizeof(err));
    snprintf(label, sizeof(label), "init-limit %llu",
             (unsigned long long)rows[i].words);
    if (rc != rows[i].rc || (rc == CAPNP_OK) != (d != NULL))
      fail(label, err[0] ? err : "wrong result");
    else if (rc == CAPNP_ERR_SCHEMA &&
             strcmp(err, "Exceeded message traversal limit.  See "
                         "capnp::ReaderOptions.") != 0)
      fail(label, err);
    capnp_dyn_free(d);
  }
  free(buf);
}

/* The smallest traversal limit at which SchemaLoader 1.6.1 over a
 * FlatArrayMessageReader loads every node. In g1, g2 and wide a group
 * loads before its scope, so the scope is copied again at its own size
 * and 12 more words stay charged than in mid. */
static void check_exact_limits(const char *dir) {
  static const struct {
    const char *bin;
    uint64_t words;
  } rows[] = {
      {"group-write-outer-g1.bin", 97},
      {"group-write-outer-g2.bin", 97},
      {"group-write-wide.bin", 96},
      {"group-write-outer-mid.bin", 85},
      /* Text and Data in a doc comment, consts, defaults and
       * annotations, and a List(Text) default. */
      {"blob-positions.bin", 1097},
  };
  char path[512], label[96], err[512];
  size_t i;
  for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    uint8_t *buf = NULL;
    size_t n = 0;
    capnp_dyn_t *d = NULL;
    int rc;
    snprintf(label, sizeof(label), "exact-limit %s", rows[i].bin);
    join_path(path, sizeof(path), dir, rows[i].bin);
    if (read_file(path, &buf, &n)) {
      fail(label, "unreadable");
      continue;
    }
    rc = capnp_dyn_init_limit(&d, buf, n, rows[i].words, 0, err, sizeof(err));
    capnp_dyn_free(d);
    d = NULL;
    if (rc != CAPNP_OK)
      fail(label, err[0] ? err : "no load at the limit");
    rc = capnp_dyn_init_limit(&d, buf, n, rows[i].words - 1, 0, err,
                              sizeof(err));
    capnp_dyn_free(d);
    if (rc != CAPNP_ERR_SCHEMA ||
        strcmp(err, "Exceeded message traversal limit.  See "
                    "capnp::ReaderOptions.") != 0)
      fail(label, rc == CAPNP_OK ? "loads below the limit" : err);
    free(buf);
  }
}

/* blob-positions.bin with a third segment of 8388609 zero words that no
 * pointer reaches. 1.6.1 SchemaLoader loads it from a
 * FlatArrayMessageReader, which charges only the words it reads.
 * InputStreamMessageReader refuses it before any read: "expected
 * totalWords <= options.traversalLimitInWords [8390039 <= 8388608];
 * Message is too large." capnp_read_frame_alloc is that stream check. */
/* An interface with SUPERS_N superclasses, then 64 interface nodes with
 * its id and none, so each is older and the first stays (1.6.1 loads it).
 * Each compare reads the list of the later node; the kept node's list is
 * read once. */
typedef struct {
  uint64_t *w;
  size_t n;
} sd_msg_t;

static size_t sd_alloc(sd_msg_t *m, size_t n) {
  size_t at = m->n;
  m->n += n;
  return at;
}

static void sd_ptr(sd_msg_t *m, size_t at, size_t target, uint64_t hi,
                   int list) {
  uint64_t off = (uint64_t)(target - at - 1) & 0x3fffffffu;
  m->w[at] = (uint64_t)list | (off << 2) | hi;
}

static size_t sd_comp(sd_msg_t *m, size_t at, uint32_t n, uint16_t dw,
                      uint16_t pw) {
  size_t step = (size_t)dw + pw, t = sd_alloc(m, 1 + n * step);
  m->w[t] = ((uint64_t)n << 2) | ((uint64_t)dw << 32) | ((uint64_t)pw << 48);
  sd_ptr(m, at, t, (7ull << 32) | ((uint64_t)(n * step) << 35), 1);
  return t + 1;
}

static void check_super_dups(void) {
  const uint32_t nodes = 65;
  size_t cap = 16 + (size_t)nodes * 16 + 2u * SUPERS_N, root, first, i, j;
  sd_msg_t m;
  uint8_t *buf;
  char err[512];
  capnp_dyn_t *d = NULL;
  int rc;
  m.w = (uint64_t *)calloc(cap, sizeof(uint64_t));
  if (!m.w) {
    fail("super_dups", "alloc");
    return;
  }
  m.n = 1;
  root = sd_alloc(&m, 2);
  sd_ptr(&m, 0, root, 2ull << 48, 0);
  first = sd_comp(&m, root, nodes, 5, 6);
  for (i = 0; i < nodes; i++) {
    size_t s = first + i * 11, t;
    m.w[s] = 0x7001;
    m.w[s + 1] = 2ull | (3ull << 32);
    t = sd_alloc(&m, 1);
    m.w[t] = 0x493a61u;
    sd_ptr(&m, s + 5, t, (2ull << 32) | (4ull << 35), 1);
    if (i == 0) {
      size_t e = sd_comp(&m, s + 5 + 4, SUPERS_N, 1, 1);
      for (j = 0; j < SUPERS_N; j++)
        m.w[e + 2 * j] = 0x9000 + j;
    }
  }
  buf = (uint8_t *)malloc(8 + m.n * 8);
  if (!buf) {
    free(m.w);
    fail("super_dups", "alloc");
    return;
  }
  capnp_store_le64(buf, (uint64_t)m.n << 32);
  store_words(buf + 8, m.w, m.n);
  super_reads = 0;
  count_supers = 1;
  rc = capnp_dyn_init_ex(&d, buf, 8 + m.n * 8, err, sizeof err);
  count_supers = 0;
  capnp_dyn_free(d);
  if (rc != CAPNP_OK)
    fail("super_dups", err);
  else if (super_reads > 4u * SUPERS_N) {
    char why[96];
    snprintf(why, sizeof why, "%llu superclass reads",
             (unsigned long long)super_reads);
    fail("super_dups", why);
  }
  free(buf);
  free(m.w);
}

static void check_unreached_segment(const char *dir) {
  const char *label = "unreached-segment";
  const uint32_t extra = 8388609u;
  char path[512], err[512];
  uint8_t *req = NULL, *big, *got = NULL;
  size_t n = 0, tb, body, len, got_len = 0;
  uint32_t nseg, i, total = 0;
  capnp_dyn_t *d = NULL;
  FILE *f;
  int rc;
  join_path(path, sizeof(path), dir, "blob-positions.bin");
  if (read_file(path, &req, &n) || n < 8) {
    fail(label, "unreadable");
    free(req);
    return;
  }
  nseg = capnp_load_le32(req) + 1u;
  tb = (4u + 4u * (size_t)nseg + 7u) & ~(size_t)7u;
  for (i = 0; i < nseg && 8u + 4u * i <= n; i++)
    total += capnp_load_le32(req + 4u + 4u * i);
  body = (size_t)total * 8u;
  if (nseg != 2 || tb + body != n) {
    fail(label, "fixture is not 2 segments");
    free(req);
    return;
  }
  /* 3 segment sizes after the count fill the table to 16 bytes. */
  len = 16u + body + (size_t)extra * 8u;
  big = (uint8_t *)calloc(len, 1);
  if (!big) {
    fail(label, "no memory");
    free(req);
    return;
  }
  capnp_store_le32(big, 2u);
  memcpy(big + 4, req + 4, 8);
  capnp_store_le32(big + 12, extra);
  memcpy(big + 16, req + tb, body);
  free(req);
  rc = capnp_dyn_init_ex(&d, big, len, err, sizeof(err));
  capnp_dyn_free(d);
  if (rc != CAPNP_OK)
    fail(label, err[0] ? err : "no load");
  f = tmpfile();
  if (!f || fwrite(big, 1, 16, f) != 16 || fflush(f) || fseek(f, 0, SEEK_SET)) {
    fail(label, "tmpfile");
  } else {
    rc = capnp_read_frame_alloc(fileno(f), &got, &got_len);
    free(got);
    if (rc != CAPNP_ERR_BOUNDS)
      fail(label, "frame read accepts more than the traversal limit");
  }
  if (f)
    fclose(f);
  free(big);
}

/* 8388600 zero-size enumerants, which 1.6.1 rejects at the second for a
 * duplicate empty name. SchemaLoader allocates 1 byte per enumerant for
 * sawCodeOrder before that check, and nothing else in proportion. */
static void check_enum_zero_size(const char *dir) {
  const char *label = "enum-zero-size-8388600.bin";
  char path[512], err[512];
  uint8_t *buf = NULL;
  size_t n = 0;
  capnp_dyn_t *d = NULL;
  int rc;
  join_path(path, sizeof(path), dir, label);
  if (read_file(path, &buf, &n)) {
    fail(label, "unreadable");
    return;
  }
  calloc_bytes = 0;
  count_calloc = 1;
  rc = capnp_dyn_init_ex(&d, buf, n, err, sizeof(err));
  count_calloc = 0;
  capnp_dyn_free(d);
  free(buf);
  if (rc != CAPNP_ERR_SCHEMA || strcmp(err, "duplicate name; name = ") != 0)
    fail(label, err);
  if (calloc_bytes > 2u * 8388600u)
    fail(label, "allocates in proportion to the enumerant count");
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
  check_struct_reject(dir);
  check_validate(dir);
  check_validate_keep(dir);
  check_schema_loader(dir);
  check_super(dir);
  check_void_charge(dir);
  check_scope(dir);
  check_sweep(dir);
  check_kind(dir);
  check_place(dir);
  check_far_body(dir);
  check_comp_slack(dir);
  check_zcomp_words(dir);
  check_brand_rss(dir);
  check_init_limit(dir);
  check_exact_limits(dir);
  check_enum_zero_size(dir);
  check_unreached_segment(dir);
  check_super_dups();
  if (g_fail) {
    fprintf(stderr, "schema parity failed\n");
    return 1;
  }
  printf("schema parity ok\n");
  return 0;
}
