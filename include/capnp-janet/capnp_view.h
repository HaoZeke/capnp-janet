/* Checked-once views over struct lists, for loops that touch one field
 * of every element. The per-element calls in capnp_message.h keep their
 * own checks. */
#ifndef CAPNP_JANET_VIEW_H
#define CAPNP_JANET_VIEW_H

#include <capnp-janet/capnp_kinds.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define CAPNP_VIEW_INLINE static inline __attribute__((always_inline, unused))
#else
#define CAPNP_VIEW_INLINE static inline
#endif

/*
 * Struct-list view: the elements of a list read as structs, checked once.
 *
 * capnp_struct_list_view_open takes any list handle capnp_list_get_struct
 * takes, including the view's own `list` member. It returns CAPNP_ERR_KIND for a handle that is not a list, as
 * capnp_list_get_struct does. It returns CAPNP_ERR_BOUNDS when the
 * message has no bytes for the handle's segment or when any element of
 * the list would sit outside that segment; a list read through
 * capnp_root, capnp_getp or capnp_list_getp always fits. A list of 1 or
 * more elements whose depth_left is 0 returns CAPNP_ERR_DEPTH, the code
 * capnp_list_get_struct returns for each of its elements. On failure the
 * view has 0 elements and every accessor returns its default or error.
 *
 * Each field getter returns the value capnp_get_* returns for the element
 * capnp_list_get_struct gives at that index, and returns `dflt` when the
 * index is past the end, when the field is outside the element's data
 * section, or when the view is stale. capnp_struct_list_view_get returns
 * that element itself, for pointer fields.
 *
 * Staleness. The view records the message's `ready` value and the data
 * pointer and word count of the list's segment. Every accessor compares
 * them with the message before it reads a segment byte, reading only
 * fields of the capnp_message_t and its current segment table. After
 * capnp_message_free the message has no segments, so the view is stale.
 * Every parse (from_flat, view_flat, from_segments) writes a stamp, which
 * repeats only after 2^20 blocks of 4096 stamps, into the high 32 bits of
 * `ready`, and capnp_message_free zeroes `ready`, so a view of an earlier
 * parse is stale even when the new buffer has the same address and size.
 * A view never reads outside the current segment of the message, stale or
 * not. Opening a view does not write to the message, so threads may open
 * views on one parsed message and read through them without a lock. The
 * capnp_message_t itself must outlive the view, and segment bytes the
 * caller owns (view_flat, from_segments) must stay valid while the
 * message uses them, as for every capnp_ptr_t.
 * A message with `ready` 0 whose segment table the caller filled is
 * checked by the segment pointer and word count only.
 */
typedef struct capnp_struct_list_view {
  capnp_ptr_t list;      /* the handle passed to open */
  const uint8_t *data;   /* segment bytes at open; NULL when open failed */
  size_t seg_words;      /* segment word count at open */
  uint64_t ready;        /* message ready value at open */
  const uint8_t *elem0;  /* first byte of element 0 */
  size_t stride;         /* bytes between elements; 0 for bit and void lists */
  uint32_t count;        /* elements; 0 when open failed */
  uint32_t data_bits;    /* data section bits of one element */
  int bit_list;          /* element i starts at byte i / 8 */
} capnp_struct_list_view_t;

CAPNP_JANET_EXPORT int capnp_struct_list_view_open(const capnp_ptr_t *list,
                                                   capnp_struct_list_view_t *v);
/* Element count, 0 for a failed open. */
CAPNP_JANET_EXPORT uint32_t
capnp_struct_list_view_len(const capnp_struct_list_view_t *v);
/* 1 when the view opened and its message still holds the same bytes. */
CAPNP_JANET_EXPORT int
capnp_struct_list_view_live(const capnp_struct_list_view_t *v);
/* Element `index` as capnp_list_get_struct returns it. A stale or failed
 * view returns CAPNP_ERR_ARG, an index past the end CAPNP_ERR_BOUNDS. */
CAPNP_JANET_EXPORT int
capnp_struct_list_view_get(const capnp_struct_list_view_t *v, uint32_t index,
                           capnp_ptr_t *out);

/* Address of `width` bytes at `byte_offset` of element `index`, or NULL
 * when the index or the field is out of range or the view is stale. */
CAPNP_VIEW_INLINE const uint8_t *
capnp_struct_list_view_at(const capnp_struct_list_view_t *v, uint32_t index,
                          uint32_t byte_offset, uint32_t width) {
  const capnp_message_t *m;
  const capnp_segment_t *s;
  uint32_t bytes;
  if (!v || index >= v->count)
    return NULL;
  bytes = v->data_bits / 8u;
  if (byte_offset > bytes || width > bytes - byte_offset)
    return NULL;
  m = v->list.msg;
  if (m->ready != v->ready || v->list.seg >= m->nsegs)
    return NULL;
  s = m->segs + v->list.seg;
  if (s->data != v->data || s->words != v->seg_words)
    return NULL;
  return v->elem0 + (size_t)index * v->stride + byte_offset;
}

CAPNP_VIEW_INLINE uint8_t capnp_struct_list_view_get_u8_inline(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    uint8_t dflt) {
  const uint8_t *p = capnp_struct_list_view_at(v, index, byte_offset, 1);
  return p ? *p : dflt;
}

CAPNP_VIEW_INLINE uint16_t capnp_struct_list_view_get_u16_inline(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    uint16_t dflt) {
  const uint8_t *p = capnp_struct_list_view_at(v, index, byte_offset, 2);
  return p ? capnp_load_le16(p) : dflt;
}

CAPNP_VIEW_INLINE uint32_t capnp_struct_list_view_get_u32_inline(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    uint32_t dflt) {
  const uint8_t *p = capnp_struct_list_view_at(v, index, byte_offset, 4);
  return p ? capnp_load_le32(p) : dflt;
}

CAPNP_VIEW_INLINE uint64_t capnp_struct_list_view_get_u64_inline(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    uint64_t dflt) {
  const uint8_t *p = capnp_struct_list_view_at(v, index, byte_offset, 8);
  return p ? capnp_load_le64(p) : dflt;
}

CAPNP_VIEW_INLINE float capnp_struct_list_view_get_f32_inline(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    float dflt) {
  const uint8_t *p = capnp_struct_list_view_at(v, index, byte_offset, 4);
  uint32_t bits;
  float value;
  if (!p)
    return dflt;
  bits = capnp_load_le32(p);
  memcpy(&value, &bits, sizeof(value));
  return value;
}

CAPNP_VIEW_INLINE double capnp_struct_list_view_get_f64_inline(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    double dflt) {
  const uint8_t *p = capnp_struct_list_view_at(v, index, byte_offset, 8);
  uint64_t bits;
  double value;
  if (!p)
    return dflt;
  bits = capnp_load_le64(p);
  memcpy(&value, &bits, sizeof(value));
  return value;
}

/* A bit-list element has a 1-bit data section: bit 0 of byte index / 8. */
CAPNP_VIEW_INLINE int capnp_struct_list_view_get_bool_inline(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t bit_offset,
    int dflt) {
  const capnp_message_t *m;
  const capnp_segment_t *s;
  const uint8_t *p;
  if (!v || index >= v->count || bit_offset >= v->data_bits)
    return dflt;
  m = v->list.msg;
  if (m->ready != v->ready || v->list.seg >= m->nsegs)
    return dflt;
  s = m->segs + v->list.seg;
  if (s->data != v->data || s->words != v->seg_words)
    return dflt;
  if (v->bit_list)
    p = v->elem0 + index / 8u;
  else
    p = v->elem0 + (size_t)index * v->stride + bit_offset / 8u;
  return (*p & (uint8_t)(1u << (bit_offset % 8u))) != 0;
}

CAPNP_JANET_EXPORT uint8_t capnp_struct_list_view_get_u8(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    uint8_t dflt);
CAPNP_JANET_EXPORT uint16_t capnp_struct_list_view_get_u16(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    uint16_t dflt);
CAPNP_JANET_EXPORT uint32_t capnp_struct_list_view_get_u32(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    uint32_t dflt);
CAPNP_JANET_EXPORT uint64_t capnp_struct_list_view_get_u64(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    uint64_t dflt);
CAPNP_JANET_EXPORT float capnp_struct_list_view_get_f32(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    float dflt);
CAPNP_JANET_EXPORT double capnp_struct_list_view_get_f64(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t byte_offset,
    double dflt);
CAPNP_JANET_EXPORT int capnp_struct_list_view_get_bool(
    const capnp_struct_list_view_t *v, uint32_t index, uint32_t bit_offset,
    int dflt);

#undef CAPNP_VIEW_INLINE

/* Same rule as the list readers in capnp_message.h: callers compile the
 * inline bodies, library objects call the exported symbols. */
#if !defined(CAPNP_JANET_BUILDING) || defined(CAPNP_JANET_INLINE_READERS)
#define capnp_struct_list_view_get_u8(v, index, byte_offset, dflt) \
  capnp_struct_list_view_get_u8_inline((v), (index), (byte_offset), (dflt))
#define capnp_struct_list_view_get_u16(v, index, byte_offset, dflt) \
  capnp_struct_list_view_get_u16_inline((v), (index), (byte_offset), (dflt))
#define capnp_struct_list_view_get_u32(v, index, byte_offset, dflt) \
  capnp_struct_list_view_get_u32_inline((v), (index), (byte_offset), (dflt))
#define capnp_struct_list_view_get_u64(v, index, byte_offset, dflt) \
  capnp_struct_list_view_get_u64_inline((v), (index), (byte_offset), (dflt))
#define capnp_struct_list_view_get_f32(v, index, byte_offset, dflt) \
  capnp_struct_list_view_get_f32_inline((v), (index), (byte_offset), (dflt))
#define capnp_struct_list_view_get_f64(v, index, byte_offset, dflt) \
  capnp_struct_list_view_get_f64_inline((v), (index), (byte_offset), (dflt))
#define capnp_struct_list_view_get_bool(v, index, bit_offset, dflt) \
  capnp_struct_list_view_get_bool_inline((v), (index), (bit_offset), (dflt))
#endif

#endif /* CAPNP_JANET_VIEW_H */
