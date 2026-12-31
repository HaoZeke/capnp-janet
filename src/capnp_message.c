#include "capnp_internal.h"

#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_pointer.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CAPNP_WIRE_MAX_SEGMENT_WORDS ((size_t)((1u << 29) - 1u))
#define CAPNP_MSG_READY 0xC4A7019E11D0ULL
/* A parse replaces the high 32 bits with a stamp, so liveness reads the
 * low 32 bits only. */
#define CAPNP_MSG_LIVE_MASK 0xFFFFFFFFULL

static int msg_live(const capnp_message_t *m) {
  return (m->ready & CAPNP_MSG_LIVE_MASK) ==
         (CAPNP_MSG_READY & CAPNP_MSG_LIVE_MASK);
}

/* The segment table is nsegs segment records, the same allocation the
 * loader used before the per-message load record. The record itself
 * lives on the loader object. A thread-local table points at it, so
 * the segment allocation does not grow. */
#define LOAD_SLOTS 64
struct load_extra {
  const capnp_message_t *msg;
  struct capnp_load_st *st;
  struct load_extra *next;
};
static _Thread_local struct {
  const capnp_message_t *msg;
  struct capnp_load_st *st;
} load_slots[LOAD_SLOTS];
static _Thread_local struct load_extra *load_more;

static void load_unbind(const capnp_message_t *m) {
  int i;
  struct load_extra **pp;
  if (!m)
    return;
  for (i = 0; i < LOAD_SLOTS; i++) {
    if (load_slots[i].msg == m) {
      load_slots[i].msg = NULL;
      load_slots[i].st = NULL;
    }
  }
  pp = &load_more;
  while (*pp) {
    if ((*pp)->msg == m) {
      struct load_extra *dead = *pp;
      *pp = dead->next;
      free(dead);
      continue;
    }
    pp = &(*pp)->next;
  }
}

static capnp_segment_t *seg_new(uint32_t nsegs) {
  return (capnp_segment_t *)malloc((size_t)nsegs * sizeof(capnp_segment_t));
}

static void free_segs(capnp_message_t *m) {
  if (!m || !m->segs)
    return;
  free(m->segs);
  m->segs = NULL;
  m->nsegs = 0;
}

struct capnp_load_st *capnp_load_state(const capnp_message_t *m) {
  int i;
  struct load_extra *ex;
  if (!m)
    return NULL;
  for (i = 0; i < LOAD_SLOTS; i++) {
    if (load_slots[i].msg == m)
      return load_slots[i].st;
  }
  for (ex = load_more; ex; ex = ex->next) {
    if (ex->msg == m)
      return ex->st;
  }
  return NULL;
}

void capnp_load_bind(capnp_message_t *m, struct capnp_load_st *st) {
  int i, slot = -1;
  struct load_extra *ex;
  if (!m)
    return;
  for (i = 0; i < LOAD_SLOTS; i++) {
    if (load_slots[i].msg == m) {
      load_slots[i].st = st;
      return;
    }
    if (slot < 0 && !load_slots[i].msg)
      slot = i;
  }
  if (slot >= 0) {
    load_slots[slot].msg = m;
    load_slots[slot].st = st;
    return;
  }
  ex = (struct load_extra *)malloc(sizeof(*ex));
  if (!ex)
    return;
  ex->msg = m;
  ex->st = st;
  ex->next = load_more;
  load_more = ex;
}

void capnp_load_set(capnp_message_t *m, int what, uint64_t a, uint64_t b,
                    int k) {
  struct capnp_load_st *st = capnp_load_state(m);
  if (!st)
    return;
  st->fault.what = what;
  st->fault.a = a;
  st->fault.b = b;
  st->fault.k = k;
}

capnp_fault_t capnp_load_fault(const capnp_message_t *m) {
  struct capnp_load_st *st = capnp_load_state(m);
  if (!st)
    return (capnp_fault_t){0};
  return st->fault;
}

void capnp_load_held(capnp_message_t *m, int on) {
  struct capnp_load_st *st = capnp_load_state(m);
  if (st)
    st->held = on ? 1 : 0;
}

static void amp_take(const capnp_message_t *m, uint64_t n);
static void hold_take(const capnp_message_t *m, uint64_t n);
static int copy_on(const capnp_message_t *m);

static void fault_set(const capnp_message_t *m, int what, uint64_t a,
                      uint64_t b, int k) {
  capnp_load_set((capnp_message_t *)m, what, a, b, k);
}

/* m must already be zeroed or initialized. ready is only meaningful
 * then: the magic value owns segs and owned, and any other value does
 * not. */
static void release_if_live(capnp_message_t *m) {
  if (!m || !msg_live(m))
    return;
  load_unbind(m);
  free(m->owned);
  free_segs(m);
  m->owned = NULL;
  m->owned_len = 0;
  m->ready = 0;
}

void capnp_message_init(capnp_message_t *m) {
  memset(m, 0, sizeof(*m));
  m->traversal_left = CAPNP_DEFAULT_TRAVERSAL_WORDS;
  m->depth_limit = CAPNP_DEFAULT_DEPTH_LIMIT;
  m->ready = CAPNP_MSG_READY;
}

/* Stamps come from 1 shared 32-bit counter, which each thread takes in
 * blocks of STAMP_BLOCK, so most parses write no shared memory. The
 * counter wraps after 2^20 blocks. A thread that exits drops the rest of
 * its block, so 2^20 threads that each parse once also wrap it. */
#define STAMP_BLOCK 4096u
#if defined(__STDC_NO_ATOMICS__)
#if defined(_MSC_VER)
#include <intrin.h>
static volatile long stamp_blocks;
static uint32_t stamp_block_take(void) {
  return (uint32_t)_InterlockedExchangeAdd(&stamp_blocks, (long)STAMP_BLOCK);
}
#elif defined(__GNUC__) || defined(__clang__)
static uint32_t stamp_blocks;
static uint32_t stamp_block_take(void) {
  return __atomic_fetch_add(&stamp_blocks, STAMP_BLOCK, __ATOMIC_RELAXED);
}
#else
/* 2 threads can take the same block here, so a view can miss a re-parse
 * at the same address and size. */
static uint32_t stamp_blocks;
static uint32_t stamp_block_take(void) {
  uint32_t first = stamp_blocks;
  stamp_blocks += STAMP_BLOCK;
  return first;
}
#endif
#else
#include <stdatomic.h>
static atomic_uint_least32_t stamp_blocks;
static uint32_t stamp_block_take(void) {
  return (uint32_t)atomic_fetch_add_explicit(&stamp_blocks, STAMP_BLOCK,
                                             memory_order_relaxed);
}
#endif
static _Thread_local uint32_t stamp_next, stamp_end;

/* The hash indexes of the schema loader take 1 seed per process, so a
 * request cannot be built to put its ids or names in 1 probe chain. Every
 * index is lookup-only, so the seed changes no result. With no atomics, 2
 * threads could draw 2 seeds for 1 index, so the seed stays fixed. */
#if defined(__STDC_NO_ATOMICS__) && !defined(_MSC_VER) &&                     \
    !defined(__GNUC__) && !defined(__clang__)
uint64_t capnp_hash_seed(void) { return 0x9e3779b97f4a7c15ull; }
#else
static uint32_t seed_draw(const void *where) {
  int here;
  uint64_t s = (uint64_t)time(NULL) ^ (uint64_t)clock() << 32 ^
               (uint64_t)(uintptr_t)&here ^ (uint64_t)(uintptr_t)where << 16;
#ifdef TIME_UTC
  struct timespec t;
  if (timespec_get(&t, TIME_UTC))
    s ^= (uint64_t)t.tv_nsec << 24 ^ (uint64_t)t.tv_sec;
#endif
  s ^= s >> 33;
  s *= 0xff51afd7ed558ccdull;
  s ^= s >> 33;
  return (uint32_t)(s ^ s >> 32) | 1u;
}
#if defined(__STDC_NO_ATOMICS__)
#if defined(_MSC_VER)
static volatile long hash_seed_v;
static uint32_t hash_seed_get(void) {
  long s = _InterlockedCompareExchange(&hash_seed_v, 0, 0);
  if (!s) {
    long n = (long)seed_draw((const void *)&hash_seed_v);
    s = _InterlockedCompareExchange(&hash_seed_v, n, 0);
    if (!s)
      s = n;
  }
  return (uint32_t)s;
}
#else
static uint32_t hash_seed_v;
static uint32_t hash_seed_get(void) {
  uint32_t s = __atomic_load_n(&hash_seed_v, __ATOMIC_RELAXED);
  if (!s) {
    uint32_t n = seed_draw((const void *)&hash_seed_v);
    if (__atomic_compare_exchange_n(&hash_seed_v, &s, n, 0, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED))
      s = n;
  }
  return s;
}
#endif
#else
static atomic_uint_least32_t hash_seed_v;
static uint32_t hash_seed_get(void) {
  uint_least32_t s = atomic_load_explicit(&hash_seed_v, memory_order_relaxed);
  if (!s) {
    uint_least32_t n = seed_draw((const void *)&hash_seed_v);
    if (atomic_compare_exchange_strong_explicit(&hash_seed_v, &s, n,
                                                memory_order_relaxed,
                                                memory_order_relaxed))
      s = n;
  }
  return (uint32_t)s;
}
#endif

uint64_t capnp_hash_seed(void) {
  uint64_t s = (uint64_t)hash_seed_get() * 0x9e3779b97f4a7c15ull;
  return s ^ s >> 29;
}
#endif

/* A parse writes a fresh stamp into the high 32 bits of ready, so a view
 * of an earlier parse is stale even when the new buffer has the same
 * address and size. A stamp repeats only after the counter wraps. */
static void parse_stamp(capnp_message_t *m) {
  uint32_t n;
  do {
    if (stamp_next == stamp_end) {
      stamp_next = stamp_block_take();
      stamp_end = stamp_next + STAMP_BLOCK;
    }
    n = stamp_next++;
  } while (n == 0 || n == (uint32_t)(CAPNP_MSG_READY >> 32));
  m->ready = ((uint64_t)n << 32) | (CAPNP_MSG_READY & CAPNP_MSG_LIVE_MASK);
}

void capnp_message_free(capnp_message_t *m) {
  if (!m || !msg_live(m))
    return;
  load_unbind(m);
  free(m->owned);
  free_segs(m);
  memset(m, 0, sizeof(*m));
}

static int attach_segments(capnp_message_t *m, const capnp_segment_t *segs,
                           uint32_t nsegs) {
  uint32_t i;
  if (nsegs == 0)
    return CAPNP_ERR_FRAMING;
  for (i = 0; i < nsegs; i++) {
    if (!segs || !segs[i].data || (segs[i].words == 0 && i == 0) ||
        segs[i].words > CAPNP_WIRE_MAX_SEGMENT_WORDS)
      return CAPNP_ERR_FRAMING;
  }
  capnp_segment_t *table = seg_new(nsegs);
  if (!table)
    return CAPNP_ERR_ALLOC;
  memcpy(table, segs, (size_t)nsegs * sizeof(capnp_segment_t));
  free_segs(m);
  m->segs = table;
  m->nsegs = nsegs;
  return CAPNP_OK;
}

int capnp_message_from_segments(capnp_message_t *m, const capnp_segment_t *segs,
                               uint32_t nsegs) {
  release_if_live(m);
  capnp_message_init(m);
  parse_stamp(m);
  return attach_segments(m, segs, nsegs);
}

/*
 * Stream framing:
 *   u32 segmentCountMinusOne
 *   u32 sizes[segmentCount]   (in words)
 *   pad to 8-byte boundary
 *   segment0 bytes ...
 */
static int parse_flat(capnp_message_t *m, const uint8_t *data, size_t len,
                      int copy) {
  uint32_t nsegs, i;
  size_t table_bytes, total_words, body, off;
  uint32_t *sizes;
  const uint8_t *base;
  capnp_segment_t *table;

  if (len < 8)
    return CAPNP_ERR_FRAMING;
  nsegs = capnp_load_le32(data) + 1u;
  if (nsegs == 0)
    return CAPNP_ERR_FRAMING;
  /* A 32-bit size_t cannot hold a segment table past SIZE_MAX/4.
   * On a wider size_t the comparison is out of range for nsegs. */
#if UINT32_MAX > SIZE_MAX / 4u
  if ((size_t)nsegs > (SIZE_MAX / 4u) - 1u)
    return CAPNP_ERR_FRAMING;
#endif
  table_bytes = 4u + 4u * (size_t)nsegs;
  if (table_bytes % 8u != 0)
    table_bytes += 4u; /* pad */
  if (len < table_bytes)
    return CAPNP_ERR_FRAMING;

  sizes = (uint32_t *)malloc((size_t)nsegs * sizeof(uint32_t));
  if (!sizes)
    return CAPNP_ERR_ALLOC;
  total_words = 0;
  for (i = 0; i < nsegs; i++) {
    sizes[i] = capnp_load_le32(data + 4 + 4 * i);
    if (sizes[i] > CAPNP_WIRE_MAX_SEGMENT_WORDS) {
      free(sizes);
      return CAPNP_ERR_FRAMING;
    }
    if ((size_t)sizes[i] > SIZE_MAX - total_words) {
      free(sizes);
      return CAPNP_ERR_FRAMING;
    }
    total_words += sizes[i];
  }
  if (total_words > (SIZE_MAX - table_bytes) / CAPNP_WORD_BYTES) {
    free(sizes);
    return CAPNP_ERR_FRAMING;
  }
  body = table_bytes + total_words * CAPNP_WORD_BYTES;
  if (body > len) {
    free(sizes);
    return CAPNP_ERR_FRAMING;
  }

  if (copy) {
    m->owned = (uint8_t *)malloc(body);
    if (!m->owned) {
      free(sizes);
      return CAPNP_ERR_ALLOC;
    }
    memcpy(m->owned, data, body);
    m->owned_len = body;
    base = m->owned;
  } else {
    base = data;
  }

  table = seg_new(nsegs);
  if (!table) {
    free(m->owned);
    m->owned = NULL;
    m->owned_len = 0;
    free(sizes);
    return CAPNP_ERR_ALLOC;
  }
  off = table_bytes;
  for (i = 0; i < nsegs; i++) {
    table[i].data = base + off;
    table[i].words = sizes[i];
    off += (size_t)sizes[i] * CAPNP_WORD_BYTES;
  }
  free(sizes);
  free_segs(m);
  m->segs = table;
  m->nsegs = nsegs;
  return CAPNP_OK;
}

/* FlatArrayMessageReader takes words, not bytes. A partial first word
 * is rejected before the message is touched. Zero words is an empty
 * message: the constructor returns with no segment. */
static int open_flat(capnp_message_t *m, const uint8_t *data, size_t len,
                     int copy) {
  if (len > 0 && len < CAPNP_WORD_BYTES)
    return CAPNP_ERR_FRAMING;
  release_if_live(m);
  capnp_message_init(m);
  parse_stamp(m);
  if (len == 0)
    return CAPNP_OK;
  return parse_flat(m, data, len, copy);
}

int capnp_message_from_flat(capnp_message_t *m, const uint8_t *data,
                            size_t len) {
  return open_flat(m, data, len, 1);
}

int capnp_message_view_flat(capnp_message_t *m, const uint8_t *data,
                            size_t len) {
  return open_flat(m, data, len, 0);
}

static int bounds_word(const capnp_message_t *m, uint32_t seg, size_t word) {
  if (seg >= m->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (word >= m->segs[seg].words)
    return CAPNP_ERR_BOUNDS;
  return CAPNP_OK;
}

/* capnp-eval clears the data of a segment that a stream reader would
 * read lazily and could not. ReaderArena::tryGetSegment fails there,
 * before any bounds check, and so does following a far pointer here. */
static int seg_unread(const capnp_message_t *m, uint32_t seg) {
  return seg < m->nsegs && m->segs[seg].data == NULL;
}

static uint64_t read_word(const capnp_message_t *m, uint32_t seg, size_t word) {
  return capnp_load_le64(m->segs[seg].data + word * CAPNP_WORD_BYTES);
}

static int charge(capnp_message_t *m, uint64_t words) {
  if (words > m->traversal_left)
    { fault_set(m, CAPNP_FAULT_TRAVERSAL, 0, 0, 0);
    return CAPNP_ERR_TRAVERSAL;
  }
  m->traversal_left -= words;
  return CAPNP_OK;
}

static int resolve_ptr(capnp_message_t *m, uint32_t seg, size_t word,
                       int depth, capnp_ptr_t *out);

/* `depth` is the number of further pointer follows allowed from this object. */
static void fill_obj(capnp_ptr_t *out, capnp_message_t *m, uint32_t seg,
                     size_t word, int kind, int depth) {
  out->msg = m;
  out->seg = seg;
  out->word = word;
  out->kind = kind;
  out->dwords = 0;
  out->pwords = 0;
  out->esize = 0;
  out->count = 0;
  out->step_words = 0;
  out->body_byte = 0;
  out->data_bits = 0;
  out->depth_left = depth;
}

/* SegmentReader::checkOffset. An offset outside the segment lands on the
 * segment end. A zero-word object at that end is in bounds. Near, far,
 * and double-far targets all use this. */
static size_t check_off(const capnp_message_t *m, uint32_t seg, int64_t from,
                        int64_t off) {
  int64_t words, min, max;
  if (seg >= m->nsegs)
    return 0;
  words = (int64_t)m->segs[seg].words;
  min = -from;
  max = words - from;
  if (off >= min && off <= max)
    return (size_t)(from + off);
  return (size_t)words;
}

/* Word count of a non-composite list body. Composite lists carry a tag
 * and are never a zero-word object. */
static int list_body_words(int esize, uint32_t count, size_t *out) {
  size_t n;
  switch (esize) {
  case CAPNP_SZ_VOID:
    n = 0;
    break;
  case CAPNP_SZ_BIT:
    n = ((size_t)count + 63u) / 64u;
    break;
  case CAPNP_SZ_BYTE:
    n = ((size_t)count + 7u) / 8u;
    break;
  case CAPNP_SZ_TWO:
    n = ((size_t)count + 3u) / 4u;
    break;
  case CAPNP_SZ_FOUR:
    n = ((size_t)count + 1u) / 2u;
    break;
  case CAPNP_SZ_EIGHT:
  case CAPNP_SZ_PTR:
    n = (size_t)count;
    break;
  default:
    return -1;
  }
  *out = n;
  return 0;
}

static int list_zero_words(int esize, uint32_t count) {
  size_t n = 0;
  if (esize == CAPNP_SZ_COMPOSITE)
    return 0;
  if (list_body_words(esize, count, &n))
    return 0;
  return n == 0;
}

static int land_struct(capnp_message_t *m, uint32_t seg, size_t body,
                       uint16_t dwords, uint16_t pwords, int depth,
                       capnp_ptr_t *out) {
  size_t nwords = (size_t)dwords + (size_t)pwords;
  /* `depth` is what the struct may still follow: C++ readStructPointer
   * needs the reader's nestingLimit above zero. */
  if (depth < 0)
    { fault_set(m, CAPNP_FAULT_DEPTH, 0, 0, 0);
    return CAPNP_ERR_DEPTH;
  }
  if (seg >= m->nsegs)
    return CAPNP_ERR_SEGMENT;
  /* checkOffset clamps an out-of-range target to the segment end.
   * checkObject then accepts a zero-word object and rejects any other. */
  if (body > m->segs[seg].words) {
    if (nwords != 0)
      { fault_set(m, CAPNP_FAULT_STRUCT_OOB, 0, 0, 0);
      return CAPNP_ERR_BOUNDS;
    }
    body = m->segs[seg].words;
  }
  fill_obj(out, m, seg, body, CAPNP_PK_STRUCT, depth);
  out->dwords = dwords;
  out->pwords = pwords;
  if (nwords == 0)
    return charge(m, 0);
  if (body > SIZE_MAX - nwords)
    { fault_set(m, CAPNP_FAULT_STRUCT_OOB, 0, 0, 0);
    return CAPNP_ERR_BOUNDS;
  }
  if (bounds_word(m, seg, body) || bounds_word(m, seg, body + nwords - 1))
    { fault_set(m, CAPNP_FAULT_STRUCT_OOB, 0, 0, 0);
    return CAPNP_ERR_BOUNDS;
  }
  if (charge(m, nwords))
    return CAPNP_ERR_TRAVERSAL;
  /* The size walk recorded this body for the copy. This read is that copy. */
  hold_take(m, nwords);
  return CAPNP_OK;
}

static int land_list(capnp_message_t *m, uint32_t seg, size_t start, int esize,
                     uint32_t count, int depth, capnp_ptr_t *out) {
  if (depth < 0)
    { fault_set(m, CAPNP_FAULT_DEPTH, 0, 0, 0);
    return CAPNP_ERR_DEPTH;
  }
  if (seg >= m->nsegs)
    return CAPNP_ERR_SEGMENT;
  /* Same clamp as SegmentReader::checkOffset. A zero-word list whose
   * target is past the segment end is an empty list at that end. */
  if (start > m->segs[seg].words) {
    if (!list_zero_words(esize, count))
      { fault_set(m, CAPNP_FAULT_LIST_OOB, 0, 0, esize);
      return CAPNP_ERR_BOUNDS;
    }
    start = m->segs[seg].words;
  }
  fill_obj(out, m, seg, start, CAPNP_PK_LIST, depth);
  out->esize = esize;
  out->count = count;
  if (esize == CAPNP_SZ_COMPOSITE) {
    uint64_t tag, span;
    uint32_t elems;
    uint16_t dw, pw;
    uint32_t step;
    /* readListPointer bounds-checks wordCount + 1 before it reads the
     * tag. The tag word and the claimed body are one charge. A span
     * past the end of the segment spends nothing. */
    span = (uint64_t)count + 1u;
    if ((uint64_t)start > (uint64_t)m->segs[seg].words ||
        span > (uint64_t)m->segs[seg].words - (uint64_t)start)
      { fault_set(m, CAPNP_FAULT_LIST_OOB, 0, 0, CAPNP_SZ_COMPOSITE);
      return CAPNP_ERR_BOUNDS;
    }
    if (charge(m, span))
      return CAPNP_ERR_TRAVERSAL;
    tag = read_word(m, seg, start);
    if (capnp_wp_kind(tag) != CAPNP_WK_STRUCT)
      { fault_set(m, CAPNP_FAULT_TAG, 0, 0, capnp_wp_kind(tag));
      return CAPNP_ERR_KIND;
    }
    elems = ((uint32_t)tag >> 2) & 0x1fffffffu;
    dw = capnp_wp_struct_dwords(tag);
    pw = capnp_wp_struct_pwords(tag);
    step = (uint32_t)dw + (uint32_t)pw;
    if ((uint64_t)elems * (uint64_t)step > (uint64_t)count)
      { fault_set(m, CAPNP_FAULT_OVERRUN, (uint64_t)elems * (uint64_t)step, count, 0);
      return CAPNP_ERR_BOUNDS;
    }
    out->count = elems;
    out->dwords = dw;
    out->pwords = pw;
    out->step_words = step;
    out->word = start + 1;
    /* elems * step fits in the wire word count, and that count fits in
     * the segment. Every in-range pointer word is inside this span.
     * body_byte is the upgrade-view data offset, which a list leaves
     * at zero. 1 records the span so getStructElement can skip the
     * per-element segment walk. */
    out->body_byte = 1;
    /* This span charge is copyPointer's boundsCheck of wordCount + 1.
     * A zero-size list then pays amplifiedRead of the element count. */
    if (copy_on(m))
      hold_take(m, (uint64_t)count + 1u);
    if (step == 0) {
      amp_take(m, copy_on(m) ? (uint64_t)elems : (uint64_t)elems + 1u);
      return charge(m, (uint64_t)elems);
    }
    return CAPNP_OK;
  }

  {
    uint64_t bits = 0, words;
    switch (esize) {
    case CAPNP_SZ_VOID:
      bits = 0;
      break;
    case CAPNP_SZ_BIT:
      bits = (uint64_t)count;
      break;
    case CAPNP_SZ_BYTE:
      bits = (uint64_t)count * 8u;
      break;
    case CAPNP_SZ_TWO:
      bits = (uint64_t)count * 16u;
      break;
    case CAPNP_SZ_FOUR:
      bits = (uint64_t)count * 32u;
      break;
    case CAPNP_SZ_EIGHT:
    case CAPNP_SZ_PTR:
      bits = (uint64_t)count * 64u;
      break;
    default:
      return CAPNP_ERR_KIND;
    }
    words = (bits + 63u) / 64u;
    if (words) {
      if (start > SIZE_MAX - (size_t)(words - 1))
        { fault_set(m, CAPNP_FAULT_LIST_OOB, 0, 0, esize);
        return CAPNP_ERR_BOUNDS;
      }
      if (bounds_word(m, seg, start + (size_t)words - 1))
        { fault_set(m, CAPNP_FAULT_LIST_OOB, 0, 0, esize);
        return CAPNP_ERR_BOUNDS;
      }
    }
    if (esize == CAPNP_SZ_VOID) {
      amp_take(m, count);
      return charge(m, count);
    }
    if (charge(m, words))
      return CAPNP_ERR_TRAVERSAL;
    hold_take(m, words);
    return CAPNP_OK;
  }
}

/* The target word comes from checkOffset. Zero-word objects at the
 * segment end stay in bounds, and any other size does not. */
static int land_struct_off(capnp_message_t *m, uint32_t seg, size_t ptr_word,
                           int32_t off, uint16_t dw, uint16_t pw, int depth,
                           capnp_ptr_t *out) {
  size_t body = check_off(m, seg, (int64_t)ptr_word + 1, off);
  return land_struct(m, seg, body, dw, pw, depth, out);
}

static int land_list_off(capnp_message_t *m, uint32_t seg, size_t ptr_word,
                         int32_t off, int esize, uint32_t count, int depth,
                         capnp_ptr_t *out) {
  size_t start = check_off(m, seg, (int64_t)ptr_word + 1, off);
  return land_list(m, seg, start, esize, count, depth, out);
}

__attribute__((noinline, cold)) static int far_pad_miss(capnp_message_t *m) {
  fault_set(m, CAPNP_FAULT_FAR, 0, 0, 0);
  return CAPNP_ERR_BOUNDS;
}

/* getStruct / getList expected-kind check. A null pointer is the default.
 * Bit lists fail only after the body is in bounds, matching readListPointer.
 * expect_kind < 0 accepts whatever the wire holds. */
static int expect_wire(capnp_message_t *m, int wk, int expect_kind) {
  if (expect_kind < 0 || wk == expect_kind)
    return 0;
  if (expect_kind == CAPNP_WK_LIST)
    fault_set(m, CAPNP_FAULT_NEED_LIST, 0, 0, wk);
  else
    fault_set(m, CAPNP_FAULT_NEED_STRUCT, 0, 0, wk);
  return CAPNP_ERR_KIND;
}

static int expect_after_list(capnp_message_t *m, const capnp_ptr_t *out,
                             int expect_kind, int expect_esize) {
  if (expect_kind == CAPNP_WK_LIST && expect_esize == CAPNP_SZ_COMPOSITE &&
      out->kind == CAPNP_PK_LIST && out->esize == CAPNP_SZ_BIT) {
    fault_set(m, CAPNP_FAULT_BIT, 0, 0, 0);
    return CAPNP_ERR_KIND;
  }
  return 0;
}

static int resolve_word(capnp_message_t *m, uint32_t seg, size_t word,
                        uint64_t w, int depth, capnp_ptr_t *out,
                        int expect_kind, int expect_esize) {
  int kind, rc;
  if (w == 0) {
    fill_obj(out, m, seg, word, CAPNP_PK_NULL, depth);
    return CAPNP_OK;
  }

  kind = capnp_wp_kind(w);
  if (kind == CAPNP_WK_FAR) {
    uint32_t tseg = capnp_wp_far_seg(w);
    uint32_t toff = capnp_wp_far_off(w);
    /* Single far. tryGetSegment yields nullptr for a missing id and for
     * a zero-word segment. followFars throws expected segment != nullptr
     * before the landing-pad bounds check. That text classifies as
     * CAPNP_ERR_KIND. An unread segment stays an I/O miss. */
    if (seg_unread(m, tseg))
      return CAPNP_ERR_IO;
    if ((rc = capnp_far_seg(m, tseg))) {
      fault_set(m, CAPNP_FAULT_SEGMENT, 0, 0, 0);
      return rc;
    }
    if (capnp_wp_far_two(w)) {
      uint64_t pad, tag;
      uint32_t cseg, coff;
      /* Landing pad is two words. The object's body is the far target,
       * which has to fall inside that segment. */
      if (toff > UINT32_MAX - 1u)
        return far_pad_miss(m);
      if (bounds_word(m, tseg, toff) || bounds_word(m, tseg, (size_t)toff + 1u))
        return far_pad_miss(m);
      if (charge(m, 2))
        return CAPNP_ERR_TRAVERSAL;
      hold_take(m, 2);
      pad = read_word(m, tseg, toff);
      tag = read_word(m, tseg, (size_t)toff + 1u);
      cseg = capnp_wp_far_seg(pad);
      if (seg_unread(m, cseg))
        return CAPNP_ERR_IO;
      /* Double-far content segment. The pad bounds check has already
       * passed. followFars throws expected newSegment != nullptr here,
       * before the pad kind check. That text classifies as
       * CAPNP_ERR_KIND. */
      if ((rc = capnp_far_seg(m, cseg))) {
        fault_set(m, CAPNP_FAULT_SEGMENT2, 0, 0, 0);
        return rc;
      }
      /* C++ ignores the pad's own double-far bit and the tag's offset.
       * The content word is checkOffset from the start of that segment. */
      coff = (uint32_t)check_off(m, cseg, 0, (int64_t)capnp_wp_far_off(pad));
      if (capnp_wp_kind(pad) != CAPNP_WK_FAR)
        return CAPNP_ERR_KIND;
      kind = capnp_wp_kind(tag);
      if ((rc = expect_wire(m, kind, expect_kind)))
        return rc;
      if (kind == CAPNP_WK_STRUCT)
        return land_struct(m, cseg, coff, capnp_wp_struct_dwords(tag),
                           capnp_wp_struct_pwords(tag), depth, out);
      if (kind == CAPNP_WK_LIST) {
        rc = land_list(m, cseg, coff, capnp_wp_list_esize(tag),
                       capnp_wp_list_count(tag), depth, out);
        if (rc)
          return rc;
        return expect_after_list(m, out, expect_kind, expect_esize);
      }
      return CAPNP_ERR_KIND;
    }
    if (bounds_word(m, tseg, toff))
      return far_pad_miss(m);
    if (charge(m, 1))
      return CAPNP_ERR_TRAVERSAL;
    hold_take(m, 1);
    w = read_word(m, tseg, toff);
    kind = capnp_wp_kind(w);
    if (kind == CAPNP_WK_FAR)
      return CAPNP_ERR_KIND;
    if ((rc = expect_wire(m, kind, expect_kind)))
      return rc;
    if (kind == CAPNP_WK_STRUCT)
      return land_struct_off(m, tseg, toff, capnp_wp_offset(w),
                             capnp_wp_struct_dwords(w), capnp_wp_struct_pwords(w),
                             depth, out);
    if (kind == CAPNP_WK_LIST) {
      rc = land_list_off(m, tseg, toff, capnp_wp_offset(w),
                         capnp_wp_list_esize(w), capnp_wp_list_count(w), depth,
                         out);
      if (rc)
        return rc;
      return expect_after_list(m, out, expect_kind, expect_esize);
    }
    if ((uint32_t)w == CAPNP_WK_CAP) {
      fill_obj(out, m, tseg, toff, CAPNP_PK_CAP, depth);
      out->count = (uint32_t)(w >> 32);
      return CAPNP_OK;
    }
    return CAPNP_ERR_KIND;
  }

  if ((rc = expect_wire(m, kind, expect_kind)))
    return rc;
  if (kind == CAPNP_WK_STRUCT)
    return land_struct_off(m, seg, word, capnp_wp_offset(w),
                           capnp_wp_struct_dwords(w), capnp_wp_struct_pwords(w),
                           depth, out);

  if (kind == CAPNP_WK_LIST) {
    rc = land_list_off(m, seg, word, capnp_wp_offset(w), capnp_wp_list_esize(w),
                       capnp_wp_list_count(w), depth, out);
    if (rc)
      return rc;
    return expect_after_list(m, out, expect_kind, expect_esize);
  }

  if (kind == CAPNP_WK_CAP) {
    if ((uint32_t)w != CAPNP_WK_CAP)
      return CAPNP_ERR_KIND;
    fill_obj(out, m, seg, word, CAPNP_PK_CAP, depth);
    out->count = (uint32_t)((w >> 32) & 0xffffffffull);
    return CAPNP_OK;
  }
  return CAPNP_ERR_KIND;
}

__attribute__((aligned(64)))
static int resolve_ptr_ex(capnp_message_t *m, uint32_t seg, size_t word,
                          int depth, capnp_ptr_t *out, int expect_kind,
                          int expect_esize) {
  uint64_t w;
  {
    struct capnp_load_st *st = capnp_load_state(m);
    if (st)
      st->fault.what = CAPNP_FAULT_NONE;
  }
  if (bounds_word(m, seg, word))
    return CAPNP_ERR_BOUNDS;
  w = read_word(m, seg, word);
  return resolve_word(m, seg, word, w, depth - 1, out, expect_kind, expect_esize);
}

static int resolve_ptr(capnp_message_t *m, uint32_t seg, size_t word, int depth,
                       capnp_ptr_t *out) {
  return resolve_ptr_ex(m, seg, word, depth, out, -1, -1);
}

/* One pointer run in the size walk. mode 0 is a flat run of `left`
 * pointers at `word`. mode 1 is a composite list: `tag` is the list tag,
 * and `word` walks that element's pointer section. The tag on the wire
 * supplies the element size when the run ends. `depth` carries the
 * nesting limit. The stack holds 512 frames, or 1 frame for each word of
 * the message when a type or a brand is walked. A role names the schema
 * list or struct a frame walks, so the walk can find those pointers. */
enum {
  PAD_ROLE_NODE = 1,
  PAD_ROLE_FIELDS,
  PAD_ROLE_METHODS,
  PAD_ROLE_SUPERS,
  PAD_ROLE_ANNS,
  PAD_ROLE_ENUMS
};

struct pad_fr {
  uint32_t word;
  uint32_t left;
  uint32_t tag;
  int depth;
  uint32_t seg;
  int mode;
  uint32_t elem;
  uint16_t pindex;
  uint8_t role;
};

struct pad_boost {
  uint16_t which;
  int depth;
  /* Nonzero gives a Value the depth of a Type or a Brand. */
  int values;
};

struct pad_stk {
  struct pad_fr *fr;
  int sp;
  int cap;
  int max;
  int heap;
  int saw_cap;
};

static int copy_on(const capnp_message_t *m) {
  struct capnp_load_st *st = capnp_load_state(m);
  return !st || st->copy_on;
}

static void amp_add(const capnp_message_t *m, uint64_t n) {
  struct capnp_load_st *st = capnp_load_state(m);
  if (!st)
    return;
  if (n > UINT64_MAX - st->amp)
    st->amp = UINT64_MAX;
  else
    st->amp += n;
}

/* The following read spends this amplification itself. */
static void amp_take(const capnp_message_t *m, uint64_t n) {
  struct capnp_load_st *st = capnp_load_state(m);
  if (!st || !st->held)
    return;
  if (n >= st->amp)
    st->amp = 0;
  else
    st->amp -= n;
}

static void hold_add(const capnp_message_t *m, uint64_t n) {
  struct capnp_load_st *st = capnp_load_state(m);
  if (!st)
    return;
  if (n > UINT64_MAX - st->hold)
    st->hold = UINT64_MAX;
  else
    st->hold += n;
}

static void hold_take(const capnp_message_t *m, uint64_t n) {
  struct capnp_load_st *st = capnp_load_state(m);
  if (!st || !st->held || n == 0)
    return;
  if (n >= st->hold)
    st->hold = 0;
  else
    st->hold -= n;
}

void capnp_amp_clear(capnp_message_t *m) {
  struct capnp_load_st *st = capnp_load_state(m);
  if (!st)
    return;
  st->amp = 0;
  st->hold = 0;
  st->held = 0;
}

int capnp_amp_rest(capnp_message_t *m) {
  struct capnp_load_st *st = capnp_load_state(m);
  uint64_t n;
  if (!st)
    return 0;
  n = st->amp;
  if (st->hold > UINT64_MAX - n)
    n = UINT64_MAX;
  else
    n += st->hold;
  st->amp = 0;
  st->hold = 0;
  if (!m || n == 0)
    return 0;
  return charge(m, n);
}

int capnp_amp_over(capnp_message_t *m) {
  struct capnp_load_st *st = capnp_load_state(m);
  uint64_t n;
  if (!st || !m)
    return 0;
  n = st->hold > UINT64_MAX - st->amp ? UINT64_MAX : st->amp + st->hold;
  if (n <= m->traversal_left)
    return 0;
  fault_set(m, CAPNP_FAULT_TRAVERSAL, 0, 0, 0);
  return 1;
}

static void pads_add(capnp_message_t *m, uint64_t n) {
  if (n > UINT64_MAX - m->traversal_left)
    return;
  m->traversal_left += n;
}
CAPNP_OPT_SIZE __attribute__((noinline)) static int
sz_push(capnp_message_t *m, struct pad_stk *st, uint32_t seg,
        uint32_t word, uint32_t left, uint32_t tag, int depth, int mode,
        uint8_t role) {
  if (!left)
    return 0;
  /* 512 covers a schema type nested past the data limit of 64.
   * Schema nodes use this walk.
   * A data message keeps depth 64. */
  if (st->sp >= st->max)
    { fault_set(m, CAPNP_FAULT_DEPTH, 0, 0, 0);
    return 1;
  }
  if (st->sp >= st->cap) {
    int ncap = st->cap > st->max / 2 ? st->max : st->cap * 2;
    struct pad_fr *nf;
    if ((size_t)ncap > SIZE_MAX / sizeof(*nf))
      { fault_set(m, CAPNP_FAULT_DEPTH, 0, 0, 0);
      return 1;
    }
    if (st->heap)
      nf = (struct pad_fr *)realloc(st->fr, (size_t)ncap * sizeof(*nf));
    else {
      nf = (struct pad_fr *)malloc((size_t)ncap * sizeof(*nf));
      if (nf)
        memcpy(nf, st->fr, (size_t)st->sp * sizeof(*nf));
    }
    if (!nf)
      { fault_set(m, CAPNP_FAULT_DEPTH, 0, 0, 0);
      return 1;
    }
    st->fr = nf;
    st->cap = ncap;
    st->heap = 1;
  }
  st->fr[st->sp++] =
      (struct pad_fr){word, left, tag, depth, seg, mode, 0, 0, role};
  return 0;
}
CAPNP_OPT_SIZE __attribute__((noinline)) static int
sz_span(capnp_message_t *m, uint32_t seg, size_t word, size_t n,
                   int what, int k) {
  if (seg >= m->nsegs || (n == 0 ? word > m->segs[seg].words
                                 : word >= m->segs[seg].words ||
                                       n > m->segs[seg].words - word)) {
    fault_set(m, what, 0, 0, k);
    return 1;
  }
  return charge(m, n);
}
CAPNP_OPT_SIZE __attribute__((noinline)) static int
sz_follow(capnp_message_t *m, uint32_t seg, size_t pword, uint64_t w,
                     uint64_t *tag, uint32_t *oseg, size_t *oword) {
  uint32_t tseg, toff, cseg;
  int two;
  size_t pad;
  uint64_t landing, tg;
  if (capnp_wp_kind(w) != CAPNP_WK_FAR) {
    if (seg >= m->nsegs)
      return 1;
    *oword = check_off(m, seg, (int64_t)pword + 1, capnp_wp_offset(w));
    *tag = w;
    *oseg = seg;
    return 0;
  }
  tseg = capnp_wp_far_seg(w);
  toff = capnp_wp_far_off(w);
  two = capnp_wp_far_two(w);
  pad = two ? 2u : 1u;
  if (seg_unread(m, tseg))
    return 1;
  if (capnp_far_seg(m, tseg))
    { fault_set(m, CAPNP_FAULT_SEGMENT, 0, 0, 0);
    return 1;
  }
  if ((size_t)toff > m->segs[tseg].words ||
      pad > m->segs[tseg].words - (size_t)toff) {
    fault_set(m, CAPNP_FAULT_FAR, 0, 0, 0);
    return 1;
  }
  if (charge(m, pad))
    return 1;
  /* The copy charges this pad again. capnp_amp_rest keeps that charge
   * when the later read leaves the pointer closed. */
  hold_add(m, (uint64_t)pad);
  landing = read_word(m, tseg, toff);
  if (!two) {
    if (capnp_wp_kind(landing) == CAPNP_WK_FAR)
      { fault_set(m, CAPNP_FAULT_FAR_TAG, 0, 0, 0);
      return 1;
    }
    *oword = check_off(m, tseg, (int64_t)toff + 1, capnp_wp_offset(landing));
    *tag = landing;
    *oseg = tseg;
    return 0;
  }
  tg = read_word(m, tseg, (size_t)toff + 1u);
  cseg = capnp_wp_far_seg(landing);
  if (seg_unread(m, cseg))
    return 1;
  if (capnp_far_seg(m, cseg))
    { fault_set(m, CAPNP_FAULT_SEGMENT2, 0, 0, 0);
    return 1;
  }
  if (capnp_wp_kind(landing) != CAPNP_WK_FAR)
    { fault_set(m, CAPNP_FAULT_FAR_PAD, 0, 0, capnp_wp_kind(landing));
    return 1;
  }
  *tag = tg;
  *oseg = cseg;
  *oword = check_off(m, cseg, 0, (int64_t)capnp_wp_far_off(landing));
  return 0;
}
CAPNP_OPT_SIZE __attribute__((noinline)) static int
sz_ptr(capnp_message_t *m, uint32_t seg, size_t pword, uint64_t w,
                  int depth, uint64_t *give, struct pad_stk *st,
                  uint8_t role) {
  uint64_t tag, tword, actual;
  uint32_t oseg, count, elems, step;
  size_t oword, words = 0;
  int kind, es;
  uint16_t dw, pw;
  if (w == 0)
    return 0;
  if (depth <= 0)
    { fault_set(m, CAPNP_FAULT_DEPTH, 0, 0, 0);
    return 1;
  }
  depth--;
  if (sz_follow(m, seg, pword, w, &tag, &oseg, &oword))
    return 1;
  kind = capnp_wp_kind(tag);
  if (kind == CAPNP_WK_STRUCT) {
    dw = capnp_wp_struct_dwords(tag);
    pw = capnp_wp_struct_pwords(tag);
    words = (size_t)dw + pw;
    if (sz_span(m, oseg, oword, words, CAPNP_FAULT_STRUCT_OOB, 0))
      return 1;
    *give += words;
    /* Refunded with the other bodies. The copy's charge stays pending
     * until the later read opens this struct, or capnp_amp_rest spends it. */
    hold_add(m, (uint64_t)words);
    if (!pw || oword > SIZE_MAX - dw)
      return pw ? 1 : 0;
    return sz_push(m, st, oseg, (uint32_t)(oword + dw), pw, 0, depth, 0,
                   role);
  }
  if (kind != CAPNP_WK_LIST) {
    if (kind == CAPNP_WK_CAP && (uint32_t)tag == CAPNP_WK_CAP) {
      st->saw_cap = 1;
      return 0;
    }
    /* totalSize names the tag kind it cannot size. */
    fault_set(m, kind == CAPNP_WK_FAR ? CAPNP_FAULT_FAR_TAG : CAPNP_FAULT_OTHER,
              0, 0, kind);
    return 1;
  }
  es = capnp_wp_list_esize(tag);
  count = capnp_wp_list_count(tag);
  /* No body. The copy still counts one word for each element. */
  if (es == CAPNP_SZ_VOID) {
    amp_add(m, count);
    return 0;
  }
  /* As with a struct body, the copy's charge stays pending until the later
   * read opens this list, or capnp_amp_rest spends it. */
  if (es == CAPNP_SZ_PTR) {
    if (sz_span(m, oseg, oword, count, CAPNP_FAULT_LIST_OOB, es))
      return 1;
    *give += count;
    hold_add(m, (uint64_t)count);
    return sz_push(m, st, oseg, (uint32_t)oword, count, 0, depth, 0, role);
  }
  if (es != CAPNP_SZ_COMPOSITE) {
    if (list_body_words(es, count, &words) ||
        sz_span(m, oseg, oword, words, CAPNP_FAULT_LIST_OOB, es))
      return 1;
    *give += words;
    hold_add(m, (uint64_t)words);
    return 0;
  }
  if (sz_span(m, oseg, oword, (size_t)count + 1u, CAPNP_FAULT_LIST_OOB, es))
    return 1;
  tword = read_word(m, oseg, oword);
  if (capnp_wp_kind(tword) != CAPNP_WK_STRUCT)
    { fault_set(m, CAPNP_FAULT_TAG, 0, 0, capnp_wp_kind(tword));
    return 1;
  }
  elems = ((uint32_t)tword >> 2) & 0x1fffffffu;
  dw = capnp_wp_struct_dwords(tword);
  pw = capnp_wp_struct_pwords(tword);
  step = (uint32_t)dw + pw;
  actual = (uint64_t)step * elems;
  if (actual > count)
    { fault_set(m, CAPNP_FAULT_OVERRUN, actual, count, 0);
    return 1;
  }
  *give += actual + 1u;
  /* totalSize adds the real element size and the tag, then unread gives
   * that back. copyPointer bounds-checks the claimed word count plus the
   * tag again, and a zero-size list also amplifiedRead's the element
   * count. With the copy switched off, a zero-size list still counts one
   * word per element plus the tag. */
  if (copy_on(m))
    hold_add(m, (uint64_t)count + 1u);
  if (step == 0)
    amp_add(m, copy_on(m) ? (uint64_t)elems : (uint64_t)elems + 1u);
  if (!pw || !elems || oword > SIZE_MAX - 1u - dw)
    return pw && elems ? 1 : 0;
  return sz_push(m, st, oseg, (uint32_t)(oword + 1u + dw), pw, (uint32_t)oword,
                 depth, 1, role);
}
/* Pointer pindex of a frame in role. *deep is 1 when that pointer holds a
 * Type or a Brand, or a Value when values is nonzero. The return is the
 * role of the child.
 * Node: 2 annotations, 3 fields, enumerants, methods, or the const and
 * annotation type, 4 superclasses or the const value. Field: 1
 * annotations, 2 type, 3 default value. Method: 1 annotations, 2 param
 * brand, 3 result brand. Superclass: 0 brand. Annotation: 0 value,
 * 1 brand. Enumerant: 1 annotations. */
static uint8_t pad_child(uint8_t role, uint16_t pindex, uint16_t which,
                         int values, int *deep) {
  *deep = 0;
  switch (role) {
  case PAD_ROLE_NODE:
    if (pindex == 2)
      return PAD_ROLE_ANNS;
    if (pindex == 3) {
      if (which == 1)
        return PAD_ROLE_FIELDS;
      if (which == 2)
        return PAD_ROLE_ENUMS;
      if (which == 3)
        return PAD_ROLE_METHODS;
      if (which == 4 || which == 5)
        *deep = 1;
      return 0;
    }
    if (pindex == 4 && which == 3)
      return PAD_ROLE_SUPERS;
    *deep = values && pindex == 4 && which == 4;
    return 0;
  case PAD_ROLE_FIELDS:
  case PAD_ROLE_METHODS:
  case PAD_ROLE_ENUMS:
    if (pindex == 1)
      return PAD_ROLE_ANNS;
    if ((pindex == 2 && role != PAD_ROLE_ENUMS) ||
        (pindex == 3 && role == PAD_ROLE_METHODS) ||
        (pindex == 3 && role == PAD_ROLE_FIELDS && values))
      *deep = 1;
    return 0;
  case PAD_ROLE_SUPERS:
    *deep = pindex == 0;
    return 0;
  case PAD_ROLE_ANNS:
    *deep = pindex == 1 || (values && pindex == 0);
    return 0;
  default:
    return 0;
  }
}

struct pw_fr {
  uint32_t seg;
  uint32_t word;
  uint32_t left;
  uint32_t step;
  uint32_t pw;
  uint32_t k;
};

/* Lands pointer w at seg:pword without charging the message. 1 when the
 * pointer is null, a capability, or malformed. */
static int pw_land(const capnp_message_t *m, uint32_t seg, size_t pword,
                   uint64_t w, uint64_t *tag, uint32_t *oseg, size_t *oword) {
  uint32_t tseg, toff;
  uint64_t pad;
  if (w == 0)
    return 1;
  if (capnp_wp_kind(w) != CAPNP_WK_FAR) {
    *tag = w;
    *oseg = seg;
    *oword = check_off(m, seg, (int64_t)pword + 1, capnp_wp_offset(w));
    return 0;
  }
  tseg = capnp_wp_far_seg(w);
  toff = capnp_wp_far_off(w);
  if (tseg >= m->nsegs || seg_unread(m, tseg) ||
      (size_t)toff + (capnp_wp_far_two(w) ? 2u : 1u) > m->segs[tseg].words)
    return 1;
  pad = read_word(m, tseg, toff);
  if (!capnp_wp_far_two(w)) {
    if (capnp_wp_kind(pad) == CAPNP_WK_FAR)
      return 1;
    *tag = pad;
    *oseg = tseg;
    *oword = check_off(m, tseg, (int64_t)toff + 1, capnp_wp_offset(pad));
    return 0;
  }
  if (capnp_wp_kind(pad) != CAPNP_WK_FAR)
    return 1;
  *oseg = capnp_wp_far_seg(pad);
  if (*oseg >= m->nsegs || seg_unread(m, *oseg))
    return 1;
  *tag = read_word(m, tseg, (size_t)toff + 1u);
  *oword = check_off(m, *oseg, 0, (int64_t)capnp_wp_far_off(pad));
  return 0;
}

/* The first frames are the caller's array, which realloc cannot grow. */
static int pw_push(struct pw_fr **st, uint32_t *sp, uint32_t *cap, int *heap,
                   struct pw_fr f) {
  if (*sp == *cap) {
    uint32_t ncap = *cap * 2u;
    struct pw_fr *nf;
    if (*cap > UINT32_MAX / 2u)
      return 1;
#if SIZE_MAX <= UINT32_MAX
    if ((size_t)ncap > SIZE_MAX / sizeof(*nf))
      return 1;
#endif
    if (*heap)
      nf = (struct pw_fr *)realloc(*st, (size_t)ncap * sizeof(*nf));
    else {
      nf = (struct pw_fr *)malloc((size_t)ncap * sizeof(*nf));
      if (nf)
        memcpy(nf, *st, (size_t)*sp * sizeof(*nf));
    }
    if (!nf)
      return 1;
    *st = nf;
    *cap = ncap;
    *heap = 1;
  }
  (*st)[(*sp)++] = f;
  return 0;
}

/* Distinct pointer words reachable from the root, each read once. A
 * pointer path that does not repeat a word nests 1 level per pointer
 * word, and a Data or Text body holds none, so padding the message does
 * not raise this count. Malformed pointers are not followed; the reads
 * that use the count fault on them. 0 when memory runs out. */
uint64_t capnp_msg_ptr_words(const capnp_message_t *m) {
  struct pw_fr local[32], *st = local;
  uint64_t lbits[64], lbase[16], *bits = lbits, *base = lbase, nbits = 0, n = 0;
  uint32_t sp = 0, cap = 32, i;
  int heap = 0, ok = 0;
  if (!m || !m->nsegs || !m->segs[0].data || !m->segs[0].words)
    return 0;
  if (m->nsegs > 16u) {
    base = (uint64_t *)malloc((size_t)m->nsegs * sizeof(*base));
    if (!base)
      return 0;
  }
  for (i = 0; i < m->nsegs; i++) {
    base[i] = nbits;
    nbits += m->segs[i].words / 64u + 1u;
  }
  if (nbits > 64u) {
    if (nbits > SIZE_MAX / sizeof(*bits) ||
        !(bits = (uint64_t *)calloc((size_t)nbits, sizeof(*bits))))
      goto out;
  } else
    memset(lbits, 0, sizeof(lbits));
  if (pw_push(&st, &sp, &cap, &heap, (struct pw_fr){0, 0, 1, 0, 0, 0}))
    goto out;
  while (sp) {
    struct pw_fr *f = &st[sp - 1];
    uint32_t seg = f->seg;
    size_t pword, oword;
    uint64_t w, tag;
    uint32_t oseg;
    int kind;
    if (!f->left) {
      sp--;
      continue;
    }
    /* A composite list walks pw pointers of an element, then moves step
     * words on to the next element. */
    pword = (size_t)f->word + f->k;
    if (f->step && ++f->k == f->pw) {
      f->k = 0;
      f->word += f->step;
    } else if (!f->step)
      f->word++;
    /* A spent frame is popped before its last pointer pushes a child, so
     * a chain through last pointers keeps 1 frame per level. */
    if (!--f->left)
      sp--;
    if (pword >= m->segs[seg].words)
      continue;
    if (bits[base[seg] + pword / 64u] & (1ull << (pword % 64u)))
      continue;
    bits[base[seg] + pword / 64u] |= 1ull << (pword % 64u);
    n++;
    w = read_word(m, seg, pword);
    if (pw_land(m, seg, pword, w, &tag, &oseg, &oword))
      continue;
    kind = capnp_wp_kind(tag);
    if (kind == CAPNP_WK_STRUCT) {
      uint16_t dw = capnp_wp_struct_dwords(tag), pw = capnp_wp_struct_pwords(tag);
      if (pw && oword + dw + pw <= m->segs[oseg].words &&
          pw_push(&st, &sp, &cap, &heap,
                  (struct pw_fr){oseg, (uint32_t)(oword + dw), pw, 0, 0, 0}))
        goto out;
    } else if (kind == CAPNP_WK_LIST) {
      int es = capnp_wp_list_esize(tag);
      uint32_t count = capnp_wp_list_count(tag);
      if (es == CAPNP_SZ_PTR) {
        if (count && oword + count <= m->segs[oseg].words &&
            pw_push(&st, &sp, &cap, &heap, (struct pw_fr){oseg, (uint32_t)oword, count, 0, 0, 0}))
          goto out;
      } else if (es == CAPNP_SZ_COMPOSITE && oword < m->segs[oseg].words &&
                 (uint64_t)oword + 1u + count <= m->segs[oseg].words) {
        uint64_t tw = read_word(m, oseg, oword);
        uint32_t elems = ((uint32_t)tw >> 2) & 0x1fffffffu;
        uint16_t dw = capnp_wp_struct_dwords(tw), pw = capnp_wp_struct_pwords(tw);
        uint64_t step = (uint64_t)dw + pw;
        if (capnp_wp_kind(tw) == CAPNP_WK_STRUCT && pw && elems &&
            step * elems <= count && (uint64_t)pw * elems <= UINT32_MAX &&
            pw_push(&st, &sp, &cap, &heap,
                    (struct pw_fr){oseg, (uint32_t)(oword + 1u + dw),
                                   (uint32_t)(pw * elems), (uint32_t)step, pw, 0}))
          goto out;
      }
    }
  }
  ok = 1;
out:
  if (bits != lbits)
    free(bits);
  if (base != lbase)
    free(base);
  if (heap)
    free(st);
  return ok ? n : 0;
}

CAPNP_OPT_SIZE __attribute__((noinline)) static int
pads_walk(const capnp_ptr_t *node, const struct pad_boost *boost) {
  capnp_message_t *m;
  struct pad_fr local[512];
  struct pad_stk st;
  int depth, rc = 1;
  uint64_t give;
  uint8_t root_role;
  if (!node || node->kind != CAPNP_PK_STRUCT || !node->msg)
    return 0;
  m = node->msg;
  capnp_amp_clear(m);
  st.fr = local;
  st.sp = 0;
  st.cap = 512;
  st.max = boost ? boost->depth : 512;
  st.heap = 0;
  st.saw_cap = 0;
  /* StructReader::totalSize passes this nestingLimit through.
   * The pointer walk subtracts 1. */
  depth = node->depth_left;
  give = (uint64_t)node->dwords + (uint64_t)node->pwords;
  root_role = boost ? (uint8_t)PAD_ROLE_NODE : 0;
  if (sz_push(m, &st, node->seg, (uint32_t)(node->word + node->dwords),
              node->pwords, 0, depth, 0, root_role))
    goto out;
  while (st.sp) {
    struct pad_fr *f = &st.fr[st.sp - 1];
    uint64_t w;
    size_t pword;
    if (!f->left) {
      uint64_t tword;
      uint32_t elems, dw, pw, step, done;
      if (f->mode != 1) {
        st.sp--;
        continue;
      }
      if (bounds_word(m, f->seg, f->tag))
        { fault_set(m, CAPNP_FAULT_LIST_OOB, 0, 0, CAPNP_SZ_COMPOSITE);
        goto out;
      }
      tword = read_word(m, f->seg, f->tag);
      elems = ((uint32_t)tword >> 2) & 0x1fffffffu;
      dw = capnp_wp_struct_dwords(tword);
      pw = capnp_wp_struct_pwords(tword);
      step = dw + pw;
      if (step == 0 || f->word < f->tag + 1u) {
        st.sp--;
        continue;
      }
      done = (f->word - (f->tag + 1u)) / step;
      if (done >= elems) {
        st.sp--;
        continue;
      }
      if (dw && f->word > UINT32_MAX - dw)
        { fault_set(m, CAPNP_FAULT_LIST_OOB, 0, 0, CAPNP_SZ_COMPOSITE);
        goto out;
      }
      f->word += dw;
      f->left = pw;
      f->pindex = 0;
      f->elem = done;
      continue;
    }
    if (bounds_word(m, f->seg, f->word))
      { fault_set(m, CAPNP_FAULT_STRUCT_OOB, 0, 0, 0);
      goto out;
    }
    w = read_word(m, f->seg, f->word);
    pword = f->word++;
    f->left--;
    {
      int use = f->depth, at = st.sp - 1, deep = 0;
      uint8_t child = 0;
      if (boost && f->role) {
        child = pad_child(f->role, f->pindex, boost->which, boost->values,
                          &deep);
        if (deep && use < boost->depth)
          use = boost->depth;
      }
      if (sz_ptr(m, f->seg, pword, w, use, &give, &st, child))
        goto out;
      st.fr[at].pindex++;
    }
  }
  /* StructReader::totalSize, then unread of that word count. The
   * display name's body is part of the count. copyToUnchecked reads
   * the objects again, and validate reads the name on the copy. */
  pads_add(m, give);
  /* totalSize accepts a capability pointer. The copy after it rejects
   * one, since a schema request carries no capabilities. */
  if (st.saw_cap) {
    fault_set(m, CAPNP_FAULT_CAP, 0, 0, 0);
    goto out;
  }
  rc = 0;
out:
  if (st.heap)
    free(st.fr);
  return rc;
}

CAPNP_OPT_SIZE __attribute__((noinline)) int
capnp_struct_pads(const capnp_ptr_t *node) {
  return pads_walk(node, NULL);
}

CAPNP_OPT_SIZE __attribute__((noinline)) int
capnp_struct_pads_node(const capnp_ptr_t *node, int depth, int values) {
  struct pad_boost b;
  if (!node || node->kind != CAPNP_PK_STRUCT || !node->msg)
    return pads_walk(node, NULL);
  b.which = capnp_get_u16(node, 12, 0);
  b.depth = depth;
  b.values = values;
  return pads_walk(node, &b);
}

static void acc_add(uint64_t *dst, uint64_t n) {
  if (n > UINT64_MAX - *dst)
    *dst = UINT64_MAX;
  else
    *dst += n;
}

/* followFars for the canonicalize size walk. The pad is charged and is
 * not added to the word count totalSize later unreads. */
static int canon_follow(capnp_message_t *m, uint32_t seg, size_t pword,
                        uint64_t w, uint64_t *tag, uint32_t *oseg,
                        size_t *oword) {
  uint32_t tseg, toff, cseg;
  int two, rc;
  size_t pad;
  uint64_t landing, tg;
  if (capnp_wp_kind(w) != CAPNP_WK_FAR) {
    if (seg >= m->nsegs)
      return CAPNP_ERR_SEGMENT;
    *oword = check_off(m, seg, (int64_t)pword + 1, capnp_wp_offset(w));
    *tag = w;
    *oseg = seg;
    return CAPNP_OK;
  }
  tseg = capnp_wp_far_seg(w);
  toff = capnp_wp_far_off(w);
  two = capnp_wp_far_two(w);
  pad = two ? 2u : 1u;
  if (seg_unread(m, tseg))
    return CAPNP_ERR_IO;
  if ((rc = capnp_far_seg(m, tseg))) {
    fault_set(m, CAPNP_FAULT_SEGMENT, 0, 0, 0);
    return rc;
  }
  if ((size_t)toff > m->segs[tseg].words ||
      pad > m->segs[tseg].words - (size_t)toff) {
    fault_set(m, CAPNP_FAULT_FAR, 0, 0, 0);
    return CAPNP_ERR_BOUNDS;
  }
  if (charge(m, pad))
    return CAPNP_ERR_TRAVERSAL;
  landing = read_word(m, tseg, toff);
  if (!two) {
    if (capnp_wp_kind(landing) == CAPNP_WK_FAR) {
      fault_set(m, CAPNP_FAULT_NEED_STRUCT, 0, 0, CAPNP_WK_FAR);
      return CAPNP_ERR_KIND;
    }
    *oword = check_off(m, tseg, (int64_t)toff + 1, capnp_wp_offset(landing));
    *tag = landing;
    *oseg = tseg;
    return CAPNP_OK;
  }
  tg = read_word(m, tseg, (size_t)toff + 1u);
  cseg = capnp_wp_far_seg(landing);
  if (seg_unread(m, cseg))
    return CAPNP_ERR_IO;
  if ((rc = capnp_far_seg(m, cseg))) {
    fault_set(m, CAPNP_FAULT_SEGMENT2, 0, 0, 0);
    return rc;
  }
  if (capnp_wp_kind(landing) != CAPNP_WK_FAR) {
    fault_set(m, CAPNP_FAULT_NEED_STRUCT, 0, 0, capnp_wp_kind(landing));
    return CAPNP_ERR_KIND;
  }
  *tag = tg;
  *oseg = cseg;
  *oword = check_off(m, cseg, 0, (int64_t)capnp_wp_far_off(landing));
  return CAPNP_OK;
}

/* checkObject: an object past the segment spends nothing. A traversal
 * miss spends nothing for the failing amount. */
static int canon_span(capnp_message_t *m, uint32_t seg, size_t word, size_t n,
                      int what, int k) {
  if (seg >= m->nsegs)
    return CAPNP_ERR_SEGMENT;
  if (n == 0 ? word > m->segs[seg].words
             : word >= m->segs[seg].words || n > m->segs[seg].words - word) {
    fault_set(m, what, 0, 0, k);
    return CAPNP_ERR_BOUNDS;
  }
  return charge(m, n);
}

/* WireHelpers::totalSize of one pointer word. `depth` is the nesting
 * limit still available, the value StructReader stores. A null pointer
 * returns before that check. The word count written to `out` is what
 * unread gives back. It does not include a far pad. */
static int canon_from_word(capnp_message_t *m, uint32_t seg, size_t pword,
                           uint64_t w, int depth, uint64_t *out) {
  uint64_t tag, tword, actual, sum, sub;
  uint32_t oseg, count, elems, step, i;
  size_t oword, words = 0;
  int kind, es, rc;
  uint16_t dw, pw, j;
  *out = 0;
  if (w == 0)
    return CAPNP_OK;
  if (depth <= 0) {
    fault_set(m, CAPNP_FAULT_DEPTH, 0, 0, 0);
    return CAPNP_ERR_DEPTH;
  }
  depth--;
  if ((rc = canon_follow(m, seg, pword, w, &tag, &oseg, &oword)))
    return rc;
  kind = capnp_wp_kind(tag);
  if (kind == CAPNP_WK_STRUCT) {
    dw = capnp_wp_struct_dwords(tag);
    pw = capnp_wp_struct_pwords(tag);
    words = (size_t)dw + (size_t)pw;
    if ((rc = canon_span(m, oseg, oword, words, CAPNP_FAULT_STRUCT_OOB, 0)))
      return rc;
    sum = words;
    if (pw && oword > SIZE_MAX - (size_t)dw)
      return CAPNP_ERR_BOUNDS;
    for (j = 0; j < pw; j++) {
      size_t cw = oword + (size_t)dw + (size_t)j;
      uint64_t child = read_word(m, oseg, cw);
      sub = 0;
      if ((rc = canon_from_word(m, oseg, cw, child, depth, &sub)))
        return rc;
      acc_add(&sum, sub);
    }
    *out = sum;
    return CAPNP_OK;
  }
  if (kind == CAPNP_WK_CAP) {
    if ((uint32_t)tag == CAPNP_WK_CAP)
      return CAPNP_OK;
    fault_set(m, CAPNP_FAULT_NEED_STRUCT, 0, 0, kind);
    return CAPNP_ERR_KIND;
  }
  if (kind != CAPNP_WK_LIST) {
    fault_set(m, CAPNP_FAULT_NEED_STRUCT, 0, 0, kind);
    return CAPNP_ERR_KIND;
  }
  es = capnp_wp_list_esize(tag);
  count = capnp_wp_list_count(tag);
  /* Void has no body. amplifiedRead of the element count happens in
   * copyPointer, not in totalSize. */
  if (es == CAPNP_SZ_VOID)
    return CAPNP_OK;
  if (es == CAPNP_SZ_PTR) {
    if ((rc = canon_span(m, oseg, oword, count, CAPNP_FAULT_LIST_OOB, es)))
      return rc;
    sum = count;
    for (i = 0; i < count; i++) {
      size_t cw = oword + (size_t)i;
      uint64_t child = read_word(m, oseg, cw);
      if (child == 0)
        continue;
      sub = 0;
      if ((rc = canon_from_word(m, oseg, cw, child, depth, &sub)))
        return rc;
      acc_add(&sum, sub);
    }
    *out = sum;
    return CAPNP_OK;
  }
  if (es != CAPNP_SZ_COMPOSITE) {
    if (list_body_words(es, count, &words))
      return CAPNP_ERR_KIND;
    if ((rc = canon_span(m, oseg, oword, words, CAPNP_FAULT_LIST_OOB, es)))
      return rc;
    *out = words;
    return CAPNP_OK;
  }
  if ((uint64_t)count + 1u > SIZE_MAX)
    return CAPNP_ERR_BOUNDS;
  if ((rc = canon_span(m, oseg, oword, (size_t)count + 1u, CAPNP_FAULT_LIST_OOB,
                       es)))
    return rc;
  tword = read_word(m, oseg, oword);
  if (capnp_wp_kind(tword) != CAPNP_WK_STRUCT) {
    fault_set(m, CAPNP_FAULT_TAG, 0, 0, capnp_wp_kind(tword));
    return CAPNP_ERR_KIND;
  }
  elems = ((uint32_t)tword >> 2) & 0x1fffffffu;
  dw = capnp_wp_struct_dwords(tword);
  pw = capnp_wp_struct_pwords(tword);
  step = (uint32_t)dw + (uint32_t)pw;
  if (step != 0 && (uint64_t)elems > UINT64_MAX / step) {
    fault_set(m, CAPNP_FAULT_OVERRUN, UINT64_MAX, count, 0);
    return CAPNP_ERR_BOUNDS;
  }
  actual = (uint64_t)step * (uint64_t)elems;
  if (actual > (uint64_t)count) {
    fault_set(m, CAPNP_FAULT_OVERRUN, actual, count, 0);
    return CAPNP_ERR_BOUNDS;
  }
  /* The claimed word count was charged. The count given back is the
   * tag plus the elements a copy keeps. Slack stays spent. A zero-size
   * element does not walk the element count. */
  sum = actual + 1u;
  if (pw && elems) {
    if (oword > SIZE_MAX - 1u - (size_t)dw)
      return CAPNP_ERR_BOUNDS;
    for (i = 0; i < elems; i++) {
      size_t base = oword + 1u + (size_t)i * (size_t)step + (size_t)dw;
      for (j = 0; j < pw; j++) {
        size_t cw = base + (size_t)j;
        uint64_t child = read_word(m, oseg, cw);
        if (child == 0)
          continue;
        sub = 0;
        if ((rc = canon_from_word(m, oseg, cw, child, depth, &sub)))
          return rc;
        acc_add(&sum, sub);
      }
    }
  }
  *out = sum;
  return CAPNP_OK;
}

int capnp_canon_account(const capnp_ptr_t *node) {
  capnp_message_t *m;
  uint64_t give, sub;
  uint16_t i;
  int rc;
  if (!node || node->kind != CAPNP_PK_STRUCT || !node->msg)
    return CAPNP_OK;
  m = node->msg;
  give = (uint64_t)node->dwords + (uint64_t)node->pwords;
  for (i = 0; i < node->pwords; i++) {
    size_t pword = node->word + (size_t)node->dwords + (size_t)i;
    uint64_t w;
    if (bounds_word(m, node->seg, pword))
      return CAPNP_ERR_BOUNDS;
    w = read_word(m, node->seg, pword);
    sub = 0;
    rc = canon_from_word(m, node->seg, pword, w, node->depth_left, &sub);
    if (rc)
      return rc;
    acc_add(&give, sub);
  }
  pads_add(m, give);
  return CAPNP_OK;
}

/* True when the root pointer is a byte list, the wire form of Text and
 * Data. readTextPointer and readDataPointer do not consult nestingLimit,
 * and followFars does not add a check. Near, far, and double-far
 * tags all count. Anything else keeps the struct and list check. */
static int root_is_byte_list(const capnp_message_t *m) {
  uint64_t w;
  uint32_t seg, off;

  if (bounds_word(m, 0, 0))
    return 0;
  w = read_word(m, 0, 0);
  if (capnp_wp_kind(w) == CAPNP_WK_LIST)
    return capnp_wp_list_esize(w) == CAPNP_SZ_BYTE;
  if (capnp_wp_kind(w) != CAPNP_WK_FAR)
    return 0;
  seg = capnp_wp_far_seg(w);
  off = capnp_wp_far_off(w);
  if (seg_unread(m, seg))
    return 0;
  if (capnp_wp_far_two(w)) {
    if (off > UINT32_MAX - 1u || bounds_word(m, seg, off) ||
        bounds_word(m, seg, (size_t)off + 1u))
      return 0;
    w = read_word(m, seg, (size_t)off + 1u);
  } else {
    if (bounds_word(m, seg, off))
      return 0;
    w = read_word(m, seg, off);
  }
  return capnp_wp_kind(w) == CAPNP_WK_LIST &&
         capnp_wp_list_esize(w) == CAPNP_SZ_BYTE;
}

/* The pointer word inside its parent is charged with the parent. C++
 * charges the root pointer twice: in getRootInternal and in getRoot.
 * getRoot does not spend a nesting level. readStructPointer and
 * readListPointer then require nestingLimit > 0 and store one less.
 * readTextPointer and readDataPointer skip that check, so a root byte
 * list is landed even when depth_limit is already zero. */
int capnp_root(capnp_message_t *m, capnp_ptr_t *out) {
  int depth;
  uint64_t w;
  if (!m || !out || m->nsegs == 0)
    return CAPNP_ERR_ARG;
  if (bounds_word(m, 0, 0))
    return CAPNP_ERR_BOUNDS;
  if (charge(m, 2))
    return CAPNP_ERR_TRAVERSAL;
  /* A zero root word is a null pointer: AnyPointer::isNull() is true.
   * getRoot<AnyStruct>() is a zero-size struct. readStructPointer
   * returns that before the nesting check, and field reads are the
   * defaults. The pointer word is charged twice, as for any root. */
  w = read_word(m, 0, 0);
  depth = m->depth_limit;
  if (w == 0) {
    fill_obj(out, m, 0, 0, CAPNP_PK_STRUCT, depth - 1);
    return CAPNP_OK;
  }
  if (depth < 1 && root_is_byte_list(m))
    depth = 1;
  return resolve_ptr(m, 0, 0, depth, out);
}

int capnp_root_struct(capnp_message_t *m, capnp_ptr_t *out) {
  if (!m || !out || m->nsegs == 0)
    return CAPNP_ERR_ARG;
  if (bounds_word(m, 0, 0))
    return CAPNP_ERR_BOUNDS;
  if (charge(m, 2))
    return CAPNP_ERR_TRAVERSAL;
  if (read_word(m, 0, 0) == 0) {
    fill_obj(out, m, 0, 0, CAPNP_PK_STRUCT, m->depth_limit - 1);
    return CAPNP_OK;
  }
  /* readStructPointer checks nestingLimit before followFars, and the
   * pointer kind before the body bounds. */
  if (m->depth_limit < 1) {
    fault_set(m, CAPNP_FAULT_DEPTH, 0, 0, 0);
    return CAPNP_ERR_DEPTH;
  }
  return resolve_ptr_ex(m, 0, 0, m->depth_limit, out, CAPNP_WK_STRUCT, -1);
}

capnp_message_t capnp_poison_msg;
_Thread_local int capnp_poison_read;

static int get_at(const capnp_ptr_t *s, uint16_t ptr_index, capnp_ptr_t *out,
                  int expect_kind, int expect_esize) {
  size_t word;
  if (s && s->msg == &capnp_poison_msg)
    capnp_poison_read = 1;
  if (!s || !out || s->kind != CAPNP_PK_STRUCT)
    return CAPNP_ERR_KIND;
  if (ptr_index >= s->pwords) {
    fill_obj(out, s->msg, s->seg, 0, CAPNP_PK_NULL, s->depth_left);
    return CAPNP_OK;
  }
  word = s->word + s->dwords + ptr_index;
  return resolve_ptr_ex(s->msg, s->seg, word, s->depth_left, out, expect_kind,
                        expect_esize);
}

int capnp_getp(const capnp_ptr_t *s, uint16_t ptr_index, capnp_ptr_t *out) {
  return get_at(s, ptr_index, out, -1, -1);
}

int capnp_get_struct_ptr(const capnp_ptr_t *s, uint16_t idx, capnp_ptr_t *out) {
  return get_at(s, idx, out, CAPNP_WK_STRUCT, -1);
}

int capnp_get_struct_list(const capnp_ptr_t *s, uint16_t idx, capnp_ptr_t *out) {
  return get_at(s, idx, out, CAPNP_WK_LIST, CAPNP_SZ_COMPOSITE);
}

/* Data section size in bits. Upgrade views set data_bits to the element
 * width so oversize field reads return defaults instead of neighbour bytes. */
static uint32_t data_bit_count(const capnp_ptr_t *s) {
  if (s->data_bits != 0)
    return s->data_bits;
  return (uint32_t)s->dwords * 64u;
}

static const uint8_t *data_bytes(const capnp_ptr_t *s) {
  return s->msg->segs[s->seg].data + s->word * CAPNP_WORD_BYTES + s->body_byte;
}

static int data_has_bytes(const capnp_ptr_t *s, uint32_t byte_offset,
                          uint32_t width) {
  size_t logical, abs, seg_bytes;
  if (s && s->msg == &capnp_poison_msg)
    capnp_poison_read = 1;
  if (!s || !s->msg || s->kind != CAPNP_PK_STRUCT || s->seg >= s->msg->nsegs)
    return 0;
  if (width == 0)
    return 0;
  logical = (size_t)data_bit_count(s) / 8u;
  if ((size_t)byte_offset > logical || (size_t)width > logical - byte_offset)
    return 0;
  if (s->word > SIZE_MAX / CAPNP_WORD_BYTES)
    return 0;
  abs = s->word * CAPNP_WORD_BYTES + (size_t)s->body_byte;
  if (abs > SIZE_MAX - byte_offset)
    return 0;
  abs += byte_offset;
  if (abs > SIZE_MAX - width)
    return 0;
  seg_bytes = s->msg->segs[s->seg].words * CAPNP_WORD_BYTES;
  return abs + width <= seg_bytes;
}

/* An in-range bit still lives in a byte when the data section is shorter
 * than that byte. The integer getters keep the short section unread.
 * The byte has to sit in the segment, or the bit read returns the default. */
static int bool_byte_in_seg(const capnp_ptr_t *s, uint32_t byte_offset) {
  size_t abs, seg_bytes;
  if (s && s->msg == &capnp_poison_msg)
    capnp_poison_read = 1;
  if (!s || !s->msg || s->kind != CAPNP_PK_STRUCT || s->seg >= s->msg->nsegs)
    return 0;
  if (s->word > SIZE_MAX / CAPNP_WORD_BYTES)
    return 0;
  abs = s->word * CAPNP_WORD_BYTES + (size_t)s->body_byte;
  if (abs > SIZE_MAX - byte_offset)
    return 0;
  abs += byte_offset;
  seg_bytes = s->msg->segs[s->seg].words * CAPNP_WORD_BYTES;
  return abs < seg_bytes;
}

uint8_t capnp_get_u8(const capnp_ptr_t *s, uint32_t byte_offset, uint8_t dflt) {
  if (!data_has_bytes(s, byte_offset, 1))
    return dflt;
  return data_bytes(s)[byte_offset];
}

uint16_t capnp_get_u16(const capnp_ptr_t *s, uint32_t byte_offset,
                       uint16_t dflt) {
  if (!data_has_bytes(s, byte_offset, 2))
    return dflt;
  const uint8_t *p = data_bytes(s) + byte_offset;
  return (uint16_t)(p[0] | (p[1] << 8));
}

uint32_t capnp_get_u32(const capnp_ptr_t *s, uint32_t byte_offset,
                       uint32_t dflt) {
  if (!data_has_bytes(s, byte_offset, 4))
    return dflt;
  return capnp_load_le32(data_bytes(s) + byte_offset);
}

__attribute__((aligned(64)))
uint64_t capnp_get_u64(const capnp_ptr_t *s, uint32_t byte_offset,
                       uint64_t dflt) {
  if (!data_has_bytes(s, byte_offset, 8))
    return dflt;
  return capnp_load_le64(data_bytes(s) + byte_offset);
}

float capnp_get_f32(const capnp_ptr_t *s, uint32_t byte_offset, float dflt) {
  uint32_t bits;
  float value;
  if (!data_has_bytes(s, byte_offset, 4))
    return dflt;
  bits = capnp_load_le32(data_bytes(s) + byte_offset);
  memcpy(&value, &bits, sizeof(value));
  return value;
}

double capnp_get_f64(const capnp_ptr_t *s, uint32_t byte_offset, double dflt) {
  if (!data_has_bytes(s, byte_offset, 8))
    return dflt;
  uint64_t bits = capnp_load_le64(data_bytes(s) + byte_offset);
  double v;
  memcpy(&v, &bits, sizeof(v));
  return v;
}

int capnp_get_bool(const capnp_ptr_t *s, uint32_t bit_offset, int dflt) {
  uint32_t byte_offset;
  uint8_t bit;
  if (s && s->msg == &capnp_poison_msg)
    capnp_poison_read = 1;
  if (!s || s->kind != CAPNP_PK_STRUCT)
    return dflt;
  if (bit_offset >= data_bit_count(s))
    return dflt;
  byte_offset = bit_offset / 8u;
  if (!bool_byte_in_seg(s, byte_offset))
    return dflt;
  bit = (uint8_t)(1u << (bit_offset % 8u));
  return (data_bytes(s)[byte_offset] & bit) != 0;
}

/* Text is a byte list whose last element is NUL. A null pointer is the
 * empty default; a list that does not end in NUL is not text. */
static int text_from_bytes(const capnp_ptr_t *list, const char **out,
                           size_t *len) {
  const char *p;
  size_t n;
  if (!list || list->kind != CAPNP_PK_LIST || list->esize != CAPNP_SZ_BYTE)
    return CAPNP_ERR_KIND;
  if (list->count == 0)
    return CAPNP_ERR_KIND;
  p = (const char *)(list->msg->segs[list->seg].data +
                     list->word * CAPNP_WORD_BYTES);
  n = list->count;
  if (p[n - 1] != '\0')
    return CAPNP_ERR_KIND;
  if (out)
    *out = p;
  if (len)
    *len = n - 1;
  return CAPNP_OK;
}

/* C++ reads Text and Data with no nesting check, so a blob stays readable
 * from a struct that may follow no further pointers. */
static int getp_blob(const capnp_ptr_t *s, uint16_t ptr_index,
                     capnp_ptr_t *out) {
  capnp_ptr_t holder;
  if (!s)
    return CAPNP_ERR_KIND;
  holder = *s;
  if (holder.depth_left < 1)
    holder.depth_left = 1;
  return capnp_getp(&holder, ptr_index, out);
}

int capnp_get_text(const capnp_ptr_t *s, uint16_t ptr_index, const char **out,
                   size_t *len) {
  capnp_ptr_t list;
  int rc = getp_blob(s, ptr_index, &list);
  if (rc)
    return rc;
  if (list.kind == CAPNP_PK_NULL) {
    if (out)
      *out = "";
    if (len)
      *len = 0;
    return CAPNP_OK;
  }
  return text_from_bytes(&list, out, len);
}

uint32_t capnp_list_len(const capnp_ptr_t *list) {
  if (!list || list->kind != CAPNP_PK_LIST)
    return 0;
  return list->count;
}

/* ListReader::getStructElement requires the list's nestingLimit above
 * zero and stores one less. getPointerElement does not. An index past
 * the end is CAPNP_ERR_BOUNDS for every element size, the check
 * List::Reader::operator[] makes before either call. A composite
 * element is filled here, one level down. Nesting already zero returns
 * CAPNP_ERR_DEPTH before the step check. The pointer-element path
 * below is getPointerElement. */
int capnp_list_getp(const capnp_ptr_t *list, uint32_t index, capnp_ptr_t *out) {
  if (!list || !out || list->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  if (index >= list->count)
    return CAPNP_ERR_BOUNDS;
  if (list->esize == CAPNP_SZ_PTR) {
    size_t word;
    if (index > SIZE_MAX - list->word)
      return CAPNP_ERR_BOUNDS;
    word = list->word + index;
    return resolve_ptr(list->msg, list->seg, word, list->depth_left, out);
  }
  if (list->esize == CAPNP_SZ_COMPOSITE) {
    size_t start;
    uint16_t dwords = list->dwords, pwords = list->pwords;
    /* ListReader::getStructElement multiplies the index by the step.
     * A list whose span check passed already proved every in-range
     * pointer word fits, so that product needs no second overflow
     * walk. Nesting already zero returns before the step check on a
     * list whose span check has not run. */
    if (list->body_byte != 0)
      start = list->word + (size_t)index * list->step_words;
    else {
      size_t delta;
      if (list->depth_left <= 0)
        return capnp_nest_struct_fail(list);
      if (list->step_words != 0 &&
          (size_t)index > SIZE_MAX / list->step_words)
        return CAPNP_ERR_BOUNDS;
      delta = (size_t)index * list->step_words;
      if (list->word > SIZE_MAX - delta)
        return CAPNP_ERR_BOUNDS;
      start = list->word + delta;
    }
    if (list->depth_left <= 0)
      return capnp_nest_struct_fail(list);
    fill_obj(out, list->msg, list->seg, start, CAPNP_PK_STRUCT,
             list->depth_left - 1);
    out->dwords = dwords;
    out->pwords = pwords;
    return CAPNP_OK;
  }
  return CAPNP_ERR_KIND;
}

/*
 * List(Text). A pointer list is getPointerElement, and the trailing
 * NUL is checked here beside capnp_get_text. A composite list is the
 * upgrade of that pointer list: the struct keeps the list's nesting,
 * and the text is pointer 0.
 */
int capnp_list_get_text(const capnp_ptr_t *list, uint32_t index,
                        const char **out, size_t *len) {
  capnp_ptr_t elem;
  int rc;

  if (!list || list->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  if (list->esize == CAPNP_SZ_PTR) {
    capnp_ptr_t holder = *list;
    size_t word;
    int depth;
    if (holder.depth_left < 1)
      holder.depth_left = 1;
    if (index >= holder.count)
      return CAPNP_ERR_BOUNDS;
    if (index > SIZE_MAX - holder.word)
      return CAPNP_ERR_BOUNDS;
    word = holder.word + index;
    depth = holder.depth_left;
    rc = resolve_ptr(holder.msg, holder.seg, word, depth, &elem);
    if (rc)
      return rc;
    if (elem.kind == CAPNP_PK_NULL) {
      if (out)
        *out = "";
      if (len)
        *len = 0;
      return CAPNP_OK;
    }
    if (elem.kind == CAPNP_PK_LIST && elem.esize == CAPNP_SZ_BYTE)
      return text_from_bytes(&elem, out, len);
    return CAPNP_ERR_KIND;
  }
  /* Composite upgrade of a pointer list. The element keeps the list
   * nesting. The struct-element level stays unused. */
  if (list->esize == CAPNP_SZ_COMPOSITE) {
    size_t delta;
    if (index >= list->count)
      return CAPNP_ERR_BOUNDS;
    if (list->step_words != 0 &&
        (size_t)index > SIZE_MAX / list->step_words)
      return CAPNP_ERR_BOUNDS;
    delta = (size_t)index * list->step_words;
    if (list->word > SIZE_MAX - delta)
      return CAPNP_ERR_BOUNDS;
    fill_obj(&elem, list->msg, list->seg, list->word + delta, CAPNP_PK_STRUCT,
             list->depth_left);
    elem.dwords = list->dwords;
    elem.pwords = list->pwords;
    if (elem.pwords == 0)
      return CAPNP_ERR_KIND;
    return capnp_get_text(&elem, 0, out, len);
  }
  return CAPNP_ERR_KIND;
}

int capnp_get_data(const capnp_ptr_t *s, uint16_t ptr_index, const uint8_t **out,
                   size_t *len) {
  capnp_ptr_t list;
  int rc = getp_blob(s, ptr_index, &list);
  if (rc)
    return rc;
  if (list.kind == CAPNP_PK_NULL) {
    if (out)
      *out = NULL;
    if (len)
      *len = 0;
    return CAPNP_OK;
  }
  if (list.kind != CAPNP_PK_LIST || list.esize != CAPNP_SZ_BYTE)
    return CAPNP_ERR_KIND;
  if (out)
    *out = list.msg->segs[list.seg].data + list.word * CAPNP_WORD_BYTES;
  if (len)
    *len = list.count;
  return CAPNP_OK;
}

uint8_t capnp_list_get_u8(const capnp_ptr_t *list, uint32_t index,
                          uint8_t dflt) {
  return capnp_list_get_u8_inline(list, index, dflt);
}

uint16_t capnp_list_get_u16(const capnp_ptr_t *list, uint32_t index,
                            uint16_t dflt) {
  return capnp_list_get_u16_inline(list, index, dflt);
}

uint32_t capnp_list_get_u32(const capnp_ptr_t *list, uint32_t index,
                            uint32_t dflt) {
  return capnp_list_get_u32_inline(list, index, dflt);
}

uint64_t capnp_list_get_u64(const capnp_ptr_t *list, uint32_t index,
                            uint64_t dflt) {
  return capnp_list_get_u64_inline(list, index, dflt);
}

float capnp_list_get_f32(const capnp_ptr_t *list, uint32_t index, float dflt) {
  return capnp_list_get_f32_inline(list, index, dflt);
}

double capnp_list_get_f64(const capnp_ptr_t *list, uint32_t index, double dflt) {
  return capnp_list_get_f64_inline(list, index, dflt);
}

int capnp_list_get_bool(const capnp_ptr_t *list, uint32_t index, int dflt) {
  return capnp_list_get_bool_inline(list, index, dflt);
}

int capnp_list_get_struct(const capnp_ptr_t *list, uint32_t index,
                          capnp_ptr_t *out) {
  size_t elem_bytes, abs_byte;
  int depth;

  if (!list || !out || list->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  /* List::Reader::operator[] requires index < size() before it calls
   * getStructElement, which has no bounds check of its own. Release
   * C++ builds compile that check out and read past the list, so an
   * index past the end is CAPNP_ERR_BOUNDS here, before nesting.
   * A pointer word that does not fit in the segment returns
   * CAPNP_ERR_BOUNDS before the nesting check and before that word is
   * read. A data or bit element whose byte sits past the segment is
   * still returned. The later read uses the caller default.
   * getStructElement requires nestingLimit above zero through
   * KJ_REQUIRE. Bit element i starts at byte i/8 of the list body.
   * The section is one bit, so offset 0 is the low bit of that byte.
   * Indices that share a byte share that bit. The failure returns
   * through capnp_nest_struct_fail and does not resume. */
  if (index >= list->count)
    return CAPNP_ERR_BOUNDS;
  /* A composite element's pointer section is checked here. A pointer
   * word outside the segment returns CAPNP_ERR_BOUNDS before nesting
   * and before that word is read. */
  if (list->esize == CAPNP_SZ_COMPOSITE) {
    size_t start;
    uint16_t dwords = list->dwords, pwords = list->pwords;
    /* ListReader::getStructElement: index * step, then nestingLimit - 1.
     * readListPointer already bounds-checked the span, recorded in
     * body_byte, so an element of that list skips the segment walk.
     * A list without that record still checks the pointer word before
     * nesting, and a word outside the segment is BOUNDS. */
    if (list->body_byte != 0) {
      start = list->word + (size_t)index * list->step_words;
    } else {
      size_t nwords, step, delta, ptr_at;
      if (!list->msg || list->seg >= list->msg->nsegs)
        return CAPNP_ERR_BOUNDS;
      nwords = list->msg->segs[list->seg].words;
      step = list->step_words;
      if (step != 0 && (size_t)index > SIZE_MAX / step)
        return CAPNP_ERR_BOUNDS;
      delta = (size_t)index * step;
      if (list->word > SIZE_MAX - delta)
        return CAPNP_ERR_BOUNDS;
      start = list->word + delta;
      if (pwords != 0) {
        if ((size_t)list->dwords > SIZE_MAX - start)
          return CAPNP_ERR_BOUNDS;
        ptr_at = start + (size_t)list->dwords;
        if (ptr_at > nwords || pwords > nwords - ptr_at)
          return CAPNP_ERR_BOUNDS;
      }
    }
    if (list->depth_left <= 0)
      return capnp_nest_struct_fail(list);
    depth = list->depth_left - 1;
    fill_obj(out, list->msg, list->seg, start, CAPNP_PK_STRUCT, depth);
    out->dwords = dwords;
    out->pwords = pwords;
    return CAPNP_OK;
  }
  /* A pointer-list element is one word. That word has to sit in the
   * segment before the nesting check. The word is not read here. */
  if (list->esize == CAPNP_SZ_PTR) {
    size_t nwords;
    if (!list->msg || list->seg >= list->msg->nsegs)
      return CAPNP_ERR_BOUNDS;
    nwords = list->msg->segs[list->seg].words;
    if (index > SIZE_MAX - list->word)
      return CAPNP_ERR_BOUNDS;
    if (list->word + (size_t)index >= nwords)
      return CAPNP_ERR_BOUNDS;
  }
  if (list->depth_left <= 0)
    return capnp_nest_struct_fail(list);
  depth = list->depth_left - 1;

  switch (list->esize) {
  case CAPNP_SZ_BIT: {
    size_t byte_off, abs_byte;
    if (list->word > SIZE_MAX / CAPNP_WORD_BYTES)
      return CAPNP_ERR_BOUNDS;
    byte_off = (size_t)index / 8u;
    if (byte_off > SIZE_MAX - list->word * CAPNP_WORD_BYTES)
      return CAPNP_ERR_BOUNDS;
    abs_byte = list->word * CAPNP_WORD_BYTES + byte_off;
    fill_obj(out, list->msg, list->seg, abs_byte / CAPNP_WORD_BYTES,
             CAPNP_PK_STRUCT, depth);
    out->body_byte = (uint8_t)(abs_byte % CAPNP_WORD_BYTES);
    out->data_bits = 1;
    return CAPNP_OK;
  }

  case CAPNP_SZ_BYTE:
    elem_bytes = 1;
    break;
  case CAPNP_SZ_TWO:
    elem_bytes = 2;
    break;
  case CAPNP_SZ_FOUR:
    elem_bytes = 4;
    break;
  case CAPNP_SZ_EIGHT:
    elem_bytes = 8;
    break;

  case CAPNP_SZ_PTR:
    /* Upgrade: pointer list element is a 0-data / 1-pointer struct.
     * The segment check above already returned when this word does not
     * fit. */
    fill_obj(out, list->msg, list->seg, list->word + index, CAPNP_PK_STRUCT,
             depth);
    out->pwords = 1;
    return CAPNP_OK;

  case CAPNP_SZ_VOID:
    fill_obj(out, list->msg, list->seg, list->word, CAPNP_PK_STRUCT, depth);
    return CAPNP_OK;

  default:
    return CAPNP_ERR_KIND;
  }

  /* Primitive data list -> synthetic struct with field @0 = the element. */
  if (list->word > SIZE_MAX / CAPNP_WORD_BYTES)
    return CAPNP_ERR_BOUNDS;
  if (index > SIZE_MAX / elem_bytes)
    return CAPNP_ERR_BOUNDS;
  if (list->word * CAPNP_WORD_BYTES >
      SIZE_MAX - (size_t)index * elem_bytes)
    return CAPNP_ERR_BOUNDS;
  abs_byte = list->word * CAPNP_WORD_BYTES + (size_t)index * elem_bytes;
  fill_obj(out, list->msg, list->seg, abs_byte / CAPNP_WORD_BYTES,
           CAPNP_PK_STRUCT, depth);
  out->body_byte = (uint8_t)(abs_byte % CAPNP_WORD_BYTES);
  out->dwords = 1;
  out->data_bits = (uint16_t)(elem_bytes * 8u);
  return CAPNP_OK;
}

int capnp_message_copy_flat(const capnp_message_t *m, uint8_t **out,
                            size_t *out_len) {
  size_t table_bytes, body_words, total, i, off;
  uint8_t *buf;

  if (!m || !out || !out_len || m->nsegs == 0)
    return CAPNP_ERR_ARG;
  body_words = 0;
  for (i = 0; i < m->nsegs; i++) {
    if (m->segs[i].words > CAPNP_WIRE_MAX_SEGMENT_WORDS ||
        m->segs[i].words > SIZE_MAX - body_words)
      return CAPNP_ERR_BOUNDS;
    body_words += m->segs[i].words;
  }
  table_bytes = 4u + 4u * (size_t)m->nsegs;
  if (table_bytes % 8u != 0)
    table_bytes += 4u;
  if (body_words > (SIZE_MAX - table_bytes) / CAPNP_WORD_BYTES)
    return CAPNP_ERR_BOUNDS;
  total = table_bytes + body_words * CAPNP_WORD_BYTES;
  buf = (uint8_t *)malloc(total);
  if (!buf)
    return CAPNP_ERR_ALLOC;
  capnp_store_le32(buf, m->nsegs - 1);
  for (i = 0; i < m->nsegs; i++)
    capnp_store_le32(buf + 4 + 4 * i, (uint32_t)m->segs[i].words);
  if (table_bytes > 4u + 4u * m->nsegs)
    memset(buf + 4 + 4 * m->nsegs, 0, table_bytes - (4 + 4 * m->nsegs));
  off = table_bytes;
  for (i = 0; i < m->nsegs; i++) {
    size_t nbytes = m->segs[i].words * CAPNP_WORD_BYTES;
    memcpy(buf + off, m->segs[i].data, nbytes);
    off += nbytes;
  }
  *out = buf;
  *out_len = total;
  return CAPNP_OK;
}
