#define _POSIX_C_SOURCE 200809L
#include "harness.h"
#include <capnp-janet/capnp_builder.h>

/* Hidden builder entry. The clear-zero binary links the library objects. */
int capnp_builder_drop_word(capnp_builder_t *b, uint32_t seg, size_t word);
#include <capnp-janet/capnp_kinds.h>
#include <capnp-janet/capnp_pointer.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
static void paint(capnp_builder_t *b, uint32_t seg, const uint64_t *w, size_t n) {
  size_t i;
  for (i = 0; i < n; i++)
    capnp_store_le64(b->segs[seg].data + i * CAPNP_WORD_BYTES, w[i]);
  b->segs[seg].words = n;
}
static void expect_seg(const capnp_builder_t *b, const char *name, uint32_t seg, const uint64_t *exp, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    int present = seg < b->nsegs && b->segs[seg].data != NULL &&
                  i < b->segs[seg].cap;
    uint64_t got = 0;
    if (present)
      got = capnp_load_le64(b->segs[seg].data + i * CAPNP_WORD_BYTES);
    if (exp[i] != 0) {
      if (!present || got != exp[i]) {
        fprintf(stderr, "FAIL %s seg%u[%zu] got %d:%llx want %llx\n", name, seg, i, present, (unsigned long long)got, (unsigned long long)exp[i]);
        g_failures++;
      }
    } else if (present && got != 0) {
      fprintf(stderr, "FAIL %s seg%u[%zu] got %llx want 0\n", name, seg, i, (unsigned long long)got);
      g_failures++;
    }
  }
}
static int root_paint(capnp_builder_t *b, const uint64_t *w, size_t n, capnp_bptr_t *root) {
  capnp_builder_init_sized(b, n);
  if (capnp_builder_root(b, root))
    return -1;
  paint(b, 0, w, n);
  return 0;
}
static void clear_root(const char *name, const uint64_t *in, size_t n, const uint64_t *want) {
  capnp_builder_t b;
  capnp_bptr_t root;
  memset(&b, 0, sizeof b);
  if (root_paint(&b, in, n, &root) != 0) {
    CHECK(0, name);
    capnp_builder_free(&b);
    return;
  }
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, name);
  expect_seg(&b, name, 0, want, n);
  capnp_builder_free(&b);
}
static int make_one(capnp_builder_t *b, capnp_bptr_t *body, size_t cap) {
  capnp_bptr_t root;
  capnp_builder_init_sized(b, cap);
  if (capnp_builder_root(b, &root) || capnp_builder_struct(&root, 0, 1, body))
    return -1;
  if (body->seg != 0 || body->word != 1 || b->segs[0].cap < cap)
    return -2;
  return 0;
}
static int make_two(capnp_builder_t *b, capnp_bptr_t *body) {
  capnp_bptr_t root, slot, obj;
  capnp_builder_init_sized(b, 2);
  capnp_builder_set_max_seg_words(b, 2);
  if (capnp_builder_root(b, &root) || capnp_builder_struct(&root, 0, 1, body))
    return -1;
  if (capnp_builder_slot(body, 0, 0, &slot))
    return -1;
  capnp_builder_set_max_seg_words(b, 8);
  if (capnp_builder_struct(&slot, 3, 0, &obj))
    return -1;
  if (b->nsegs < 2 || body->seg != 0 || body->word != 1)
    return -2;
  if (b->segs[0].cap < 2 || b->segs[1].cap < 3)
    return -3;
  return 0;
}
static int force_three(capnp_builder_t *b, capnp_bptr_t *body) {
  capnp_bptr_t root, slot, mid, pslot, obj;
  capnp_builder_init_sized(b, 2);
  capnp_builder_set_max_seg_words(b, 4);
  if (capnp_builder_root(b, &root) || capnp_builder_struct(&root, 0, 1, body))
    return -1;
  if (capnp_builder_slot(body, 0, 0, &slot) || capnp_builder_struct(&slot, 1, 1, &mid))
    return -1;
  capnp_builder_set_max_seg_words(b, 2);
  if (capnp_builder_slot(&mid, 1, 0, &pslot) || capnp_builder_struct(&pslot, 1, 0, &obj))
    return -1;
  if (b->nsegs < 3 || body->seg != 0 || body->word != 1)
    return -2;
  if (b->segs[0].cap < 2 || b->segs[1].cap < 3 || b->segs[2].cap < 2)
    return -3;
  return 0;
}
static int make_far_segs(capnp_builder_t *b) {
  capnp_bptr_t root, mid, tail;
  capnp_builder_init_sized(b, 2);
  capnp_builder_set_max_seg_words(b, 2);
  if (capnp_builder_root(b, &root))
    return -1;
  capnp_builder_set_max_seg_words(b, 4);
  if (capnp_builder_struct(&root, 2, 0, &mid))
    return -1;
  capnp_builder_set_max_seg_words(b, 3);
  if (capnp_builder_struct(&mid, 3, 0, &tail))
    return -1;
  if (b->nsegs < 3 || b->segs[0].cap < 2 || b->segs[1].cap < 2 ||
      b->segs[2].cap < 3)
    return -1;
  return 0;
}
static long vm_peak_kb(void) {
  FILE *fp = fopen("/proc/self/status", "r");
  char line[256];
  long kb = -1;
  if (!fp)
    return -1;
  while (fgets(line, sizeof line, fp)) {
    if (sscanf(line, "VmPeak: %ld", &kb) == 1)
      break;
  }
  fclose(fp);
  return kb;
}
static void test_rev_wires(void) {
  static const uint64_t c1_in[] = {0x0000000f00000001ull, 0x0002000000000004ull, 0x0000000100000004ull, 0x0000000100000004ull, 0x1111111111111111ull, 0x2222222222222222ull, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t c1_out[] = {0, 0, 0, 0, 0, 0, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t pad_in[] = {0x16ull, 0xa5a5a5a5a5a5a5a5ull, 0x30ull, 0x0000000100000000ull, 0xa5a5a5a5a5a5a5a5ull, 0xa5a5a5a5a5a5a5a5ull, 0x1111111111111111ull, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t pad_out[] = {0, 0xa5a5a5a5a5a5a5a5ull, 0, 0, 0xa5a5a5a5a5a5a5a5ull, 0xa5a5a5a5a5a5a5a5ull, 0, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t wc0_in[] = {0x0000000700000001ull, 0x0000000100000004ull, 0x0000000100000000ull, 0x1111111111111111ull, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t wc0_out[] = {0, 0, 0, 0x1111111111111111ull, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t wc1_in[] = {0x0000000f00000001ull, 0x0000000100000008ull, 0x0000000100000004ull, 0x0000000100000004ull, 0x1111111111111111ull, 0x2222222222222222ull, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t wc1_out[] = {0, 0, 0, 0, 0x1111111111111111ull, 0x2222222222222222ull, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t ov_in[] = {0x6ull, 0x0000000300000000ull, 0x1111111111111111ull, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t ov_out[] = {0, 0, 0, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t df_in[] = {0x16ull, 0xaaaaaaaaaaaaaaaaull, 0x12ull, 0x0001000100000000ull, 0x1111111111111111ull, 0, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t df_out[] = {0, 0xaaaaaaaaaaaaaaaaull, 0, 0, 0, 0, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t sf_in[] = {0x0aull, 0x1eull, 0xaaaaaaaaaaaaaaaaull, 0x1aull, 0x0001000100000000ull, 0x1111111111111111ull, 0, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t sf_out[] = {0, 0, 0xaaaaaaaaaaaaaaaaull, 0, 0, 0, 0, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t save_in[] = { 0x0002000000000000ull, 0x000100010000000cull, 0x00000037fffffff9ull, 0x0000000100000014ull, 0x1111111111111111ull, 0x2222222222222222ull, 0x0000000100000000ull, 0x3333333333333333ull, 0x4444444444444444ull, 0x4242424242424242ull, 0x5555555555555555ull};
  static const uint64_t save_out[] = {0, 0, 0, 0, 0, 0, 0, 0, 0x4444444444444444ull, 0, 0x5555555555555555ull};
  static const uint64_t past_in[] = {0x0000000f00000001ull, 0x0002000000000004ull, 0x0000000100000004ull, 0x0000000100000004ull, 0x1111111111111111ull, 0x4242424242424242ull, 0x5555555555555555ull};
  static const uint64_t past_out[] = {0, 0, 0, 0, 0, 0, 0x5555555555555555ull};
  static const uint64_t rr_in[] = {0x0001000100000000ull, 0x1111111111111111ull, 0x00000001fffffff4ull};
  static const uint64_t rr_out[] = {0, 0x1111111111111111ull, 0x00000001fffffff4ull};
  static const uint64_t land_in[] = {0x0aull, 0x1aull, 0xa2a2a2a2a2a2a2a2ull, 0x0000000100000000ull, 0x1111111111111111ull, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t land_out[] = {0, 0, 0xa2a2a2a2a2a2a2a2ull, 0, 0, 0xa5a5a5a5a5a5a5a5ull};
  static const uint64_t dbl_in[] = {0x0aull, 0x26ull, 0xa2ull, 0xa3ull, 0x3aull, 0x0000000100000000ull, 0xa6ull, 0x1111111111111111ull, 0xa8ull};
  static const uint64_t dbl_out[] = {0, 0, 0xa2ull, 0xa3ull, 0, 0, 0xa6ull, 0, 0xa8ull};
  static const uint64_t sp_in[] = {0x0001000100000000ull, 0x000000010000000cull, 0x0001000000000000ull, 0x00010000fffffff4ull, 0x4444444444444444ull, 0x1111111111111111ull, 0x6666666666666666ull};
  static const uint64_t sp_out[] = {0, 0, 0, 0, 0x4444444444444444ull, 0, 0x6666666666666666ull};
  static const uint64_t ca_in[] = {0x0002000000000000ull, 0x000000010000000cull, 0x0000000ffffffff9ull, 0x3333333333333333ull, 0x4444444444444444ull, 0x5555555555555555ull, 0x6666666666666666ull};
  static const uint64_t ca_out[] = {0, 0, 0, 0, 0, 0, 0x6666666666666666ull};
  static const uint64_t fit_in[] = {0x0000000f0000000dull, 0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull, 0x0002000000000004ull, 0x00000001ffffffecull, 0};
  static const uint64_t fit_out[] = {0, 0, 0x2222222222222222ull, 0x3333333333333333ull, 0, 0, 0};
  static const uint64_t ft_in[] = {0x0001000000000000ull, 0x0002000000000000ull, 0x00000001fffffff8ull, 0x0001000000000000ull, 0x0000000100000000ull, 0x1111111111111111ull, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t ft_out[] = {0, 0, 0x00000001fffffff8ull, 0x0001000000000000ull, 0, 0, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t ff_in[] = { 0x0001000000000000ull, 0x0002000000000000ull, 0x00000002fffffff8ull, 0x0001000000000018ull, 0, 0, 0, 0, 0, 0, 0x0000000100000000ull, 0x1111111111111111ull, 0, 0, 0, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t ff_out[] = {0, 0, 0, 0x0001000000000018ull, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t ffl_in[] = { 0x0000000e00000001ull, 0x0002000000000000ull, 0x00000002fffffff8ull, 0x0001000000000018ull, 0, 0, 0, 0, 0, 0, 0x0000000100000000ull, 0x1111111111111111ull, 0, 0, 0, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t ffl_out[] = {0, 0, 0, 0x0001000000000018ull, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xaaaaaaaaaaaaaaaaull};
  static const uint64_t fr_in[] = {0x0001000000000000ull, 0x0002000000000000ull, 0x00000001fffffff8ull, 0x2aull, 0, 0x0000000100000000ull, 0x1111111111111111ull, 0xbbbbbbbbbbbbbbbbull};
  static const uint64_t fr_out[] = {0, 0, 0x00000001fffffff8ull, 0x2aull, 0, 0, 0, 0xbbbbbbbbbbbbbbbbull};
  static const uint64_t frl_in[] = {0x0000000e00000001ull, 0x0002000000000000ull, 0x00000001fffffff8ull, 0x2aull, 0, 0x0000000100000000ull, 0x1111111111111111ull, 0xbbbbbbbbbbbbbbbbull};
  static const uint64_t frl_out[] = {0, 0, 0x00000001fffffff8ull, 0x2aull, 0, 0, 0, 0xbbbbbbbbbbbbbbbbull};
  static const uint64_t frc_in[] = { 0x0000000f00000001ull, 0x0001000000000004ull, 0x0002000000000000ull, 0x00000001fffffff8ull, 0x2aull, 0x0000000100000000ull, 0x1111111111111111ull, 0xbbbbbbbbbbbbbbbbull};
  static const uint64_t frc_out[] = {0, 0, 0, 0x00000001fffffff8ull, 0x2aull, 0, 0, 0xbbbbbbbbbbbbbbbbull};
  static const uint64_t r3_in[] = {0x1eull, 0x1111111111111111ull, 0x2222222222222222ull, 0, 0x0000000200000000ull};
  static const uint64_t r3_out[] = {0, 0, 0x2222222222222222ull, 0, 0};
  clear_root("tag_count", c1_in, 7, c1_out);
  clear_root("pad_kind", pad_in, 8, pad_out);
  clear_root("wc0", wc0_in, 5, wc0_out);
  clear_root("wc1", wc1_in, 7, wc1_out);
  clear_root("pad_overlap", ov_in, 4, ov_out);
  clear_root("pad_live", df_in, 7, df_out);
  clear_root("single_to_double", sf_in, 8, sf_out);
  clear_root("saved_tag", save_in, 11, save_out);
  clear_root("past_count", past_in, 7, past_out);
  clear_root("reread", rr_in, 3, rr_out);
  clear_root("farland", land_in, 6, land_out);
  clear_root("fardbl", dbl_in, 9, dbl_out);
  clear_root("spine_alias", sp_in, 7, sp_out);
  clear_root("comp_alias", ca_in, 7, ca_out);
  clear_root("comp_fit", fit_in, 7, fit_out);
  clear_root("flat_tag", ft_in, 7, ft_out);
  clear_root("flat_field", ff_in, 16, ff_out);
  clear_root("flat_field_list", ffl_in, 16, ffl_out);
  clear_root("flat_far", fr_in, 8, fr_out);
  clear_root("flat_far_list", frl_in, 8, frl_out);
  clear_root("flat_far_comp", frc_in, 8, frc_out);
  clear_root("far_pad_rev", r3_in, 5, r3_out);
}
static void test_oob(void) {
  capnp_builder_t b;
  capnp_bptr_t root;
  static const uint64_t partial[] = {0x0000000f0000000dull, 0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull, 0x0002000000000004ull, 0x00000001ffffffecull};
  static const uint64_t trunc[] = {0x0000004f00000015ull, 0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull, 0x4444444444444444ull, 0x5555555555555555ull, 0x0002000000000010ull, 0x00000001ffffffe4ull};
  static const uint64_t unk[] = {0x7ull, 0xaaaaaaaaaaaaaaaaull};
  memset(&b, 0, sizeof b);
  if (root_paint(&b, partial, 6, &root) != 0) {
    CHECK(0, "partial setup");
  } else {
    CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_ERR_BOUNDS, "partial");
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (root_paint(&b, trunc, 8, &root) != 0) {
    CHECK(0, "trunc setup");
  } else {
    CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_ERR_BOUNDS, "trunc");
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (root_paint(&b, unk, 2, &root) != 0) {
    CHECK(0, "unknown setup");
  } else {
    CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_ERR_KIND, "unknown");
    expect_seg(&b, "unknown", 0, unk, 2);
  }
  capnp_builder_free(&b);
}
static void test_multi(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint64_t s0[1], s1[5], e0[1], e1[5];
  uint64_t a0[2], a1[2], a2[3];
  uint64_t f0[2], f1[2], f2[3];
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 1);
  capnp_builder_set_max_seg_words(&b, 1);
  if (capnp_builder_root(&b, &root) ||
      (capnp_builder_set_max_seg_words(&b, 5), capnp_builder_struct(&root, 5, 0, &body)) ||
      b.nsegs < 2 || b.segs[1].cap < 5) {
    CHECK(0, "ms setup");
    capnp_builder_free(&b);
    return;
  }
  s0[0] = 0x0000000100000006ull;
  s1[0] = 0x0000000100000002ull;
  s1[1] = 0x0001000100000000ull;
  s1[2] = 0x1111111111111111ull;
  s1[3] = 0;
  s1[4] = 0xa5a5a5a5a5a5a5a5ull;
  paint(&b, 0, s0, 1);
  paint(&b, 1, s1, 5);
  root.b = &b;
  root.seg = 0;
  root.word = 0;
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "ms clear");
  e0[0] = 0;
  e1[0] = e1[1] = e1[2] = e1[3] = 0;
  e1[4] = s1[4];
  expect_seg(&b, "ms", 0, e0, 1);
  expect_seg(&b, "ms", 1, e1, 5);
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (make_far_segs(&b) != 0) {
    CHECK(0, "far_to_far segs");
    capnp_builder_free(&b);
    return;
  }
  a0[0] = 0x0001000000000000ull;
  a0[1] = 0x0000000100000002ull;
  a1[0] = 0x0000000200000002ull;
  a1[1] = 0xababababababababull;
  a2[0] = 0x0000000100000000ull;
  a2[1] = 0x1111111111111111ull;
  a2[2] = 0x2222222222222222ull;
  paint(&b, 0, a0, 2);
  paint(&b, 1, a1, 2);
  paint(&b, 2, a2, 3);
  root.b = &b;
  root.seg = 0;
  root.word = 0;
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "far_to_far");
  f0[0] = f0[1] = 0;
  f1[0] = 0;
  f1[1] = a1[1];
  f2[0] = f2[1] = 0;
  f2[2] = a2[2];
  expect_seg(&b, "far_to_far", 0, f0, 2);
  expect_seg(&b, "far_to_far", 1, f1, 2);
  expect_seg(&b, "far_to_far", 2, f2, 3);
  capnp_builder_free(&b);
}
static void test_shaped(void) {
  capnp_builder_t b;
  capnp_bptr_t body;
  uint64_t w[8], e[8];
  memset(&b, 0, sizeof b);
  if (make_one(&b, &body, 4) != 0) {
    CHECK(0, "struct setup");
    capnp_builder_free(&b);
    return;
  }
  w[0] = capnp_wp_make_struct(0, 0, 1);
  w[1] = capnp_wp_make_struct(0, 1, 0);
  w[2] = 0x2222222222222222ull;
  w[3] = 0x3333333333333333ull;
  paint(&b, 0, w, 4);
  CHECK(capnp_builder_clear_ptr(&body, 0, 0) == CAPNP_OK, "struct clear");
  e[0] = w[0];
  e[1] = e[2] = 0;
  e[3] = w[3];
  expect_seg(&b, "struct", 0, e, 4);
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (make_one(&b, &body, 5) != 0) {
    CHECK(0, "list setup");
    capnp_builder_free(&b);
    return;
  }
  w[0] = capnp_wp_make_struct(0, 0, 1);
  w[1] = capnp_wp_make_list(0, CAPNP_SZ_EIGHT, 2);
  w[2] = 0x1111111111111111ull;
  w[3] = 0x2222222222222222ull;
  w[4] = 0x3333333333333333ull;
  paint(&b, 0, w, 5);
  CHECK(capnp_builder_clear_ptr(&body, 0, 0) == CAPNP_OK, "list clear");
  e[0] = w[0];
  e[1] = e[2] = e[3] = 0;
  e[4] = w[4];
  expect_seg(&b, "list", 0, e, 5);
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (make_two(&b, &body) != 0) {
    CHECK(0, "single setup");
    capnp_builder_free(&b);
    return;
  }
  {
    uint64_t s0[2], s1[3], e0[2], e1[3];
    s0[0] = capnp_wp_make_struct(0, 0, 1);
    s0[1] = capnp_wp_make_far(0, 0, 1);
    s1[0] = capnp_wp_make_struct(0, 1, 0);
    s1[1] = 0xabcdef0123456789ull;
    s1[2] = 0x3333333333333333ull;
    paint(&b, 0, s0, 2);
    paint(&b, 1, s1, 3);
    CHECK(capnp_builder_clear_ptr(&body, 0, 0) == CAPNP_OK, "single clear");
    e0[0] = s0[0];
    e0[1] = 0;
    e1[0] = e1[1] = 0;
    e1[2] = s1[2];
    expect_seg(&b, "single", 0, e0, 2);
    expect_seg(&b, "single", 1, e1, 3);
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (force_three(&b, &body) != 0) {
    CHECK(0, "far setup");
    capnp_builder_free(&b);
    return;
  }
  {
    uint64_t s0[2], s1[3], s2[1], e0[2], e1[3], e2[1];
    s0[0] = capnp_wp_make_struct(0, 0, 1);
    s0[1] = capnp_wp_make_far(1, 0, 1);
    s1[0] = capnp_wp_make_far(0, 0, 2);
    s1[1] = capnp_wp_make_struct(0, 1, 0);
    s1[2] = 0xababababababababull;
    s2[0] = 0x1122334455667788ull;
    paint(&b, 0, s0, 2);
    paint(&b, 1, s1, 3);
    paint(&b, 2, s2, 1);
    CHECK(capnp_builder_clear_ptr(&body, 0, 0) == CAPNP_OK, "double clear");
    e0[0] = s0[0];
    e0[1] = 0;
    e1[0] = e1[1] = 0;
    e1[2] = s1[2];
    e2[0] = 0;
    expect_seg(&b, "double", 0, e0, 2);
    expect_seg(&b, "double", 1, e1, 3);
    expect_seg(&b, "double", 2, e2, 1);
  }
  capnp_builder_free(&b);
}
static void test_deep70(void) {
  static const size_t ns[] = {66u, 70u, 1000u};
  size_t t;
  for (t = 0; t < 3u; t++) {
    size_t nptr = ns[t], n = nptr + 3u, i;
    capnp_builder_t b;
    capnp_bptr_t body;
    uint64_t link = capnp_wp_make_struct(0, 0, 1);
    memset(&b, 0, sizeof b);
    if (make_one(&b, &body, n) != 0) {
      CHECK(0, "deep setup");
      capnp_builder_free(&b);
      return;
    }
    for (i = 0; i < nptr; i++)
      capnp_store_le64(b.segs[0].data + i * CAPNP_WORD_BYTES, link);
    capnp_store_le64(b.segs[0].data + nptr * CAPNP_WORD_BYTES, capnp_wp_make_struct(0, 1, 0));
    capnp_store_le64(b.segs[0].data + (nptr + 1u) * CAPNP_WORD_BYTES, 0x4242424242424242ull);
    capnp_store_le64(b.segs[0].data + (nptr + 2u) * CAPNP_WORD_BYTES, 0x3333333333333333ull);
    b.segs[0].words = n;
    CHECK(capnp_builder_clear_ptr(&body, 0, 0) == CAPNP_OK, "deep clear");
    CHECK(capnp_load_le64(b.segs[0].data) == link, "deep root");
    for (i = 1; i + 1u < n; i++) {
      if (capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES) != 0) {
        fprintf(stderr, "FAIL deep %zu word %zu\n", nptr, i);
        g_failures++;
        break;
      }
    }
    CHECK(capnp_load_le64(b.segs[0].data + (n - 1u) * CAPNP_WORD_BYTES) == 0x3333333333333333ull, "deep canary");
    capnp_builder_free(&b);
  }
}
static void test_flat_list(void) {
  enum { N = 100000 };
  capnp_builder_t b;
  capnp_bptr_t root;
  size_t i, total = 1u + (size_t)N + (size_t)N + 1u;
  long before, after, delta;
  uint64_t list, link, canary = 0x3333333333333333ull;
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, total);
  if (capnp_builder_root(&b, &root) || b.segs[0].cap < total) {
    CHECK(0, "flat setup");
    capnp_builder_free(&b);
    return;
  }
  list = capnp_wp_make_list(0, CAPNP_SZ_PTR, N);
  link = capnp_wp_make_struct(99999, 1, 0);
  capnp_store_le64(b.segs[0].data, list);
  for (i = 0; i < (size_t)N; i++) {
    capnp_store_le64(b.segs[0].data + (1u + i) * CAPNP_WORD_BYTES, link);
    capnp_store_le64(b.segs[0].data + (1u + (size_t)N + i) * CAPNP_WORD_BYTES, 0x4242424242424242ull);
  }
  capnp_store_le64(b.segs[0].data + (total - 1u) * CAPNP_WORD_BYTES, canary);
  b.segs[0].words = total;
  before = vm_peak_kb();
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "flat clear");
  after = vm_peak_kb();
  delta = after - before;
  if (capnp_load_le64(b.segs[0].data + (1u + (size_t)N) * CAPNP_WORD_BYTES) != 0 ||
      capnp_load_le64(b.segs[0].data + (1u + (size_t)N + (size_t)N / 2u) *
                                          CAPNP_WORD_BYTES) != 0 ||
      capnp_load_le64(b.segs[0].data + (total - 2u) * CAPNP_WORD_BYTES) != 0) {
    fprintf(stderr, "FAIL flat secret remains\n");
    g_failures++;
  }
  if (b.segs[0].words > total - 1u &&
      capnp_load_le64(b.segs[0].data + (total - 1u) * CAPNP_WORD_BYTES) != canary) {
    fprintf(stderr, "FAIL flat canary\n");
    g_failures++;
  }
  if (before < 0 || after < 0 || delta > 256) {
    fprintf(stderr, "FAIL flat VmPeak before %ld after %ld delta %ld\n", before, after, delta);
    g_failures++;
  }
  capnp_builder_free(&b);
}
static int chain_clear(size_t n, int far) {
  capnp_builder_t b;
  capnp_bptr_t body;
  size_t i, total;
  uint64_t link = capnp_wp_make_struct(0, 0, 1);
  uint64_t leaf = capnp_wp_make_struct(0, 1, 0);
  uint64_t secret = 0x4242424242424242ull;
  uint64_t canary = 0x3333333333333333ull;
  int rc;
  memset(&b, 0, sizeof b);
  if (!far) {
    total = n + 3u;
    if (make_one(&b, &body, total) != 0) {
      capnp_builder_free(&b);
      return 2;
    }
    for (i = 0; i < n; i++)
      capnp_store_le64(b.segs[0].data + i * CAPNP_WORD_BYTES, link);
    capnp_store_le64(b.segs[0].data + n * CAPNP_WORD_BYTES, leaf);
    capnp_store_le64(b.segs[0].data + (n + 1u) * CAPNP_WORD_BYTES, secret);
    capnp_store_le64(b.segs[0].data + (n + 2u) * CAPNP_WORD_BYTES, canary);
    b.segs[0].words = total;
  } else {
    size_t data_at;
    total = n * 2u + 5u;
    data_at = 2u + n * 2u;
    if (make_one(&b, &body, total) != 0) {
      capnp_builder_free(&b);
      return 2;
    }
    capnp_store_le64(b.segs[0].data, capnp_wp_make_struct(0, 0, 1));
    capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, capnp_wp_make_far(0, 2, 0));
    for (i = 0; i < n; i++) {
      size_t landing = 2u + 2u * i;
      capnp_store_le64(b.segs[0].data + landing * CAPNP_WORD_BYTES, link);
      capnp_store_le64(b.segs[0].data + (landing + 1u) * CAPNP_WORD_BYTES, capnp_wp_make_far(0, (uint32_t)(landing + 2u), 0));
    }
    capnp_store_le64(b.segs[0].data + data_at * CAPNP_WORD_BYTES, leaf);
    capnp_store_le64(b.segs[0].data + (data_at + 1u) * CAPNP_WORD_BYTES, secret);
    capnp_store_le64(b.segs[0].data + (data_at + 2u) * CAPNP_WORD_BYTES, canary);
    b.segs[0].words = total;
    rc = capnp_builder_clear_ptr(&body, 0, 0);
    if (rc != CAPNP_OK) {
      capnp_builder_free(&b);
      return 3;
    }
    if (capnp_load_le64(b.segs[0].data + (data_at + 2u) * CAPNP_WORD_BYTES) !=
            canary ||
        capnp_load_le64(b.segs[0].data + (data_at + 1u) * CAPNP_WORD_BYTES) != 0) {
      capnp_builder_free(&b);
      return 4;
    }
    capnp_builder_free(&b);
    return 0;
  }
  rc = capnp_builder_clear_ptr(&body, 0, 0);
  if (rc != CAPNP_OK) {
    capnp_builder_free(&b);
    return 3;
  }
  if (capnp_load_le64(b.segs[0].data + (n + 2u) * CAPNP_WORD_BYTES) != canary ||
      capnp_load_le64(b.segs[0].data + (n + 1u) * CAPNP_WORD_BYTES) != 0) {
    capnp_builder_free(&b);
    return 4;
  }
  capnp_builder_free(&b);
  return 0;
}
struct chain_job {
  size_t n;
  int far;
  int rc;
};
static void *chain_thread(void *arg) {
  struct chain_job *job = arg;
  job->rc = chain_clear(job->n, job->far);
  return NULL;
}
static void run_small(size_t n, int far, const char *name) {
  pthread_t th;
  pthread_attr_t attr;
  struct chain_job job;
  size_t got = 0;
  int rc;
  job.n = n;
  job.far = far;
  job.rc = 9;
  rc = pthread_attr_init(&attr);
  CHECK(rc == 0, "attr");
  if (rc)
    return;
  rc = pthread_attr_setstacksize(&attr, 256 * 1024);
  CHECK(rc == 0, "stack");
  pthread_attr_getstacksize(&attr, &got);
  CHECK(got >= 256 * 1024 && got < 512 * 1024, "stack readback");
  rc = pthread_create(&th, &attr, chain_thread, &job);
  pthread_attr_destroy(&attr);
  CHECK(rc == 0, name);
  if (rc)
    return;
  CHECK(pthread_join(th, NULL) == 0, "join");
  CHECK(job.rc == 0, name);
}
static int heap_fail_child(void) {
#if defined(__SANITIZE_ADDRESS__)
  return 0;
#else
  capnp_builder_t b;
  capnp_bptr_t body;
  enum { N = 80 };
  size_t i, total = N + 3u;
  struct rlimit rl;
  char buf[256];
  long pages = 0;
  int fd, n;
  uint64_t link = capnp_wp_make_struct(0, 0, 1);
  memset(&b, 0, sizeof b);
  if (make_one(&b, &body, total) != 0)
    return 2;
  for (i = 0; i < N; i++)
    capnp_store_le64(b.segs[0].data + i * CAPNP_WORD_BYTES, link);
  capnp_store_le64(b.segs[0].data + (size_t)N * CAPNP_WORD_BYTES, capnp_wp_make_struct(0, 1, 0));
  capnp_store_le64(b.segs[0].data + ((size_t)N + 1u) * CAPNP_WORD_BYTES, 0x4242424242424242ull);
  capnp_store_le64(b.segs[0].data + ((size_t)N + 2u) * CAPNP_WORD_BYTES, 0x3333333333333333ull);
  b.segs[0].words = total;
  mallopt(M_MMAP_THRESHOLD, 4096);
  fd = open("/proc/self/statm", O_RDONLY);
  if (fd < 0)
    return 2;
  n = (int)read(fd, buf, sizeof buf - 1);
  close(fd);
  if (n <= 0)
    return 2;
  buf[n] = 0;
  pages = strtol(buf, NULL, 10);
  if (pages < 1)
    return 2;
  rl.rlim_cur = (rlim_t)pages * (rlim_t)sysconf(_SC_PAGESIZE);
  rl.rlim_max = rl.rlim_cur;
  if (setrlimit(RLIMIT_AS, &rl) != 0)
    return 2;
  {
    int n = 0;
    while (n < 100000) {
      void *volatile chunk = malloc(256);
      if (!chunk)
        break;
      memset(chunk, 1, 256);
      n++;
    }
    if (n == 100000)
      return 2;
  }
  if (capnp_builder_clear_ptr(&body, 0, 0) != CAPNP_OK)
    return 1;
  if (capnp_load_le64(b.segs[0].data + ((size_t)N + 1u) * CAPNP_WORD_BYTES) != 0)
    return 3;
  return 0;
#endif
}
#ifdef __SANITIZE_ADDRESS__
#define HEAP_NUM 0
#else
#define HEAP_NUM 1
#endif
static int under_valgrind(void) {
  const char *preload = getenv("LD_PRELOAD");
  FILE *maps;
  char line[512];
  if (preload && strstr(preload, "valgrind"))
    return 1;
  maps = fopen("/proc/self/maps", "r");
  if (!maps)
    return 0;
  while (fgets(line, sizeof line, maps)) {
    if (strstr(line, "vgpreload")) {
      fclose(maps);
      return 1;
    }
  }
  fclose(maps);
  return 0;
}
static void test_heap_fail(void) {
  pid_t pid;
  int status = 0;
  if (under_valgrind())
    return;
  pid = fork();
  CHECK(pid >= 0, "fork");
  if (pid < 0)
    return;
  if (pid == 0)
    _exit(heap_fail_child());
  CHECK(waitpid(pid, &status, 0) == pid, "wait");
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "heap fail");
  if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
    fprintf(stderr, "heap child status %d\n", WEXITSTATUS(status));
}
static int lay_segs(capnp_builder_t *b, int nseg) {
  capnp_bptr_t root, body, slot, mid, mslot, tail;
  memset(b, 0, sizeof *b);
  capnp_builder_init_sized(b, 4);
  capnp_builder_set_max_seg_words(b, 8);
  if (capnp_builder_root(b, &root) || capnp_builder_struct(&root, 0, 1, &body))
    return -1;
  b->segs[0].words = b->segs[0].cap;
  if (capnp_builder_slot(&body, 0, 0, &slot))
    return -2;
  if (nseg == 2) {
    if (capnp_builder_struct(&slot, 1, 0, &mid))
      return -3;
  } else if (capnp_builder_struct(&slot, 0, 1, &mid)) {
    return -4;
  } else {
    b->segs[b->nsegs - 1u].words = b->segs[b->nsegs - 1u].cap;
    if (capnp_builder_slot(&mid, 0, 0, &mslot) ||
        capnp_builder_struct(&mslot, 1, 0, &tail))
      return -5;
  }
  if ((int)b->nsegs != nseg || b->segs[0].cap < 3 || b->segs[1].cap < 2)
    return -6;
  if (nseg == 3 && b->segs[2].cap < 1)
    return -7;
  return 0;
}
static void test_shared_far(void) {
  static const uint64_t two0[] = {0x0002000000000000ull, 0x0000000100000002ull, 0x0000000100000002ull};
  static const uint64_t obj[] = {0x0000000100000000ull, 0x1111111111111111ull};
  static const uint64_t list0[] = {0x0000001600000001ull, 0x0000000100000002ull, 0x0000000100000002ull};
  static const uint64_t df0[] = {0x0002000000000000ull, 0x0000000100000006ull, 0x0000000100000006ull};
  static const uint64_t df1[] = {0x0000000200000002ull, 0x0000000100000000ull};
  static const uint64_t df2[] = {0x1111111111111111ull};
  static const uint64_t z3[] = {0, 0, 0};
  static const uint64_t z2[] = {0, 0};
  static const uint64_t z1[] = {0};
  static const struct {
    const char *name;
    int nseg;
    const uint64_t *w0, *w1, *w2;
  } cases[] = {
      {"two far", 2, two0, obj, NULL}, {"far list", 2, list0, obj, NULL}, {"double far", 3, df0, df1, df2}, };
  size_t i;
  for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    capnp_builder_t b;
    capnp_bptr_t root;
    int setup = lay_segs(&b, cases[i].nseg);
    CHECK(setup == 0, cases[i].name);
    if (setup != 0) {
      capnp_builder_free(&b);
      continue;
    }
    paint(&b, 0, cases[i].w0, 3);
    paint(&b, 1, cases[i].w1, 2);
    if (cases[i].w2)
      paint(&b, 2, cases[i].w2, 1);
    root.b = &b;
    root.seg = 0;
    root.word = 0;
    {
      uint32_t nsegs = b.nsegs;
      size_t ws0 = b.segs[0].words, ws1 = b.segs[1].words;
      size_t ws2 = cases[i].w2 ? b.segs[2].words : 0;
      CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, cases[i].name);
      CHECK(b.nsegs == nsegs, "seg len");
      CHECK(b.segs[0].words == ws0, "seg len");
      CHECK(b.segs[1].words == ws1, "seg len");
      if (cases[i].w2)
        CHECK(b.segs[2].words == ws2, "seg len");
    }
    expect_seg(&b, cases[i].name, 0, z3, 3);
    expect_seg(&b, cases[i].name, 1, z2, 2);
    if (cases[i].w2)
      expect_seg(&b, cases[i].name, 2, z1, 1);
    capnp_builder_free(&b);
  }
}
static int field_rc(capnp_builder_t *b, uint16_t index) {
  capnp_segment_t segs[4];
  capnp_message_t m;
  capnp_ptr_t root, out;
  uint32_t i;
  int rc;
  if (b->nsegs > 4)
    return -1;
  for (i = 0; i < b->nsegs; i++) {
    segs[i].data = b->segs[i].data;
    segs[i].words = b->segs[i].words;
  }
  memset(&m, 0, sizeof m);
  capnp_message_init(&m);
  rc = capnp_message_from_segments(&m, segs, b->nsegs);
  if (rc == CAPNP_OK)
    rc = capnp_root(&m, &root);
  if (rc == CAPNP_OK)
    rc = capnp_getp(&root, index, &out);
  capnp_message_free(&m);
  return rc;
}
static void test_one_far(void) {
  static const uint64_t two0[] = {0x0002000000000000ull, 0x0000000100000002ull, 0x0000000100000002ull};
  static const uint64_t obj[] = {0x0000000100000000ull, 0x1111111111111111ull};
  static const uint64_t e0[] = {0x0002000000000000ull, 0, 0x0000000100000002ull};
  static const uint64_t e1[] = {0, 0};
  capnp_builder_t b;
  capnp_bptr_t slot;
  uint32_t nsegs;
  size_t ws0, ws1;
  int setup = lay_segs(&b, 2);
  CHECK(setup == 0, "one far setup");
  if (setup != 0) {
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, two0, 3);
  paint(&b, 1, obj, 2);
  nsegs = b.nsegs;
  ws0 = b.segs[0].words;
  ws1 = b.segs[1].words;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 1;
  CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, "one far");
  CHECK(b.nsegs == nsegs, "one far segs");
  CHECK(b.segs[0].words == ws0 && b.segs[1].words == ws1 && b.segs[1].words >= 1, "one far len");
  expect_seg(&b, "one far", 0, e0, 3);
  expect_seg(&b, "one far", 1, e1, 2);
  CHECK(field_rc(&b, 1) == CAPNP_OK, "one far getp");
  capnp_builder_free(&b);
}
static void test_orphan_fars(int as_list, const char *name) {
  static const uint64_t farw = 0x0000000100000002ull;
  static const uint64_t obj[] = {0x0000000100000000ull, 0x1111111111111111ull};
  static const uint64_t z2[] = {0, 0};
  capnp_builder_t b;
  capnp_orphan_t o;
  capnp_bptr_t slot, body;
  uint32_t nsegs;
  size_t ws0, ws1;
  int rc;
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  capnp_builder_init_sized(&b, 2);
  capnp_builder_set_max_seg_words(&b, 2);
  if (as_list)
    rc = capnp_builder_new_orphan_list(&b, CAPNP_SZ_PTR, 2, &o, &slot);
  else
    rc = capnp_builder_new_orphan_struct(&b, 0, 2, &o, &slot);
  CHECK(rc == CAPNP_OK, name);
  if (rc != CAPNP_OK) {
    capnp_builder_free(&b);
    return;
  }
  rc = capnp_builder_struct(&slot, 1, 0, &body);
  CHECK(rc == CAPNP_OK && b.nsegs >= 2 && b.segs[1].cap >= 2, name);
  if (rc != CAPNP_OK || b.nsegs < 2 || b.segs[1].cap < 2) {
    capnp_builder_orphan_free(&o);
    capnp_builder_free(&b);
    return;
  }
  capnp_store_le64(b.segs[slot.seg].data + slot.word * CAPNP_WORD_BYTES, farw);
  capnp_store_le64(b.segs[slot.seg].data + (slot.word + 1u) * CAPNP_WORD_BYTES, farw);
  paint(&b, 1, obj, 2);
  nsegs = b.nsegs;
  ws0 = b.segs[0].words;
  ws1 = b.segs[1].words;
  rc = capnp_builder_orphan_free(&o);
  CHECK(rc == CAPNP_OK, name);
  CHECK(b.nsegs == nsegs, name);
  CHECK(b.segs[0].words == ws0 && b.segs[1].words == ws1, name);
  expect_seg(&b, name, 0, z2, 2);
  expect_seg(&b, name, 1, z2, 2);
  capnp_builder_free(&b);
}
static void test_cap_word(void) {
  capnp_builder_t b;
  capnp_bptr_t root;
  uint64_t exp[2];
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 2);
  if (capnp_builder_root(&b, &root) || b.segs[0].cap < 2) {
    CHECK(0, "cap word setup");
    capnp_builder_free(&b);
    return;
  }
  capnp_store_le64(b.segs[0].data, 0);
  capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, 0xabcdef0123456789ull);
  b.segs[0].words = 1;
  exp[0] = 0;
  exp[1] = 0xabcdef0123456789ull;
  expect_seg(&b, "cap word", 0, exp, 2);
  capnp_builder_free(&b);
}
static int cycle_child(void) {
  struct rlimit rl;
  capnp_builder_t b;
  capnp_bptr_t root;
  uint64_t w[2];
  memset(&rl, 0, sizeof rl);
  rl.rlim_cur = (rlim_t)128 << 20;
  rl.rlim_max = rl.rlim_cur;
  if (!under_valgrind()) {
    setrlimit(RLIMIT_AS, &rl);
    alarm(2);
  }
  w[0] = capnp_wp_make_struct(0, 0, 1);
  w[1] = capnp_wp_make_struct(-1, 0, 1);
  memset(&b, 0, sizeof b);
  if (root_paint(&b, w, 2, &root) != 0)
    _exit(4);
  if (capnp_builder_clear_ptr(&root, 0, 0) != CAPNP_OK)
    _exit(5);
  if (b.nsegs != 1 || b.segs[0].words > 2 || b.segs[0].words == 0)
    _exit(6);
  if (capnp_load_le64(b.segs[0].data) != 0 ||
      capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) != 0)
    _exit(7);
  capnp_builder_free(&b);
  _exit(0);
}
static void test_cycle(void) {
  pid_t pid;
  int status = 0;
  pid = fork();
  CHECK(pid >= 0, "cycle fork");
  if (pid < 0)
    return;
  if (pid == 0)
    cycle_child();
  CHECK(waitpid(pid, &status, 0) == pid, "cycle wait");
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "cycle");
  if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0))
    fprintf(stderr, "cycle status %d\n", status);
}
static int segs_cap(capnp_builder_t *b, size_t c0, size_t c1) {
  capnp_bptr_t root, body, slot, obj;
  uint16_t n1 = c1 > 65535u ? 1u : (uint16_t)c1;
  memset(b, 0, sizeof *b);
  capnp_builder_init_sized(b, c0);
  capnp_builder_set_max_seg_words(b, c0);
  if (capnp_builder_root(b, &root) || capnp_builder_struct(&root, 0, 1, &body))
    return -1;
  if (b->segs[0].cap < c0)
    return -2;
  b->segs[0].words = b->segs[0].cap;
  if (capnp_builder_slot(&body, 0, 0, &slot))
    return -3;
  capnp_builder_set_max_seg_words(b, c1);
  if (capnp_builder_struct(&slot, n1, 0, &obj))
    return -4;
  if (b->nsegs < 2 || b->segs[1].cap < c1)
    return -5;
  return 0;
}
static void test_far_depth64(void) {
  enum { N = 65 };
  capnp_builder_t b;
  capnp_bptr_t root;
  uint64_t s0[N];
  uint64_t s1[3] = {0x0000000100000000ull, 0x4242424242424242ull, 0x3333333333333333ull};
  uint64_t e1[3] = {0, 0, 0x3333333333333333ull};
  size_t ws0, ws1;
  uint32_t nsegs;
  int i;
  memset(&b, 0, sizeof b);
  if (segs_cap(&b, N, 3) != 0) {
    CHECK(0, "far64 setup");
    capnp_builder_free(&b);
    return;
  }
  for (i = 0; i < 64; i++)
    s0[i] = 0x0001000000000000ull;
  s0[64] = 0x0000000100000002ull;
  paint(&b, 0, s0, N);
  paint(&b, 1, s1, 3);
  nsegs = b.nsegs;
  ws0 = b.segs[0].words;
  ws1 = b.segs[1].words;
  root.b = &b;
  root.seg = 0;
  root.word = 0;
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "far64");
  CHECK(b.nsegs == nsegs && b.segs[0].words == ws0 && b.segs[1].words == ws1, "far64 len");
  memset(s0, 0, sizeof s0);
  expect_seg(&b, "far64", 0, s0, N);
  expect_seg(&b, "far64", 1, e1, 3);
  capnp_builder_free(&b);
}
static void test_zero_word_before(void) {
  static const uint64_t in[] = {0x0000000e00000001ull, 0x00000000fffffff4ull, 0x0000000000002222ull};
  static const uint64_t out[] = {0, 0, 0x0000000000002222ull};
  static const uint64_t far[] = {0x0000000100000002ull};
  static const uint64_t land[] = {0x00000000fffffff8ull, 0x0000000000002222ull};
  static const uint64_t far0[] = {0};
  static const uint64_t land0[] = {0, 0x0000000000002222ull};
  capnp_builder_t b;
  capnp_bptr_t root;
  clear_root("zero-before", in, 3, out);
  memset(&b, 0, sizeof b);
  if (segs_cap(&b, 2, 2) != 0) {
    CHECK(0, "zero-before far setup");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, far, 1);
  paint(&b, 1, land, 2);
  root.b = &b;
  root.seg = 0;
  root.word = 0;
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "zero-before far");
  expect_seg(&b, "zero-before far", 0, far0, 1);
  expect_seg(&b, "zero-before far", 1, land0, 2);
  capnp_builder_free(&b);
}
static void test_disown_far_pad(void) {
  capnp_builder_t b;
  capnp_bptr_t body, slot;
  capnp_orphan_t o;
  static const uint64_t s0[] = {0x0000000100000002ull};
  static const uint64_t s1[] = {0x0000000100000000ull, 0x1111111111111111ull, 0x0000000000003333ull};
  static const uint64_t e0[] = {0};
  static const uint64_t e1[] = {0, 0, 0x0000000000003333ull};
  static const uint64_t d0[] = {0x0000000100000006ull};
  static const uint64_t d1[] = {0x0000000200000002ull, 0x0000000100000000ull};
  static const uint64_t d2[] = {0x1111111111111111ull, 0x0000000000003333ull};
  static const uint64_t z0[] = {0};
  static const uint64_t z1[] = {0, 0};
  static const uint64_t z2[] = {0, 0x0000000000003333ull};
  size_t ws0, ws1, ws2;
  uint32_t nsegs;
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (make_two(&b, &body) != 0) {
    CHECK(0, "disown far setup");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, s0, 1);
  paint(&b, 1, s1, 3);
  nsegs = b.nsegs;
  ws0 = b.segs[0].words;
  ws1 = b.segs[1].words;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  {
    struct mallinfo mi0;
    int check_uord = HEAP_NUM && !under_valgrind();
    if (check_uord)
      mi0 = mallinfo();
    CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "disown far");
    CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "disown far free");
    if (check_uord) {
      struct mallinfo mi1 = mallinfo();
      CHECK(sizeof(void *) == 8 ? (size_t)mi1.uordblks - (size_t)mi0.uordblks == 400 : (size_t)mi1.uordblks - (size_t)mi0.uordblks <= 272, "disown far uord");
    }
  }
  CHECK(b.nsegs == nsegs && b.segs[0].words == ws0 && b.segs[1].words == ws1, "disown far len");
  expect_seg(&b, "disown far", 0, e0, 1);
  expect_seg(&b, "disown far", 1, e1, 3);
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (make_far_segs(&b) != 0) {
    CHECK(0, "disown dfar setup");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, d0, 1);
  paint(&b, 1, d1, 2);
  paint(&b, 2, d2, 2);
  nsegs = b.nsegs;
  ws0 = b.segs[0].words;
  ws1 = b.segs[1].words;
  ws2 = b.segs[2].words;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "disown dfar");
  CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "disown dfar free");
  CHECK(b.nsegs == nsegs && b.segs[0].words == ws0 && b.segs[1].words == ws1 &&
            b.segs[2].words == ws2, "disown dfar len");
  expect_seg(&b, "disown dfar", 0, z0, 1);
  expect_seg(&b, "disown dfar", 1, z1, 2);
  expect_seg(&b, "disown dfar", 2, z2, 2);
  capnp_builder_free(&b);
}
static void test_far_chain(size_t hops, int disown, const char *name) {
  size_t n = hops + 3u;
  size_t i, ws;
  uint32_t nsegs;
  capnp_builder_t b;
  capnp_bptr_t root;
  uint64_t *exp;
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, n);
  if (b.nsegs != 1 || b.segs[0].cap < n) {
    CHECK(0, name);
    capnp_builder_free(&b);
    return;
  }
  b.segs[0].words = n;
  for (i = 0; i < hops; i++)
    capnp_store_le64(b.segs[0].data + i * CAPNP_WORD_BYTES, capnp_wp_make_far(0, (uint32_t)(i + 1u), 0));
  capnp_store_le64(b.segs[0].data + hops * CAPNP_WORD_BYTES, 0x0000000100000000ull);
  capnp_store_le64(b.segs[0].data + (hops + 1u) * CAPNP_WORD_BYTES, 0x4242424242424242ull);
  capnp_store_le64(b.segs[0].data + (hops + 2u) * CAPNP_WORD_BYTES, 0x3333333333333333ull);
  nsegs = b.nsegs;
  ws = b.segs[0].words;
  root.b = &b;
  root.seg = 0;
  root.word = 0;
  if (disown) {
    capnp_orphan_t o;
    memset(&o, 0, sizeof o);
    CHECK(capnp_builder_disown(&root, &o) == CAPNP_OK &&
              capnp_builder_orphan_free(&o) == CAPNP_OK, name);
  } else
    CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, name);
  CHECK(b.nsegs == nsegs && b.segs[0].words == ws, name);
  exp = (uint64_t *)calloc(n, sizeof *exp);
  CHECK(exp != NULL, name);
  if (!exp) {
    capnp_builder_free(&b);
    return;
  }
  exp[n - 1u] = 0x3333333333333333ull;
  expect_seg(&b, name, 0, exp, n);
  free(exp);
  capnp_builder_free(&b);
}
static void test_far_chain_two(size_t hops, const char *name) {
  size_t n0, n1, i, ws0, ws1;
  uint32_t nsegs;
  capnp_builder_t b;
  capnp_bptr_t root;
  uint64_t *e0, *e1;
  if (hops % 2u == 1u) {
    n0 = hops / 2u + 1u;
    n1 = hops / 2u + 3u;
  } else {
    n0 = hops / 2u + 3u;
    n1 = hops / 2u;
  }
  memset(&b, 0, sizeof b);
  if (segs_cap(&b, n0, n1) != 0 || b.segs[0].cap < n0 || b.segs[1].cap < n1) {
    CHECK(0, name);
    capnp_builder_free(&b);
    return;
  }
  b.segs[0].words = n0;
  b.segs[1].words = n1;
  memset(b.segs[0].data, 0, n0 * CAPNP_WORD_BYTES);
  memset(b.segs[1].data, 0, n1 * CAPNP_WORD_BYTES);
  for (i = 0; i < hops; i++) {
    if (i % 2u == 0u)
      capnp_store_le64(b.segs[0].data + (i / 2u) * CAPNP_WORD_BYTES, capnp_wp_make_far(0, (uint32_t)(i / 2u), 1));
    else
      capnp_store_le64(b.segs[1].data + (i / 2u) * CAPNP_WORD_BYTES, capnp_wp_make_far(0, (uint32_t)(i / 2u + 1u), 0));
  }
  if (hops % 2u == 1u) {
    size_t k = hops / 2u;
    capnp_store_le64(b.segs[1].data + k * CAPNP_WORD_BYTES, 0x0000000100000000ull);
    capnp_store_le64(b.segs[1].data + (k + 1u) * CAPNP_WORD_BYTES, 0x4242424242424242ull);
    capnp_store_le64(b.segs[1].data + (k + 2u) * CAPNP_WORD_BYTES, 0x3333333333333333ull);
  } else {
    size_t k = hops / 2u;
    capnp_store_le64(b.segs[0].data + k * CAPNP_WORD_BYTES, 0x0000000100000000ull);
    capnp_store_le64(b.segs[0].data + (k + 1u) * CAPNP_WORD_BYTES, 0x4242424242424242ull);
    capnp_store_le64(b.segs[0].data + (k + 2u) * CAPNP_WORD_BYTES, 0x3333333333333333ull);
  }
  nsegs = b.nsegs;
  ws0 = b.segs[0].words;
  ws1 = b.segs[1].words;
  root.b = &b;
  root.seg = 0;
  root.word = 0;
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, name);
  CHECK(b.nsegs == nsegs && b.segs[0].words == ws0 && b.segs[1].words == ws1, name);
  e0 = (uint64_t *)calloc(n0, sizeof *e0);
  e1 = (uint64_t *)calloc(n1, sizeof *e1);
  CHECK(e0 && e1, name);
  if (!e0 || !e1) {
    free(e0);
    free(e1);
    capnp_builder_free(&b);
    return;
  }
  if (hops % 2u == 1u)
    e1[n1 - 1u] = 0x3333333333333333ull;
  else
    e0[n0 - 1u] = 0x3333333333333333ull;
  expect_seg(&b, name, 0, e0, n0);
  expect_seg(&b, name, 1, e1, n1);
  free(e0);
  free(e1);
  capnp_builder_free(&b);
}
static void seg3_op(const char *name, int disown, int want, const uint64_t *w0, size_t n0, const uint64_t *e0, const uint64_t *w1, size_t n1, const uint64_t *e1, const uint64_t *w2, size_t n2, const uint64_t *e2) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  int rc;
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (make_far_segs(&b) != 0) {
    CHECK(0, name);
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, w0, n0);
  paint(&b, 1, w1, n1);
  paint(&b, 2, w2, n2);
  b.segs[0].words = n0;
  b.segs[1].words = n1;
  b.segs[2].words = n2;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  if (disown) {
    rc = capnp_builder_disown(&slot, &o);
    if (rc == CAPNP_OK)
      rc = capnp_builder_orphan_free(&o);
  } else {
    rc = capnp_builder_clear_ptr(&slot, 0, 0);
  }
  CHECK(rc == want, name);
  CHECK(b.segs[0].words == n0 && b.segs[1].words == n1 && b.segs[2].words == n2, name);
  expect_seg(&b, name, 0, e0, n0);
  expect_seg(&b, name, 1, e1, n1);
  expect_seg(&b, name, 2, e2, n2);
  capnp_builder_free(&b);
}
static void test_disown_more(void) {
  static const uint64_t f0[] = {0x0000000100000002ull};
  static const uint64_t f1[] = {0x0000000200000002ull};
  static const uint64_t f2[] = {0x0000000100000000ull, 0x4242424242424242ull, 0x3333333333333333ull};
  static const uint64_t z1[] = {0};
  static const uint64_t zf[] = {0, 0, 0x3333333333333333ull};
  static const uint64_t e0[] = {0x0000000100000006ull};
  static const uint64_t e1[] = {0x0000000200000002ull, 0x00000000fffffffcull};
  static const uint64_t e2[] = {0x3333333333333333ull};
  static const uint64_t ez1[] = {0, 0};
  static const uint64_t o0[] = {0x0000000100000006ull};
  static const uint64_t o1[] = {0x0000000200000002ull, 0x0000000100000004ull};
  static const uint64_t o2[] = {0x4242424242424242ull, 0x3333333333333333ull};
  static const uint64_t oz2[] = {0, 0x3333333333333333ull};
  seg3_op("disown f2f", 1, CAPNP_OK, f0, 1, z1, f1, 1, z1, f2, 3, zf);
  seg3_op("disown empty", 1, CAPNP_OK, e0, 1, z1, e1, 2, ez1, e2, 1, e2);
  seg3_op("disown off1", 1, CAPNP_OK, o0, 1, z1, o1, 2, ez1, o2, 2, oz2);
}
static void test_far_tail(void) {
  static const uint64_t s0[] = {0x0000000100000002ull, 0x3333333333333333ull};
  static const uint64_t s1[] = {0x0000000200000002ull};
  static const uint64_t e0[] = {0, 0x3333333333333333ull};
  static const uint64_t e1[] = {0};
  static const uint64_t e2[] = {0, 0};
  static const uint64_t st[] = {0x0000000200000000ull, 0x4242424242424242ull};
  static const uint64_t ls[] = {0x0000004a00000001ull, 0x4242424242424242ull};
  seg3_op("tail struct", 0, CAPNP_OK, s0, 2, e0, s1, 1, e1, st, 2, e2);
  seg3_op("tail struct disown", 1, CAPNP_OK, s0, 2, e0, s1, 1, e1, st, 2, e2);
  seg3_op("tail list", 0, CAPNP_OK, s0, 2, e0, s1, 1, e1, ls, 2, e2);
  seg3_op("tail list disown", 1, CAPNP_OK, s0, 2, e0, s1, 1, e1, ls, 2, e2);
}
static int far_cycle_one(const uint64_t *in, const uint64_t *exp, size_t n) {
  capnp_builder_t b;
  capnp_bptr_t root;
  size_t i;
  memset(&b, 0, sizeof b);
  if (root_paint(&b, in, n, &root) != 0)
    return 4;
  if (capnp_builder_clear_ptr(&root, 0, 0) != CAPNP_OK)
    return 5;
  if (b.nsegs != 1 || b.segs[0].words > n || b.segs[0].words == 0)
    return 6;
  for (i = 0; i < n; i++) {
    if (capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES) != exp[i])
      return 7;
  }
  capnp_builder_free(&b);
  return 0;
}
static int far_cycle_child(void) {
  struct rlimit rl;
  static const uint64_t two[] = {0x0aull, 0x02ull};
  static const uint64_t two_e[] = {0, 0};
  static const uint64_t self[] = {0x02ull, 0x3333333333333333ull};
  static const uint64_t self_e[] = {0, 0x3333333333333333ull};
  static const uint64_t via[] = {0x0aull, 0x02ull, 0x3333333333333333ull};
  static const uint64_t via_e[] = {0, 0, 0x3333333333333333ull};
  static const uint64_t c3[] = {0x0aull, 0x12ull, 0x02ull, 0x3333333333333333ull};
  static const uint64_t c3_e[] = {0, 0, 0, 0x3333333333333333ull};
  int rc;
  memset(&rl, 0, sizeof rl);
  rl.rlim_cur = (rlim_t)128 << 20;
  rl.rlim_max = rl.rlim_cur;
  if (!under_valgrind()) {
    setrlimit(RLIMIT_AS, &rl);
    alarm(2);
  }
  if ((rc = far_cycle_one(two, two_e, 2)) || (rc = far_cycle_one(self, self_e, 2)) ||
      (rc = far_cycle_one(via, via_e, 3)) || (rc = far_cycle_one(c3, c3_e, 4)))
    _exit(rc);
  _exit(0);
}
static void test_far_cycle(void) {
  pid_t pid;
  int status = 0;
  pid = fork();
  CHECK(pid >= 0, "far cycle fork");
  if (pid < 0)
    return;
  if (pid == 0)
    far_cycle_child();
  CHECK(waitpid(pid, &status, 0) == pid, "far cycle wait");
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "far cycle");
  if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0))
    fprintf(stderr, "far cycle status %d\n", status);
}
static void root_case(const char *name, const uint64_t *in, size_t n, const uint64_t *exp, int want, int disown) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  int rc;
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (root_paint(&b, in, n, &slot) != 0) {
    CHECK(0, name);
    capnp_builder_free(&b);
    return;
  }
  if (disown) {
    rc = capnp_builder_disown(&slot, &o);
    if (rc == CAPNP_OK)
      rc = capnp_builder_orphan_free(&o);
  } else {
    rc = capnp_builder_clear_ptr(&slot, 0, 0);
  }
  CHECK(rc == want, name);
  expect_seg(&b, name, 0, exp, n);
  CHECK(b.nsegs == 1 && b.segs[0].words == n, name);
  capnp_builder_free(&b);
}
static void same_pad(const char *name, int disown) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  int rc;
  static const uint64_t s0[] = {0x0000000100000002ull, 0x3333333333333333ull};
  static const uint64_t s1[] = {0x0000000100000006ull, 0x0000000200000000ull, 0x4242424242424242ull};
  static const uint64_t e0[] = {0, 0x3333333333333333ull};
  static const uint64_t e1[] = {0, 0, 0x4242424242424242ull};
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (segs_cap(&b, 2, 3) != 0) {
    CHECK(0, name);
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, s0, 2);
  paint(&b, 1, s1, 3);
  b.segs[0].words = 2;
  b.segs[1].words = 3;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  if (disown) {
    rc = capnp_builder_disown(&slot, &o);
    if (rc == CAPNP_OK)
      rc = capnp_builder_orphan_free(&o);
  } else {
    rc = capnp_builder_clear_ptr(&slot, 0, 0);
  }
  CHECK(rc == CAPNP_OK, name);
  CHECK(b.segs[0].words == 2 && b.segs[1].words == 3, name);
  expect_seg(&b, name, 0, e0, 2);
  expect_seg(&b, name, 1, e1, 3);
  capnp_builder_free(&b);
}
static void same_bounds(void) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  static const uint64_t s0[] = {0x0000000100000002ull, 0x3333333333333333ull};
  static const uint64_t s1[] = {0x0000000100000006ull, 0x0000000400000000ull, 0x4242424242424242ull};
  memset(&b, 0, sizeof b);
  if (segs_cap(&b, 2, 3) != 0) {
    CHECK(0, "sw bounds");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, s0, 2);
  paint(&b, 1, s1, 3);
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_ERR_BOUNDS, "sw bounds");
  CHECK(b.segs[0].words == 2 && b.segs[1].words == 3, "sw bounds");
  expect_seg(&b, "sw bounds", 0, s0, 2);
  expect_seg(&b, "sw bounds", 1, s1, 3);
  capnp_builder_free(&b);
}
static void test_far_segid(void) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  static const uint64_t s0[] = {0x0000000100000012ull, 0xaaaaaaaaaaaaaaaaull, 0x0000000100000000ull, 0x1111111111111111ull};
  static const uint64_t s1[] = {0xbbbbbbbbbbbbbbbbull, 0xccccccccccccccccull, 0x0000000100000000ull, 0x4242424242424242ull, 0x3333333333333333ull};
  static const uint64_t e0[] = {0, 0xaaaaaaaaaaaaaaaaull, 0x0000000100000000ull, 0x1111111111111111ull};
  static const uint64_t e1[] = {0xbbbbbbbbbbbbbbbbull, 0xccccccccccccccccull, 0, 0, 0x3333333333333333ull};
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (segs_cap(&b, 4, 5) != 0) {
    CHECK(0, "segid");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, s0, 4);
  paint(&b, 1, s1, 5);
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "segid");
  CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "segid free");
  expect_seg(&b, "segid", 0, e0, 4);
  expect_seg(&b, "segid", 1, e1, 5);
  capnp_builder_free(&b);
}
static void test_r10(void) {
  static const uint64_t comp[] = {0x12ull, 0x0000000f00000001ull, 0x0aull, 0x6666666666666666ull};
  static const uint64_t unk[] = {0x0aull, 0x12ull, 0x07ull, 0x3333333333333333ull};
  static const uint64_t empty_in[] = {0xeull, 0x2aull, 0xfffffffcull, 0x3333333333333333ull};
  static const uint64_t empty_out[] = {0, 0, 0, 0x3333333333333333ull};
  static const uint64_t near_in[] = {0x0000000300000004ull, 0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull};
  static const uint64_t near_out[] = {0, 0x1111111111111111ull, 0, 0};
  static const uint64_t big_s[] = {0x0000006400000000ull, 0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull};
  static const uint64_t big_l[] = {0x0000032500000001ull, 0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull};
  static const uint64_t comp_slot[] = {0, 0x0000000f00000001ull, 0x0aull, 0x6666666666666666ull};
  root_case("comp tag", comp, 4, comp, CAPNP_ERR_KIND, 0);
  root_case("comp tag disown", comp, 4, comp_slot, CAPNP_ERR_KIND, 1);
  root_case("far unk", unk, 4, unk, CAPNP_ERR_KIND, 0);
  root_case("empty oob clear", empty_in, 4, empty_out, CAPNP_OK, 0);
  root_case("empty oob", empty_in, 4, empty_out, CAPNP_OK, 1);
  same_pad("same pad clear", 0);
  same_pad("same pad disown", 1);
  root_case("near over clear", near_in, 4, near_out, CAPNP_OK, 0);
  root_case("near over", near_in, 4, near_out, CAPNP_OK, 1);
  same_bounds();
  static const uint64_t big_s_slot[] = {0, 0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull};
  root_case("over struct clear", big_s, 4, big_s, CAPNP_ERR_BOUNDS, 0);
  root_case("over struct disown", big_s, 4, big_s_slot, CAPNP_ERR_BOUNDS, 1);
  root_case("over list clear", big_l, 4, big_l, CAPNP_ERR_BOUNDS, 0);
  root_case("over list disown", big_l, 4, big_l, CAPNP_ERR_BOUNDS, 1);
}
static long rss_anon(void) {
  FILE *f = fopen("/proc/self/status", "r");
  char ln[256];
  long v = -1;
  if (!f)
    return -1;
  while (fgets(ln, sizeof ln, f)) {
    if (sscanf(ln, "RssAnon: %ld", &v) == 1)
      break;
  }
  fclose(f);
  return v;
}
static void refill_far(capnp_builder_t *b, size_t hops) {
  size_t i;
  for (i = 0; i < hops; i++)
    capnp_store_le64(b->segs[0].data + i * CAPNP_WORD_BYTES, capnp_wp_make_far(0, (uint32_t)(i + 1u), 0));
  capnp_store_le64(b->segs[0].data + hops * CAPNP_WORD_BYTES, 0x0000000100000000ull);
  capnp_store_le64(b->segs[0].data + (hops + 1u) * CAPNP_WORD_BYTES, 0x4242424242424242ull);
  capnp_store_le64(b->segs[0].data + (hops + 2u) * CAPNP_WORD_BYTES, 0x3333333333333333ull);
  b->segs[0].words = hops + 3u;
}
static void test_far_mem(size_t hops) {
  capnp_builder_t b;
  capnp_bptr_t root;
  struct mallinfo m0, m1;
  long r0, r1;
  int k, batch;
  static const int reps[] = {1, 7, 100};
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, hops + 3u);
  root.b = &b;
  root.seg = 0;
  root.word = 0;
  if (b.nsegs != 1) {
    capnp_builder_free(&b);
    return;
  }
  for (batch = 0; batch < 3; batch++) {
    m0 = mallinfo();
    r0 = rss_anon();
    for (k = 0; k < reps[batch]; k++) {
      refill_far(&b, hops);
      if (capnp_builder_clear_ptr(&root, 0, 0) != CAPNP_OK) {
        fprintf(stderr, "FAIL far mem clear %zu\n", hops);
        g_failures++;
        capnp_builder_free(&b);
        return;
      }
    }
    m1 = mallinfo();
    r1 = rss_anon();
    if (HEAP_NUM && !under_valgrind() && ((size_t)m1.uordblks != (size_t)m0.uordblks || r1 != r0)) {
      fprintf(stderr, "FAIL far mem %zu reps %d duord %ld drss %ld\n", hops, reps[batch], (long)m1.uordblks - (long)m0.uordblks, r1 - r0);
      g_failures++;
    }
  }
  capnp_builder_free(&b);
}
static void test_r13(void) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  int i, rc;
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 64);
  b.segs[0].words = 4;
  capnp_store_le64(b.segs[0].data, 0x0000000600000000ull);
  for (i = 1; i <= 6; i++)
    capnp_store_le64(b.segs[0].data + (size_t)i * CAPNP_WORD_BYTES, 0x1111111111111111ull);
  capnp_store_le64(b.segs[0].data + 7u * CAPNP_WORD_BYTES, 0x9999999999999999ull);
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, "slack clear");
  for (i = 0; i < 7; i++)
    CHECK(capnp_load_le64(b.segs[0].data + (size_t)i * CAPNP_WORD_BYTES) == 0, "slack cz");
  CHECK(capnp_load_le64(b.segs[0].data + 7u * CAPNP_WORD_BYTES) == 0x9999999999999999ull, "slack cc");
  CHECK(b.segs[0].words == 4, "slack clen");
  capnp_store_le64(b.segs[0].data, 0x0000000600000000ull);
  for (i = 1; i <= 6; i++)
    capnp_store_le64(b.segs[0].data + (size_t)i * CAPNP_WORD_BYTES, 0x1111111111111111ull);
  memset(&o, 0, sizeof o);
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "slack disown");
  CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "slack free");
  for (i = 0; i < 7; i++)
    CHECK(capnp_load_le64(b.segs[0].data + (size_t)i * CAPNP_WORD_BYTES) == 0, "slack dz");
  CHECK(b.segs[0].words == 4, "slack dlen");
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 2);
  capnp_store_le64(b.segs[0].data, 3);
  capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, 0x3333333333333333ull);
  b.segs[0].words = 2;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_ERR_KIND, "cap clear");
  CHECK(capnp_load_le64(b.segs[0].data) == 3, "cap clear byte");
  memset(&o, 0, sizeof o);
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK && capnp_builder_orphan_free(&o) == CAPNP_OK, "cap disown");
  CHECK(capnp_load_le64(b.segs[0].data) == 0, "cap disown byte");
  CHECK(capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) == 0x3333333333333333ull, "cap canary");
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 4);
  capnp_store_le64(b.segs[0].data, 0x0a);
  capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, 0x12);
  capnp_store_le64(b.segs[0].data + 2u * CAPNP_WORD_BYTES, 0x07);
  capnp_store_le64(b.segs[0].data + 3u * CAPNP_WORD_BYTES, 0x3333333333333333ull);
  b.segs[0].words = 4;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  memset(&o, 0, sizeof o);
  rc = capnp_builder_disown(&slot, &o);
  if (rc == CAPNP_OK)
    rc = capnp_builder_orphan_free(&o);
  CHECK(rc == CAPNP_ERR_KIND, "far unk disown");
  CHECK(capnp_load_le64(b.segs[0].data) == 0, "far unk root");
  CHECK(capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) == 0x12, "far unk mid");
  CHECK(capnp_load_le64(b.segs[0].data + 2u * CAPNP_WORD_BYTES) == 0x07, "far unk land");
  CHECK(capnp_load_le64(b.segs[0].data + 3u * CAPNP_WORD_BYTES) == 0x3333333333333333ull, "far unk can");
  capnp_builder_free(&b);
}
static int fill_used(capnp_builder_t *b, size_t cap, size_t used, const uint64_t *w, size_t n) {
  size_t i;
  memset(b, 0, sizeof *b);
  capnp_builder_init_sized(b, cap);
  if (b->nsegs != 1 || b->segs[0].cap < n)
    return -1;
  for (i = 0; i < n; i++)
    capnp_store_le64(b->segs[0].data + i * CAPNP_WORD_BYTES, w[i]);
  b->segs[0].words = used;
  return 0;
}
static void both_words(const char *name, size_t cap, size_t used, const uint64_t *in, const uint64_t *want, size_t n) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  int pass;
  for (pass = 0; pass < 2; pass++) {
    if (fill_used(&b, cap, used, in, n) != 0) {
      CHECK(0, name);
      capnp_builder_free(&b);
      return;
    }
    slot.b = &b;
    slot.seg = 0;
    slot.word = 0;
    if (pass == 0)
      CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, name);
    else {
      memset(&o, 0, sizeof o);
      CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, name);
      CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, name);
    }
    expect_seg(&b, name, 0, want, n);
    CHECK(b.segs[0].words == used, name);
    capnp_builder_free(&b);
  }
}
static void test_link_far(size_t nlinks) {
  capnp_builder_t b;
  capnp_bptr_t root;
  capnp_orphan_t o;
  size_t i, n = nlinks + 1u;
  uint64_t s1[3] = {0x0000000100000000ull, 0x4242424242424242ull, 0x3333333333333333ull};
  uint64_t e1[3] = {0, 0, 0x3333333333333333ull};
  int pass;
  char name[32];
  snprintf(name, sizeof name, "linkfar %zu", nlinks);
  for (pass = 0; pass < 2; pass++) {
    memset(&b, 0, sizeof b);
    if (segs_cap(&b, n, 3) != 0) {
      CHECK(0, name);
      capnp_builder_free(&b);
      return;
    }
    for (i = 0; i < nlinks; i++)
      capnp_store_le64(b.segs[0].data + i * CAPNP_WORD_BYTES, 0x0001000000000000ull);
    capnp_store_le64(b.segs[0].data + nlinks * CAPNP_WORD_BYTES, 0x0000000100000002ull);
    b.segs[0].words = n;
    paint(&b, 1, s1, 3);
    root.b = &b;
    root.seg = 0;
    root.word = 0;
    if (pass == 0)
      CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, name);
    else {
      memset(&o, 0, sizeof o);
      CHECK(capnp_builder_disown(&root, &o) == CAPNP_OK, name);
      CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, name);
    }
    for (i = 0; i < n; i++)
      CHECK(capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES) == 0, name);
    expect_seg(&b, name, 1, e1, 3);
    CHECK(b.segs[0].words == n && b.segs[1].words == 3, name);
    capnp_builder_free(&b);
  }
}
static void test_r14_zseg(void) {
  capnp_builder_t b;
  capnp_bptr_t root;
  capnp_orphan_t o;
  static const uint64_t e0[] = {0};
  static const uint64_t e1[] = {0, 0, 0x3333333333333333ull, 0};
  int pass;
  for (pass = 0; pass < 2; pass++) {
    memset(&b, 0, sizeof b);
    if (segs_cap(&b, 2, 4) != 0 || b.segs[1].cap < 4) {
      CHECK(0, "zseg");
      capnp_builder_free(&b);
      return;
    }
    capnp_store_le64(b.segs[0].data, 0x0000000100000002ull);
    b.segs[0].words = 1;
    capnp_store_le64(b.segs[1].data, 0x0000000100000000ull);
    capnp_store_le64(b.segs[1].data + CAPNP_WORD_BYTES, 0x4242424242424242ull);
    capnp_store_le64(b.segs[1].data + 2u * CAPNP_WORD_BYTES, 0x3333333333333333ull);
    b.segs[1].words = 0;
    root.b = &b;
    root.seg = 0;
    root.word = 0;
    if (pass == 0)
      CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "zseg");
    else {
      memset(&o, 0, sizeof o);
      CHECK(capnp_builder_disown(&root, &o) == CAPNP_OK, "zseg");
      CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "zseg");
    }
    expect_seg(&b, "zseg", 0, e0, 1);
    expect_seg(&b, "zseg", 1, e1, 4);
    CHECK(b.segs[0].words == 1 && b.segs[1].words == 0, "zseg len");
    capnp_builder_free(&b);
  }
}
static void test_r14(void) {
  static const uint64_t a_in[] = {0x0aull, 0x0000000100000000ull, 0x4242424242424242ull, 0x3333333333333333ull};
  static const uint64_t a_out[] = {0, 0, 0, 0x3333333333333333ull};
  static const uint64_t b_in[] = {0x0000000100000000ull, 0x4242424242424242ull, 0x3333333333333333ull};
  static const uint64_t b_out[] = {0, 0, 0x3333333333333333ull};
  static const uint64_t o_in[] = {0x22ull, 0x2222222222222222ull, 0, 0, 0x0000000100000000ull, 0x1111111111111111ull, 0x3333333333333333ull, 0};
  static const uint64_t o_out[] = {0, 0x2222222222222222ull, 0, 0, 0, 0, 0x3333333333333333ull, 0};
  static const uint64_t d_in[] = {0x26ull, 0x2222222222222222ull, 0, 0, 0x32ull, 0x0000000100000000ull, 0x1111111111111111ull, 0x3333333333333333ull};
  static const uint64_t d_out[] = {0, 0x2222222222222222ull, 0, 0, 0, 0, 0, 0x3333333333333333ull};
  static const uint64_t w_in[] = {0x1aull, 0x3333333333333333ull, 0, 0x0000000100000000ull, 0x4242424242424242ull, 0x9999999999999999ull};
  static const uint64_t w_out[] = {0, 0x3333333333333333ull, 0, 0, 0, 0x9999999999999999ull};
  both_words("slack far", 4, 1, a_in, a_out, 4);
  both_words("body at used", 3, 1, b_in, b_out, 3);
  both_words("far off4", 8, 2, o_in, o_out, 8);
  both_words("dfar slack", 8, 2, d_in, d_out, 8);
  both_words("far 1a", 6, 2, w_in, w_out, 6);
  test_r14_zseg();
  test_link_far(65);
  test_link_far(66);
  test_link_far(1000);
}
static size_t elem_words(int es, uint32_t count) {
  if (es == CAPNP_SZ_VOID)
    return 0;
  if (es == CAPNP_SZ_BIT)
    return ((size_t)count + 63u) / 64u;
  if (es == CAPNP_SZ_BYTE)
    return ((size_t)count + 7u) / 8u;
  if (es == CAPNP_SZ_TWO)
    return ((size_t)count + 3u) / 4u;
  if (es == CAPNP_SZ_FOUR)
    return ((size_t)count + 1u) / 2u;
  if (es == CAPNP_SZ_COMPOSITE)
    return (size_t)count + 1u;
  return count;
}
static uint32_t count_for(int es, size_t nw) {
  if (es == CAPNP_SZ_VOID)
    return 4;
  if (es == CAPNP_SZ_BIT)
    return (uint32_t)nw * 64u;
  if (es == CAPNP_SZ_BYTE)
    return (uint32_t)nw * 8u;
  if (es == CAPNP_SZ_TWO)
    return (uint32_t)nw * 4u;
  if (es == CAPNP_SZ_FOUR)
    return (uint32_t)nw * 2u;
  if (es == CAPNP_SZ_COMPOSITE)
    return nw ? (uint32_t)nw - 1u : 0;
  return (uint32_t)nw;
}
/* One list, reached by a near pointer, a single far, or a double far.
 * The payload ends at the used length, one word past it, at the
 * allocation end, or one word past the allocation. */
static void test_list_matrix(void) {
  static const int esizes[] = {CAPNP_SZ_VOID, CAPNP_SZ_BIT, CAPNP_SZ_BYTE, CAPNP_SZ_TWO,
                                CAPNP_SZ_FOUR, CAPNP_SZ_EIGHT, CAPNP_SZ_PTR, CAPNP_SZ_COMPOSITE};
  static const char *enames[] = {"void", "bit", "byte", "two", "four", "eight", "ptr", "comp"};
  static const char *fnames[] = {"near", "far", "dfar"};
  static const char *pnames[] = {"used", "pastused", "alloc", "pastalloc"};
  int ei, form, pos, disown;
  for (ei = 0; ei < 8; ei++) {
    for (form = 0; form < 3; form++) {
      for (pos = 0; pos < 4; pos++) {
        for (disown = 0; disown < 2; disown++) {
          capnp_builder_t b;
          capnp_bptr_t slot;
          capnp_orphan_t o;
          size_t base = form == 0 ? 1u : 3u;
          size_t nw = esizes[ei] == CAPNP_SZ_VOID ? 0u : 2u;
          size_t cap, words, i;
          uint32_t count;
          int want, rc, ptr_oob;
          char name[64];
          uint64_t *img;
          if (pos == 2)
            nw = esizes[ei] == CAPNP_SZ_VOID ? 0u : 2u;
          if (pos == 3 && esizes[ei] != CAPNP_SZ_VOID)
            nw = 2;
          count = count_for(esizes[ei], nw);
          if (esizes[ei] != CAPNP_SZ_VOID)
            nw = elem_words(esizes[ei], count);
          if (pos == 0)
            cap = base + nw + 1u;
          else if (pos == 1)
            cap = base + (nw ? nw : 0) + 1u;
          else if (pos == 2)
            cap = base + (nw ? nw : 1u);
          else
            cap = base + (nw ? nw - 1u : 1u);
          if (cap < base + 1u)
            cap = base + 1u;
          if (pos == 0)
            words = base + nw;
          else if (pos == 1)
            words = nw ? base + nw - 1u : base;
          else if (pos == 2)
            words = base;
          else
            words = base;
          if (words > cap)
            words = cap;
          if (words < 1)
            words = 1;
          snprintf(name, sizeof name, "list %s %s %s %s", enames[ei], fnames[form], pnames[pos],
                   disown ? "disown" : "clear");
          memset(&b, 0, sizeof b);
          memset(&o, 0, sizeof o);
          capnp_builder_init_sized(&b, cap);
          if (b.nsegs != 1 || b.segs[0].cap < cap) {
            CHECK(0, name);
            capnp_builder_free(&b);
            continue;
          }
          for (i = 0; i < cap; i++)
            capnp_store_le64(b.segs[0].data + i * CAPNP_WORD_BYTES, 0x4242424242424242ull);
          if (form == 0) {
            capnp_store_le64(b.segs[0].data, capnp_wp_make_list(0, esizes[ei], count));
          } else if (form == 1) {
            capnp_store_le64(b.segs[0].data, capnp_wp_make_far(0, 2, 0));
            capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, 0x1111111111111111ull);
            capnp_store_le64(b.segs[0].data + 2 * CAPNP_WORD_BYTES, capnp_wp_make_list(0, esizes[ei], count));
          } else {
            capnp_store_le64(b.segs[0].data, capnp_wp_make_far(1, 1, 0));
            capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, capnp_wp_make_far(0, (uint32_t)base, 0));
            capnp_store_le64(b.segs[0].data + 2 * CAPNP_WORD_BYTES, capnp_wp_make_list(0, esizes[ei], count));
          }
          if (esizes[ei] == CAPNP_SZ_COMPOSITE && base < cap)
            capnp_store_le64(b.segs[0].data + base * CAPNP_WORD_BYTES,
                             capnp_wp_make_struct((int32_t)count, 1, 0));
          if (esizes[ei] == CAPNP_SZ_PTR && pos != 3) {
            for (i = base; i < cap && i < base + nw; i++)
              capnp_store_le64(b.segs[0].data + i * CAPNP_WORD_BYTES, 0);
          }
          if (pos == 0 && base + nw < cap)
            capnp_store_le64(b.segs[0].data + (base + nw) * CAPNP_WORD_BYTES, 0x9999999999999999ull);
          if (pos == 1 && cap > 0)
            capnp_store_le64(b.segs[0].data + (cap - 1u) * CAPNP_WORD_BYTES, 0x9999999999999999ull);
          b.segs[0].words = words;
          img = (uint64_t *)malloc(cap * sizeof *img);
          CHECK(img != NULL, name);
          if (!img) {
            capnp_builder_free(&b);
            continue;
          }
          for (i = 0; i < cap; i++)
            img[i] = capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES);
          slot.b = &b;
          slot.seg = 0;
          slot.word = 0;
          ptr_oob = (esizes[ei] == CAPNP_SZ_PTR || esizes[ei] == CAPNP_SZ_COMPOSITE) && pos == 3 && nw > 0;
          want = ptr_oob ? CAPNP_ERR_BOUNDS : CAPNP_OK;
          if (disown) {
            rc = capnp_builder_disown(&slot, &o);
            if (rc == CAPNP_OK)
              rc = capnp_builder_orphan_free(&o);
          } else {
            rc = capnp_builder_clear_ptr(&slot, 0, 0);
          }
          CHECK(rc == want, name);
          if (rc != want)
            fprintf(stderr, "  %s rc %d want %d\n", name, rc, want);
          for (i = 0; i < cap; i++) {
            uint64_t got = capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES);
            uint64_t exp = img[i];
            int in_obj = 0;
            if (!ptr_oob && rc == CAPNP_OK) {
              if (form == 1 && i == 1)
                in_obj = 0;
              else if (i < base || (nw && i < base + nw && i < cap))
                in_obj = 1;
              else if (i < base)
                in_obj = 1;
              if (in_obj)
                exp = 0;
            }
            if (got != exp) {
              fprintf(stderr, "FAIL %s word %zu got %llx want %llx\n", name, i, (unsigned long long)got,
                      (unsigned long long)exp);
              g_failures++;
              break;
            }
          }
          free(img);
          capnp_builder_free(&b);
        }
      }
    }
  }
}
static int reclaim_child(int which) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  uint64_t small[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  uint64_t *big = NULL;
  char text[32];
  int i, nloop, rc = 0;
  size_t words;
  memset(&b, 0, sizeof b);
  memset(text, 'a', sizeof text);
  capnp_builder_init(&b);
  if (capnp_builder_root(&b, &root) || capnp_builder_struct(&root, 0, 1, &body))
    return 9;
  nloop = which == 0 ? 10000 : which == 1 ? 20 : 1000;
  if (which == 1) {
    big = (uint64_t *)calloc(1024, sizeof *big);
    if (!big)
      return 9;
  }
  for (i = 0; i < nloop; i++) {
    if (which == 0)
      rc = capnp_builder_set_list_u64(&body, 0, 0, small, 8);
    else if (which == 1)
      rc = capnp_builder_set_list_u64(&body, 0, 0, big, 1024);
    else
      rc = capnp_builder_set_text(&body, 0, 0, text, 32);
    if (rc)
      break;
  }
  words = 0;
  for (i = 0; i < (int)b.nsegs; i++)
    words += b.segs[i].words;
  free(big);
  capnp_builder_free(&b);
  if (rc)
    return 8;
  /* Each overwrite allocates a fresh object and leaves the old words
   * in place, so the count is the sum of those objects. */
  if (which == 0 && words != 89875)
    return 1;
  if (which == 1 && words != 20502)
    return 2;
  if (which == 2 && words != 5798)
    return 3;
  return 0;
}
static void test_reclaim_words(void) {
  int which;
  for (which = 0; which < 3; which++) {
    pid_t pid = fork();
    int status = 0;
    char name[32];
    snprintf(name, sizeof name, "reclaim %d", which);
    CHECK(pid >= 0, name);
    if (pid < 0)
      continue;
    if (pid == 0)
      _exit(reclaim_child(which));
    CHECK(waitpid(pid, &status, 0) == pid, name);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, name);
    if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0))
      fprintf(stderr, "%s status %d\n", name, status);
  }
}
static void test_blocks(void) {
  int n, ending, cycle;
  const uint64_t link = 0x0001000000000000ull;
  const uint64_t canary = 0x9999999999999999ull;
  const uint64_t pay = 0x4242424242424242ull;
  for (n = 1; n <= 8; n++) {
    for (ending = 0; ending < 3; ending++) {
      for (cycle = 0; cycle < 2; cycle++) {
        capnp_builder_t b;
        capnp_bptr_t root;
        size_t chain = (size_t)n * 66u;
        size_t extra = ending == 2 ? 4u : ending == 1 ? 3u : 2u;
        size_t total = chain + extra;
        size_t bno, i;
        int rc;
        char name[64];
        uint64_t *img;
        snprintf(name, sizeof name, "block %d %s %s", n, cycle ? "cycle" : "line",
                 ending == 0 ? "near" : ending == 1 ? "far" : "dfar");
        memset(&b, 0, sizeof b);
        capnp_builder_init_sized(&b, total);
        if (b.nsegs != 1 || b.segs[0].cap < total) {
          CHECK(0, name);
          capnp_builder_free(&b);
          continue;
        }
        for (bno = 0; bno < (size_t)n; bno++) {
          size_t base = bno * 66u;
          for (i = 0; i < 65u; i++)
            capnp_store_le64(b.segs[0].data + (base + i) * CAPNP_WORD_BYTES, link);
          if (bno + 1u < (size_t)n)
            capnp_store_le64(b.segs[0].data + (base + 65u) * CAPNP_WORD_BYTES,
                             capnp_wp_make_far(0, (uint32_t)((bno + 1u) * 66u), 0));
        }
        {
          size_t term = chain - 1u;
          if (!cycle && ending == 0) {
            capnp_store_le64(b.segs[0].data + term * CAPNP_WORD_BYTES, capnp_wp_make_struct(0, 1, 0));
            capnp_store_le64(b.segs[0].data + chain * CAPNP_WORD_BYTES, pay);
            capnp_store_le64(b.segs[0].data + (chain + 1u) * CAPNP_WORD_BYTES, canary);
          } else if (!cycle && ending == 1) {
            capnp_store_le64(b.segs[0].data + term * CAPNP_WORD_BYTES, capnp_wp_make_far(0, (uint32_t)chain, 0));
            capnp_store_le64(b.segs[0].data + chain * CAPNP_WORD_BYTES, capnp_wp_make_struct(0, 1, 0));
            capnp_store_le64(b.segs[0].data + (chain + 1u) * CAPNP_WORD_BYTES, pay);
            capnp_store_le64(b.segs[0].data + (chain + 2u) * CAPNP_WORD_BYTES, canary);
          } else if (!cycle && ending == 2) {
            capnp_store_le64(b.segs[0].data + term * CAPNP_WORD_BYTES, capnp_wp_make_far(1, (uint32_t)chain, 0));
            capnp_store_le64(b.segs[0].data + chain * CAPNP_WORD_BYTES,
                             capnp_wp_make_far(0, (uint32_t)(chain + 2u), 0));
            capnp_store_le64(b.segs[0].data + (chain + 1u) * CAPNP_WORD_BYTES, capnp_wp_make_struct(0, 1, 0));
            capnp_store_le64(b.segs[0].data + (chain + 2u) * CAPNP_WORD_BYTES, pay);
            capnp_store_le64(b.segs[0].data + (chain + 3u) * CAPNP_WORD_BYTES, canary);
          } else if (cycle && ending == 0) {
            int32_t off = 0 - (int32_t)term - 1;
            capnp_store_le64(b.segs[0].data + term * CAPNP_WORD_BYTES, capnp_wp_make_struct(off, 0, 1));
          } else if (cycle && ending == 1) {
            capnp_store_le64(b.segs[0].data + term * CAPNP_WORD_BYTES, capnp_wp_make_far(0, 0, 0));
          } else {
            capnp_store_le64(b.segs[0].data + term * CAPNP_WORD_BYTES, capnp_wp_make_far(1, (uint32_t)chain, 0));
            capnp_store_le64(b.segs[0].data + chain * CAPNP_WORD_BYTES, capnp_wp_make_far(0, 0, 0));
            capnp_store_le64(b.segs[0].data + (chain + 1u) * CAPNP_WORD_BYTES, link);
          }
        }
        b.segs[0].words = total;
        img = (uint64_t *)malloc(total * sizeof *img);
        CHECK(img != NULL, name);
        if (!img) {
          capnp_builder_free(&b);
          continue;
        }
        for (i = 0; i < total; i++)
          img[i] = capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES);
        root.b = &b;
        root.seg = 0;
        root.word = 0;
        rc = capnp_builder_clear_ptr(&root, 0, 0);
        if (cycle) {
          CHECK(rc == CAPNP_ERR_DEPTH, name);
          for (i = 0; i < total; i++) {
            uint64_t got = capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES);
            if (got != img[i]) {
              fprintf(stderr, "FAIL %s word %zu changed\n", name, i);
              g_failures++;
              break;
            }
          }
        } else {
          size_t pay_at = ending == 2 ? chain + 2u : ending == 1 ? chain + 1u : chain;
          CHECK(rc == CAPNP_OK, name);
          for (i = 0; i < total; i++) {
            uint64_t got = capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES);
            uint64_t exp = (i == pay_at + 1u) ? canary : 0;
            if (got != exp) {
              fprintf(stderr, "FAIL %s word %zu got %llx want %llx\n", name, i, (unsigned long long)got,
                      (unsigned long long)exp);
              g_failures++;
              break;
            }
          }
        }
        free(img);
        capnp_builder_free(&b);
      }
    }
  }
  {
    capnp_builder_t b;
    capnp_bptr_t root;
    size_t chain = 5u * 66u;
    size_t i;
    int rc;
    memset(&b, 0, sizeof b);
    capnp_builder_init_sized(&b, chain);
    for (i = 0; i < 5u; i++) {
      size_t base = i * 66u;
      size_t k;
      for (k = 0; k < 65u; k++)
        capnp_store_le64(b.segs[0].data + (base + k) * CAPNP_WORD_BYTES, link);
      if (i + 1u < 5u)
        capnp_store_le64(b.segs[0].data + (base + 65u) * CAPNP_WORD_BYTES,
                         capnp_wp_make_far(0, (uint32_t)((i + 1u) * 66u), 0));
    }
    capnp_store_le64(b.segs[0].data + (chain - 1u) * CAPNP_WORD_BYTES, capnp_wp_make_far(0, 264, 0));
    b.segs[0].words = chain;
    root.b = &b;
    root.seg = 0;
    root.word = 0;
    rc = capnp_builder_clear_ptr(&root, 0, 0);
    CHECK(rc == CAPNP_ERR_DEPTH, "block5 back264");
    CHECK(capnp_load_le64(b.segs[0].data) == link, "block5 back264 byte");
    capnp_builder_free(&b);
  }
}
static void test_struct_chains(void) {
  static const size_t ns[] = {65u, 66u, 10000u};
  size_t t;
  for (t = 0; t < 3u; t++) {
    size_t n = ns[t];
    size_t total = 1u + n * 2u;
    size_t i;
    capnp_builder_t b;
    capnp_bptr_t slot;
    struct mallinfo before, after;
    long peak0, peak1;
    char name[32];
    snprintf(name, sizeof name, "chain %zu", n);
    memset(&b, 0, sizeof b);
    capnp_builder_init_sized(&b, total);
    if (b.nsegs != 1 || b.segs[0].cap < total) {
      CHECK(0, name);
      capnp_builder_free(&b);
      return;
    }
    capnp_store_le64(b.segs[0].data, capnp_wp_make_struct(0, 1, 1));
    for (i = 0; i < n; i++) {
      size_t at = 1u + i * 2u;
      capnp_store_le64(b.segs[0].data + at * CAPNP_WORD_BYTES, 0x4242424242424242ull);
      if (i + 1u < n)
        capnp_store_le64(b.segs[0].data + (at + 1u) * CAPNP_WORD_BYTES,
                         capnp_wp_make_struct(0, 1, 1));
      else
        capnp_store_le64(b.segs[0].data + (at + 1u) * CAPNP_WORD_BYTES, 0);
    }
    b.segs[0].words = total;
    slot.b = &b;
    slot.seg = 0;
    slot.word = 0;
    before = mallinfo();
    peak0 = vm_peak_kb();
    CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, name);
    after = mallinfo();
    peak1 = vm_peak_kb();
    CHECK(b.segs[0].words == total, name);
    for (i = 0; i < total; i++) {
      if (capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES) != 0) {
        fprintf(stderr, "FAIL %s word %zu\n", name, i);
        g_failures++;
        break;
      }
    }
    if (n == 10000u) {
      CHECK(peak0 >= 0 && peak1 >= peak0, name);
      CHECK((size_t)after.uordblks <= (size_t)before.uordblks + 4096u, name);
      CHECK((size_t)after.hblkhd <= (size_t)before.hblkhd, name);
    }
    capnp_builder_free(&b);
  }
}
static void test_hop63(void) {
  enum { N = 71 };
  capnp_builder_t b;
  capnp_bptr_t body;
  uint64_t w[N];
  uint64_t exp[N];
  int i;
  int32_t off;
  uint64_t list;
  memset(w, 0, sizeof w);
  memset(&b, 0, sizeof b);
  w[0] = capnp_wp_make_struct(0, 0, 2);
  w[1] = capnp_wp_make_struct(1, 0, 1);
  w[2] = capnp_wp_make_struct(64, 4, 0);
  for (i = 0; i < 62; i++)
    w[3 + i] = capnp_wp_make_far(0, (uint32_t)(4 + i), 0);
  w[65] = capnp_wp_make_far(0, 66, 0);
  w[66] = capnp_wp_make_list(4, CAPNP_SZ_BYTE, 0);
  for (i = 0; i < 4; i++)
    w[67 + i] = 0x1111111111111111ull;
  capnp_builder_init_sized(&b, N);
  if (b.nsegs != 1 || b.segs[0].cap < N) {
    CHECK(0, "hop63");
    capnp_builder_free(&b);
    return;
  }
  for (i = 0; i < N; i++)
    capnp_store_le64(b.segs[0].data + (size_t)i * CAPNP_WORD_BYTES, w[i]);
  b.segs[0].words = N;
  body.b = &b;
  body.seg = 0;
  body.word = 1;
  CHECK(capnp_builder_clear_ptr(&body, 0, 1) == CAPNP_OK, "hop63");
  memcpy(exp, w, sizeof exp);
  exp[2] = 0;
  exp[67] = exp[68] = exp[69] = exp[70] = 0;
  expect_seg(&b, "hop63", 0, exp, N);
  CHECK(b.segs[0].words == 71, "hop63 len");
  list = capnp_load_le64(b.segs[0].data + 66 * CAPNP_WORD_BYTES);
  off = (int32_t)((list >> 2) & 0x3fffffffu);
  if (off & 0x20000000)
    off -= 0x40000000;
  CHECK(list == w[66] && 66 + 1 + off == 71, "hop63 names 71");
  capnp_builder_free(&b);
}
static void test_disown_bad_tag(void) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  uint64_t cap_tag[] = {0x0eull, 0x000000000000001aull, 0x0000000700000003ull, 0x1111111111111111ull};
  uint64_t comp[] = {0x0eull, 0x000000000000001aull, 0x0000000f00000001ull, 0x0000000d00000001ull,
                     0x2222222222222222ull};
  uint64_t near_comp[] = {0x0000000f00000001ull, 0x0000000d00000001ull, 0x3333333333333333ull};
  uint64_t saved[5];
  size_t i, n;
  const uint64_t *src;
  int which;
  for (which = 0; which < 3; which++) {
    const char *name = which == 0 ? "disown cap tag" : which == 1 ? "disown comp tag" : "disown near comp";
    src = which == 0 ? cap_tag : which == 1 ? comp : near_comp;
    n = which == 0 ? 4u : which == 1 ? 5u : 3u;
    memset(&b, 0, sizeof b);
    memset(&o, 0, sizeof o);
    capnp_builder_init_sized(&b, n);
    if (b.nsegs != 1 || b.segs[0].cap < n) {
      CHECK(0, name);
      capnp_builder_free(&b);
      return;
    }
    for (i = 0; i < n; i++) {
      capnp_store_le64(b.segs[0].data + i * CAPNP_WORD_BYTES, src[i]);
      saved[i] = src[i];
    }
    b.segs[0].words = n;
    slot.b = &b;
    slot.seg = 0;
    slot.word = 0;
    if (which == 0) {
      CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, name);
      CHECK(capnp_builder_orphan_free(&o) == CAPNP_ERR_KIND, name);
    } else
      CHECK(capnp_builder_disown(&slot, &o) == CAPNP_ERR_KIND, name);
    CHECK(b.segs[0].words == n, name);
    /* A capability tag and a non-struct inline composite zero the slot. */
    saved[0] = 0;
    for (i = 0; i < n; i++) {
      uint64_t got = capnp_load_le64(b.segs[0].data + i * CAPNP_WORD_BYTES);
      if (got != saved[i]) {
        fprintf(stderr, "FAIL %s word %zu changed\n", name, i);
        g_failures++;
        break;
      }
    }
    capnp_builder_free(&b);
  }
}
struct clear_job {
  pthread_barrier_t *bar;
  int bad;
};
static void *clear_job_main(void *arg) {
  struct clear_job *job = arg;
  enum { N = 2000 };
  int n;
  for (n = 0; n < 12; n++) {
    capnp_builder_t b;
    capnp_bptr_t root;
    size_t i, total = 1u + (size_t)N + (size_t)N;
    int rc;
    memset(&b, 0, sizeof b);
    capnp_builder_init_sized(&b, total);
    capnp_builder_root(&b, &root);
    capnp_store_le64(b.segs[0].data, capnp_wp_make_list(0, CAPNP_SZ_PTR, N));
    for (i = 0; i < (size_t)N; i++) {
      capnp_store_le64(b.segs[0].data + (1u + i) * CAPNP_WORD_BYTES,
                       capnp_wp_make_struct((int32_t)N - 1, 1, 0));
      capnp_store_le64(b.segs[0].data + (1u + (size_t)N + i) * CAPNP_WORD_BYTES,
                       0x1111111111111111ull);
    }
    b.segs[0].words = total;
    pthread_barrier_wait(job->bar);
    rc = capnp_builder_clear_ptr(&root, 0, 0);
    if (rc != CAPNP_OK)
      job->bad++;
    for (i = 0; i < (size_t)N; i++) {
      uint64_t d = capnp_load_le64(b.segs[0].data + (1u + (size_t)N + i) * CAPNP_WORD_BYTES);
      if (d == 0x1111111111111111ull)
        job->bad++;
    }
    capnp_builder_free(&b);
  }
  return NULL;
}
static void test_threads(void) {
  pthread_barrier_t bar;
  pthread_t a, b;
  struct clear_job ja, jb;
  pthread_barrier_init(&bar, NULL, 2);
  ja.bar = jb.bar = &bar;
  ja.bad = jb.bad = 0;
  CHECK(pthread_create(&a, NULL, clear_job_main, &ja) == 0, "thr a");
  CHECK(pthread_create(&b, NULL, clear_job_main, &jb) == 0, "thr b");
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  pthread_barrier_destroy(&bar);
  CHECK(ja.bad == 0 && jb.bad == 0, "two threads");
}
static void test_keep_len(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  capnp_orphan_t o;
  uint64_t *items;
  struct mallinfo before, after;
  size_t w0, w1, words;
  int pass;
  items = (uint64_t *)calloc(100000, sizeof *items);
  CHECK(items != NULL, "keep items");
  if (!items)
    return;
  for (pass = 0; pass < 2; pass++) {
    const char *name = pass ? "keep disown" : "keep clear";
    memset(&b, 0, sizeof b);
    memset(&o, 0, sizeof o);
    capnp_builder_init(&b);
    if (capnp_builder_root(&b, &root) || capnp_builder_struct(&root, 0, 1, &body) ||
        capnp_builder_set_list_u64(&body, 0, 0, items, 100000) || b.nsegs < 2) {
      CHECK(0, name);
      capnp_builder_free(&b);
      continue;
    }
    w0 = b.segs[0].words;
    w1 = b.segs[1].words;
    words = w0 + w1;
    before = mallinfo();
    if (pass == 0)
      CHECK(capnp_builder_clear_ptr(&body, 0, 0) == CAPNP_OK, name);
    else {
      capnp_bptr_t slot;
      CHECK(capnp_builder_slot(&body, 0, 0, &slot) == CAPNP_OK, name);
      CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, name);
      CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, name);
    }
    after = mallinfo();
    CHECK(b.nsegs >= 2 && b.segs[0].words == w0 && b.segs[1].words == w1, name);
    CHECK(b.segs[0].words + b.segs[1].words == words, name);
    if (HEAP_NUM && !under_valgrind()) {
      CHECK((size_t)after.hblkhd <= (size_t)before.hblkhd, name);
      CHECK((size_t)after.uordblks <= (size_t)before.uordblks + 8192u, name);
    }
    capnp_builder_free(&b);
  }
  free(items);
}
static int three_caps(capnp_builder_t *b, size_t c0, size_t c1, size_t c2) {
  capnp_bptr_t root, body, slot, mid, pslot, obj;
  memset(b, 0, sizeof *b);
  capnp_builder_init_sized(b, c0);
  capnp_builder_set_max_seg_words(b, c0);
  if (capnp_builder_root(b, &root) || capnp_builder_struct(&root, 0, 1, &body))
    return -1;
  if (b->nsegs < 1 || b->segs[0].cap < c0)
    return -1;
  b->segs[0].words = b->segs[0].cap;
  if (capnp_builder_slot(&body, 0, 0, &slot))
    return -1;
  capnp_builder_set_max_seg_words(b, c1);
  if (capnp_builder_struct(&slot, 1, 1, &mid))
    return -1;
  if (b->nsegs < 2 || b->segs[1].cap < c1)
    return -1;
  b->segs[1].words = b->segs[1].cap;
  if (capnp_builder_slot(&mid, 1, 0, &pslot))
    return -1;
  capnp_builder_set_max_seg_words(b, c2);
  if (capnp_builder_struct(&pslot, 1, 0, &obj))
    return -1;
  if (b->nsegs < 3 || b->segs[2].cap < c2)
    return -1;
  return 0;
}
/* The list pointer says four words. The tag says one element of one data
 * word, so the object is the tag plus that word. A size taken from the
 * list count, clamped to the segment, zeroes the canaries and pulls the
 * used length back. */
static void test_tag_composite(void) {
  static const uint64_t in[] = {0x0000002700000001ull, 0x0000000100000004ull, 0x1111111111111111ull,
                                0x4242424242424242ull, 0x4343434343434343ull, 0x4444444444444444ull};
  static const uint64_t cleared[] = {0, 0, 0, 0x4242424242424242ull, 0x4343434343434343ull, 0x4444444444444444ull};
  static const uint64_t capped[] = {0x3ull, 0, 0, 0x4242424242424242ull, 0x4343434343434343ull, 0x4444444444444444ull};
  static const uint64_t texted[] = {0x0000001200000015ull, 0, 0, 0x4242424242424242ull, 0x4343434343434343ull,
                                    0x4444444444444444ull, 0x5aull};
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  int pass;
  for (pass = 0; pass < 5; pass++) {
    const char *name = pass == 0 ? "tag drop" : pass == 1 ? "tag cap" : pass == 2 ? "tag text" : pass == 3 ? "tag clear" : "tag disown";
    size_t cap = pass == 2 ? 16u : 6u;
    memset(&b, 0, sizeof b);
    memset(&o, 0, sizeof o);
    capnp_builder_init_sized(&b, cap);
    if (b.nsegs != 1 || b.segs[0].cap < cap) {
      CHECK(0, name);
      capnp_builder_free(&b);
      continue;
    }
    paint(&b, 0, in, 6);
    slot.b = &b;
    slot.seg = 0;
    slot.word = 0;
    if (pass == 0)
      CHECK(capnp_builder_drop_word(&b, 0, 0) == CAPNP_OK, name);
    else if (pass == 1)
      CHECK(capnp_builder_set_cap(&slot, 0, 0, 0) == CAPNP_OK, name);
    else if (pass == 2)
      CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_OK, name);
    else if (pass == 3)
      CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, name);
    else {
      CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, name);
      CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, name);
    }
    if (pass == 2) {
      CHECK(b.segs[0].words == 7, name);
      expect_seg(&b, name, 0, texted, 7);
    } else {
      CHECK(b.segs[0].words == 6, name);
      expect_seg(&b, name, 0, pass == 1 ? capped : cleared, 6);
    }
    capnp_builder_free(&b);
  }
}
/* List count + 1 is one word past this segment. The tag size fits. */
static void test_exact_fit(void) {
  static const uint64_t fit[] = {0x0000001700000001ull, 0x0000000100000004ull, 0x4242424242424242ull};
  static const uint64_t z3[] = {0, 0, 0};
  static const uint64_t short_in[] = {0x0000001700000001ull, 0x0000000200000004ull, 0x4242424242424242ull};
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (root_paint(&b, fit, 3, &slot) != 0) {
    CHECK(0, "fit near");
    capnp_builder_free(&b);
    return;
  }
  CHECK(b.segs[0].cap == 3, "fit near cap");
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "fit near");
  CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "fit near free");
  CHECK(b.segs[0].words == 3, "fit near len");
  expect_seg(&b, "fit near", 0, z3, 3);
  capnp_builder_free(&b);

  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (root_paint(&b, short_in, 3, &slot) != 0) {
    CHECK(0, "fit short");
    capnp_builder_free(&b);
    return;
  }
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_ERR_BOUNDS, "fit short");
  CHECK(b.segs[0].words == 3, "fit short len");
  expect_seg(&b, "fit short", 0, short_in, 3);
  capnp_builder_free(&b);

  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (segs_cap(&b, 2, 3) != 0) {
    CHECK(0, "fit far");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, (const uint64_t[]){0x0000000100000002ull, 0x3333333333333333ull}, 2);
  paint(&b, 1, fit, 3);
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "fit far");
  CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "fit far free");
  CHECK(b.segs[0].words == 2 && b.segs[1].words == 3, "fit far len");
  expect_seg(&b, "fit far", 0, (const uint64_t[]){0, 0x3333333333333333ull}, 2);
  expect_seg(&b, "fit far", 1, z3, 3);
  capnp_builder_free(&b);

  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (three_caps(&b, 4, 4, 4) != 0) {
    CHECK(0, "fit dfar");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, (const uint64_t[]){0x0000000100000006ull}, 1);
  paint(&b, 1, (const uint64_t[]){0x0000000200000002ull, 0x0000001700000001ull}, 2);
  paint(&b, 2, (const uint64_t[]){0x0000000100000004ull, 0x4242424242424242ull}, 2);
  capnp_store_le64(b.segs[2].data + 2 * CAPNP_WORD_BYTES, 0x9999999999999999ull);
  b.segs[0].cap = 1;
  b.segs[1].cap = 2;
  b.segs[2].cap = 2;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "fit dfar");
  CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "fit dfar free");
  CHECK(b.segs[0].words == 1 && b.segs[1].words == 2 && b.segs[2].words == 2, "fit dfar len");
  expect_seg(&b, "fit dfar", 0, (const uint64_t[]){0}, 1);
  expect_seg(&b, "fit dfar", 1, (const uint64_t[]){0, 0}, 2);
  expect_seg(&b, "fit dfar", 2, (const uint64_t[]){0, 0}, 2);
  CHECK(capnp_load_le64(b.segs[2].data + 2 * CAPNP_WORD_BYTES) == 0x9999999999999999ull, "fit dfar tail");
  capnp_builder_free(&b);
}
/* Overwrite walks a far landing of every kind, including a far, and a
 * double-far tag in the landing segment. Stopping at a struct or list
 * landing leaves the payload. */
static void test_overwrite_far(void) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  static const uint64_t s0[] = {0x0000000100000002ull, 0x3333333333333333ull};
  static const uint64_t s1[] = {0x0000000100000006ull, 0x0000000200000000ull, 0x4242424242424242ull};
  static const uint64_t e0[] = {0, 0x3333333333333333ull};
  static const uint64_t e1[] = {0, 0, 0x4242424242424242ull};
  static const uint64_t hop0[] = {0x0001000000000000ull, 0x0000000100000002ull};
  static const uint64_t hop1[] = {0x0000000200000002ull, 0xababababababababull};
  static const uint64_t hop2[] = {0x0000000100000000ull, 0x1111111111111111ull, 0x2222222222222222ull};
  static const uint64_t land1[] = {0x0000000100000012ull, 0x3333333333333333ull, 0x0000000100000000ull, 0x1111111111111111ull,
                                   0x4242424242424242ull};
  static const uint64_t land1e[] = {0, 0x3333333333333333ull, 0, 0, 0x4242424242424242ull};
  memset(&b, 0, sizeof b);
  if (segs_cap(&b, 2, 3) != 0) {
    CHECK(0, "pad drop");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, s0, 2);
  paint(&b, 1, s1, 3);
  CHECK(capnp_builder_drop_word(&b, 0, 0) == CAPNP_OK, "pad drop");
  CHECK(b.segs[0].words == 2 && b.segs[1].words == 3, "pad drop len");
  expect_seg(&b, "pad drop", 0, e0, 2);
  expect_seg(&b, "pad drop", 1, e1, 3);
  capnp_builder_free(&b);

  memset(&b, 0, sizeof b);
  if (segs_cap(&b, 2, 5) != 0) {
    CHECK(0, "land far");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, (const uint64_t[]){0x0000000100000002ull}, 1);
  paint(&b, 1, land1, 5);
  CHECK(capnp_builder_drop_word(&b, 0, 0) == CAPNP_OK, "land far");
  CHECK(b.segs[0].words == 1 && b.segs[1].words == 5, "land far len");
  expect_seg(&b, "land far", 0, (const uint64_t[]){0}, 1);
  expect_seg(&b, "land far", 1, land1e, 5);
  capnp_builder_free(&b);

  memset(&b, 0, sizeof b);
  if (three_caps(&b, 8, 8, 8) != 0) {
    CHECK(0, "twohop text");
    capnp_builder_free(&b);
    return;
  }
  paint(&b, 0, hop0, 2);
  paint(&b, 1, hop1, 2);
  paint(&b, 2, hop2, 3);
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_OK, "twohop text");
  CHECK(b.segs[1].words == 2 && b.segs[2].words >= 3, "twohop len");
  expect_seg(&b, "twohop text", 1, (const uint64_t[]){0, 0xababababababababull}, 2);
  expect_seg(&b, "twohop text", 2, (const uint64_t[]){0, 0, 0x2222222222222222ull}, 3);
  CHECK(capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) == 0, "twohop far");
  capnp_builder_free(&b);
}
static void test_overwrite_near(void) {
  static const uint64_t st[] = {0x0000000100000000ull, 0x1111111111111111ull, 0x4242424242424242ull};
  static const uint64_t st_e[] = {0x0000001200000009ull, 0, 0x4242424242424242ull, 0x5aull};
  static const uint64_t ls[] = {0x0000000900000001ull, 0x1111111111111111ull, 0x4242424242424242ull};
  static const uint64_t tx[] = {0x0000001100000001ull, 0x6161616100000000ull, 0x4242424242424242ull};
  static const uint64_t sh[] = {0x0002000000000000ull, 0x0000000100000004ull, 0x0000000100000000ull, 0x1111111111111111ull,
                                0x2222222222222222ull, 0x4242424242424242ull};
  static const uint64_t sh_c[] = {0, 0, 0, 0, 0x2222222222222222ull, 0x4242424242424242ull};
  static const uint64_t sh_t[] = {0x0000001200000015ull, 0, 0, 0, 0x2222222222222222ull, 0x4242424242424242ull, 0x5aull};
  capnp_builder_t b;
  capnp_bptr_t slot;
  const uint64_t *rows[] = {st, ls, tx};
  int i;
  for (i = 0; i < 3; i++) {
    const char *name = i == 0 ? "over struct" : i == 1 ? "over list" : "over text";
    memset(&b, 0, sizeof b);
    capnp_builder_init_sized(&b, 8);
    paint(&b, 0, rows[i], 3);
    slot.b = &b;
    slot.seg = 0;
    slot.word = 0;
    CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_OK, name);
    CHECK(b.segs[0].words == 4, name);
    expect_seg(&b, name, 0, st_e, 4);
    capnp_builder_free(&b);
  }
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 8);
  paint(&b, 0, sh, 6);
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, "over shared clear");
  CHECK(b.segs[0].words == 6, "over shared clear");
  expect_seg(&b, "over shared clear", 0, sh_c, 6);
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 16);
  paint(&b, 0, sh, 6);
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_OK, "over shared");
  CHECK(b.segs[0].words == 7, "over shared");
  expect_seg(&b, "over shared", 0, sh_t, 7);
  capnp_builder_free(&b);
}
static int paint_n(capnp_builder_t *b, size_t cap, const uint64_t *w, size_t n) {
  memset(b, 0, sizeof *b);
  capnp_builder_init_sized(b, cap);
  if (b->nsegs != 1 || b->segs[0].cap < n)
    return -1;
  paint(b, 0, w, n);
  return 0;
}
/* Terminal pointer kinds return from the walk. A capability whose
 * index is in the table is zeroed, and a null stays null. An unknown
 * word or a capability index outside the table returns CAPNP_ERR_KIND
 * and leaves the word in place. */
static int parent_cap5(capnp_builder_t *b, capnp_bptr_t *root, capnp_bptr_t *slot) {
  capnp_bptr_t body;
  memset(b, 0, sizeof *b);
  capnp_builder_init_sized(b, 8);
  if (capnp_builder_root(b, root) || capnp_builder_struct(root, 1, 1, &body))
    return -1;
  if (capnp_builder_set_u64(&body, 0, 0x1111111111111111ull))
    return -1;
  if (capnp_builder_set_cap(&body, 1, 0, 5))
    return -1;
  if (capnp_builder_slot(&body, 1, 0, slot))
    return -1;
  if (b->nsegs != 1 || b->segs[0].cap < 8 || b->segs[0].words != 3 || slot->word != 2)
    return -1;
  capnp_store_le64(b->segs[0].data + 7u * CAPNP_WORD_BYTES, 0x3333333333333333ull);
  return 0;
}
static void test_terminal_kinds(void) {
  static const uint64_t cap5 = 0x0000000500000003ull;
  static const uint64_t can = 0x3333333333333333ull;
  static const uint64_t built[] = {0x0001000100000000ull, 0x1111111111111111ull, 0x0000000500000003ull, 0, 0, 0, 0,
                                   0x3333333333333333ull};
  static const uint64_t slot_cleared[] = {0x0001000100000000ull, 0x1111111111111111ull, 0, 0, 0, 0, 0, 0x3333333333333333ull};
  static const uint64_t parent_cleared[] = {0, 0, 0, 0, 0, 0, 0, 0x3333333333333333ull};
  static const uint64_t texted[] = {0x0001000100000000ull, 0x1111111111111111ull, 0x0000001200000001ull, 0x5aull, 0, 0, 0,
                                    0x3333333333333333ull};
  static const uint64_t recap[] = {0x0001000100000000ull, 0x1111111111111111ull, 0x0000000100000003ull, 0, 0, 0, 0,
                                   0x3333333333333333ull};
  static const uint64_t inited[] = {0x0001000100000000ull, 0x1111111111111111ull, 0x0000000100000000ull, 0, 0, 0, 0,
                                    0x3333333333333333ull};
  static const uint64_t null_text[] = {0x0000001200000001ull, 0x5aull};
  capnp_builder_t b;
  capnp_bptr_t root, slot, body;
  capnp_orphan_t o;
  memset(&b, 0, sizeof b);
  if (parent_cap5(&b, &root, &slot) != 0) {
    CHECK(0, "term cap setup");
  } else {
    expect_seg(&b, "term cap word", 0, built, 8);
    CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, "term cap clear");
    CHECK(b.segs[0].words == 3, "term cap clen");
    expect_seg(&b, "term cap clear", 0, slot_cleared, 8);
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (parent_cap5(&b, &root, &slot) != 0) {
    CHECK(0, "term parent setup");
  } else {
    CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "term parent clear");
    CHECK(b.segs[0].words == 3, "term parent clen");
    expect_seg(&b, "term parent clear", 0, parent_cleared, 8);
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (parent_cap5(&b, &root, &slot) != 0) {
    CHECK(0, "term parent disown setup");
  } else {
    CHECK(capnp_builder_disown(&root, &o) == CAPNP_OK, "term parent disown");
    CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "term parent free");
    CHECK(b.segs[0].words == 3, "term parent dlen");
    expect_seg(&b, "term parent free", 0, parent_cleared, 8);
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  memset(&o, 0, sizeof o);
  if (parent_cap5(&b, &root, &slot) != 0) {
    CHECK(0, "term slot disown setup");
  } else {
    CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "term cap disown");
    CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "term cap free");
    CHECK(b.segs[0].words == 3, "term cap dlen");
    expect_seg(&b, "term cap free", 0, slot_cleared, 8);
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (parent_cap5(&b, &root, &slot) != 0) {
    CHECK(0, "term text setup");
  } else {
    CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_OK, "term cap text");
    CHECK(b.segs[0].words == 4, "term cap tlen");
    expect_seg(&b, "term cap text", 0, texted, 8);
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (parent_cap5(&b, &root, &slot) != 0) {
    CHECK(0, "term recap setup");
  } else {
    CHECK(capnp_builder_set_cap(&slot, 0, 0, 1) == CAPNP_OK, "term cap overwrite");
    CHECK(b.segs[0].words == 3, "term cap olen");
    expect_seg(&b, "term cap overwrite", 0, recap, 8);
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  if (parent_cap5(&b, &root, &slot) != 0) {
    CHECK(0, "term struct setup");
  } else {
    CHECK(capnp_builder_struct(&slot, 1, 0, &body) == CAPNP_OK, "term cap struct");
    CHECK(b.nsegs == 1 && b.segs[0].words == 4 && body.word == 3, "term cap struct at");
    expect_seg(&b, "term cap struct", 0, inited, 8);
  }
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 4);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "term null root");
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "term null clear");
  CHECK(b.segs[0].words == 1 && capnp_load_le64(b.segs[0].data) == 0, "term null clear byte");
  memset(&o, 0, sizeof o);
  CHECK(capnp_builder_disown(&root, &o) == CAPNP_OK && capnp_builder_orphan_free(&o) == CAPNP_OK, "term null disown");
  CHECK(capnp_load_le64(b.segs[0].data) == 0, "term null disown byte");
  CHECK(capnp_builder_set_text(&root, 0, 0, "Z", 1) == CAPNP_OK, "term null text");
  CHECK(b.segs[0].words == 2, "term null tlen");
  expect_seg(&b, "term null text", 0, null_text, 2);
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 2);
  capnp_store_le64(b.segs[0].data, 7);
  capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, can);
  b.segs[0].words = 1;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_ERR_KIND, "term unk clear");
  CHECK(capnp_load_le64(b.segs[0].data) == 7, "term unk clear byte");
  memset(&o, 0, sizeof o);
  CHECK(capnp_builder_disown(&slot, &o) == CAPNP_ERR_KIND, "term unk disown");
  CHECK(capnp_load_le64(b.segs[0].data) == 7, "term unk disown byte");
  CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_ERR_KIND, "term unk text");
  CHECK(capnp_builder_struct(&slot, 1, 0, &body) == CAPNP_ERR_KIND, "term unk struct");
  CHECK(capnp_load_le64(b.segs[0].data) == 7, "term unk stay");
  CHECK(capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) == can, "term unk can");
  CHECK(b.segs[0].words == 1, "term unk len");
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 2);
  capnp_store_le64(b.segs[0].data, 3);
  capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, can);
  b.segs[0].words = 1;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_ERR_KIND, "term empty clear");
  CHECK(capnp_load_le64(b.segs[0].data) == 3, "term empty clear byte");
  CHECK(capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) == can, "term empty can");
  CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_ERR_KIND, "term empty text");
  CHECK(capnp_builder_set_cap(&slot, 0, 0, 5) == CAPNP_ERR_KIND, "term empty set");
  CHECK(capnp_load_le64(b.segs[0].data) == 3, "term empty stay");
  CHECK(b.segs[0].words == 1, "term empty len");
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 4);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "term far root");
  CHECK(capnp_builder_set_cap(&root, 0, 0, 5) == CAPNP_OK, "term far bump");
  capnp_store_le64(b.segs[0].data, capnp_wp_make_far(0, 1, 0));
  capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, cap5);
  capnp_store_le64(b.segs[0].data + 3u * CAPNP_WORD_BYTES, can);
  b.segs[0].words = 2;
  CHECK(capnp_builder_clear_ptr(&root, 0, 0) == CAPNP_OK, "term far clear");
  CHECK(b.segs[0].words == 2, "term far clen");
  CHECK(capnp_load_le64(b.segs[0].data) == 0 && capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) == 0, "term far cz");
  CHECK(capnp_load_le64(b.segs[0].data + 3u * CAPNP_WORD_BYTES) == can, "term far can");
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 4);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "term far droot");
  CHECK(capnp_builder_set_cap(&root, 0, 0, 5) == CAPNP_OK, "term far dbump");
  capnp_store_le64(b.segs[0].data, capnp_wp_make_far(0, 1, 0));
  capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, cap5);
  capnp_store_le64(b.segs[0].data + 3u * CAPNP_WORD_BYTES, can);
  b.segs[0].words = 2;
  memset(&o, 0, sizeof o);
  CHECK(capnp_builder_disown(&root, &o) == CAPNP_OK, "term far disown");
  CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "term far free");
  CHECK(capnp_load_le64(b.segs[0].data) == 0 && capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) == 0, "term far dz");
  CHECK(capnp_load_le64(b.segs[0].data + 3u * CAPNP_WORD_BYTES) == can, "term far dcan");
  CHECK(b.segs[0].words == 2, "term far dlen");
  capnp_builder_free(&b);
  memset(&b, 0, sizeof b);
  capnp_builder_init_sized(&b, 4);
  capnp_store_le64(b.segs[0].data, capnp_wp_make_far(0, 1, 0));
  capnp_store_le64(b.segs[0].data + CAPNP_WORD_BYTES, 3);
  capnp_store_le64(b.segs[0].data + 2u * CAPNP_WORD_BYTES, can);
  b.segs[0].words = 2;
  slot.b = &b;
  slot.seg = 0;
  slot.word = 0;
  CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_ERR_KIND, "term far empty clear");
  CHECK(capnp_load_le64(b.segs[0].data) == capnp_wp_make_far(0, 1, 0), "term far empty root");
  CHECK(capnp_load_le64(b.segs[0].data + CAPNP_WORD_BYTES) == 3, "term far empty land");
  CHECK(capnp_load_le64(b.segs[0].data + 2u * CAPNP_WORD_BYTES) == can, "term far empty can");
  capnp_builder_free(&b);
}
static void test_r15g(void) {
  capnp_builder_t b;
  capnp_bptr_t slot;
  capnp_orphan_t o;
  const uint64_t can = 0x3333333333333333ull;
  const uint64_t pay = 0x4242424242424242ull;
  const uint64_t data = 0x1111111111111111ull;
  {
    uint64_t in[2] = {0x0000000100000000ull, data};
    uint64_t exp[3] = {0x0000001200000005ull, 0, 0x5aull};
    memset(&b, 0, sizeof b);
    if (paint_n(&b, 16, in, 2) != 0) {
      CHECK(0, "tail text");
      capnp_builder_free(&b);
    } else {
      slot.b = &b;
      slot.seg = 0;
      slot.word = 0;
      CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_OK, "tail text");
      CHECK(b.segs[0].words == 3, "tail text len");
      expect_seg(&b, "tail text", 0, exp, 3);
      capnp_builder_free(&b);
    }
  }
  {
    uint64_t tag = capnp_wp_make_struct((int32_t)0x20000001, 1, 0);
    uint64_t list = capnp_wp_make_list(0, CAPNP_SZ_COMPOSITE, 2);
    uint64_t in[4] = {list, tag, data, can};
    uint64_t exp[4] = {0, 0, 0, can};
    int pass;
    for (pass = 0; pass < 2; pass++) {
      const char *name = pass ? "count29 disown" : "count29 clear";
      if (paint_n(&b, 4, in, 4) != 0) {
        CHECK(0, name);
        capnp_builder_free(&b);
        continue;
      }
      slot.b = &b;
      slot.seg = 0;
      slot.word = 0;
      if (pass) {
        memset(&o, 0, sizeof o);
        CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, name);
        CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, name);
      } else
        CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, name);
      CHECK(b.segs[0].words == 4, name);
      expect_seg(&b, name, 0, exp, 4);
      capnp_builder_free(&b);
    }
  }
  {
    uint64_t in[5] = {0x0aull, 0x12ull, 0x1aull, 0x00000001fffffff4ull, can};
    uint64_t exp[5] = {0, 0, 0, 0, can};
    int pass;
    for (pass = 0; pass < 2; pass++) {
      const char *name = pass ? "threefar disown" : "threefar clear";
      if (paint_n(&b, 5, in, 5) != 0) {
        CHECK(0, name);
        capnp_builder_free(&b);
        continue;
      }
      slot.b = &b;
      slot.seg = 0;
      slot.word = 0;
      if (pass) {
        memset(&o, 0, sizeof o);
        CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, name);
        CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, name);
      } else
        CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, name);
      CHECK(b.segs[0].words == 5, name);
      expect_seg(&b, name, 0, exp, 5);
      capnp_builder_free(&b);
    }
  }
  {
    uint64_t in[5] = {0x6ull, 0x0000001700000001ull, 0x0000000100000004ull, pay, can};
    uint64_t exp[5] = {0, 0, 0x0000000100000004ull, pay, can};
    if (paint_n(&b, 5, in, 5) != 0) {
      CHECK(0, "same comp");
      capnp_builder_free(&b);
    } else {
      slot.b = &b;
      slot.seg = 0;
      slot.word = 0;
      memset(&o, 0, sizeof o);
      CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "same comp");
      CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, "same comp free");
      CHECK(b.segs[0].words == 5, "same comp");
      expect_seg(&b, "same comp", 0, exp, 5);
      capnp_builder_free(&b);
    }
  }
  {
    uint64_t in[5] = {0x6ull, 0x3ull, 0x0000000100000004ull, pay, can};
    uint64_t exp[5] = {0, 0x3ull, 0x0000000100000004ull, pay, can};
    if (paint_n(&b, 5, in, 5) != 0) {
      CHECK(0, "same cap");
      capnp_builder_free(&b);
    } else {
      slot.b = &b;
      slot.seg = 0;
      slot.word = 0;
      memset(&o, 0, sizeof o);
      CHECK(capnp_builder_disown(&slot, &o) == CAPNP_ERR_KIND, "same cap");
      CHECK(b.segs[0].words == 5, "same cap");
      expect_seg(&b, "same cap", 0, exp, 5);
      capnp_builder_free(&b);
    }
  }
  {
    uint64_t in[4] = {0x0eull, 0x1aull, 0x0000000700000003ull, data};
    uint64_t exp[4] = {0, 0x1aull, 0x0000000700000003ull, data};
    if (paint_n(&b, 4, in, 4) != 0) {
      CHECK(0, "cap dfar");
      capnp_builder_free(&b);
    } else {
      slot.b = &b;
      slot.seg = 0;
      slot.word = 0;
      memset(&o, 0, sizeof o);
      CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, "cap dfar");
      CHECK(capnp_builder_orphan_free(&o) == CAPNP_ERR_KIND, "cap dfar free");
      CHECK(b.segs[0].words == 4, "cap dfar");
      expect_seg(&b, "cap dfar", 0, exp, 4);
      capnp_builder_free(&b);
    }
  }
  {
    enum { N = 1000 };
    size_t total = 1u + (size_t)N + (size_t)N;
    size_t i;
    struct mallinfo before, after;
    int ops;
    for (ops = 0; ops < 3; ops++) {
      const char *name = ops == 0 ? "wide clear" : ops == 1 ? "wide disown" : "wide text";
      memset(&b, 0, sizeof b);
      capnp_builder_init_sized(&b, total + 4u);
      if (b.nsegs != 1 || b.segs[0].cap < total) {
        CHECK(0, name);
        capnp_builder_free(&b);
        continue;
      }
      capnp_store_le64(b.segs[0].data, capnp_wp_make_list(0, CAPNP_SZ_PTR, N));
      for (i = 0; i < (size_t)N; i++) {
        capnp_store_le64(b.segs[0].data + (1u + i) * CAPNP_WORD_BYTES,
                         capnp_wp_make_struct((int32_t)((size_t)N - 1u), 1, 0));
        capnp_store_le64(b.segs[0].data + (1u + (size_t)N + i) * CAPNP_WORD_BYTES, data);
      }
      b.segs[0].words = total;
      slot.b = &b;
      slot.seg = 0;
      slot.word = 0;
      before = mallinfo();
      if (ops == 0)
        CHECK(capnp_builder_clear_ptr(&slot, 0, 0) == CAPNP_OK, name);
      else if (ops == 1) {
        memset(&o, 0, sizeof o);
        CHECK(capnp_builder_disown(&slot, &o) == CAPNP_OK, name);
        CHECK(capnp_builder_orphan_free(&o) == CAPNP_OK, name);
      } else
        CHECK(capnp_builder_set_text(&slot, 0, 0, "Z", 1) == CAPNP_OK, name);
      after = mallinfo();
      CHECK(b.segs[0].words >= total, name);
      if (HEAP_NUM && !under_valgrind())
        CHECK((size_t)after.uordblks <= (size_t)before.uordblks + 4096u, name);
      for (i = 0; i < (size_t)N; i++) {
        uint64_t d = capnp_load_le64(b.segs[0].data + (1u + (size_t)N + i) * CAPNP_WORD_BYTES);
        if (d == data) {
          fprintf(stderr, "FAIL %s data %zu\n", name, i);
          g_failures++;
          break;
        }
      }
      capnp_builder_free(&b);
    }
  }
}
int main(void) {
  test_heap_fail();
  test_rev_wires();
  test_oob();
  test_multi();
  test_shared_far();
  test_one_far();
  test_far_depth64();
  test_zero_word_before();
  test_disown_far_pad();
  test_far_segid();
  test_far_chain(65, 0, "far65");
  test_far_chain(100, 0, "far100");
  test_far_chain(130, 0, "far130");
  test_far_chain(130, 1, "far130 disown");
  test_far_chain(1000, 0, "far1000");
  test_far_chain_two(65, "far65x");
  test_far_chain_two(100, "far100x");
  test_disown_more();
  test_r10();
  test_far_tail();
  test_far_cycle();
  test_orphan_fars(0, "orphan struct");
  test_orphan_fars(1, "orphan list");
  test_cap_word();
  test_cycle();
  test_shaped();
  test_deep70();
  test_flat_list();
  run_small(4096, 0, "near");
  run_small(48, 1, "far");
  test_far_mem(70);
  test_far_mem(1000);
  test_r13();
  test_r14();
  test_blocks();
  test_list_matrix();
  test_reclaim_words();
  test_struct_chains();
  test_hop63();
  test_disown_bad_tag();
  test_threads();
  test_keep_len();
  test_tag_composite();
  test_exact_fit();
  test_overwrite_far();
  test_overwrite_near();
  test_terminal_kinds();
  test_r15g();
  return harness_finish();
}
