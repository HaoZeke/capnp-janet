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
 * AnyStruct::Reader::canonicalize: the canonical form of the struct s,
 * which can sit anywhere in its message, with s as the root. Output is
 * as for capnp_canonicalize. A CAPNP_PK_NULL s is the default empty
 * struct. A list returns CAPNP_ERR_KIND. Reads charge s->msg's
 * traversal_left, as other reads through s do, and nested objects
 * count against s->depth_left.
 */
CAPNP_JANET_EXPORT int capnp_canonicalize_struct(const capnp_ptr_t *s, uint8_t **out,
                                                 size_t *out_len);

/*
 * MessageReader::isCanonical. *out is 1 when segment 0 holds the root in
 * canonical form and nothing else, and segment 1 is absent or empty.
 * Reads charge m's traversal_left and check its depth_limit on a copy,
 * so m is not changed. A read that C++ throws on returns its error code,
 * and *out stays 0. The check keeps 1 heap record per open nesting
 * level, so its C stack use does not depend on depth_limit.
 */
CAPNP_JANET_EXPORT int capnp_message_is_canonical(const capnp_message_t *m, int *out);

/* Where capnp_message_is_canonical_ex stopped. */
typedef struct capnp_canonical_fault {
  /* Word of segment 0. On an error, the pointer word whose read failed.
   * When *out is 0, the pointer word whose target is not canonical, or
   * the read head when the root's objects end before or after the end
   * of segment 0. When *out is 1, the segment size. 0 when segment 0 is
   * empty or segment 1 holds words. */
  size_t word;
  /* m->traversal_left less the words the check read. This is the limit
   * a C++ reader has left after MessageReader::isCanonical. */
  uint64_t traversal_left;
} capnp_canonical_fault_t;

/*
 * capnp_message_is_canonical, and when fault is not NULL, where the check
 * stopped. The return code and *out are the same as for
 * capnp_message_is_canonical. m is not changed.
 */
CAPNP_JANET_EXPORT int capnp_message_is_canonical_ex(const capnp_message_t *m, int *out,
                                                     capnp_canonical_fault_t *fault);

/* Stream-framed single-segment form of the canonical message (for roundtrip). */
CAPNP_JANET_EXPORT int capnp_canonicalize_framed(const capnp_message_t *m, uint8_t **out,
                              size_t *out_len);

#endif
