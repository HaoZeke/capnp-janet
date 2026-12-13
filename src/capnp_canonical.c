/* SPDX-License-Identifier: MIT */
/*
 * Canonical rewrite. See encoding.html#canonicalization.
 */
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_copy.h>
#include <capnp-janet/capnp_pointer.h>

#include "capnp_internal.h"

#include <stdlib.h>
#include <string.h>

static uint8_t *wptr(capnp_builder_t *b, uint32_t seg, size_t word) {
  return b->segs[seg].data + word * CAPNP_WORD_BYTES;
}

/* Always allocate in last segment, growing it (force_single semantics). */
static int alloc_local(capnp_builder_t *b, size_t n, uint32_t *out_seg,
                       size_t *out_word) {
  capnp_bseg_t *last;
  size_t need;
  if (n == 0) {
    *out_seg = b->nsegs - 1;
    *out_word = b->segs[b->nsegs - 1].words;
    return CAPNP_OK;
  }
  if (b->nsegs == 0)
    return CAPNP_ERR_ARG;
  last = &b->segs[b->nsegs - 1];
  if (n > CAPNP_BUILDER_MAX_SEGMENT_WORDS ||
      n > SIZE_MAX - last->words)
    return CAPNP_ERR_ALLOC;
  need = last->words + n;
  if (need > last->cap) {
    size_t ncap = last->cap ? last->cap * 2 : 16;
    uint8_t *p;
    while (ncap < need) {
      if (ncap > CAPNP_BUILDER_MAX_SEGMENT_WORDS / 2u) {
        ncap = CAPNP_BUILDER_MAX_SEGMENT_WORDS;
        break;
      }
      ncap *= 2;
    }
    if (ncap < need)
      return CAPNP_ERR_ALLOC;
    p = (uint8_t *)realloc(last->data, ncap * CAPNP_WORD_BYTES);
    if (!p)
      return CAPNP_ERR_ALLOC;
    if (ncap > last->cap)
      memset(p + last->cap * CAPNP_WORD_BYTES, 0,
             (ncap - last->cap) * CAPNP_WORD_BYTES);
    last->data = p;
    last->cap = ncap;
  }
  *out_seg = b->nsegs - 1;
  *out_word = last->words;
  last->words += n;
  return CAPNP_OK;
}

/* Set by capnp_canonicalize_recover: corrupt pointers copy as null and
 * set *canon_soft, and pointer sections truncate by raw word. */
static _Thread_local int *canon_soft;

/* A reader error met while copying. Under recovery the slot is left null
 * and the copy goes on, except for a segment that is not there. */
static int copy_failed(int rc) {
  if (!canon_soft || rc == CAPNP_ERR_IO)
    return rc ? rc : CAPNP_ERR_KIND;
  *canon_soft = 1;
  return CAPNP_OK;
}

static uint64_t raw_ptr_word(const capnp_ptr_t *p, int k) {
  return capnp_load_le64(p->msg->segs[p->seg].data +
                         (p->word + (size_t)p->dwords + (size_t)k) *
                             CAPNP_WORD_BYTES);
}

/* setRoot keeps each struct's full size. Canonical form truncates it. */
static _Thread_local int copy_keep_size;

static int trimmed_dwords(const capnp_ptr_t *p) {
  int nd = p->dwords;
  if (copy_keep_size)
    return nd;
  while (nd > 0) {
    if (capnp_get_u64(p, (uint32_t)(nd - 1) * 8, 0) != 0)
      break;
    nd--;
  }
  return nd;
}

static int trimmed_pwords(const capnp_ptr_t *p) {
  int np = p->pwords;
  if (copy_keep_size)
    return np;
  if (canon_soft) {
    while (np > 0 && raw_ptr_word(p, np - 1) == 0)
      np--;
    return np;
  }
  {
    /* The copy reads each pointer it keeps; looking at the trailing ones
     * to trim them is not a read the limiter counts. */
    capnp_message_t *m = p->msg;
    uint64_t left = m->traversal_left;
    m->traversal_left = UINT64_MAX / 2;
    while (np > 0) {
      capnp_ptr_t q;
      if (capnp_getp(p, (uint16_t)(np - 1), &q) != CAPNP_OK)
        break;
      if (q.kind != CAPNP_PK_NULL)
        break;
      np--;
    }
    m->traversal_left = left;
  }
  return np;
}

static void composite_trim(const capnp_ptr_t *list, int *nd, int *np) {
  uint32_t i;
  if (copy_keep_size) {
    *nd = list->dwords;
    *np = list->pwords;
    return;
  }
  *nd = 0;
  *np = 0;
  for (i = 0; i < list->count; i++) {
    capnp_ptr_t el;
    int td, tp;
    if (capnp_list_getp(list, i, &el) != CAPNP_OK)
      continue;
    td = trimmed_dwords(&el);
    tp = trimmed_pwords(&el);
    if (td > *nd)
      *nd = td;
    if (tp > *np)
      *np = tp;
  }
}

int capnp_copy_ptr_to_word(capnp_builder_t *b, uint32_t slot_seg,
                           size_t slot_word, const capnp_ptr_t *src, int depth);

static int write_struct_body_data(capnp_builder_t *b, uint32_t seg, size_t body,
                                  int nd, const capnp_ptr_t *src) {
  int i;
  for (i = 0; i < nd; i++) {
    uint64_t w = 0;
    if (i < src->dwords)
      w = capnp_get_u64(src, (uint32_t)i * 8, 0);
    capnp_store_le64(wptr(b, seg, body + (size_t)i), w);
  }
  return CAPNP_OK;
}

static int write_list_to_slot(capnp_builder_t *b, uint32_t slot_seg,
                              size_t slot_word, const capnp_ptr_t *list,
                              int depth) {
  uint32_t n = list->count;
  int esize = list->esize;

  if (esize == CAPNP_SZ_COMPOSITE) {
    int nd, np;
    size_t first, tag_word, step, content;
    uint32_t tag_seg, i;
    int32_t off;
    uint64_t lw, tag;
    composite_trim(list, &nd, &np);
    step = (size_t)nd + (size_t)np;
    content = (size_t)n * step;
    if (alloc_local(b, 1 + content, &tag_seg, &tag_word))
      return CAPNP_ERR_ALLOC;
    tag = capnp_wp_make_struct((int32_t)n, (uint16_t)nd, (uint16_t)np);
    capnp_store_le64(wptr(b, tag_seg, tag_word), tag);
    off = (int32_t)((int64_t)tag_word - (int64_t)slot_word - 1);
    lw = capnp_wp_make_list(off, CAPNP_SZ_COMPOSITE, (uint32_t)content);
    if (slot_seg == tag_seg) {
      capnp_store_le64(wptr(b, slot_seg, slot_word), lw);
    } else {
      size_t pad;
      uint32_t pad_seg;
      if (alloc_local(b, 1, &pad_seg, &pad))
        return CAPNP_ERR_ALLOC;
      capnp_store_le64(wptr(b, pad_seg, pad),
                       capnp_wp_make_list((int32_t)((int64_t)tag_word -
                                                     (int64_t)pad - 1),
                                          CAPNP_SZ_COMPOSITE,
                                          (uint32_t)content));
      capnp_store_le64(wptr(b, slot_seg, slot_word),
                       capnp_wp_make_far(0, (uint32_t)pad, pad_seg));
    }
    first = tag_word + 1;
    for (i = 0; i < n; i++) {
      capnp_ptr_t el;
      int k;
      if (capnp_list_getp(list, i, &el) != CAPNP_OK)
        return CAPNP_ERR_KIND;
      write_struct_body_data(b, tag_seg, first + i * step, nd, &el);
      for (k = 0; k < np; k++) {
        size_t cslot = first + i * step + (size_t)nd + (size_t)k;
        capnp_ptr_t child;
        if (k < el.pwords) {
          int rc = capnp_getp(&el, (uint16_t)k, &child);
          if (rc != CAPNP_OK) {
            capnp_store_le64(wptr(b, tag_seg, cslot), 0);
            if ((rc = copy_failed(rc)) != CAPNP_OK)
              return rc;
            continue;
          }
          if ((rc = capnp_copy_ptr_to_word(b, tag_seg, cslot, &child,
                                           depth + 1)) != CAPNP_OK)
            return rc;
        } else {
          capnp_store_le64(wptr(b, tag_seg, cslot), 0);
        }
      }
    }
    return CAPNP_OK;
  }

  if (esize == CAPNP_SZ_PTR) {
    size_t list_start;
    uint32_t list_seg, i;
    int32_t off;
    uint64_t lw;
    if (alloc_local(b, n, &list_seg, &list_start))
      return CAPNP_ERR_ALLOC;
    off = (int32_t)((int64_t)list_start - (int64_t)slot_word - 1);
    lw = capnp_wp_make_list(off, CAPNP_SZ_PTR, n);
    if (slot_seg == list_seg) {
      capnp_store_le64(wptr(b, slot_seg, slot_word), lw);
    } else {
      size_t pad;
      uint32_t pad_seg;
      if (alloc_local(b, 1, &pad_seg, &pad))
        return CAPNP_ERR_ALLOC;
      capnp_store_le64(wptr(b, pad_seg, pad),
                       capnp_wp_make_list((int32_t)((int64_t)list_start -
                                                     (int64_t)pad - 1),
                                          CAPNP_SZ_PTR, n));
      capnp_store_le64(wptr(b, slot_seg, slot_word),
                       capnp_wp_make_far(0, (uint32_t)pad, pad_seg));
    }
    for (i = 0; i < n; i++) {
      capnp_ptr_t el;
      int rc = capnp_list_getp(list, i, &el);
      if (rc != CAPNP_OK) {
        capnp_store_le64(wptr(b, list_seg, list_start + i), 0);
        if ((rc = copy_failed(rc)) != CAPNP_OK)
          return rc;
        continue;
      }
      rc = capnp_copy_ptr_to_word(b, list_seg, list_start + i, &el,
                                      depth + 1);
      if (rc != CAPNP_OK)
        return rc;
    }
    return CAPNP_OK;
  }

  {
    size_t bits = 0, nbytes, nwords, start;
    uint32_t start_seg;
    int32_t off;
    uint64_t lw;
    const uint8_t *srcb;
    switch (esize) {
    case CAPNP_SZ_VOID: bits = 0; break;
    case CAPNP_SZ_BIT: bits = n; break;
    case CAPNP_SZ_BYTE: bits = (size_t)n * 8; break;
    case CAPNP_SZ_TWO: bits = (size_t)n * 16; break;
    case CAPNP_SZ_FOUR: bits = (size_t)n * 32; break;
    case CAPNP_SZ_EIGHT: bits = (size_t)n * 64; break;
    default: return CAPNP_ERR_KIND;
    }
    nbytes = (bits + 7) / 8;
    nwords = (nbytes + 7) / 8;
    if (alloc_local(b, nwords, &start_seg, &start))
      return CAPNP_ERR_ALLOC;
    if (nwords) {
      memset(wptr(b, start_seg, start), 0, nwords * CAPNP_WORD_BYTES);
      srcb = list->msg->segs[list->seg].data + list->word * CAPNP_WORD_BYTES;
      if (nbytes)
        memcpy(wptr(b, start_seg, start), srcb, nbytes);
      if (esize == CAPNP_SZ_BIT && n % 8u)
        wptr(b, start_seg, start)[nbytes - 1] &=
            (uint8_t)((1u << (n % 8u)) - 1u);
    }
    off = (int32_t)((int64_t)start - (int64_t)slot_word - 1);
    lw = capnp_wp_make_list(off, esize, n);
    if (slot_seg == start_seg) {
      capnp_store_le64(wptr(b, slot_seg, slot_word), lw);
    } else {
      size_t pad;
      uint32_t pad_seg;
      if (alloc_local(b, 1, &pad_seg, &pad))
        return CAPNP_ERR_ALLOC;
      capnp_store_le64(wptr(b, pad_seg, pad),
                       capnp_wp_make_list((int32_t)((int64_t)start -
                                                     (int64_t)pad - 1),
                                          esize, n));
      capnp_store_le64(wptr(b, slot_seg, slot_word),
                       capnp_wp_make_far(0, (uint32_t)pad, pad_seg));
    }
    return CAPNP_OK;
  }
}

int capnp_copy_ptr_to_word(capnp_builder_t *b, uint32_t slot_seg,
                           size_t slot_word, const capnp_ptr_t *src, int depth) {
  /* The reader's depth_left already bounds recursion, as the message's
   * nesting limit bounds a C++ copy. */
  if (!src || src->kind == CAPNP_PK_NULL) {
    capnp_store_le64(wptr(b, slot_seg, slot_word), 0);
    return CAPNP_OK;
  }
  if (src->kind == CAPNP_PK_CAP) {
    capnp_store_le64(wptr(b, slot_seg, slot_word), 0);
    return copy_failed(CAPNP_ERR_KIND);
  }
  if (src->kind == CAPNP_PK_LIST)
    return write_list_to_slot(b, slot_seg, slot_word, src, depth);
  if (src->kind == CAPNP_PK_STRUCT) {
    int nd = trimmed_dwords(src);
    int np = trimmed_pwords(src);
    size_t body;
    uint32_t body_seg;
    int32_t off;
    uint64_t w;
    int k;
    if (nd == 0 && np == 0) {
      w = capnp_wp_make_struct(-1, 0, 0);
      capnp_store_le64(wptr(b, slot_seg, slot_word), w);
      return CAPNP_OK;
    }
    if (alloc_local(b, (size_t)nd + (size_t)np, &body_seg, &body))
      return CAPNP_ERR_ALLOC;
    off = (int32_t)((int64_t)body - (int64_t)slot_word - 1);
    w = capnp_wp_make_struct(off, (uint16_t)nd, (uint16_t)np);
    if (slot_seg == body_seg) {
      capnp_store_le64(wptr(b, slot_seg, slot_word), w);
    } else {
      size_t pad;
      uint32_t pad_seg;
      if (alloc_local(b, 1, &pad_seg, &pad))
        return CAPNP_ERR_ALLOC;
      capnp_store_le64(wptr(b, pad_seg, pad),
                       capnp_wp_make_struct((int32_t)((int64_t)body -
                                                       (int64_t)pad - 1),
                                            (uint16_t)nd, (uint16_t)np));
      capnp_store_le64(wptr(b, slot_seg, slot_word),
                       capnp_wp_make_far(0, (uint32_t)pad, pad_seg));
    }
    write_struct_body_data(b, body_seg, body, nd, src);
    for (k = 0; k < np; k++) {
      capnp_ptr_t child;
      size_t cslot = body + (size_t)nd + (size_t)k;
      if (k < src->pwords) {
        int rc = capnp_getp(src, (uint16_t)k, &child);
        if (rc != CAPNP_OK) {
          capnp_store_le64(wptr(b, body_seg, cslot), 0);
          if ((rc = copy_failed(rc)) != CAPNP_OK)
            return rc;
          continue;
        }
        if ((rc = capnp_copy_ptr_to_word(b, body_seg, cslot, &child,
                                         depth + 1)) != CAPNP_OK)
          return rc;
      } else {
        capnp_store_le64(wptr(b, body_seg, cslot), 0);
      }
    }
    return CAPNP_OK;
  }
  return CAPNP_ERR_KIND;
}

static int canonicalize_root(const capnp_ptr_t *root, uint8_t **out,
                             size_t *out_len) {
  capnp_builder_t b;
  size_t root_word, nbytes;
  uint32_t root_seg;
  uint8_t *buf;

  capnp_builder_init_sized(&b, CAPNP_BUILDER_DEFAULT_FIRST_WORDS);
  b.force_single = 1;
  if (alloc_local(&b, 1, &root_seg, &root_word)) {
    capnp_builder_free(&b);
    return CAPNP_ERR_ALLOC;
  }
  if (root->kind == CAPNP_PK_NULL) {
    capnp_store_le64(wptr(&b, root_seg, root_word),
                     capnp_wp_make_struct(-1, 0, 0));
  } else {
    int rc = capnp_copy_ptr_to_word(&b, root_seg, root_word, root, 0);
    if (rc) {
      capnp_builder_free(&b);
      return rc;
    }
  }
  nbytes = b.segs[0].words * CAPNP_WORD_BYTES;
  buf = (uint8_t *)malloc(nbytes ? nbytes : 1);
  if (!buf) {
    capnp_builder_free(&b);
    return CAPNP_ERR_ALLOC;
  }
  if (nbytes)
    memcpy(buf, b.segs[0].data, nbytes);
  capnp_builder_free(&b);
  *out = buf;
  *out_len = nbytes;
  return CAPNP_OK;
}

int capnp_canonicalize(const capnp_message_t *m, uint8_t **out,
                       size_t *out_len) {
  capnp_ptr_t root;
  capnp_message_t mut = {0};

  if (!m || !out || !out_len)
    return CAPNP_ERR_ARG;
  *out = NULL;
  *out_len = 0;

  mut = *m;
  mut.owned = NULL;
  /* A copy is a view. Leaving the magic set would make a later free
   * of this stack slot release the source message. */
  mut.ready = 0;
  {
    int rc = capnp_root(&mut, &root);
    if (rc)
      return rc;
    /* AnyStruct::canonicalize calls totalSize before setStruct. A list
     * root is MessageBuilder::setRoot of an AnyPointer, which does not
     * take that path. */
    if (root.kind == CAPNP_PK_STRUCT) {
      rc = capnp_canon_account(&root);
      if (rc)
        return rc;
    }
  }
  return canonicalize_root(&root, out, out_len);
}

int capnp_canonicalize_recover(const capnp_ptr_t *root, uint8_t **out,
                               size_t *out_len, int *soft) {
  int rc;
  if (!root || !out || !out_len || !soft ||
      (root->kind != CAPNP_PK_NULL && root->kind != CAPNP_PK_STRUCT))
    return CAPNP_ERR_ARG;
  *out = NULL;
  *out_len = 0;
  canon_soft = soft;
  rc = canonicalize_root(root, out, out_len);
  canon_soft = NULL;
  return rc;
}

/* Flat message from copying the root the way a builder setRoot does:
 * reachable objects only, each struct at its full size. */
int capnp_message_set_root_flat(const capnp_message_t *m, uint8_t **out,
                                size_t *out_len) {
  uint8_t *raw = NULL;
  size_t raw_len = 0;
  uint8_t *buf;
  size_t total;
  capnp_ptr_t root;
  capnp_message_t mut;
  int rc;

  if (!m || !out || !out_len)
    return CAPNP_ERR_ARG;
  *out = NULL;
  *out_len = 0;
  mut = *m;
  mut.owned = NULL;
  mut.ready = 0;
  rc = capnp_root(&mut, &root);
  if (rc)
    return rc;
  copy_keep_size = 1;
  rc = canonicalize_root(&root, &raw, &raw_len);
  copy_keep_size = 0;
  if (rc)
    return rc;
  total = 8 + raw_len;
  buf = (uint8_t *)malloc(total ? total : 1);
  if (!buf) {
    free(raw);
    return CAPNP_ERR_ALLOC;
  }
  capnp_store_le32(buf, 0);
  capnp_store_le32(buf + 4, (uint32_t)(raw_len / CAPNP_WORD_BYTES));
  if (raw_len)
    memcpy(buf + 8, raw, raw_len);
  free(raw);
  *out = buf;
  *out_len = total;
  return CAPNP_OK;
}

int capnp_canonicalize_framed(const capnp_message_t *m, uint8_t **out,
                              size_t *out_len) {
  uint8_t *raw = NULL;
  size_t raw_len = 0;
  uint8_t *buf;
  size_t total;
  int rc = capnp_canonicalize(m, &raw, &raw_len);
  if (rc)
    return rc;
  total = 8 + raw_len;
  buf = (uint8_t *)malloc(total ? total : 1);
  if (!buf) {
    free(raw);
    return CAPNP_ERR_ALLOC;
  }
  capnp_store_le32(buf, 0);
  capnp_store_le32(buf + 4, (uint32_t)(raw_len / CAPNP_WORD_BYTES));
  if (raw_len)
    memcpy(buf + 8, raw, raw_len);
  free(raw);
  *out = buf;
  *out_len = total;
  return CAPNP_OK;
}
