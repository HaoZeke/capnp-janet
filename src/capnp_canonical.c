/* SPDX-License-Identifier: MIT */
/*
 * Canonical rewrite. See encoding.html#canonicalization.
 */
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_copy.h>
#include <capnp-janet/capnp_pointer.h>

#include "capnp_internal.h"

#include <stdint.h>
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
  /* A corrupt pointer becomes null. A nesting failure is the same throw
   * copyPointer and totalSize make, so it is not rewritten. */
  if (!canon_soft || rc == CAPNP_ERR_IO || rc == CAPNP_ERR_DEPTH)
    return rc ? rc : CAPNP_ERR_KIND;
  *canon_soft = 1;
  return CAPNP_OK;
}

/* 1 when pointer `k` of `p` is a word inside the segment. */
#define ptr_word_fits(p, k)                                                    \
  __extension__({                                                              \
    const capnp_ptr_t *_fp = (p);                                              \
    int _fk = (k);                                                             \
    int _fok = 0;                                                              \
    if (_fp && _fp->msg && _fk >= 0 && _fp->seg < _fp->msg->nsegs &&           \
        (size_t)_fp->dwords <= SIZE_MAX - _fp->word &&                         \
        (size_t)_fk <= SIZE_MAX - (_fp->word + (size_t)_fp->dwords)) {         \
      size_t _fword = _fp->word + (size_t)_fp->dwords + (size_t)_fk;           \
      _fok = _fword < _fp->msg->segs[_fp->seg].words;                          \
    }                                                                          \
    _fok;                                                                      \
  })

/* The load happens only after ptr_word_fits. A word outside the
 * segment reads as zero so a trim does not walk off the allocation. */
#define raw_ptr_word(p, k)                                                     \
  __extension__({                                                              \
    const capnp_ptr_t *_rp = (p);                                              \
    int _rk = (k);                                                             \
    uint64_t _rw = 0;                                                          \
    if (ptr_word_fits(_rp, _rk)) {                                             \
      size_t _rword = _rp->word + (size_t)_rp->dwords + (size_t)_rk;           \
      _rw = capnp_load_le64(_rp->msg->segs[_rp->seg].data +                    \
                            _rword * CAPNP_WORD_BYTES);                        \
    }                                                                          \
    _rw;                                                                       \
  })

/* setRoot keeps each struct's full size. Canonical form truncates it. */
static _Thread_local int copy_keep_size;

/* 1, 8, 16, or 32 bits. A full word still uses capnp_get_u64.
 * A 1-bit section is capnp_get_bool at offset 0. Wider short sections
 * are capnp_get_u8, which already rejects a byte past the segment. */
static inline int short_section(const capnp_ptr_t *p) {
  return p->data_bits != 0 && p->data_bits < 64;
}

/* Word count of a short section. A 1-bit section is that bit alone:
 * canonical form drops a zero bit, and either copy writes 0 or 1.
 * Other widths copy that many bytes. Canonical form then drops
 * trailing zero bytes. A non-canonical copy keeps the rounded size,
 * including a zero word. */
static inline int short_data_words(const capnp_ptr_t *p) {
  uint32_t bits = p->data_bits;
  uint32_t nbytes, i;
  if (copy_keep_size) {
    if (bits == 1)
      return 1;
    nbytes = bits / 8u;
    return nbytes ? (int)((nbytes + 7u) / 8u) : 0;
  }
  if (bits == 1)
    return capnp_get_bool(p, 0, 0) ? 1 : 0;
  nbytes = bits / 8u;
  for (i = nbytes; i > 0; i--) {
    if (capnp_get_u8(p, i - 1, 0) != 0)
      return (int)((i + 7u) / 8u);
  }
  return 0;
}

static inline int trimmed_dwords(const capnp_ptr_t *p) {
  int nd;
  if (short_section(p))
    return short_data_words(p);
  nd = p->dwords;
  if (copy_keep_size)
    return nd;
  while (nd > 0) {
    if (capnp_get_u64(p, (uint32_t)(nd - 1) * 8, 0) != 0)
      break;
    nd--;
  }
  return nd;
}

static inline int trimmed_pwords(const capnp_ptr_t *p) {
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


/* 1 when a composite element's pointer words sit in the segment.
 * An element with no pointer section always fits. Nothing is read. */
static int composite_ptrs_fit(const capnp_ptr_t *list, uint32_t index) {
  size_t nwords, step, delta, start, ptr_at, pwords;

  if (!list->msg || list->seg >= list->msg->nsegs)
    return 0;
  nwords = list->msg->segs[list->seg].words;
  step = list->step_words;
  if (step != 0 && (size_t)index > SIZE_MAX / step)
    return 0;
  delta = (size_t)index * step;
  if (list->word > SIZE_MAX - delta)
    return 0;
  start = list->word + delta;
  pwords = list->pwords;
  if (pwords == 0)
    return 1;
  if ((size_t)list->dwords > SIZE_MAX - start)
    return 0;
  ptr_at = start + (size_t)list->dwords;
  if (ptr_at > nwords || pwords > nwords - ptr_at)
    return 0;
  return 1;
}

static void fill_composite_at(const capnp_ptr_t *list, size_t delta,
                              int depth, capnp_ptr_t *out) {
  out->msg = list->msg;
  out->seg = list->seg;
  out->word = list->word + delta;
  out->kind = CAPNP_PK_STRUCT;
  out->dwords = list->dwords;
  out->pwords = list->pwords;
  out->esize = 0;
  out->count = 0;
  out->step_words = 0;
  out->body_byte = 0;
  out->data_bits = 0;
  out->depth_left = depth;
}

/* Composite capnp_list_getp past the end, and the in-range nesting
 * failure. Past the end, a pointer word outside the segment is BOUNDS
 * before nesting. In range the caller fills the struct when nesting
 * remains, including when that pointer word sits past the segment. */
int capnp_list_get_composite(const capnp_ptr_t *list, uint32_t index,
                             capnp_ptr_t *out) {
  size_t delta;
  int depth;

  if (!list || !out || list->kind != CAPNP_PK_LIST ||
      list->esize != CAPNP_SZ_COMPOSITE)
    return CAPNP_ERR_KIND;
  if (index >= list->count) {
    if (!composite_ptrs_fit(list, index))
      return CAPNP_ERR_BOUNDS;
    if (list->depth_left <= 0)
      return nest_struct_fail(list);
    depth = list->depth_left - 1;
    delta = (size_t)index * list->step_words;
    fill_composite_at(list, delta, depth, out);
    return CAPNP_OK;
  }
  /* In range the reader fills the element. The only in-range caller
   * is the nesting failure. */
  capnp_load_set(list->msg, CAPNP_FAULT_DEPTH, 0, 0, 0);
  return CAPNP_ERR_DEPTH;
}

/* Composite element at the list's own nesting. The copy and the trim
 * both call this, so the body sits in this file with them. */
int capnp_composite_elem(const capnp_ptr_t *list, uint32_t index,
                         capnp_ptr_t *out) {
  size_t delta;
  if (!list || !out || list->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  if (index >= list->count)
    return CAPNP_ERR_BOUNDS;
  if (list->step_words != 0 && (size_t)index > SIZE_MAX / list->step_words)
    return CAPNP_ERR_BOUNDS;
  delta = (size_t)index * list->step_words;
  if (list->word > SIZE_MAX - delta)
    return CAPNP_ERR_BOUNDS;
  out->msg = list->msg;
  out->seg = list->seg;
  out->word = list->word + delta;
  out->kind = CAPNP_PK_STRUCT;
  out->dwords = list->dwords;
  out->pwords = list->pwords;
  out->esize = 0;
  out->count = 0;
  out->step_words = 0;
  out->body_byte = 0;
  out->data_bits = 0;
  out->depth_left = list->depth_left;
  return CAPNP_OK;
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
    if (capnp_composite_elem(list, i, &el) != CAPNP_OK)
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

static int write_short_data(capnp_builder_t *b, uint32_t seg, size_t body,
                            int nd, const capnp_ptr_t *src) {
  uint8_t *dest;
  uint32_t bits, n, i;
  if (nd <= 0)
    return CAPNP_OK;
  dest = wptr(b, seg, body);
  memset(dest, 0, (size_t)nd * CAPNP_WORD_BYTES);
  bits = src->data_bits;
  if (bits == 1) {
    if (capnp_get_bool(src, 0, 0))
      dest[0] = 1;
    return CAPNP_OK;
  }
  n = bits / 8u;
  if (n > (uint32_t)nd * 8u)
    n = (uint32_t)nd * 8u;
  for (i = 0; i < n; i++)
    dest[i] = capnp_get_u8(src, i, 0);
  return CAPNP_OK;
}

static int write_struct_body_data(capnp_builder_t *b, uint32_t seg, size_t body,
                                  int nd, const capnp_ptr_t *src) {
  int i;
  if (short_section(src))
    return write_short_data(b, seg, body, nd, src);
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
    /* setListPointer(canonical) calls getStructElement once per element.
     * An empty list does not. The root object of this copy is exempt:
     * a list root is setRoot of an AnyPointer, and that copy is not
     * canonical. A nested list arrives here with depth > 0. Child
     * pointers are then copied at the list's nesting level. */
    if (!copy_keep_size && depth > 0 && n > 0 && list->depth_left <= 0) {
      if (list->msg)
        capnp_load_set(list->msg, CAPNP_FAULT_DEPTH, 0, 0, 0);
      return CAPNP_ERR_DEPTH;
    }
    /* A list root is setRoot of an AnyPointer. That copy keeps every
     * data word, including a trailing zero. A nested list still trims. */
    if (depth == 0) {
      nd = list->dwords;
      np = list->pwords;
    } else {
      composite_trim(list, &nd, &np);
    }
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
      if (capnp_composite_elem(list, i, &el) != CAPNP_OK)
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
  /* depth counts nested copies. Zero is the root object, which the
   * reader already accepted. A composite list below that fails when
   * its own depth_left is already zero, as getStructElement does.
   * Pointer words inside an element are still copied at the list's
   * depth_left. */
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
        int rc;
        /* The pointer word is bounds-checked before it is read and
         * before the nesting check. totalSize requires nestingLimit
         * above zero before it classifies a capability. A canonical
         * copy of this struct with no nesting left returns DEPTH when
         * that word is non-zero. setRoot still reports the capability. */
        if (!ptr_word_fits(src, k))
          return CAPNP_ERR_BOUNDS;
        if (!copy_keep_size && src->depth_left <= 0 &&
            raw_ptr_word(src, k) != 0) {
          if (src->msg)
            capnp_load_set(src->msg, CAPNP_FAULT_DEPTH, 0, 0, 0);
          return CAPNP_ERR_DEPTH;
        }
        rc = capnp_getp(src, (uint16_t)k, &child);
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

/* copyPointer of a root list checks ReaderOptions.nestingLimit, which
 * getRoot stores without decrementing. Zero fails for every element
 * size, including bytes, and it fails before the list body's bounds
 * check. readTextPointer and readDataPointer still land an in-bounds
 * byte list, and they still report bounds when that body does not fit.
 * A list read under a struct is not this check: its own depth_left is
 * the limit copyPointer sees. */
/* Word `word` of segment `seg`, or 0 when that word is absent. The
 * caller tells a missing word from a zero word with seg_has. */
static int seg_has(const capnp_message_t *m, uint32_t seg, size_t word) {
  return m && seg < m->nsegs && word < m->segs[seg].words &&
         m->segs[seg].data != NULL;
}

static uint64_t seg_load(const capnp_message_t *m, uint32_t seg, size_t word) {
  return capnp_load_le64(m->segs[seg].data + word * CAPNP_WORD_BYTES);
}

/* 1 when the root resolves to a list pointer. A double-far counts only
 * when its landing word is a far pointer, that far names a segment
 * with words, and the tag is a list. A null landing word is not a list,
 * so capnp_root returns CAPNP_ERR_KIND before any depth check. A
 * zero-word content segment and an id past the end are unknown
 * segments, so capnp_root returns CAPNP_ERR_KIND before any depth
 * check. The list body is not read. copyPointer checks nestingLimit
 * before that body's bounds check. followFars requires a double-far
 * landing word to be a far pointer, and that check runs before
 * nestingLimit. */
static inline int capnp_root_is_list(const capnp_message_t *m) {
  uint64_t w, pad;
  uint32_t seg, off, cseg;

  if (!seg_has(m, 0, 0))
    return 0;
  w = seg_load(m, 0, 0);
  if (capnp_wp_kind(w) == CAPNP_WK_LIST)
    return 1;
  if (capnp_wp_kind(w) != CAPNP_WK_FAR)
    return 0;
  seg = capnp_wp_far_seg(w);
  off = capnp_wp_far_off(w);
  if (capnp_wp_far_two(w)) {
    if (off > UINT32_MAX - 1u || !seg_has(m, seg, off) ||
        !seg_has(m, seg, (size_t)off + 1u))
      return 0;
    pad = seg_load(m, seg, off);
    w = seg_load(m, seg, (size_t)off + 1u);
    if (capnp_wp_kind(pad) != CAPNP_WK_FAR)
      return 0;
    cseg = capnp_wp_far_seg(pad);
    if (capnp_far_seg(m, cseg))
      return 0;
  } else if (!seg_has(m, seg, off)) {
    return 0;
  } else {
    w = seg_load(m, seg, off);
  }
  return capnp_wp_kind(w) == CAPNP_WK_LIST;
}

/* Same nesting check before capnp_root. Nesting is checked before the
 * body bounds check when the root is a list, so canonicalize, the framed
 * form, and set_root_flat of an out-of-bounds byte list at depth_limit 0
 * return CAPNP_ERR_DEPTH. A double-far whose landing word is null is not
 * a list: followFars fails pad->kind() == FAR first, and those copies
 * return CAPNP_ERR_KIND. The read of an out-of-bounds byte list still
 * returns CAPNP_ERR_BOUNDS, because those copies return before capnp_root.
 * copyPointer has already required nestingLimit > 0. A second nesting
 * check after a successful read cannot fail: the limit is already above
 * zero, or the root is not a list. */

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
  if (mut.depth_limit <= 0 && capnp_root_is_list(&mut)) {
    capnp_load_set(&mut, CAPNP_FAULT_DEPTH, 0, 0, 0);
    return CAPNP_ERR_DEPTH;
  }
  {
    int rc = capnp_root(&mut, &root);
    if (rc)
      return rc;
    /* AnyStruct::canonicalize calls totalSize before setStruct. A list
     * root is MessageBuilder::setRoot of an AnyPointer, which does not
     * take that path. copyPointer still requires nestingLimit > 0. */
    if (root.kind == CAPNP_PK_STRUCT) {
      rc = capnp_canon_account(&root);
      if (rc)
        return rc;
    }
  }
  return canonicalize_root(&root, out, out_len);
}

int capnp_copy_ptr_segment(const capnp_ptr_t *src, int keep_size,
                           uint8_t **out, size_t *out_len) {
  int rc;
  if (!src || !out || !out_len)
    return CAPNP_ERR_ARG;
  *out = NULL;
  *out_len = 0;
  /* Callers enter with the flag clear and do not nest this copy. */
  copy_keep_size = keep_size ? 1 : 0;
  rc = canonicalize_root(src, out, out_len);
  copy_keep_size = 0;
  return rc;
}

int capnp_canonicalize_recover(const capnp_ptr_t *root, uint8_t **out,
                               size_t *out_len, int *soft) {
  int rc;
  if (!root || !out || !out_len || !soft ||
      (root->kind != CAPNP_PK_NULL && root->kind != CAPNP_PK_STRUCT &&
       root->kind != CAPNP_PK_LIST))
    return CAPNP_ERR_ARG;
  *out = NULL;
  *out_len = 0;
  /* A resolved list root at zero nesting fails before the copy.
   * The fault return is the same tail the element readers use. */
  if (root->kind == CAPNP_PK_LIST && root->msg && root->msg->depth_limit <= 0)
    return nest_struct_fail(root);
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
  if (mut.depth_limit <= 0 && capnp_root_is_list(&mut)) {
    capnp_load_set(&mut, CAPNP_FAULT_DEPTH, 0, 0, 0);
    return CAPNP_ERR_DEPTH;
  }
  rc = capnp_root(&mut, &root);
  if (rc)
    return rc;
  rc = capnp_copy_ptr_segment(&root, 1, &raw, &raw_len);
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
