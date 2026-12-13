/* Documented limits: framing, scalar stores, host length, JSON depth,
 * and canonical traversal by pointer shape. The canonical bytes and
 * traversal results were produced by scripts/gen-canon-charge.sh
 * against Cap'n Proto 1.4.0.
 */
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_dyn.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>
#include <capnp-janet/capnp_rpc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MESSAGE_DW 1
#define MESSAGE_PW 1
#define CALL_DW 3
#define CALL_PW 3
#define TARGET_DW 1
#define TARGET_PW 1
#define PAYLOAD_DW 0
#define PAYLOAD_PW 2
#define CAPDESC_DW 1
#define CAPDESC_PW 1
#define BOOTSTRAP_DW 1
#define BOOTSTRAP_PW 1

static void store64(uint8_t *p, uint64_t w) { capnp_store_le64(p, w); }

static int canon_of(capnp_segment_t *segs, uint32_t nsegs, uint8_t **out,
                    size_t *len) {
  capnp_message_t m;
  int rc;
  memset(&m, 0, sizeof m);
  *out = NULL;
  *len = 0;
  rc = capnp_message_from_segments(&m, segs, nsegs);
  if (rc)
    return rc;
  rc = capnp_canonicalize(&m, out, len);
  capnp_message_free(&m);
  return rc;
}

static void test_flat(void) {
  capnp_message_t m;
  uint8_t nine[9];
  int rc;

  memset(nine, 0, sizeof nine);
  memset(&m, 0, sizeof m);
  rc = capnp_message_from_flat(&m, nine, 0);
  CHECK(rc == CAPNP_OK && m.nsegs == 0, "length 0 is an empty message");
  capnp_message_free(&m);

  rc = capnp_message_from_flat(&m, nine, 1);
  CHECK(rc == CAPNP_ERR_FRAMING, "length 1 is framing");
  capnp_message_free(&m);
  rc = capnp_message_from_flat(&m, nine, 4);
  CHECK(rc == CAPNP_ERR_FRAMING, "length 4 is framing");
  capnp_message_free(&m);
  rc = capnp_message_from_flat(&m, nine, 7);
  CHECK(rc == CAPNP_ERR_FRAMING, "length 7 is framing");
  capnp_message_free(&m);
  rc = capnp_message_from_flat(&m, nine, 9);
  CHECK(rc == CAPNP_OK && m.nsegs == 1 && m.segs[0].words == 0,
        "nine zero bytes are one empty segment");
  capnp_message_free(&m);

  rc = capnp_message_view_flat(&m, nine, 0);
  CHECK(rc == CAPNP_OK && m.nsegs == 0, "view of length 0 is empty");
  capnp_message_free(&m);
  rc = capnp_message_view_flat(&m, nine, 7);
  CHECK(rc == CAPNP_ERR_FRAMING, "view of length 7 is framing");
  capnp_message_free(&m);
  rc = capnp_message_view_flat(&m, nine, 9);
  CHECK(rc == CAPNP_OK && m.nsegs == 1 && m.segs[0].words == 0,
        "view of nine zero bytes is one empty segment");
  capnp_message_free(&m);

  rc = capnp_message_from_segments(&m, NULL, 0);
  CHECK(rc == CAPNP_ERR_FRAMING, "nsegs 0 is framing");
  capnp_message_free(&m);
}

static void test_setters(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  const uint8_t *data;
  int rc;

  capnp_builder_init_sized(&b, 16);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK, "0-word struct");
  rc = capnp_builder_set_u32(&body, 0, 0x11223344u);
  data = capnp_builder_seg_data(&b, body.seg);
  CHECK(rc == CAPNP_OK, "store into a 0-word data section");
  CHECK(data && capnp_load_le32(data + body.word * 8) == 0x11223344u,
        "0-word section stores 0x11223344");
  capnp_builder_free(&b);

  capnp_builder_init_sized(&b, 16);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 1, 1, &body) == CAPNP_OK, "1-word struct");
  rc = capnp_builder_set_u8(&body, 8, 0x5a);
  data = capnp_builder_seg_data(&b, body.seg);
  CHECK(rc == CAPNP_OK && data && data[body.word * 8 + 8] == 0x5a,
        "byte 8 of a 1-word section is stored");
  capnp_builder_free(&b);

  capnp_builder_init_sized(&b, 16);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 1, 1, &body) == CAPNP_OK, "1-word struct");
  rc = capnp_builder_set_bool(&body, 64, 1);
  data = capnp_builder_seg_data(&b, body.seg);
  CHECK(rc == CAPNP_OK && data && (data[body.word * 8 + 8] & 1) == 1,
        "bool at bit 64 is stored");
  capnp_builder_free(&b);

  capnp_builder_init_sized(&b, 2);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 1, 0, &body) == CAPNP_OK, "small struct");
  rc = capnp_builder_set_u8(&body, 16, 0xab);
  CHECK(rc == CAPNP_ERR_BOUNDS, "byte outside the segment is bounds");
  capnp_builder_free(&b);
}

static int canon_limit(capnp_segment_t *segs, uint32_t nsegs, uint64_t limit,
                      uint8_t **out, size_t *len) {
  capnp_message_t m;
  int rc;
  memset(&m, 0, sizeof m);
  *out = NULL;
  *len = 0;
  rc = capnp_message_from_segments(&m, segs, nsegs);
  if (rc)
    return rc;
  m.traversal_left = limit;
  rc = capnp_canonicalize(&m, out, len);
  capnp_message_free(&m);
  return rc;
}

static void expect_lim(const char *label, capnp_segment_t *segs, uint32_t n,
                      uint64_t limit, int want, const uint8_t *bytes,
                      size_t nbytes) {
  uint8_t *out = NULL;
  size_t len = 0;
  int rc = canon_limit(segs, n, limit, &out, &len);
  if (rc != want)
    CHECK(0, label);
  if (want == CAPNP_OK && bytes != NULL) {
    if (len != nbytes || out == NULL || memcmp(out, bytes, nbytes) != 0)
      CHECK(0, label);
  }
  free(out);
}

static void expect_zero_tail(const char *label, capnp_segment_t *segs,
                            uint32_t n, uint64_t limit, const uint8_t *head,
                            size_t head_n, size_t total) {
  uint8_t *out = NULL;
  size_t len = 0;
  size_t i;
  int rc = canon_limit(segs, n, limit, &out, &len);
  if (rc != CAPNP_OK || len != total || out == NULL || head_n > len ||
      memcmp(out, head, head_n) != 0)
    CHECK(0, label);
  else {
    for (i = head_n; i < len; i++) {
      if (out[i] != 0) {
        CHECK(0, label);
        break;
      }
    }
  }
  free(out);
}

static void root_void(uint32_t n, int want, const uint8_t *bytes, size_t nbytes) {
  uint8_t seg[8];
  capnp_segment_t s;
  char label[64];
  store64(seg, capnp_wp_make_list(0, CAPNP_SZ_VOID, n));
  s.data = seg;
  s.words = 1;
  snprintf(label, sizeof label, "root void %u", n);
  expect_lim(label, &s, 1, 8388608ull, want, bytes, nbytes);
}

static void root_zcomp(uint32_t n, int want, const uint8_t *bytes,
                      size_t nbytes) {
  uint8_t seg[16];
  capnp_segment_t s;
  char label[64];
  memset(seg, 0, sizeof seg);
  store64(seg, capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, 0));
  store64(seg + 8, capnp_wp_make_struct((int32_t)n, 0, 0));
  s.data = seg;
  s.words = 2;
  snprintf(label, sizeof label, "root composite %u", n);
  expect_lim(label, &s, 1, 8388608ull, want, bytes, nbytes);
}

static void near_void(uint32_t n, int want, const uint8_t *bytes, size_t nbytes) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m;
  uint8_t *out = NULL;
  size_t olen = 0;
  int rc;
  char label[64];
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "near root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK, "near struct");
  CHECK(capnp_builder_set_list_void(&body, 0, 0, n) == CAPNP_OK, "near list");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "near flat");
  capnp_builder_free(&b);
  memset(&m, 0, sizeof m);
  rc = capnp_message_from_flat(&m, flat, flen);
  if (rc == CAPNP_OK)
    rc = capnp_canonicalize(&m, &out, &olen);
  snprintf(label, sizeof label, "near void %u", n);
  if (rc != want)
    CHECK(0, label);
  if (bytes && rc == CAPNP_OK) {
    if (olen != nbytes || out == NULL || memcmp(out, bytes, nbytes) != 0)
      CHECK(0, label);
  }
  free(out);
  free(flat);
  capnp_message_free(&m);
}

static void near_zcomp(uint32_t n, int want, const uint8_t *bytes,
                       size_t nbytes) {
  capnp_builder_t b;
  capnp_bptr_t root, body, elem;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m;
  uint8_t *out = NULL;
  size_t olen = 0;
  int rc;
  char label[64];
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "near root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK, "near struct");
  CHECK(capnp_builder_set_list_struct(&body, 0, 0, n, 0, 0, &elem) == CAPNP_OK,
        "near composite");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "near flat");
  capnp_builder_free(&b);
  memset(&m, 0, sizeof m);
  rc = capnp_message_from_flat(&m, flat, flen);
  if (rc == CAPNP_OK)
    rc = capnp_canonicalize(&m, &out, &olen);
  snprintf(label, sizeof label, "near composite %u", n);
  if (rc != want)
    CHECK(0, label);
  if (bytes && rc == CAPNP_OK) {
    if (olen != nbytes || out == NULL || memcmp(out, bytes, nbytes) != 0)
      CHECK(0, label);
  }
  free(out);
  free(flat);
  capnp_message_free(&m);
}

/* Struct with zero data words and one pointer. That pointer is a
 * double-far List(Void). Segment 2 is one word, and the list count
 * is the tag in the landing pad.
 */
static void dfar_void(uint32_t n, int want, const uint8_t *bytes, size_t nbytes) {
  uint8_t s0[16], s1[16], s2[8];
  capnp_segment_t segs[3];
  uint8_t *out = NULL;
  size_t len = 0;
  int rc;
  char label[64];
  memset(s0, 0, sizeof s0);
  memset(s1, 0, sizeof s1);
  memset(s2, 0, sizeof s2);
  store64(s0, capnp_wp_make_struct(0, 0, 1));
  store64(s0 + 8, capnp_wp_make_far(1, 0, 1));
  store64(s1, capnp_wp_make_far(0, 0, 2));
  store64(s1 + 8, capnp_wp_make_list(0, CAPNP_SZ_VOID, n));
  segs[0].data = s0;
  segs[0].words = 2;
  segs[1].data = s1;
  segs[1].words = 2;
  segs[2].data = s2;
  segs[2].words = 1;
  rc = canon_of(segs, 3, &out, &len);
  snprintf(label, sizeof label, "double-far void %u", n);
  if (rc != want)
    CHECK(0, label);
  if (bytes && rc == CAPNP_OK) {
    if (len != nbytes || memcmp(out, bytes, nbytes) != 0)
      CHECK(0, "double-far canonical bytes");
  }
  free(out);
}

static void test_canon(void) {
  static const uint8_t root_void_ok[8] = {0x01, 0x00, 0x00, 0x00,
                                         0xf0, 0xff, 0xff, 0x03};
  static const uint8_t root_z_ok[16] = {0x01, 0x00, 0x00, 0x00, 0x07, 0x00,
                                       0x00, 0x00, 0xf4, 0xff, 0xff, 0x01,
                                       0x00, 0x00, 0x00, 0x00};
  static const uint8_t near_void_ok[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                          0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                          0xe8, 0xff, 0xff, 0x03};
  static const uint8_t near_void_8388606[16] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0xf0, 0xff, 0xff, 0x03};
  static const uint8_t near_z_ok[24] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x07, 0x00, 0x00, 0x00, 0xf0, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00};
  static const uint8_t near_z_8388605[24] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x07, 0x00, 0x00, 0x00, 0xf4, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00};
  static const uint8_t dfar_8388602[16] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
      0x01, 0x00, 0x00, 0x00, 0xd0, 0xff, 0xff, 0x03};
  root_void(8388606u, CAPNP_OK, root_void_ok, sizeof root_void_ok);
  root_void(8388607u, CAPNP_ERR_TRAVERSAL, NULL, 0);
  root_zcomp(8388605u, CAPNP_OK, root_z_ok, sizeof root_z_ok);
  root_zcomp(8388606u, CAPNP_ERR_TRAVERSAL, NULL, 0);
  near_void(8388605u, CAPNP_OK, near_void_ok, sizeof near_void_ok);
  near_void(8388606u, CAPNP_OK, near_void_8388606, sizeof near_void_8388606);
  near_void(8388607u, CAPNP_ERR_TRAVERSAL, NULL, 0);
  near_zcomp(8388604u, CAPNP_OK, near_z_ok, sizeof near_z_ok);
  near_zcomp(8388605u, CAPNP_OK, near_z_8388605, sizeof near_z_8388605);
  near_zcomp(8388606u, CAPNP_ERR_TRAVERSAL, NULL, 0);
  dfar_void(8388602u, CAPNP_OK, dfar_8388602, sizeof dfar_8388602);
  dfar_void(8388603u, CAPNP_ERR_TRAVERSAL, NULL, 0);
  dfar_void(8388604u, CAPNP_ERR_TRAVERSAL, NULL, 0);
}

/* First pointer null, second a List(Void) of length 3. The null slot stays. */
static void test_interior_null(void) {
  static const uint8_t want[24] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00};
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m;
  uint8_t *out = NULL;
  size_t olen = 0;
  int rc;
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "null-slot root");
  CHECK(capnp_builder_struct(&root, 0, 2, &body) == CAPNP_OK, "two slots");
  CHECK(capnp_builder_set_list_void(&body, 0, 1, 3) == CAPNP_OK, "slot 1 list");
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "null-slot flat");
  capnp_builder_free(&b);
  memset(&m, 0, sizeof m);
  rc = capnp_message_from_flat(&m, flat, flen);
  if (rc == CAPNP_OK)
    rc = capnp_canonicalize(&m, &out, &olen);
  CHECK(rc == CAPNP_OK && olen == sizeof want && out != NULL &&
            memcmp(out, want, sizeof want) == 0,
        "interior null canonical bytes");
  free(out);
  free(flat);
  capnp_message_free(&m);
}

static void near_sized(const char *label, int esize, uint32_t count, int body,
                      uint64_t limit, int want, const uint8_t *head,
                      size_t head_n, size_t total) {
  size_t n = (size_t)body + 2u;
  uint8_t *seg = (uint8_t *)calloc(n, 8);
  capnp_segment_t s;
  CHECK(seg != NULL, label);
  if (!seg)
    return;
  store64(seg, capnp_wp_make_struct(0, 0, 1));
  store64(seg + 8, capnp_wp_make_list(0, esize, count));
  s.data = seg;
  s.words = n;
  if (want == CAPNP_OK)
    expect_zero_tail(label, &s, 1, limit, head, head_n, total);
  else
    expect_lim(label, &s, 1, limit, want, NULL, 0);
  free(seg);
}

static void data1_void(uint32_t count, int want, const uint8_t *bytes,
                      size_t nbytes) {
  uint8_t seg[24];
  capnp_segment_t s;
  char label[64];
  memset(seg, 0, sizeof seg);
  store64(seg, capnp_wp_make_struct(0, 1, 1));
  store64(seg + 16, capnp_wp_make_list(0, CAPNP_SZ_VOID, count));
  s.data = seg;
  s.words = 3;
  snprintf(label, sizeof label, "data1 void %u", count);
  expect_lim(label, &s, 1, 8388608ull, want, bytes, nbytes);
}

static void dfar_zcomp(uint32_t count, int want, const uint8_t *bytes,
                      size_t nbytes) {
  uint8_t s0[16], s1[16], s2[8];
  capnp_segment_t segs[3];
  char label[64];
  memset(s0, 0, sizeof s0);
  memset(s1, 0, sizeof s1);
  memset(s2, 0, sizeof s2);
  store64(s0, capnp_wp_make_struct(0, 0, 1));
  store64(s0 + 8, capnp_wp_make_far(1, 0, 1));
  store64(s1, capnp_wp_make_far(0, 0, 2));
  store64(s1 + 8, capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, 0));
  store64(s2, capnp_wp_make_struct((int32_t)count, 0, 0));
  segs[0].data = s0;
  segs[0].words = 2;
  segs[1].data = s1;
  segs[1].words = 2;
  segs[2].data = s2;
  segs[2].words = 1;
  snprintf(label, sizeof label, "double-far composite %u", count);
  expect_lim(label, segs, 3, 8388608ull, want, bytes, nbytes);
}

static void dfar_body(const char *label, int esize, uint32_t count, int body,
                     uint64_t limit, int want, const uint8_t *head,
                     size_t head_n, size_t total) {
  uint8_t s0[16], s1[16];
  uint8_t *s2 = (uint8_t *)calloc(body ? (size_t)body : 1u, 8);
  capnp_segment_t segs[3];
  CHECK(s2 != NULL, label);
  if (!s2)
    return;
  memset(s0, 0, sizeof s0);
  memset(s1, 0, sizeof s1);
  store64(s0, capnp_wp_make_struct(0, 0, 1));
  store64(s0 + 8, capnp_wp_make_far(1, 0, 1));
  store64(s1, capnp_wp_make_far(0, 0, 2));
  store64(s1 + 8, capnp_wp_make_list(0, esize, count));
  segs[0].data = s0;
  segs[0].words = 2;
  segs[1].data = s1;
  segs[1].words = 2;
  segs[2].data = s2;
  segs[2].words = body ? (size_t)body : 1u;
  if (want == CAPNP_OK)
    expect_zero_tail(label, segs, 3, limit, head, head_n, total);
  else
    expect_lim(label, segs, 3, limit, want, NULL, 0);
  free(s2);
}

/* Struct with zero data words and one pointer. That pointer is a
 * single-far list whose one-word landing pad starts segment 1, with
 * the list body after it.
 */
static void sfar_body(const char *label, int esize, uint32_t count, int body,
                     uint64_t limit, int want, const uint8_t *head,
                     size_t head_n, size_t total) {
  uint8_t s0[16];
  uint8_t *s1 = (uint8_t *)calloc((size_t)body + 1u, 8);
  capnp_segment_t segs[2];
  CHECK(s1 != NULL, label);
  if (!s1)
    return;
  memset(s0, 0, sizeof s0);
  store64(s0, capnp_wp_make_struct(0, 0, 1));
  store64(s0 + 8, capnp_wp_make_far(0, 0, 1));
  store64(s1, capnp_wp_make_list(0, esize, count));
  segs[0].data = s0;
  segs[0].words = 2;
  segs[1].data = s1;
  segs[1].words = (size_t)body + 1u;
  if (want == CAPNP_OK)
    expect_zero_tail(label, segs, 2, limit, head, head_n, total);
  else
    expect_lim(label, segs, 2, limit, want, NULL, 0);
  free(s1);
}

static void dfar_bytes(uint32_t nbytes, int body, uint64_t limit, int want,
                      const uint8_t *head, size_t head_n, size_t total) {
  char label[64];
  snprintf(label, sizeof label, "double-far byte %u", nbytes);
  dfar_body(label, CAPNP_SZ_BYTE, nbytes, body, limit, want, head, head_n,
            total);
}

/* Near zero-size composite at an explicit traversal limit. */
static void near_zcomp_lim(uint32_t n, uint64_t limit, int want,
                          const uint8_t *bytes, size_t nbytes) {
  uint8_t seg[24];
  capnp_segment_t s;
  char label[64];
  memset(seg, 0, sizeof seg);
  store64(seg, capnp_wp_make_struct(0, 0, 1));
  store64(seg + 8, capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, 0));
  store64(seg + 16, capnp_wp_make_struct((int32_t)n, 0, 0));
  s.data = seg;
  s.words = 3;
  snprintf(label, sizeof label, "near composite %u limit %llu", n,
           (unsigned long long)limit);
  expect_lim(label, &s, 1, limit, want, bytes, nbytes);
}

static void test_shapes(void) {
  static const uint8_t byte360[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                     0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                     0x42, 0x0b, 0x00, 0x00};
  static const uint8_t eight45[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                     0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                     0x6d, 0x01, 0x00, 0x00};
  static const uint8_t ptr45[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                   0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                   0x6e, 0x01, 0x00, 0x00};
  static const uint8_t bit2880[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                     0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                     0x01, 0x5a, 0x00, 0x00};
  static const uint8_t void45[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                    0x68, 0x01, 0x00, 0x00};
  static const uint8_t void46[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                    0x70, 0x01, 0x00, 0x00};
  static const uint8_t data1_ok[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                      0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                      0xe0, 0xff, 0xff, 0x03};
  static const uint8_t data1_8388605[16] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0xe8, 0xff, 0xff, 0x03};
  static const uint8_t data1_8388606[16] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0xf0, 0xff, 0xff, 0x03};
  static const uint8_t z_8388601[24] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x07, 0x00, 0x00, 0x00, 0xe4, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00};
  static const uint8_t far336[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                    0x82, 0x0a, 0x00, 0x00};
  static const uint8_t z44[24] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x07, 0x00, 0x00, 0x00, 0xb0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  static const uint8_t z45[24] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x07, 0x00, 0x00, 0x00, 0xb4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  static const uint8_t trail_ok[24] = {
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x07, 0x00, 0x00, 0x00, 0xf0, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00};
  /* One trailing zero data word, then a zero-size composite of 8388604. */
  static const uint8_t trail[32] = {
      0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
      0xf0, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00};
  static const uint8_t farbit42[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                      0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                      0x01, 0x54, 0x00, 0x00};
  static const uint8_t fartwo42[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                      0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                      0x43, 0x05, 0x00, 0x00};
  static const uint8_t farfour42[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                       0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                       0xa4, 0x02, 0x00, 0x00};
  static const uint8_t fareight42[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                        0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                        0x55, 0x01, 0x00, 0x00};
  static const uint8_t farptr42[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                      0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                      0x56, 0x01, 0x00, 0x00};
  static const uint8_t sfar352[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                     0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                     0x02, 0x0b, 0x00, 0x00};
  static const uint8_t sfar_void_ok[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                          0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                          0xe0, 0xff, 0xff, 0x03};
  capnp_segment_t trail_seg;
  near_sized("near byte 360", CAPNP_SZ_BYTE, 360, 45, 48, CAPNP_OK, byte360,
             sizeof byte360, 376);
  near_sized("near byte 368", CAPNP_SZ_BYTE, 368, 46, 48, CAPNP_ERR_TRAVERSAL,
             NULL, 0, 0);
  near_sized("near eight 45", CAPNP_SZ_EIGHT, 45, 45, 48, CAPNP_OK, eight45,
             sizeof eight45, 376);
  near_sized("near eight 46", CAPNP_SZ_EIGHT, 46, 46, 48, CAPNP_ERR_TRAVERSAL,
             NULL, 0, 0);
  near_sized("near ptr 45", CAPNP_SZ_PTR, 45, 45, 48, CAPNP_OK, ptr45,
             sizeof ptr45, 376);
  near_sized("near ptr 46", CAPNP_SZ_PTR, 46, 46, 48, CAPNP_ERR_TRAVERSAL, NULL,
             0, 0);
  near_sized("near bit 2880", CAPNP_SZ_BIT, 2880, 45, 48, CAPNP_OK, bit2880,
             sizeof bit2880, 376);
  near_sized("near bit 2944", CAPNP_SZ_BIT, 2944, 46, 48, CAPNP_ERR_TRAVERSAL,
             NULL, 0, 0);
  near_sized("near void 45", CAPNP_SZ_VOID, 45, 0, 48, CAPNP_OK, void45,
             sizeof void45, 16);
  near_sized("near void 46", CAPNP_SZ_VOID, 46, 0, 48, CAPNP_OK, void46,
             sizeof void46, 16);
  near_sized("near void 47", CAPNP_SZ_VOID, 47, 0, 48, CAPNP_ERR_TRAVERSAL,
             NULL, 0, 0);
  data1_void(8388604u, CAPNP_OK, data1_ok, sizeof data1_ok);
  data1_void(8388605u, CAPNP_OK, data1_8388605, sizeof data1_8388605);
  data1_void(8388606u, CAPNP_OK, data1_8388606, sizeof data1_8388606);
  data1_void(8388607u, CAPNP_ERR_TRAVERSAL, NULL, 0);
  dfar_zcomp(8388601u, CAPNP_OK, z_8388601, sizeof z_8388601);
  dfar_zcomp(8388602u, CAPNP_ERR_TRAVERSAL, NULL, 0);
  dfar_zcomp(8388603u, CAPNP_ERR_TRAVERSAL, NULL, 0);
  dfar_bytes(336, 42, 48, CAPNP_OK, far336, sizeof far336, 352);
  dfar_bytes(344, 43, 48, CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_bytes(352, 44, 48, CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  /* 42 body words succeed. 43 and 44 return traversal for every
   * element size whose body is a whole number of words. */
  dfar_body("double-far bit 2688", CAPNP_SZ_BIT, 2688, 42, 48, CAPNP_OK,
            farbit42, sizeof farbit42, 352);
  dfar_body("double-far bit 2752", CAPNP_SZ_BIT, 2752, 43, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_body("double-far bit 2816", CAPNP_SZ_BIT, 2816, 44, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_body("double-far two 168", CAPNP_SZ_TWO, 168, 42, 48, CAPNP_OK,
            fartwo42, sizeof fartwo42, 352);
  dfar_body("double-far two 172", CAPNP_SZ_TWO, 172, 43, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_body("double-far two 176", CAPNP_SZ_TWO, 176, 44, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_body("double-far four 84", CAPNP_SZ_FOUR, 84, 42, 48, CAPNP_OK,
            farfour42, sizeof farfour42, 352);
  dfar_body("double-far four 86", CAPNP_SZ_FOUR, 86, 43, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_body("double-far four 88", CAPNP_SZ_FOUR, 88, 44, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_body("double-far eight 42", CAPNP_SZ_EIGHT, 42, 42, 48, CAPNP_OK,
            fareight42, sizeof fareight42, 352);
  dfar_body("double-far eight 43", CAPNP_SZ_EIGHT, 43, 43, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_body("double-far eight 44", CAPNP_SZ_EIGHT, 44, 44, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  dfar_body("double-far ptr 42", CAPNP_SZ_PTR, 42, 42, 48, CAPNP_OK, farptr42,
            sizeof farptr42, 352);
  dfar_body("double-far ptr 43", CAPNP_SZ_PTR, 43, 43, 48, CAPNP_ERR_TRAVERSAL,
            NULL, 0, 0);
  dfar_body("double-far ptr 44", CAPNP_SZ_PTR, 44, 44, 48, CAPNP_ERR_TRAVERSAL,
            NULL, 0, 0);
  /* The one-word pad is charged by totalSize and again by the copy. */
  sfar_body("single-far byte 352", CAPNP_SZ_BYTE, 352, 44, 48, CAPNP_OK,
            sfar352, sizeof sfar352, 368);
  sfar_body("single-far byte 360", CAPNP_SZ_BYTE, 360, 45, 48,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  sfar_body("single-far void 8388604", CAPNP_SZ_VOID, 8388604, 0, 8388608ull,
            CAPNP_OK, sfar_void_ok, sizeof sfar_void_ok, 16);
  sfar_body("single-far void 8388605", CAPNP_SZ_VOID, 8388605, 0, 8388608ull,
            CAPNP_ERR_TRAVERSAL, NULL, 0, 0);
  near_zcomp_lim(44, 48, CAPNP_OK, z44, sizeof z44);
  near_zcomp_lim(45, 48, CAPNP_OK, z45, sizeof z45);
  {
    /* Zero-size composites 40 through 50 at traversal_left 48.
     * 40 through 45 return 0. 46 through 50 return traversal.
     * The tag word is the element count shifted left by 2. */
    static const uint8_t z40[24] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x07, 0x00, 0x00, 0x00, 0xa0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t z41[24] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x07, 0x00, 0x00, 0x00, 0xa4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t z42[24] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x07, 0x00, 0x00, 0x00, 0xa8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t z43[24] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x07, 0x00, 0x00, 0x00, 0xac, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    near_zcomp_lim(40, 48, CAPNP_OK, z40, sizeof z40);
    near_zcomp_lim(41, 48, CAPNP_OK, z41, sizeof z41);
    near_zcomp_lim(42, 48, CAPNP_OK, z42, sizeof z42);
    near_zcomp_lim(43, 48, CAPNP_OK, z43, sizeof z43);
    near_zcomp_lim(46, 48, CAPNP_ERR_TRAVERSAL, NULL, 0);
    near_zcomp_lim(47, 48, CAPNP_ERR_TRAVERSAL, NULL, 0);
    near_zcomp_lim(48, 48, CAPNP_ERR_TRAVERSAL, NULL, 0);
    near_zcomp_lim(49, 48, CAPNP_ERR_TRAVERSAL, NULL, 0);
    near_zcomp_lim(50, 48, CAPNP_ERR_TRAVERSAL, NULL, 0);
  }
  trail_seg.data = trail;
  trail_seg.words = 4;
  expect_lim("trailing zero data word composite 8388604", &trail_seg, 1,
             8388608ull, CAPNP_OK, trail_ok, sizeof trail_ok);
}

static int sink_send(void *ctx, const uint8_t *data, size_t len) {
  (void)ctx;
  (void)data;
  (void)len;
  return 0;
}

static int sink_dispatch(void *server, uint64_t interface_id, uint16_t method_id,
                         const capnp_ptr_t *params, const capnp_bptr_t *results) {
  (void)server;
  (void)interface_id;
  (void)method_id;
  (void)params;
  (void)results;
  return CAPNP_OK;
}

static void send_bootstrap(capnp_rpc_conn_t *c) {
  capnp_builder_t b;
  capnp_bptr_t root, msg, slot, boot;
  uint8_t *flat = NULL;
  size_t len = 0;
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "boot root");
  CHECK(capnp_builder_struct(&root, MESSAGE_DW, MESSAGE_PW, &msg) == CAPNP_OK,
        "boot msg");
  CHECK(capnp_builder_set_u16(&msg, 0, CAPNP_RPC_MSG_BOOTSTRAP) == CAPNP_OK,
        "boot tag");
  CHECK(capnp_builder_slot(&msg, MESSAGE_DW, 0, &slot) == CAPNP_OK, "boot slot");
  CHECK(capnp_builder_struct(&slot, BOOTSTRAP_DW, BOOTSTRAP_PW, &boot) == CAPNP_OK,
        "boot body");
  CHECK(capnp_builder_set_u32(&boot, 0, 1) == CAPNP_OK, "boot qid");
  CHECK(capnp_builder_serialize(&b, &flat, &len) == CAPNP_OK, "boot flat");
  CHECK(capnp_rpc_handle(c, flat, len) == CAPNP_OK, "boot handled");
  free(flat);
  capnp_builder_free(&b);
}

static void send_host(capnp_rpc_conn_t *c, const char *host) {
  capnp_builder_t b;
  capnp_bptr_t root, msg, slot, call, target, payload, cd, content;
  uint8_t *flat = NULL;
  size_t len = 0;
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "call root");
  CHECK(capnp_builder_struct(&root, MESSAGE_DW, MESSAGE_PW, &msg) == CAPNP_OK,
        "call msg");
  CHECK(capnp_builder_set_u16(&msg, 0, CAPNP_RPC_MSG_CALL) == CAPNP_OK, "call tag");
  CHECK(capnp_builder_slot(&msg, MESSAGE_DW, 0, &slot) == CAPNP_OK, "call slot");
  CHECK(capnp_builder_struct(&slot, CALL_DW, CALL_PW, &call) == CAPNP_OK, "call");
  CHECK(capnp_builder_set_u32(&call, 0, 1) == CAPNP_OK, "qid");
  CHECK(capnp_builder_slot(&call, CALL_DW, 0, &slot) == CAPNP_OK, "target slot");
  CHECK(capnp_builder_struct(&slot, TARGET_DW, TARGET_PW, &target) == CAPNP_OK,
        "target");
  CHECK(capnp_builder_set_u16(&target, 4, 0) == CAPNP_OK, "imported tag");
  CHECK(capnp_builder_set_u32(&target, 0, 0) == CAPNP_OK, "export");
  CHECK(capnp_builder_slot(&call, CALL_DW, 1, &slot) == CAPNP_OK, "params slot");
  CHECK(capnp_builder_struct(&slot, PAYLOAD_DW, PAYLOAD_PW, &payload) == CAPNP_OK,
        "payload");
  CHECK(capnp_builder_slot(&payload, PAYLOAD_DW, 0, &slot) == CAPNP_OK,
        "content slot");
  CHECK(capnp_builder_struct(&slot, 1, 0, &content) == CAPNP_OK, "content");
  CHECK(capnp_builder_set_list_struct(&payload, PAYLOAD_DW, 1, 1, CAPDESC_DW,
                                      CAPDESC_PW, &cd) == CAPNP_OK,
        "cap table");
  CHECK(capnp_rpc_write_third_party_cap(c, &cd, host, 5000, 0xabcdefULL, 77) ==
            CAPNP_OK,
        "descriptor");
  CHECK(capnp_builder_serialize(&b, &flat, &len) == CAPNP_OK, "call flat");
  capnp_rpc_handle(c, flat, len);
  free(flat);
  capnp_builder_free(&b);
}

static void test_host(void) {
  static capnp_rpc_conn_t conn;
  capnp_rpc_introduction_t got;
  char host63[64];
  char host64[65];
  int calls = 0;

  memset(host63, 'h', 63);
  host63[63] = 0;
  memset(host64, 'h', 64);
  host64[64] = 0;
  capnp_rpc_init(&conn, sink_send, NULL);
  capnp_rpc_set_bootstrap(&conn, &calls, sink_dispatch);
  send_bootstrap(&conn);
  send_host(&conn, host63);
  CHECK(capnp_rpc_pending_introductions(&conn, &got, 1) == 1,
        "63-byte host is stored");
  CHECK(strlen(got.host) == 63 && strcmp(got.host, host63) == 0,
        "stored host is 63 bytes");
  CHECK(capnp_rpc_introduction_done(&conn, 0xabcdefULL) == 0, "63 cleared");
  send_host(&conn, host64);
  CHECK(capnp_rpc_pending_introductions(&conn, NULL, 0) == 0,
        "64-byte host is refused");
  capnp_rpc_free(&conn);
}

static char *json_chain(int n, int with_value, size_t *len) {
  size_t cap = (size_t)n * 16u + 8u;
  char *s = (char *)malloc(cap);
  size_t used = 0;
  int i;
  if (!s)
    return NULL;
  for (i = 0; i < n - 1; i++) {
    memcpy(s + used, "{\"next\":", 8);
    used += 8;
  }
  if (with_value) {
    memcpy(s + used, "{\"v\":1}", 7);
    used += 7;
  } else {
    memcpy(s + used, "{}", 2);
    used += 2;
  }
  for (i = 0; i < n - 1; i++)
    s[used++] = '}';
  s[used] = 0;
  *len = used;
  return s;
}

static void expect_json(capnp_dyn_t *d, int n, int with_value, int want,
                        const char *err) {
  char *text;
  size_t len = 0;
  uint8_t *out = NULL;
  size_t olen = 0;
  int rc;
  char label[64];
  text = json_chain(n, with_value, &len);
  CHECK(text != NULL, "json text");
  if (!text)
    return;
  rc = capnp_dyn_decode_json(d, "Node", text, len, &out, &olen);
  snprintf(label, sizeof label, "json n=%d leaf=%d", n, with_value);
  if (rc != want)
    CHECK(0, label);
  if (err && strcmp(capnp_dyn_error(d), err) != 0)
    CHECK(0, label);
  free(out);
  free(text);
}

static uint8_t *load_file(const char *path, size_t *n) {
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *buf;
  if (!f)
    return NULL;
  if (fseek(f, 0, SEEK_END) || (sz = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
    fclose(f);
    return NULL;
  }
  buf = (uint8_t *)malloc((size_t)sz);
  if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return NULL;
  }
  fclose(f);
  *n = (size_t)sz;
  return buf;
}

static void encode_depth(capnp_dyn_t *d, int n, int want);

static void test_json(const char *path) {
  size_t n = 0;
  uint8_t *req = load_file(path, &n);
  capnp_dyn_t *d = NULL;
  CHECK(req != NULL, "schema request");
  if (!req)
    return;
  CHECK(capnp_dyn_init(&d, req, n) == CAPNP_OK, "dyn init");
  free(req);
  if (!d)
    return;
  expect_json(d, 33, 0, CAPNP_OK, "");
  expect_json(d, 34, 0, CAPNP_ERR_KIND, "parse error");
  expect_json(d, 64, 0, CAPNP_ERR_KIND, "parse error");
  expect_json(d, 32, 1, CAPNP_OK, "");
  expect_json(d, 33, 1, CAPNP_ERR_KIND, "parse error");
  expect_json(d, 64, 1, CAPNP_ERR_KIND, "parse error");
  expect_json(d, 65, 0, CAPNP_ERR_KIND, "json: }");
  expect_json(d, 65, 1, CAPNP_ERR_KIND, "json: ?v?:1");
  encode_depth(d, 64, CAPNP_OK);
  encode_depth(d, 65, CAPNP_ERR_DEPTH);
  capnp_dyn_free(d);
}

static void encode_depth(capnp_dyn_t *d, int n, int want) {
  capnp_builder_t b;
  capnp_bptr_t root, body, slot;
  uint8_t *flat = NULL;
  size_t flen = 0;
  capnp_message_t m;
  capnp_ptr_t rp;
  char *json = NULL;
  size_t jlen = 0;
  int rc;
  int i;
  char label[64];
  capnp_builder_init(&b);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "encode root");
  CHECK(capnp_builder_struct(&root, 1, 1, &body) == CAPNP_OK, "encode struct");
  for (i = 0; i < n; i++) {
    CHECK(capnp_builder_set_u32(&body, 0, 1) == CAPNP_OK, "encode value");
    if (i + 1 == n)
      break;
    CHECK(capnp_builder_slot(&body, 1, 0, &slot) == CAPNP_OK, "encode slot");
    CHECK(capnp_builder_struct(&slot, 1, 1, &body) == CAPNP_OK, "encode next");
  }
  CHECK(capnp_builder_serialize(&b, &flat, &flen) == CAPNP_OK, "encode flat");
  capnp_builder_free(&b);
  memset(&m, 0, sizeof m);
  rc = capnp_message_from_flat(&m, flat, flen);
  if (rc == CAPNP_OK)
    rc = capnp_root(&m, &rp);
  if (rc == CAPNP_OK)
    rc = capnp_dyn_encode_json_short(d, "Node", &rp, &json, &jlen);
  snprintf(label, sizeof label, "encode short n=%d", n);
  if (rc != want)
    CHECK(0, label);
  if (want == CAPNP_OK && jlen == 0)
    CHECK(0, label);
  free(json);
  free(flat);
  capnp_message_free(&m);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: test_doc_bounds request.bin\n");
    return 2;
  }
  test_flat();
  test_setters();
  test_canon();
  test_interior_null();
  test_shapes();
  test_host();
  test_json(argv[1]);
  return harness_finish();
}
