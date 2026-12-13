#include "capnp_internal.h"

#include <stddef.h>
#include <stdint.h>

static void fill_null_elem(const capnp_ptr_t *list, capnp_ptr_t *out) {
  out->msg = list->msg;
  out->seg = list->seg;
  out->word = list->word;
  out->kind = CAPNP_PK_NULL;
  out->dwords = 0;
  out->pwords = 0;
  out->esize = 0;
  out->count = 0;
  out->step_words = 0;
  out->body_byte = 0;
  out->data_bits = 0;
  out->depth_left = list->depth_left;
}

/* getPointerElement, then one follow through the exported readers.
 * Text and Data bump a zero nesting limit so the bytes still land.
 * A composite element keeps the list's nesting, then pointer 0.
 * A composite element with no pointer section is a null object. */
static inline int read_elem_ptr(const capnp_ptr_t *list, uint32_t index, int blob,
                         capnp_ptr_t *out) {
  capnp_ptr_t holder;
  int rc;

  if (!list || !out || list->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  if (list->esize == CAPNP_SZ_PTR) {
    holder = *list;
    if (blob && holder.depth_left < 1)
      holder.depth_left = 1;
    return capnp_list_getp(&holder, index, out);
  }
  if (list->esize != CAPNP_SZ_COMPOSITE)
    return CAPNP_ERR_KIND;
  rc = capnp_composite_elem(list, index, &holder);
  if (rc)
    return rc;
  if (holder.pwords == 0) {
    fill_null_elem(list, out);
    return CAPNP_OK;
  }
  if (blob && holder.depth_left < 1)
    holder.depth_left = 1;
  return capnp_getp(&holder, 0, out);
}

int capnp_list_get_elem_data(const capnp_ptr_t *list, uint32_t index,
                             const uint8_t **out, size_t *len) {
  capnp_ptr_t elem;
  int rc = read_elem_ptr(list, index, 1, &elem);
  if (rc)
    return rc;
  if (elem.kind == CAPNP_PK_NULL) {
    if (out)
      *out = NULL;
    if (len)
      *len = 0;
    return CAPNP_OK;
  }
  if (elem.kind != CAPNP_PK_LIST || elem.esize != CAPNP_SZ_BYTE)
    return CAPNP_ERR_KIND;
  if (out)
    *out = elem.msg->segs[elem.seg].data + elem.word * CAPNP_WORD_BYTES;
  if (len)
    *len = elem.count;
  return CAPNP_OK;
}

int capnp_list_follow_elem(const capnp_ptr_t *list, uint32_t index,
                           capnp_ptr_t *out) {
  /* List, AnyPointer, and the pointer inside a composite upgrade.
   * One follow at the list's nestingLimit. */
  return read_elem_ptr(list, index, 0, out);
}
