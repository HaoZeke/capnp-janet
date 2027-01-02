#include "capnp_internal.h"

#include <capnp-janet/capnp_view.h>

#include <stdint.h>
#include <string.h>

static int view_seg_live(const capnp_message_t *m, uint32_t seg,
                         const uint8_t *data, size_t words, uint64_t ready) {
  const capnp_segment_t *s;
  if (!m || m->ready != ready || seg >= m->nsegs)
    return 0;
  s = m->segs + seg;
  return s->data == data && s->words == words;
}

/* Bytes from the list start to the end of its last element. 0 elements
 * span 0 bytes. Returns 0 when that count does not fit in size_t. */
static int list_span(uint32_t count, size_t stride, size_t elem_bytes,
                     size_t *out) {
  size_t last;
  if (count == 0) {
    *out = 0;
    return 1;
  }
  if (stride != 0 && (size_t)(count - 1u) > SIZE_MAX / stride)
    return 0;
  last = (size_t)(count - 1u) * stride;
  if (elem_bytes > SIZE_MAX - last)
    return 0;
  *out = last + elem_bytes;
  return 1;
}

int capnp_struct_list_view_open(const capnp_ptr_t *list_in,
                                capnp_struct_list_view_t *v) {
  const capnp_message_t *m;
  const capnp_segment_t *s;
  capnp_ptr_t list_copy;
  const capnp_ptr_t *list = &list_copy;
  size_t seg_bytes, base, stride = 0, elem_bytes = 0, span;
  uint32_t data_bits = 0;
  int bit_list = 0;

  if (list_in && list_in->msg == &capnp_poison_msg)
    capnp_poison_read = 1;
  if (!v)
    return CAPNP_ERR_ARG;
  /* list_in may point at v->list. */
  if (list_in)
    list_copy = *list_in;
  memset(v, 0, sizeof(*v));
  if (!list_in || list->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  m = list->msg;
  if (!m || list->seg >= m->nsegs || !m->segs[list->seg].data)
    return CAPNP_ERR_BOUNDS;
  s = m->segs + list->seg;
  if (s->words > SIZE_MAX / CAPNP_WORD_BYTES ||
      list->word > s->words)
    return CAPNP_ERR_BOUNDS;
  seg_bytes = s->words * CAPNP_WORD_BYTES;
  base = list->word * CAPNP_WORD_BYTES;

  switch (list->esize) {
  case CAPNP_SZ_VOID:
    break;
  case CAPNP_SZ_BIT:
    bit_list = 1;
    data_bits = 1;
    break;
  case CAPNP_SZ_BYTE:
  case CAPNP_SZ_TWO:
  case CAPNP_SZ_FOUR:
  case CAPNP_SZ_EIGHT:
    stride = (size_t)1u << (list->esize - CAPNP_SZ_BYTE);
    elem_bytes = stride;
    data_bits = (uint32_t)stride * 8u;
    break;
  case CAPNP_SZ_PTR:
    stride = CAPNP_WORD_BYTES;
    elem_bytes = CAPNP_WORD_BYTES;
    break;
  case CAPNP_SZ_COMPOSITE:
    if (list->step_words > SIZE_MAX / CAPNP_WORD_BYTES)
      return CAPNP_ERR_BOUNDS;
    stride = list->step_words * CAPNP_WORD_BYTES;
    elem_bytes = ((size_t)list->dwords + list->pwords) * CAPNP_WORD_BYTES;
    if (elem_bytes < stride)
      elem_bytes = stride;
    data_bits = (uint32_t)list->dwords * 64u;
    break;
  default:
    return CAPNP_ERR_KIND;
  }
  if (bit_list)
    span = (size_t)(list->count / 8u) + (list->count % 8u != 0);
  else if (!list_span(list->count, stride, elem_bytes, &span))
    return CAPNP_ERR_BOUNDS;
  if (span > seg_bytes - base)
    return CAPNP_ERR_BOUNDS;
  if (list->count > 0 && list->depth_left <= 0)
    return capnp_nest_struct_fail(list);

  v->list = *list;
  v->data = s->data;
  v->seg_words = s->words;
  v->ready = m->ready;
  v->elem0 = s->data + base;
  v->stride = stride;
  v->count = list->count;
  v->data_bits = data_bits;
  v->bit_list = bit_list;
  return CAPNP_OK;
}

uint32_t capnp_struct_list_view_len(const capnp_struct_list_view_t *v) {
  return v ? v->count : 0;
}

int capnp_struct_list_view_live(const capnp_struct_list_view_t *v) {
  return v && v->data &&
         view_seg_live(v->list.msg, v->list.seg, v->data, v->seg_words,
                       v->ready);
}

int capnp_struct_list_view_get(const capnp_struct_list_view_t *v,
                               uint32_t index, capnp_ptr_t *out) {
  if (!out || !capnp_struct_list_view_live(v))
    return CAPNP_ERR_ARG;
  if (index >= v->count)
    return CAPNP_ERR_BOUNDS;
  return capnp_list_get_struct(&v->list, index, out);
}

uint8_t capnp_struct_list_view_get_u8(const capnp_struct_list_view_t *v,
                                      uint32_t index, uint32_t byte_offset,
                                      uint8_t dflt) {
  return capnp_struct_list_view_get_u8_inline(v, index, byte_offset, dflt);
}

uint16_t capnp_struct_list_view_get_u16(const capnp_struct_list_view_t *v,
                                        uint32_t index, uint32_t byte_offset,
                                        uint16_t dflt) {
  return capnp_struct_list_view_get_u16_inline(v, index, byte_offset, dflt);
}

uint32_t capnp_struct_list_view_get_u32(const capnp_struct_list_view_t *v,
                                        uint32_t index, uint32_t byte_offset,
                                        uint32_t dflt) {
  return capnp_struct_list_view_get_u32_inline(v, index, byte_offset, dflt);
}

uint64_t capnp_struct_list_view_get_u64(const capnp_struct_list_view_t *v,
                                        uint32_t index, uint32_t byte_offset,
                                        uint64_t dflt) {
  return capnp_struct_list_view_get_u64_inline(v, index, byte_offset, dflt);
}

float capnp_struct_list_view_get_f32(const capnp_struct_list_view_t *v,
                                     uint32_t index, uint32_t byte_offset,
                                     float dflt) {
  return capnp_struct_list_view_get_f32_inline(v, index, byte_offset, dflt);
}

double capnp_struct_list_view_get_f64(const capnp_struct_list_view_t *v,
                                      uint32_t index, uint32_t byte_offset,
                                      double dflt) {
  return capnp_struct_list_view_get_f64_inline(v, index, byte_offset, dflt);
}

int capnp_struct_list_view_get_bool(const capnp_struct_list_view_t *v,
                                    uint32_t index, uint32_t bit_offset,
                                    int dflt) {
  return capnp_struct_list_view_get_bool_inline(v, index, bit_offset, dflt);
}
