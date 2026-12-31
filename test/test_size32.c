/* Sizes whose sum or product wraps a 32-bit size_t. On a 32-bit target
 * each case has to be refused or computed in full. A case that cannot
 * wrap where size_t is wider prints why it does not run. */
#define _DEFAULT_SOURCE
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_packed.h>
#include <capnp-janet/capnp_transport.h>

#include "capnp_internal.h"

#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

static int narrow(const char *name) {
  if (sizeof(size_t) > 4) {
    printf("skip %s: needs a 32-bit size_t\n", name);
    return 0;
  }
  return 1;
}

/* A struct list of 8388600 elements of 64 words takes 536870400 words,
 * under the 2^29 - 1 word segment limit. Its byte count plus the 8 KiB
 * first block passes 2^32, so a 32-bit sum makes the block look large
 * enough already. */
static void test_shared_block_wrap(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body, first;
  int rc;
  if (!narrow("shared-block-wrap"))
    return;
  capnp_builder_init_malloc(&b, CAPNP_BUILDER_DEFAULT_FIRST_WORDS,
                            CAPNP_ALLOC_GROW_HEURISTICALLY);
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK, "root struct");
  rc = capnp_builder_set_list_struct(&body, 0, 0, 8388600u, 32, 32, &first);
  CHECK(rc == CAPNP_ERR_ALLOC, "struct list past 4 GiB refused");
  capnp_builder_free(&b);
}

/* A segment limit above the 2^29 - 1 words a segment can hold on the
 * wire does not raise it. A list of 2^29 - 1 words after the 2 words of
 * the root is refused before any allocation. Without the clamp the
 * segment doubles to 2^30 words, which is 0 bytes in 32 bits. */
static void test_max_seg_words_clamp(void) {
  capnp_builder_t b;
  capnp_bptr_t root, body;
  capnp_builder_init(&b);
  capnp_builder_set_max_seg_words(&b, (size_t)1 << 30);
  b.force_single = 1;
  CHECK(capnp_builder_root(&b, &root) == CAPNP_OK, "clamp root");
  CHECK(capnp_builder_struct(&root, 0, 1, &body) == CAPNP_OK,
        "clamp root struct");
  CHECK(capnp_builder_set_list_u64(&body, 0, 0, NULL,
                                   CAPNP_BUILDER_MAX_SEGMENT_WORDS) ==
            CAPNP_ERR_ALLOC,
        "list past the segment limit refused");
  capnp_builder_free(&b);
}

/* The first output estimate for 2^29 - 256 input bytes is 4 bytes per
 * input byte plus 64, which is 2^31 - 960. Each "00 ff" pair unpacks to
 * 256 zero words, so the output passes that estimate after 2 MiB of
 * input. Doubling it then passes 2^32 and has to be refused. */
static void test_unpack_growth(void) {
  size_t n = ((size_t)1 << 29) - 256, i;
  uint8_t *in, *out = NULL, *probe;
  size_t out_len = 0;
  int rc;
  if (!narrow("unpack-growth"))
    return;
#if defined(__SANITIZE_ADDRESS__)
  printf("skip unpack-growth: the sanitizer allocator refuses a 2 GiB block "
         "on a 32-bit target\n");
  return;
#endif
  in = (uint8_t *)malloc(n);
  probe = in ? (uint8_t *)malloc(n * 4 + 64) : NULL;
  if (!probe) {
    printf("skip unpack-growth: no room for a 512 MiB input and a 2 GiB "
           "output\n");
    free(in);
    return;
  }
  free(probe);
  for (i = 0; i < n; i += 2) {
    in[i] = 0x00;
    in[i + 1] = 0xff;
  }
  rc = capnp_unpack(in, n, &out, &out_len);
  CHECK(rc == CAPNP_ERR_ALLOC && out == NULL, "4 GiB unpack refused");
  free(out);
  free(in);
}

/* A List(UInt64) of 2^26 elements is 2^32 bits. Canonicalizing it with
 * the traversal limit lifted, as capnp-eval does, has to copy every
 * element. */
static void test_canonical_list_bits(void) {
  size_t count = (size_t)1 << 26, words = count + 2;
  uint8_t *data;
  capnp_segment_t seg;
  capnp_message_t m = {0};
  uint8_t *out = NULL;
  size_t out_len = 0;
  int rc;
  if (!narrow("canonical-list-bits"))
    return;
  data = (uint8_t *)calloc(words, 8);
  CHECK(data != NULL, "canonical input");
  if (!data)
    return;
  capnp_store_le64(data, (uint64_t)1 << 48);
  capnp_store_le64(data + 8, 1u | ((uint64_t)CAPNP_SZ_EIGHT << 32) |
                                 ((uint64_t)count << 35));
  capnp_store_le64(data + 16, 0x1111111111111111ULL);
  capnp_store_le64(data + 8 * (words - 1), 0x2222222222222222ULL);
  seg.data = data;
  seg.words = words;
  CHECK(capnp_message_from_segments(&m, &seg, 1) == CAPNP_OK,
        "canonical message");
  m.traversal_left = UINT64_MAX;
  rc = capnp_canonicalize(&m, &out, &out_len);
  CHECK(rc == CAPNP_OK, "canonicalize 2^26 elements");
  CHECK_EQ_U64(out_len, (uint64_t)words * 8, "canonical length");
  if (rc == CAPNP_OK && out_len == words * 8) {
    CHECK(capnp_load_le64(out + 16) == 0x1111111111111111ULL,
          "first element copied");
    CHECK(capnp_load_le64(out + 8 * (words - 1)) == 0x2222222222222222ULL,
          "last element copied");
  }
  free(out);
  capnp_message_free(&m);
  free(data);
}

/* 0x20000000 words times 8 plus the 8 byte table is 8 bytes in 32 bits,
 * and 0x1FFFFFFF or 0xFFFFFFFF words come to 0 bytes. */
static void test_frame_size(void) {
  static const uint32_t cases[] = {0x1FFFFFFFu, 0x20000000u, 0xFFFFFFFFu};
  size_t i;
  for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    uint8_t head[8], buf[64];
    size_t n = 0;
    int sv[2];
    capnp_store_le32(head, 0);
    capnp_store_le32(head + 4, cases[i]);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "frame socketpair");
    CHECK(capnp_write_all(sv[0], head, 8) == CAPNP_OK, "frame header");
    close(sv[0]);
    CHECK(capnp_read_frame(sv[1], buf, sizeof(buf), &n) == CAPNP_ERR_BOUNDS,
          "oversized frame refused");
    close(sv[1]);
  }
}

static const struct {
  const char *name;
  void (*run)(void);
} cases[] = {
    {"unpack-growth", test_unpack_growth},
    {"shared-block-wrap", test_shared_block_wrap},
    {"max-seg-words-clamp", test_max_seg_words_clamp},
    {"canonical-list-bits", test_canonical_list_bits},
    {"frame-size", test_frame_size},
};

/* With an argument, only the case of that name runs. unpack-growth
 * runs first, while the 32-bit address space still has 2.5 GiB free in
 * 2 blocks. */
int main(int argc, char **argv) {
  size_t i;
  for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    if (argc < 2 || strcmp(argv[1], cases[i].name) == 0)
      cases[i].run();
  return harness_finish();
}
