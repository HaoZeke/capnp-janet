/* Sizes whose sum or product wraps a 32-bit size_t. On a 32-bit target
 * each case has to be refused or computed in full. A case that cannot
 * wrap where size_t is wider prints why it does not run. */
#define _DEFAULT_SOURCE
#include "harness.h"

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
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
    {"shared-block-wrap", test_shared_block_wrap},
    {"max-seg-words-clamp", test_max_seg_words_clamp},
    {"frame-size", test_frame_size},
};

/* With an argument, only the case of that name runs. */
int main(int argc, char **argv) {
  size_t i;
  for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    if (argc < 2 || strcmp(argv[1], cases[i].name) == 0)
      cases[i].run();
  return harness_finish();
}
