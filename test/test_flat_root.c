/* Empty flat buffers and a null root word.
 * Expected values are from scripts/probe-flat-root.cc against Cap'n Proto
 * C++ 1.4.0. A zero-word array constructs and getRoot throws. Lengths
 * 1..7 are not a whole word. A root word of zero is a null pointer and
 * a zero-size struct: age 25, flag true, score -9, name "anon", bytes
 * empty, inner.n 3, hasName and hasInner false. Nesting 0 with a
 * traversal budget of 2 succeeds; a budget under 2 throws.
 */
#include "harness.h"

#include <capnp-janet/capnp_dyn.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__SANITIZE_ADDRESS__)
size_t __sanitizer_get_current_allocated_bytes(void);
#else
#include <malloc.h>
#endif

static int ptr_untouched(const capnp_ptr_t *p) {
  capnp_ptr_t mark;
  memset(&mark, 0xa5, sizeof(mark));
  return memcmp(p, &mark, sizeof(mark)) == 0;
}

static void mark_ptr(capnp_ptr_t *p) { memset(p, 0xa5, sizeof(*p)); }

static void dump_mem(void);

static void test_partial_word(void) {
  capnp_message_t m, saved;
  uint8_t junk[7];
  size_t n;

  memset(&m, 0, sizeof(m));
  m.nsegs = 9;
  m.traversal_left = 11;
  m.depth_limit = 3;
  saved = m;
  memset(junk, 0x11, sizeof(junk));
  for (n = 1; n <= 7; n++) {
    CHECK(capnp_message_from_flat(&m, junk, n) == CAPNP_ERR_FRAMING,
          "partial flat rejected");
    CHECK(memcmp(&m, &saved, sizeof(m)) == 0, "partial flat writes nothing");
    CHECK(capnp_message_view_flat(&m, NULL, n) == CAPNP_ERR_FRAMING,
          "partial view rejected");
    CHECK(memcmp(&m, &saved, sizeof(m)) == 0, "partial view writes nothing");
  }
}

static void test_partial_keeps_live(void) {
  static const uint8_t nr[16] = {0, 0, 0, 0, 1, 0, 0, 0,
                                 0, 0, 0, 0, 0, 0, 0, 0};
  uint8_t shortb[4] = {0, 0, 0, 0};
  capnp_message_t m = {0};
  capnp_message_t saved;
  capnp_ptr_t root;

  CHECK(capnp_message_from_flat(&m, nr, sizeof(nr)) == CAPNP_OK,
        "message before a short reread");
  saved = m;
  CHECK(capnp_message_from_flat(&m, shortb, sizeof(shortb)) == CAPNP_ERR_FRAMING,
        "short reread rejected");
  CHECK(memcmp(&m, &saved, sizeof(m)) == 0, "live message kept");
  mark_ptr(&root);
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "root still readable");
  capnp_message_free(&m);
}

static void test_empty_flat(void) {
  capnp_message_t m = {0};
  capnp_ptr_t root;
  uint8_t byte = 1;

  CHECK(capnp_message_from_flat(&m, NULL, 0) == CAPNP_OK, "empty flat");
  CHECK(m.nsegs == 0 && m.segs == NULL && m.owned == NULL,
        "empty flat has no segment");
  mark_ptr(&root);
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_ARG, "empty flat root errors");
  CHECK(ptr_untouched(&root), "empty flat root writes nothing");
  capnp_message_free(&m);

  memset(&m, 0, sizeof(m));
  CHECK(capnp_message_view_flat(&m, &byte, 0) == CAPNP_OK, "empty view");
  CHECK(m.nsegs == 0 && m.segs == NULL && m.owned == NULL,
        "empty view has no segment");
  mark_ptr(&root);
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_ARG, "empty view root errors");
  CHECK(ptr_untouched(&root), "empty view root writes nothing");
  capnp_message_free(&m);
}

static void test_zero_segment_throws(void) {
  uint8_t z8[8] = {0};
  uint8_t z16[16] = {0};
  uint8_t short_body[16] = {0, 0, 0, 0, 2, 0, 0, 0};
  capnp_message_t m = {0};
  capnp_ptr_t root;

  CHECK(capnp_message_from_flat(&m, z8, sizeof(z8)) == CAPNP_OK, "eight zeros");
  CHECK(m.nsegs == 1 && m.segs[0].words == 0, "eight zeros is an empty segment");
  mark_ptr(&root);
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_BOUNDS, "eight zeros root errors");
  CHECK(ptr_untouched(&root), "eight zeros root writes nothing");
  capnp_message_free(&m);

  memset(&m, 0, sizeof(m));
  CHECK(capnp_message_from_flat(&m, z16, sizeof(z16)) == CAPNP_OK,
        "sixteen zeros");
  CHECK(m.nsegs == 1 && m.segs[0].words == 0, "sixteen zeros is an empty segment");
  mark_ptr(&root);
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_BOUNDS, "sixteen zeros root errors");
  CHECK(ptr_untouched(&root), "sixteen zeros root writes nothing");
  capnp_message_free(&m);

  memset(&m, 0, sizeof(m));
  CHECK(capnp_message_from_flat(&m, short_body, sizeof(short_body)) ==
            CAPNP_ERR_FRAMING,
        "segment ends early");
  capnp_message_free(&m);
}

static void read_null_fields(const capnp_ptr_t *root) {
  capnp_ptr_t slot;
  const char *text = "x";
  const uint8_t *bytes = (const uint8_t *)"x";
  size_t n = 9;

  CHECK(root->kind == CAPNP_PK_STRUCT, "null root is a zero-size struct");
  CHECK(root->dwords == 0 && root->pwords == 0, "null root sizes");
  CHECK(capnp_get_u32(root, 0, 25) == 25, "age default");
  CHECK(capnp_get_u32(root, 0, 0) == 0, "age past the data section");
  CHECK(capnp_get_bool(root, 32, 1) == 1, "flag default");
  CHECK(capnp_get_bool(root, 32, 0) == 0, "flag past the data section");
  CHECK(capnp_get_u64(root, 8, (uint64_t)-9) == (uint64_t)-9, "score default");
  CHECK(capnp_getp(root, 0, &slot) == CAPNP_OK && slot.kind == CAPNP_PK_NULL,
        "hasName false");
  CHECK(capnp_getp(root, 1, &slot) == CAPNP_OK && slot.kind == CAPNP_PK_NULL,
        "hasBytes false");
  CHECK(capnp_getp(root, 2, &slot) == CAPNP_OK && slot.kind == CAPNP_PK_NULL,
        "hasInner false");
  CHECK(capnp_get_text(root, 0, &text, &n) == CAPNP_OK, "name slot");
  CHECK(text != NULL && n == 0 && text[0] == '\0', "name wire is empty");
  n = 9;
  CHECK(capnp_get_data(root, 1, &bytes, &n) == CAPNP_OK && n == 0,
        "bytes empty");
}

static void test_null_root(const uint8_t *req, size_t rn) {
  static const uint8_t nr[16] = {0, 0, 0, 0, 1, 0, 0, 0,
                                 0, 0, 0, 0, 0, 0, 0, 0};
  static const uint8_t pad[24] = {0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
                                  0,    0, 0, 0, 0, 0xab};
  static const uint8_t word0[8] = {0};
  capnp_message_t m = {0};
  capnp_ptr_t root, inner, bytes;
  capnp_dyn_t *d = NULL;
  int flag = 0;
  int64_t score = 0, inner_n = 0;
  uint64_t age = 0;
  const char *name = NULL;
  size_t nlen = 0;
  uint8_t body[24];
  uint64_t left;

  CHECK(capnp_message_from_flat(&m, nr, sizeof(nr)) == CAPNP_OK, "null root flat");
  CHECK(m.nsegs == 1 && m.segs[0].words == 1, "null root one word");
  CHECK(memcmp(m.segs[0].data, word0, 8) == 0, "root word is zero");
  m.traversal_left = 0;
  m.depth_limit = 0;
  mark_ptr(&root);
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_TRAVERSAL, "budget 0 throws");
  CHECK(ptr_untouched(&root), "budget 0 writes nothing");
  CHECK(m.traversal_left == 0, "budget 0 unchanged");
  m.traversal_left = 1;
  mark_ptr(&root);
  CHECK(capnp_root(&m, &root) == CAPNP_ERR_TRAVERSAL, "budget 1 throws");
  CHECK(ptr_untouched(&root), "budget 1 writes nothing");
  CHECK(m.traversal_left == 1, "budget 1 unchanged");
  m.traversal_left = 2;
  m.depth_limit = 0;
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "budget 2 at nesting 0");
  CHECK(m.traversal_left == 0, "null root charges two words");
  read_null_fields(&root);
  capnp_message_free(&m);

  memset(&m, 0, sizeof(m));
  CHECK(capnp_message_view_flat(&m, pad, sizeof(pad)) == CAPNP_OK,
        "padded null root");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "padded root");
  CHECK(m.segs[0].words == 1, "padding is not a segment word");
  read_null_fields(&root);
  left = m.traversal_left;
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "second root");
  CHECK(m.traversal_left == left - 2, "each root charges two");
  capnp_message_free(&m);

  /* A real struct root is unchanged. */
  memset(body, 0, sizeof(body));
  body[4] = 2;
  capnp_store_le64(body + 8, capnp_wp_make_struct(0, 1, 0));
  body[16] = 0x2a;
  memset(&m, 0, sizeof(m));
  CHECK(capnp_message_from_flat(&m, body, sizeof(body)) == CAPNP_OK,
        "struct flat");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "struct root");
  CHECK(root.kind == CAPNP_PK_STRUCT && root.dwords == 1 && root.pwords == 0,
        "struct shape");
  CHECK(capnp_get_u8(&root, 0, 0) == 0x2a, "struct byte");
  capnp_message_free(&m);

  CHECK(req != NULL && rn > 0, "schema request");
  CHECK(capnp_dyn_init(&d, req, rn) == CAPNP_OK, "schema");
  memset(&m, 0, sizeof(m));
  CHECK(capnp_message_from_flat(&m, nr, sizeof(nr)) == CAPNP_OK, "typed flat");
  CHECK(capnp_root(&m, &root) == CAPNP_OK, "typed root");
  CHECK(capnp_dyn_get_u64(d, &root, "Probe", "age", &age) == CAPNP_OK &&
            age == 25,
        "typed age");
  CHECK(capnp_dyn_get_bool(d, &root, "Probe", "flag", &flag) == CAPNP_OK &&
            flag == 1,
        "typed flag");
  CHECK(capnp_dyn_get_i64(d, &root, "Probe", "score", &score) == CAPNP_OK &&
            score == -9,
        "typed score");
  CHECK(capnp_dyn_get_text(d, &root, "Probe", "name", &name, &nlen) == CAPNP_OK,
        "typed name");
  CHECK_STREQ(name, nlen, "anon", "name default");
  CHECK(capnp_dyn_get_ptr(d, &root, "Probe", "bytes", &bytes) == CAPNP_OK &&
            bytes.kind == CAPNP_PK_NULL,
        "typed bytes absent");
  CHECK(capnp_dyn_get_ptr(d, &root, "Probe", "inner", &inner) == CAPNP_OK,
        "typed inner");
  CHECK(capnp_dyn_get_i64(d, &inner, "Inner", "n", &inner_n) == CAPNP_OK &&
            inner_n == 3,
        "inner default");
  dump_mem();
  capnp_message_free(&m);
  capnp_dyn_free(d);
}

static uint8_t *load_file(const char *path, size_t *n) {
  FILE *f;
  long sz;
  uint8_t *buf;
  f = fopen(path, "rb");
  if (!f)
    return NULL;
  if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 ||
      fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  buf = (uint8_t *)malloc((size_t)sz + 1);
  if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return NULL;
  }
  fclose(f);
  *n = (size_t)sz;
  return buf;
}

static void dump_mem(void) {
  const char *on = getenv("CAPNP_MEM");
  FILE *f;
  char line[256];
  long rss = -1, hwm = -1;
  if (!on || !on[0])
    return;
  f = fopen("/proc/self/status", "r");
  while (f && fgets(line, sizeof(line), f)) {
    if (sscanf(line, "RssAnon: %ld", &rss) == 1)
      continue;
    sscanf(line, "VmHWM: %ld", &hwm);
  }
  if (f)
    fclose(f);
#if defined(__SANITIZE_ADDRESS__)
  fprintf(stderr, "mem rss_anon=%ld hwm=%ld heap=%zu\n", rss, hwm,
          __sanitizer_get_current_allocated_bytes());
#elif defined(CAPNP_HAS_MALLINFO2)
  {
    struct mallinfo2 mi = mallinfo2();
    fprintf(stderr, "mem rss_anon=%ld hwm=%ld heap=%zu\n", rss, hwm,
            (size_t)mi.uordblks);
  }
#else
  {
    struct mallinfo mi = mallinfo();
    fprintf(stderr, "mem rss_anon=%ld hwm=%ld heap=%zu\n", rss, hwm,
            (size_t)mi.uordblks);
  }
#endif
}

int main(int argc, char **argv) {
  uint8_t *req = NULL;
  size_t rn = 0;
  test_partial_word();
  test_partial_keeps_live();
  test_empty_flat();
  test_zero_segment_throws();
  if (argc > 1)
    req = load_file(argv[1], &rn);
  test_null_root(req, rn);
  free(req);
  return harness_finish();
}
