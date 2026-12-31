/* SPDX-License-Identifier: MIT */
#ifndef CAPNP_JANET_CANONICAL_H
#define CAPNP_JANET_CANONICAL_H

#include <capnp-janet/capnp_message.h>
#include <stddef.h>
#include <capnp-janet/capnp_kinds.h>
#include <stdint.h>

/*
 * Canonical form (encoding.html#canonicalization): single segment, no far
 * pointers, preorder layout, trailing zero data words and null pointer slots
 * truncated, zero-sized structs use offset -1.
 *
 * Output matches `capnp convert binary:canonical`: raw segment bytes with
 * no stream framing table. The root is read as getRoot<AnyStruct>(), so a
 * list or capability root returns CAPNP_ERR_KIND.
 */
CAPNP_JANET_EXPORT int capnp_canonicalize(const capnp_message_t *m, uint8_t **out, size_t *out_len);

/*
 * MessageReader::isCanonical. *out is 1 when segment 0 holds the root in
 * canonical form and nothing else, and segment 1 is absent or empty.
 * Reads charge m's traversal_left and check its depth_limit on a copy,
 * so m is not changed. A read that C++ throws on returns its error code,
 * and *out stays 0. The check recurses once per nesting level, so its C
 * stack depth follows depth_limit; a caller that raises depth_limit must
 * give the calling thread a stack to match.
 */
CAPNP_JANET_EXPORT int capnp_message_is_canonical(const capnp_message_t *m, int *out);

/* Stream-framed single-segment form of the canonical message (for roundtrip). */
CAPNP_JANET_EXPORT int capnp_canonicalize_framed(const capnp_message_t *m, uint8_t **out,
                              size_t *out_len);

#endif
