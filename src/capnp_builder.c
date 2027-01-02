#define _DEFAULT_SOURCE
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_copy.h>
#include <capnp-janet/capnp_pointer.h>

#include "capnp_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/* Zero nesting on a struct element. The success path of the struct
 * read stays in the message file and this return stays here. */
int capnp_nest_struct_fail(const capnp_ptr_t *list) {
  capnp_load_set(list->msg, CAPNP_FAULT_DEPTH, 0, 0, 0);
  return CAPNP_ERR_DEPTH;
}

/* A segment past CAPNP_BUILDER_MAX_SEGMENT_WORDS cannot be read back,
 * and its byte count can pass SIZE_MAX on a 32-bit target. */
static size_t lim_words(const capnp_builder_t *b) {
  return b->max_seg_words && b->max_seg_words < CAPNP_BUILDER_MAX_SEGMENT_WORDS
             ? b->max_seg_words
             : CAPNP_BUILDER_MAX_SEGMENT_WORDS;
}

static int raw_slot_checked(const capnp_bptr_t *slot) {
  if (!slot || !slot->b)
    return CAPNP_ERR_ARG;
  if (slot->seg >= slot->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (slot->word >= slot->b->segs[slot->seg].words)
    return CAPNP_ERR_BOUNDS;
  return CAPNP_OK;
}

static int slot_word_checked(const capnp_bptr_t *body, uint16_t dwords,
                             uint16_t ptr_index, size_t *out) {
  size_t word;
  if (!body || !body->b || !out)
    return CAPNP_ERR_ARG;
  if (body->seg >= body->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (body->word > SIZE_MAX - (size_t)dwords)
    return CAPNP_ERR_BOUNDS;
  word = body->word + (size_t)dwords;
  if (word > SIZE_MAX - (size_t)ptr_index)
    return CAPNP_ERR_BOUNDS;
  word += (size_t)ptr_index;
  {
    capnp_bseg_t *s = &body->b->segs[body->seg];
    size_t lim = lim_words(body->b);
    if (word >= s->cap || (word >= s->words && word >= lim))
      return CAPNP_ERR_BOUNDS;
  }
  *out = word;
  return CAPNP_OK;
}

struct capnp_oref {
  uintptr_t owner_id;
  uint32_t seg;
  size_t word;
  /* Far pointer copied at disown. Free zeroes through the same hop
   * as clear. Zero means the slot was not a far pointer. */
  uint64_t far_wire;
  uint8_t kind;
  uint8_t esize;
  uint16_t dwords;
  uint16_t pwords;
  uint32_t count;
};

/* Records of the live orphans sit in front of the segment table.
 * Callers allocate capnp_builder_t themselves, so these fields stay
 * outside the public struct. */
struct capnp_builder_priv {
  struct capnp_oref *orefs;
  uint32_t norefs;
  uint32_t orefs_cap;
  /* 0 for the growable arena, else CAPNP_ALLOC_* + 1. */
  int malloc_mode;
  uint32_t seg_with_space;
  size_t next_size;
  /* Landing pad alloc_for reserved in front of an object that did not
   * fit the segment of the pointer naming it. */
  int pad_pending;
  uint32_t pad_seg;
  size_t pad_word;
};

struct builder_side {
  capnp_builder_t *key;
  uint32_t ncaps;
  char fail[96];
  struct builder_side *next;
};

static struct builder_side *builder_sides;

static struct builder_side *side_find(const capnp_builder_t *b) {
  struct builder_side *s;
  for (s = builder_sides; s; s = s->next)
    if (s->key == b)
      return s;
  return NULL;
}

static struct builder_side *side_get(capnp_builder_t *b) {
  struct builder_side *s = side_find(b);
  if (s || !b)
    return s;
  s = (struct builder_side *)calloc(1, sizeof(*s));
  if (!s)
    return NULL;
  s->key = b;
  s->next = builder_sides;
  builder_sides = s;
  return s;
}

static void side_drop(capnp_builder_t *b) {
  struct builder_side **pp = &builder_sides;
  while (*pp) {
    if ((*pp)->key == b) {
      struct builder_side *s = *pp;
      *pp = s->next;
      free(s);
      return;
    }
    pp = &(*pp)->next;
  }
}

_Static_assert(sizeof(struct capnp_builder_priv) % _Alignof(capnp_bseg_t) == 0,
               "segment table stays aligned");

static char *segs_block(capnp_bseg_t *segs) {
  return (char *)segs - sizeof(struct capnp_builder_priv);
}

static struct capnp_builder_priv *builder_priv(capnp_builder_t *b) {
  if (!b || !b->segs)
    return NULL;
  return (struct capnp_builder_priv *)segs_block(b->segs);
}

static void builder_fail(capnp_builder_t *b, const char *msg) {
  struct builder_side *s;
  if (!b || !b->segs || !msg || !msg[0])
    return;
  s = side_get(b);
  if (!s || s->fail[0])
    return;
  snprintf(s->fail, sizeof(s->fail), "%s", msg);
}

const char *capnp_builder_failure(const capnp_builder_t *b) {
  struct builder_side *s;
  if (!b || !b->segs)
    return NULL;
  s = side_find(b);
  if (!s || !s->fail[0])
    return NULL;
  return s->fail;
}

static void builder_release_table(capnp_builder_t *b) {
  struct capnp_builder_priv *priv;
  if (!b || !b->segs)
    return;
  priv = builder_priv(b);
  free(priv->orefs);
  free(priv);
  b->segs = NULL;
  side_drop(b);
}

static int ensure_segs_cap(capnp_builder_t *b, uint32_t need) {
  uint32_t ncap;
  capnp_bseg_t *p;
  char *block;
  size_t bytes;
  if (need <= b->segs_cap)
    return CAPNP_OK;
  ncap = b->segs_cap ? b->segs_cap : 4u;
  while (ncap < need)
    ncap = ncap > UINT32_MAX / 2u ? UINT32_MAX : ncap * 2u;
#if SIZE_MAX <= UINT32_MAX
  if ((size_t)ncap >
      (SIZE_MAX - sizeof(struct capnp_builder_priv)) / sizeof(capnp_bseg_t))
    return CAPNP_ERR_ALLOC;
#endif
  bytes = sizeof(struct capnp_builder_priv) + (size_t)ncap * sizeof(capnp_bseg_t);
  block = b->segs ? segs_block(b->segs) : NULL;
  block = (char *)realloc(block, bytes);
  if (!block)
    return CAPNP_ERR_ALLOC;
  if (!b->segs)
    memset(block, 0, sizeof(struct capnp_builder_priv));
  p = (capnp_bseg_t *)(block + sizeof(struct capnp_builder_priv));
  memset(p + b->segs_cap, 0, (size_t)(ncap - b->segs_cap) * sizeof(capnp_bseg_t));
  b->segs = p;
  b->segs_cap = ncap;
  return CAPNP_OK;
}

static int seg_ensure(capnp_builder_t *b, uint32_t seg, size_t need_words) {
  capnp_bseg_t *s;
  size_t ncap, lim = lim_words(b);
  uint8_t *p;
  if (seg >= b->nsegs)
    return CAPNP_ERR_SEGMENT;
  s = &b->segs[seg];
  if (need_words <= s->cap)
    return CAPNP_OK;
  if (need_words > lim)
    return CAPNP_ERR_ALLOC;
  ncap = s->cap ? s->cap * 2 : 16;
  while (ncap < need_words)
    ncap *= 2;
  if (ncap > lim)
    ncap = lim;
  if (ncap < need_words)
    return CAPNP_ERR_ALLOC;
  p = (uint8_t *)realloc(s->data, ncap * CAPNP_WORD_BYTES);
  if (!p)
    return CAPNP_ERR_ALLOC;
  if (ncap > s->cap)
    memset(p + s->cap * CAPNP_WORD_BYTES, 0,
           (ncap - s->cap) * CAPNP_WORD_BYTES);
  s->data = p;
  s->cap = ncap;
  return CAPNP_OK;
}

struct shared_block {
  capnp_builder_t *key;
  uint8_t *block;
  size_t block_cap;
  size_t block_end;
  size_t *fit;
  uint32_t nfit;
  struct shared_block *next;
};
static struct shared_block *shared_blocks;

static struct shared_block *shared_find(const capnp_builder_t *b) {
  struct shared_block *r;
  for (r = shared_blocks; r; r = r->next)
    if (r->key == b)
      return r;
  return NULL;
}

static void shared_drop(capnp_builder_t *b) {
  struct shared_block **pp = &shared_blocks;
  while (*pp) {
    if ((*pp)->key == b) {
      struct shared_block *d = *pp;
      *pp = d->next;
      free(d->fit);
      free(d);
      return;
    }
    pp = &(*pp)->next;
  }
}

static int shared_set_fit(struct shared_block *r, uint32_t seg, size_t fit) {
  size_t *p;
  uint32_t n;
  if (seg < r->nfit) {
    r->fit[seg] = fit;
    return CAPNP_OK;
  }
  n = r->nfit ? r->nfit : 4u;
  while (n <= seg)
    n *= 2u;
  p = (size_t *)realloc(r->fit, (size_t)n * sizeof(size_t));
  if (!p)
    return CAPNP_ERR_ALLOC;
  memset(p + r->nfit, 0, (size_t)(n - r->nfit) * sizeof(size_t));
  r->fit = p;
  r->nfit = n;
  r->fit[seg] = fit;
  return CAPNP_OK;
}

static struct shared_block *shared_adopt(capnp_builder_t *b) {
  struct shared_block *r = shared_find(b);
  if (r)
    return r;
  if (!b->nsegs || !b->segs[0].data)
    return NULL;
  r = (struct shared_block *)calloc(1, sizeof(*r));
  if (!r)
    return NULL;
  r->key = b;
  r->block = b->segs[0].data;
  r->block_cap = b->segs[0].cap * CAPNP_WORD_BYTES;
  r->block_end = r->block_cap;
  r->next = shared_blocks;
  shared_blocks = r;
  if (shared_set_fit(r, 0, b->segs[0].cap)) {
    shared_drop(b);
    return NULL;
  }
  return r;
}

static size_t seg_fit(const capnp_builder_t *b, uint32_t seg) {
  struct shared_block *r = shared_find(b);
  const capnp_bseg_t *s = &b->segs[seg];
  if (r && seg < r->nfit && r->fit[seg] > s->cap)
    return r->fit[seg];
  return s->cap;
}

/* The shared block holds every segment, so its size can pass SIZE_MAX
 * on a 32-bit target while each segment is in range. */
static int block_end_bytes(size_t off, size_t words, size_t *out) {
  if (words > (SIZE_MAX - off) / CAPNP_WORD_BYTES)
    return CAPNP_ERR_ALLOC;
  *out = off + words * CAPNP_WORD_BYTES;
  return CAPNP_OK;
}

static int grow_block(capnp_builder_t *b, size_t new_bytes) {
  struct shared_block *r = shared_find(b);
  uint8_t *p;
  ptrdiff_t delta;
  uint32_t i;
  if (!r || !r->block)
    return CAPNP_ERR_ALLOC;
  if (new_bytes <= r->block_cap)
    return CAPNP_OK;
  p = (uint8_t *)realloc(r->block, new_bytes);
  if (!p)
    return CAPNP_ERR_ALLOC;
  memset(p + r->block_cap, 0, new_bytes - r->block_cap);
  delta = p - r->block;
  if (delta) {
    for (i = 0; i < b->nsegs; i++) {
      if (b->segs[i].data)
        b->segs[i].data += delta;
    }
  }
  r->block = p;
  r->block_cap = new_bytes;
  return CAPNP_OK;
}

static int grow_exact(capnp_builder_t *b, uint32_t seg, size_t need) {
  capnp_bseg_t *s = &b->segs[seg];
  struct shared_block *r = shared_find(b);
  uint8_t *p;
  uint32_t i;
  if (need <= s->cap)
    return CAPNP_OK;
  if (need > seg_fit(b, seg))
    return CAPNP_ERR_ALLOC;
  if (r && r->block && s->data >= r->block &&
      s->data < r->block + r->block_cap) {
    size_t off = (size_t)(s->data - r->block);
    size_t extra = (need - s->cap) * CAPNP_WORD_BYTES;
    size_t old_end = off + s->cap * CAPNP_WORD_BYTES;
    size_t new_end;
    if (old_end == r->block_end) {
      if (block_end_bytes(off, need, &new_end) || grow_block(b, new_end))
        return CAPNP_ERR_ALLOC;
      r = shared_find(b);
      s = &b->segs[seg];
      s->data = r->block + off;
      s->cap = need;
      r->block_end = new_end;
      return CAPNP_OK;
    }
    if (extra > SIZE_MAX - r->block_cap ||
        grow_block(b, r->block_cap + extra))
      return CAPNP_ERR_ALLOC;
    r = shared_find(b);
    s = &b->segs[seg];
    s->data = r->block + off;
    memmove(s->data + need * CAPNP_WORD_BYTES, s->data + s->cap * CAPNP_WORD_BYTES,
            r->block_end - old_end);
    memset(s->data + s->cap * CAPNP_WORD_BYTES, 0, extra);
    for (i = 0; i < b->nsegs; i++) {
      if (i != seg && b->segs[i].data > s->data)
        b->segs[i].data += extra;
    }
    s->cap = need;
    r->block_end += extra;
    return CAPNP_OK;
  }
  p = (uint8_t *)realloc(s->data, need * CAPNP_WORD_BYTES);
  if (!p)
    return CAPNP_ERR_ALLOC;
  memset(p + s->cap * CAPNP_WORD_BYTES, 0, (need - s->cap) * CAPNP_WORD_BYTES);
  s->data = p;
  s->cap = need;
  return CAPNP_OK;
}

static int append_segment_fit(capnp_builder_t *b, size_t phys, size_t fit) {
  capnp_bseg_t *s;
  size_t lim = lim_words(b);
  if (phys < 1)
    phys = 1;
  if (fit < phys)
    fit = phys;
  if (phys > lim)
    phys = lim;
  if (fit > lim)
    fit = lim;
  /* Far pointers name a segment with 32 bits. */
  if (b->nsegs == UINT32_MAX)
    return CAPNP_ERR_ALLOC;
  if (ensure_segs_cap(b, b->nsegs + 1))
    return CAPNP_ERR_ALLOC;
  {
    struct capnp_builder_priv *priv = builder_priv(b);
    if (priv && priv->malloc_mode && b->nsegs >= 1) {
      struct shared_block *r = shared_adopt(b);
      size_t off, end;
      if (!r)
        return CAPNP_ERR_ALLOC;
      off = r->block_end;
      if (block_end_bytes(off, phys, &end) || grow_block(b, end))
        return CAPNP_ERR_ALLOC;
      r = shared_find(b);
      s = &b->segs[b->nsegs];
      memset(s, 0, sizeof(*s));
      s->data = r->block + off;
      s->cap = phys;
      if (shared_set_fit(r, b->nsegs, fit))
        return CAPNP_ERR_ALLOC;
      r->block_end = end;
      b->nsegs++;
      return CAPNP_OK;
    }
  }
  s = &b->segs[b->nsegs];
  memset(s, 0, sizeof(*s));
  s->data = (uint8_t *)calloc(phys, CAPNP_WORD_BYTES);
  if (!s->data)
    return CAPNP_ERR_ALLOC;
  s->cap = phys;
  s->words = 0;
  b->nsegs++;
  return CAPNP_OK;
}

static int append_segment(capnp_builder_t *b, size_t cap_words) {
  return append_segment_fit(b, cap_words, cap_words);
}

static int malloc_mode(capnp_builder_t *b) {
  struct capnp_builder_priv *priv = builder_priv(b);
  return priv ? priv->malloc_mode : 0;
}

/* BuilderArena::allocate: the segment with space, else a new segment of
 * max(n, nextSize) that MallocMessageBuilder::allocateSegment sizes. */
static int arena_alloc(capnp_builder_t *b, size_t n, uint32_t *out_seg,
                       size_t *out_word) {
  struct capnp_builder_priv *priv = builder_priv(b);
  capnp_bseg_t *s;
  size_t size;
  if (priv->seg_with_space < b->nsegs) {
    s = &b->segs[priv->seg_with_space];
    if (s->words <= seg_fit(b, priv->seg_with_space) &&
        n <= seg_fit(b, priv->seg_with_space) - s->words) {
      if (grow_exact(b, priv->seg_with_space, s->words + n))
        return CAPNP_ERR_ALLOC;
      s = &b->segs[priv->seg_with_space];
      *out_seg = priv->seg_with_space;
      *out_word = s->words;
      s->words += n;
      return CAPNP_OK;
    }
  }
  if (n > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_ALLOC;
  size = n > priv->next_size ? n : priv->next_size;
  {
    size_t phys = size;
    if (priv->malloc_mode == CAPNP_ALLOC_GROW_HEURISTICALLY + 1 &&
        size > CAPNP_BUILDER_DEFAULT_FIRST_WORDS)
      phys = n;
    if (append_segment_fit(b, phys, size))
      return CAPNP_ERR_ALLOC;
  }
  priv = builder_priv(b);
  if (priv->malloc_mode == CAPNP_ALLOC_GROW_HEURISTICALLY + 1)
    priv->next_size = size <= CAPNP_BUILDER_MAX_SEGMENT_WORDS - priv->next_size
                          ? priv->next_size + size
                          : CAPNP_BUILDER_MAX_SEGMENT_WORDS;
  priv->seg_with_space = b->nsegs - 1;
  *out_seg = b->nsegs - 1;
  *out_word = 0;
  b->segs[*out_seg].words = n;
  return CAPNP_OK;
}

static int tail_slot(capnp_builder_t *b, uint32_t *seg, size_t *word) {
  if (!b || b->nsegs == 0 || !b->segs)
    return CAPNP_ERR_ALLOC;
  *seg = b->nsegs - 1;
  *word = b->segs[*seg].words;
  return CAPNP_OK;
}

static int alloc_words(capnp_builder_t *b, size_t n, uint32_t *out_seg,
                       size_t *out_word) {
  capnp_bseg_t *last;
  size_t lim = lim_words(b);
  size_t ncap;
  if (!b || !out_seg || !out_word || b->nsegs == 0)
    return CAPNP_ERR_ARG;
  if (malloc_mode(b))
    return arena_alloc(b, n, out_seg, out_word);
  if (n > lim)
    return CAPNP_ERR_ALLOC;
  last = &b->segs[b->nsegs - 1];
  if (n > SIZE_MAX - last->words)
    return CAPNP_ERR_ALLOC;
  if (last->words + n <= last->cap && last->words + n <= lim) {
    *out_seg = b->nsegs - 1;
    *out_word = last->words;
    last->words += n;
    return CAPNP_OK;
  }
  if (b->force_single) {
    if (seg_ensure(b, b->nsegs - 1, last->words + n))
      return CAPNP_ERR_ALLOC;
    last = &b->segs[b->nsegs - 1];
    *out_seg = b->nsegs - 1;
    *out_word = last->words;
    last->words += n;
    return CAPNP_OK;
  }
  ncap = last->cap ? last->cap * 2 : 16;
  if (ncap < n)
    ncap = n;
  /* The object is named from an earlier segment, so this segment
   * holds the far pointer's landing pad as well. One spare word
   * keeps the pad in this allocation. */
  if (ncap == n && n < lim)
    ncap++;
  if (ncap > lim)
    ncap = lim;
  if (ncap < n)
    return CAPNP_ERR_ALLOC;
  if (append_segment(b, ncap))
    return CAPNP_ERR_ALLOC;
  last = &b->segs[b->nsegs - 1];
  *out_seg = b->nsegs - 1;
  *out_word = 0;
  last->words = n;
  return CAPNP_OK;
}

static int alloc_in(capnp_builder_t *b, uint32_t seg, size_t n,
                    size_t *out_word) {
  capnp_bseg_t *s;
  if (!b || !out_word || seg >= b->nsegs)
    return CAPNP_ERR_ARG;
  s = &b->segs[seg];
  if (n > SIZE_MAX - s->words || s->words + n > lim_words(b))
    return CAPNP_ERR_ALLOC;
  if (malloc_mode(b)) {
    if (s->words > seg_fit(b, seg) || n > seg_fit(b, seg) - s->words)
      return CAPNP_ERR_ALLOC;
    if (grow_exact(b, seg, s->words + n))
      return CAPNP_ERR_ALLOC;
  } else if (seg_ensure(b, seg, s->words + n))
    return CAPNP_ERR_ALLOC;
  s = &b->segs[seg];
  *out_word = s->words;
  s->words += n;
  return CAPNP_OK;
}


/* MallocMessageBuilder::allocateSegment sizes a new segment to the
 * greater of the requested word count and the running next size, then
 * adds that size to the next size. BuilderArena::allocate tries the
 * segment that still has room before asking for a new one. */
static int arena_alloc_default(capnp_builder_t *b, size_t n, uint32_t *out_seg,
                               size_t *out_word) {
  struct capnp_builder_priv *priv = builder_priv(b);
  size_t lim = lim_words(b);
  size_t size;
  capnp_bseg_t *s;
  if (priv->seg_with_space < b->nsegs) {
    s = &b->segs[priv->seg_with_space];
    if (s->words <= s->cap && n <= s->cap - s->words && s->words + n <= lim) {
      *out_seg = priv->seg_with_space;
      *out_word = s->words;
      s->words += n;
      return CAPNP_OK;
    }
  }
  if (n > lim)
    return CAPNP_ERR_ALLOC;
  size = n > priv->next_size ? n : priv->next_size;
  if (size > lim)
    size = lim;
  if (size < n)
    return CAPNP_ERR_ALLOC;
  if (append_segment(b, size))
    return CAPNP_ERR_ALLOC;
  priv = builder_priv(b);
  priv->next_size = size <= CAPNP_BUILDER_MAX_SEGMENT_WORDS - priv->next_size
                        ? priv->next_size + size
                        : CAPNP_BUILDER_MAX_SEGMENT_WORDS;
  priv->seg_with_space = b->nsegs - 1;
  *out_seg = b->nsegs - 1;
  *out_word = 0;
  b->segs[*out_seg].words = n;
  return CAPNP_OK;
}

/* Space for an object named by a pointer in slot_seg. WireHelpers::allocate
 * uses the pointer's own segment when the object fits, and otherwise takes
 * one more word from the arena for the landing pad in front of it. */
static int alloc_for(capnp_builder_t *b, uint32_t slot_seg, size_t n,
                     uint32_t *out_seg, size_t *out_word) {
  struct capnp_builder_priv *priv = builder_priv(b);
  capnp_bseg_t *s;
  uint32_t seg;
  size_t word;
  if (!priv || b->force_single) {
    if (n == 0)
      return tail_slot(b, out_seg, out_word);
    return alloc_words(b, n, out_seg, out_word);
  }
  if (!priv->malloc_mode) {
    size_t lim;
    priv->pad_pending = 0;
    if (n == 0)
      return tail_slot(b, out_seg, out_word);
    if (slot_seg >= b->nsegs)
      return CAPNP_ERR_SEGMENT;
    s = &b->segs[slot_seg];
    lim = lim_words(b);
    if (s->words <= s->cap && n <= s->cap - s->words && s->words + n <= lim) {
      *out_seg = slot_seg;
      *out_word = s->words;
      s->words += n;
      return CAPNP_OK;
    }
    if (n >= CAPNP_BUILDER_MAX_SEGMENT_WORDS)
      return CAPNP_ERR_ALLOC;
    /* The landing pad is the word in front of the object. When
     * max_seg_words cannot cover both, alloc_words places the object
     * and the pointer write builds a double-far pad. */
    if (n + 1 <= lim) {
      if (arena_alloc_default(b, n + 1, &seg, &word))
        return CAPNP_ERR_ALLOC;
      priv = builder_priv(b);
      priv->pad_pending = 1;
      priv->pad_seg = seg;
      priv->pad_word = word;
      *out_seg = seg;
      *out_word = word + 1;
      return CAPNP_OK;
    }
    return alloc_words(b, n, out_seg, out_word);
  }
  priv->pad_pending = 0;
  s = &b->segs[slot_seg];
  if (s->words <= s->cap && n <= s->cap - s->words) {
    *out_seg = slot_seg;
    *out_word = s->words;
    s->words += n;
    return CAPNP_OK;
  }
  if (s->words <= seg_fit(b, slot_seg) && n <= seg_fit(b, slot_seg) - s->words) {
    if (grow_exact(b, slot_seg, s->words + n))
      return CAPNP_ERR_ALLOC;
    s = &b->segs[slot_seg];
    *out_seg = slot_seg;
    *out_word = s->words;
    s->words += n;
    return CAPNP_OK;
  }
  if (n >= CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_ALLOC;
  if (arena_alloc(b, n + 1, &seg, &word))
    return CAPNP_ERR_ALLOC;
  priv = builder_priv(b);
  priv->pad_pending = 1;
  priv->pad_seg = seg;
  priv->pad_word = word;
  *out_seg = seg;
  *out_word = word + 1;
  return CAPNP_OK;
}

static int take_pad(capnp_builder_t *b, uint32_t seg, size_t body,
                    size_t *pad) {
  struct capnp_builder_priv *priv = builder_priv(b);
  if (!priv || !priv->pad_pending || priv->pad_seg != seg ||
      priv->pad_word + 1 != body)
    return 0;
  priv->pad_pending = 0;
  *pad = priv->pad_word;
  return 1;
}

static int alloc_pad_segment(capnp_builder_t *b, size_t n, uint32_t *out_seg,
                             size_t *out_word) {
  size_t saved = b->max_seg_words;
  size_t need = n < 1 ? 1 : n;
  if (malloc_mode(b))
    return arena_alloc(b, need, out_seg, out_word);
  if (saved && saved < need)
    b->max_seg_words = need;
  if (append_segment(b, need)) {
    b->max_seg_words = saved;
    return CAPNP_ERR_ALLOC;
  }
  b->max_seg_words = saved;
  *out_seg = b->nsegs - 1;
  *out_word = 0;
  b->segs[*out_seg].words = need;
  return CAPNP_OK;
}

static void store_w(capnp_builder_t *b, uint32_t seg, size_t word, uint64_t w) {
  capnp_store_le64(b->segs[seg].data + word * CAPNP_WORD_BYTES, w);
}

/* Release the object a pointer slot names, when that object is still
 * the tail of its segment, then zero the slot. */
static int drop_slot(capnp_builder_t *b, uint32_t seg, size_t word);
static int clear_word(capnp_builder_t *b, uint32_t seg, size_t word);
static uint64_t load_w(const capnp_builder_t *b, uint32_t seg, size_t word);
static void orphan_retire(capnp_orphan_t *o);

static uint8_t *wbytes(capnp_builder_t *b, uint32_t seg, size_t word) {
  return b->segs[seg].data + word * CAPNP_WORD_BYTES;
}

int capnp_builder_read_slot(const capnp_bptr_t *body, uint16_t dwords,
                            uint16_t ptr_index, uint64_t *out) {
  size_t word;
  if (!out)
    return CAPNP_ERR_ARG;
  if (slot_word_checked(body, dwords, ptr_index, &word))
    return CAPNP_ERR_BOUNDS;
  *out = word < body->b->segs[body->seg].words ? load_w(body->b, body->seg, word)
                                               : 0;
  return CAPNP_OK;
}

int capnp_builder_write_slot_raw(const capnp_bptr_t *body, uint16_t dwords,
                                 uint16_t ptr_index, uint64_t w) {
  size_t word;
  capnp_bseg_t *s;
  if (slot_word_checked(body, dwords, ptr_index, &word))
    return CAPNP_ERR_BOUNDS;
  s = &body->b->segs[body->seg];
  if (word >= s->words) {
    if (word >= s->cap)
      return CAPNP_ERR_BOUNDS;
    s->words = word + 1;
  }
  store_w(body->b, body->seg, word, w);
  return CAPNP_OK;
}

static int write_struct_ptr(capnp_builder_t *b, uint32_t slot_seg,
                            size_t slot_word, uint32_t body_seg,
                            size_t body_word, uint16_t dwords,
                            uint16_t pwords) {
  size_t pad;
  uint32_t pad_seg;
  size_t pad_word;

  if (slot_seg == body_seg) {
    int32_t off = (int32_t)((int64_t)body_word - (int64_t)slot_word - 1);
    store_w(b, slot_seg, slot_word, capnp_wp_make_struct(off, dwords, pwords));
    return CAPNP_OK;
  }
  if (take_pad(b, body_seg, body_word, &pad) ||
      alloc_in(b, body_seg, 1, &pad) == CAPNP_OK) {
    int32_t off = (int32_t)((int64_t)body_word - (int64_t)pad - 1);
    store_w(b, body_seg, pad, capnp_wp_make_struct(off, dwords, pwords));
    store_w(b, slot_seg, slot_word,
            capnp_wp_make_far(0, (uint32_t)pad, body_seg));
    return CAPNP_OK;
  }
  if (alloc_pad_segment(b, 2, &pad_seg, &pad_word))
    return CAPNP_ERR_ALLOC;
  store_w(b, pad_seg, pad_word,
          capnp_wp_make_far(0, (uint32_t)body_word, body_seg));
  store_w(b, pad_seg, pad_word + 1, capnp_wp_make_struct(0, dwords, pwords));
  store_w(b, slot_seg, slot_word,
          capnp_wp_make_far(1, (uint32_t)pad_word, pad_seg));
  return CAPNP_OK;
}

static int write_list_ptr(capnp_builder_t *b, uint32_t slot_seg,
                          size_t slot_word, uint32_t content_seg,
                          size_t content_word, int esize, uint32_t count) {
  size_t pad;
  uint32_t pad_seg;
  size_t pad_word;

  if (count > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (slot_seg == content_seg) {
    int32_t off =
        (int32_t)((int64_t)content_word - (int64_t)slot_word - 1);
    store_w(b, slot_seg, slot_word, capnp_wp_make_list(off, esize, count));
    return CAPNP_OK;
  }
  if (take_pad(b, content_seg, content_word, &pad) ||
      alloc_in(b, content_seg, 1, &pad) == CAPNP_OK) {
    int32_t off = (int32_t)((int64_t)content_word - (int64_t)pad - 1);
    store_w(b, content_seg, pad, capnp_wp_make_list(off, esize, count));
    store_w(b, slot_seg, slot_word,
            capnp_wp_make_far(0, (uint32_t)pad, content_seg));
    return CAPNP_OK;
  }
  if (alloc_pad_segment(b, 2, &pad_seg, &pad_word))
    return CAPNP_ERR_ALLOC;
  store_w(b, pad_seg, pad_word,
          capnp_wp_make_far(0, (uint32_t)content_word, content_seg));
  store_w(b, pad_seg, pad_word + 1, capnp_wp_make_list(0, esize, count));
  store_w(b, slot_seg, slot_word,
          capnp_wp_make_far(1, (uint32_t)pad_word, pad_seg));
  return CAPNP_OK;
}

void capnp_builder_init(capnp_builder_t *b) {
  capnp_builder_init_sized(b, CAPNP_BUILDER_DEFAULT_FIRST_WORDS);
}

void capnp_builder_init_sized(capnp_builder_t *b, size_t first_words) {
  memset(b, 0, sizeof(*b));
  if (first_words < 1)
    first_words = 1;
  if (first_words > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    first_words = CAPNP_BUILDER_MAX_SEGMENT_WORDS;
  if (append_segment(b, first_words) != CAPNP_OK) {
    uint32_t i;
    if (b->segs) {
      for (i = 0; i < b->nsegs; i++)
        free(b->segs[i].data);
    }
    builder_release_table(b);
    memset(b, 0, sizeof(*b));
  } else {
    struct capnp_builder_priv *priv = builder_priv(b);
    /* The first segment is already allocated, so the running size
     * starts at its capacity. */
    if (priv) {
      priv->next_size = b->segs[0].cap;
      priv->seg_with_space = 0;
    }
  }
}

void capnp_builder_init_malloc(capnp_builder_t *b, size_t first_words,
                               int strategy) {
  struct capnp_builder_priv *priv;
  capnp_builder_init_sized(b, first_words);
  priv = builder_priv(b);
  if (!priv)
    return;
  priv->malloc_mode = strategy == CAPNP_ALLOC_FIXED_SIZE
                          ? CAPNP_ALLOC_FIXED_SIZE + 1
                          : CAPNP_ALLOC_GROW_HEURISTICALLY + 1;
  priv->next_size = b->segs[0].cap;
  priv->seg_with_space = 0;
}

void capnp_builder_set_max_seg_words(capnp_builder_t *b, size_t max_words) {
  if (b)
    b->max_seg_words = max_words;
}

void capnp_builder_free(capnp_builder_t *b) {
  uint32_t i;
  if (!b)
    return;
  {
    struct shared_block *r = shared_find(b);
    if (r && r->block) {
      free(r->block);
      for (i = 0; i < b->nsegs; i++)
        b->segs[i].data = NULL;
    }
    shared_drop(b);
  }
  for (i = 0; i < b->nsegs; i++)
    free(b->segs[i].data);
  builder_release_table(b);
  memset(b, 0, sizeof(*b));
}

uint32_t capnp_builder_nsegs(const capnp_builder_t *b) {
  return b ? b->nsegs : 0;
}

size_t capnp_builder_seg_words(const capnp_builder_t *b, uint32_t seg) {
  if (!b || seg >= b->nsegs)
    return 0;
  return b->segs[seg].words;
}

const uint8_t *capnp_builder_seg_data(const capnp_builder_t *b, uint32_t seg) {
  if (!b || seg >= b->nsegs)
    return NULL;
  return b->segs[seg].data;
}

int capnp_builder_root(capnp_builder_t *b, capnp_bptr_t *root) {
  uint32_t seg;
  size_t w;
  if (!b || !root || b->nsegs == 0 || b->segs[0].words != 0)
    return CAPNP_ERR_ARG;
  if (alloc_words(b, 1, &seg, &w) || seg != 0 || w != 0)
    return CAPNP_ERR_ALLOC;
  root->b = b;
  root->seg = 0;
  root->word = 0;
  return CAPNP_OK;
}

int capnp_builder_struct(const capnp_bptr_t *ptr, uint16_t dwords, uint16_t pwords,
                         capnp_bptr_t *body_out) {
  size_t n = (size_t)dwords + pwords;
  uint32_t body_seg;
  size_t body_word;
  int rc;
  capnp_bseg_t *seg;
  if (!ptr || !ptr->b)
    return CAPNP_ERR_ARG;
  if (ptr->seg >= ptr->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  seg = &ptr->b->segs[ptr->seg];
  if (ptr->word > seg->words)
    return CAPNP_ERR_BOUNDS;
  if (ptr->word >= seg->cap &&
      grow_exact(ptr->b, ptr->seg, ptr->word + 1))
    return CAPNP_ERR_BOUNDS;
  if (ptr->word < seg->words && drop_slot(ptr->b, ptr->seg, ptr->word))
    return CAPNP_ERR_KIND;
  if (n == 0) {
    /* encoding.html: zero-size struct is A=0 B=-1 C=D=0 (0xFFFFFFFC),
     * not offset 0 (that is a null pointer). */
    if (ptr->word >= seg->words)
      seg->words = ptr->word + 1;
    store_w(ptr->b, ptr->seg, ptr->word, capnp_wp_make_struct(-1, 0, 0));
    if (body_out) {
      body_out->b = ptr->b;
      body_out->seg = ptr->seg;
      body_out->word = ptr->word;
    }
    return CAPNP_OK;
  }
  if (alloc_for(ptr->b, ptr->seg, n, &body_seg, &body_word))
    return CAPNP_ERR_ALLOC;
  rc = write_struct_ptr(ptr->b, ptr->seg, ptr->word, body_seg, body_word,
                        dwords, pwords);
  if (rc)
    return rc;
  if (body_out) {
    body_out->b = ptr->b;
    body_out->seg = body_seg;
    body_out->word = body_word;
  }
  return CAPNP_OK;
}

size_t capnp_builder_struct_body(const capnp_bptr_t *struct_ptr) {
  uint64_t w;
  int32_t off;
  if (!struct_ptr || !struct_ptr->b || struct_ptr->seg >= struct_ptr->b->nsegs)
    return 0;
  w = capnp_load_le64(struct_ptr->b->segs[struct_ptr->seg].data +
                      struct_ptr->word * CAPNP_WORD_BYTES);
  if (capnp_wp_kind(w) == CAPNP_WK_FAR)
    return 0;
  off = capnp_wp_offset(w);
  return (size_t)((int64_t)struct_ptr->word + 1 + off);
}

/* Locate `width` bytes at byte_offset inside the segment capacity, or
 * inside its used words when `used` is set. A wrapped offset must fail
 * before any byte is stored. */
static int body_span_in(const capnp_bptr_t *body, uint32_t byte_offset,
                        size_t width, int used, uint8_t **out) {
  size_t base, abs, lim_bytes;
  if (!body || !body->b || width == 0)
    return CAPNP_ERR_ARG;
  if (body->seg >= body->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (body->word > SIZE_MAX / CAPNP_WORD_BYTES)
    return CAPNP_ERR_BOUNDS;
  base = body->word * CAPNP_WORD_BYTES;
  if ((size_t)byte_offset > SIZE_MAX - base)
    return CAPNP_ERR_BOUNDS;
  abs = base + (size_t)byte_offset;
  if (width > SIZE_MAX - abs)
    return CAPNP_ERR_BOUNDS;
  lim_bytes = (used ? body->b->segs[body->seg].words
                    : body->b->segs[body->seg].cap) *
              CAPNP_WORD_BYTES;
  if (abs + width > lim_bytes)
    return CAPNP_ERR_BOUNDS;
  *out = body->b->segs[body->seg].data + abs;
  return CAPNP_OK;
}

static int body_span(const capnp_bptr_t *body, uint32_t byte_offset,
                     size_t width, uint8_t **out) {
  return body_span_in(body, byte_offset, width, 0, out);
}

/* The getters read only the used words. C++ 1.6.1 has no builder past
 * them, and its data section check throws there. */
static int body_span_used(const capnp_bptr_t *body, uint32_t byte_offset,
                          size_t width, uint8_t **out) {
  return body_span_in(body, byte_offset, width, 1, out);
}

int capnp_builder_set_u8(const capnp_bptr_t *body, uint32_t byte_offset,
                         uint8_t value) {
  uint8_t *p;
  int rc = body_span(body, byte_offset, 1, &p);
  if (rc)
    return rc;
  *p = value;
  return CAPNP_OK;
}

int capnp_builder_set_u16(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint16_t value) {
  uint8_t *p;
  int rc = body_span(body, byte_offset, 2, &p);
  if (rc)
    return rc;
  p[0] = (uint8_t)value;
  p[1] = (uint8_t)(value >> 8);
  return CAPNP_OK;
}

int capnp_builder_set_u32(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint32_t value) {
  uint8_t *p;
  int rc = body_span(body, byte_offset, 4, &p);
  if (rc)
    return rc;
  capnp_store_le32(p, value);
  return CAPNP_OK;
}

int capnp_builder_set_u64(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint64_t value) {
  uint8_t *p;
  int rc = body_span(body, byte_offset, 8, &p);
  if (rc)
    return rc;
  capnp_store_le64(p, value);
  return CAPNP_OK;
}

int capnp_builder_set_f32(const capnp_bptr_t *body, uint32_t byte_offset,
                          float value) {
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  return capnp_builder_set_u32(body, byte_offset, bits);
}

int capnp_builder_set_f64(const capnp_bptr_t *body, uint32_t byte_offset,
                          double value) {
  uint64_t bits = 0;
  memcpy(&bits, &value, sizeof(bits));
  return capnp_builder_set_u64(body, byte_offset, bits);
}

int capnp_builder_slot(const capnp_bptr_t *body, uint16_t dwords,
                       uint16_t ptr_index, capnp_bptr_t *slot) {
  size_t pw;
  int rc;
  if (!slot)
    return CAPNP_ERR_ARG;
  if ((rc = slot_word_checked(body, dwords, ptr_index, &pw)) != CAPNP_OK)
    return rc;
  slot->b = body->b;
  slot->seg = body->seg;
  slot->word = pw;
  return CAPNP_OK;
}

int capnp_builder_clear_ptr(const capnp_bptr_t *body, uint16_t dwords,
                            uint16_t ptr_index) {
  size_t word;
  /* A pointer slot past the used length has not been written. Callers
   * clear groups whose pointer section sits further out than the words
   * allocated for the values they set, and that clear is a no-op. */
  if (!body || !body->b || body->seg >= body->b->nsegs)
    return CAPNP_ERR_ARG;
  if (body->word > SIZE_MAX - (size_t)dwords)
    return CAPNP_ERR_BOUNDS;
  word = body->word + (size_t)dwords;
  if (word > SIZE_MAX - (size_t)ptr_index)
    return CAPNP_ERR_BOUNDS;
  word += (size_t)ptr_index;
  if (word >= body->b->segs[body->seg].words)
    return CAPNP_OK;
  return clear_word(body->b, body->seg, word);
}

int capnp_builder_set_bool(const capnp_bptr_t *body, uint32_t bit_offset,
                           int value) {
  uint8_t bit, *p;
  int rc = body_span(body, bit_offset / 8u, 1, &p);
  if (rc)
    return rc;
  bit = (uint8_t)(1u << (bit_offset % 8u));
  if (value)
    *p |= bit;
  else
    *p &= (uint8_t)~bit;
  return CAPNP_OK;
}

/* Zero every word of a blob, except the first word when that word is the
 * pointer slot. The pointer is stored first and the payload is copied
 * onto its low bytes, so a blob that starts on its own pointer keeps
 * those bytes. */
static void zero_blob(capnp_builder_t *b, uint32_t seg, size_t word,
                      size_t nwords, int overlap) {
  if (!nwords)
    return;
  if (!overlap)
    memset(wbytes(b, seg, word), 0, nwords * CAPNP_WORD_BYTES);
  else if (nwords > 1)
    memset(wbytes(b, seg, word) + CAPNP_WORD_BYTES, 0,
           (nwords - 1) * CAPNP_WORD_BYTES);
}

static int write_text_at(capnp_builder_t *b, uint32_t slot_seg, size_t slot_word,
                         const char *text, size_t text_len) {
  size_t nbytes;
  size_t nwords;
  uint32_t start_seg;
  size_t start_word;
  int overlap;
  /* The terminating NUL is a list element. The longest text is
   * (1<<29)-2 bytes so the byte count, text_len + 1, fits in 29 bits.
   * Reject that length before allocating. */
  if (text_len >= (1u << 29) - 1u)
    return CAPNP_ERR_BOUNDS;
  nbytes = text_len + 1;
  nwords = (nbytes + 7) / 8;
  if (alloc_for(b, slot_seg, nwords, &start_seg, &start_word))
    return CAPNP_ERR_ALLOC;
  overlap = start_seg == slot_seg && start_word == slot_word;
  zero_blob(b, start_seg, start_word, nwords, overlap);
  if (write_list_ptr(b, slot_seg, slot_word, start_seg, start_word,
                     CAPNP_SZ_BYTE, (uint32_t)nbytes))
    return CAPNP_ERR_ALLOC;
  if (text_len && text)
    memcpy(wbytes(b, start_seg, start_word), text, text_len);
  return CAPNP_OK;
}

/* Write a capability pointer naming capTable entry `cap_index`. RPC
 * payloads carry capabilities this way: the pointer holds only the index
 * and the descriptor beside it says what the capability is. */
int capnp_builder_set_cap(const capnp_bptr_t *body, uint16_t dwords,
                          uint16_t ptr_index, uint32_t cap_index) {
  size_t ptr_word;
  int   rc = slot_word_checked(body, dwords, ptr_index, &ptr_word);
  if (rc)
    return rc;
  if (drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  {
    struct builder_side *s = side_get(body->b);
    if (!s)
      return CAPNP_ERR_ALLOC;
    store_w(body->b, body->seg, ptr_word, capnp_wp_make_cap(cap_index));
    if (cap_index >= s->ncaps && cap_index < UINT32_MAX)
      s->ncaps = cap_index + 1u;
  }
  return CAPNP_OK;
}

static uint64_t retarget_near(uint64_t w, size_t src_word, size_t dst_word) {
  int kind = capnp_wp_kind(w);
  if (kind == CAPNP_WK_STRUCT && capnp_wp_struct_dwords(w) == 0 &&
      capnp_wp_struct_pwords(w) == 0)
    return capnp_wp_make_struct(-1, 0, 0);
  {
    int32_t off =
        capnp_wp_offset(w) + (int32_t)src_word - (int32_t)dst_word;
    if (kind == CAPNP_WK_LIST)
      return capnp_wp_make_list(off, capnp_wp_list_esize(w),
                                capnp_wp_list_count(w));
    return capnp_wp_make_struct(off, capnp_wp_struct_dwords(w),
                                capnp_wp_struct_pwords(w));
  }
}

static int transfer_across(capnp_builder_t *b, uint32_t dst_seg,
                           size_t dst_word, uint32_t src_seg, size_t src_word,
                           uint64_t w) {
  int kind, rc;
  int32_t off;
  int64_t target;
  if (!w || src_seg == dst_seg)
    return 1;
  kind = capnp_wp_kind(w);
  if (kind != CAPNP_WK_STRUCT && kind != CAPNP_WK_LIST)
    return 1;
  off = capnp_wp_offset(w);
  target = (int64_t)src_word + 1 + (int64_t)off;
  if (target < 0)
    return -1;
  if (kind == CAPNP_WK_LIST)
    rc = write_list_ptr(b, dst_seg, dst_word, src_seg, (size_t)target,
                        capnp_wp_list_esize(w), capnp_wp_list_count(w));
  else
    rc = write_struct_ptr(b, dst_seg, dst_word, src_seg, (size_t)target,
                          capnp_wp_struct_dwords(w), capnp_wp_struct_pwords(w));
  if (rc)
    return -1;
  if (dst_word >= b->segs[dst_seg].words && dst_word < b->segs[dst_seg].cap)
    b->segs[dst_seg].words = dst_word + 1;
  if (src_word < b->segs[src_seg].words)
    store_w(b, src_seg, src_word, 0);
  return 0;
}

int capnp_builder_transfer_struct(const capnp_bptr_t *dst,
                                  const capnp_bptr_t *src, uint16_t dwords,
                                  uint16_t pwords) {
  uint16_t i;
  if (!dst || !src || !dst->b || !src->b)
    return CAPNP_ERR_ARG;
  if (dwords) {
    uint8_t *from, *to;
    if (body_span(src, 0, (size_t)dwords * 8u, &from) || !from)
      return CAPNP_ERR_BOUNDS;
    if (body_span(dst, 0, (size_t)dwords * 8u, &to) || !to)
      return CAPNP_ERR_BOUNDS;
    memcpy(to, from, (size_t)dwords * 8u);
  }
  for (i = 0; i < pwords; i++) {
    size_t sw, dw;
    uint64_t w;
    int kind;
    if (slot_word_checked(src, dwords, i, &sw) ||
        slot_word_checked(dst, dwords, i, &dw))
      return CAPNP_ERR_BOUNDS;
    if (dw < dst->b->segs[dst->seg].words && drop_slot(dst->b, dst->seg, dw))
      return CAPNP_ERR_KIND;
    w = 0;
    if (sw < src->b->segs[src->seg].words)
      w = load_w(src->b, src->seg, sw);
    kind = capnp_wp_kind(w);
    if (w && src->b == dst->b) {
      int tr = transfer_across(dst->b, dst->seg, dw, src->seg, sw, w);
      if (tr < 0)
        return CAPNP_ERR_ALLOC;
      if (tr == 0)
        continue;
    }
    if (w && src->seg == dst->seg &&
        (kind == CAPNP_WK_STRUCT || kind == CAPNP_WK_LIST))
      w = retarget_near(w, sw, dw);
    if (dw < dst->b->segs[dst->seg].cap)
      store_w(dst->b, dst->seg, dw, w);
    if (dw >= dst->b->segs[dst->seg].words && dw < dst->b->segs[dst->seg].cap)
      dst->b->segs[dst->seg].words = dw + 1;
    if (sw < src->b->segs[src->seg].words)
      store_w(src->b, src->seg, sw, 0);
  }
  return CAPNP_OK;
}

int capnp_builder_take_pointer(const capnp_bptr_t *dst, uint16_t dst_dw,
                               uint16_t dst_ix, const capnp_bptr_t *src,
                               uint16_t src_dw, uint16_t src_ix) {
  size_t sw, dw, raw;
  uint32_t dseg;
  uint64_t w;
  int kind;
  if (!dst || !src || !dst->b || !src->b)
    return CAPNP_ERR_ARG;
  if (slot_word_checked(src, src_dw, src_ix, &sw))
    return CAPNP_ERR_BOUNDS;
  if (dst->seg >= dst->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (dst->word > SIZE_MAX - (size_t)dst_dw ||
      dst->word + (size_t)dst_dw > SIZE_MAX - (size_t)dst_ix)
    return CAPNP_ERR_BOUNDS;
  raw = dst->word + (size_t)dst_dw + (size_t)dst_ix;
  dseg = dst->seg;
  if (raw >= dst->b->segs[dst->seg].cap) {
    if (alloc_words(dst->b, 1, &dseg, &dw))
      return CAPNP_ERR_ALLOC;
  } else if (slot_word_checked(dst, dst_dw, dst_ix, &dw)) {
    return CAPNP_ERR_BOUNDS;
  }
  if (dw < dst->b->segs[dseg].words && drop_slot(dst->b, dseg, dw))
    return CAPNP_ERR_KIND;
  w = 0;
  if (sw < src->b->segs[src->seg].words)
    w = load_w(src->b, src->seg, sw);
  kind = capnp_wp_kind(w);
  if (w && src->b == dst->b) {
    int tr = transfer_across(dst->b, dseg, dw, src->seg, sw, w);
    if (tr < 0)
      return CAPNP_ERR_ALLOC;
    if (tr == 0)
      return CAPNP_OK;
  }
  if (w && src->seg == dseg &&
      (kind == CAPNP_WK_STRUCT || kind == CAPNP_WK_LIST))
    w = retarget_near(w, sw, dw);
  if (dw < dst->b->segs[dseg].cap)
    store_w(dst->b, dseg, dw, w);
  if (dw >= dst->b->segs[dseg].words && dw < dst->b->segs[dseg].cap)
    dst->b->segs[dseg].words = dw + 1;
  if (sw < src->b->segs[src->seg].words)
    store_w(src->b, src->seg, sw, 0);
  return CAPNP_OK;
}

int capnp_builder_finish_orphan(capnp_orphan_t *o, const capnp_bptr_t *body,
                                uint16_t dwords, uint16_t pwords) {
  uint16_t i;
  size_t n = (size_t)dwords + pwords;
  int rc = CAPNP_OK;
  if (body && body->b && n) {
    for (i = 0; i < pwords; i++) {
      size_t w;
      if (slot_word_checked(body, dwords, i, &w))
        continue;
      if (w < body->b->segs[body->seg].words &&
          drop_slot(body->b, body->seg, w))
        rc = CAPNP_ERR_KIND;
    }
    if (body->seg < body->b->nsegs &&
        body->word + n <= body->b->segs[body->seg].words)
      memset(wbytes(body->b, body->seg, body->word), 0, n * CAPNP_WORD_BYTES);
  }
  if (o && o->live)
    orphan_retire(o);
  return rc;
}

static int text_outside(capnp_builder_t *b, const char *text, size_t text_len) {
  size_t nbytes, nwords, total, base, pad;
  uint32_t seg;
  int32_t off;
  if (!b || (!text && text_len))
    return CAPNP_ERR_ARG;
  if (!text)
    text = "";
  if (text_len >= (1u << 29) - 1u)
    return CAPNP_ERR_BOUNDS;
  nbytes = text_len + 1u;
  nwords = (nbytes + 7u) / 8u;
  if (nwords > SIZE_MAX - 1u)
    return CAPNP_ERR_BOUNDS;
  total = nwords + 1u;
  if (alloc_words(b, total, &seg, &base))
    return CAPNP_ERR_ALLOC;
  memset(wbytes(b, seg, base), 0, nwords * CAPNP_WORD_BYTES);
  if (text_len)
    memcpy(wbytes(b, seg, base), text, text_len);
  pad = base + nwords;
  off = (int32_t)((int64_t)base - (int64_t)pad - 1);
  store_w(b, seg, pad, capnp_wp_make_list(off, CAPNP_SZ_BYTE, (uint32_t)nbytes));
  return CAPNP_OK;
}

int capnp_builder_set_text(const capnp_bptr_t *body, uint16_t dwords,
                           uint16_t ptr_index, const char *text,
                           size_t text_len) {
  size_t ptr_word;
  int rc;
  if (!body || !body->b || !text)
    return CAPNP_ERR_ARG;
  if (body->seg >= body->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (body->word > SIZE_MAX - (size_t)dwords ||
      body->word + (size_t)dwords > SIZE_MAX - (size_t)ptr_index)
    return CAPNP_ERR_BOUNDS;
  ptr_word = body->word + (size_t)dwords + (size_t)ptr_index;
  if (ptr_word >= body->b->segs[body->seg].cap)
    return text_outside(body->b, text, text_len);
  rc = slot_word_checked(body, dwords, ptr_index, &ptr_word);
  if (rc)
    return rc;
  if (drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  return write_text_at(body->b, body->seg, ptr_word, text, text_len);
}

int capnp_builder_set_data(const capnp_bptr_t *body, uint16_t dwords,
                           uint16_t ptr_index, const uint8_t *data,
                           size_t data_len) {
  size_t nwords, ptr_word;
  uint32_t start_seg;
  size_t start_word;
  if (data_len > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (data_len && !data)
    return CAPNP_ERR_ARG;
  if (slot_word_checked(body, dwords, ptr_index, &ptr_word))
    return CAPNP_ERR_BOUNDS;
  if (drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  nwords = (data_len + 7u) / 8u;
  if (alloc_for(body->b, body->seg, nwords, &start_seg, &start_word))
    return CAPNP_ERR_ALLOC;
  {
    int overlap = start_seg == body->seg && start_word == ptr_word;
    zero_blob(body->b, start_seg, start_word, nwords, overlap);
  }
  if (write_list_ptr(body->b, body->seg, ptr_word, start_seg, start_word,
                     CAPNP_SZ_BYTE, (uint32_t)data_len))
    return CAPNP_ERR_ALLOC;
  if (data_len && data)
    memcpy(wbytes(body->b, start_seg, start_word), data, data_len);
  return CAPNP_OK;
}

/* Orphan blob: the bytes alone, with no landing pad in front. The pointer
 * write adds a pad in the blob's segment when one fits, and a two word
 * pad in a fresh segment when the blob filled its own. */
static int adopt_blob(capnp_builder_t *b, uint32_t slot_seg, size_t slot_word,
                      const uint8_t *bytes, size_t nbytes, int with_nul) {
  size_t total, nwords;
  uint32_t start_seg;
  size_t start_word;
  int overlap;
  if (with_nul) {
    if (nbytes >= (1u << 29) - 1u)
      return CAPNP_ERR_BOUNDS;
    total = nbytes + 1u;
  } else {
    if (nbytes > (size_t)CAPNP_BUILDER_MAX_SEGMENT_WORDS * CAPNP_WORD_BYTES)
      return CAPNP_ERR_BOUNDS;
    total = nbytes;
  }
  nwords = (total + 7u) / 8u;
  if (alloc_words(b, nwords, &start_seg, &start_word))
    return CAPNP_ERR_ALLOC;
  overlap = start_seg == slot_seg && start_word == slot_word;
  /* The bytes land first. When they cover the pointer word, releasing
   * that word reads them as a pointer, which is where an unknown kind
   * is refused. The pointer word is then stored in full. */
  if (nwords)
    memset(wbytes(b, start_seg, start_word), 0, nwords * CAPNP_WORD_BYTES);
  if (nbytes && bytes)
    memcpy(wbytes(b, start_seg, start_word), bytes, nbytes);
  if (overlap && drop_slot(b, slot_seg, slot_word))
    return CAPNP_ERR_KIND;
  if (write_list_ptr(b, slot_seg, slot_word, start_seg, start_word,
                     CAPNP_SZ_BYTE, (uint32_t)total))
    return CAPNP_ERR_ALLOC;
  if (!overlap && nbytes && bytes)
    memcpy(wbytes(b, start_seg, start_word), bytes, nbytes);
  return CAPNP_OK;
}

int capnp_builder_adopt_text(const capnp_bptr_t *body, uint16_t dwords,
                             uint16_t ptr_index, const char *text,
                             size_t text_len) {
  size_t ptr_word;
  int rc;
  if (!body || !body->b || !text)
    return CAPNP_ERR_ARG;
  if (body->seg >= body->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (body->word > SIZE_MAX - (size_t)dwords ||
      body->word + (size_t)dwords > SIZE_MAX - (size_t)ptr_index)
    return CAPNP_ERR_BOUNDS;
  ptr_word = body->word + (size_t)dwords + (size_t)ptr_index;
  if (ptr_word >= body->b->segs[body->seg].cap)
    return text_outside(body->b, text, text_len);
  rc = slot_word_checked(body, dwords, ptr_index, &ptr_word);
  if (rc)
    return rc;
  if (ptr_word < body->b->segs[body->seg].words &&
      drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  return adopt_blob(body->b, body->seg, ptr_word, (const uint8_t *)text,
                    text_len, 1);
}

int capnp_builder_adopt_data(const capnp_bptr_t *body, uint16_t dwords,
                             uint16_t ptr_index, const uint8_t *data,
                             size_t data_len) {
  size_t ptr_word;
  if (data_len && !data)
    return CAPNP_ERR_ARG;
  if (!body || !body->b)
    return CAPNP_ERR_ARG;
  if (slot_word_checked(body, dwords, ptr_index, &ptr_word))
    return CAPNP_ERR_BOUNDS;
  if (ptr_word < body->b->segs[body->seg].words &&
      drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  return adopt_blob(body->b, body->seg, ptr_word, data, data_len, 0);
}

static int set_list_prim(const capnp_bptr_t *body, uint16_t dwords,
                         uint16_t ptr_index, int esize, uint32_t nitems,
                         size_t elem_bytes, const void *items,
                         capnp_bptr_t *start, int wire_le) {
  size_t ptr_word, nbytes, nwords;
  uint32_t start_seg;
  size_t start_word;
  if (nitems > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (slot_word_checked(body, dwords, ptr_index, &ptr_word))
    return CAPNP_ERR_BOUNDS;
  if (drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  if (elem_bytes && (size_t)nitems > SIZE_MAX / elem_bytes)
    return CAPNP_ERR_BOUNDS;
  nbytes = (size_t)nitems * elem_bytes;
  nwords = (nbytes + 7) / 8;
  if (alloc_for(body->b, body->seg, nwords, &start_seg, &start_word))
    return CAPNP_ERR_ALLOC;
  if (nwords) {
    memset(wbytes(body->b, start_seg, start_word), 0,
           nwords * CAPNP_WORD_BYTES);
    if (items && nbytes) {
      /* Host-order elements are stored little-endian, 1 element at a time.
       * wire_le bytes are that encoding already, so those bytes are copied.
       * A 1-byte element is the same either way. A memcpy of host order is
       * only right on a little-endian host, so the other widths use the
       * little-endian stores. */
      uint8_t *dst = wbytes(body->b, start_seg, start_word);
      const uint8_t *src = (const uint8_t *)items;
      uint32_t i;
      if (wire_le || elem_bytes == 1) {
        memcpy(dst, items, nbytes);
      } else switch (elem_bytes) {
      case 2: {
        for (i = 0; i < nitems; i++) {
          uint16_t value;
          memcpy(&value, src + (size_t)i * 2, sizeof(value));
          capnp_store_le16(dst + (size_t)i * 2, value);
        }
        break;
      }
      case 4: {
        for (i = 0; i < nitems; i++) {
          uint32_t value;
          memcpy(&value, src + (size_t)i * 4, sizeof(value));
          capnp_store_le32(dst + (size_t)i * 4, value);
        }
        break;
      }
      case 8: {
        for (i = 0; i < nitems; i++) {
          uint64_t value;
          memcpy(&value, src + (size_t)i * 8, sizeof(value));
          capnp_store_le64(dst + (size_t)i * 8, value);
        }
        break;
      }
      default:
        return CAPNP_ERR_ARG;
      }
    }
  }
  if (start) {
    start->b = body->b;
    start->seg = start_seg;
    start->word = start_word;
  }
  if (nwords && start_seg == body->seg && start_word == ptr_word &&
      drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  return write_list_ptr(body->b, body->seg, ptr_word, start_seg, start_word,
                        esize, nitems);
}

int capnp_builder_set_list_u8(const capnp_bptr_t *body, uint16_t dwords,
                              uint16_t ptr_index, const uint8_t *items,
                              uint32_t nitems) {
  return set_list_prim(body, dwords, ptr_index, CAPNP_SZ_BYTE, nitems, 1, items,
                       NULL, 0);
}
int capnp_builder_set_list_u16(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const uint16_t *items,
                               uint32_t nitems) {
  return set_list_prim(body, dwords, ptr_index, CAPNP_SZ_TWO, nitems, 2, items,
                       NULL, 0);
}
int capnp_builder_set_list_u32(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const uint32_t *items,
                               uint32_t nitems) {
  return set_list_prim(body, dwords, ptr_index, CAPNP_SZ_FOUR, nitems, 4, items,
                       NULL, 0);
}
int capnp_builder_set_list_u64(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const uint64_t *items,
                               uint32_t nitems) {
  return set_list_prim(body, dwords, ptr_index, CAPNP_SZ_EIGHT, nitems, 8, items,
                       NULL, 0);
}
int capnp_builder_set_list_bytes(const capnp_bptr_t *body, uint16_t dwords,
                                 uint16_t ptr_index, int esize,
                                 const uint8_t *bytes, size_t nbytes,
                                 uint32_t nitems) {
  static const size_t width[] = {0, 0, 1, 2, 4, 8};
  size_t expect;
  if (!body || !body->b)
    return CAPNP_ERR_ARG;
  if (nbytes && !bytes)
    return CAPNP_ERR_ARG;
  if (esize == CAPNP_SZ_BIT) {
    size_t ptr_word, nwords;
    uint32_t start_seg;
    size_t start_word;
    uint8_t *dst;
    expect = ((size_t)nitems + 7u) / 8u;
    if (nbytes != expect || nitems > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
      return nitems > CAPNP_BUILDER_MAX_SEGMENT_WORDS ? CAPNP_ERR_BOUNDS
                                                      : CAPNP_ERR_ARG;
    if (slot_word_checked(body, dwords, ptr_index, &ptr_word))
      return CAPNP_ERR_BOUNDS;
    if (drop_slot(body->b, body->seg, ptr_word))
      return CAPNP_ERR_KIND;
    nwords = ((size_t)nitems + 63u) / 64u;
    if (alloc_for(body->b, body->seg, nwords, &start_seg, &start_word))
      return CAPNP_ERR_ALLOC;
    if (nwords) {
      dst = wbytes(body->b, start_seg, start_word);
      memset(dst, 0, nwords * CAPNP_WORD_BYTES);
      if (nbytes)
        memcpy(dst, bytes, nbytes);
      if ((nitems % 8u) && nbytes)
        dst[nbytes - 1] &= (uint8_t)((1u << (nitems % 8u)) - 1u);
    }
    return write_list_ptr(body->b, body->seg, ptr_word, start_seg, start_word,
                          CAPNP_SZ_BIT, nitems);
  }
  if (esize < CAPNP_SZ_BYTE || esize > CAPNP_SZ_EIGHT)
    return CAPNP_ERR_ARG;
  if (width[esize] == 0 || nitems > SIZE_MAX / width[esize])
    return CAPNP_ERR_BOUNDS;
  expect = (size_t)nitems * width[esize];
  if (nbytes != expect)
    return CAPNP_ERR_ARG;
  return set_list_prim(body, dwords, ptr_index, esize, nitems, width[esize],
                       bytes, NULL, 1);
}
int capnp_builder_set_list_f32(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const float *items,
                               uint32_t nitems) {
  return set_list_prim(body, dwords, ptr_index, CAPNP_SZ_FOUR, nitems, 4, items,
                       NULL, 0);
}
int capnp_builder_set_list_f64(const capnp_bptr_t *body, uint16_t dwords,
                               uint16_t ptr_index, const double *items,
                               uint32_t nitems) {
  return set_list_prim(body, dwords, ptr_index, CAPNP_SZ_EIGHT, nitems, 8, items,
                       NULL, 0);
}

int capnp_builder_set_list_bool(const capnp_bptr_t *body, uint16_t dwords,
                                uint16_t ptr_index, const uint8_t *items,
                                uint32_t nitems) {
  size_t ptr_word, nbytes, nwords;
  uint32_t start_seg, i;
  size_t start_word;
  if (nitems > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (slot_word_checked(body, dwords, ptr_index, &ptr_word))
    return CAPNP_ERR_BOUNDS;
  if (drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  nbytes = ((size_t)nitems + 7u) / 8u;
  nwords = (nbytes + 7u) / 8u;
  if (alloc_for(body->b, body->seg, nwords, &start_seg, &start_word))
    return CAPNP_ERR_ALLOC;
  if (nwords) {
    memset(wbytes(body->b, start_seg, start_word), 0,
           nwords * CAPNP_WORD_BYTES);
    if (items) {
      for (i = 0; i < nitems; i++) {
        if (items[i]) {
          size_t byte = start_word * CAPNP_WORD_BYTES + (size_t)(i / 8u);
          body->b->segs[start_seg].data[byte] |= (uint8_t)(1u << (i % 8u));
        }
      }
    }
  }
  return write_list_ptr(body->b, body->seg, ptr_word, start_seg, start_word,
                        CAPNP_SZ_BIT, nitems);
}

int capnp_builder_set_list_void(const capnp_bptr_t *body, uint16_t dwords,
                                uint16_t ptr_index, uint32_t nitems) {
  return set_list_prim(body, dwords, ptr_index, CAPNP_SZ_VOID, nitems, 0, NULL,
                       NULL, 0);
}

int capnp_builder_init_list(const capnp_bptr_t *body, uint16_t dwords,
                            uint16_t ptr_index, int esize, uint32_t nitems,
                            capnp_bptr_t *start) {
  static const size_t bytes[] = {0, 0, 1, 2, 4, 8};
  size_t ptr_word, nwords;
  uint32_t start_seg;
  size_t start_word;
  if (esize < CAPNP_SZ_VOID || esize > CAPNP_SZ_EIGHT)
    return CAPNP_ERR_ARG;
  if (esize != CAPNP_SZ_BIT)
    return set_list_prim(body, dwords, ptr_index, esize, nitems,
                         bytes[esize], NULL, start, 0);
  if (nitems > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (slot_word_checked(body, dwords, ptr_index, &ptr_word))
    return CAPNP_ERR_BOUNDS;
  if (drop_slot(body->b, body->seg, ptr_word))
    return CAPNP_ERR_KIND;
  nwords = ((size_t)nitems + 63u) / 64u;
  if (alloc_for(body->b, body->seg, nwords, &start_seg, &start_word))
    return CAPNP_ERR_ALLOC;
  if (nwords)
    memset(wbytes(body->b, start_seg, start_word), 0,
           nwords * CAPNP_WORD_BYTES);
  if (start) {
    start->b = body->b;
    start->seg = start_seg;
    start->word = start_word;
  }
  return write_list_ptr(body->b, body->seg, ptr_word, start_seg, start_word,
                        CAPNP_SZ_BIT, nitems);
}

int capnp_builder_set_list_text_n(const capnp_bptr_t *body, uint16_t dwords,
                                  uint16_t ptr_index,
                                  const char *const *items,
                                  const size_t *lengths, uint32_t nitems) {
  size_t list_ptr_word;
  uint32_t list_seg, i;
  size_t list_start;
  if (nitems > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (slot_word_checked(body, dwords, ptr_index, &list_ptr_word))
    return CAPNP_ERR_BOUNDS;
  if (drop_slot(body->b, body->seg, list_ptr_word))
    return CAPNP_ERR_KIND;
  if (alloc_for(body->b, body->seg, nitems, &list_seg, &list_start))
    return CAPNP_ERR_ALLOC;
  if (write_list_ptr(body->b, body->seg, list_ptr_word, list_seg, list_start,
                     CAPNP_SZ_PTR, nitems))
    return CAPNP_ERR_ALLOC;
  for (i = 0; i < nitems; i++) {
    const char *t = items[i] ? items[i] : "";
    size_t len = lengths ? lengths[i] : strlen(t);
    if (write_text_at(body->b, list_seg, list_start + i, t, len))
      return CAPNP_ERR_ALLOC;
  }
  return CAPNP_OK;
}

int capnp_builder_set_list_text(const capnp_bptr_t *body, uint16_t dwords,
                                uint16_t ptr_index, const char *const *items,
                                uint32_t nitems) {
  return capnp_builder_set_list_text_n(body, dwords, ptr_index, items, NULL,
                                       nitems);
}

size_t capnp_builder_ptr_word(size_t body_word, uint16_t dwords,
                              uint16_t ptr_index) {
  return body_word + dwords + ptr_index;
}

int capnp_builder_init_ptr_list(const capnp_bptr_t *body, uint16_t dwords,
                                uint16_t ptr_index, uint32_t nitems,
                                capnp_bptr_t *first) {
  size_t list_ptr_word;
  uint32_t list_seg;
  size_t list_start;
  if (nitems > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (slot_word_checked(body, dwords, ptr_index, &list_ptr_word))
    return CAPNP_ERR_BOUNDS;
  if (drop_slot(body->b, body->seg, list_ptr_word))
    return CAPNP_ERR_KIND;
  if (alloc_for(body->b, body->seg, nitems, &list_seg, &list_start))
    return CAPNP_ERR_ALLOC;
  if (nitems)
    memset(wbytes(body->b, list_seg, list_start), 0,
           (size_t)nitems * CAPNP_WORD_BYTES);
  if (write_list_ptr(body->b, body->seg, list_ptr_word, list_seg, list_start,
                     CAPNP_SZ_PTR, nitems))
    return CAPNP_ERR_ALLOC;
  if (first) {
    first->b = body->b;
    first->seg = list_seg;
    first->word = list_start;
  }
  return CAPNP_OK;
}

int capnp_builder_set_list_struct(const capnp_bptr_t *body, uint16_t dwords,
                                  uint16_t ptr_index, uint32_t nitems,
                                  uint16_t elem_dwords, uint16_t elem_pwords,
                                  capnp_bptr_t *first_elem) {
  size_t list_ptr_word, step, content_words, need;
  uint32_t tag_seg;
  size_t tag_word;
  if (nitems > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (slot_word_checked(body, dwords, ptr_index, &list_ptr_word))
    return CAPNP_ERR_BOUNDS;
  if (drop_slot(body->b, body->seg, list_ptr_word))
    return CAPNP_ERR_KIND;
  step = (size_t)elem_dwords + elem_pwords;
  if (step && (size_t)nitems > SIZE_MAX / step)
    return CAPNP_ERR_BOUNDS;
  content_words = (size_t)nitems * step;
  if (content_words > CAPNP_BUILDER_MAX_SEGMENT_WORDS ||
      content_words == SIZE_MAX)
    return CAPNP_ERR_BOUNDS;
  need = 1 + content_words;
  if (alloc_for(body->b, body->seg, need, &tag_seg, &tag_word))
    return CAPNP_ERR_ALLOC;
  store_w(body->b, tag_seg, tag_word,
          capnp_wp_make_struct((int32_t)nitems, elem_dwords, elem_pwords));
  if (write_list_ptr(body->b, body->seg, list_ptr_word, tag_seg, tag_word,
                     CAPNP_SZ_COMPOSITE, (uint32_t)content_words))
    return CAPNP_ERR_ALLOC;
  if (first_elem) {
    first_elem->b = body->b;
    first_elem->seg = tag_seg;
    first_elem->word = tag_word + 1;
  }
  return CAPNP_OK;
}

int capnp_builder_copy_ptr(capnp_bptr_t *slot, const capnp_ptr_t *src) {
  int rc = raw_slot_checked(slot);
  if (rc)
    return rc;
  if (drop_slot(slot->b, slot->seg, slot->word))
    return CAPNP_ERR_KIND;
  return capnp_copy_ptr_to_word(slot->b, slot->seg, slot->word, src, 0);
}

static uint64_t load_w(const capnp_builder_t *b, uint32_t seg, size_t word) {
  return capnp_load_le64(b->segs[seg].data + word * CAPNP_WORD_BYTES);
}

static int list_nwords(int esize, uint32_t count, size_t *out) {
  size_t n;
  switch (esize) {
  case CAPNP_SZ_VOID:
    n = 0;
    break;
  case CAPNP_SZ_BIT:
    n = (size_t)(count / 64u) + (count % 64u != 0);
    break;
  case CAPNP_SZ_BYTE:
    n = (size_t)(count / 8u) + (count % 8u != 0);
    break;
  case CAPNP_SZ_TWO:
    n = (size_t)(count / 4u) + (count % 4u != 0);
    break;
  case CAPNP_SZ_FOUR:
    n = (size_t)(count / 2u) + (count % 2u != 0);
    break;
  case CAPNP_SZ_EIGHT:
  case CAPNP_SZ_PTR:
    n = count;
    break;
  default:
    return CAPNP_ERR_KIND;
  }
  *out = n;
  return CAPNP_OK;
}

/* Words past s->words are allocated with calloc and reused as if they
 * were still zero. A reclaimed tail has to be cleared before the next
 * object is placed there. */
static void zero_words(capnp_builder_t *b, uint32_t seg, size_t start,
                       size_t n) {
  capnp_bseg_t *s;
  if (!b || n == 0 || seg >= b->nsegs)
    return;
  s = &b->segs[seg];
  if (start >= s->words)
    return;
  if (n > s->words - start)
    n = s->words - start;
  memset(s->data + start * CAPNP_WORD_BYTES, 0, n * CAPNP_WORD_BYTES);
}

/* A zero-word list may name the segment end, the way C++ allocate(0)
 * does. checkOffset treats that end as in bounds. Shrinking the segment
 * below the target makes the pointer past the end. */
static void note_zero_list(uint32_t content_seg, size_t content_word, int esize,
                           uint32_t count, uint32_t watch, size_t *pin) {
  size_t n = 0;
  if (esize == CAPNP_SZ_COMPOSITE)
    return;
  if (list_nwords(esize, count, &n) || n != 0)
    return;
  if (content_seg == watch && content_word > *pin)
    *pin = content_word;
}

static void walk_slot(capnp_builder_t *b, uint32_t seg, size_t word, int depth,
                      uint32_t watch, size_t *pin);

static void pin_end(uint32_t seg, size_t end, uint32_t watch, size_t *pin) {
  if (seg == watch && end > *pin)
    *pin = end;
}
static void walk_struct_ptrs(capnp_builder_t *b, uint32_t seg, size_t body,
                             uint16_t dw, uint16_t pw, int depth,
                             uint32_t watch, size_t *pin) {
  uint16_t i;
  if (seg >= b->nsegs)
    return;
  pin_end(seg, body + (size_t)dw + pw, watch, pin);
  for (i = 0; i < pw; i++) {
    size_t pwrd = body + (size_t)dw + i;
    if (pwrd < b->segs[seg].words)
      walk_slot(b, seg, pwrd, depth + 1, watch, pin);
  }
}

static void walk_list_body(capnp_builder_t *b, uint32_t seg, size_t start,
                           int esize, uint32_t count, int depth, uint32_t watch,
                           size_t *pin) {
  note_zero_list(seg, start, esize, count, watch, pin);
  if (seg >= b->nsegs)
    return;
  {
    size_t n = 0;
    if (esize != CAPNP_SZ_COMPOSITE && esize != CAPNP_SZ_VOID &&
        !list_nwords(esize, count, &n) && n)
      pin_end(seg, start + n, watch, pin);
  }
  if (esize == CAPNP_SZ_PTR) {
    uint32_t i;
    for (i = 0; i < count; i++) {
      size_t pwrd = start + i;
      if (pwrd < b->segs[seg].words)
        walk_slot(b, seg, pwrd, depth + 1, watch, pin);
    }
    return;
  }
  if (esize != CAPNP_SZ_COMPOSITE || start >= b->segs[seg].words)
    return;
  {
    uint64_t tag = load_w(b, seg, start);
    uint16_t dw, pw;
    size_t step, i, elems;
    if (capnp_wp_kind(tag) != CAPNP_WK_STRUCT)
      return;
    dw = capnp_wp_struct_dwords(tag);
    pw = capnp_wp_struct_pwords(tag);
    step = (size_t)dw + pw;
    elems = ((uint32_t)tag >> 2) & 0x1fffffffu;
    if (elems == 0)
      elems = step ? (size_t)count / step : 0;
    for (i = 0; i < elems; i++) {
      size_t base = start + 1u + i * step;
      walk_struct_ptrs(b, seg, base, dw, pw, depth, watch, pin);
    }
  }
}

static void walk_word(capnp_builder_t *b, uint32_t seg, size_t ptr_word,
                      uint64_t w, int depth, uint32_t watch, size_t *pin) {
  int kind;
  if (!b || depth > 64 || seg >= b->nsegs)
    return;
  kind = capnp_wp_kind(w);
  if (kind == CAPNP_WK_STRUCT || kind == CAPNP_WK_LIST) {
    int64_t at = (int64_t)ptr_word + 1 + capnp_wp_offset(w);
    if (at < 0)
      return;
    if (kind == CAPNP_WK_STRUCT) {
      uint16_t dw = capnp_wp_struct_dwords(w);
      uint16_t pw = capnp_wp_struct_pwords(w);
      if ((size_t)dw + pw == 0)
        return;
      if ((size_t)at >= b->segs[seg].words)
        return;
      walk_struct_ptrs(b, seg, (size_t)at, dw, pw, depth, watch, pin);
      return;
    }
    walk_list_body(b, seg, (size_t)at, capnp_wp_list_esize(w),
                   capnp_wp_list_count(w), depth, watch, pin);
    return;
  }
  if (kind != CAPNP_WK_FAR)
    return;
  if (capnp_wp_far_two(w)) {
    uint32_t pseg = capnp_wp_far_seg(w);
    uint32_t poff = capnp_wp_far_off(w);
    uint64_t pad, tag;
    uint32_t cseg;
    size_t coff;
    if (poff > UINT32_MAX - 1u || pseg >= b->nsegs ||
        (size_t)poff + 1u >= b->segs[pseg].words)
      return;
    pad = load_w(b, pseg, poff);
    tag = load_w(b, pseg, (size_t)poff + 1u);
    if (capnp_wp_kind(pad) != CAPNP_WK_FAR || capnp_wp_far_two(pad) ||
        capnp_wp_offset(tag) != 0)
      return;
    cseg = capnp_wp_far_seg(pad);
    coff = capnp_wp_far_off(pad);
    if (cseg >= b->nsegs)
      return;
    pin_end(pseg, (size_t)poff + 2u, watch, pin);
    pin_end(cseg, coff + 1u, watch, pin);
    if (capnp_wp_kind(tag) == CAPNP_WK_STRUCT) {
      uint16_t dw = capnp_wp_struct_dwords(tag);
      uint16_t pw = capnp_wp_struct_pwords(tag);
      if ((size_t)dw + pw == 0)
        return;
      if (coff >= b->segs[cseg].words)
        return;
      walk_struct_ptrs(b, cseg, coff, dw, pw, depth, watch, pin);
      return;
    }
    if (capnp_wp_kind(tag) == CAPNP_WK_LIST)
      walk_list_body(b, cseg, coff, capnp_wp_list_esize(tag),
                     capnp_wp_list_count(tag), depth, watch, pin);
    return;
  }
  {
    uint32_t tseg = capnp_wp_far_seg(w);
    size_t toff = capnp_wp_far_off(w);
    uint64_t landing;
    if (tseg >= b->nsegs || toff >= b->segs[tseg].words)
      return;
    pin_end(tseg, toff + 1u, watch, pin);
    landing = load_w(b, tseg, toff);
    walk_word(b, tseg, toff, landing, depth + 1, watch, pin);
  }
}

static void walk_slot(capnp_builder_t *b, uint32_t seg, size_t word, int depth,
                      uint32_t watch, size_t *pin) {
  if (!b || depth > 64 || seg >= b->nsegs || word >= b->segs[seg].words)
    return;
  pin_end(seg, word + 1u, watch, pin);
  walk_word(b, seg, word, load_w(b, seg, word), depth, watch, pin);
}

/* Highest word a live zero-word list names in `seg`. The segment must
 * stay at least this long so the target is not past the end. */
static size_t empty_list_pin(capnp_builder_t *b, uint32_t seg) {
  size_t pin = 0;
  if (!b || b->nsegs == 0 || b->segs[0].words == 0)
    return 0;
  walk_slot(b, 0, 0, 0, seg, &pin);
  return pin;
}

/* Highest word a live orphan occupies in `seg`, and whether any live
 * orphan names the segment. Retired orphans leave nothing behind, so a
 * disown/adopt loop does not stop later reclaims. */
static int orphan_seg_scan(capnp_builder_t *b, uint32_t seg, size_t *pin) {
  struct capnp_builder_priv *priv = builder_priv(b);
  uint32_t i;
  int live = 0;
  *pin = 0;
  if (!priv)
    return 0;
  for (i = 0; i < priv->norefs; i++) {
    const struct capnp_oref *rec = &priv->orefs[i];
    size_t n = 0;
    if (rec->seg != seg)
      continue;
    live = 1;
    if (rec->kind == CAPNP_PK_STRUCT)
      n = (size_t)rec->dwords + rec->pwords;
    else if (rec->kind == CAPNP_PK_LIST && rec->esize == CAPNP_SZ_COMPOSITE)
      n = (size_t)rec->count + 1u;
    else if (rec->kind == CAPNP_PK_LIST)
      list_nwords(rec->esize, rec->count, &n);
    if (n && rec->word + n > *pin)
      *pin = rec->word + n;
  }
  return live;
}

/* A segment in the shared block is a span of that one allocation.
 * Zeroed pad words stay there. The block is released with the builder. */
static int seg_in_block(const capnp_builder_t *b, uint32_t seg) {
  struct shared_block *r = shared_find(b);
  const uint8_t *p;
  if (!r || !r->block || !b || seg >= b->nsegs)
    return 0;
  p = b->segs[seg].data;
  return p && p >= r->block && p < r->block + r->block_cap;
}

/* Segment 0 holds the root. An emptied later segment at the end is a
 * malloc the message no longer needs unless a live orphan still names
 * it. Nothing else can: a pointer into it would need a word there. */
static void drop_empty_tail(capnp_builder_t *b) {
  size_t opin;
  while (b->nsegs > 1) {
    capnp_bseg_t *s = &b->segs[b->nsegs - 1u];
    if (s->words != 0 || orphan_seg_scan(b, b->nsegs - 1u, &opin))
      return;
    if (seg_in_block(b, b->nsegs - 1u))
      return;
    free(s->data);
    memset(s, 0, sizeof(*s));
    b->nsegs--;
  }
}

static void reclaim_tail(capnp_builder_t *b, uint32_t seg, size_t start,
                         size_t n) {
  capnp_bseg_t *s;
  size_t pin, opin, keep;
  int has_live;
  if (!b || n == 0 || seg >= b->nsegs)
    return;
  s = &b->segs[seg];
  if (start > s->words || n > s->words - start || start + n != s->words)
    return;
  zero_words(b, seg, start, n);
  /* A span of the shared block stays zeroed in place. The block is
   * released with the builder. */
  if (seg_in_block(b, seg))
    return;
  pin = empty_list_pin(b, seg);
  has_live = orphan_seg_scan(b, seg, &opin);
  if (opin > pin)
    pin = opin;
  /* A target equal to the word count is the segment end, which a
   * zero-word object may name. Do not move the end below that word. */
  keep = pin > start ? pin : start;
  if (keep > s->words)
    keep = s->words;
  s->words = keep;
  if (s->words == 0 && seg + 1u == b->nsegs && !has_live)
    drop_empty_tail(b);
}

enum {
  ZO_REF = 1,
  ZO_TAG = 2,
  ZO_ELTAG = 3,
  ZO_PAD = 4
};
enum {
  ZP_ENTER = 0,
  ZP_STRUCT = 3,
  ZP_PTRS = 4,
  ZP_COMP = 5
};
struct zo_frame {
  uint32_t seg;
  uint32_t word;
  uint32_t ptr_seg;
  uint32_t ptr;
  uint32_t index;
  uint32_t sub;
  uint32_t count;
  uint32_t aux;
  uint32_t pad_seg;
  uint32_t pad_word;
  uint64_t cur;
  uint8_t op;
  uint8_t phase;
  uint8_t pad_n;
  uint8_t have_cur;
  uint8_t checked;
};
struct zo_mark {
  uint32_t seg;
  uint32_t lo;
  uint32_t hi;
};
struct zo_ext {
  uint32_t seg;
  uint32_t start;
  uint32_t n;
};
struct zo {
  capnp_builder_t *b;
  size_t *lim;
  struct zo_frame *frames;
  size_t budget;
  size_t frames_bytes;
  uint32_t cap;
  uint32_t sp;
  int dry;
  int frames_heap;
  /* Overwrite records each zeroed span and reclaims a span only when
   * it is the live tail. Clear, disown, and orphan free leave reuse off. */
  struct zo_ext *exts;
  uint32_t enext;
  uint32_t ecap;
  int exts_heap;
  int reuse;
  /* Mark table for the no-allocation tail walk. It lives in this call. */
  struct zo_mark marks[64];
  int nmark;
  int pay_on;
  uint32_t pay_seg;
  uint32_t pay_word;
  size_t pay_n;
  int draining;
  int flush_req;
  uint32_t flush_parent;
};
/* Frames belong to this call. A few sit on the stack. A deeper acyclic
 * object maps a buffer up to the builder's own word count and unmaps it
 * before the walk returns, so the pages do not stay with the process.
 * ZO_FIT is the frame count at which a repeated pointer is a cycle. */
enum { ZO_FIT = 65, ZO_STACK = 4 };
static inline int zo_run(capnp_builder_t *b, uint32_t seg, size_t word);
static int zo_drain(struct zo *z, uint32_t seg, uint32_t word);
static void zo_frames_drop(struct zo *z) {
  if (z->frames_heap && z->frames && z->frames_bytes)
    munmap(z->frames, z->frames_bytes);
  z->frames = NULL;
  z->frames_heap = 0;
  z->frames_bytes = 0;
}
static int zo_frames_grow(struct zo *z) {
  uint32_t ncap;
  size_t bytes;
  struct zo_frame *grown;
  if ((size_t)z->cap >= z->budget)
    return CAPNP_ERR_DEPTH;
  if (z->cap > UINT32_MAX / 2u)
    ncap = UINT32_MAX;
  else
    ncap = z->cap * 2u;
  if ((size_t)ncap > z->budget)
    ncap = (uint32_t)z->budget;
  if (ncap <= z->cap)
    return CAPNP_ERR_DEPTH;
  bytes = (size_t)ncap * sizeof(*grown);
  if (bytes > SIZE_MAX - 4095u)
    return CAPNP_ERR_ALLOC;
  bytes = (bytes + 4095u) & ~(size_t)4095u;
  grown = (struct zo_frame *)mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (grown == MAP_FAILED)
    return CAPNP_ERR_ALLOC;
  if (z->sp)
    memcpy(grown, z->frames, (size_t)z->sp * sizeof(*grown));
  zo_frames_drop(z);
  z->frames = grown;
  z->cap = ncap;
  z->frames_bytes = bytes;
  z->frames_heap = 1;
  return CAPNP_OK;
}
static inline int zo_push(struct zo *z, struct zo_frame fr) {
  if (z->sp >= z->cap) {
    int rc = zo_frames_grow(z);
    /* With the heap exhausted, a struct(0,0,1) run finishes on the
     * mark table in this call. */
    if (rc == CAPNP_ERR_ALLOC) {
      if (z->draining)
        return CAPNP_ERR_DEPTH;
      z->draining = 1;
      rc = zo_drain(z, fr.seg, fr.word);
      z->draining = 0;
      return rc;
    }
    if (rc)
      return rc;
  }
  z->frames[z->sp++] = fr;
  return CAPNP_OK;
}
static inline struct zo_frame zo_fr(uint8_t op, uint32_t seg, uint32_t word) {
  struct zo_frame f;
  f.op = op;
  f.phase = ZP_ENTER;
  f.seg = seg;
  f.word = word;
  f.ptr_seg = 0;
  f.ptr = 0;
  f.index = 0;
  f.sub = 0;
  f.count = 0;
  f.aux = 0;
  f.cur = 0;
  f.pad_seg = 0;
  f.pad_word = 0;
  f.pad_n = 0;
  f.have_cur = 0;
  f.checked = 0;
  return f;
}
/* An inline composite is the tag word plus each element's data and
 * pointer words. The element count is the low 29 bits of the tag
 * offset. The list pointer's count is not that size. */
static int tag_composite_n(uint64_t tag, size_t *n) {
  uint32_t elems;
  size_t wpe;
  if (capnp_wp_kind(tag) != CAPNP_WK_STRUCT)
    return CAPNP_ERR_KIND;
  elems = (uint32_t)(((tag & 0xffffffffull) >> 2) & 0x1fffffffu);
  wpe = (size_t)capnp_wp_struct_dwords(tag) + capnp_wp_struct_pwords(tag);
  if (wpe != 0 && (size_t)elems > (SIZE_MAX - 1u) / wpe)
    return CAPNP_ERR_BOUNDS;
  *n = 1u + (size_t)elems * wpe;
  return CAPNP_OK;
}
static inline int span_ok(size_t lim, size_t cap, size_t start, size_t n) {
  if (n == 0)
    return CAPNP_OK;
  if (start > lim || n > lim - start || start > cap || n > cap - start)
    return CAPNP_ERR_BOUNDS;
  return CAPNP_OK;
}
__attribute__((noinline)) static int zo_zero_tail(struct zo *z, uint32_t seg, size_t start,
                                                 size_t n) {
  capnp_bseg_t *s = &z->b->segs[seg];
  size_t lim = z->lim[seg];
  size_t room;
  if (start >= lim || start >= s->cap || n > lim || n > s->cap)
    return CAPNP_ERR_BOUNDS;
  room = lim < s->cap ? lim : s->cap;
  n = room - start;
  if (n)
    memset(s->data + start * CAPNP_WORD_BYTES, 0, n * CAPNP_WORD_BYTES);
  return CAPNP_OK;
}
static int zo_note_ext(struct zo *z, uint32_t seg, size_t start, size_t n) {
  struct zo_ext *grown;
  uint32_t ncap;
  if (!z->reuse || z->dry || n == 0 || start > UINT32_MAX || n > UINT32_MAX)
    return CAPNP_OK;
  if (z->enext == z->ecap) {
    ncap = z->ecap ? z->ecap * 2u : 8u;
    if (ncap < z->ecap)
      return CAPNP_ERR_ALLOC;
    grown = (struct zo_ext *)malloc((size_t)ncap * sizeof(*grown));
    if (!grown)
      return CAPNP_ERR_ALLOC;
    if (z->enext)
      memcpy(grown, z->exts, (size_t)z->enext * sizeof(*grown));
    if (z->exts_heap)
      free(z->exts);
    z->exts = grown;
    z->ecap = ncap;
    z->exts_heap = 1;
  }
  z->exts[z->enext].seg = seg;
  z->exts[z->enext].start = (uint32_t)start;
  z->exts[z->enext].n = (uint32_t)n;
  z->enext++;
  return CAPNP_OK;
}
/* Zeroing a builder object leaves the segment's used length where it
 * is. Words already handed out stay allocated. */
static inline int zo_zero_span(struct zo *z, uint32_t seg, size_t start, size_t n) {
  capnp_bseg_t *s;
  int rc;
  if (n == 0)
    return CAPNP_OK;
  if (seg >= z->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  s = &z->b->segs[seg];
  if (span_ok(z->lim[seg], s->cap, start, n) == CAPNP_OK) {
    if (!z->dry)
      memset(s->data + start * CAPNP_WORD_BYTES, 0, n * CAPNP_WORD_BYTES);
    rc = zo_note_ext(z, seg, start, n);
    if (rc)
      return rc;
    return CAPNP_OK;
  }
  if (z->dry) {
    if (start >= z->lim[seg] || start >= s->cap || n > z->lim[seg] || n > s->cap)
      return CAPNP_ERR_BOUNDS;
    return CAPNP_OK;
  }
  return zo_zero_tail(z, seg, start, n);
}
static inline int zo_target(uint32_t word, int32_t off, uint32_t *out) {
  int64_t at = (int64_t)word + 1 + (int64_t)off;
  if (at < 0 || at > (int64_t)UINT32_MAX)
    return CAPNP_ERR_BOUNDS;
  *out = (uint32_t)at;
  return CAPNP_OK;
}
static int zo_reentry(struct zo *z, uint32_t seg, uint32_t word, uint64_t w) {
  uint32_t at, i;
  int kind = capnp_wp_kind(w);
  if (kind != CAPNP_WK_STRUCT && kind != CAPNP_WK_LIST)
    return 0;
  if (zo_target(word, capnp_wp_offset(w), &at))
    return 0;
  for (i = 0; i < z->sp; i++)
    if (z->frames[i].seg == seg && z->frames[i].word == word &&
        z->frames[i].ptr_seg == seg && z->frames[i].ptr == at)
      return 1;
  return 0;
}
/* A far word already on the stack, once ZO_FIT frames are in use, is a
 * cycle. The error is returned before any of those words are written.
 * A shorter cycle zeroes its pointer words. */
static int zo_deep_far(const struct zo *z, uint32_t seg, uint32_t word) {
  uint32_t i;
  if (z->sp < ZO_FIT)
    return 0;
  for (i = 0; i + 1u < z->sp; i++)
    if (z->frames[i].seg == seg && z->frames[i].word == word)
      return 1;
  return 0;
}
static inline int zo_struct_loop(struct zo *z, struct zo_frame *f);
static inline int zo_ptr_loop(struct zo *z, struct zo_frame *f);
static inline int zo_comp_loop(struct zo *z, struct zo_frame *f);
static inline int zo_begin_composite(struct zo *z, struct zo_frame *f);

static int zo_seg_fail(capnp_builder_t *b, uint32_t seg) {
  char msg[64];
  snprintf(msg, sizeof(msg), "invalid segment id; id.value = %u", seg);
  builder_fail(b, msg);
  return CAPNP_ERR_SEGMENT;
}

static int zo_note_other(capnp_builder_t *b, uint64_t w) {
  if ((w & 0xffffffffull) == 3ull) {
    struct builder_side *s = side_find(b);
    uint32_t index = (uint32_t)(w >> 32);
    uint32_t ncap = s ? s->ncaps : 0u;
    if (index >= ncap) {
      char msg[96];
      snprintf(msg, sizeof(msg),
               "expected index < capTable.size() [%u < %u]; "
               "Invalid capability descriptor in message.",
               index, ncap);
      builder_fail(b, msg);
      return CAPNP_ERR_KIND;
    }
    return CAPNP_OK;
  }
  builder_fail(b, "Unknown pointer type.");
  return CAPNP_ERR_KIND;
}

static int far_hop(const capnp_builder_t *b, uint64_t w, uint32_t *pad_seg,
                   size_t *pad_word, int *pad_n, uint32_t *to_seg,
                   size_t *to_word) {
  uint32_t lseg = capnp_wp_far_seg(w);
  uint32_t poff = capnp_wp_far_off(w);
  uint64_t pad;
  *pad_n = 0;
  if (lseg >= b->nsegs)
    return zo_seg_fail((capnp_builder_t *)b, lseg);
  if (capnp_wp_far_two(w)) {
    if (poff > UINT32_MAX - 1u || (size_t)poff + 1u >= b->segs[lseg].cap)
      return CAPNP_ERR_BOUNDS;
    pad = load_w(b, lseg, poff);
    *pad_seg = lseg;
    *pad_word = poff;
    *pad_n = 2;
    *to_seg = capnp_wp_far_seg(pad);
    *to_word = capnp_wp_far_off(pad);
    if (*to_seg >= b->nsegs)
      return zo_seg_fail((capnp_builder_t *)b, *to_seg);
    return CAPNP_OK;
  }
  if ((size_t)poff >= b->segs[lseg].cap)
    return CAPNP_ERR_BOUNDS;
  *pad_seg = lseg;
  *pad_word = poff;
  *pad_n = 1;
  *to_seg = lseg;
  *to_word = poff;
  return CAPNP_OK;
}
static int zo_marked(const struct zo *z, uint32_t seg, uint32_t word) {
  int i;
  for (i = 0; i < z->nmark; i++)
    if (z->marks[i].seg == seg && word >= z->marks[i].lo && word < z->marks[i].hi)
      return 1;
  return 0;
}
static int zo_frame_has(const struct zo *z, uint32_t seg, uint32_t word) {
  uint32_t i;
  for (i = 0; i < z->sp; i++)
    if (z->frames[i].seg == seg && z->frames[i].word == word)
      return 1;
  return 0;
}
static int zo_hit(const struct zo *z, uint32_t seg, uint32_t word) {
  return zo_marked(z, seg, word) || zo_frame_has(z, seg, word);
}
static int zo_mark_add(struct zo *z, uint32_t seg, uint32_t lo, uint32_t hi) {
  if (lo >= hi)
    return CAPNP_OK;
  if (z->nmark && z->marks[z->nmark - 1].seg == seg && z->marks[z->nmark - 1].hi == lo) {
    z->marks[z->nmark - 1].hi = hi;
    return CAPNP_OK;
  }
  if (z->nmark >= 64)
    return CAPNP_ERR_DEPTH;
  z->marks[z->nmark].seg = seg;
  z->marks[z->nmark].lo = lo;
  z->marks[z->nmark].hi = hi;
  z->nmark++;
  return CAPNP_OK;
}
static void zo_marks_clear(struct zo *z) {
  z->nmark = 0;
  z->pay_on = 0;
}
static int zo_flush_marks(struct zo *z) {
  int i, rc = CAPNP_OK;
  if (z->pay_on)
    rc = zo_zero_span(z, z->pay_seg, z->pay_word, z->pay_n);
  z->pay_on = 0;
  if (!rc && !z->dry) {
    for (i = 0; i < z->nmark; i++) {
      rc = zo_zero_span(z, z->marks[i].seg, z->marks[i].lo,
                        (size_t)z->marks[i].hi - z->marks[i].lo);
      if (rc)
        break;
    }
  }
  z->nmark = 0;
  return rc;
}
/* The heap could not hold another frame. Follow a struct(0,0,1) run
 * with the mark table above. A cycle is reported before the write. */
static int zo_walk_links(struct zo *z, uint32_t seg, uint32_t word, int *pushed) {
  uint64_t link = capnp_wp_make_struct(0, 0, 1);
  size_t budget = 0, guard = 0;
  uint32_t i;
  *pushed = 0;
  for (i = 0; i < z->b->nsegs; i++) {
    if (budget > SIZE_MAX - z->lim[i])
      return CAPNP_ERR_BOUNDS;
    budget += z->lim[i];
  }
  if (budget == 0)
    budget = 1;
  while (guard++ <= budget) {
    size_t lim;
    uint32_t at;
    uint64_t w;
    int kind;
    if (seg >= z->b->nsegs)
      return CAPNP_ERR_SEGMENT;
    lim = z->lim[seg];
    if ((size_t)word >= lim)
      return CAPNP_ERR_BOUNDS;
    if (zo_hit(z, seg, word))
      return CAPNP_ERR_DEPTH;
    at = word;
    while ((size_t)at < lim && load_w(z->b, seg, at) == link) {
      if (at != word && zo_hit(z, seg, at))
        return CAPNP_ERR_DEPTH;
      if (at == UINT32_MAX)
        return CAPNP_ERR_BOUNDS;
      at++;
    }
    if (at != word) {
      int rc = zo_mark_add(z, seg, word, at);
      if (rc)
        return rc;
    }
    if ((size_t)at >= lim)
      break;
    if (zo_hit(z, seg, at))
      return CAPNP_ERR_DEPTH;
    w = load_w(z->b, seg, at);
    {
      int rc = zo_mark_add(z, seg, at, at + 1u);
      if (rc)
        return rc;
    }
    if (w == 0)
      break;
    kind = capnp_wp_kind(w);
    if (kind == CAPNP_WK_STRUCT && capnp_wp_struct_pwords(w) == 0) {
      uint16_t dw = capnp_wp_struct_dwords(w);
      if (dw != 0) {
        uint32_t t;
        int rc = zo_target(at, capnp_wp_offset(w), &t);
        if (rc)
          return rc;
        if (z->pay_on)
          return CAPNP_ERR_DEPTH;
        z->pay_on = 1;
        z->pay_seg = seg;
        z->pay_word = t;
        z->pay_n = dw;
      }
      break;
    }
    if (kind == CAPNP_WK_LIST) {
      int es = capnp_wp_list_esize(w);
      size_t n = 0;
      uint32_t t;
      int rc;
      if (es == CAPNP_SZ_VOID)
        break;
      if (es >= CAPNP_SZ_BIT && es <= CAPNP_SZ_EIGHT) {
        if (list_nwords(es, capnp_wp_list_count(w), &n))
          return CAPNP_ERR_KIND;
        if (n == 0)
          break;
        rc = zo_target(at, capnp_wp_offset(w), &t);
        if (rc)
          return rc;
        if (z->pay_on)
          return CAPNP_ERR_DEPTH;
        z->pay_on = 1;
        z->pay_seg = seg;
        z->pay_word = t;
        z->pay_n = n;
        break;
      }
      z->flush_req = 1;
      z->flush_parent = z->sp - 1u;
      *pushed = 1;
      rc = zo_push(z, zo_fr(ZO_REF, seg, at));
      if (rc) {
        z->flush_req = 0;
        zo_marks_clear(z);
      }
      return rc;
    }
    if (kind == CAPNP_WK_STRUCT) {
      int rc;
      z->flush_req = 1;
      z->flush_parent = z->sp - 1u;
      *pushed = 1;
      rc = zo_push(z, zo_fr(ZO_REF, seg, at));
      if (rc) {
        z->flush_req = 0;
        zo_marks_clear(z);
      }
      return rc;
    }
    if (kind == CAPNP_WK_FAR) {
      uint32_t ps, ts;
      size_t pw, tw;
      int pn = 0;
      int rc = far_hop(z->b, w, &ps, &pw, &pn, &ts, &tw);
      if (rc)
        return rc;
      if (pn == 2) {
        uint64_t tag;
        int tk;
        if ((size_t)pw + 1u >= z->lim[ps])
          return CAPNP_ERR_BOUNDS;
        tag = load_w(z->b, ps, (size_t)pw + 1u);
        tk = capnp_wp_kind(tag);
        if (tk == CAPNP_WK_FAR || tk == CAPNP_WK_CAP)
          return CAPNP_ERR_KIND;
        rc = zo_mark_add(z, ps, (uint32_t)pw, (uint32_t)pw + 2u);
        if (rc)
          return rc;
        if (ts >= z->b->nsegs || tw >= z->lim[ts])
          return CAPNP_ERR_BOUNDS;
        if (zo_hit(z, ts, (uint32_t)tw))
          return CAPNP_ERR_DEPTH;
        if (tag == link) {
          seg = ts;
          word = (uint32_t)tw;
          continue;
        }
        if (tk == CAPNP_WK_STRUCT && capnp_wp_struct_pwords(tag) == 0) {
          uint16_t dw = capnp_wp_struct_dwords(tag);
          if (dw != 0) {
            if (z->pay_on)
              return CAPNP_ERR_DEPTH;
            z->pay_on = 1;
            z->pay_seg = ts;
            z->pay_word = (uint32_t)tw;
            z->pay_n = dw;
          }
          break;
        }
        z->flush_req = 1;
        z->flush_parent = z->sp - 1u;
        *pushed = 1;
        rc = zo_push(z, zo_fr(ZO_TAG, ps, (uint32_t)pw + 1u));
        if (rc) {
          z->flush_req = 0;
          zo_marks_clear(z);
        }
        return rc;
      }
      if ((size_t)pw >= z->lim[ps])
        return CAPNP_ERR_BOUNDS;
      if (zo_hit(z, ps, (uint32_t)pw))
        return CAPNP_ERR_DEPTH;
      seg = ps;
      word = (uint32_t)pw;
      continue;
    }
    return CAPNP_ERR_KIND;
  }
  if (guard > budget)
    return CAPNP_ERR_DEPTH;
  return zo_flush_marks(z);
}
static int zo_drain(struct zo *z, uint32_t seg, uint32_t word) {
  int pushed = 0;
  int rc;
  int saved = z->dry;
  z->dry = 1;
  zo_marks_clear(z);
  z->flush_req = 0;
  rc = zo_walk_links(z, seg, word, &pushed);
  if (pushed && z->sp > 0)
    z->sp--;
  zo_marks_clear(z);
  z->flush_req = 0;
  z->dry = saved;
  if (rc || pushed)
    return rc ? rc : CAPNP_ERR_DEPTH;
  pushed = 0;
  rc = zo_walk_links(z, seg, word, &pushed);
  if (pushed && z->sp > 0)
    z->sp--;
  z->flush_req = 0;
  zo_marks_clear(z);
  return rc;
}
static inline int zo_pop(struct zo *z) {
  struct zo_frame *f = &z->frames[z->sp - 1u];
  int rc = CAPNP_OK;
  if (f->pad_n)
    rc = zo_zero_span(z, f->pad_seg, f->pad_word, f->pad_n);
  z->sp--;
  return rc;
}
/* Kind other ends this frame. A capability index that is in the table
 * pops the frame. An unknown pointer or an index outside the table
 * returns the error and drops the frame with no write. */
static int zo_terminal(struct zo *z, uint64_t w) {
  int cr = zo_note_other(z->b, w);
  if (cr) {
    if (z->sp)
      z->sp--;
    return cr;
  }
  return zo_pop(z);
}
enum { ZO_CYCLE = -1 };
static int zo_bad_target(struct zo *z, uint32_t seg, size_t word, uint64_t w) {
  int kind;
  if (w == 0)
    return CAPNP_OK;
  kind = capnp_wp_kind(w);
  if (kind == CAPNP_WK_LIST && capnp_wp_list_esize(w) == CAPNP_SZ_COMPOSITE) {
    uint32_t at;
    uint64_t et;
    if (zo_target((uint32_t)word, capnp_wp_offset(w), &at))
      return CAPNP_OK;
    if (seg >= z->b->nsegs || (size_t)at >= z->lim[seg])
      return CAPNP_OK;
    et = load_w(z->b, seg, at);
    if (capnp_wp_kind(et) != CAPNP_WK_STRUCT)
      return CAPNP_ERR_KIND;
    return CAPNP_OK;
  }
  if (kind == CAPNP_WK_STRUCT || kind == CAPNP_WK_LIST || kind == CAPNP_WK_FAR)
    return CAPNP_OK;
  return zo_note_other(z->b, w);
}
static int zo_chain_ok(struct zo *z, uint64_t w, uint32_t seg, size_t word,
                       uint32_t origin_seg, size_t origin_word) {
  size_t prev_word = word;
  uint32_t prev_seg = seg;
  size_t hops = 0;
  size_t budget = 0;
  uint32_t i;
  for (i = 0; i < z->b->nsegs; i++) {
    if (budget > SIZE_MAX - z->lim[i])
      return CAPNP_ERR_BOUNDS;
    budget += z->lim[i];
  }
  if (budget == 0)
    budget = 1;
  while (capnp_wp_kind(w) == CAPNP_WK_FAR) {
    uint32_t pseg, to_seg;
    size_t pword, to_word;
    int pn = 0;
    int rc;
    if (++hops > budget)
      return ZO_CYCLE;
    rc = far_hop(z->b, w, &pseg, &pword, &pn, &to_seg, &to_word);
    if (rc)
      return rc;
    if (pn == 2) {
      uint64_t tag;
      int tk;
      if ((size_t)pword + 1u >= z->lim[pseg])
        return CAPNP_ERR_BOUNDS;
      tag = load_w(z->b, pseg, (size_t)pword + 1u);
      tk = capnp_wp_kind(tag);
      if (tk == CAPNP_WK_FAR || tk == CAPNP_WK_CAP)
        return zo_note_other(z->b, tag);
      if (tk == CAPNP_WK_LIST &&
          capnp_wp_list_esize(tag) == CAPNP_SZ_COMPOSITE &&
          to_seg < z->b->nsegs && to_word < z->lim[to_seg]) {
        uint64_t et = load_w(z->b, to_seg, to_word);
        if (capnp_wp_kind(et) != CAPNP_WK_STRUCT)
          return CAPNP_ERR_KIND;
      }
      return CAPNP_OK;
    }
    if ((pseg == origin_seg && pword == origin_word) ||
        (pseg == prev_seg && pword == prev_word))
      return ZO_CYCLE;
    if ((size_t)pword >= z->lim[pseg])
      return CAPNP_ERR_BOUNDS;
    prev_seg = seg;
    prev_word = word;
    seg = pseg;
    word = pword;
    w = load_w(z->b, seg, word);
  }
  return zo_bad_target(z, seg, word, w);
}
static int zo_cycle_zero(struct zo *z, uint32_t *seg, size_t *word) {
  for (;;) {
    uint64_t live;
    uint32_t ps, ts;
    size_t pw, tw;
    int pn = 0;
    int rc;
    if (*seg >= z->b->nsegs || *word >= z->lim[*seg])
      return CAPNP_ERR_BOUNDS;
    live = load_w(z->b, *seg, *word);
    if (live == 0 || capnp_wp_kind(live) != CAPNP_WK_FAR || capnp_wp_far_two(live))
      return CAPNP_OK;
    rc = zo_zero_span(z, *seg, *word, 1);
    if (rc)
      return rc;
    rc = far_hop(z->b, live, &ps, &pw, &pn, &ts, &tw);
    if (rc)
      return rc;
    *seg = ts;
    *word = tw;
  }
}

static inline int zo_ref(struct zo *z, struct zo_frame *f) {
  for (;;) {
    uint64_t w;
    int kind;
    if (f->have_cur) {
      w = f->cur;
      f->have_cur = 0;
    } else {
      if (f->seg >= z->b->nsegs)
        return CAPNP_ERR_SEGMENT;
      if ((size_t)f->word >= z->lim[f->seg])
        return CAPNP_ERR_BOUNDS;
      w = load_w(z->b, f->seg, f->word);
    }
    kind = capnp_wp_kind(w);
    /* A struct or list with no words has no body. The offset is left
     * alone and this frame is done. */
    if (kind == CAPNP_WK_STRUCT) {
      if (capnp_wp_struct_dwords(w) == 0 && capnp_wp_struct_pwords(w) == 0)
        return zo_pop(z);
    } else if (kind == CAPNP_WK_LIST) {
      int es = capnp_wp_list_esize(w);
      if (es == CAPNP_SZ_VOID)
        return zo_pop(z);
      if (es == CAPNP_SZ_PTR) {
        if (capnp_wp_list_count(w) == 0)
          return zo_pop(z);
      } else if (es >= CAPNP_SZ_BIT && es <= CAPNP_SZ_EIGHT) {
        size_t n = 0;
        if (list_nwords(es, capnp_wp_list_count(w), &n))
          return CAPNP_ERR_KIND;
        if (n == 0)
          return zo_pop(z);
      }
    }
    if (kind == CAPNP_WK_STRUCT || kind == CAPNP_WK_LIST) {
      uint32_t at;
      int rc = zo_target(f->word, capnp_wp_offset(w), &at);
      if (rc)
        return rc;
      f->op = ZO_TAG;
      f->phase = ZP_ENTER;
      f->ptr_seg = f->seg;
      f->ptr = at;
      f->index = 0;
      f->sub = 0;
      f->count = 0;
      f->aux = 0;
      return CAPNP_OK;
    }
    if (kind == CAPNP_WK_FAR) {
      uint32_t pseg, to_seg;
      size_t pword, to_word;
      int pn = 0;
      int rc = far_hop(z->b, w, &pseg, &pword, &pn, &to_seg, &to_word);
      if (rc)
        return rc;
      if (pn == 2) {
        uint64_t tag;
        int tk;
        if ((size_t)pword + 1u >= z->lim[pseg])
          return CAPNP_ERR_BOUNDS;
        tag = load_w(z->b, pseg, (size_t)pword + 1u);
        tk = capnp_wp_kind(tag);
        if (tk == CAPNP_WK_FAR || tk == CAPNP_WK_CAP)
          return CAPNP_ERR_KIND;
        f->pad_seg = pseg;
        f->pad_word = (uint32_t)pword;
        f->pad_n = 2;
        f->op = ZO_TAG;
        f->phase = ZP_ENTER;
        f->seg = pseg;
        f->word = (uint32_t)pword + 1u;
        f->ptr_seg = to_seg;
        f->ptr = (uint32_t)to_word;
        f->index = 0;
        f->sub = 0;
        f->count = 0;
        f->aux = 0;
        f->have_cur = 0;
        return CAPNP_OK;
      }
      {
        uint64_t next;
        int nk;
        if ((size_t)pword >= z->lim[pseg])
          return CAPNP_ERR_BOUNDS;
        next = load_w(z->b, pseg, pword);
        nk = capnp_wp_kind(next);
        if (nk == CAPNP_WK_FAR) {
          uint32_t ps2, ts2;
          size_t pw2, tw2;
          int pn2 = 0;
          int pr = CAPNP_OK;
          if (!f->checked) {
            pr = zo_chain_ok(z, next, pseg, pword, f->seg, f->word);
            if (pr == CAPNP_OK)
              f->checked = 1;
            else if (pr == ZO_CYCLE) {
              uint32_t cs = pseg;
              size_t cw = pword;
              if (z->sp >= ZO_FIT)
                return CAPNP_ERR_DEPTH;
              rc = zo_cycle_zero(z, &cs, &cw);
              if (rc)
                return rc;
              f->seg = cs;
              f->word = (uint32_t)cw;
              f->have_cur = 0;
              continue;
            } else
              return pr;
          }
          rc = far_hop(z->b, next, &ps2, &pw2, &pn2, &ts2, &tw2);
          if (rc)
            return rc;
          if (pn2 == 2) {
            uint64_t tag2;
            if ((size_t)pw2 + 1u >= z->lim[ps2])
              return CAPNP_ERR_BOUNDS;
            tag2 = load_w(z->b, ps2, (size_t)pw2 + 1u);
            if (capnp_wp_kind(tag2) == CAPNP_WK_FAR ||
                capnp_wp_kind(tag2) == CAPNP_WK_CAP) {
              /* A far or capability tag is not the object. Stop before
               * any landing pad is written. */
              int cr = zo_note_other(z->b, tag2);
              if (!cr) {
                builder_fail(z->b, "Unexpected OTHER pointer.");
                cr = CAPNP_ERR_KIND;
              }
              if (z->sp)
                z->sp--;
              return cr;
            }
          }
          if (zo_deep_far(z, pseg, (uint32_t)pword))
            return CAPNP_ERR_DEPTH;
          /* This frame zeroes the landing after the child returns.
           * The child keeps the landing word read above, so a body
           * that occupies an earlier landing still clears that pad. */
          f->pad_seg = pseg;
          f->pad_word = (uint32_t)pword;
          f->pad_n = 1;
          f->op = ZO_PAD;
          f->checked = 0;
          {
            struct zo_frame child = zo_fr(ZO_REF, pseg, (uint32_t)pword);
            child.have_cur = 1;
            child.cur = next;
            child.checked = 1;
            return zo_push(z, child);
          }
        }
        if (nk == CAPNP_WK_CAP) {
          int cr = zo_note_other(z->b, next);
          if (cr) {
            if (z->sp)
              z->sp--;
            return cr;
          }
        }
        if (zo_deep_far(z, pseg, (uint32_t)pword))
          return CAPNP_ERR_DEPTH;
        f->pad_seg = pseg;
        f->pad_word = (uint32_t)pword;
        f->pad_n = 1;
        f->seg = pseg;
        f->word = (uint32_t)pword;
        f->have_cur = 0;
        continue;
      }
    }
    return zo_terminal(z, w);
  }
}

static inline int zo_tag(struct zo *z, struct zo_frame *f) {
  uint64_t w;
  int kind;
  if (f->phase == ZP_STRUCT)
    return zo_struct_loop(z, f);
  if (f->phase == ZP_PTRS)
    return zo_ptr_loop(z, f);
  if (f->phase == ZP_COMP)
    return zo_comp_loop(z, f);
  if (f->seg >= z->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if ((size_t)f->word >= z->lim[f->seg])
    return CAPNP_ERR_BOUNDS;
  w = load_w(z->b, f->seg, f->word);
  kind = capnp_wp_kind(w);
  if (kind == CAPNP_WK_STRUCT) {
    f->aux = capnp_wp_struct_dwords(w);
    f->count = capnp_wp_struct_pwords(w);
    f->index = 0;
    f->phase = ZP_STRUCT;
    return zo_struct_loop(z, f);
  }
  if (kind == CAPNP_WK_LIST) {
    int es = capnp_wp_list_esize(w);
    if (es == CAPNP_SZ_VOID) {
      return zo_pop(z);
    }
    if (es >= CAPNP_SZ_BIT && es <= CAPNP_SZ_EIGHT) {
      size_t n = 0;
      int rc;
      if (list_nwords(es, capnp_wp_list_count(w), &n))
        return CAPNP_ERR_KIND;
      rc = zo_zero_span(z, f->ptr_seg, f->ptr, n);
      if (rc)
        return rc;
      return zo_pop(z);
    }
    if (es == CAPNP_SZ_PTR) {
      f->count = capnp_wp_list_count(w);
      f->index = 0;
      f->phase = ZP_PTRS;
      return zo_ptr_loop(z, f);
    }
    if (es == CAPNP_SZ_COMPOSITE)
      return zo_begin_composite(z, f);
    return CAPNP_ERR_KIND;
  }
  return CAPNP_ERR_KIND;
}
static inline int zo_struct_loop(struct zo *z, struct zo_frame *f) {
  if (f->count) {
    size_t ps = (size_t)f->ptr + (size_t)f->aux;
    capnp_bseg_t *s;
    if (f->ptr_seg >= z->b->nsegs)
      return CAPNP_ERR_SEGMENT;
    if (ps < (size_t)f->ptr)
      return CAPNP_ERR_BOUNDS;
    s = &z->b->segs[f->ptr_seg];
    if (span_ok(z->lim[f->ptr_seg], s->cap, ps, f->count))
      return CAPNP_ERR_BOUNDS;
  }
  while (f->index < f->count) {
    size_t pw;
    uint64_t w;
    if (f->ptr_seg >= z->b->nsegs)
      return CAPNP_ERR_SEGMENT;
    pw = (size_t)f->ptr + (size_t)f->aux + (size_t)f->index;
    if (pw >= z->lim[f->ptr_seg])
      return CAPNP_ERR_BOUNDS;
    w = load_w(z->b, f->ptr_seg, pw);
    f->index++;
    if (zo_reentry(z, f->ptr_seg, (uint32_t)pw, w)) {
      if (z->sp >= ZO_FIT)
        return CAPNP_ERR_DEPTH;
      continue;
    }
    return zo_push(z, zo_fr(ZO_REF, f->ptr_seg, (uint32_t)pw));
  }
  {
    uint64_t tag;
    size_t n;
    int rc;
    if (f->seg >= z->b->nsegs || (size_t)f->word >= z->lim[f->seg])
      return CAPNP_ERR_BOUNDS;
    tag = load_w(z->b, f->seg, f->word);
    n = (size_t)capnp_wp_struct_dwords(tag) + capnp_wp_struct_pwords(tag);
    rc = zo_zero_span(z, f->ptr_seg, f->ptr, n);
    if (rc)
      return rc;
    return zo_pop(z);
  }
}
static inline int zo_ptr_loop(struct zo *z, struct zo_frame *f) {
  if (f->count) {
    capnp_bseg_t *s;
    if (f->ptr_seg >= z->b->nsegs)
      return CAPNP_ERR_SEGMENT;
    s = &z->b->segs[f->ptr_seg];
    /* The whole element range is checked against the allocation
     * first. A slot past the allocation returns an error with the
     * list still intact. */
    if (span_ok(z->lim[f->ptr_seg], s->cap, f->ptr, f->count))
      return CAPNP_ERR_BOUNDS;
  }
  while (f->index < f->count) {
    size_t pw;
    uint64_t w;
    if (f->ptr_seg >= z->b->nsegs)
      return CAPNP_ERR_SEGMENT;
    pw = (size_t)f->ptr + (size_t)f->index;
    if (pw >= z->lim[f->ptr_seg])
      return CAPNP_ERR_BOUNDS;
    w = load_w(z->b, f->ptr_seg, pw);
    f->index++;
    if (zo_reentry(z, f->ptr_seg, (uint32_t)pw, w)) {
      if (z->sp >= ZO_FIT)
        return CAPNP_ERR_DEPTH;
      continue;
    }
    return zo_push(z, zo_fr(ZO_REF, f->ptr_seg, (uint32_t)pw));
  }
  {
    int rc = zo_zero_span(z, f->ptr_seg, f->ptr, f->count);
    if (rc)
      return rc;
    return zo_pop(z);
  }
}

static inline int zo_begin_composite(struct zo *z, struct zo_frame *f) {
  uint64_t et;
  uint32_t ds, pc;
  if (f->ptr_seg >= z->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if ((size_t)f->ptr >= z->lim[f->ptr_seg])
    return CAPNP_ERR_BOUNDS;
  et = load_w(z->b, f->ptr_seg, f->ptr);
  if (capnp_wp_kind(et) != CAPNP_WK_STRUCT)
    return CAPNP_ERR_KIND;
  ds = capnp_wp_struct_dwords(et);
  pc = capnp_wp_struct_pwords(et);
  f->aux = ds | (pc << 16);
  f->count = (uint32_t)((et & 0xffffffffull) >> 2) & 0x1fffffffu;
  f->index = 0;
  f->sub = 0;
  f->phase = ZP_COMP;
  return zo_comp_loop(z, f);
}
static inline int zo_comp_loop(struct zo *z, struct zo_frame *f) {
  uint32_t ds = f->aux & 0xffffu;
  uint32_t pc = f->aux >> 16;
  {
    size_t n = 0;
    capnp_bseg_t *s;
    uint64_t et;
    int tr;
    if (f->ptr_seg >= z->b->nsegs)
      return CAPNP_ERR_SEGMENT;
    if ((size_t)f->ptr >= z->lim[f->ptr_seg])
      return CAPNP_ERR_BOUNDS;
    et = load_w(z->b, f->ptr_seg, f->ptr);
    tr = tag_composite_n(et, &n);
    if (tr)
      return tr;
    s = &z->b->segs[f->ptr_seg];
    if (span_ok(z->lim[f->ptr_seg], s->cap, f->ptr, n))
      return CAPNP_ERR_BOUNDS;
  }
  if (pc > 0) {
    while (f->index < f->count) {
      size_t step = (size_t)ds + (size_t)pc;
      size_t pos;
      uint64_t w;
      if (step != 0 && (size_t)f->index > SIZE_MAX / step)
        return CAPNP_ERR_BOUNDS;
      pos = (size_t)f->index * step;
      pos += (size_t)f->ptr + 1u + (size_t)ds + (size_t)f->sub;
      if (f->ptr_seg >= z->b->nsegs || pos >= z->lim[f->ptr_seg])
        return CAPNP_ERR_BOUNDS;
      w = load_w(z->b, f->ptr_seg, pos);
      if (++f->sub >= pc) {
        f->sub = 0;
        f->index++;
      }
      if (pos > UINT32_MAX)
        return CAPNP_ERR_BOUNDS;
      if (zo_reentry(z, f->ptr_seg, (uint32_t)pos, w)) {
        if (z->sp >= ZO_FIT)
          return CAPNP_ERR_DEPTH;
        continue;
      }
      return zo_push(z, zo_fr(ZO_REF, f->ptr_seg, (uint32_t)pos));
    }
  }
  {
    uint64_t et;
    size_t n = 0;
    int rc;
    if (f->ptr_seg >= z->b->nsegs || (size_t)f->ptr >= z->lim[f->ptr_seg])
      return CAPNP_ERR_BOUNDS;
    et = load_w(z->b, f->ptr_seg, f->ptr);
    rc = tag_composite_n(et, &n);
    if (rc)
      return rc;
    rc = zo_zero_span(z, f->ptr_seg, f->ptr, n);
    if (rc)
      return rc;
    return zo_pop(z);
  }
}
static inline int zo_eltag(struct zo *z, struct zo_frame *f) {
  f->op = ZO_TAG;
  f->ptr_seg = f->seg;
  f->ptr = f->word;
  f->phase = ZP_ENTER;
  return zo_begin_composite(z, f);
}
static void zo_reuse_tail(struct zo *z, uint32_t seg, size_t word) {
  uint32_t pass, passes;
  store_w(z->b, seg, word, 0);
  passes = z->enext + 1u;
  for (pass = 0; pass < passes; pass++) {
    int moved = 0;
    uint32_t i;
    for (i = z->enext; i-- > 0;) {
      struct zo_ext *e = &z->exts[i];
      size_t before;
      if (e->seg >= z->b->nsegs)
        continue;
      before = z->b->segs[e->seg].words;
      reclaim_tail(z->b, e->seg, e->start, e->n);
      if (z->b->segs[e->seg].words != before)
        moved = 1;
    }
    if (!moved)
      break;
  }
}
static int zo_exec(capnp_builder_t *b, uint8_t op, uint32_t seg, size_t word,
                    int preset, uint64_t bits, int reuse) {
  struct zo_frame stack_frames[ZO_STACK];
  struct zo_ext ext_stack[8];
  size_t lim_buf[8];
  size_t *lim = lim_buf;
  int lim_heap = 0;
  struct zo z;
  uint32_t i;
  int rc = CAPNP_OK;
  if (preset) {
    if (!b || b->nsegs == 0 || capnp_wp_kind(bits) != CAPNP_WK_FAR)
      return CAPNP_ERR_KIND;
  } else if (!b || seg >= b->nsegs) {
    return CAPNP_ERR_SEGMENT;
  } else if (word < b->segs[seg].words && load_w(b, seg, word) == 0 && op == ZO_REF) {
    /* A null pointer has no object, so the walk returns here without a frame. */
    return CAPNP_OK;
  }
  if (word > UINT32_MAX)
    return CAPNP_ERR_BOUNDS;
  if (b->nsegs > 8) {
    lim = (size_t *)malloc((size_t)b->nsegs * sizeof *lim);
    if (!lim)
      return CAPNP_ERR_ALLOC;
    lim_heap = 1;
  }
  for (i = 0; i < b->nsegs; i++)
    lim[i] = b->segs[i].cap;
  memset(&z, 0, sizeof z);
  z.b = b;
  z.lim = lim;
  z.frames = stack_frames;
  z.cap = ZO_STACK;
  z.reuse = reuse;
  z.exts = ext_stack;
  z.ecap = 8;
  for (i = 0; i < b->nsegs; i++) {
    if (z.budget > SIZE_MAX - lim[i]) {
      rc = CAPNP_ERR_BOUNDS;
      goto out;
    }
    z.budget += lim[i];
  }
  if (z.budget == 0)
    z.budget = 1;
  if (z.budget > UINT32_MAX)
    z.budget = UINT32_MAX;
  z.sp = 1;
  z.frames[0] = zo_fr(op, preset ? 0u : seg, preset ? 0u : (uint32_t)word);
  if (preset) {
    z.frames[0].have_cur = 1;
    z.frames[0].cur = bits;
  }
  while (z.sp) {
    struct zo_frame *f;
    if (z.flush_req && z.sp - 1u == z.flush_parent) {
      z.flush_req = 0;
      rc = zo_flush_marks(&z);
      if (rc)
        break;
    }
    f = &z.frames[z.sp - 1u];
    if (f->op == ZO_REF)
      rc = zo_ref(&z, f);
    else if (f->op == ZO_ELTAG)
      rc = zo_eltag(&z, f);
    else if (f->op == ZO_PAD)
      rc = zo_pop(&z);
    else
      rc = zo_tag(&z, f);
    if (rc)
      break;
  }
  if (rc == CAPNP_OK && reuse && !preset)
    zo_reuse_tail(&z, seg, word);
out:
  zo_frames_drop(&z);
  if (z.exts_heap)
    free(z.exts);
  if (lim_heap)
    free(lim);
  return rc;
}
static inline int zo_run(capnp_builder_t *b, uint32_t seg, size_t word) {
  return zo_exec(b, ZO_REF, seg, word, 0, 0, 0);
}
static int zo_zero_copied_far(capnp_builder_t *b, uint64_t w) {
  return zo_exec(b, ZO_REF, 0, 0, 1, w, 0);
}
static inline int zo_run_composite(capnp_builder_t *b, uint32_t seg, size_t word) {
  return zo_exec(b, ZO_ELTAG, seg, word, 0, 0, 0);
}
/* Clear checks the object first and writes nothing when that check fails.
 * A null pointer returns without walking. */
static int clear_word(capnp_builder_t *b, uint32_t seg, size_t word) {
  int rc;
  if (!b || seg >= b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (word >= b->segs[seg].words)
    return CAPNP_OK;
  if (load_w(b, seg, word) == 0)
    return CAPNP_OK;
  rc = zo_run(b, seg, word);
  if (rc)
    return rc;
  store_w(b, seg, word, 0);
  return CAPNP_OK;
}

/* Replacing a slot walks the object clear walks and leaves the used
 * length where it stands. A null word returns without walking. A walk
 * that reports the body lies past the allocation stores zero in the
 * slot and returns success, so the caller can write the new pointer.
 * A capability whose index is in the table ends that walk the same way.
 * An unknown pointer returns with the words still in place. A capability
 * index outside the table and a segment error do the same. */
static int drop_slot(capnp_builder_t *b, uint32_t seg, size_t word) {
  int rc;
  if (!b || seg >= b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (word >= b->segs[seg].words)
    return CAPNP_OK;
  if (load_w(b, seg, word) == 0)
    return CAPNP_OK;
  rc = zo_exec(b, ZO_REF, seg, word, 0, 0, 0);
  if (rc == CAPNP_OK || rc == CAPNP_ERR_BOUNDS) {
    store_w(b, seg, word, 0);
    return CAPNP_OK;
  }
  return rc;
}


int capnp_builder_drop_word(capnp_builder_t *b, uint32_t seg, size_t word) {
  return drop_slot(b, seg, word);
}

int capnp_builder_place_struct(const capnp_bptr_t *slot, const capnp_bptr_t *body,
                               uint16_t dwords, uint16_t pwords) {
  capnp_bseg_t *seg;
  if (!slot || !slot->b || !body || body->b != slot->b)
    return CAPNP_ERR_ARG;
  if (dwords == 0 && pwords == 0)
    return CAPNP_ERR_ARG;
  if (slot->seg >= slot->b->nsegs || body->seg >= body->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  seg = &slot->b->segs[slot->seg];
  if (slot->word >= seg->cap &&
      grow_exact(slot->b, slot->seg, slot->word + 1u))
    return CAPNP_ERR_BOUNDS;
  seg = &slot->b->segs[slot->seg];
  /* Release the pointer that occupied this slot. A body allocated on the
   * slot occupies it with data, and that data is what gets released. */
  if (slot->word < seg->words && drop_slot(slot->b, slot->seg, slot->word))
    return CAPNP_ERR_KIND;
  if (slot->word > seg->words)
    return CAPNP_ERR_BOUNDS;
  if (slot->word == seg->words)
    seg->words = slot->word + 1u;
  return write_struct_ptr(slot->b, slot->seg, slot->word, body->seg, body->word,
                          dwords, pwords);
}

static int orphan_grow(struct capnp_builder_priv *priv) {
  uint32_t cap;
  struct capnp_oref *grown;
  if (priv->norefs < priv->orefs_cap)
    return CAPNP_OK;
  cap = priv->orefs_cap ? priv->orefs_cap * 2u : 8u;
  if (priv->orefs_cap && cap < priv->orefs_cap)
    return CAPNP_ERR_ALLOC;
#if SIZE_MAX <= UINT32_MAX
  if ((size_t)cap > SIZE_MAX / sizeof(*grown))
    return CAPNP_ERR_ALLOC;
#endif
  grown = (struct capnp_oref *)realloc(priv->orefs, (size_t)cap * sizeof(*grown));
  if (!grown)
    return CAPNP_ERR_ALLOC;
  priv->orefs = grown;
  priv->orefs_cap = cap;
  return CAPNP_OK;
}

static int orphan_matches(const struct capnp_oref *rec,
                          const capnp_orphan_t *o) {
  return rec->seg == o->seg && rec->word == o->word &&
         rec->kind == o->kind && rec->dwords == o->dwords &&
         rec->pwords == o->pwords && rec->esize == o->esize &&
         rec->count == o->count;
}

/* Match by public orphan values in the arena side table so by-value and
 * designated-initializer copies work without relying on struct padding.
 * Prefer the registered variable address when multiple zero-word orphans
 * share a tail position. */
static int orphan_lookup_index(const capnp_orphan_t *o,
                               struct capnp_builder_priv **priv_out,
                               uint32_t *idx_out) {
  struct capnp_builder_priv *priv;
  uintptr_t addr;
  uint32_t i, fallback = 0;
  int found = 0;
  if (!o || !o->live || !o->b)
    return 0;
  priv = builder_priv(o->b);
  if (!priv)
    return 0;
  addr = (uintptr_t)o;
  for (i = priv->norefs; i > 0; i--) {
    const struct capnp_oref *rec = &priv->orefs[i - 1u];
    if (!orphan_matches(rec, o))
      continue;
    if (rec->owner_id == addr) {
      if (priv_out)
        *priv_out = priv;
      if (idx_out)
        *idx_out = i - 1u;
      return 1;
    }
    if (!found) {
      found = 1;
      fallback = i - 1u;
    }
  }
  if (!found)
    return 0;
  if (priv_out)
    *priv_out = priv;
  if (idx_out)
    *idx_out = fallback;
  return 1;
}

static int orphan_register(capnp_builder_t *b, capnp_orphan_t *o, size_t nwords,
                           uint64_t far_wire, int far_set) {
  struct capnp_builder_priv *priv = builder_priv(b);
  struct capnp_oref *rec;
  if (!priv)
    return CAPNP_ERR_ALLOC;
  if (nwords > 0 && nwords > SIZE_MAX - o->word)
    return CAPNP_ERR_BOUNDS;
  if (orphan_grow(priv))
    return CAPNP_ERR_ALLOC;
  rec = &priv->orefs[priv->norefs++];
  rec->owner_id = (uintptr_t)o;
  rec->seg = o->seg;
  rec->word = o->word;
  rec->far_wire = far_set ? far_wire : 0;
  rec->kind = o->kind;
  rec->dwords = o->dwords;
  rec->pwords = o->pwords;
  rec->esize = o->esize;
  rec->count = o->count;
  o->live = 1;
  return CAPNP_OK;
}

static int orphan_is_live(const capnp_orphan_t *o) {
  return orphan_lookup_index(o, NULL, NULL);
}

static void orphan_retire(capnp_orphan_t *o) {
  struct capnp_builder_priv *priv;
  uint32_t idx;
  if (!orphan_lookup_index(o, &priv, &idx))
    return;
  priv->norefs--;
  if (idx < priv->norefs)
    priv->orefs[idx] = priv->orefs[priv->norefs];
  o->live = 0;
  drop_empty_tail(o->b);
}

int capnp_builder_scratch_struct(capnp_builder_t *b, uint16_t dwords,
                                 uint16_t pwords, capnp_bptr_t *body) {
  size_t n = (size_t)dwords + pwords;
  uint32_t seg = 0;
  size_t word = 0;
  if (!b || !body)
    return CAPNP_ERR_ARG;
  if (n) {
    if (alloc_words(b, n, &seg, &word))
      return CAPNP_ERR_ALLOC;
  } else if (tail_slot(b, &seg, &word)) {
    return CAPNP_ERR_ALLOC;
  }
  body->b = b;
  body->seg = seg;
  body->word = word;
  return CAPNP_OK;
}

int capnp_builder_new_orphan_struct(capnp_builder_t *b, uint16_t dwords,
                                    uint16_t pwords, capnp_orphan_t *o,
                                    capnp_bptr_t *body) {
  capnp_bptr_t got;
  size_t n = (size_t)dwords + pwords;
  if (!b || !o)
    return CAPNP_ERR_ARG;
  memset(o, 0, sizeof(*o));
  if (capnp_builder_scratch_struct(b, dwords, pwords, &got))
    return CAPNP_ERR_ALLOC;
  o->b = b;
  o->seg = got.seg;
  o->word = got.word;
  o->kind = CAPNP_PK_STRUCT;
  o->dwords = dwords;
  o->pwords = pwords;
  if (orphan_register(b, o, n, 0, 0)) {
    if (n)
      reclaim_tail(b, got.seg, got.word, n);
    memset(o, 0, sizeof(*o));
    return CAPNP_ERR_ALLOC;
  }
  if (body)
    *body = got;
  return CAPNP_OK;
}

int capnp_builder_new_orphan_list(capnp_builder_t *b, int esize, uint32_t count,
                                  capnp_orphan_t *o, capnp_bptr_t *start) {
  size_t n = 0;
  uint32_t seg = 0;
  size_t word = 0;
  if (!b || !o)
    return CAPNP_ERR_ARG;
  if (list_nwords(esize, count, &n))
    return CAPNP_ERR_KIND;
  /* C++ 1.6.1 rejects an element count above 2^29-1 when the orphan is
   * created, for every element size, not when it is adopted. */
  if (count > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  memset(o, 0, sizeof(*o));
  if (n) {
    if (alloc_words(b, n, &seg, &word))
      return CAPNP_ERR_ALLOC;
    memset(wbytes(b, seg, word), 0, n * CAPNP_WORD_BYTES);
  } else if (tail_slot(b, &seg, &word)) {
    return CAPNP_ERR_ALLOC;
  }
  o->b = b;
  o->seg = seg;
  o->word = word;
  o->kind = CAPNP_PK_LIST;
  o->esize = esize;
  o->count = count;
  if (orphan_register(b, o, n, 0, 0)) {
    if (n)
      reclaim_tail(b, seg, word, n);
    memset(o, 0, sizeof(*o));
    return CAPNP_ERR_ALLOC;
  }
  if (start) {
    start->b = b;
    start->seg = seg;
    start->word = word;
  }
  return CAPNP_OK;
}

int capnp_builder_new_orphan_struct_list(capnp_builder_t *b, uint32_t count,
                                          uint16_t elem_dwords,
                                          uint16_t elem_pwords,
                                          capnp_orphan_t *o,
                                          capnp_bptr_t *first) {
  size_t step = (size_t)elem_dwords + elem_pwords;
  size_t content = (size_t)count * step;
  size_t need = 1 + content;
  uint32_t seg = 0;
  size_t word = 0;
  if (!b || !o)
    return CAPNP_ERR_ARG;
  /* The tag stores the element count in a 30-bit field, and
   * capnp_wp_make_struct keeps only those bits. C++ 1.6.1 rejects an
   * element count above 2^29-1 before writing the tag. A larger count
   * would be truncated (2^30 becomes zero) and still adopt. */
  if (count > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (count && content / count != step)
    return CAPNP_ERR_BOUNDS;
  if (content == SIZE_MAX)
    return CAPNP_ERR_BOUNDS;
  memset(o, 0, sizeof(*o));
  if (alloc_words(b, need, &seg, &word))
    return CAPNP_ERR_ALLOC;
  memset(wbytes(b, seg, word), 0, need * CAPNP_WORD_BYTES);
  store_w(b, seg, word,
          capnp_wp_make_struct((int32_t)count, elem_dwords, elem_pwords));
  o->b = b;
  o->seg = seg;
  o->word = word;
  o->kind = CAPNP_PK_LIST;
  o->esize = CAPNP_SZ_COMPOSITE;
  o->count = (uint32_t)content;
  o->dwords = elem_dwords;
  o->pwords = elem_pwords;
  if (orphan_register(b, o, need, 0, 0)) {
    reclaim_tail(b, seg, word, need);
    memset(o, 0, sizeof(*o));
    return CAPNP_ERR_ALLOC;
  }
  if (first) {
    first->b = b;
    first->seg = seg;
    first->word = word + 1;
  }
  return CAPNP_OK;
}

/* Drop an orphan the caller will not adopt. Pointer children are
 * released first, then the object's own words are zeroed, matching
 * OrphanBuilder::euthanize (which does not rewind the segment tail). */
static int orphan_cover(capnp_builder_t *b, uint32_t seg, size_t start,
                        size_t n, int write) {
  capnp_bseg_t *s;
  int rc;
  if (n == 0)
    return CAPNP_OK;
  if (!b || seg >= b->nsegs)
    return CAPNP_ERR_SEGMENT;
  s = &b->segs[seg];
  rc = span_ok(s->cap, s->cap, start, n);
  if (!rc) {
    if ((write == 1 || write == 3) && n)
      memset(s->data + start * CAPNP_WORD_BYTES, 0, n * CAPNP_WORD_BYTES);
    return CAPNP_OK;
  }
  /* The declared length runs past the allocation. A span bigger than
   * the allocation is an error and writes nothing. A span that starts
   * inside and is no larger than the allocation is clamped, which is
   * the part of the object the segment owns. */
  if (start >= s->cap || n > s->cap)
    return rc;
  if ((write == 1 || write == 3) && s->cap > start) {
    size_t wrote = s->cap - start;
    memset(s->data + start * CAPNP_WORD_BYTES, 0, wrote * CAPNP_WORD_BYTES);
  }
  return CAPNP_OK;
}
static int orphan_done(capnp_builder_t *b, capnp_orphan_t *o, int rc) {
  (void)b;
  orphan_retire(o);
  /* The orphan table is keyed by segment and word. The used length
   * stays where it is, so a later orphan takes a fresh tail. */
  return rc;
}
int capnp_builder_orphan_free(capnp_orphan_t *o) {
  capnp_builder_t *b;
  struct capnp_builder_priv *priv;
  size_t n = 0;
  uint32_t seg, idx = 0;
  uint64_t far_wire = 0;
  int far_set = 0;
  int rc = CAPNP_OK;
  if (!orphan_lookup_index(o, &priv, &idx))
    return CAPNP_ERR_ARG;
  far_wire = priv->orefs[idx].far_wire;
  far_set = far_wire != 0;
  b = o->b;
  seg = o->seg;
  if (far_set) {
    rc = zo_zero_copied_far(b, far_wire);
    return orphan_done(b, o, rc);
  }
  if (o->kind == CAPNP_PK_NULL) {
    return orphan_done(b, o, CAPNP_OK);
  }
  if (seg >= b->nsegs) {
    return orphan_done(b, o, CAPNP_ERR_SEGMENT);
  }
  if (o->kind == CAPNP_PK_STRUCT && !o->pwords) {
    rc = orphan_cover(b, seg, o->word, o->dwords, 3);
    return orphan_done(b, o, rc);
  }
  if (o->kind == CAPNP_PK_STRUCT) {
    uint16_t i;
    n = (size_t)o->dwords + o->pwords;
    rc = orphan_cover(b, seg, o->word, n, 0);
    if (rc)
      return orphan_done(b, o, rc);
    if (n && o->word <= b->segs[seg].cap) {
      size_t rem = b->segs[seg].cap - o->word;
      if (o->dwords <= rem) {
        rem -= o->dwords;
        for (i = 0; i < o->pwords && (size_t)i < rem; i++) {
          rc = zo_run(b, seg, o->word + o->dwords + i);
          if (rc)
            break;
        }
      }
    }
    if (!rc && n)
      rc = orphan_cover(b, seg, o->word, n, 1);
  } else if (o->kind == CAPNP_PK_LIST && o->esize == CAPNP_SZ_COMPOSITE) {
    if (o->word >= b->segs[seg].cap)
      return orphan_done(b, o, CAPNP_ERR_BOUNDS);
    rc = zo_run_composite(b, seg, o->word);
  } else if (o->kind == CAPNP_PK_LIST) {
    if (list_nwords(o->esize, o->count, &n))
      return orphan_done(b, o, CAPNP_ERR_KIND);
    rc = orphan_cover(b, seg, o->word, n, 0);
    if (rc)
      return orphan_done(b, o, rc);
    if (o->esize == CAPNP_SZ_PTR && n > 0 &&
        span_ok(b->segs[seg].cap, b->segs[seg].cap, o->word, n))
      return orphan_done(b, o, CAPNP_ERR_BOUNDS);
    if (o->esize == CAPNP_SZ_PTR && o->word <= b->segs[seg].cap) {
      uint32_t i;
      for (i = 0; i < o->count; i++) {
        rc = zo_run(b, seg, o->word + i);
        if (rc)
          break;
      }
    }
    if (!rc && n)
      rc = orphan_cover(b, seg, o->word, n, 1);
  } else {
    return orphan_done(b, o, CAPNP_ERR_KIND);
  }
  return orphan_done(b, o, rc);
}

int capnp_builder_adopt(const capnp_bptr_t *slot, capnp_orphan_t *o) {
  int rc;
  if (!slot || !slot->b || !orphan_is_live(o) || o->b != slot->b)
    return CAPNP_ERR_ARG;
  if ((rc = raw_slot_checked(slot)) != CAPNP_OK)
    return rc;
  if (o->kind != CAPNP_PK_NULL && o->kind != CAPNP_PK_STRUCT &&
      o->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  /* WireHelpers::adopt zeroes the slot's old target before linking. */
  if (drop_slot(slot->b, slot->seg, slot->word))
    return CAPNP_ERR_KIND;
  if (o->kind == CAPNP_PK_NULL) {
    store_w(slot->b, slot->seg, slot->word, 0);
  } else if (o->kind == CAPNP_PK_STRUCT) {
    if (o->dwords == 0 && o->pwords == 0)
      store_w(slot->b, slot->seg, slot->word, capnp_wp_make_struct(-1, 0, 0));
    else if ((rc = write_struct_ptr(slot->b, slot->seg, slot->word, o->seg,
                                    o->word, o->dwords, o->pwords)))
      return rc;
  } else if (o->kind == CAPNP_PK_LIST) {
    uint32_t lseg = o->seg;
    size_t lword = o->word;
    if (o->esize != CAPNP_SZ_COMPOSITE) {
      size_t nw = 0;
      if (list_nwords(o->esize, o->count, &nw))
        return CAPNP_ERR_KIND;
      if (nw == 0 && tail_slot(slot->b, &lseg, &lword))
        return CAPNP_ERR_ALLOC;
    }
    if ((rc = write_list_ptr(slot->b, slot->seg, slot->word, lseg, lword,
                             o->esize, o->count)))
      return rc;
  } else {
    return CAPNP_ERR_KIND;
  }
  orphan_retire(o);
  return CAPNP_OK;
}

static int orphan_struct_body(capnp_builder_t *b, uint32_t seg, size_t word,
                               uint16_t dwords, uint16_t pwords,
                               capnp_orphan_t *o) {
  size_t n = (size_t)dwords + pwords;
  if (seg >= b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (n == 0) {
  } else if (word >= b->segs[seg].cap ||
             word > SIZE_MAX - (n - 1) ||
             word + (n - 1) >= b->segs[seg].cap) {
    return CAPNP_ERR_BOUNDS;
  }
  o->kind = CAPNP_PK_STRUCT;
  o->dwords = dwords;
  o->pwords = pwords;
  o->seg = seg;
  o->word = word;
  return CAPNP_OK;
}

static int orphan_list_body(capnp_builder_t *b, uint32_t seg, size_t start,
                            int esize, uint32_t count, capnp_orphan_t *o) {
  if (seg >= b->nsegs)
    return CAPNP_ERR_SEGMENT;
  o->kind = CAPNP_PK_LIST;
  o->esize = esize;
  o->count = count;
  o->seg = seg;
  o->word = start;
  if (esize == CAPNP_SZ_COMPOSITE) {
    uint64_t tag;
    if (start >= b->segs[seg].cap)
      return CAPNP_ERR_BOUNDS;
    tag = load_w(b, seg, start);
    if (capnp_wp_kind(tag) != CAPNP_WK_STRUCT)
      return CAPNP_ERR_KIND;
    o->dwords = capnp_wp_struct_dwords(tag);
    o->pwords = capnp_wp_struct_pwords(tag);
    return CAPNP_OK;
  }
  if (count == 0)
    return CAPNP_OK;
  /* A List(Void) occupies no words, so it may name the segment end. */
  if (esize == CAPNP_SZ_VOID ? start > b->segs[seg].cap
                             : start >= b->segs[seg].cap)
    return CAPNP_ERR_BOUNDS;
  return CAPNP_OK;
}

/* Follow a near, single-far, or double-far pointer to the object it
 * names. The caller clears the original slot. A same-word double far
 * keeps the far word so orphan free can clear the landing pad. */
static int orphan_from_word(capnp_builder_t *b, uint32_t seg, size_t word,
                            capnp_orphan_t *o, uint64_t *far_wire, int *far_set,
                            int *slot_zero) {
  uint64_t w, orig;
  int kind;
  int saw = 0;
  int absolute = 0;
  int same_pad = 0;
  size_t hops = 0, budget = 0;
  uint32_t i;
  uint32_t orig_seg = seg;
  size_t orig_word = word;
  *far_wire = 0;
  *far_set = 0;
  *slot_zero = 0;
  if (seg >= b->nsegs || word >= b->segs[seg].words)
    return CAPNP_ERR_BOUNDS;
  w = load_w(b, seg, word);
  /* WireHelpers::disown gives a null orphan for a null slot. */
  if (w == 0) {
    o->kind = CAPNP_PK_NULL;
    return CAPNP_OK;
  }
  orig = w;
  for (i = 0; i < b->nsegs; i++) {
    if (budget > SIZE_MAX - b->segs[i].cap)
      return CAPNP_ERR_BOUNDS;
    budget += b->segs[i].cap;
  }
  if (budget == 0)
    budget = 1;
  while (capnp_wp_kind(w) == CAPNP_WK_FAR) {
    uint32_t pseg, cseg;
    size_t poff, coff;
    int pn = 0;
    int rc;
    if (++hops > budget) {
      o->kind = CAPNP_PK_NULL;
      *far_wire = orig;
      *far_set = 1;
      return CAPNP_OK;
    }
    rc = far_hop(b, w, &pseg, &poff, &pn, &cseg, &coff);
    if (rc)
      return rc;
    saw = 1;
    if (pn == 2) {
      if ((size_t)poff + 1u >= b->segs[pseg].cap)
        return CAPNP_ERR_BOUNDS;
      if (pseg == orig_seg && poff == orig_word)
        same_pad = 1;
      w = load_w(b, pseg, poff + 1u);
      seg = cseg;
      word = coff;
      absolute = 1;
      break;
    }
    seg = cseg;
    word = coff;
    if (seg >= b->nsegs || word >= b->segs[seg].cap)
      return CAPNP_ERR_BOUNDS;
    w = load_w(b, seg, word);
  }
  if (saw) {
    *far_wire = orig;
    *far_set = 1;
  }
  kind = capnp_wp_kind(w);
  if (absolute) {
    if (kind == CAPNP_WK_STRUCT) {
      int src = orphan_struct_body(b, seg, word, capnp_wp_struct_dwords(w),
                                   capnp_wp_struct_pwords(w), o);
      if (src == CAPNP_ERR_BOUNDS)
        *slot_zero = 1;
      return src;
    }
    if (kind == CAPNP_WK_LIST) {
      int lrc = orphan_list_body(b, seg, word, capnp_wp_list_esize(w),
                                 capnp_wp_list_count(w), o);
      if (lrc == CAPNP_ERR_KIND && same_pad) {
        memset(o, 0, sizeof(*o));
        o->kind = CAPNP_PK_NULL;
        o->seg = orig_seg;
        o->word = orig_word;
        return CAPNP_OK;
      }
      if (lrc == CAPNP_ERR_KIND)
        *slot_zero = 1;
      return lrc;
    }
    if ((w & 0xffffffffull) == 3ull) {
      if (same_pad) {
        *slot_zero = 1;
        return CAPNP_ERR_KIND;
      }
      memset(o, 0, sizeof(*o));
      o->kind = CAPNP_PK_NULL;
      o->seg = orig_seg;
      o->word = orig_word;
      return CAPNP_OK;
    }
    return CAPNP_ERR_KIND;
  }
  if (kind == CAPNP_WK_STRUCT) {
    size_t n = (size_t)capnp_wp_struct_dwords(w) + capnp_wp_struct_pwords(w);
    o->kind = CAPNP_PK_STRUCT;
    o->dwords = capnp_wp_struct_dwords(w);
    o->pwords = capnp_wp_struct_pwords(w);
    if (n == 0) {
      o->seg = seg;
      o->word = word;
    } else {
      int64_t body = (int64_t)word + 1 + capnp_wp_offset(w);
      if (body < 0 || (size_t)body >= b->segs[seg].cap) {
        *slot_zero = 1;
        return CAPNP_ERR_BOUNDS;
      }
      o->seg = seg;
      o->word = (size_t)body;
    }
    return CAPNP_OK;
  }
  if (kind == CAPNP_WK_LIST) {
    int64_t start;
    if (capnp_wp_list_esize(w) == CAPNP_SZ_COMPOSITE) {
      uint64_t tag;
      start = (int64_t)word + 1 + capnp_wp_offset(w);
      if (start < 0 || (size_t)start >= b->segs[seg].cap)
        return CAPNP_ERR_BOUNDS;
      tag = load_w(b, seg, (size_t)start);
      if (capnp_wp_kind(tag) != CAPNP_WK_STRUCT) {
        *slot_zero = 1;
        return CAPNP_ERR_KIND;
      }
      o->kind = CAPNP_PK_LIST;
      o->esize = CAPNP_SZ_COMPOSITE;
      o->count = capnp_wp_list_count(w);
      o->dwords = capnp_wp_struct_dwords(tag);
      o->pwords = capnp_wp_struct_pwords(tag);
      o->seg = seg;
      o->word = (size_t)start;
      return CAPNP_OK;
    }
    start = (int64_t)word + 1 + capnp_wp_offset(w);
    o->kind = CAPNP_PK_LIST;
    o->esize = capnp_wp_list_esize(w);
    o->count = capnp_wp_list_count(w);
    if (o->count == 0) {
      o->seg = seg;
      o->word = word;
      return CAPNP_OK;
    }
    if (start < 0 || (o->esize == CAPNP_SZ_VOID
                          ? (size_t)start > b->segs[seg].cap
                          : (size_t)start >= b->segs[seg].cap))
      return CAPNP_ERR_BOUNDS;
    o->seg = seg;
    o->word = (size_t)start;
    return CAPNP_OK;
  }
  if ((w & 0xffffffffull) == 3ull || saw) {
    o->kind = CAPNP_PK_NULL;
    return CAPNP_OK;
  }
  return CAPNP_ERR_KIND;
}

int capnp_builder_disown(const capnp_bptr_t *slot, capnp_orphan_t *o) {
  int rc;
  size_t n = 0;
  uint64_t far_wire = 0;
  int far_set = 0;
  int slot_zero = 0;
  if (!slot || !slot->b || !o)
    return CAPNP_ERR_ARG;
  if ((rc = raw_slot_checked(slot)) != CAPNP_OK)
    return rc;
  memset(o, 0, sizeof(*o));
  rc = orphan_from_word(slot->b, slot->seg, slot->word, o, &far_wire, &far_set,
                        &slot_zero);
  if (rc) {
    if (slot_zero)
      store_w(slot->b, slot->seg, slot->word, 0);
    memset(o, 0, sizeof(*o));
    return rc;
  }
  if (o->kind == CAPNP_PK_STRUCT) {
    n = (size_t)o->dwords + o->pwords;
  } else if (o->kind == CAPNP_PK_LIST && o->esize == CAPNP_SZ_COMPOSITE) {
    uint64_t tag;
    int tr;
    if (o->seg >= slot->b->nsegs || o->word >= slot->b->segs[o->seg].cap) {
      memset(o, 0, sizeof(*o));
      return CAPNP_ERR_BOUNDS;
    }
    tag = load_w(slot->b, o->seg, o->word);
    tr = tag_composite_n(tag, &n);
    if (tr) {
      memset(o, 0, sizeof(*o));
      if (tr == CAPNP_ERR_KIND)
        store_w(slot->b, slot->seg, slot->word, 0);
      return tr;
    }
  } else if (o->kind == CAPNP_PK_LIST) {
    if (list_nwords(o->esize, o->count, &n)) {
      memset(o, 0, sizeof(*o));
      return CAPNP_ERR_KIND;
    }
  }
  if (o->kind == CAPNP_PK_LIST && n > 0 &&
      (o->esize == CAPNP_SZ_PTR || o->esize == CAPNP_SZ_COMPOSITE)) {
    capnp_bseg_t *s;
    if (o->seg >= slot->b->nsegs) {
      memset(o, 0, sizeof(*o));
      return CAPNP_ERR_SEGMENT;
    }
    s = &slot->b->segs[o->seg];
    /* A pointer element past the allocation leaves the slot in place. */
    if (span_ok(s->cap, s->cap, o->word, n)) {
      memset(o, 0, sizeof(*o));
      return CAPNP_ERR_BOUNDS;
    }
  }
  if (!far_set &&
      (o->kind == CAPNP_PK_STRUCT ||
       (o->kind == CAPNP_PK_LIST && o->esize != CAPNP_SZ_COMPOSITE))) {
    rc = orphan_cover(slot->b, o->seg, o->word, n, 0);
    if (rc) {
      int kind = o->kind;
      memset(o, 0, sizeof(*o));
      if (kind == CAPNP_PK_STRUCT)
        store_w(slot->b, slot->seg, slot->word, 0);
      return rc;
    }
  }
  o->b = slot->b;
  if (orphan_register(slot->b, o, n, far_wire, far_set)) {
    memset(o, 0, sizeof(*o));
    return CAPNP_ERR_ALLOC;
  }
  store_w(slot->b, slot->seg, slot->word, 0);
  return CAPNP_OK;
}

int capnp_builder_serialize(const capnp_builder_t *b, uint8_t **out,
                            size_t *out_len) {
  size_t table_bytes, body_words = 0, total, off;
  uint32_t i;
  uint8_t *buf;
  if (!b || !out || !out_len || b->nsegs == 0 || b->segs[0].words == 0)
    return CAPNP_ERR_ARG;
  for (i = 0; i < b->nsegs; i++) {
    if (b->segs[i].words > CAPNP_BUILDER_MAX_SEGMENT_WORDS ||
        b->segs[i].words > SIZE_MAX - body_words)
      return CAPNP_ERR_BOUNDS;
    body_words += b->segs[i].words;
  }
  table_bytes = 4u + 4u * (size_t)b->nsegs;
  if (table_bytes % 8u != 0)
    table_bytes += 4u;
  if (body_words > (SIZE_MAX - table_bytes) / CAPNP_WORD_BYTES)
    return CAPNP_ERR_BOUNDS;
  total = table_bytes + body_words * CAPNP_WORD_BYTES;
  buf = (uint8_t *)malloc(total);
  if (!buf)
    return CAPNP_ERR_ALLOC;
  capnp_store_le32(buf, b->nsegs - 1);
  for (i = 0; i < b->nsegs; i++)
    capnp_store_le32(buf + 4 + 4 * i, (uint32_t)b->segs[i].words);
  if (table_bytes > 4u + 4u * b->nsegs)
    memset(buf + 4 + 4 * b->nsegs, 0, table_bytes - (4 + 4 * b->nsegs));
  off = table_bytes;
  for (i = 0; i < b->nsegs; i++) {
    size_t nbytes = b->segs[i].words * CAPNP_WORD_BYTES;
    if (nbytes)
      memcpy(buf + off, b->segs[i].data, nbytes);
    off += nbytes;
  }
  *out = buf;
  *out_len = total;
  return CAPNP_OK;
}

/* Read-back, in-place upgrade and orphan truncation, after
 * WireHelpers::getWritable*Pointer and OrphanBuilder::truncate in C++
 * 1.6.1. Where C++ throws, these return an error. Each word they read is
 * checked against the used length of its segment. */

static const uint32_t esize_bits[8] = {0, 1, 8, 16, 32, 64, 0, 0};

struct bref {
  uint64_t tag;
  uint32_t seg;
  size_t word;
  uint32_t pad_seg;
  size_t pad_word;
  int pad_n;
};

static int span_used(const capnp_builder_t *b, uint32_t seg, size_t word,
                     uint64_t n) {
  size_t used = b->segs[seg].words;
  return word <= used && n <= (uint64_t)(used - word);
}

static size_t bits_words(uint64_t bits) { return (size_t)((bits + 63u) / 64u); }

/* followFars on a slot. A single-far pad is a near pointer; a double-far
 * pad is a single far followed by the tag. */
static int bref_follow(capnp_builder_t *b, uint32_t seg, size_t word,
                       struct bref *r) {
  uint64_t w = load_w(b, seg, word);
  int kind;
  memset(r, 0, sizeof(*r));
  if (capnp_wp_kind(w) == CAPNP_WK_FAR) {
    uint32_t to_seg;
    size_t to_word;
    int rc = far_hop(b, w, &r->pad_seg, &r->pad_word, &r->pad_n, &to_seg,
                     &to_word);
    if (rc)
      return rc;
    if (!span_used(b, r->pad_seg, r->pad_word, (uint64_t)r->pad_n))
      return CAPNP_ERR_BOUNDS;
    if (r->pad_n == 2) {
      uint64_t pad = load_w(b, r->pad_seg, r->pad_word);
      if (capnp_wp_kind(pad) != CAPNP_WK_FAR || capnp_wp_far_two(pad))
        return CAPNP_ERR_KIND;
      r->tag = load_w(b, r->pad_seg, r->pad_word + 1u);
      r->seg = to_seg;
      r->word = to_word;
      return CAPNP_OK;
    }
    seg = r->pad_seg;
    word = r->pad_word;
    w = load_w(b, seg, word);
    if (capnp_wp_kind(w) == CAPNP_WK_FAR)
      return CAPNP_ERR_KIND;
  }
  r->tag = w;
  r->seg = seg;
  r->word = word;
  kind = capnp_wp_kind(w);
  if (kind == CAPNP_WK_STRUCT || kind == CAPNP_WK_LIST) {
    int64_t at = (int64_t)word + 1 + capnp_wp_offset(w);
    if (at < 0)
      return CAPNP_ERR_BOUNDS;
    r->word = (size_t)at;
  }
  return CAPNP_OK;
}

/* zeroPointerAndFars: the slot and its landing pad, not the object. */
static void zero_ptr_fars(capnp_builder_t *b, uint32_t seg, size_t word,
                          const struct bref *r) {
  if (r->pad_n)
    memset(wbytes(b, r->pad_seg, r->pad_word), 0,
           (size_t)r->pad_n * CAPNP_WORD_BYTES);
  store_w(b, seg, word, 0);
}

static int zero_slot_fars(capnp_builder_t *b, uint32_t seg, size_t word) {
  struct bref r;
  uint64_t w = load_w(b, seg, word);
  if (w == 0)
    return CAPNP_OK;
  if (capnp_wp_kind(w) == CAPNP_WK_FAR) {
    int rc = bref_follow(b, seg, word, &r);
    if (rc)
      return rc;
  } else {
    memset(&r, 0, sizeof(r));
  }
  zero_ptr_fars(b, seg, word, &r);
  return CAPNP_OK;
}

/* transferPointer with the source word left in place, so a later
 * failure can return to the old object. The caller zeroes the source
 * once every pointer has its copy. */
static int link_ptr(capnp_builder_t *b, uint32_t dseg, size_t dword,
                    uint32_t sseg, size_t sword) {
  uint64_t w = load_w(b, sseg, sword);
  int kind = capnp_wp_kind(w);
  if (w && (kind == CAPNP_WK_STRUCT || kind == CAPNP_WK_LIST)) {
    if (sseg != dseg) {
      int64_t target = (int64_t)sword + 1 + (int64_t)capnp_wp_offset(w);
      if (target < 0)
        return CAPNP_ERR_BOUNDS;
      if (kind == CAPNP_WK_LIST)
        return write_list_ptr(b, dseg, dword, sseg, (size_t)target,
                              capnp_wp_list_esize(w), capnp_wp_list_count(w));
      return write_struct_ptr(b, dseg, dword, sseg, (size_t)target,
                              capnp_wp_struct_dwords(w),
                              capnp_wp_struct_pwords(w));
    }
    w = retarget_near(w, sword, dword);
  }
  store_w(b, dseg, dword, w);
  return CAPNP_OK;
}

/* The slot word and its landing pad before an upgrade rewrites them. */
struct slot_keep {
  uint32_t seg;
  size_t word;
  uint64_t w;
  uint64_t pad[2];
  struct bref r;
};

static void slot_keep(capnp_builder_t *b, uint32_t seg, size_t word,
                      const struct bref *r, struct slot_keep *k) {
  int i;
  k->seg = seg;
  k->word = word;
  k->w = load_w(b, seg, word);
  k->r = *r;
  for (i = 0; i < r->pad_n; i++)
    k->pad[i] = load_w(b, r->pad_seg, r->pad_word + (size_t)i);
}

/* Zero the new object and point the slot at the old one again. Words
 * taken for the new object and its landing pads stay allocated. */
static void upgrade_undo(capnp_builder_t *b, const struct slot_keep *k,
                         uint32_t nseg, size_t nword, size_t nwords) {
  int i;
  if (nwords)
    memset(wbytes(b, nseg, nword), 0, nwords * CAPNP_WORD_BYTES);
  for (i = 0; i < k->r.pad_n; i++)
    store_w(b, k->r.pad_seg, k->r.pad_word + (size_t)i, k->pad[i]);
  store_w(b, k->seg, k->word, k->w);
}

/* Space for an object a pointer in slot_seg will name, zeroed. The
 * pointer write must follow before any other allocation. */
static int alloc_obj(capnp_builder_t *b, uint32_t slot_seg, size_t n,
                     uint32_t *seg, size_t *word) {
  if (alloc_for(b, slot_seg, n, seg, word))
    return CAPNP_ERR_ALLOC;
  if (n)
    memset(wbytes(b, *seg, *word), 0, n * CAPNP_WORD_BYTES);
  return CAPNP_OK;
}

static void blist_set(capnp_blist_t *l, capnp_builder_t *b, uint32_t seg,
                      size_t word, int esize, uint32_t count,
                      uint32_t data_bits, uint16_t pwords) {
  l->start.b = b;
  l->start.seg = seg;
  l->start.word = word;
  l->esize = esize;
  l->count = count;
  l->data_bits = data_bits;
  l->pwords = pwords;
  l->step_bits = data_bits + 64u * (uint32_t)pwords;
}

static uint32_t tag_elems(uint64_t tag) {
  return (uint32_t)(((tag & 0xffffffffull) >> 2) & 0x1fffffffu);
}

/* A null slot takes a copy of `dflt` when that is set and not null.
 * *null is 1 when the slot stays null. */
static int slot_default(const capnp_bptr_t *slot, const capnp_ptr_t *dflt,
                        int *null) {
  *null = 0;
  if (load_w(slot->b, slot->seg, slot->word) != 0)
    return CAPNP_OK;
  if (!dflt || dflt->kind == CAPNP_PK_NULL) {
    *null = 1;
    return CAPNP_OK;
  }
  return capnp_copy_ptr_keep_size(slot->b, slot->seg, slot->word, dflt);
}

/* The inline composite list a slot names: the tag is checked, and the
 * elements must fit the words the list pointer gives. */
static int composite_at(capnp_builder_t *b, const struct bref *r,
                        uint32_t *count, uint16_t *dw, uint16_t *pw) {
  uint32_t words = capnp_wp_list_count(r->tag);
  uint64_t tag;
  if (!span_used(b, r->seg, r->word, 1u + (uint64_t)words))
    return CAPNP_ERR_BOUNDS;
  tag = load_w(b, r->seg, r->word);
  if (capnp_wp_kind(tag) != CAPNP_WK_STRUCT)
    return CAPNP_ERR_KIND;
  *count = tag_elems(tag);
  *dw = capnp_wp_struct_dwords(tag);
  *pw = capnp_wp_struct_pwords(tag);
  if ((uint64_t)*count * ((uint64_t)*dw + *pw) > words)
    return CAPNP_ERR_BOUNDS;
  return CAPNP_OK;
}

int capnp_builder_get_struct(const capnp_bptr_t *slot, uint16_t dwords,
                             uint16_t pwords, const capnp_ptr_t *dflt,
                             capnp_bptr_t *body, uint16_t *out_dwords,
                             uint16_t *out_pwords) {
  capnp_builder_t *b;
  struct bref r;
  struct slot_keep k;
  uint16_t odw, opw, ndw, npw, i;
  uint32_t nseg;
  size_t nword;
  int rc, null;
  if (!body)
    return CAPNP_ERR_ARG;
  if ((rc = raw_slot_checked(slot)) != CAPNP_OK)
    return rc;
  b = slot->b;
  if ((rc = slot_default(slot, dflt, &null)) != CAPNP_OK)
    return rc;
  if (null) {
    if ((rc = capnp_builder_struct(slot, dwords, pwords, body)) != CAPNP_OK)
      return rc;
    odw = dwords;
    opw = pwords;
    goto done;
  }
  if ((rc = bref_follow(b, slot->seg, slot->word, &r)) != CAPNP_OK)
    return rc;
  if (capnp_wp_kind(r.tag) != CAPNP_WK_STRUCT)
    return CAPNP_ERR_KIND;
  odw = capnp_wp_struct_dwords(r.tag);
  opw = capnp_wp_struct_pwords(r.tag);
  if (!span_used(b, r.seg, r.word, (uint64_t)odw + opw))
    return CAPNP_ERR_BOUNDS;
  if (odw >= dwords && opw >= pwords) {
    body->b = b;
    body->seg = r.seg;
    body->word = r.word;
    goto done;
  }
  ndw = odw > dwords ? odw : dwords;
  npw = opw > pwords ? opw : pwords;
  if ((rc = alloc_obj(b, slot->seg, (size_t)ndw + npw, &nseg, &nword)) !=
      CAPNP_OK)
    return rc;
  slot_keep(b, slot->seg, slot->word, &r, &k);
  zero_ptr_fars(b, slot->seg, slot->word, &r);
  rc = write_struct_ptr(b, slot->seg, slot->word, nseg, nword, ndw, npw);
  if (rc == CAPNP_OK && odw)
    memcpy(wbytes(b, nseg, nword), wbytes(b, r.seg, r.word),
           (size_t)odw * CAPNP_WORD_BYTES);
  for (i = 0; rc == CAPNP_OK && i < opw; i++)
    rc = link_ptr(b, nseg, nword + ndw + i, r.seg, r.word + odw + i);
  if (rc) {
    upgrade_undo(b, &k, nseg, nword, (size_t)ndw + npw);
    return rc;
  }
  if ((size_t)odw + opw)
    memset(wbytes(b, r.seg, r.word), 0,
           ((size_t)odw + opw) * CAPNP_WORD_BYTES);
  body->b = b;
  body->seg = nseg;
  body->word = nword;
  odw = ndw;
  opw = npw;
done:
  if (out_dwords)
    *out_dwords = odw;
  if (out_pwords)
    *out_pwords = opw;
  return CAPNP_OK;
}

/* A new inline composite list in place of the one the slot names. The
 * tag is written; the caller moves the elements, and on a failure calls
 * upgrade_undo with `k` over the words before `first`. */
static int struct_list_at(const capnp_bptr_t *slot, const struct bref *r,
                          uint32_t count, uint16_t dw, uint16_t pw,
                          struct slot_keep *k, uint32_t *seg, size_t *first) {
  capnp_builder_t *b = slot->b;
  uint64_t total = (uint64_t)count * ((uint64_t)dw + pw);
  size_t word;
  int rc;
  if (total > CAPNP_BUILDER_MAX_SEGMENT_WORDS - 1u)
    return CAPNP_ERR_BOUNDS;
  if ((rc = alloc_obj(b, slot->seg, (size_t)total + 1u, seg, &word)) !=
      CAPNP_OK)
    return rc;
  slot_keep(b, slot->seg, slot->word, r, k);
  zero_ptr_fars(b, slot->seg, slot->word, r);
  if ((rc = write_list_ptr(b, slot->seg, slot->word, *seg, word,
                           CAPNP_SZ_COMPOSITE, (uint32_t)total)) != CAPNP_OK) {
    upgrade_undo(b, k, *seg, word, (size_t)total + 1u);
    return rc;
  }
  store_w(b, *seg, word, capnp_wp_make_struct((int32_t)count, dw, pw));
  *first = word + 1u;
  return CAPNP_OK;
}

int capnp_builder_get_struct_list(const capnp_bptr_t *slot, uint16_t dwords,
                                  uint16_t pwords, const capnp_ptr_t *dflt,
                                  capnp_blist_t *out) {
  capnp_builder_t *b;
  struct bref r;
  struct slot_keep k;
  uint32_t count, nseg, i;
  uint16_t odw, opw, ndw, npw, j;
  size_t first, ostep, nstep;
  int rc, null, esize;
  if (!out)
    return CAPNP_ERR_ARG;
  if ((rc = raw_slot_checked(slot)) != CAPNP_OK)
    return rc;
  b = slot->b;
  if ((rc = slot_default(slot, dflt, &null)) != CAPNP_OK)
    return rc;
  if (null) {
    blist_set(out, b, slot->seg, slot->word, CAPNP_SZ_COMPOSITE, 0,
              (uint32_t)dwords * 64u, pwords);
    return CAPNP_OK;
  }
  if ((rc = bref_follow(b, slot->seg, slot->word, &r)) != CAPNP_OK)
    return rc;
  if (capnp_wp_kind(r.tag) != CAPNP_WK_LIST)
    return CAPNP_ERR_KIND;
  esize = capnp_wp_list_esize(r.tag);
  if (esize == CAPNP_SZ_COMPOSITE) {
    if ((rc = composite_at(b, &r, &count, &odw, &opw)) != CAPNP_OK)
      return rc;
    if (odw >= dwords && opw >= pwords) {
      blist_set(out, b, r.seg, r.word + 1u, CAPNP_SZ_COMPOSITE, count,
                (uint32_t)odw * 64u, opw);
      return CAPNP_OK;
    }
    ndw = odw > dwords ? odw : dwords;
    npw = opw > pwords ? opw : pwords;
    if ((rc = struct_list_at(slot, &r, count, ndw, npw, &k, &nseg,
                             &first)) != CAPNP_OK)
      return rc;
    ostep = (size_t)odw + opw;
    nstep = (size_t)ndw + npw;
    for (i = 0; i < count; i++) {
      size_t src = r.word + 1u + (size_t)i * ostep;
      size_t dst = first + (size_t)i * nstep;
      if (odw)
        memcpy(wbytes(b, nseg, dst), wbytes(b, r.seg, src),
               (size_t)odw * CAPNP_WORD_BYTES);
      for (j = 0; j < opw; j++) {
        rc = link_ptr(b, nseg, dst + ndw + j, r.seg, src + odw + j);
        if (rc) {
          upgrade_undo(b, &k, nseg, first - 1u,
                       1u + (size_t)count * nstep);
          return rc;
        }
      }
    }
    memset(wbytes(b, r.seg, r.word), 0,
           (1u + (size_t)count * ostep) * CAPNP_WORD_BYTES);
  } else if (esize == CAPNP_SZ_VOID) {
    count = capnp_wp_list_count(r.tag);
    ndw = dwords;
    npw = pwords;
    if ((rc = struct_list_at(slot, &r, count, ndw, npw, &k, &nseg,
                             &first)) != CAPNP_OK)
      return rc;
  } else if (esize == CAPNP_SZ_BIT) {
    return CAPNP_ERR_KIND;
  } else {
    int is_ptr = esize == CAPNP_SZ_PTR;
    uint32_t obits = esize_bits[esize];
    size_t owords;
    count = capnp_wp_list_count(r.tag);
    owords = is_ptr ? (size_t)count : bits_words((uint64_t)count * obits);
    if (!span_used(b, r.seg, r.word, owords))
      return CAPNP_ERR_BOUNDS;
    ndw = dwords;
    npw = pwords;
    if (is_ptr && npw < 1)
      npw = 1;
    if (!is_ptr && ndw < 1)
      ndw = 1;
    if ((rc = struct_list_at(slot, &r, count, ndw, npw, &k, &nseg,
                             &first)) != CAPNP_OK)
      return rc;
    nstep = (size_t)ndw + npw;
    for (i = 0; i < count; i++) {
      size_t dst = first + (size_t)i * nstep;
      if (is_ptr) {
        rc = link_ptr(b, nseg, dst + ndw, r.seg, r.word + i);
        if (rc) {
          upgrade_undo(b, &k, nseg, first - 1u,
                       1u + (size_t)count * nstep);
          return rc;
        }
      } else {
        memcpy(wbytes(b, nseg, dst),
               wbytes(b, r.seg, r.word) + (size_t)i * (obits / 8u),
               obits / 8u);
      }
    }
    if (owords)
      memset(wbytes(b, r.seg, r.word), 0, owords * CAPNP_WORD_BYTES);
  }
  blist_set(out, b, nseg, first, CAPNP_SZ_COMPOSITE, count,
            (uint32_t)ndw * 64u, npw);
  return CAPNP_OK;
}

int capnp_builder_get_list(const capnp_bptr_t *slot, int esize,
                           const capnp_ptr_t *dflt, capnp_blist_t *out) {
  capnp_builder_t *b;
  struct bref r;
  uint32_t count, obits;
  uint16_t dw, pw, optr;
  int rc, null, oes;
  if (!out || esize < CAPNP_SZ_VOID || esize > CAPNP_SZ_PTR)
    return CAPNP_ERR_ARG;
  if ((rc = raw_slot_checked(slot)) != CAPNP_OK)
    return rc;
  b = slot->b;
  if ((rc = slot_default(slot, dflt, &null)) != CAPNP_OK)
    return rc;
  if (null) {
    blist_set(out, b, slot->seg, slot->word, esize, 0, esize_bits[esize],
              esize == CAPNP_SZ_PTR);
    return CAPNP_OK;
  }
  if ((rc = bref_follow(b, slot->seg, slot->word, &r)) != CAPNP_OK)
    return rc;
  if (capnp_wp_kind(r.tag) != CAPNP_WK_LIST)
    return CAPNP_ERR_KIND;
  oes = capnp_wp_list_esize(r.tag);
  if (oes == CAPNP_SZ_COMPOSITE) {
    if ((rc = composite_at(b, &r, &count, &dw, &pw)) != CAPNP_OK)
      return rc;
    if (esize == CAPNP_SZ_BIT ||
        (esize >= CAPNP_SZ_BYTE && esize <= CAPNP_SZ_EIGHT && dw < 1) ||
        (esize == CAPNP_SZ_PTR && pw < 1))
      return CAPNP_ERR_KIND;
    blist_set(out, b, r.seg, r.word + 1u, CAPNP_SZ_COMPOSITE, count,
              (uint32_t)dw * 64u, pw);
    return CAPNP_OK;
  }
  count = capnp_wp_list_count(r.tag);
  obits = esize_bits[oes];
  optr = oes == CAPNP_SZ_PTR;
  if (esize == CAPNP_SZ_BIT) {
    if (oes != CAPNP_SZ_BIT)
      return CAPNP_ERR_KIND;
  } else if (oes == CAPNP_SZ_BIT || obits < esize_bits[esize] ||
             optr < (esize == CAPNP_SZ_PTR)) {
    return CAPNP_ERR_KIND;
  }
  if (!span_used(b, r.seg, r.word,
                 optr ? (uint64_t)count
                      : (uint64_t)bits_words((uint64_t)count * obits)))
    return CAPNP_ERR_BOUNDS;
  blist_set(out, b, r.seg, r.word, oes, count, obits, optr);
  return CAPNP_OK;
}

int capnp_builder_list_elem(const capnp_blist_t *l, uint32_t index,
                            capnp_bptr_t *body, uint32_t *bit_offset) {
  uint64_t off;
  if (!l || !body || !l->start.b)
    return CAPNP_ERR_ARG;
  if (index >= l->count)
    return CAPNP_ERR_BOUNDS;
  off = (uint64_t)index * l->step_bits;
  body->b = l->start.b;
  body->seg = l->start.seg;
  body->word = l->start.word + (size_t)(off / 64u);
  if (bit_offset)
    *bit_offset = (uint32_t)(off % 64u);
  return CAPNP_OK;
}

/* A byte list for getText or getData. Text needs the NUL. */
static int blob_at(const capnp_bptr_t *slot, int text, uint8_t **out,
                   size_t *len) {
  capnp_builder_t *b = slot->b;
  struct bref r;
  uint32_t count;
  uint8_t *p;
  int rc = bref_follow(b, slot->seg, slot->word, &r);
  if (rc)
    return rc;
  if (capnp_wp_kind(r.tag) != CAPNP_WK_LIST ||
      capnp_wp_list_esize(r.tag) != CAPNP_SZ_BYTE)
    return CAPNP_ERR_KIND;
  count = capnp_wp_list_count(r.tag);
  if (!span_used(b, r.seg, r.word, bits_words((uint64_t)count * 8u)))
    return CAPNP_ERR_BOUNDS;
  p = wbytes(b, r.seg, r.word);
  if (text) {
    if (count == 0 || p[count - 1u] != 0)
      return CAPNP_ERR_KIND;
    count--;
  }
  *out = p;
  *len = count;
  return CAPNP_OK;
}

int capnp_builder_get_text(const capnp_bptr_t *slot, const char *dflt,
                           size_t dflt_len, char **out, size_t *len) {
  int rc;
  if (!out || !len || (dflt_len && !dflt))
    return CAPNP_ERR_ARG;
  if ((rc = raw_slot_checked(slot)) != CAPNP_OK)
    return rc;
  if (load_w(slot->b, slot->seg, slot->word) == 0) {
    *out = NULL;
    *len = 0;
    if (dflt_len == 0)
      return CAPNP_OK;
    if ((rc = capnp_builder_set_text(slot, 0, 0, dflt, dflt_len)) != CAPNP_OK)
      return rc;
  }
  return blob_at(slot, 1, (uint8_t **)out, len);
}

int capnp_builder_get_data(const capnp_bptr_t *slot, const uint8_t *dflt,
                           size_t dflt_len, uint8_t **out, size_t *len) {
  int rc;
  if (!out || !len || (dflt_len && !dflt))
    return CAPNP_ERR_ARG;
  if ((rc = raw_slot_checked(slot)) != CAPNP_OK)
    return rc;
  if (load_w(slot->b, slot->seg, slot->word) == 0) {
    *out = NULL;
    *len = 0;
    if (dflt_len == 0)
      return CAPNP_OK;
    if ((rc = capnp_builder_set_data(slot, 0, 0, dflt, dflt_len)) != CAPNP_OK)
      return rc;
  }
  return blob_at(slot, 0, out, len);
}

int capnp_builder_get_u8(const capnp_bptr_t *body, uint32_t byte_offset,
                         uint8_t *out) {
  uint8_t *p;
  int rc;
  if (!out)
    return CAPNP_ERR_ARG;
  if ((rc = body_span_used(body, byte_offset, 1, &p)) != CAPNP_OK)
    return rc;
  *out = *p;
  return CAPNP_OK;
}

int capnp_builder_get_u16(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint16_t *out) {
  uint8_t *p;
  int rc;
  if (!out)
    return CAPNP_ERR_ARG;
  if ((rc = body_span_used(body, byte_offset, 2, &p)) != CAPNP_OK)
    return rc;
  *out = capnp_load_le16(p);
  return CAPNP_OK;
}

int capnp_builder_get_u32(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint32_t *out) {
  uint8_t *p;
  int rc;
  if (!out)
    return CAPNP_ERR_ARG;
  if ((rc = body_span_used(body, byte_offset, 4, &p)) != CAPNP_OK)
    return rc;
  *out = capnp_load_le32(p);
  return CAPNP_OK;
}

int capnp_builder_get_u64(const capnp_bptr_t *body, uint32_t byte_offset,
                          uint64_t *out) {
  uint8_t *p;
  int rc;
  if (!out)
    return CAPNP_ERR_ARG;
  if ((rc = body_span_used(body, byte_offset, 8, &p)) != CAPNP_OK)
    return rc;
  *out = capnp_load_le64(p);
  return CAPNP_OK;
}

int capnp_builder_get_f32(const capnp_bptr_t *body, uint32_t byte_offset,
                          float *out) {
  uint32_t bits;
  int rc;
  if (!out)
    return CAPNP_ERR_ARG;
  if ((rc = capnp_builder_get_u32(body, byte_offset, &bits)) != CAPNP_OK)
    return rc;
  memcpy(out, &bits, sizeof(bits));
  return CAPNP_OK;
}

int capnp_builder_get_f64(const capnp_bptr_t *body, uint32_t byte_offset,
                          double *out) {
  uint64_t bits;
  int rc;
  if (!out)
    return CAPNP_ERR_ARG;
  if ((rc = capnp_builder_get_u64(body, byte_offset, &bits)) != CAPNP_OK)
    return rc;
  memcpy(out, &bits, sizeof(bits));
  return CAPNP_OK;
}

int capnp_builder_get_bool(const capnp_bptr_t *body, uint32_t bit_offset,
                           int *out) {
  uint8_t *p;
  int rc;
  if (!out)
    return CAPNP_ERR_ARG;
  if ((rc = body_span_used(body, bit_offset / 8u, 1, &p)) != CAPNP_OK)
    return rc;
  *out = (*p >> (bit_offset % 8u)) & 1u;
  return CAPNP_OK;
}

int capnp_builder_reader(const capnp_builder_t *b, capnp_message_t *m) {
  capnp_segment_t *segs;
  uint32_t i;
  int rc;
  if (!b || !m || b->nsegs == 0 || !b->segs || b->segs[0].words == 0)
    return CAPNP_ERR_ARG;
#if SIZE_MAX <= UINT32_MAX
  if ((size_t)b->nsegs > SIZE_MAX / sizeof(*segs))
    return CAPNP_ERR_ALLOC;
#endif
  segs = (capnp_segment_t *)malloc((size_t)b->nsegs * sizeof(*segs));
  if (!segs)
    return CAPNP_ERR_ALLOC;
  for (i = 0; i < b->nsegs; i++) {
    segs[i].data = b->segs[i].data;
    segs[i].words = b->segs[i].words;
  }
  rc = capnp_message_from_segments(m, segs, b->nsegs);
  free(segs);
  if (rc)
    return rc;
  m->traversal_left = UINT64_MAX;
  m->depth_limit = INT_MAX;
  return CAPNP_OK;
}

int capnp_builder_reader_at(capnp_message_t *m, const capnp_bptr_t *slot,
                            capnp_ptr_t *out) {
  capnp_ptr_t holder;
  if (!m || !slot || !out)
    return CAPNP_ERR_ARG;
  if (slot->seg >= m->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (slot->word >= m->segs[slot->seg].words)
    return CAPNP_ERR_BOUNDS;
  memset(&holder, 0, sizeof(holder));
  holder.msg = m;
  holder.seg = slot->seg;
  holder.word = slot->word;
  holder.kind = CAPNP_PK_STRUCT;
  holder.pwords = 1;
  holder.depth_left = m->depth_limit;
  return capnp_getp(&holder, 0, out);
}

int capnp_builder_set_root(capnp_builder_t *b, const capnp_ptr_t *src,
                           capnp_bptr_t *root_out) {
  capnp_bptr_t root;
  int rc;
  if (!b || !src || b->nsegs == 0 || !b->segs)
    return CAPNP_ERR_ARG;
  if (b->segs[0].words == 0) {
    if ((rc = capnp_builder_root(b, &root)) != CAPNP_OK)
      return rc;
  } else {
    root.b = b;
    root.seg = 0;
    root.word = 0;
  }
  if ((rc = raw_slot_checked(&root)) != CAPNP_OK)
    return rc;
  if (drop_slot(b, 0, 0))
    return CAPNP_ERR_KIND;
  if ((rc = capnp_copy_ptr_keep_size(b, 0, 0, src)) != CAPNP_OK)
    return rc;
  if (root_out)
    *root_out = root;
  return CAPNP_OK;
}

/* SegmentBuilder::tryExtend: the object ends the used length and the
 * segment has room for the rest. */
static int seg_try_extend(capnp_builder_t *b, uint32_t seg, size_t from,
                          size_t to) {
  size_t room;
  if (b->segs[seg].words != from || to < from)
    return 0;
  room = malloc_mode(b) ? seg_fit(b, seg) : b->segs[seg].cap;
  if (room > lim_words(b))
    room = lim_words(b);
  if (to > room)
    return 0;
  if (to > b->segs[seg].cap && grow_exact(b, seg, to))
    return 0;
  if (to > from)
    memset(wbytes(b, seg, from), 0, (to - from) * CAPNP_WORD_BYTES);
  b->segs[seg].words = to;
  return 1;
}

/* SegmentBuilder::tryTruncate, except that the used length stays past
 * any live object, such as a zero-word list that names the old end. */
static void seg_try_truncate(capnp_builder_t *b, uint32_t seg, size_t from,
                             size_t to) {
  size_t pin, opin;
  if (b->segs[seg].words != from || to >= from)
    return;
  pin = empty_list_pin(b, seg);
  orphan_seg_scan(b, seg, &opin);
  if (opin > pin)
    pin = opin;
  if (pin > to)
    to = pin < from ? pin : from;
  if (from > to)
    memset(wbytes(b, seg, to), 0, (from - to) * CAPNP_WORD_BYTES);
  b->segs[seg].words = to;
}

/* A far-disowned orphan keeps its landing pad, which orphan free walks,
 * so the pad's list pointer follows the new length. */
static void far_tag_set(capnp_builder_t *b, uint64_t far_wire, int esize,
                        uint32_t count) {
  uint32_t pseg = capnp_wp_far_seg(far_wire);
  size_t poff = capnp_wp_far_off(far_wire);
  if (pseg >= b->nsegs)
    return;
  if (capnp_wp_far_two(far_wire)) {
    if (poff + 1u < b->segs[pseg].words)
      store_w(b, pseg, poff + 1u, capnp_wp_make_list(0, esize, count));
  } else if (poff < b->segs[pseg].words) {
    uint64_t w = load_w(b, pseg, poff);
    store_w(b, pseg, poff,
            capnp_wp_make_list(capnp_wp_offset(w), esize, count));
  }
}

static void orphan_sync(capnp_orphan_t *o, uint32_t idx) {
  struct capnp_builder_priv *priv = builder_priv(o->b);
  struct capnp_oref *rec = &priv->orefs[idx];
  rec->seg = o->seg;
  rec->word = o->word;
  rec->esize = (uint8_t)o->esize;
  rec->count = o->count;
  if (rec->far_wire)
    far_tag_set(o->b, rec->far_wire, o->esize, o->count);
}

/* `*o = kj::mv(replacement)`: the old orphan is freed and `o` takes the
 * new one's handle and record. */
static int orphan_replace(capnp_orphan_t *o, capnp_orphan_t *n) {
  struct capnp_builder_priv *priv;
  uint32_t idx;
  int rc = capnp_builder_orphan_free(o);
  *o = *n;
  if (orphan_lookup_index(o, &priv, &idx))
    priv->orefs[idx].owner_id = (uintptr_t)o;
  return rc;
}

/* StructBuilder zeroObject over one element: its pointers, then its words. */
static int zero_elem(capnp_builder_t *b, uint32_t seg, size_t body,
                     uint16_t dw, uint16_t pw) {
  uint16_t j;
  int rc;
  for (j = 0; j < pw; j++)
    if ((rc = clear_word(b, seg, body + dw + j)) != CAPNP_OK)
      return rc;
  if ((size_t)dw + pw)
    memset(wbytes(b, seg, body), 0, ((size_t)dw + pw) * CAPNP_WORD_BYTES);
  return CAPNP_OK;
}

static int truncate_composite(capnp_orphan_t *o, uint32_t idx,
                              uint32_t size) {
  capnp_builder_t *b = o->b;
  capnp_orphan_t n;
  capnp_bptr_t first;
  uint64_t tag, sw, osw;
  uint32_t old_n, i;
  uint16_t dw, pw, j;
  size_t step, target, old_words;
  int rc;
  if (!span_used(b, o->seg, o->word, 1u + (uint64_t)o->count))
    return CAPNP_ERR_BOUNDS;
  tag = load_w(b, o->seg, o->word);
  if (capnp_wp_kind(tag) != CAPNP_WK_STRUCT)
    return CAPNP_ERR_KIND;
  dw = capnp_wp_struct_dwords(tag);
  pw = capnp_wp_struct_pwords(tag);
  step = (size_t)dw + pw;
  old_n = tag_elems(tag);
  target = o->word + 1u;
  old_words = o->count;
  sw = (uint64_t)size * step;
  osw = (uint64_t)old_n * step;
  if (sw > CAPNP_BUILDER_MAX_SEGMENT_WORDS || osw > old_words)
    return CAPNP_ERR_BOUNDS;
  if (size <= old_n) {
    for (i = size; i < old_n; i++)
      if ((rc = zero_elem(b, o->seg, target + (size_t)i * step, dw, pw)) !=
          CAPNP_OK)
        return rc;
    store_w(b, o->seg, o->word, capnp_wp_make_struct((int32_t)size, dw, pw));
    o->count = (uint32_t)sw;
    orphan_sync(o, idx);
    seg_try_truncate(b, o->seg, target + old_words, target + (size_t)sw);
    return CAPNP_OK;
  }
  if (sw <= old_words) {
    memset(wbytes(b, o->seg, target + (size_t)osw), 0,
           (size_t)(sw - osw) * CAPNP_WORD_BYTES);
    store_w(b, o->seg, o->word, capnp_wp_make_struct((int32_t)size, dw, pw));
    return CAPNP_OK;
  }
  if (seg_try_extend(b, o->seg, target + old_words, target + (size_t)sw)) {
    store_w(b, o->seg, o->word, capnp_wp_make_struct((int32_t)size, dw, pw));
    o->count = (uint32_t)sw;
    orphan_sync(o, idx);
    return CAPNP_OK;
  }
  if ((rc = capnp_builder_new_orphan_struct_list(b, size, dw, pw, &n,
                                                 &first)) != CAPNP_OK)
    return rc;
  for (i = 0; i < old_n; i++) {
    size_t src = target + (size_t)i * step;
    size_t dst = first.word + (size_t)i * step;
    if (dw)
      memcpy(wbytes(b, n.seg, dst), wbytes(b, o->seg, src),
             (size_t)dw * CAPNP_WORD_BYTES);
    for (j = 0; j < pw; j++)
      if ((rc = link_ptr(b, n.seg, dst + dw + j, o->seg, src + dw + j)) !=
          CAPNP_OK) {
        memset(wbytes(b, n.seg, first.word), 0,
               (size_t)sw * CAPNP_WORD_BYTES);
        capnp_builder_orphan_free(&n);
        return rc;
      }
  }
  for (i = 0; i < old_n; i++)
    for (j = 0; j < pw; j++)
      store_w(b, o->seg, target + (size_t)i * step + dw + j, 0);
  return orphan_replace(o, &n);
}

static int truncate_ptrs(capnp_orphan_t *o, uint32_t idx, uint32_t size) {
  capnp_builder_t *b = o->b;
  capnp_orphan_t n;
  capnp_bptr_t start;
  uint32_t old = o->count, i;
  int rc;
  if (!span_used(b, o->seg, o->word, old))
    return CAPNP_ERR_BOUNDS;
  if (size <= old) {
    for (i = size; i < old; i++)
      if ((rc = zero_slot_fars(b, o->seg, o->word + i)) != CAPNP_OK)
        return rc;
    o->count = size;
    orphan_sync(o, idx);
    seg_try_truncate(b, o->seg, o->word + old, o->word + size);
    return CAPNP_OK;
  }
  if (seg_try_extend(b, o->seg, o->word + old, o->word + size)) {
    o->count = size;
    orphan_sync(o, idx);
    return CAPNP_OK;
  }
  if ((rc = capnp_builder_new_orphan_list(b, CAPNP_SZ_PTR, size, &n,
                                          &start)) != CAPNP_OK)
    return rc;
  for (i = 0; i < old; i++)
    if ((rc = link_ptr(b, n.seg, start.word + i, o->seg, o->word + i)) !=
        CAPNP_OK) {
      memset(wbytes(b, n.seg, start.word), 0,
             (size_t)size * CAPNP_WORD_BYTES);
      capnp_builder_orphan_free(&n);
      return rc;
    }
  if (old)
    memset(wbytes(b, o->seg, o->word), 0, (size_t)old * CAPNP_WORD_BYTES);
  return orphan_replace(o, &n);
}

static int truncate_data(capnp_orphan_t *o, uint32_t idx, uint32_t size,
                         int is_text) {
  capnp_builder_t *b = o->b;
  capnp_orphan_t n;
  capnp_bptr_t start;
  uint32_t bits = esize_bits[o->esize];
  size_t owords = bits_words((uint64_t)o->count * bits);
  size_t nwords = bits_words((uint64_t)size * bits);
  int rc;
  if (is_text && o->esize != CAPNP_SZ_BYTE)
    return CAPNP_ERR_KIND;
  if (!span_used(b, o->seg, o->word, owords))
    return CAPNP_ERR_BOUNDS;
  if (size <= o->count) {
    size_t keep = (size_t)(((uint64_t)size * bits + 7u) / 8u) - (size_t)is_text;
    memset(wbytes(b, o->seg, o->word) + keep, 0,
           owords * CAPNP_WORD_BYTES - keep);
    o->count = size;
    orphan_sync(o, idx);
    seg_try_truncate(b, o->seg, o->word + owords, o->word + nwords);
    return CAPNP_OK;
  }
  if (seg_try_extend(b, o->seg, o->word + owords, o->word + nwords)) {
    o->count = size;
    orphan_sync(o, idx);
    return CAPNP_OK;
  }
  if ((rc = capnp_builder_new_orphan_list(b, o->esize, size, &n, &start)) !=
      CAPNP_OK)
    return rc;
  if (owords)
    memcpy(wbytes(b, n.seg, start.word), wbytes(b, o->seg, o->word),
           owords * CAPNP_WORD_BYTES);
  return orphan_replace(o, &n);
}

static int orphan_resize(capnp_orphan_t *o, uint32_t size, int is_text,
                         int esize, uint16_t edw, uint16_t epw) {
  capnp_orphan_t n;
  uint32_t idx;
  int rc;
  if (!orphan_lookup_index(o, NULL, &idx))
    return CAPNP_ERR_ARG;
  if (size > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
    return CAPNP_ERR_BOUNDS;
  if (o->kind == CAPNP_PK_NULL) {
    if (size == 0)
      return CAPNP_OK;
    if (is_text) {
      if (size >= CAPNP_BUILDER_MAX_SEGMENT_WORDS)
        return CAPNP_ERR_BOUNDS;
      rc = capnp_builder_new_orphan_list(o->b, CAPNP_SZ_BYTE, size + 1u, &n,
                                         NULL);
    } else if (esize == CAPNP_SZ_COMPOSITE) {
      rc = capnp_builder_new_orphan_struct_list(o->b, size, edw, epw, &n,
                                                NULL);
    } else {
      rc = capnp_builder_new_orphan_list(o->b, esize, size, &n, NULL);
    }
    if (rc)
      return rc;
    return orphan_replace(o, &n);
  }
  if (o->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  if (o->seg >= o->b->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (is_text) {
    if (size >= CAPNP_BUILDER_MAX_SEGMENT_WORDS)
      return CAPNP_ERR_BOUNDS;
    size++;
  }
  if (o->esize == CAPNP_SZ_COMPOSITE)
    return truncate_composite(o, idx, size);
  if (o->esize == CAPNP_SZ_PTR)
    return truncate_ptrs(o, idx, size);
  return truncate_data(o, idx, size, is_text);
}

int capnp_builder_orphan_truncate(capnp_orphan_t *o, uint32_t count,
                                  int esize, uint16_t elem_dwords,
                                  uint16_t elem_pwords) {
  if (esize < CAPNP_SZ_VOID || esize > CAPNP_SZ_COMPOSITE)
    return CAPNP_ERR_ARG;
  return orphan_resize(o, count, 0, esize, elem_dwords, elem_pwords);
}

int capnp_builder_orphan_truncate_text(capnp_orphan_t *o, uint32_t len) {
  return orphan_resize(o, len, 1, CAPNP_SZ_BYTE, 0, 0);
}
