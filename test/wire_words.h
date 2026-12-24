/* SPDX-License-Identifier: MIT */
#ifndef CAPNP_JANET_TEST_WIRE_WORDS_H
#define CAPNP_JANET_TEST_WIRE_WORDS_H

#include <capnp-janet/capnp_pointer.h>
#include <stddef.h>

/* Keep arithmetic on host words separate from the bytes in a message. */
static inline void store_words(uint8_t *out, const uint64_t *words, size_t n) {
  size_t i;
  for (i = 0; i < n; i++)
    capnp_store_le64(out + 8u * i, words[i]);
}

#endif
