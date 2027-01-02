#ifndef CAPNP_JANET_MESSAGE_H
#define CAPNP_JANET_MESSAGE_H

#include <capnp-janet/capnp_kinds.h>
#include <capnp-janet/capnp_pointer.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Kept for source compatibility; nothing enforces it. The builder emits
 * any segment count, like MallocMessageBuilder, and flat and segment
 * array readers take any count, like FlatArrayMessageReader. */
#define CAPNP_MAX_SEGMENTS 512u

/* Stream readers in C++ (InputStreamMessageReader and the async reader
 * behind RPC) refuse a segment table of 512 or more entries. */
#define CAPNP_MAX_STREAM_SEGMENTS 511u

typedef struct capnp_segment {
  const uint8_t *data; /* words, little-endian */
  size_t words;        /* length in 8-byte words */
} capnp_segment_t;

typedef struct capnp_message {
  capnp_segment_t *segs; /* heap table, nsegs long; NULL when nsegs == 0 */
  uint32_t nsegs;
  /* When non-NULL, owns a copy of the framed bytes (deserialize path). */
  uint8_t *owned;
  size_t owned_len;
  uint64_t traversal_left;
  int depth_limit;
  /* capnp_message_init stores a magic value here. from_flat, view_flat,
   * and from_segments release the previous buffer when they see it, so
   * a message can be parsed again without leaking. The struct must be
   * zero-initialized, or passed through capnp_message_init, before any
   * of those calls: a zero ready means the message is not live.
   * Each of those calls then writes a stamp into the high 32 bits that
   * repeats only after 2^20 blocks of 4096 stamps, and a thread that
   * exits drops the rest of its block; the low 32 bits still mark the
   * message live. */
  uint64_t ready;
} capnp_message_t;

/* Resolved object handle (struct or list). Never a far landing pad. */
typedef struct capnp_ptr {
  capnp_message_t *msg;
  uint32_t seg;
  size_t word; /* word offset of content (struct body / list start / tag) */
  int kind;    /* CAPNP_PK_* */
  /* struct */
  uint16_t dwords;
  uint16_t pwords;
  /* list */
  int esize;
  uint32_t count; /* elements; for composite, element count after tag */
  size_t step_words; /* for composite lists: words per element */
  /* Schema-evolution upgrade views (primitive list element as struct): */
  uint8_t body_byte; /* extra byte offset of data start within the body word.
                      * A composite list stores 1 after the span check so an
                      * in-range element read can skip a second segment walk. */
  uint16_t data_bits; /* if non-zero, data-section size in bits (field @0 view) */
  /* Pointer follows still allowed below this object. The root starts at
   * depth_limit - 1, and each followed pointer consumes one. A struct
   * read from a list element consumes one as well. */
  int depth_left;
} capnp_ptr_t;

/* Zero a message. Free with capnp_message_free. */
CAPNP_JANET_EXPORT void capnp_message_init(capnp_message_t *m);
CAPNP_JANET_EXPORT void capnp_message_free(capnp_message_t *m);

/*
 * Zero-copy view of already-separated segments. Segments must outlive m.
 * Does not take ownership.
 */
CAPNP_JANET_EXPORT int capnp_message_from_segments(capnp_message_t *m, const capnp_segment_t *segs,
                               uint32_t nsegs);

/*
 * Deserialize a stream-framed Cap'n message (segment table + segments).
 * Copies bytes into m->owned so the input buffer may be freed after return.
 */
CAPNP_JANET_EXPORT int capnp_message_from_flat(capnp_message_t *m, const uint8_t *data, size_t len);

/*
 * Zero-copy stream-framed view: segments alias into data. data must outlive m.
 */
CAPNP_JANET_EXPORT int capnp_message_view_flat(capnp_message_t *m, const uint8_t *data, size_t len);

/* Root object of segment 0 (pointer at word 0). */
CAPNP_JANET_EXPORT int capnp_root(capnp_message_t *m, capnp_ptr_t *out);

/* Read pointer slot @ptr_index from a struct. */
CAPNP_JANET_EXPORT int capnp_getp(const capnp_ptr_t *s, uint16_t ptr_index, capnp_ptr_t *out);

/* Data-section readers (schema-evolution: past end -> default). XOR not applied
 * here; callers pass the schema default (already the wire XOR base). */
CAPNP_JANET_EXPORT uint8_t capnp_get_u8(const capnp_ptr_t *s, uint32_t byte_offset, uint8_t dflt);
CAPNP_JANET_EXPORT uint16_t capnp_get_u16(const capnp_ptr_t *s, uint32_t byte_offset,
                       uint16_t dflt);
CAPNP_JANET_EXPORT uint32_t capnp_get_u32(const capnp_ptr_t *s, uint32_t byte_offset,
                       uint32_t dflt);
CAPNP_JANET_EXPORT uint64_t capnp_get_u64(const capnp_ptr_t *s, uint32_t byte_offset,
                       uint64_t dflt);
CAPNP_JANET_EXPORT float capnp_get_f32(const capnp_ptr_t *s,
                    uint32_t byte_offset, float dflt);
CAPNP_JANET_EXPORT double capnp_get_f64(const capnp_ptr_t *s, uint32_t byte_offset, double dflt);
CAPNP_JANET_EXPORT int capnp_get_bool(const capnp_ptr_t *s, uint32_t bit_offset, int dflt);

/*
 * Text: List(UInt8) with trailing NUL included in count. out points into the
 * segment; len is byte length excluding the NUL (like strlen).
 */
CAPNP_JANET_EXPORT int capnp_get_text(const capnp_ptr_t *s, uint16_t ptr_index, const char **out,
                   size_t *len);

/* List element accessors. */
CAPNP_JANET_EXPORT uint32_t capnp_list_len(const capnp_ptr_t *list);
CAPNP_JANET_EXPORT int capnp_list_getp(const capnp_ptr_t *list, uint32_t index, capnp_ptr_t *out);
CAPNP_JANET_EXPORT int capnp_list_get_text(const capnp_ptr_t *list, uint32_t index,
                        const char **out, size_t *len);

/* Data field (List(UInt8), may omit trailing NUL). */
CAPNP_JANET_EXPORT int capnp_get_data(const capnp_ptr_t *s, uint16_t ptr_index, const uint8_t **out,
                   size_t *len);

/* Primitive list element readers. A list of wider elements reads the low
 * bytes of each one, and a composite list reads field @0 of each element,
 * as Cap'n C++ does. Narrower elements yield `dflt`.
 *
 * The bodies are inline. A release caller compiles the element load into
 * its loop. The library still exports each symbol below. */
/* Byte address of element `index`, or NULL when the element is narrower
 * than `want` bytes, the index is past the end, or the list is not data.
 * A wider element is addressed at its first byte. */
CAPNP_LIST_READER const uint8_t *
capnp_list_prim_at(const capnp_ptr_t *list, uint32_t index, size_t want) {
  static const size_t width[] = {0, 0, 1, 2, 4, 8};
  if (!list || list->kind != CAPNP_PK_LIST || index >= list->count)
    return NULL;
  if (list->esize == CAPNP_SZ_COMPOSITE) {
    if (list->dwords < 1)
      return NULL;
    return list->msg->segs[list->seg].data +
           (list->word + (size_t)index * list->step_words) * CAPNP_WORD_BYTES;
  }
  if (list->esize < CAPNP_SZ_BYTE || list->esize > CAPNP_SZ_EIGHT ||
      width[list->esize] < want)
    return NULL;
  return list->msg->segs[list->seg].data + list->word * CAPNP_WORD_BYTES +
         (size_t)index * width[list->esize];
}

CAPNP_LIST_READER uint8_t capnp_list_get_u8_inline(const capnp_ptr_t *list,
                                                  uint32_t index,
                                                  uint8_t dflt) {
  const uint8_t *p = capnp_list_prim_at(list, index, 1);
  return p ? *p : dflt;
}

CAPNP_LIST_READER uint16_t capnp_list_get_u16_inline(const capnp_ptr_t *list,
                                                    uint32_t index,
                                                    uint16_t dflt) {
  const uint8_t *p = capnp_list_prim_at(list, index, 2);
  return p ? capnp_load_le16(p) : dflt;
}

CAPNP_LIST_READER uint32_t capnp_list_get_u32_inline(const capnp_ptr_t *list,
                                                    uint32_t index,
                                                    uint32_t dflt) {
  const uint8_t *p = capnp_list_prim_at(list, index, 4);
  return p ? capnp_load_le32(p) : dflt;
}

CAPNP_LIST_READER uint64_t capnp_list_get_u64_inline(const capnp_ptr_t *list,
                                                    uint32_t index,
                                                    uint64_t dflt) {
  const uint8_t *p;
  /* 8-byte elements are 1 word each. capnp_list_prim_at returns the same
   * address. This branch keeps the word base in the caller. */
  if (list && list->kind == CAPNP_PK_LIST && list->esize == CAPNP_SZ_EIGHT &&
      index < list->count) {
    p = list->msg->segs[list->seg].data + list->word * CAPNP_WORD_BYTES +
        (size_t)index * 8u;
    return capnp_load_le64(p);
  }
  p = capnp_list_prim_at(list, index, 8);
  return p ? capnp_load_le64(p) : dflt;
}

CAPNP_LIST_READER float capnp_list_get_f32_inline(const capnp_ptr_t *list,
                                                  uint32_t index, float dflt) {
  const uint8_t *p = capnp_list_prim_at(list, index, 4);
  uint32_t bits;
  float value;
  if (!p)
    return dflt;
  bits = capnp_load_le32(p);
  memcpy(&value, &bits, sizeof(value));
  return value;
}

CAPNP_LIST_READER double capnp_list_get_f64_inline(const capnp_ptr_t *list,
                                                   uint32_t index,
                                                   double dflt) {
  const uint8_t *p = capnp_list_prim_at(list, index, 8);
  uint64_t bits;
  double value;
  if (!p)
    return dflt;
  bits = capnp_load_le64(p);
  memcpy(&value, &bits, sizeof(value));
  return value;
}

/* List(Bool) element: bit `index` from the start of a bit list or any
 * byte-or-wider data list (Cap'n C++ ignores the element width here). */
CAPNP_LIST_READER int capnp_list_get_bool_inline(const capnp_ptr_t *list,
                                                 uint32_t index, int dflt) {
  const uint8_t *base;
  uint8_t bit;
  if (!list || list->kind != CAPNP_PK_LIST || list->esize < CAPNP_SZ_BIT ||
      list->esize > CAPNP_SZ_EIGHT || index >= list->count)
    return dflt;
  base = list->msg->segs[list->seg].data + list->word * CAPNP_WORD_BYTES;
  bit = (uint8_t)(1u << (index % 8u));
  return (base[index / 8u] & bit) != 0;
}

/*
 * Element i as a struct. Composite lists return the real element. Primitive
 * (byte/two/four/eight) and pointer lists return the schema-evolution
 * upgrade view: the element is field @0 of a synthetic struct (data_bits
 * limited so oversize reads yield defaults). A void list yields empty
 * structs. A bit list element i starts at byte i/8 of the list body.
 * The data section is one bit, so capnp_get_bool at offset 0 reads the
 * low bit of that byte. Indices that share a byte share that bit.
 * Caller default 0 and caller default 1 both return that wire bit.
 *
 * An index past the end returns CAPNP_ERR_BOUNDS from
 * capnp_list_get_struct and capnp_list_getp for every element size,
 * before the nesting check. Cap'n Proto 1.6.1 List::Reader::operator[]
 * makes that check through KJ_IREQUIRE, which release builds compile
 * out, and getStructElement itself has no index bounds check.
 *
 * capnp_list_get_struct of a composite element returns CAPNP_ERR_BOUNDS
 * when that element's pointer word sits outside the segment, before the
 * nesting check and before the word is read. An in-range composite
 * capnp_list_getp checks nesting first and returns the struct. On a
 * one-word segment whose composite element has one data word and one
 * pointer word, depth_left 5 returns 0 and depth_left 0 returns
 * CAPNP_ERR_DEPTH. A data or bit element whose byte sits past the
 * segment is still returned. The later read uses the caller default.
 * When the pointer word sits inside the segment, capnp_list_get_struct
 * checks nesting before the element size. capnp_list_get_struct returns
 * CAPNP_ERR_DEPTH when the list's depth_left is already zero, including
 * a bit list. When nesting remains, the struct's depth_left is one less
 * than the list's. Cap'n Proto 1.6.1 getStructElement requires
 * nestingLimit above zero through KJ_REQUIRE. KJ_DASSERT checks that the
 * element bit offset is byte aligned, and that assert is active only in
 * KJ_DEBUG builds. A bit list checks nesting before the byte address.
 * depth_left already zero returns CAPNP_ERR_DEPTH, including a list
 * whose word is SIZE_MAX. With nesting left, a byte address that
 * overflows size_t returns CAPNP_ERR_BOUNDS.
 *
 * The depth_limit numbers below are for a list stored in a struct field.
 * A pointer list of one struct in that field returns CAPNP_ERR_DEPTH at
 * depth_limit 2 (oracle ptr_struct, get column). At depth_limit 4 that
 * list's depth_left is 2 and the element's depth_left is 1 (oracle nrow
 * field). A pointer-list root is a different case. ptr_root at
 * depth_limit 2 returns 0. The list's depth_left is 1 and the element's
 * depth_left is 0 (oracle nrow root). capnp_list_getp of a pointer-list
 * element follows that word and stores one less than the list's
 * depth_left. A List or AnyPointer follow is rejected one level sooner
 * than List(Text). capnp_list_get_text and Data use getPointerElement
 * and do not call getStructElement, so those bytes are still read when
 * depth_left is already zero.
 *
 * `out` of capnp_list_get_struct and capnp_list_getp may be `list`.
 */
CAPNP_JANET_EXPORT int capnp_list_get_struct(const capnp_ptr_t *list, uint32_t index,
                          capnp_ptr_t *out);

/* Struct field readers and composite element access. Each inline body
 * handles the common case and otherwise calls the exported function,
 * which returns the same value or error and keeps every side effect.
 * capnp_struct_data_ok accepts a struct whose data section and segment
 * hold all `width` bytes. Every other case goes to the exported reader. */
CAPNP_LIST_READER int capnp_struct_data_ok(const capnp_ptr_t *s,
                                           uint32_t byte_offset,
                                           uint32_t width) {
  size_t data, room, words;
  if (!s || s->kind != CAPNP_PK_STRUCT || s->data_bits != 0 || !s->msg ||
      s->seg >= s->msg->nsegs)
    return 0;
  /* Subtract form, so a 32-bit size_t cannot wrap. */
  data = (size_t)s->dwords * CAPNP_WORD_BYTES;
  if (byte_offset > data || width > data - byte_offset)
    return 0;
  words = s->msg->segs[s->seg].words;
  if (words > SIZE_MAX / CAPNP_WORD_BYTES || s->word > words)
    return 0;
  room = (words - s->word) * CAPNP_WORD_BYTES;
  return s->body_byte <= room &&
         (size_t)byte_offset + width <= room - s->body_byte;
}

/* Valid only after capnp_struct_data_ok returned 1. */
CAPNP_LIST_READER const uint8_t *capnp_struct_data_at(const capnp_ptr_t *s,
                                                      uint32_t byte_offset) {
  return s->msg->segs[s->seg].data + s->word * CAPNP_WORD_BYTES +
         s->body_byte + byte_offset;
}

CAPNP_LIST_READER uint8_t capnp_get_u8_inline(const capnp_ptr_t *s,
                                              uint32_t byte_offset,
                                              uint8_t dflt) {
  if (!capnp_struct_data_ok(s, byte_offset, 1))
    return capnp_get_u8(s, byte_offset, dflt);
  return *capnp_struct_data_at(s, byte_offset);
}

CAPNP_LIST_READER uint16_t capnp_get_u16_inline(const capnp_ptr_t *s,
                                                uint32_t byte_offset,
                                                uint16_t dflt) {
  if (!capnp_struct_data_ok(s, byte_offset, 2))
    return capnp_get_u16(s, byte_offset, dflt);
  return capnp_load_le16(capnp_struct_data_at(s, byte_offset));
}

CAPNP_LIST_READER uint32_t capnp_get_u32_inline(const capnp_ptr_t *s,
                                                uint32_t byte_offset,
                                                uint32_t dflt) {
  if (!capnp_struct_data_ok(s, byte_offset, 4))
    return capnp_get_u32(s, byte_offset, dflt);
  return capnp_load_le32(capnp_struct_data_at(s, byte_offset));
}

CAPNP_LIST_READER uint64_t capnp_get_u64_inline(const capnp_ptr_t *s,
                                                uint32_t byte_offset,
                                                uint64_t dflt) {
  if (!capnp_struct_data_ok(s, byte_offset, 8))
    return capnp_get_u64(s, byte_offset, dflt);
  return capnp_load_le64(capnp_struct_data_at(s, byte_offset));
}

CAPNP_LIST_READER float capnp_get_f32_inline(const capnp_ptr_t *s,
                                             uint32_t byte_offset,
                                             float dflt) {
  uint32_t bits;
  float value;
  if (!capnp_struct_data_ok(s, byte_offset, 4))
    return capnp_get_f32(s, byte_offset, dflt);
  bits = capnp_load_le32(capnp_struct_data_at(s, byte_offset));
  memcpy(&value, &bits, sizeof(value));
  return value;
}

CAPNP_LIST_READER double capnp_get_f64_inline(const capnp_ptr_t *s,
                                              uint32_t byte_offset,
                                              double dflt) {
  uint64_t bits;
  double value;
  if (!capnp_struct_data_ok(s, byte_offset, 8))
    return capnp_get_f64(s, byte_offset, dflt);
  bits = capnp_load_le64(capnp_struct_data_at(s, byte_offset));
  memcpy(&value, &bits, sizeof(value));
  return value;
}

CAPNP_LIST_READER int capnp_get_bool_inline(const capnp_ptr_t *s,
                                            uint32_t bit_offset, int dflt) {
  if (!capnp_struct_data_ok(s, bit_offset / 8u, 1))
    return capnp_get_bool(s, bit_offset, dflt);
  return (*capnp_struct_data_at(s, bit_offset / 8u) &
          (uint8_t)(1u << (bit_offset % 8u))) != 0;
}

/* A composite list whose span check passed (body_byte 1) needs only the
 * index and nesting checks. Other lists take the exported path. */
CAPNP_LIST_READER int capnp_list_composite_at(const capnp_ptr_t *list,
                                              uint32_t index,
                                              capnp_ptr_t *out) {
  if (!list || !out || list->kind != CAPNP_PK_LIST ||
      list->esize != CAPNP_SZ_COMPOSITE || list->body_byte == 0 ||
      index >= list->count || list->depth_left <= 0)
    return 0;
  out->msg = list->msg;
  out->seg = list->seg;
  out->word = list->word + (size_t)index * list->step_words;
  out->kind = CAPNP_PK_STRUCT;
  out->dwords = list->dwords;
  out->pwords = list->pwords;
  out->esize = 0;
  out->count = 0;
  out->step_words = 0;
  out->body_byte = 0;
  out->data_bits = 0;
  out->depth_left = list->depth_left - 1;
  return 1;
}

CAPNP_LIST_READER int capnp_list_get_struct_inline(const capnp_ptr_t *list,
                                                   uint32_t index,
                                                   capnp_ptr_t *out) {
  if (capnp_list_composite_at(list, index, out))
    return CAPNP_OK;
  return capnp_list_get_struct(list, index, out);
}

CAPNP_LIST_READER int capnp_list_getp_inline(const capnp_ptr_t *list,
                                             uint32_t index,
                                             capnp_ptr_t *out) {
  if (capnp_list_composite_at(list, index, out))
    return CAPNP_OK;
  return capnp_list_getp(list, index, out);
}

#undef CAPNP_LIST_READER

CAPNP_JANET_EXPORT uint8_t capnp_list_get_u8(const capnp_ptr_t *list,
                                             uint32_t index, uint8_t dflt);
CAPNP_JANET_EXPORT uint16_t capnp_list_get_u16(const capnp_ptr_t *list,
                                               uint32_t index, uint16_t dflt);
CAPNP_JANET_EXPORT uint32_t capnp_list_get_u32(const capnp_ptr_t *list,
                                               uint32_t index, uint32_t dflt);
CAPNP_JANET_EXPORT uint64_t capnp_list_get_u64(const capnp_ptr_t *list,
                                               uint32_t index, uint64_t dflt);
CAPNP_JANET_EXPORT float capnp_list_get_f32(const capnp_ptr_t *list,
                                            uint32_t index, float dflt);
CAPNP_JANET_EXPORT double capnp_list_get_f64(const capnp_ptr_t *list,
                                             uint32_t index, double dflt);
CAPNP_JANET_EXPORT int capnp_list_get_bool(const capnp_ptr_t *list,
                                           uint32_t index, int dflt);

/* Calls from users of the installed headers compile the inline bodies. The
 * macros are function-like, so the bare name, as a pointer or called in
 * parentheses, is the exported symbol. The library objects are built with
 * CAPNP_JANET_BUILDING and call the exported symbols.
 * A library source that calls these readers and does not define them may
 * define CAPNP_JANET_INLINE_READERS to compile the inline bodies. That keeps
 * the CAPNP_JANET_EXPORT setting of CAPNP_JANET_BUILDING. */
#if !defined(CAPNP_JANET_BUILDING) || defined(CAPNP_JANET_INLINE_READERS)
#define capnp_list_get_u8(list, index, dflt) \
  capnp_list_get_u8_inline((list), (index), (dflt))
#define capnp_list_get_u16(list, index, dflt) \
  capnp_list_get_u16_inline((list), (index), (dflt))
#define capnp_list_get_u32(list, index, dflt) \
  capnp_list_get_u32_inline((list), (index), (dflt))
#define capnp_list_get_u64(list, index, dflt) \
  capnp_list_get_u64_inline((list), (index), (dflt))
#define capnp_list_get_f32(list, index, dflt) \
  capnp_list_get_f32_inline((list), (index), (dflt))
#define capnp_list_get_f64(list, index, dflt) \
  capnp_list_get_f64_inline((list), (index), (dflt))
#define capnp_list_get_bool(list, index, dflt) \
  capnp_list_get_bool_inline((list), (index), (dflt))
#define capnp_get_u8(s, byte_offset, dflt) \
  capnp_get_u8_inline((s), (byte_offset), (dflt))
#define capnp_get_u16(s, byte_offset, dflt) \
  capnp_get_u16_inline((s), (byte_offset), (dflt))
#define capnp_get_u32(s, byte_offset, dflt) \
  capnp_get_u32_inline((s), (byte_offset), (dflt))
#define capnp_get_u64(s, byte_offset, dflt) \
  capnp_get_u64_inline((s), (byte_offset), (dflt))
#define capnp_get_f32(s, byte_offset, dflt) \
  capnp_get_f32_inline((s), (byte_offset), (dflt))
#define capnp_get_f64(s, byte_offset, dflt) \
  capnp_get_f64_inline((s), (byte_offset), (dflt))
#define capnp_get_bool(s, bit_offset, dflt) \
  capnp_get_bool_inline((s), (bit_offset), (dflt))
#define capnp_list_get_struct(list, index, out) \
  capnp_list_get_struct_inline((list), (index), (out))
#define capnp_list_getp(list, index, out) \
  capnp_list_getp_inline((list), (index), (out))
#endif

/*
 * Serialize stream-framed message currently viewed/owned by m into malloc
 * buffer (deep copy of all segments into a single-segment frame when nsegs==1;
 * multi-segment frames preserved).
 */
CAPNP_JANET_EXPORT int capnp_message_copy_flat(const capnp_message_t *m, uint8_t **out,
                            size_t *out_len);

#endif /* CAPNP_JANET_MESSAGE_H */
