#ifndef CAPNP_JANET_BUILDER_H
#define CAPNP_JANET_BUILDER_H

#include <capnp-janet/capnp_message.h>
#include <stddef.h>
#include <capnp-janet/capnp_kinds.h>
#include <stdint.h>
#include <string.h>

/*
 * Multi-segment growable arena builder.
 *
 * capnp_builder_init starts with CAPNP_BUILDER_DEFAULT_FIRST_WORDS
 * (1024 words, 8 KiB). capnp_builder_init_sized(b, first_words) starts
 * with max(1, first_words), so a small first segment makes a far pointer
 * show up in tests.
 *
 * An object is placed in the segment of the pointer that names it when
 * the remaining capacity covers it. Otherwise the arena places it in the
 * segment that still has room, or in a new segment whose capacity is the
 * greater of the requested word count and the running next size. The next
 * size starts at the first segment's capacity and grows by each later
 * segment's size, up to CAPNP_BUILDER_MAX_SEGMENT_WORDS. The requested
 * count includes the landing pad, which is the first word of that
 * allocation. When the segment is already at max_seg_words, the landing
 * pad is a two-word double far in another segment. With force_single set,
 * the last segment grows in place. Wire segment ids are 0-based.
 */

#define CAPNP_BUILDER_DEFAULT_FIRST_WORDS 1024u
#define CAPNP_BUILDER_MAX_SEGMENT_WORDS ((1u << 29) - 1u)

typedef struct capnp_bseg {
  uint8_t *data;
  size_t words; /* used words */
  size_t cap;   /* capacity in words */
} capnp_bseg_t;

typedef struct capnp_builder {
  capnp_bseg_t *segs;
  uint32_t nsegs;
  uint32_t segs_cap;
  size_t max_seg_words; /* 0 or past it => CAPNP_BUILDER_MAX_SEGMENT_WORDS */
  int force_single;     /* grow last seg instead of appending */
} capnp_builder_t;

typedef struct capnp_bptr {
  capnp_builder_t *b;
  uint32_t seg;
  size_t word;
} capnp_bptr_t;

CAPNP_JANET_EXPORT void capnp_builder_init(capnp_builder_t *b);
CAPNP_JANET_EXPORT void capnp_builder_init_sized(capnp_builder_t *b, size_t first_words);
CAPNP_JANET_EXPORT void capnp_builder_free(capnp_builder_t *b);
CAPNP_JANET_EXPORT void capnp_builder_set_max_seg_words(capnp_builder_t *b, size_t max_words);

CAPNP_JANET_EXPORT uint32_t capnp_builder_nsegs(const capnp_builder_t *b);
CAPNP_JANET_EXPORT size_t capnp_builder_seg_words(const capnp_builder_t *b, uint32_t seg);
CAPNP_JANET_EXPORT const uint8_t *capnp_builder_seg_data(const capnp_builder_t *b,
                                                         uint32_t seg);

static inline capnp_bptr_t capnp_bptr_add(capnp_bptr_t base, size_t word_delta) {
  base.word += word_delta;
  return base;
}

CAPNP_JANET_EXPORT int capnp_builder_root(capnp_builder_t *b, capnp_bptr_t *root);
CAPNP_JANET_EXPORT int capnp_builder_struct(const capnp_bptr_t *ptr, uint16_t dwords,
                         uint16_t pwords, capnp_bptr_t *body_out);

CAPNP_JANET_EXPORT int capnp_builder_set_u8(const capnp_bptr_t *body, uint32_t byte_offset,
                         uint8_t value);
CAPNP_JANET_EXPORT int capnp_builder_set_u16(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint16_t value);
CAPNP_JANET_EXPORT int capnp_builder_set_u32(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint32_t value);
CAPNP_JANET_EXPORT int capnp_builder_set_u64(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint64_t value);
CAPNP_JANET_EXPORT int capnp_builder_set_f32(const capnp_bptr_t *body, uint32_t byte_offset,
                          float value);
CAPNP_JANET_EXPORT int capnp_builder_set_f64(const capnp_bptr_t *body, uint32_t byte_offset,
                          double value);
CAPNP_JANET_EXPORT int capnp_builder_set_bool(const capnp_bptr_t *body, uint32_t bit_offset,
                           int value);

CAPNP_JANET_EXPORT int capnp_builder_slot(const capnp_bptr_t *body, uint16_t dwords,
                       uint16_t ptr_index, capnp_bptr_t *slot);
CAPNP_JANET_EXPORT int capnp_builder_clear_ptr(const capnp_bptr_t *body,
                            uint16_t dwords, uint16_t ptr_index);

CAPNP_JANET_EXPORT int capnp_builder_set_text(const capnp_bptr_t *body, uint16_t dwords,
                           uint16_t ptr_index, const char *text,
                           size_t text_len);
/* Capability pointer naming capTable entry `cap_index`. */
CAPNP_JANET_EXPORT int capnp_builder_set_cap(const capnp_bptr_t *body, uint16_t dwords,
                          uint16_t ptr_index, uint32_t cap_index);
CAPNP_JANET_EXPORT int capnp_builder_set_list_text(const capnp_bptr_t *body, uint16_t dwords,
                                uint16_t ptr_index, const char *const *items,
                                uint32_t nitems);
CAPNP_JANET_EXPORT int capnp_builder_set_list_text_n(
    const capnp_bptr_t *body, uint16_t dwords, uint16_t ptr_index,
    const char *const *items, const size_t *lengths, uint32_t nitems);
CAPNP_JANET_EXPORT int capnp_builder_set_data(const capnp_bptr_t *body, uint16_t dwords,
                           uint16_t ptr_index, const uint8_t *data,
                           size_t data_len);

CAPNP_JANET_EXPORT int capnp_builder_set_list_u8(const capnp_bptr_t *body, uint16_t dwords,
                              uint16_t ptr_index, const uint8_t *items,
                              uint32_t nitems);
CAPNP_JANET_EXPORT int capnp_builder_set_list_u16(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const uint16_t *items,
                               uint32_t nitems);
CAPNP_JANET_EXPORT int capnp_builder_set_list_u32(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const uint32_t *items,
                               uint32_t nitems);
CAPNP_JANET_EXPORT int capnp_builder_set_list_u64(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const uint64_t *items,
                               uint32_t nitems);
/* `bytes` is already little-endian wire order. `esize` is CAPNP_SZ_BIT
 * or CAPNP_SZ_BYTE through CAPNP_SZ_EIGHT. `nbytes` is the payload,
 * (nitems + 7) / 8 for bits and nitems times the element width otherwise.
 * Host order stays with the typed setters. */
CAPNP_JANET_EXPORT int capnp_builder_set_list_bytes(
    const capnp_bptr_t *body, uint16_t dwords, uint16_t ptr_index, int esize,
    const uint8_t *bytes, size_t nbytes, uint32_t nitems);
CAPNP_JANET_EXPORT int capnp_builder_set_list_f32(const capnp_bptr_t *body,
                               uint16_t dwords, uint16_t ptr_index,
                               const float *items, uint32_t nitems);
CAPNP_JANET_EXPORT int capnp_builder_set_list_f64(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const double *items,
                               uint32_t nitems);

/* List(Bool): items[i] non-zero = true. Bits packed LSB-first per byte. */
CAPNP_JANET_EXPORT int capnp_builder_set_list_bool(const capnp_bptr_t *body, uint16_t dwords,
                                uint16_t ptr_index, const uint8_t *items,
                                uint32_t nitems);
/* List(Void): length only; no element payload. */
CAPNP_JANET_EXPORT int capnp_builder_set_list_void(const capnp_bptr_t *body, uint16_t dwords,
                                 uint16_t ptr_index, uint32_t nitems);

CAPNP_JANET_EXPORT int capnp_builder_set_list_struct(const capnp_bptr_t *body, uint16_t dwords,
                                  uint16_t ptr_index, uint32_t nitems,
                                  uint16_t elem_dwords, uint16_t elem_pwords,
                                  capnp_bptr_t *first_elem);

/* Zeroed pointer list. `first` is element 0; element i is `i` words later. */
CAPNP_JANET_EXPORT int capnp_builder_init_ptr_list(const capnp_bptr_t *body, uint16_t dwords,
                                uint16_t ptr_index, uint32_t nitems,
                                capnp_bptr_t *first);

CAPNP_JANET_EXPORT size_t capnp_builder_ptr_word(size_t body_word, uint16_t dwords,
                              uint16_t ptr_index);

CAPNP_JANET_EXPORT int capnp_builder_copy_ptr(capnp_bptr_t *slot, const capnp_ptr_t *src);

/* An object allocated in the arena and not yet attached to a pointer
 * slot, the same relationship as a C++ Orphan. adopt writes the pointer
 * and clears `live`. disown nulls the slot and returns the object.
 *
 * Identity lives in a table the arena owns, keyed by the public fields
 * below. C++ Orphan is move-only, so a by-value copy is not a handle
 * C++ allows. A copy made before adopt or free is rejected afterwards
 * unless a later orphan occupies the same words with the same shape.
 * Then the copy and that orphan share one record and only one of them
 * succeeds. Keep one handle per orphan. */
typedef struct capnp_orphan {
  capnp_builder_t *b;
  uint32_t seg;
  size_t word;
  int kind; /* CAPNP_PK_STRUCT, CAPNP_PK_LIST, or CAPNP_PK_NULL from
               disowning a null slot */
  uint16_t dwords;
  uint16_t pwords;
  int esize;
  uint32_t count;
  int live;
} capnp_orphan_t;

CAPNP_JANET_EXPORT int capnp_builder_new_orphan_struct(capnp_builder_t *b,
                                                       uint16_t dwords,
                                                       uint16_t pwords,
                                                       capnp_orphan_t *o,
                                                       capnp_bptr_t *body);
CAPNP_JANET_EXPORT int capnp_builder_new_orphan_list(capnp_builder_t *b, int esize,
                                                     uint32_t count,
                                                     capnp_orphan_t *o,
                                                     capnp_bptr_t *start);
/* A composite list. `first`, when set, is the first element body. For a
 * composite orphan, `count` on the orphan is the wire word count of the
 * elements (not the element count), which is what the list pointer stores. */
CAPNP_JANET_EXPORT int capnp_builder_new_orphan_struct_list(
    capnp_builder_t *b, uint32_t count, uint16_t elem_dwords,
    uint16_t elem_pwords, capnp_orphan_t *o, capnp_bptr_t *first);
CAPNP_JANET_EXPORT int capnp_builder_adopt(const capnp_bptr_t *slot,
                                           capnp_orphan_t *o);
/* Zero the orphan's words and drop its pointer children. The orphan
 * is not live afterwards, and adopt of it fails. Like C++
 * OrphanBuilder::euthanize this leaves the segment tail where it is. */
CAPNP_JANET_EXPORT int capnp_builder_orphan_free(capnp_orphan_t *o);
CAPNP_JANET_EXPORT int capnp_builder_disown(const capnp_bptr_t *slot,
                                            capnp_orphan_t *o);

/* Orphan::truncate. A list orphan gets `count` elements, struct elements
 * for a composite list. Shrinking zeroes the dropped elements; pointer
 * elements are zeroed without their objects, as in C++. When the list
 * ends its segment the words are given back on a shrink, or taken in
 * place on a growth that fits; otherwise the list moves to a new orphan
 * and the old one is freed. `o` stays the handle and its fields follow
 * the list. An allocation failure during the move returns
 * CAPNP_ERR_ALLOC with `o` and its list as they were. `esize`, `elem_dwords` and `elem_pwords` describe the list
 * only for a null orphan, which becomes a new list of `count` elements
 * (unchanged at count 0). A struct orphan returns CAPNP_ERR_KIND. */
CAPNP_JANET_EXPORT int capnp_builder_orphan_truncate(capnp_orphan_t *o,
                                                     uint32_t count, int esize,
                                                     uint16_t elem_dwords,
                                                     uint16_t elem_pwords);
/* Orphan<Text>::truncate: `len` bytes and the NUL after them. */
CAPNP_JANET_EXPORT int capnp_builder_orphan_truncate_text(capnp_orphan_t *o,
                                                          uint32_t len);

/* Read-back and in-place edits, after the C++ Builder getters.
 *
 * A slot is a pointer word in the used part of the arena: the root from
 * capnp_builder_root, capnp_builder_slot, or a pointer element. A null
 * slot takes a copy of `dflt` first when `dflt` is a non-null object.
 * Where C++ 1.6.1 throws a schema mismatch these return CAPNP_ERR_KIND;
 * the other errors are CAPNP_ERR_BOUNDS for a pointer or object outside
 * the used words and CAPNP_ERR_ALLOC. A call that fails a check leaves
 * the message as it was, apart from a default it already copied. When
 * the new object or a landing pad for a pointer moved to another
 * segment cannot be allocated, CAPNP_ERR_ALLOC leaves the slot on the
 * old object with all of its pointers. */

/* A list reached from a builder pointer, C++ ListBuilder. `start` is the
 * first element, past the tag of a composite list. Element i starts
 * i * step_bits bits after `start`, with `data_bits` of data and then
 * `pwords` pointers. `esize` is the element size on the wire, so an
 * upgraded or wider list reports its own encoding. */
typedef struct capnp_blist {
  capnp_bptr_t start;
  int esize;
  uint32_t count;
  uint32_t step_bits;
  uint32_t data_bits;
  uint16_t pwords;
} capnp_blist_t;

/* getStruct. A null slot gets a zeroed struct of `dwords` and `pwords`.
 * An existing struct smaller in either section moves to a new
 * allocation of the larger sizes, its pointers are transferred and its
 * old words are zeroed. `body` receives the body, *out_dwords and
 * *out_pwords (either may be NULL) its sizes, which may exceed the
 * request. */
CAPNP_JANET_EXPORT int capnp_builder_get_struct(
    const capnp_bptr_t *slot, uint16_t dwords, uint16_t pwords,
    const capnp_ptr_t *dflt, capnp_bptr_t *body, uint16_t *out_dwords,
    uint16_t *out_pwords);
/* getList of a struct type, with the list upgrade. A null slot gives an
 * empty list and allocates nothing. A composite list whose elements are
 * smaller than `dwords` or `pwords` is copied to larger elements. A list
 * of 1 to 8 byte elements becomes a composite list whose elements hold
 * each value at the start of a data section of at least 1 word. A
 * pointer list becomes one whose pointer 0 is each old pointer, and a
 * void list a new list of zeroed elements. A bit list returns
 * CAPNP_ERR_KIND. Old words are zeroed. */
CAPNP_JANET_EXPORT int capnp_builder_get_struct_list(
    const capnp_bptr_t *slot, uint16_t dwords, uint16_t pwords,
    const capnp_ptr_t *dflt, capnp_blist_t *out);
/* getList of a non-struct type, `esize` CAPNP_SZ_VOID to CAPNP_SZ_PTR.
 * Nothing moves. A wider list or a composite list whose elements have
 * the data word or pointer the type needs is returned as it is, and
 * element writes go to the first bits of each element. A narrower list,
 * a bit list read as another size and the reverse return
 * CAPNP_ERR_KIND. CAPNP_SZ_COMPOSITE returns CAPNP_ERR_ARG. */
CAPNP_JANET_EXPORT int capnp_builder_get_list(const capnp_bptr_t *slot,
                                              int esize,
                                              const capnp_ptr_t *dflt,
                                              capnp_blist_t *out);
/* Element `index`: `body` is the word it starts in and *bit_offset (may
 * be NULL) the bit within that word. Its data is read and written with
 * the body getters and setters at that offset. Pointer j of the element
 * is pointer j after data_bits / 64 words of `body`. */
CAPNP_JANET_EXPORT int capnp_builder_list_elem(const capnp_blist_t *l,
                                               uint32_t index,
                                               capnp_bptr_t *body,
                                               uint32_t *bit_offset);
/* getText and getData: writable bytes inside the arena, valid until the
 * next allocation in this builder. A null slot gives NULL and length 0,
 * or a new copy of a non-empty default. Text must be a byte list ending
 * in NUL; *len excludes the NUL. */
CAPNP_JANET_EXPORT int capnp_builder_get_text(const capnp_bptr_t *slot,
                                              const char *dflt,
                                              size_t dflt_len, char **out,
                                              size_t *len);
CAPNP_JANET_EXPORT int capnp_builder_get_data(const capnp_bptr_t *slot,
                                              const uint8_t *dflt,
                                              size_t dflt_len, uint8_t **out,
                                              size_t *len);

/* Data-section reads. A read past the used words of the segment returns
 * CAPNP_ERR_BOUNDS. The setters write up to the segment capacity. */
CAPNP_JANET_EXPORT int capnp_builder_get_u8(const capnp_bptr_t *body,
                                            uint32_t byte_offset,
                                            uint8_t *out);
CAPNP_JANET_EXPORT int capnp_builder_get_u16(const capnp_bptr_t *body,
                                             uint32_t byte_offset,
                                             uint16_t *out);
CAPNP_JANET_EXPORT int capnp_builder_get_u32(const capnp_bptr_t *body,
                                             uint32_t byte_offset,
                                             uint32_t *out);
CAPNP_JANET_EXPORT int capnp_builder_get_u64(const capnp_bptr_t *body,
                                             uint32_t byte_offset,
                                             uint64_t *out);
CAPNP_JANET_EXPORT int capnp_builder_get_f32(const capnp_bptr_t *body,
                                             uint32_t byte_offset,
                                             float *out);
CAPNP_JANET_EXPORT int capnp_builder_get_f64(const capnp_bptr_t *body,
                                             uint32_t byte_offset,
                                             double *out);
CAPNP_JANET_EXPORT int capnp_builder_get_bool(const capnp_bptr_t *body,
                                              uint32_t bit_offset, int *out);

/* asReader: `m` views the arena's used words, with no traversal or
 * nesting limit, as a C++ builder reads itself. `m` must be zeroed or
 * initialized; free it with capnp_message_free. The view is valid until
 * the next allocation in the builder. capnp_root reads the root. */
CAPNP_JANET_EXPORT int capnp_builder_reader(const capnp_builder_t *b,
                                            capnp_message_t *m);
/* The object `slot` names, read through `m`. */
CAPNP_JANET_EXPORT int capnp_builder_reader_at(capnp_message_t *m,
                                               const capnp_bptr_t *slot,
                                               capnp_ptr_t *out);
/* MessageBuilder::setRoot: copy `src` (a struct, list or null pointer of
 * a message read from bytes) into the root, allocating the root pointer
 * on a new builder. `root_out` (may be NULL) receives the root slot,
 * through which the copy is edited in place. */
CAPNP_JANET_EXPORT int capnp_builder_set_root(capnp_builder_t *b,
                                              const capnp_ptr_t *src,
                                              capnp_bptr_t *root_out);

CAPNP_JANET_EXPORT int capnp_builder_serialize(const capnp_builder_t *b, uint8_t **out,
                            size_t *out_len);

CAPNP_JANET_EXPORT size_t capnp_builder_struct_body(const capnp_bptr_t *struct_ptr);

/* Data-section setters with the store inline. A store whose `width`
 * bytes sit inside the segment capacity is written here. Every other
 * case calls the exported setter, which returns the same error code. */

CAPNP_BUILDER_SETTER int capnp_builder_span_ok(const capnp_bptr_t *body,
                                               uint32_t byte_offset,
                                               uint32_t width) {
  size_t cap, room;
  if (!body || !body->b || body->seg >= body->b->nsegs)
    return 0;
  cap = body->b->segs[body->seg].cap;
  if (cap > SIZE_MAX / CAPNP_WORD_BYTES || body->word > cap)
    return 0;
  /* Subtract form, so a 32-bit size_t cannot wrap. */
  room = (cap - body->word) * CAPNP_WORD_BYTES;
  return byte_offset <= room && width <= room - byte_offset;
}

/* Valid only after capnp_builder_span_ok returned 1. */
CAPNP_BUILDER_SETTER uint8_t *capnp_builder_span_at(const capnp_bptr_t *body,
                                                    uint32_t byte_offset) {
  return body->b->segs[body->seg].data + body->word * CAPNP_WORD_BYTES +
         byte_offset;
}

CAPNP_BUILDER_SETTER int capnp_builder_set_u8_inline(const capnp_bptr_t *body,
                                                     uint32_t byte_offset,
                                                     uint8_t value) {
  if (!capnp_builder_span_ok(body, byte_offset, 1))
    return capnp_builder_set_u8(body, byte_offset, value);
  *capnp_builder_span_at(body, byte_offset) = value;
  return CAPNP_OK;
}

CAPNP_BUILDER_SETTER int capnp_builder_set_u16_inline(const capnp_bptr_t *body,
                                                      uint32_t byte_offset,
                                                      uint16_t value) {
  if (!capnp_builder_span_ok(body, byte_offset, 2))
    return capnp_builder_set_u16(body, byte_offset, value);
  capnp_store_le16(capnp_builder_span_at(body, byte_offset), value);
  return CAPNP_OK;
}

CAPNP_BUILDER_SETTER int capnp_builder_set_u32_inline(const capnp_bptr_t *body,
                                                      uint32_t byte_offset,
                                                      uint32_t value) {
  if (!capnp_builder_span_ok(body, byte_offset, 4))
    return capnp_builder_set_u32(body, byte_offset, value);
  capnp_store_le32(capnp_builder_span_at(body, byte_offset), value);
  return CAPNP_OK;
}

CAPNP_BUILDER_SETTER int capnp_builder_set_u64_inline(const capnp_bptr_t *body,
                                                      uint32_t byte_offset,
                                                      uint64_t value) {
  if (!capnp_builder_span_ok(body, byte_offset, 8))
    return capnp_builder_set_u64(body, byte_offset, value);
  capnp_store_le64(capnp_builder_span_at(body, byte_offset), value);
  return CAPNP_OK;
}

CAPNP_BUILDER_SETTER int capnp_builder_set_f32_inline(const capnp_bptr_t *body,
                                                      uint32_t byte_offset,
                                                      float value) {
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  return capnp_builder_set_u32_inline(body, byte_offset, bits);
}

CAPNP_BUILDER_SETTER int capnp_builder_set_f64_inline(const capnp_bptr_t *body,
                                                      uint32_t byte_offset,
                                                      double value) {
  uint64_t bits;
  memcpy(&bits, &value, sizeof(bits));
  return capnp_builder_set_u64_inline(body, byte_offset, bits);
}

CAPNP_BUILDER_SETTER int capnp_builder_set_bool_inline(const capnp_bptr_t *body,
                                                       uint32_t bit_offset,
                                                       int value) {
  uint8_t *p, bit;
  if (!capnp_builder_span_ok(body, bit_offset / 8u, 1))
    return capnp_builder_set_bool(body, bit_offset, value);
  p = capnp_builder_span_at(body, bit_offset / 8u);
  bit = (uint8_t)(1u << (bit_offset % 8u));
  if (value)
    *p |= bit;
  else
    *p &= (uint8_t)~bit;
  return CAPNP_OK;
}

#undef CAPNP_BUILDER_SETTER

#if !defined(CAPNP_JANET_BUILDING) || defined(CAPNP_JANET_INLINE_READERS)
#define capnp_builder_set_u8(body, byte_offset, value) \
  capnp_builder_set_u8_inline((body), (byte_offset), (value))
#define capnp_builder_set_u16(body, byte_offset, value) \
  capnp_builder_set_u16_inline((body), (byte_offset), (value))
#define capnp_builder_set_u32(body, byte_offset, value) \
  capnp_builder_set_u32_inline((body), (byte_offset), (value))
#define capnp_builder_set_u64(body, byte_offset, value) \
  capnp_builder_set_u64_inline((body), (byte_offset), (value))
#define capnp_builder_set_f32(body, byte_offset, value) \
  capnp_builder_set_f32_inline((body), (byte_offset), (value))
#define capnp_builder_set_f64(body, byte_offset, value) \
  capnp_builder_set_f64_inline((body), (byte_offset), (value))
#define capnp_builder_set_bool(body, bit_offset, value) \
  capnp_builder_set_bool_inline((body), (bit_offset), (value))
#endif

#endif /* CAPNP_JANET_BUILDER_H */
