#include <capnp-janet/capnp_dyn.h>
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_pointer.h>

#include "capnp_internal.h"

#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  TY_VOID = 0,
  TY_BOOL = 1,
  TY_I8 = 2,
  TY_I16 = 3,
  TY_I32 = 4,
  TY_I64 = 5,
  TY_U8 = 6,
  TY_U16 = 7,
  TY_U32 = 8,
  TY_U64 = 9,
  TY_F32 = 10,
  TY_F64 = 11,
  TY_TEXT = 12,
  TY_DATA = 13,
  TY_LIST = 14,
  TY_ENUM = 15,
  TY_STRUCT = 16,
  TY_IFACE = 17,
  TY_ANY = 18
};

enum {
  ND_FILE = 0,
  ND_STRUCT = 1,
  ND_ENUM = 2,
  ND_IFACE = 3,
  ND_CONST = 4,
  ND_ANN = 5
};

#define JSON_NAME_ANN_ID 0xfa5b1fd61c2e7c3dull
#define JSON_FLATTEN_ANN_ID 0x82d3e852af0336bfull
#define JSON_DISC_ANN_ID 0xcfa794e8d19a0162ull
#define JSON_BASE64_ANN_ID 0xd7d879450a253e4bull
#define JSON_HEX_ANN_ID 0xf061e22f0ae5c7b5ull
#define JSON_VALUE_TYPE_ID 0xa3fa7845f919dd83ull
#define JSON_FIELD_TYPE_ID 0xe31026e735d69ddfull
#define JSON_CALL_TYPE_ID 0xa0d9f6eca1c93d48ull

/* List levels of 1 type, and the nest of 1 type parsed from text.
 * A Wrap chain is not bounded here.
 * JSON_MAX_DEPTH stays 64.
 * A value inside a schema node keeps the reader limit of 64 on load, as
 * 1.6.1 SchemaLoader over a request read with the default ReaderOptions
 * does, so ann-nest21 reports nestingLimit > 0. capnp-eval walks it to
 * the schema depth, as `capnp` does with the schema it compiles.
 * A data message keeps the reader limit of 64. */
#define TYPE_MAX_DEPTH 256
/* JsonCodec's default maxNestingDepth. */
#define JSON_MAX_DEPTH 64
/* Type reads and handlers that 1 JSON handler walk may spend, on top of
 * 1 for each word of the schema request.
 * Grow(T) with a field of type Grow(Box(T)) names a new brand at each step.
 * That walk has no last handler. Cap'n Proto 1.6.1 overflows its stack there.
 * A flattened Wrap chain spends a fixed count for each step, and each step
 * adds words to the request, so a longer chain brings a larger budget. */
#define JSON_BIND_LIMIT 32768u
/* Compiler lexer cap for parentheses and brackets. It is not the reader
 * nesting limit: capnp encode still rejects the 65th group when message
 * nesting has been lifted. */
#define TEXT_LEX_DEPTH 64
/* Nesting allowed while encoding a value or parsing and building one from
 * text; set from `dyn_max_depth` on entry to each public call. */
static _Thread_local int value_depth = CAPNP_DEFAULT_DEPTH_LIMIT;
static int dyn_max_depth = CAPNP_DEFAULT_DEPTH_LIMIT;
/* Set only while `capnp eval -ojson` encodes. Convert keeps annotations. */
static _Thread_local int drop_json_ann;
/* Budget left in the JSON handler walk. UINT32_MAX is no limit.
 * A field of type Grow(Pair(T, T)) doubles its brand at each step.
 * The type read stops here, before the walk counts that brand. */
static _Thread_local uint32_t bind_copies = UINT32_MAX;

typedef struct {
  char *data;
  size_t n;
  size_t cap;
} buf_t;

typedef struct rtype rtype_t;

typedef struct {
  uint64_t scope_id;
  uint32_t nbinds;
  rtype_t *binds;
} brand_scope_t;

/* scopes points into a brand interned in the table of the thread that
 * built it. A brand is built and released within 1 call on 1 thread. */
typedef struct {
  brand_scope_t *scopes;
  uint32_t nscopes;
} brand_env_t;

struct rtype {
  uint16_t which;
  uint16_t list_depth;
  uint64_t type_id;
  brand_env_t brand;
  uint16_t any_kind; /* 0 any, 1 struct, 2 list, 3 cap */
};

typedef struct {
  char *name;
  char *json_name;
  /* Set when a JSON annotation read failed. A JSON call that uses this
   * type fails with it, as JsonCodec::handleByAnnotation does. */
  char *json_err;
  uint16_t code_order;
} dyn_enum_val_t;

typedef struct {
  /* The unqualified name and the short name are the full text.
   * A 160 byte array kept 159 bytes.
   * 2 types that differ at the next byte selected the first type. */
  char *name;
  char *short_name;
  uint64_t id;
  uint64_t scope_id;
  uint32_t nvals;
  dyn_enum_val_t *vals;
  capnp_ptr_t node_ptr;
} dyn_enum_t;

typedef struct {
  int present;
  int has_name;
  char *name;
  int has_value_name;
  char *value_name;
} disc_opts_t;

typedef struct {
  /* The JSON name, the field name, and the flatten prefix are the full text.
   * An empty JSON name is a name. */
  char *name;
  char *json_name;
  char *disc_name;
  /* Members are ordered to leave no padding: a struct of 248 bytes. */
  int is_group;
  uint32_t offset;
  uint16_t code_order;
  uint16_t disc;
  int has_def_val;
  uint64_t def_bits;
  capnp_ptr_t def_val;
  capnp_ptr_t type_proto;
  uint64_t group_id;
  int has_type_proto;
  int json_flatten;
  char *flatten_prefix;
  disc_opts_t sub_disc;
  int json_data_mode; /* 0 array, 1 base64, 2 hex */
  /* The JSON annotations that JsonCodec checks against the field, in
   * the order of their first use. */
  uint8_t json_chk[4];
  char *json_err; /* as in dyn_enum_val_t */
  /* Set when the Text or Data default cannot be read. 1.6.1 reads that
   * default each time it gets the field, so a get fails with it. */
  char *get_err;
  uint8_t njson_chk;
  /* The union tag of the field is neither slot nor group. 1.6.1 loads
   * it, and Field::getType reaches KJ_UNREACHABLE on any use. */
  uint8_t no_type;
} dyn_field_t;

static const char k_unreachable[] = "Supposedly-unreachable branch executed.";

typedef struct {
  /* Same full-text names as an enum. Lookup is the whole identifier. */
  char *name;
  char *short_name;
  uint64_t id;
  uint64_t scope_id;
  uint16_t dwords;
  uint16_t pwords;
  uint16_t disc_count;
  uint32_t disc_byte;
  int is_group;
  uint32_t nfields;
  uint32_t cap;
  dyn_field_t *fields;
  uint32_t nparams;
  /* A type parameter name is the full text.
   * A 96 byte array kept 95 bytes. */
  char **params;
  disc_opts_t disc_opts;
  char *json_err; /* as in dyn_enum_val_t */
  capnp_ptr_t node_ptr;
} dyn_struct_t;

typedef struct {
  /* The rejected type name is the full text. Lookup uses that name. */
  char *name;
  uint64_t id;
  char msg[384];
} dyn_reject_t;

/* group id -> the struct that references it. Recorded after that struct
 * validates. A group has one enclosing struct. */
typedef struct dyn_gscope {
  uint64_t group_id;
  uint64_t parent_id;
  struct dyn_gscope *next;
} dyn_gscope_t;

struct capnp_dyn {
  capnp_message_t msg;
  capnp_ptr_t nodes_list;
  dyn_struct_t *structs;
  uint32_t nstructs;
  uint32_t scap;
  dyn_enum_t *enums;
  uint32_t nenums;
  uint32_t ecap;
  /* err, err_ext and walk_budget are the old 384-byte array, with the
   * load record in place of the tail of err. The init allocation stays
   * the same size. A message that does not fit in err is stored in
   * err_ext, which this object owns. walk_budget is the traversal
   * counter at the start of the load walk, so a later lookup of the
   * same message does not spend the leftover. load is the fault record
   * and the amplification counters for this message. The segment table
   * points at it for the life of the loader, so a later read records
   * its fault on the same record. */
  char err[368 - sizeof(struct capnp_load_st)];
  char *err_ext;
  uint64_t walk_budget;
  /* JSON value that failed a type or range check. Points into the
   * input, which outlives the decode. Not owned. */
  const char *bad_src;
  size_t bad_n;
  dyn_reject_t *rejects;
  uint32_t nrejects;
  uint32_t rcap;
  struct capnp_load_st load;
  dyn_gscope_t *gscopes;
  /* capnp_msg_ptr_words of the request. Bounds type and brand nesting. */
  uint64_t ptr_words;
  /* The request traversal limit. Each public call starts from it, so
   * neither the load nor an earlier call shortens a later one. */
  uint64_t call_budget;
};

/* Member sizes. 368 counts the error buffer and the load record. */
_Static_assert(sizeof(struct capnp_dyn) ==
                   sizeof(capnp_message_t) + sizeof(capnp_ptr_t) +
                       sizeof(dyn_struct_t *) + sizeof(uint32_t) * 2 +
                       sizeof(dyn_enum_t *) + sizeof(uint32_t) * 2 + 368 +
                       sizeof(char *) + sizeof(uint64_t) + sizeof(const char *) +
                       sizeof(size_t) + sizeof(dyn_reject_t *) +
                       sizeof(uint32_t) * 2 + sizeof(dyn_gscope_t *) +
                       sizeof(uint64_t) * 2,
               "loader allocation size");

/* Set when a buffer or list growth fails, so the public encoder can
 * report allocation failure instead of a type error. One slot per
 * thread: two encoders must not share it. */
static _Thread_local int encode_oom;

/* Set when a rejected node or a placeholder could not be recorded, so
 * the load reports allocation failure instead of loading without it. */
static _Thread_local int load_oom;

/* Bytes the encoders have appended or moved within an output buffer.
 * Only the linear-time test compiles the count in. */
#ifdef CAPNP_DYN_COUNT_COPIES
static _Thread_local uint64_t encode_bytes_copied;

uint64_t capnp_dyn_encode_bytes_copied(void) { return encode_bytes_copied; }
#define COUNT_COPIED(n) (encode_bytes_copied += (n))
#else
#define COUNT_COPIED(n) ((void)0)
#endif

/* Room for @n more bytes, grown as buf_add grows it, so reserving early
 * ends at the same capacity the appends would reach. */
static int buf_reserve(buf_t *b, size_t n) {
  if (n > SIZE_MAX - 1u - b->n) {
    encode_oom = 1;
    return -1;
  }
  if (b->n + n + 1 > b->cap) {
    size_t need = b->n + n + 1, c = b->cap ? b->cap : 128u;
    char *p;
    while (c < need)
      c = c > SIZE_MAX / 2u ? need : c * 2u;
    p = (char *)realloc(b->data, c);
    if (!p) {
      encode_oom = 1;
      return -1;
    }
    b->data = p;
    b->cap = c;
  }
  return 0;
}

static int buf_add(buf_t *b, const char *s, size_t n) {
  if (buf_reserve(b, n))
    return -1;
  if (n)
    memcpy(b->data + b->n, s, n);
  COUNT_COPIED(n);
  b->n += n;
  b->data[b->n] = 0;
  return 0;
}

static int buf_str(buf_t *b, const char *s) { return buf_add(b, s, strlen(s)); }

static int buf_ch(buf_t *b, char c) { return buf_add(b, &c, 1); }

static int buf_fmt_u(buf_t *b, uint64_t v) {
  char tmp[32];
  snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)v);
  return buf_str(b, tmp);
}

static int buf_fmt_i(buf_t *b, int64_t v) {
  char tmp[32];
  snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
  return buf_str(b, tmp);
}

/* A brand is interned per thread. Scopes are sorted by scope id and every
 * binding's brand is interned, so 2 brands are equal when their scopes
 * pointers are equal. A copy takes a reference. Bindings sit after the
 * scopes in the same allocation. */
typedef struct brand_blk {
  uint32_t refs;
  uint32_t nscopes;
  uint64_t hash;
  struct brand_blk *next;
  brand_scope_t scopes[];
} brand_blk_t;

/* The table belongs to the calling thread, and a capnp_dyn_t may move to
 * another thread between calls. A brand_env_t must not outlive the call
 * that made it, so capnp_dyn_t must never hold one. */
static _Thread_local brand_blk_t **brand_tab;
static _Thread_local uint32_t brand_tab_cap;
static _Thread_local uint32_t brand_tab_n;

static brand_blk_t *brand_blk(const brand_env_t *env) {
  return (brand_blk_t *)(void *)((char *)env->scopes -
                                 offsetof(brand_blk_t, scopes));
}

static uint64_t brand_mix(uint64_t h, uint64_t v) {
  h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
  return h;
}

static uint64_t brand_hash(const brand_scope_t *sc, uint32_t ns) {
  uint64_t h = ns ^ capnp_hash_seed();
  uint32_t i, j;
  for (i = 0; i < ns; i++) {
    h = brand_mix(h, sc[i].scope_id);
    h = brand_mix(h, sc[i].nbinds);
    for (j = 0; j < sc[i].nbinds; j++) {
      const rtype_t *b = &sc[i].binds[j];
      h = brand_mix(h, (uint64_t)b->which | (uint64_t)b->list_depth << 16 |
                           (uint64_t)b->any_kind << 32);
      h = brand_mix(h, b->type_id);
      h = brand_mix(h, (uint64_t)(uintptr_t)b->brand.scopes);
    }
  }
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdull;
  h ^= h >> 33;
  return h;
}

static int brand_eq(const brand_blk_t *b, const brand_scope_t *sc,
                    uint32_t ns) {
  uint32_t i, j;
  if (b->nscopes != ns)
    return 0;
  for (i = 0; i < ns; i++) {
    const brand_scope_t *x = &b->scopes[i];
    if (x->scope_id != sc[i].scope_id || x->nbinds != sc[i].nbinds)
      return 0;
    for (j = 0; j < x->nbinds; j++) {
      const rtype_t *p = &x->binds[j], *q = &sc[i].binds[j];
      if (p->which != q->which || p->list_depth != q->list_depth ||
          p->type_id != q->type_id || p->any_kind != q->any_kind ||
          p->brand.scopes != q->brand.scopes)
        return 0;
    }
  }
  return 1;
}

static void brand_unlink(brand_blk_t *b) {
  brand_blk_t **pp;
  if (!brand_tab_cap)
    return;
  pp = &brand_tab[b->hash & (brand_tab_cap - 1u)];
  while (*pp && *pp != b)
    pp = &(*pp)->next;
  if (*pp) {
    *pp = b->next;
    brand_tab_n--;
  }
}

/* A chain of brands is released without recursion. */
static void brand_release(brand_blk_t *b) {
  brand_blk_t *work;
  if (--b->refs)
    return;
  brand_unlink(b);
  b->next = NULL;
  work = b;
  while (work) {
    uint32_t i, j;
    b = work;
    work = b->next;
    for (i = 0; i < b->nscopes; i++) {
      for (j = 0; j < b->scopes[i].nbinds; j++) {
        const brand_env_t *e = &b->scopes[i].binds[j].brand;
        brand_blk_t *c;
        if (!e->scopes)
          continue;
        c = brand_blk(e);
        if (--c->refs)
          continue;
        brand_unlink(c);
        c->next = work;
        work = c;
      }
    }
    free(b);
  }
  if (!brand_tab_n) {
    free(brand_tab);
    brand_tab = NULL;
    brand_tab_cap = 0;
  }
}

static void free_brand_env(brand_env_t *env) {
  if (!env)
    return;
  if (env->scopes)
    brand_release(brand_blk(env));
  env->scopes = NULL;
  env->nscopes = 0;
}

static void free_rtype(rtype_t *rt) {
  if (rt)
    free_brand_env(&rt->brand);
}

/* A brand under construction owns its arrays. Its bindings are interned. */
static void free_brand_build(brand_env_t *env) {
  uint32_t i, j;
  if (!env)
    return;
  for (i = 0; i < env->nscopes; i++) {
    for (j = 0; j < env->scopes[i].nbinds; j++)
      free_rtype(&env->scopes[i].binds[j]);
    free(env->scopes[i].binds);
  }
  free(env->scopes);
  env->scopes = NULL;
  env->nscopes = 0;
}

static void drop_brand_build_arrays(brand_env_t *env) {
  uint32_t i;
  for (i = 0; i < env->nscopes; i++)
    free(env->scopes[i].binds);
  free(env->scopes);
  env->scopes = NULL;
  env->nscopes = 0;
}

static int brand_tab_grow(void) {
  uint32_t ncap = brand_tab_cap ? brand_tab_cap * 2u : 64u, i;
  brand_blk_t **nt;
  if (brand_tab_cap > UINT32_MAX / 4u)
    return -1;
  nt = (brand_blk_t **)calloc(ncap, sizeof(*nt));
  if (!nt)
    return -1;
  for (i = 0; i < brand_tab_cap; i++) {
    brand_blk_t *b = brand_tab[i];
    while (b) {
      brand_blk_t *nx = b->next;
      b->next = nt[b->hash & (ncap - 1u)];
      nt[b->hash & (ncap - 1u)] = b;
      b = nx;
    }
  }
  free(brand_tab);
  brand_tab = nt;
  brand_tab_cap = ncap;
  return 0;
}

/* A table that holds no brand is freed, so a failed first seal leaves 0
 * live blocks. */
static void brand_tab_trim(void) {
  if (brand_tab_n)
    return;
  free(brand_tab);
  brand_tab = NULL;
  brand_tab_cap = 0;
}

static void sort_brand_scopes(brand_env_t *env);

/* Interns a built brand and takes its arrays. On failure the built brand
 * is freed. Either way env is interned or empty on return. */
static int brand_seal(brand_env_t *env) {
  brand_scope_t *sc = env->scopes;
  uint32_t ns = env->nscopes, i;
  uint64_t h, nbt = 0;
  brand_blk_t *b;
  rtype_t *binds;
  size_t size;
  if (!sc || !ns) {
    free_brand_build(env);
    return 0;
  }
  sort_brand_scopes(env);
  h = brand_hash(sc, ns);
  if (brand_tab_cap) {
    for (b = brand_tab[h & (brand_tab_cap - 1u)]; b; b = b->next) {
      if (b->hash == h && brand_eq(b, sc, ns)) {
        free_brand_build(env);
        if (b->refs == UINT32_MAX)
          return -1;
        b->refs++;
        env->scopes = b->scopes;
        env->nscopes = b->nscopes;
        return 0;
      }
    }
  }
  if ((brand_tab_n + 1u > brand_tab_cap / 2u || !brand_tab_cap) &&
      brand_tab_grow()) {
    free_brand_build(env);
    return -1;
  }
  for (i = 0; i < ns; i++)
    nbt += sc[i].nbinds;
  {
    uint64_t total = (uint64_t)sizeof(brand_blk_t) +
                     (uint64_t)ns * sizeof(brand_scope_t);
    if (nbt > (UINT64_MAX - total) / sizeof(rtype_t) ||
        total + nbt * sizeof(rtype_t) > (uint64_t)SIZE_MAX) {
      free_brand_build(env);
      brand_tab_trim();
      return -1;
    }
    size = (size_t)(total + nbt * sizeof(rtype_t));
  }
  b = (brand_blk_t *)malloc(size);
  if (!b) {
    free_brand_build(env);
    brand_tab_trim();
    return -1;
  }
  b->refs = 1;
  b->nscopes = ns;
  b->hash = h;
  binds = (rtype_t *)(void *)&b->scopes[ns];
  for (i = 0; i < ns; i++) {
    b->scopes[i].scope_id = sc[i].scope_id;
    b->scopes[i].nbinds = sc[i].nbinds;
    b->scopes[i].binds = sc[i].nbinds ? binds : NULL;
    if (sc[i].nbinds)
      memcpy(binds, sc[i].binds, (size_t)sc[i].nbinds * sizeof(rtype_t));
    binds += sc[i].nbinds;
  }
  drop_brand_build_arrays(env);
  b->next = brand_tab[h & (brand_tab_cap - 1u)];
  brand_tab[h & (brand_tab_cap - 1u)] = b;
  brand_tab_n++;
  env->scopes = b->scopes;
  env->nscopes = ns;
  return 0;
}

static int clone_brand_env(const brand_env_t *src, brand_env_t *dst) {
  memset(dst, 0, sizeof(*dst));
  if (!src || !src->scopes || !src->nscopes)
    return 0;
  if (brand_blk(src)->refs == UINT32_MAX)
    return -1;
  *dst = *src;
  brand_blk(dst)->refs++;
  return 0;
}

static int clone_rtype(const rtype_t *src, rtype_t *dst) {
  *dst = *src;
  return clone_brand_env(&src->brand, &dst->brand);
}

/* Handlers on a walk path, keyed by struct id and interned brand.
 * A slot whose count falls to 0 stays and is reused by that key. */
typedef struct {
  uint64_t id;
  const void *brand;
  uint32_t count;
  uint32_t used;
} path_slot_t;

/* The first PATH_SMALL keys stay in small, so a short walk allocates
 * nothing. The first table has 4 slots for each of those keys. */
#define PATH_SMALL 16u
typedef struct {
  path_slot_t *s;
  uint32_t cap;
  uint32_t n;
  uint32_t nsmall;
  path_slot_t small[PATH_SMALL];
} path_set_t;

static const void *path_key(const brand_env_t *b) {
  return b && b->nscopes ? (const void *)b->scopes : NULL;
}

static uint32_t path_hash(uint64_t id, const void *key) {
  uint64_t h = brand_mix(id ^ capnp_hash_seed(), (uint64_t)(uintptr_t)key);
  h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53ull;
  h ^= h >> 29;
  return (uint32_t)h;
}

static path_slot_t *path_find(const path_set_t *ps, uint64_t id,
                              const void *key) {
  uint32_t i;
  if (!ps->cap) {
    for (i = 0; i < ps->nsmall; i++) {
      if (ps->small[i].id == id && ps->small[i].brand == key)
        return (path_slot_t *)&ps->small[i];
    }
    return NULL;
  }
  for (i = path_hash(id, key) & (ps->cap - 1u);; i = (i + 1u) & (ps->cap - 1u)) {
    path_slot_t *sl = &ps->s[i];
    if (!sl->used)
      return NULL;
    if (sl->id == id && sl->brand == key)
      return sl;
  }
}

static int path_has(const path_set_t *ps, uint64_t id, const brand_env_t *b) {
  const path_slot_t *sl = path_find(ps, id, path_key(b));
  return sl && sl->count;
}

static void path_put(path_slot_t *s, uint32_t cap, const path_slot_t *v) {
  uint32_t i;
  for (i = path_hash(v->id, v->brand) & (cap - 1u); s[i].used;
       i = (i + 1u) & (cap - 1u))
    ;
  s[i] = *v;
}

static int path_add(path_set_t *ps, uint64_t id, const brand_env_t *b) {
  const void *key = path_key(b);
  path_slot_t *sl = path_find(ps, id, key);
  path_slot_t v;
  if (sl) {
    sl->count++;
    return 0;
  }
  v.id = id;
  v.brand = key;
  v.count = 1;
  v.used = 1;
  if (!ps->cap && ps->nsmall < PATH_SMALL) {
    ps->small[ps->nsmall++] = v;
    return 0;
  }
  if ((ps->n + 1u) * 2u > ps->cap) {
    uint32_t ncap = ps->cap ? ps->cap * 2u : PATH_SMALL * 4u, j;
    path_slot_t *ns;
    if (ps->cap > UINT32_MAX / 4u)
      return -1;
    ns = (path_slot_t *)calloc(ncap, sizeof(*ns));
    if (!ns)
      return -1;
    if (!ps->cap) {
      for (j = 0; j < ps->nsmall; j++)
        path_put(ns, ncap, &ps->small[j]);
      ps->n = ps->nsmall;
    }
    for (j = 0; j < ps->cap; j++) {
      if (ps->s[j].used)
        path_put(ns, ncap, &ps->s[j]);
    }
    free(ps->s);
    ps->s = ns;
    ps->cap = ncap;
  }
  path_put(ps->s, ps->cap, &v);
  ps->n++;
  return 0;
}

static void path_del(path_set_t *ps, uint64_t id, const brand_env_t *b) {
  path_slot_t *sl = path_find(ps, id, path_key(b));
  if (sl && sl->count)
    sl->count--;
}

static void path_free(path_set_t *ps) {
  free(ps->s);
  ps->s = NULL;
  ps->cap = 0;
  ps->n = 0;
  ps->nsmall = 0;
}

/* JsonCodec keys a handler by StructSchema, which is the node id plus the brand.
 * 2 uses of 1 struct id with different brands are 2 handlers. */
static int brand_same(const brand_env_t *a, const brand_env_t *b) {
  const brand_scope_t *x = (a && a->nscopes) ? a->scopes : NULL;
  const brand_scope_t *y = (b && b->nscopes) ? b->scopes : NULL;
  return x == y;
}

static int is_ptr_type(uint16_t w) {
  return w == TY_TEXT || w == TY_DATA || w == TY_LIST || w == TY_STRUCT ||
         w == TY_IFACE || w == TY_ANY;
}

static uint32_t data_byte(uint16_t which, uint32_t offset) {
  switch (which) {
  case TY_I16:
  case TY_U16:
  case TY_ENUM:
    return offset * 2u;
  case TY_I32:
  case TY_U32:
  case TY_F32:
    return offset * 4u;
  case TY_I64:
  case TY_U64:
  case TY_F64:
    return offset * 8u;
  default:
    return offset;
  }
}

static const char *node_text(const capnp_ptr_t *s, uint16_t idx) {
  const char *t = "";
  size_t n = 0;
  if (capnp_get_text(s, idx, &t, &n) != CAPNP_OK || !t)
    return "";
  return t;
}

/* A name the loader keeps. 1.6.1 copies the node before it reads a name,
 * so a name past the traversal limit fails the load: the result is 1 and
 * the fault is recorded. Any other failure reads as an empty name. */
static int kept_text(const capnp_ptr_t *s, uint16_t idx, const char **out) {
  const char *t = NULL;
  size_t n = 0;
  int rc = capnp_get_text(s, idx, &t, &n);
  *out = rc == CAPNP_OK && t ? t : "";
  return rc == CAPNP_ERR_TRAVERSAL;
}

static char *name_dup(const char *s);

/* Suffixes of the display name. Both are NUL terminated. The result is
 * 1 when the read ran out of traversal budget. */
static int name_parts(const capnp_ptr_t *node, const char **full,
                      const char **shortn) {
  const char *disp;
  int over = kept_text(node, 0, &disp);
  uint32_t plen = capnp_get_u32(node, 8, 0);
  const char *colon = disp ? strrchr(disp, ':') : NULL;
  const char *fs = colon ? colon + 1 : (disp ? disp : "");
  if (!disp)
    disp = "";
  *full = fs;
  if (plen <= strlen(disp))
    *shortn = disp + plen;
  else
    *shortn = fs;
  return over;
}

/* -1 when out of memory. 1 when the display name ran out of traversal
 * budget; both names are then empty. */
static int store_type_names(const capnp_ptr_t *node, char **full,
                            char **shortn) {
  const char *fs, *ss;
  int over = name_parts(node, &fs, &ss);
  *full = name_dup(fs);
  *shortn = name_dup(ss);
  if (!*full || !*shortn) {
    free(*full);
    free(*shortn);
    *full = NULL;
    *shortn = NULL;
    return -1;
  }
  return over;
}

static void free_charp(char **p) {
  if (p)
    free(*p);
}

static void free_u8p(uint8_t **p) {
  if (p)
    free(*p);
}

/* uint64 key to uint64 value, open addressing with linear probing. */
typedef struct {
  uint64_t *key;
  uint64_t *val;
  uint8_t *used;
  uint32_t mask;
  uint32_t n;
} id_map_t;

static uint32_t id_hash(uint64_t k) {
  k ^= capnp_hash_seed();
  k ^= k >> 33;
  k *= 0xff51afd7ed558ccdull;
  k ^= k >> 33;
  k *= 0xc4ceb9fe1a85ec53ull;
  k ^= k >> 33;
  return (uint32_t)k;
}

/* FNV-1a from a seeded basis. Its low bits mix poorly, and the lowest
 * bit does not depend on the basis, so the sum is mixed before a table
 * masks it. */
static uint32_t name_hash(const char *name) {
  uint64_t h = 14695981039346656037ull ^ capnp_hash_seed();
  const unsigned char *c;
  for (c = (const unsigned char *)name; *c; c++)
    h = (h ^ *c) * 1099511628211ull;
  return id_hash(h);
}

static void id_map_free(id_map_t *m) {
  free(m->key);
  free(m->val);
  free(m->used);
  memset(m, 0, sizeof(*m));
}

static uint64_t *id_map_get(const id_map_t *m, uint64_t k) {
  uint32_t i;
  if (!m->used)
    return NULL;
  for (i = id_hash(k) & m->mask; m->used[i]; i = (i + 1u) & m->mask) {
    if (m->key[i] == k)
      return &m->val[i];
  }
  return NULL;
}

static void id_map_ins(id_map_t *m, uint64_t k, uint64_t v) {
  uint32_t i = id_hash(k) & m->mask;
  while (m->used[i])
    i = (i + 1u) & m->mask;
  m->used[i] = 1;
  m->key[i] = k;
  m->val[i] = v;
  m->n++;
}

static int id_map_put(id_map_t *m, uint64_t k, uint64_t v) {
  uint64_t *p = id_map_get(m, k);
  if (p) {
    *p = v;
    return 0;
  }
  if (!m->used || (m->n + 1u) * 2u > m->mask + 1u) {
    id_map_t g;
    uint32_t cap = m->used ? (m->mask + 1u) * 2u : 64u, i;
    if (m->used && m->mask >= (1u << 30))
      return -1;
    g.key = (uint64_t *)malloc((size_t)cap * sizeof(uint64_t));
    g.val = (uint64_t *)malloc((size_t)cap * sizeof(uint64_t));
    g.used = (uint8_t *)calloc(cap, 1);
    g.mask = cap - 1u;
    g.n = 0;
    if (!g.key || !g.val || !g.used) {
      id_map_free(&g);
      return -1;
    }
    for (i = 0; m->used && i <= m->mask; i++) {
      if (m->used[i])
        id_map_ins(&g, m->key[i], m->val[i]);
    }
    id_map_free(m);
    *m = g;
  }
  id_map_ins(m, k, v);
  return 0;
}

static void id_map_del(id_map_t *m, uint64_t k) {
  uint64_t *p = id_map_get(m, k);
  uint32_t i, j;
  if (!p)
    return;
  i = (uint32_t)(p - m->val);
  for (j = (i + 1u) & m->mask; m->used[j]; j = (j + 1u) & m->mask) {
    uint32_t h = id_hash(m->key[j]) & m->mask;
    /* Entry j stays when its home slot lies cyclically in (i, j]. */
    if (i <= j ? (h > i && h <= j) : (h > i || h <= j))
      continue;
    m->key[i] = m->key[j];
    m->val[i] = m->val[j];
    i = j;
  }
  m->used[i] = 0;
  m->n--;
}

#define IX_NONE UINT32_MAX
/* A table below this many rows is scanned and gets no index, so loading
 * a schema of common size allocates no per-node table. */
#define IX_MIN 1024u

/* Table rows [0, n) by id. The value holds the first row in its high
 * half and the last row in its low half; prev links the rows that share
 * an id. Rows are only appended or popped from the end. */
typedef struct {
  id_map_t map;
  uint32_t *prev;
  uint32_t n;
  uint32_t cap;
} tab_ix_t;

static void tab_ix_free(tab_ix_t *ix) {
  id_map_free(&ix->map);
  free(ix->prev);
  memset(ix, 0, sizeof(*ix));
}

/* An index with room for rows is used from its first row on. A failed
 * reserve leaves the table to be scanned until it reaches IX_MIN rows. */
static void tab_ix_reserve(tab_ix_t *ix) {
  if (!ix->cap && (ix->prev = (uint32_t *)malloc(64u * sizeof(*ix->prev))))
    ix->cap = 64u;
}

static int tab_ix_sync(tab_ix_t *ix, const char *base, size_t stride,
                       size_t id_off, uint32_t count) {
  while (ix->n < count) {
    uint32_t k = ix->n;
    uint64_t id, *v;
    memcpy(&id, base + (size_t)k * stride + id_off, sizeof(id));
    if (k == ix->cap) {
      uint32_t ncap = ix->cap ? ix->cap * 2u : 64u;
      uint32_t *np;
      if (ix->cap > UINT32_MAX / 2u)
        return -1;
      np = (uint32_t *)realloc(ix->prev, (size_t)ncap * sizeof(*np));
      if (!np)
        return -1;
      ix->prev = np;
      ix->cap = ncap;
    }
    v = id_map_get(&ix->map, id);
    if (v) {
      ix->prev[k] = (uint32_t)*v;
      *v = (*v & ~(uint64_t)UINT32_MAX) | k;
    } else {
      ix->prev[k] = IX_NONE;
      if (id_map_put(&ix->map, id, (uint64_t)k << 32 | k))
        return -1;
    }
    ix->n++;
  }
  return 0;
}

static void tab_ix_pop(tab_ix_t *ix, uint64_t id, uint32_t k) {
  uint64_t *v;
  if (k >= ix->n)
    return;
  v = id_map_get(&ix->map, id);
  if (v) {
    if (ix->prev[k] == IX_NONE)
      id_map_del(&ix->map, id);
    else
      *v = (*v & ~(uint64_t)UINT32_MAX) | ix->prev[k];
  }
  ix->n = k;
}

/* Id lookups for 1 schema walk. Each table is indexed when first looked
 * up and kept in step after that, so a walk over n nodes stays near
 * linear. An index that cannot grow is dropped, and its lookups go back
 * to a scan with the same result. */
typedef struct {
  const capnp_dyn_t *d;
  tab_ix_t s;
  tab_ix_t e;
  id_map_t nodes;
  id_map_t aux;
  const void *aux_w;
  uint32_t naux;
  id_map_t ph;
  uint32_t nph;
  id_map_t gs;
  const void *gs_head;
  tab_ix_t sc;
  int s_off, e_off, nodes_off, aux_off, ph_off, gs_off, sc_off;
  int nodes_built, gs_on;
} walk_ix_t;

static _Thread_local walk_ix_t *walk_ix;

static walk_ix_t *walk_ix_for(const capnp_dyn_t *d) {
  return walk_ix && walk_ix->d == d ? walk_ix : NULL;
}

static void walk_ix_free(walk_ix_t *ix) {
  tab_ix_free(&ix->s);
  tab_ix_free(&ix->e);
  id_map_free(&ix->nodes);
  id_map_free(&ix->aux);
  id_map_free(&ix->ph);
  id_map_free(&ix->gs);
  tab_ix_free(&ix->sc);
}

/* First and last struct row with id. 0 when the index is unavailable. */
static int struct_rows(const capnp_dyn_t *d, uint64_t id, uint32_t *first,
                       uint32_t *last) {
  walk_ix_t *ix = walk_ix_for(d);
  uint64_t *v;
  if (!ix || ix->s_off || (!ix->s.cap && d->nstructs < IX_MIN))
    return 0;
  if (tab_ix_sync(&ix->s, (const char *)d->structs, sizeof(dyn_struct_t),
                  offsetof(dyn_struct_t, id), d->nstructs)) {
    tab_ix_free(&ix->s);
    ix->s_off = 1;
    return 0;
  }
  v = id_map_get(&ix->s.map, id);
  *first = v ? (uint32_t)(*v >> 32) : IX_NONE;
  *last = v ? (uint32_t)*v : IX_NONE;
  return 1;
}

static int enum_rows(const capnp_dyn_t *d, uint64_t id, uint32_t *first) {
  walk_ix_t *ix = walk_ix_for(d);
  uint64_t *v;
  if (!ix || ix->e_off || (!ix->e.cap && d->nenums < IX_MIN))
    return 0;
  if (tab_ix_sync(&ix->e, (const char *)d->enums, sizeof(dyn_enum_t),
                  offsetof(dyn_enum_t, id), d->nenums)) {
    tab_ix_free(&ix->e);
    ix->e_off = 1;
    return 0;
  }
  v = id_map_get(&ix->e.map, id);
  *first = v ? (uint32_t)(*v >> 32) : IX_NONE;
  return 1;
}

static struct capnp_load_st *load_ids(const capnp_dyn_t *d);

/* First request node with id, as a scan that skips unreadable nodes
 * finds it. 0 when the index is unavailable. The build is not charged:
 * 1.6.1 finds a node by id in a map. */
static int node_first(const capnp_dyn_t *d, uint64_t id, uint32_t *out) {
  walk_ix_t *ix = walk_ix_for(d);
  uint64_t *v;
  if (!ix || ix->nodes_off ||
      (!ix->nodes_built && capnp_list_len(&d->nodes_list) < IX_MIN))
    return 0;
  if (!ix->nodes_built) {
    capnp_message_t *m = (capnp_message_t *)&d->msg;
    struct capnp_load_st *ld = load_ids(d), keep = *ld;
    uint64_t left = m->traversal_left;
    uint32_t i, n = capnp_list_len(&d->nodes_list);
    m->traversal_left = UINT64_MAX;
    for (i = 0; i < n && !ix->nodes_off; i++) {
      capnp_ptr_t node;
      uint64_t nid;
      if (capnp_list_get_struct(&d->nodes_list, i, &node) != CAPNP_OK)
        continue;
      nid = capnp_get_u64(&node, 0, 0);
      if (!id_map_get(&ix->nodes, nid) && id_map_put(&ix->nodes, nid, i)) {
        id_map_free(&ix->nodes);
        ix->nodes_off = 1;
      }
    }
    m->traversal_left = left;
    *ld = keep;
    if (ix->nodes_off)
      return 0;
    ix->nodes_built = 1;
  }
  v = id_map_get(&ix->nodes, id);
  *out = v ? (uint32_t)*v : IX_NONE;
  return 1;
}

static dyn_struct_t *find_struct_id(const capnp_dyn_t *d, uint64_t id) {
  uint32_t i, first;
  if (!d)
    return NULL;
  if (struct_rows(d, id, &first, &i))
    return i == IX_NONE ? NULL : &d->structs[i];
  i = d->nstructs;
  while (i > 0) {
    i--;
    if (d->structs[i].id == id)
      return &d->structs[i];
  }
  return NULL;
}

static dyn_enum_t *find_enum_id(capnp_dyn_t *d, uint64_t id) {
  uint32_t i;
  if (enum_rows(d, id, &i))
    return i == IX_NONE ? NULL : &d->enums[i];
  for (i = 0; i < d->nenums; i++) {
    if (d->enums[i].id == id)
      return &d->enums[i];
  }
  return NULL;
}

static void pop_enum(capnp_dyn_t *d) {
  walk_ix_t *ix = walk_ix_for(d);
  if (ix && !ix->e_off)
    tab_ix_pop(&ix->e, d->enums[d->nenums - 1].id, d->nenums - 1);
  d->nenums--;
}

static dyn_struct_t *find_struct_by_simple_name(const capnp_dyn_t *d,
                                                const char *name) {
  uint32_t i;
  if (!name)
    return NULL;
  for (i = 0; i < d->nstructs; i++) {
    if (d->structs[i].name && strcmp(d->structs[i].name, name) == 0)
      return &d->structs[i];
  }
  for (i = 0; i < d->nstructs; i++) {
    if (d->structs[i].short_name &&
        strcmp(d->structs[i].short_name, name) == 0)
      return &d->structs[i];
  }
  return NULL;
}

static dyn_enum_t *find_enum_by_simple_name(const capnp_dyn_t *d,
                                            const char *name) {
  uint32_t i;
  if (!name)
    return NULL;
  for (i = 0; i < d->nenums; i++) {
    if (d->enums[i].name && strcmp(d->enums[i].name, name) == 0)
      return &d->enums[i];
  }
  for (i = 0; i < d->nenums; i++) {
    if (d->enums[i].short_name && strcmp(d->enums[i].short_name, name) == 0)
      return &d->enums[i];
  }
  return NULL;
}

static dyn_field_t *find_field(const dyn_struct_t *st, const char *name) {
  uint32_t i;
  if (!st)
    return NULL;
  for (i = 0; i < st->nfields; i++) {
    if (strcmp(st->fields[i].name, name) == 0)
      return &st->fields[i];
  }
  return NULL;
}

/* The full annotation text, including the empty string. */
static char *name_dup(const char *s) {
  size_t n;
  char *p;
  if (!s)
    s = "";
  n = strlen(s);
  p = (char *)malloc(n + 1u);
  if (!p)
    return NULL;
  memcpy(p, s, n + 1u);
  return p;
}

/* JsonCodec::handleByAnnotation reads the JSON annotations when a JSON
 * call starts, from the loaded schema. A read that fails there fails the
 * call, so the fault text is kept on the field, struct or enumerant and
 * the load goes on. 0 = recorded or already set, -1 = alloc. */
static int ann_fault(capnp_dyn_t *d, char **slot);
static int ann_text_fault(capnp_dyn_t *d, const capnp_ptr_t *s, uint16_t idx,
                          char **slot);
static int blob_fault(capnp_dyn_t *d, const capnp_ptr_t *s, uint16_t idx,
                      int data, char **slot);

/* Text pointer idx of s as getText reads it. 0 = read, 1 = fault kept. */
static int ann_text(capnp_dyn_t *d, const capnp_ptr_t *s, uint16_t idx,
                    const char **out, char **err) {
  const char *t = NULL;
  size_t n = 0;
  *out = "";
  if (s->kind != CAPNP_PK_STRUCT)
    return 0;
  if (capnp_get_text(s, idx, &t, &n) != CAPNP_OK)
    return ann_text_fault(d, s, idx, err) ? -1 : 1;
  *out = node_text(s, idx);
  return 0;
}

/* Value.getStruct() of an annotation value, whatever its union says. */
static int ann_value_struct(capnp_dyn_t *d, const capnp_ptr_t *val,
                            capnp_ptr_t *out, char **err) {
  memset(out, 0, sizeof(*out));
  if (val->kind != CAPNP_PK_STRUCT)
    return 0;
  if (capnp_get_struct_ptr(val, 0, out) != CAPNP_OK)
    return ann_fault(d, err) ? -1 : 1;
  return 0;
}

static int parse_disc_options(capnp_dyn_t *d, const capnp_ptr_t *val,
                              disc_opts_t *out, char **err) {
  capnp_ptr_t st, p;
  const char *t;
  int k, rc = ann_value_struct(d, val, &st, err);
  if (rc)
    return rc;
  if (st.kind != CAPNP_PK_STRUCT)
    return 0;
  out->present = 1;
  for (k = 0; k < 2; k++) {
    char *copy;
    /* hasName reads only the pointer word, so a pointer that fails to
     * read is still present and getName fails on it. */
    if (capnp_getp(&st, (uint16_t)k, &p) != CAPNP_OK)
      return ann_fault(d, err) ? -1 : 1;
    if (p.kind == CAPNP_PK_NULL)
      continue;
    rc = ann_text(d, &st, (uint16_t)k, &t, err);
    if (rc)
      return rc;
    copy = name_dup(t);
    if (!copy)
      return -1;
    if (k == 0) {
      out->has_name = 1;
      free(out->name);
      out->name = copy;
    } else {
      out->has_value_name = 1;
      free(out->value_name);
      out->value_name = copy;
    }
  }
  return 0;
}

static int parse_flatten_options(capnp_dyn_t *d, const capnp_ptr_t *val,
                                 char **prefix, char **err) {
  capnp_ptr_t st;
  const char *text = "";
  int rc = ann_value_struct(d, val, &st, err);
  if (rc == 0)
    rc = ann_text(d, &st, 0, &text, err);
  if (rc < 0)
    return -1;
  *prefix = name_dup(rc ? "" : text);
  return *prefix ? rc : -1;
}

/* The annotation list of s at pointer idx. 0 = read, 1 = fault kept. */
static int ann_list(capnp_dyn_t *d, const capnp_ptr_t *s, uint16_t idx,
                    capnp_ptr_t *anns, char **err) {
  if (capnp_get_struct_list(s, idx, anns) != CAPNP_OK)
    return ann_fault(d, err) ? -1 : 1;
  return 0;
}

/* Annotation i of anns and its value. 0 = read, 1 = fault kept. */
static int ann_at(capnp_dyn_t *d, const capnp_ptr_t *anns, uint32_t i,
                  int want_value, uint64_t *id, capnp_ptr_t *val, char **err) {
  capnp_ptr_t ann;
  memset(val, 0, sizeof(*val));
  if (capnp_list_get_struct(anns, i, &ann) != CAPNP_OK)
    return ann_fault(d, err) ? -1 : 1;
  *id = capnp_get_u64(&ann, 0, 0);
  if (want_value && capnp_get_struct_ptr(&ann, 0, val) != CAPNP_OK)
    return ann_fault(d, err) ? -1 : 1;
  return 0;
}

enum { JCHK_FLATTEN = 1, JCHK_DISC, JCHK_BASE64, JCHK_HEX };

static void json_chk_add(dyn_field_t *df, uint8_t c) {
  uint8_t i;
  for (i = 0; i < df->njson_chk; i++)
    if (df->json_chk[i] == c)
      return;
  if (df->njson_chk < sizeof(df->json_chk))
    df->json_chk[df->njson_chk++] = c;
}

static int field_annotations(capnp_dyn_t *d, const capnp_ptr_t *fnode,
                             dyn_field_t *df) {
  capnp_ptr_t anns;
  uint32_t i, n;
  int rc = ann_list(d, fnode, 1, &anns, &df->json_err);
  if (rc || anns.kind != CAPNP_PK_LIST)
    return rc < 0 ? -1 : 0;
  n = capnp_list_len(&anns);
  for (i = 0; i < n; i++) {
    capnp_ptr_t val;
    uint64_t id = 0;
    rc = ann_at(d, &anns, i, 1, &id, &val, &df->json_err);
    if (rc)
      return rc < 0 ? -1 : 0;
    if (id == JSON_NAME_ANN_ID) {
      const char *t;
      char *jn, *dn;
      rc = ann_text(d, &val, 0, &t, &df->json_err);
      if (rc)
        return rc < 0 ? -1 : 0;
      jn = name_dup(t);
      if (!jn)
        return -1;
      dn = name_dup(jn);
      if (!dn) {
        free(jn);
        return -1;
      }
      free(df->json_name);
      free(df->disc_name);
      df->json_name = jn;
      df->disc_name = dn;
    } else if (id == JSON_FLATTEN_ANN_ID) {
      char *px = NULL;
      df->json_flatten = 1;
      json_chk_add(df, JCHK_FLATTEN);
      rc = parse_flatten_options(d, &val, &px, &df->json_err);
      if (rc < 0)
        return -1;
      free(df->flatten_prefix);
      df->flatten_prefix = px;
      if (rc)
        return 0;
    } else if (id == JSON_DISC_ANN_ID) {
      json_chk_add(df, JCHK_DISC);
      rc = parse_disc_options(d, &val, &df->sub_disc, &df->json_err);
      if (rc)
        return rc < 0 ? -1 : 0;
    } else if (id == JSON_BASE64_ANN_ID) {
      df->json_data_mode = 1;
      json_chk_add(df, JCHK_BASE64);
    } else if (id == JSON_HEX_ANN_ID) {
      df->json_data_mode = 2;
      json_chk_add(df, JCHK_HEX);
    }
  }
  return 0;
}

static int struct_annotations(capnp_dyn_t *d, const capnp_ptr_t *node,
                              dyn_struct_t *st) {
  capnp_ptr_t anns;
  uint32_t i, n;
  int rc = ann_list(d, node, 2, &anns, &st->json_err);
  if (rc || anns.kind != CAPNP_PK_LIST)
    return rc < 0 ? -1 : 0;
  n = capnp_list_len(&anns);
  for (i = 0; i < n; i++) {
    capnp_ptr_t val;
    uint64_t id = 0;
    rc = ann_at(d, &anns, i, 0, &id, &val, &st->json_err);
    if (rc)
      return rc < 0 ? -1 : 0;
    if (id != JSON_DISC_ANN_ID)
      continue;
    rc = ann_at(d, &anns, i, 1, &id, &val, &st->json_err);
    if (rc == 0)
      rc = parse_disc_options(d, &val, &st->disc_opts, &st->json_err);
    if (rc)
      return rc < 0 ? -1 : 0;
  }
  return 0;
}

static int enumerant_annotations(capnp_dyn_t *d, const capnp_ptr_t *ev,
                                 dyn_enum_val_t *v) {
  capnp_ptr_t anns;
  uint32_t i, n;
  int rc = ann_list(d, ev, 1, &anns, &v->json_err);
  if (rc || anns.kind != CAPNP_PK_LIST)
    return rc < 0 ? -1 : 0;
  n = capnp_list_len(&anns);
  for (i = 0; i < n; i++) {
    capnp_ptr_t val;
    uint64_t id = 0;
    const char *t;
    char *jn;
    rc = ann_at(d, &anns, i, 0, &id, &val, &v->json_err);
    if (rc)
      return rc < 0 ? -1 : 0;
    if (id != JSON_NAME_ANN_ID)
      continue;
    rc = ann_at(d, &anns, i, 1, &id, &val, &v->json_err);
    if (rc == 0)
      rc = ann_text(d, &val, 0, &t, &v->json_err);
    if (rc)
      return rc < 0 ? -1 : 0;
    jn = name_dup(t);
    if (!jn)
      return -1;
    free(v->json_name);
    v->json_name = jn;
  }
  return 0;
}

static int schema_deep(const capnp_dyn_t *d);

/* C++ reads a default with no nesting limit. The load walk followed the
 * value to deep levels, and each encoder stops at value_depth. */
static void load_default(const capnp_ptr_t *value, dyn_field_t *f, int deep) {
  uint16_t which;
  f->def_bits = 0;
  f->has_def_val = 0;
  if (!value || value->kind != CAPNP_PK_STRUCT)
    return;
  f->def_val = *value;
  if (f->def_val.depth_left < deep)
    f->def_val.depth_left = deep;
  f->has_def_val = 1;
  which = capnp_get_u16(value, 0, 0xffff);
  switch (which) {
  case TY_BOOL:
    f->def_bits = (uint64_t)capnp_get_bool(value, 16, 0);
    break;
  case TY_I8:
  case TY_U8:
    f->def_bits = capnp_get_u8(value, 2, 0);
    break;
  case TY_I16:
  case TY_U16:
  case TY_ENUM:
    f->def_bits = capnp_get_u16(value, 2, 0);
    break;
  case TY_I32:
  case TY_U32:
  case TY_F32:
    f->def_bits = capnp_get_u32(value, 4, 0);
    break;
  case TY_I64:
  case TY_U64:
  case TY_F64:
    f->def_bits = capnp_get_u64(value, 8, 0);
    break;
  default:
    break;
  }
}

static int add_struct(capnp_dyn_t *d, dyn_struct_t **out) {
  if (d->nstructs == d->scap) {
    uint32_t ncap = d->scap ? d->scap * 2u : 16u;
    dyn_struct_t *p =
        (dyn_struct_t *)realloc(d->structs, (size_t)ncap * sizeof(*p));
    if (!p)
      return CAPNP_ERR_ALLOC;
    d->structs = p;
    d->scap = ncap;
  }
  memset(&d->structs[d->nstructs], 0, sizeof(d->structs[0]));
  *out = &d->structs[d->nstructs++];
  return CAPNP_OK;
}

static int add_field(dyn_struct_t *st, dyn_field_t **out) {
  if (st->nfields == st->cap) {
    uint32_t ncap = st->cap ? st->cap * 2u : 8u;
    dyn_field_t *p =
        (dyn_field_t *)realloc(st->fields, (size_t)ncap * sizeof(*p));
    if (!p)
      return CAPNP_ERR_ALLOC;
    st->fields = p;
    st->cap = ncap;
  }
  memset(&st->fields[st->nfields], 0, sizeof(st->fields[0]));
  *out = &st->fields[st->nfields++];
  return CAPNP_OK;
}

static void release_fields(dyn_struct_t *st) {
  uint32_t i;
  if (!st || !st->fields)
    return;
  for (i = 0; i < st->nfields; i++) {
    dyn_field_t *f = &st->fields[i];
    free(f->name);
    free(f->json_name);
    free(f->disc_name);
    free(f->flatten_prefix);
    free(f->sub_disc.name);
    free(f->sub_disc.value_name);
    free(f->json_err);
    free(f->get_err);
  }
  free(st->fields);
  st->fields = NULL;
  st->nfields = 0;
  st->cap = 0;
}

static void free_param_names(dyn_struct_t *st) {
  uint32_t i;
  if (!st || !st->params)
    return;
  for (i = 0; i < st->nparams; i++)
    free(st->params[i]);
  free(st->params);
  st->params = NULL;
  st->nparams = 0;
}

/* Drop the struct just added by load_struct_node. Sibling nodes stay. */
static void drop_last_struct(capnp_dyn_t *d) {
  dyn_struct_t *st;
  walk_ix_t *ix = walk_ix_for(d);
  if (!d->nstructs)
    return;
  if (ix && !ix->s_off)
    tab_ix_pop(&ix->s, d->structs[d->nstructs - 1].id, d->nstructs - 1);
  if (ix && !ix->sc_off)
    tab_ix_pop(&ix->sc, d->structs[d->nstructs - 1].scope_id,
               d->nstructs - 1);
  st = &d->structs[--d->nstructs];
  release_fields(st);
  free(st->disc_opts.name);
  free(st->disc_opts.value_name);
  free(st->json_err);
  free_param_names(st);
  free(st->name);
  free(st->short_name);
  memset(st, 0, sizeof(*st));
}

/* Remember a node SchemaLoader::load rejected. The node itself is not kept. */
static void note_reject(capnp_dyn_t *d, const char *name, uint64_t id,
                        const char *msg) {
  dyn_reject_t *r;
  if (d->nrejects == d->rcap) {
    uint32_t ncap = d->rcap ? d->rcap * 2u : 4u;
    dyn_reject_t *p =
        (dyn_reject_t *)realloc(d->rejects, (size_t)ncap * sizeof(*p));
    if (!p) {
      load_oom = 1;
      return;
    }
    d->rejects = p;
    d->rcap = ncap;
  }
  r = &d->rejects[d->nrejects++];
  memset(r, 0, sizeof(*r));
  r->name = name_dup(name ? name : "");
  if (!r->name) {
    d->nrejects--;
    load_oom = 1;
    return;
  }
  r->id = id;
  snprintf(r->msg, sizeof(r->msg), "%.*s", (int)sizeof(r->msg) - 1, msg ? msg : "");
}

static const char *reject_named(const capnp_dyn_t *d, const char *name) {
  uint32_t i;
  if (!d || !name || !name[0])
    return NULL;
  for (i = 0; i < d->nrejects; i++) {
    if (strcmp(d->rejects[i].name, name) == 0)
      return d->rejects[i].msg;
  }
  return NULL;
}

/* The nodes list failed its struct-list check before any node was read. */
static const char *reject_prelude(const capnp_dyn_t *d) {
  uint32_t i;
  if (!d)
    return NULL;
  for (i = 0; i < d->nrejects; i++) {
    if (d->rejects[i].id == ~(uint64_t)0 && d->rejects[i].name &&
        d->rejects[i].name[0] == 0)
      return d->rejects[i].msg;
  }
  return NULL;
}

static void note_fault_reject(capnp_dyn_t *d, const char *name, uint64_t id);

static const char *reject_by_id(const capnp_dyn_t *d, uint64_t id) {
  uint32_t i;
  if (!d)
    return NULL;
  for (i = 0; i < d->nrejects; i++) {
    if (d->rejects[i].id == id)
      return d->rejects[i].msg;
  }
  return NULL;
}

/* The member names seen so far in 1 list. The names point into the
 * request, so the set copies nothing. Each name is read once, so a list
 * of n members costs O(n) reads and no extra traversal. */
typedef struct {
  const char **slot;
  uint32_t mask;
} name_set_t;

static int name_set_init(name_set_t *ns, uint32_t n) {
  uint32_t cap = 16;
  while (cap / 2u < n && cap < (1u << 31))
    cap *= 2u;
  ns->slot = (const char **)calloc(cap, sizeof(*ns->slot));
  ns->mask = cap - 1u;
  return ns->slot ? 0 : -1;
}

static void name_set_free(name_set_t *ns) {
  free(ns->slot);
  ns->slot = NULL;
}

/* 1 when name is already in the set; otherwise adds it and gives 0. */
static int name_set_seen(name_set_t *ns, const char *name) {
  uint32_t i;
  for (i = name_hash(name) & ns->mask; ns->slot[i]; i = (i + 1u) & ns->mask) {
    if (strcmp(ns->slot[i], name) == 0)
      return 1;
  }
  ns->slot[i] = name;
  return 0;
}

/* schema-loader.c++ slot width: data bits and whether the slot is a pointer. */
static void slot_width(const capnp_ptr_t *typ, uint32_t *bits,
                       uint32_t *is_ptr) {
  uint16_t w;
  *bits = 0;
  *is_ptr = 0;
  if (!typ || typ->kind != CAPNP_PK_STRUCT)
    return;
  w = capnp_get_u16(typ, 0, 0xffff);
  switch (w) {
  case TY_BOOL:
    *bits = 1;
    break;
  case TY_I8:
  case TY_U8:
    *bits = 8;
    break;
  case TY_I16:
  case TY_U16:
  case TY_ENUM:
    *bits = 16;
    break;
  case TY_I32:
  case TY_U32:
  case TY_F32:
    *bits = 32;
    break;
  case TY_I64:
  case TY_U64:
  case TY_F64:
    *bits = 64;
    break;
  case TY_TEXT:
  case TY_DATA:
  case TY_LIST:
  case TY_STRUCT:
  case TY_IFACE:
  case TY_ANY:
    *is_ptr = 1;
    break;
  default:
    break;
  }
}

/* fieldBits * (offset + 1) and the pointer form. schema-loader.c++ uses a
 * uint64 product so an offset near 2^32 cannot wrap into range. */
static int slot_offset_oob(const dyn_struct_t *st, const capnp_ptr_t *typ,
                           uint32_t offset) {
  uint32_t bits32 = 0, is_ptr32 = 0;
  uint64_t bits, is_ptr, next;
  slot_width(typ, &bits32, &is_ptr32);
  bits = bits32;
  is_ptr = is_ptr32;
  next = (uint64_t)offset + 1u;
  if (bits * next > (uint64_t)st->dwords * 64u ||
      is_ptr * next > (uint64_t)st->pwords)
    return 1;
  return 0;
}

static void raise_struct_size(dyn_struct_t *sc, uint16_t dw, uint16_t pw) {
  if (!sc) return;
  if (sc->dwords < dw) sc->dwords = dw;
  if (sc->pwords < pw) sc->pwords = pw;
}

static struct capnp_load_st *load_ids(const capnp_dyn_t *d) {
  if (!d)
    return NULL;
  /* The load record is a member of this object. The message-side walk
   * finds it through the thread-local table; callers that already hold
   * the loader use the member. */
  return (struct capnp_load_st *)&d->load;
}

static void note_pending(capnp_dyn_t *d) {
  struct capnp_load_st *ld = load_ids(d);
  if (ld && ld->early < UINT32_MAX)
    ld->early++;
}

/* Last struct row whose scope is id, the others through sc.prev. 0 when
 * the index is unavailable. */
static int scope_rows(const capnp_dyn_t *d, uint64_t id, uint32_t *last) {
  walk_ix_t *ix = walk_ix_for(d);
  uint64_t *v;
  if (!ix || ix->sc_off || (!ix->sc.n && d->nstructs < IX_MIN))
    return 0;
  if (tab_ix_sync(&ix->sc, (const char *)d->structs, sizeof(dyn_struct_t),
                  offsetof(dyn_struct_t, scope_id), d->nstructs)) {
    tab_ix_free(&ix->sc);
    ix->sc_off = 1;
    return 0;
  }
  v = id_map_get(&ix->sc.map, id);
  *last = v ? (uint32_t)*v : IX_NONE;
  return 1;
}

static void require_struct_size(capnp_dyn_t *d, uint64_t id, uint16_t dw,
                                uint16_t pw) {
  dyn_struct_t *sc = find_struct_id(d, id);
  if (!sc) {
    note_pending(d);
    return;
  }
  /* A group shares its enclosing scope's storage. The requested size is
   * copied onto each smaller enclosing scope. Copying stops at the first
   * scope whose word counts already meet the request. It also stops at
   * the struct that stores the words, matching applyStructSizeRequirement. */
  for (;;) {
    int grew = sc->dwords < dw || sc->pwords < pw;
    dyn_struct_t *up;
    raise_struct_size(sc, dw, pw);
    if (!grew || !sc->is_group || sc->scope_id == 0)
      return;
    up = find_struct_id(d, sc->scope_id);
    if (!up) {
      note_pending(d);
      return;
    }
    sc = up;
  }
}

static void apply_pending_group(struct capnp_load_st *ld, dyn_struct_t *st,
                                const dyn_struct_t *g) {
  if (g == st || !g->is_group || g->scope_id != st->id)
    return;
  raise_struct_size(st, g->dwords, g->pwords);
  if (ld->early)
    ld->early--;
}

static void apply_pending_groups(capnp_dyn_t *d, dyn_struct_t *st) {
  struct capnp_load_st *ld = load_ids(d);
  walk_ix_t *ix;
  uint32_t i;
  if (!d || !st || !ld || ld->early == 0)
    return;
  if (scope_rows(d, st->id, &i)) {
    ix = walk_ix_for(d);
    for (; i != IX_NONE; i = ix->sc.prev[i])
      apply_pending_group(ld, st, &d->structs[i]);
    return;
  }
  for (i = 0; i < d->nstructs; i++)
    apply_pending_group(ld, st, &d->structs[i]);
}

static int group_outgrows(const dyn_struct_t *g, uint64_t id, uint16_t dw,
                          uint16_t pw) {
  return g->is_group && g->scope_id == id && (g->dwords > dw || g->pwords > pw);
}

/* 1 when a group loaded before node has outgrown it. 1.6.1 then copies
 * the node in rewriteStructNodeWithSizes, which charges what totalSize
 * charges but has no unread, so the node's own struct words stay spent. */
static int pending_grows(const capnp_dyn_t *d, const capnp_ptr_t *node) {
  struct capnp_load_st *ld = load_ids(d);
  uint64_t id;
  uint16_t dw, pw;
  uint32_t i;
  if (!ld || ld->early == 0)
    return 0;
  id = capnp_get_u64(node, 0, 0);
  dw = capnp_get_u16(node, 14, 0);
  pw = capnp_get_u16(node, 24, 0);
  if (scope_rows(d, id, &i)) {
    walk_ix_t *ix = walk_ix_for(d);
    for (; i != IX_NONE; i = ix->sc.prev[i])
      if (group_outgrows(&d->structs[i], id, dw, pw))
        return 1;
    return 0;
  }
  for (i = 0; i < d->nstructs; i++)
    if (group_outgrows(&d->structs[i], id, dw, pw))
      return 1;
  return 0;
}

/* A group field already stored on a loaded struct is the loadEmpty
 * reference. The placeholder stays when that group's own node fails. */
static int ref_has(const capnp_dyn_t *d, uint64_t id) {
  uint32_t i, j;
  if (!d)
    return 0;
  for (i = 0; i < d->nstructs; i++) {
    const dyn_struct_t *st = &d->structs[i];
    for (j = 0; j < st->nfields; j++) {
      if (st->fields[j].is_group && st->fields[j].group_id == id)
        return 1;
    }
  }
  return 0;
}

static void clear_load_ids(capnp_dyn_t *d) {
  struct capnp_load_st *ld = load_ids(d);
  walk_ix_t *ix = walk_ix_for(d);
  if (ix) {
    id_map_free(&ix->ph);
    ix->nph = 0;
  }
  if (!ld)
    return;
  free(ld->ph);
  ld->ph = NULL;
  ld->early = ld->nph = ld->phcap = 0;
}

/* A validator read is not charged: 1.6.1 validates its unchecked copy.
 * The counter, the pending amplification and the fault record are put
 * back afterward. */
typedef struct {
  uint64_t left;
  struct capnp_load_st load;
} free_read_t;

static void free_read_begin(capnp_dyn_t *d, free_read_t *r) {
  r->left = d->msg.traversal_left;
  r->load = *load_ids(d);
  d->msg.traversal_left = UINT64_MAX;
}

static void free_read_end(capnp_dyn_t *d, const free_read_t *r) {
  d->msg.traversal_left = r->left;
  *load_ids(d) = r->load;
}

/* The name is error text. 1.6.1 prints it from the schema it loaded, so
 * the read is not charged. */
static int prior_decl(capnp_dyn_t *d, uint64_t id, uint16_t *kind,
                      const char **name) {
  uint32_t i, n;
  if (!d || d->nodes_list.kind != CAPNP_PK_LIST)
    return 0;
  n = capnp_list_len(&d->nodes_list);
  {
    struct capnp_load_st *ld = load_ids(d);
    if (ld && ld->load_i < n)
      n = ld->load_i;
  }
  if (node_first(d, id, &i)) {
    if (i == IX_NONE || i >= n)
      return 0;
    n = i + 1u;
  } else {
    i = 0;
  }
  for (; i < n; i++) {
    capnp_ptr_t node;
    if (capnp_list_get_struct(&d->nodes_list, i, &node) != CAPNP_OK)
      continue;
    if (capnp_get_u64(&node, 0, 0) != id)
      continue;
    *kind = capnp_get_u16(&node, 12, 0xffff);
    {
      free_read_t fr;
      free_read_begin(d, &fr);
      *name = node_text(&node, 0);
      free_read_end(d, &fr);
    }
    return 1;
  }
  return 0;
}

static int is_ph(const capnp_dyn_t *d, uint64_t id) {
  struct capnp_load_st *ld = load_ids(d);
  walk_ix_t *ix = walk_ix_for(d);
  uint32_t i;
  if (!ld)
    return 0;
  if (ix && !ix->ph_off && (ix->nph || ld->nph >= IX_MIN)) {
    if (ld->nph < ix->nph) {
      id_map_free(&ix->ph);
      ix->nph = 0;
    }
    for (; ix->nph < ld->nph; ix->nph++) {
      if (id_map_put(&ix->ph, ld->ph[ix->nph], 1))
        break;
    }
    if (ix->nph == ld->nph)
      return id_map_get(&ix->ph, id) != NULL;
    id_map_free(&ix->ph);
    ix->ph_off = 1;
  }
  for (i = 0; i < ld->nph; i++)
    if (ld->ph[i] == id)
      return 1;
  return 0;
}

static void add_ph(capnp_dyn_t *d, uint64_t id) {
  struct capnp_load_st *ld = load_ids(d);
  uint64_t *p;
  if (!ld || is_ph(d, id))
    return;
  if (ld->nph == ld->phcap) {
    uint32_t ncap = ld->phcap ? ld->phcap * 2u : 4u;
    p = (uint64_t *)realloc(ld->ph, (size_t)ncap * sizeof(*p));
    if (!p) {
      load_oom = 1;
      return;
    }
    ld->ph = p;
    ld->phcap = ncap;
  }
  ld->ph[ld->nph++] = id;
}

/* SchemaLoader::get after a node failed to load. kj::hex prints the id
 * with no leading zeros. */
static void note_unloaded(capnp_dyn_t *d, const char *name, uint64_t id) {
  char hex[17];
  char msg[96];
  uint64_t v = id;
  int i, start;
  for (i = 15; i >= 0; i--) {
    hex[i] = "0123456789abcdef"[v & 0xfu];
    v >>= 4;
  }
  hex[16] = 0;
  start = 0;
  while (start < 15 && hex[start] == '0')
    start++;
  snprintf(msg, sizeof(msg),
           "no schema node loaded for id; kj::hex(id) = %s", hex + start);
  note_reject(d, name, id, msg);
}

static int commit_struct(capnp_dyn_t *d, dyn_struct_t *st) {
  dyn_struct_t *sc;
  uint16_t kind = 0;
  const char *nm = "";
  if (!(st->is_group && st->scope_id != 0))
    return 0;
  sc = find_struct_id(d, st->scope_id);
  if (sc) {
    require_struct_size(d, st->scope_id, st->dwords, st->pwords);
    return 0;
  }
  if (prior_decl(d, st->scope_id, &kind, &nm) && kind != ND_STRUCT) {
    /* The scope is already loaded as some other kind. The node load
     * fails the expectedKind check and the group stays unloaded. */
    char msg[384];
    snprintf(msg, sizeof(msg),
             "expected node.which() == expectedKind [%u == %u]; "
             "expected a different kind of node for this ID; id = %llu; "
             "(uint)expectedKind = %u; (uint)node.which() = %u; "
             "node.getDisplayName() = %s",
             (unsigned)kind, (unsigned)ND_STRUCT,
             (unsigned long long)st->scope_id, (unsigned)ND_STRUCT,
             (unsigned)kind, nm && nm[0] ? nm : "");
    note_reject(d, st->name, st->id, msg);
    return 1;
  }
  require_struct_size(d, st->scope_id, st->dwords, st->pwords);
  add_ph(d, st->scope_id);
  return 0;
}

static int finish_load(capnp_dyn_t *d, dyn_struct_t *st) {
  int cr = commit_struct(d, st);
  if (cr > 0) drop_last_struct(d);
  return cr < 0 ? CAPNP_ERR_ALLOC : CAPNP_OK;
}

static dyn_gscope_t *find_gscope(const capnp_dyn_t *d, uint64_t group_id) {
  walk_ix_t *ix = walk_ix_for(d);
  dyn_gscope_t *g;
  if (!d)
    return NULL;
  if (ix && !ix->gs_off && !ix->gs_on) {
    uint32_t k = 0;
    for (g = d->gscopes; g && k < IX_MIN; g = g->next)
      k++;
    ix->gs_on = k == IX_MIN;
  }
  if (ix && !ix->gs_off && ix->gs_on) {
    uint64_t *v;
    for (g = d->gscopes; g && g != ix->gs_head; g = g->next) {
      if (id_map_put(&ix->gs, g->group_id, (uint64_t)(uintptr_t)g))
        break;
    }
    if (g == ix->gs_head) {
      ix->gs_head = d->gscopes;
      v = id_map_get(&ix->gs, group_id);
      return v ? (dyn_gscope_t *)(uintptr_t)*v : NULL;
    }
    id_map_free(&ix->gs);
    ix->gs_off = 1;
  }
  for (g = d->gscopes; g; g = g->next)
    if (g->group_id == group_id)
      return g;
  return NULL;
}

/* A struct may reference a group only when that group is scoped to it.
 * A node that has not loaded yet is checked when it does. */
static int group_ref_ok(const capnp_dyn_t *d, uint64_t group_id,
                        uint64_t parent_id) {
  dyn_gscope_t *b;
  dyn_struct_t *st;
  if (parent_id == 0 || group_id == parent_id)
    return 0;
  b = find_gscope(d, group_id);
  if (b && b->parent_id != parent_id)
    return 0;
  if (find_enum_id((capnp_dyn_t *)d, group_id))
    return 0;
  st = find_struct_id(d, group_id);
  if (st && !(st->is_group && st->scope_id == parent_id))
    return 0;
  return 1;
}

static int group_node_consistent(const capnp_dyn_t *d, const capnp_ptr_t *node) {
  uint64_t id = capnp_get_u64(node, 0, 0);
  dyn_gscope_t *b = find_gscope(d, id);
  if (!b)
    return 1;
  if (capnp_get_u16(node, 12, 0xffff) != ND_STRUCT)
    return 0;
  return capnp_get_bool(node, 224, 0) &&
         capnp_get_u64(node, 16, 0) == b->parent_id;
}

static int record_gscope(capnp_dyn_t *d, uint64_t group_id, uint64_t parent_id) {
  dyn_gscope_t *g;
  if (find_gscope(d, group_id))
    return 0;
  g = (dyn_gscope_t *)malloc(sizeof(*g));
  if (!g)
    return -1;
  g->group_id = group_id;
  g->parent_id = parent_id;
  g->next = d->gscopes;
  d->gscopes = g;
  return 0;
}

static void free_u64s(void *p) { free(*(uint64_t **)p); }

static void note_group_ref(capnp_dyn_t *d, const dyn_struct_t *st,
                           uint64_t group_id) {
  char msg[384];
  snprintf(msg, sizeof(msg),
           "no schema node loaded; expected "
           "loader.isGroupReferenceValid(groupId, nodeId); group "
           "field's type is not a group scoped to this struct; "
           "groupId = %llu",
           (unsigned long long)group_id);
  note_reject(d, st->name, st->id, msg);
}

static int member_name_bad(capnp_dyn_t *d, const capnp_ptr_t *m, char *msg,
                           size_t n);

static int load_struct_node(capnp_dyn_t *d, const capnp_ptr_t *node) {
  dyn_struct_t *st;
  capnp_ptr_t fields, params;
  uint32_t i, n;
  uint64_t *pend __attribute__((cleanup(free_u64s))) = NULL;
  uint32_t np = 0, pc = 0;
  int rc = add_struct(d, &st);
  if (rc)
    return rc;
  st->node_ptr = *node;
  st->id = capnp_get_u64(node, 0, 0);
  st->scope_id = capnp_get_u64(node, 16, 0);
  rc = store_type_names(node, &st->name, &st->short_name);
  if (rc) {
    if (rc > 0)
      note_fault_reject(d, st->name, st->id);
    drop_last_struct(d);
    return rc > 0 ? CAPNP_OK : CAPNP_ERR_ALLOC;
  }
  /* Validator checks this before the struct body. getParameters is a
   * struct list, so a bit list or a struct pointer fails here. */
  if (capnp_get_struct_list(node, 5, &params)) {
    note_fault_reject(d, st->name, st->id);
    drop_last_struct(d);
    return CAPNP_OK;
  }
  if (params.kind == CAPNP_PK_LIST && capnp_list_len(&params) > 0 &&
      !capnp_get_bool(node, 288, 0)) {
    note_reject(d, st->name, st->id,
                "no schema node loaded; expected node.getIsGeneric(); "
                "if parameter list is non-empty, isGeneric must be true");
    drop_last_struct(d);
    return CAPNP_OK;
  }
  st->dwords = capnp_get_u16(node, 14, 0);
  st->pwords = capnp_get_u16(node, 24, 0);
  apply_pending_groups(d, st);
  st->disc_count = capnp_get_u16(node, 30, 0);
  st->disc_byte = (uint32_t)(capnp_get_u32(node, 32, 0) * 2u);
  st->is_group = capnp_get_bool(node, 224, 0);
  {
    free_read_t fr;
    free_read_begin(d, &fr);
    rc = struct_annotations(d, node, st);
    free_read_end(d, &fr);
    if (rc)
      return CAPNP_ERR_ALLOC;
  }

  if (params.kind == CAPNP_PK_LIST) {
    uint32_t np = capnp_list_len(&params);
    if (np > 0) {
      st->params = (char **)calloc(np, sizeof(*st->params));
      if (!st->params)
        return CAPNP_ERR_ALLOC;
      st->nparams = np;
      for (i = 0; i < np; i++) {
        capnp_ptr_t p;
        const char *pname;
        if (capnp_list_get_struct(&params, i, &p) != CAPNP_OK)
          continue;
        if (kept_text(&p, 0, &pname)) {
          note_fault_reject(d, st->name, st->id);
          drop_last_struct(d);
          return CAPNP_OK;
        }
        st->params[i] = name_dup(pname);
        if (!st->params[i])
          return CAPNP_ERR_ALLOC;
      }
    }
  }

  if (capnp_get_struct_list(node, 3, &fields)) {
    note_fault_reject(d, st->name, st->id);
    drop_last_struct(d);
    return CAPNP_OK;
  }
  n = fields.kind == CAPNP_PK_LIST ? capnp_list_len(&fields) : 0;
  if (st->disc_count > 0) {
    /* (discriminantOffset + 1) * 16. The product is 64-bit so a large
     * offset cannot wrap into the data section. */
    uint64_t disc_off = capnp_get_u32(node, 32, 0);
    unsigned data_bits = (unsigned)st->dwords * 64u;
    char msg[384];
    msg[0] = 0;
    if (st->disc_count == 1)
      snprintf(msg, sizeof(msg),
               "no schema node loaded; expected "
               "structNode.getDiscriminantCount() != 1 [1 != 1]; union must "
               "have at least two members");
    else if (st->disc_count > n)
      snprintf(msg, sizeof(msg),
               "no schema node loaded; expected "
               "structNode.getDiscriminantCount() <= fields.size() [%u <= "
               "%u]; struct can't have more union fields than total fields",
               (unsigned)st->disc_count, (unsigned)n);
    else if ((disc_off + 1u) * 16u > data_bits)
      snprintf(msg, sizeof(msg),
               "no schema node loaded; expected "
               "(static_cast<uint64_t>(structNode.getDiscriminantOffset()) + "
               "1) * 16 <= dataSizeInBits [%llu <= %u]; union discriminant "
               "is out-of-bounds",
               (unsigned long long)((disc_off + 1u) * 16u), data_bits);
    if (msg[0]) {
      note_reject(d, st->name, st->id, msg);
      drop_last_struct(d);
      return CAPNP_OK;
    }
  }
  if (fields.kind != CAPNP_PK_LIST) {
    if (st->is_group && st->scope_id == 0) {
      note_reject(d, st->name, st->id,
                  "no schema node loaded; expected scopeId != 0 [0 != 0]; "
                  "group node missing scopeId");
      drop_last_struct(d);
      return CAPNP_OK;
    }
    return finish_load(d, st);
  }
  {
    uint8_t *saw = NULL;
    uint8_t *saw_disc = NULL;
    name_set_t names __attribute__((cleanup(name_set_free))) = {NULL, 0};
    uint32_t next_ord = 0;
    uint32_t non_disc = st->disc_count;
    if (n > 0) {
      saw = (uint8_t *)calloc((size_t)n, 1);
      if (!saw)
        return CAPNP_ERR_ALLOC;
    }
    if (st->disc_count > 0) {
      saw_disc = (uint8_t *)calloc((size_t)st->disc_count, 1);
      if (!saw_disc) {
        free(saw);
        return CAPNP_ERR_ALLOC;
      }
    }
    if (name_set_init(&names, n)) {
      free(saw);
      free(saw_disc);
      return CAPNP_ERR_ALLOC;
    }
    for (i = 0; i < n; i++) {
      capnp_ptr_t f, typ;
      dyn_field_t *df;
      uint16_t fwhich;
      const char *fname;
      if (capnp_list_get_struct(&fields, i, &f) != CAPNP_OK) {
        note_fault_reject(d, st->name, st->id);
        free(saw);
        free(saw_disc);
        drop_last_struct(d);
        return CAPNP_OK;
      }
      /* validateMemberName, then codeOrder, then the slot span. */
      {
        char msg[384];
        if (member_name_bad(d, &f, msg, sizeof(msg))) {
          note_reject(d, st->name, st->id, msg);
          free(saw);
          free(saw_disc);
          drop_last_struct(d);
          return CAPNP_OK;
        }
      }
      if (kept_text(&f, 0, &fname)) {
        note_fault_reject(d, st->name, st->id);
        free(saw);
        free(saw_disc);
        drop_last_struct(d);
        return CAPNP_OK;
      }
      if (name_set_seen(&names, fname)) {
        char msg[384];
        snprintf(msg, sizeof(msg),
                 "no schema node loaded; duplicate name; name = %s", fname);
        note_reject(d, st->name, st->id, msg);
        free(saw);
        free(saw_disc);
        drop_last_struct(d);
        return CAPNP_OK;
      }
      if (add_field(st, &df)) {
        free(saw);
        free(saw_disc);
        return CAPNP_ERR_ALLOC;
      }
      df->name = name_dup(fname ? fname : "");
      df->json_name = df->name ? name_dup(df->name) : NULL;
      df->disc_name = df->name ? name_dup(df->name) : NULL;
      df->flatten_prefix = name_dup("");
      if (!df->name || !df->json_name || !df->disc_name || !df->flatten_prefix) {
        free(saw);
        free(saw_disc);
        return CAPNP_ERR_ALLOC;
      }
      df->code_order = capnp_get_u16(&f, 0, 0);
      if ((uint32_t)df->code_order >= n || saw[df->code_order]) {
        note_reject(d, st->name, st->id,
                    "no schema node loaded; expected field.getCodeOrder() < "
                    "sawCodeOrder.size() && "
                    "!sawCodeOrder[field.getCodeOrder()]; invalid codeOrder");
        free(saw);
        free(saw_disc);
        drop_last_struct(d);
        return CAPNP_OK;
      }
      saw[df->code_order] = 1;
      {
        uint16_t owhich = capnp_get_u16(&f, 10, 0);
        if (owhich == 1) {
          uint16_t expl = capnp_get_u16(&f, 12, 0);
          if ((uint32_t)expl < next_ord) {
            char msg[384];
            snprintf(msg, sizeof(msg),
                     "no schema node loaded; expected ordinal.getExplicit() "
                     ">= nextOrdinal [%u >= %u]; fields were not ordered by "
                     "ordinal",
                     (unsigned)expl, (unsigned)next_ord);
            note_reject(d, st->name, st->id, msg);
            free(saw);
            free(saw_disc);
            drop_last_struct(d);
            return CAPNP_OK;
          }
          next_ord = (uint32_t)expl + 1u;
        }
      }
      df->disc = (uint16_t)(capnp_get_u16(&f, 2, 0) ^ 0xffffu);
      if (df->disc != 0xffffu &&
          ((uint32_t)df->disc >= st->disc_count ||
           (saw_disc && saw_disc[df->disc]))) {
        note_reject(d, st->name, st->id,
                    "no schema node loaded; expected "
                    "field.getDiscriminantValue() < "
                    "sawDiscriminantValue.size() && "
                    "!sawDiscriminantValue[field.getDiscriminantValue()]; "
                    "invalid discriminantValue");
        free(saw);
        free(saw_disc);
        drop_last_struct(d);
        return CAPNP_OK;
      }
      if (df->disc != 0xffffu && saw_disc)
        saw_disc[df->disc] = 1;
      if (df->disc == 0xffffu) {
        if (non_disc >= n) {
          char msg[384];
          snprintf(msg, sizeof(msg),
                   "no schema node loaded; expected nonDiscriminantPos < "
                   "fields.size() [%u < %u]; discriminantCount did not match "
                   "fields",
                   (unsigned)non_disc, (unsigned)n);
          note_reject(d, st->name, st->id, msg);
          free(saw);
          free(saw_disc);
          drop_last_struct(d);
          return CAPNP_OK;
        }
        non_disc++;
      }
      fwhich = capnp_get_u16(&f, 8, 0);
      {
        free_read_t fr;
        int ar;
        free_read_begin(d, &fr);
        ar = field_annotations(d, &f, df);
        free_read_end(d, &fr);
        if (ar) {
          free(saw);
          free(saw_disc);
          return CAPNP_ERR_ALLOC;
        }
      }
      if (fwhich == 1) {
        uint16_t kind = 0;
        const char *nm = "";
        df->is_group = 1;
        df->group_id = capnp_get_u64(&f, 16, 0);
        if (prior_decl(d, df->group_id, &kind, &nm) && kind != ND_STRUCT) {
          /* The field's group id has some other kind, so this node stays
           * unloaded. A prior reference keeps the empty placeholder. */
          free(saw);
          free(saw_disc);
          if (ref_has(d, st->id)) {
            note_group_ref(d, st, df->group_id);
            release_fields(st);
            st->disc_count = 0;
            st->dwords = 0;
            st->pwords = 0;
            return CAPNP_OK;
          }
          note_unloaded(d, st->name, st->id);
          note_group_ref(d, st, df->group_id);
          drop_last_struct(d);
          return CAPNP_OK;
        }
        if (!group_ref_ok(d, df->group_id, st->id)) {
          note_group_ref(d, st, df->group_id);
          free(saw);
          free(saw_disc);
          drop_last_struct(d);
          return CAPNP_OK;
        }
        if (np == pc) {
          uint32_t ncap = pc ? pc * 2u : 4u;
          uint64_t *npnd =
              (uint64_t *)realloc(pend, (size_t)ncap * sizeof(*npnd));
          if (!npnd) {
            free(saw);
            free(saw_disc);
            return CAPNP_ERR_ALLOC;
          }
          pend = npnd;
          pc = ncap;
        }
        pend[np++] = df->group_id;
        continue;
      }
      df->offset = capnp_get_u32(&f, 4, 0);
      df->no_type = fwhich > 1;
      if (fwhich == 0) {
        capnp_ptr_t val;
        uint16_t tw = 0, vw = 0;
        if (capnp_get_struct_ptr(&f, 2, &typ) != CAPNP_OK ||
            capnp_get_struct_ptr(&f, 3, &val) != CAPNP_OK) {
          note_fault_reject(d, st->name, st->id);
          free(saw);
          free(saw_disc);
          drop_last_struct(d);
          return CAPNP_OK;
        }
        if (typ.kind == CAPNP_PK_STRUCT)
          tw = capnp_get_u16(&typ, 0, 0);
        if (tw <= TY_ANY) {
          if (val.kind == CAPNP_PK_STRUCT)
            vw = capnp_get_u16(&val, 0, 0);
          if (vw != tw) {
            char msg[384];
            snprintf(msg, sizeof(msg),
                     "no schema node loaded; expected value.which() == "
                     "expectedValueType [%u == %u]; Value did not match "
                     "type.; (uint)value.which() = %u; "
                     "(uint)expectedValueType = %u",
                     (unsigned)vw, (unsigned)tw, (unsigned)vw, (unsigned)tw);
            note_reject(d, st->name, st->id, msg);
            free(saw);
            free(saw_disc);
            drop_last_struct(d);
            return CAPNP_OK;
          }
        }
        if (slot_offset_oob(st, &typ, df->offset)) {
          char msg[384];
          snprintf(msg, sizeof(msg),
                   "no schema node loaded; expected fieldBits * (offset + 1) <= "
                   "dataSizeInBits && fieldIsPointer * (offset + 1) <= "
                   "pointerCount; field offset out-of-bounds; offset = %u; "
                   "dataSizeInBits = %u; pointerCount = %u",
                   (unsigned)df->offset, (unsigned)st->dwords * 64u,
                   (unsigned)st->pwords);
          note_reject(d, st->name, st->id, msg);
          free(saw);
          free(saw_disc);
          drop_last_struct(d);
          return CAPNP_OK;
        }
        if (typ.kind == CAPNP_PK_STRUCT) {
          df->type_proto = typ;
          df->has_type_proto = 1;
        }
        load_default(&val, df, schema_deep(d));
        /* A Text or Data tw passed the check above, so the default's
         * tag is tw too. */
        if (df->has_type_proto && df->has_def_val &&
            (tw == TY_TEXT || tw == TY_DATA)) {
          free_read_t fr;
          int brc;
          free_read_begin(d, &fr);
          brc = blob_fault(d, &df->def_val, 0, tw == TY_DATA, &df->get_err);
          free_read_end(d, &fr);
          if (brc) {
            free(saw);
            free(saw_disc);
            return CAPNP_ERR_ALLOC;
          }
        }
      }
    }
    free(saw);
    free(saw_disc);
  }
  if (st->is_group && st->scope_id == 0) {
    note_reject(d, st->name, st->id,
                "no schema node loaded; expected scopeId != 0 [0 != 0]; "
                "group node missing scopeId");
    drop_last_struct(d);
    return CAPNP_OK;
  }
  {
    uint64_t parent = st->id;
    uint32_t nbefore = d->nstructs;
    int fr = finish_load(d, st);
    uint32_t gi;
    if (fr != CAPNP_OK || d->nstructs != nbefore)
      return fr;
    for (gi = 0; gi < np; gi++) {
      if (record_gscope(d, pend[gi], parent))
        return CAPNP_ERR_ALLOC;
    }
    return CAPNP_OK;
  }
}

static void free_enum_vals(dyn_enum_t *en);

/* Grows en->vals to n zeroed entries and names to n slots. The names of
 * the values read so far move to the new set. */
static int grow_enum_vals(dyn_enum_t *en, uint32_t n, name_set_t *names) {
  name_set_t big = {NULL, 0};
  dyn_enum_val_t *p;
  uint32_t j;
  if (name_set_init(&big, n))
    return -1;
  p = (dyn_enum_val_t *)calloc(n, sizeof(*p));
  if (!p) {
    name_set_free(&big);
    return -1;
  }
  memcpy(p, en->vals, (size_t)en->nvals * sizeof(*p));
  free(en->vals);
  en->vals = p;
  for (j = 0; j < en->nvals; j++)
    name_set_seen(&big, p[j].name);
  en->nvals = n;
  name_set_free(names);
  *names = big;
  return 0;
}

static int load_enum_node(capnp_dyn_t *d, const capnp_ptr_t *node) {
  dyn_enum_t *en;
  capnp_ptr_t enumerants, params;
  uint32_t i, n;
  int rc;
  if (d->nenums == d->ecap) {
    uint32_t ncap = d->ecap ? d->ecap * 2u : 8u;
    dyn_enum_t *p =
        (dyn_enum_t *)realloc(d->enums, (size_t)ncap * sizeof(*p));
    if (!p)
      return CAPNP_ERR_ALLOC;
    d->enums = p;
    d->ecap = ncap;
  }
  en = &d->enums[d->nenums++];
  memset(en, 0, sizeof(*en));
  en->node_ptr = *node;
  en->id = capnp_get_u64(node, 0, 0);
  en->scope_id = capnp_get_u64(node, 16, 0);
  rc = store_type_names(node, &en->name, &en->short_name);
  if (rc) {
    if (rc > 0)
      note_fault_reject(d, en->name, en->id);
    free(en->name);
    free(en->short_name);
    en->name = NULL;
    en->short_name = NULL;
    pop_enum(d);
    return rc > 0 ? CAPNP_OK : CAPNP_ERR_ALLOC;
  }
  if (capnp_get_struct_list(node, 5, &params)) {
    note_fault_reject(d, en->name, en->id);
    free(en->name);
    free(en->short_name);
    en->name = NULL;
    en->short_name = NULL;
    pop_enum(d);
    return CAPNP_OK;
  }
  if (params.kind == CAPNP_PK_LIST && capnp_list_len(&params) > 0 &&
      !capnp_get_bool(node, 288, 0)) {
    note_reject(d, en->name, en->id,
                "no schema node loaded; expected node.getIsGeneric(); "
                "if parameter list is non-empty, isGeneric must be true");
    free(en->name);
    free(en->short_name);
    en->name = NULL;
    en->short_name = NULL;
    pop_enum(d);
    return CAPNP_OK;
  }
  if (capnp_get_struct_list(node, 3, &enumerants)) {
    note_fault_reject(d, en->name, en->id);
    free(en->name);
    free(en->short_name);
    en->name = NULL;
    en->short_name = NULL;
    pop_enum(d);
    return CAPNP_OK;
  }
  if (enumerants.kind != CAPNP_PK_LIST)
    return CAPNP_OK;
  n = capnp_list_len(&enumerants);
  if (n > 0) {
    /* SchemaLoader sizes only sawCodeOrder by the count. 2 zero-size
     * enumerants share the empty name and fail, so the value table and
     * the name set grow to the count after the first 2 pass. */
    uint32_t cap = n < 2u ? n : 2u;
    uint8_t *saw = (uint8_t *)calloc((size_t)n, 1);
    name_set_t names __attribute__((cleanup(name_set_free))) = {NULL, 0};
    en->vals = (dyn_enum_val_t *)calloc(cap, sizeof(dyn_enum_val_t));
    if (!en->vals || !saw || name_set_init(&names, cap)) {
      free(en->vals);
      en->vals = NULL;
      free(saw);
      return CAPNP_ERR_ALLOC;
    }
    en->nvals = cap;
    for (i = 0; i < n; i++) {
      capnp_ptr_t ev;
      uint16_t co;
      const char *ename;
      if (i == en->nvals && grow_enum_vals(en, n, &names)) {
        free(saw);
        return CAPNP_ERR_ALLOC;
      }
      if (capnp_list_get_struct(&enumerants, i, &ev) != CAPNP_OK) {
        note_fault_reject(d, en->name, en->id);
        free(saw);
        free_enum_vals(en);
        free(en->name);
        free(en->short_name);
        en->name = NULL;
        en->short_name = NULL;
        pop_enum(d);
        return CAPNP_OK;
      }
      {
        char msg[384];
        if (member_name_bad(d, &ev, msg, sizeof(msg))) {
          note_reject(d, en->name, en->id, msg);
          free(saw);
          free_enum_vals(en);
          free(en->name);
          free(en->short_name);
          en->name = NULL;
          en->short_name = NULL;
          pop_enum(d);
          return CAPNP_OK;
        }
      }
      if (kept_text(&ev, 0, &ename)) {
        note_fault_reject(d, en->name, en->id);
        free(saw);
        free_enum_vals(en);
        free(en->name);
        free(en->short_name);
        en->name = NULL;
        en->short_name = NULL;
        pop_enum(d);
        return CAPNP_OK;
      }
      if (name_set_seen(&names, ename)) {
        char msg[384];
        snprintf(msg, sizeof(msg),
                 "no schema node loaded; duplicate name; name = %s",
                 ename);
        note_reject(d, en->name, en->id, msg);
        free(saw);
        free_enum_vals(en);
        free(en->name);
        free(en->short_name);
        en->name = NULL;
        en->short_name = NULL;
        pop_enum(d);
        return CAPNP_OK;
      }
      co = capnp_get_u16(&ev, 0, 0);
      if ((uint32_t)co >= n || saw[co]) {
        char msg[384];
        snprintf(msg, sizeof(msg),
                 "no schema node loaded; expected enumerant.getCodeOrder() < "
                 "enumerants.size() && !sawCodeOrder[enumerant.getCodeOrder()]; "
                 "invalid codeOrder; enumerant.getName() = %s",
                 ename);
        note_reject(d, en->name, en->id, msg);
        free(saw);
        free_enum_vals(en);
        free(en->name);
        free(en->short_name);
        en->name = NULL;
        en->short_name = NULL;
        pop_enum(d);
        return CAPNP_OK;
      }
      saw[co] = 1;
      en->vals[i].name = name_dup(ename);
      en->vals[i].json_name =
          en->vals[i].name ? name_dup(en->vals[i].name) : NULL;
      if (!en->vals[i].name || !en->vals[i].json_name) {
        free(saw);
        return CAPNP_ERR_ALLOC;
      }
      en->vals[i].code_order = co;
      {
        free_read_t fr;
        int ar;
        free_read_begin(d, &fr);
        ar = enumerant_annotations(d, &ev, &en->vals[i]);
        free_read_end(d, &fr);
        if (ar) {
          free(saw);
          return CAPNP_ERR_ALLOC;
        }
      }
    }
    free(saw);
  }
  return CAPNP_OK;
}

/* Nodes SchemaLoader has accepted that are not structs or enums.
 * Those live in the struct and enum tables. Placeholders and other
 * kinds are only needed during the walk, then freed. */
typedef struct {
  uint64_t id;
  uint32_t src;
  uint16_t which;
  uint8_t placeholder;
  /* Sorted superclass ids of interface node src, read on the first
   * compare with a later node of this id. */
  uint8_t sup_ok;
  uint32_t nsup;
  uint64_t *sup;
} aux_id_t;

static void aux_sup_reset(aux_id_t *a) {
  free(a->sup);
  a->sup = NULL;
  a->nsup = 0;
  a->sup_ok = 0;
}

typedef struct {
  capnp_dyn_t *d;
  aux_id_t *aux;
  uint32_t naux;
  uint32_t caux;
  int heap_aux;
  uint32_t node_i;
  const capnp_ptr_t *node;
  char *err;
  size_t errn;
  /* 1 once a validation walk of this node read a Type kind that
   * node_deps_bad rejects. */
  int odd_kind;
} schema_walk_t;

static const char k_bounds_tail[] =
    "This usually indicates that the input data was corrupted, used a "
    "different encoding than specified (e.g. packed vs. non-packed), or "
    "was not a Cap'n Proto message to begin with. Note that this error "
    "is NOT due to a schema mismatch; the input is invalid regardless of "
    "schema.";

static int node_named(const capnp_ptr_t *node, const char *want) {
  const char *full, *sh, *disp;
  if (!want || !want[0] || !node)
    return 0;
  name_parts(node, &full, &sh);
  if (strcmp(want, full) == 0 || strcmp(want, sh) == 0)
    return 1;
  disp = node_text(node, 0);
  return disp && strcmp(want, disp) == 0;
}

static int kept_node(const capnp_dyn_t *d, const capnp_ptr_t *node,
                     uint16_t which) {
  const char *full, *sh;
  uint64_t id = capnp_get_u64(node, 0, 0);
  name_parts(node, &full, &sh);
  (void)sh;
  if (which == ND_STRUCT) {
    dyn_struct_t *st = find_struct_id(d, id);
    return st && st->name && strcmp(st->name, full) == 0;
  }
  if (which == ND_ENUM) {
    dyn_enum_t *en = find_enum_id((capnp_dyn_t *)d, id);
    return en && en->name && strcmp(en->name, full) == 0;
  }
  return 0;
}

static void free_enum_vals(dyn_enum_t *en) {
  uint32_t i;
  if (!en || !en->vals)
    return;
  for (i = 0; i < en->nvals; i++) {
    free(en->vals[i].name);
    free(en->vals[i].json_name);
    free(en->vals[i].json_err);
  }
  free(en->vals);
  en->vals = NULL;
  en->nvals = 0;
}

static void drop_last_enum(capnp_dyn_t *d) {
  dyn_enum_t *en;
  if (!d->nenums)
    return;
  pop_enum(d);
  en = &d->enums[d->nenums];
  free_enum_vals(en);
  free(en->name);
  free(en->short_name);
  memset(en, 0, sizeof(*en));
}

static aux_id_t *aux_find(const schema_walk_t *w, uint64_t id) {
  walk_ix_t *ix = walk_ix_for(w->d);
  uint32_t i;
  if (ix && !ix->aux_off && ix->aux_w == w &&
      (ix->naux || w->naux >= IX_MIN)) {
    uint64_t *v;
    for (; ix->naux < w->naux; ix->naux++) {
      if (id_map_put(&ix->aux, w->aux[ix->naux].id, ix->naux))
        break;
    }
    if (ix->naux == w->naux) {
      v = id_map_get(&ix->aux, id);
      return v ? &w->aux[*v] : NULL;
    }
    id_map_free(&ix->aux);
    ix->aux_off = 1;
  }
  for (i = 0; i < w->naux; i++) {
    if (w->aux[i].id == id)
      return &w->aux[i];
  }
  return NULL;
}

/* 0 when the id is new. A matching placeholder is replaced by the real
 * node. Structs and enums are not stored here. */
static int aux_add(schema_walk_t *w, uint64_t id, uint16_t which,
                   uint32_t src, int placeholder) {
  aux_id_t *ex = aux_find(w, id);
  aux_id_t *p;
  uint32_t ncap;
  if (ex) {
    if (ex->which == which && ex->placeholder && !placeholder) {
      aux_sup_reset(ex);
      ex->placeholder = 0;
      ex->src = src;
    }
    return 0;
  }
  if (w->naux == w->caux) {
    ncap = w->caux ? w->caux * 2u : 4u;
    /* The first buffer is the walk's stack array. realloc cannot grow it. */
    if (!w->heap_aux) {
      p = (aux_id_t *)malloc((size_t)ncap * sizeof(*p));
      if (!p)
        return -1;
      memcpy(p, w->aux, (size_t)w->naux * sizeof(*p));
      w->heap_aux = 1;
    } else {
      p = (aux_id_t *)realloc(w->aux, (size_t)ncap * sizeof(*p));
      if (!p)
        return -1;
    }
    w->aux = p;
    w->caux = ncap;
  }
  ex = &w->aux[w->naux++];
  memset(ex, 0, sizeof(*ex));
  ex->id = id;
  ex->which = which;
  ex->src = src;
  ex->placeholder = placeholder ? 1 : 0;
  return 0;
}

/* Kind already recorded for this id, ignoring a struct or enum this
 * call just appended. Aux wins: a placeholder is the loader's record
 * until a same-kind node replaces it. */
/* A node of the same kind is not a kind change, so a struct is not
 * compared with the struct table and an enum is not compared with the
 * enum table. That keeps a long run of structs linear. */
static int prior_kind(const schema_walk_t *w, uint64_t id, uint16_t self,
                      uint16_t *which) {
  aux_id_t *ex = aux_find(w, id);
  if (ex) {
    *which = ex->which;
    return 1;
  }
  if (self != ND_STRUCT && find_struct_id(w->d, id)) {
    *which = ND_STRUCT;
    return 1;
  }
  if (self != ND_ENUM && find_enum_id(w->d, id)) {
    *which = ND_ENUM;
    return 1;
  }
  return 0;
}

static void id_disp(const schema_walk_t *w, uint32_t src, int placeholder,
                    char *buf, size_t n) {
  capnp_ptr_t node;
  const char *nm = "";
  if (src != 0xffffffffu &&
      capnp_list_get_struct(&w->d->nodes_list, src, &node) == CAPNP_OK) {
    free_read_t fr;
    free_read_begin(w->d, &fr);
    nm = node_text(&node, 0);
    free_read_end(w->d, &fr);
  }
  if (placeholder)
    snprintf(buf, n, "(unknown type used by %s)", nm ? nm : "");
  else
    snprintf(buf, n, "%s", nm ? nm : "");
}

/* First request node with this id. Its display name is what
 * validateTypeId prints for a loaded node. */
static uint32_t node_src_for_id(const schema_walk_t *w, uint64_t id) {
  uint32_t i, n = capnp_list_len(&w->d->nodes_list);
  if (node_first(w->d, id, &i))
    return i;
  for (i = 0; i < n; i++) {
    capnp_ptr_t node;
    if (capnp_list_get_struct(&w->d->nodes_list, i, &node) != CAPNP_OK)
      continue;
    if (capnp_get_u64(&node, 0, 0) == id)
      return i;
  }
  return 0xffffffffu;
}

/* Struct table, then enum table, then the walk's aux list. */
static int id_info(const schema_walk_t *w, uint64_t id, uint16_t *which,
                   int *placeholder, uint32_t *src) {
  uint32_t i, last;
  aux_id_t *ex;
  int hit = 0;
  if (struct_rows(w->d, id, &i, &last))
    hit = i != IX_NONE;
  else {
    for (i = 0; i < w->d->nstructs && !hit; i++)
      hit = w->d->structs[i].id == id;
  }
  if (hit) {
    *which = ND_STRUCT;
    *placeholder = 0;
    *src = node_src_for_id(w, id);
    return 1;
  }
  if (enum_rows(w->d, id, &i))
    hit = i != IX_NONE;
  else {
    for (i = 0; i < w->d->nenums && !hit; i++)
      hit = w->d->enums[i].id == id;
  }
  if (hit) {
    *which = ND_ENUM;
    *placeholder = 0;
    *src = node_src_for_id(w, id);
    return 1;
  }
  ex = aux_find(w, id);
  if (!ex)
    return 0;
  *which = ex->which;
  *placeholder = ex->placeholder;
  *src = ex->src;
  return 1;
}

/* schema-loader.c++ validateTypeId. A missing id is accepted and recorded
 * as an empty node of the expected kind. A loaded id of another kind is
 * the expectedKind error. Returns 0, 1 (schema), or -1 (alloc). */
__attribute__((hot, aligned(64))) static int validate_type_id(schema_walk_t *w, uint64_t id, uint16_t expect) {
  uint16_t got = 0;
  int placeholder = 0;
  uint32_t src = 0xffffffffu;
  char disp[200];
  if (!id_info(w, id, &got, &placeholder, &src))
    return aux_add(w, id, expect, w->node_i, 1);
  if (got == expect)
    return 0;
  id_disp(w, src, placeholder, disp, sizeof(disp));
  snprintf(w->err, w->errn,
           "no schema node loaded; expected node.which() == expectedKind "
           "[%u == %u]; expected a different kind of node for this ID; "
           "id = %llu; (uint)expectedKind = %u; (uint)node.which() = %u; "
           "node.getDisplayName() = %s",
           (unsigned)got, (unsigned)expect, (unsigned long long)id,
           (unsigned)expect, (unsigned)got, disp);
  return 1;
}

static int type_is_pointer(uint16_t w) {
  switch (w) {
  case TY_VOID:
  case TY_BOOL:
  case TY_I8:
  case TY_I16:
  case TY_I32:
  case TY_I64:
  case TY_U8:
  case TY_U16:
  case TY_U32:
  case TY_U64:
  case TY_F32:
  case TY_F64:
  case TY_ENUM:
    return 0;
  default:
    return 1;
  }
}

static int validate_brand(schema_walk_t *w, const capnp_ptr_t *brand, int depth);
static void fault_text(schema_walk_t *w);

/* A generated reader returns the schema default when the field is past
 * the struct's data section. Brand, Scope, Binding, and Type defaults
 * are zero, so a short scope's discriminant is bind. */
static uint16_t schema_u16(const capnp_ptr_t *s, uint32_t off) {
  return capnp_get_u16(s, off, 0);
}

static int schema_deep(const capnp_dyn_t *d);

static int walk_tb(schema_walk_t *w, capnp_ptr_t cur, int as_brand, int depth);

/* validate(Type): the type ids it names and the brands on them. The
 * validator reads its unchecked copy, so these reads are not charged.
 * Returns 0, 1 (schema), or -1 (alloc). */
static int validate_type_kind(schema_walk_t *w, capnp_ptr_t typ) {
  free_read_t fr;
  int rc, deep = schema_deep(w->d);
  if (typ.kind != CAPNP_PK_STRUCT)
    return 0;
  if (typ.depth_left < deep)
    typ.depth_left = deep;
  free_read_begin(w->d, &fr);
  rc = walk_tb(w, typ, 0, 0);
  free_read_end(w->d, &fr);
  return rc;
}

static int validate_field_kinds(schema_walk_t *w, const dyn_struct_t *st) {
  uint32_t i;
  int rc;
  for (i = 0; i < st->nfields; i++) {
    if (st->fields[i].is_group || !st->fields[i].has_type_proto)
      continue;
    rc = validate_type_kind(w, st->fields[i].type_proto);
    if (rc)
      return rc;
  }
  return 0;
}


struct brand_sib {
  capnp_ptr_t scopes;
  capnp_ptr_t binds;
  uint32_t si, bi, n, nb;
  int depth;
  int nc_mark;
};

static void free_sibs(struct brand_sib **p) { free(*p); }

/* A bound enum type, for the text of its failed pointer check. brand is
 * 0 for no brand, 1 for a brand with no scope list, 2 for an empty scope
 * list, and 3 for a scope list with members. */
typedef struct {
  uint64_t id;
  int brand;
} bound_enum_t;

static void free_bound(bound_enum_t **p) { free(*p); }

/* The 1.6.1 text, which prints the bound type as a Type struct. A brand
 * with scopes is not printed. */
static void nonptr_text(schema_walk_t *w, uint16_t tw, const bound_enum_t *e) {
  static const char *const prim[] = {"void",   "bool",    "int8",    "int16",
                                     "int32",  "int64",   "uint8",   "uint16",
                                     "uint32", "uint64",  "float32", "float64"};
  static const char *const brand[] = {"", ", brand = ()",
                                      ", brand = (scopes = [])"};
  static const char pre[] = "no schema node loaded; expected isPointer; "
                            "generic type parameter must be a pointer type";
  if (tw < sizeof(prim) / sizeof(prim[0]))
    snprintf(w->err, w->errn, "%s; type = (%s = void)", pre, prim[tw]);
  else if (e && e->brand < 3)
    snprintf(w->err, w->errn, "%s; type = (enum = (typeId = %llu%s))", pre,
             (unsigned long long)e->id, brand[e->brand]);
  else
    snprintf(w->err, w->errn, "%s", pre);
}

static int brand_flush(schema_walk_t *w, uint16_t *checks, int *nc, int mark,
                       const bound_enum_t *enums, int *ne) {
  while (*nc > mark) {
    uint16_t tw = checks[--(*nc)];
    const bound_enum_t *e = NULL;
    if (tw == TY_ENUM)
      e = &enums[--(*ne)];
    if (!type_is_pointer(tw)) {
      nonptr_text(w, tw, e);
      return 1;
    }
  }
  return 0;
}

/* totalSize reads a composite element's pointers at the list nesting.
 * getStructElement stores one less. */
static int walk_list_struct(const capnp_ptr_t *list, uint32_t index,
                            capnp_ptr_t *out) {
  int rc = capnp_list_get_struct(list, index, out);
  if (rc == CAPNP_OK && list && list->esize == CAPNP_SZ_COMPOSITE)
    out->depth_left = list->depth_left;
  return rc;
}

static void free_checks(uint16_t **p) { free(*p); }

/* A pointer path that does not repeat a word nests 1 level per pointer
 * word, so a type or a brand nests at most 1 level for each pointer word
 * of the request. A SchemaLoader over a request read with no nesting
 * limit loads any finite nest. Data and Text bodies add no depth. */
static int schema_deep(const capnp_dyn_t *d) {
  uint64_t n = d->ptr_words;
  if (n < 512u)
    return 512;
  return n > (uint64_t)INT_MAX ? INT_MAX : (int)n;
}

/* One loop for a type and the brand it names. A single nested child
 * replaces the current object; a later sibling is saved and resumed.
 * Both stacks start at 66 entries and grow to schema_deep. Returns 0,
 * 1 (schema), or -1 (alloc). */
static int walk_tb(schema_walk_t *w, capnp_ptr_t cur, int as_brand, int depth) {
  capnp_ptr_t scopes, binds, scope, binding, inner;
  uint32_t si = 0, bi = 0, n = 0, nb = 0;
  int sp = 0, nc = 0, phase = 0, rc, scap = 0, ccap = 66;
  int deep = schema_deep(w->d);
  uint16_t local[66];
  uint16_t *grown __attribute__((cleanup(free_checks))) = NULL;
  uint16_t *checks = local;
  /* Only a brand with a later sibling needs this. A chain does not. */
  struct brand_sib *heap __attribute__((cleanup(free_sibs))) = NULL;
  /* One entry per enum check. bound_at is 1 while the walk reads the
   * brand of the last one, and 2 while it reads that brand's scopes. */
  bound_enum_t elocal[8];
  bound_enum_t *egrown __attribute__((cleanup(free_bound))) = NULL;
  bound_enum_t *enums = elocal;
  int ne = 0, ecap = 8, bound_at = 0;

  if (cur.depth_left < deep)
    cur.depth_left = deep;

  for (;;) {
    if (phase == 9) {
      if (sp == 0)
        return brand_flush(w, checks, &nc, 0, enums, &ne);
      {
        struct brand_sib s = heap[--sp];
        if (brand_flush(w, checks, &nc, s.nc_mark, enums, &ne))
          return 1;
        scopes = s.scopes;
        binds = s.binds;
        si = s.si;
        bi = s.bi;
        n = s.n;
        nb = s.nb;
        depth = s.depth;
        as_brand = 1;
        phase = 3;
      }
      continue;
    }
    if (phase == 0 && !as_brand) {
      uint16_t tw;
      if (cur.kind != CAPNP_PK_STRUCT) {
        phase = 9;
        continue;
      }
      if (depth > deep) {
        capnp_load_set(&w->d->msg, CAPNP_FAULT_DEPTH, 0, 0, 0);
        fault_text(w);
        return 1;
      }
      tw = schema_u16(&cur, 0);
      if (tw > TY_ANY || (tw == TY_ANY && schema_u16(&cur, 8) > 2))
        w->odd_kind = 1;
      if (tw == TY_STRUCT || tw == TY_ENUM || tw == TY_IFACE) {
        uint16_t expect = ND_STRUCT;
        if (tw == TY_ENUM)
          expect = ND_ENUM;
        else if (tw == TY_IFACE)
          expect = ND_IFACE;
        rc = validate_type_id(w, capnp_get_u64(&cur, 8, 0), expect);
        if (rc)
          return rc;
        rc = capnp_getp(&cur, 0, &inner);
        if (rc) {
          fault_text(w);
          return 1;
        }
        if (bound_at == 1) {
          bound_at = 0;
          if (inner.kind == CAPNP_PK_STRUCT) {
            enums[ne - 1].brand = 1;
            bound_at = 2;
          }
        }
        if (inner.kind == CAPNP_PK_NULL) {
          phase = 9;
          continue;
        }
        if (inner.kind != CAPNP_PK_STRUCT) {
          capnp_load_set(&w->d->msg, CAPNP_FAULT_NEED_STRUCT, 0, 0,
                         inner.kind == CAPNP_PK_LIST ? CAPNP_WK_LIST
                                                     : CAPNP_WK_CAP);
          fault_text(w);
          return 1;
        }
        cur = inner;
        as_brand = 1;
        depth++;
        continue;
      }
      if (tw == TY_LIST) {
        rc = capnp_get_struct_ptr(&cur, 0, &inner);
        if (rc) {
          fault_text(w);
          return 1;
        }
        if (inner.kind == CAPNP_PK_STRUCT) {
          cur = inner;
          depth++;
          continue;
        }
      }
      phase = 9;
      continue;
    }
    if (phase == 0) {
      if (cur.kind != CAPNP_PK_STRUCT) {
        phase = 9;
        continue;
      }
      if (depth > deep) {
        capnp_load_set(&w->d->msg, CAPNP_FAULT_DEPTH, 0, 0, 0);
        fault_text(w);
        return 1;
      }
      rc = capnp_get_struct_list(&cur, 0, &scopes);
      if (rc) {
        fault_text(w);
        return 1;
      }
      if (bound_at == 2) {
        bound_at = 0;
        if (scopes.kind == CAPNP_PK_LIST)
          enums[ne - 1].brand = capnp_list_len(&scopes) ? 3 : 2;
      }
      if (scopes.kind != CAPNP_PK_LIST) {
        phase = 9;
        continue;
      }
      n = capnp_list_len(&scopes);
      si = 0;
      phase = 2;
      continue;
    }
    if (phase == 2) {
      if (si >= n) {
        phase = 9;
        continue;
      }
      if (walk_list_struct(&scopes, si, &scope) != CAPNP_OK ||
          scope.kind != CAPNP_PK_STRUCT) {
        fault_text(w);
        return 1;
      }
      /* Copy walks the bind slot even when the scope is not a bind.
       * which() only decides whether the bindings are checked. */
      if (schema_u16(&scope, 8) != 0) {
        capnp_ptr_t slot;
        rc = capnp_getp(&scope, 0, &slot);
        if (rc) {
          fault_text(w);
          return 1;
        }
        si++;
        continue;
      }
      rc = capnp_get_struct_list(&scope, 0, &binds);
      if (rc) {
        fault_text(w);
        return 1;
      }
      if (binds.kind != CAPNP_PK_LIST) {
        si++;
        continue;
      }
      nb = capnp_list_len(&binds);
      bi = 0;
      phase = 3;
      continue;
    }
    {
      int more;
      uint32_t k;
      capnp_ptr_t typ;
      if (bi >= nb) {
        si++;
        phase = 2;
        continue;
      }
      if (walk_list_struct(&binds, bi, &binding) != CAPNP_OK ||
          binding.kind != CAPNP_PK_STRUCT) {
        fault_text(w);
        return 1;
      }
      if (schema_u16(&binding, 0) != 1) {
        bi++;
        continue;
      }
      rc = capnp_getp(&binding, 0, &typ);
      if (rc) {
        fault_text(w);
        return 1;
      }
      if (typ.kind == CAPNP_PK_NULL) {
        bi++;
        continue;
      }
      if (typ.kind != CAPNP_PK_STRUCT) {
        capnp_load_set(&w->d->msg, CAPNP_FAULT_NEED_STRUCT, 0, 0,
                       typ.kind == CAPNP_PK_LIST ? CAPNP_WK_LIST : CAPNP_WK_CAP);
        fault_text(w);
        return 1;
      }
      more = 0;
      for (k = bi + 1; k < nb; k++) {
        capnp_ptr_t later;
        if (walk_list_struct(&binds, k, &later) != CAPNP_OK ||
            later.kind != CAPNP_PK_STRUCT || schema_u16(&later, 0) == 1) {
          more = 1;
          break;
        }
      }
      if (!more && si + 1 < n)
        more = 1;
      if (nc >= deep || (more && sp >= deep)) {
        capnp_load_set(&w->d->msg, CAPNP_FAULT_DEPTH, 0, 0, 0);
        fault_text(w);
        return 1;
      }
      if (nc == ccap) {
        int ncap = ccap > deep / 2 ? deep : ccap * 2;
        uint16_t *nk = (uint16_t *)realloc(grown, (size_t)ncap * sizeof(*nk));
        if (!nk)
          return -1;
        if (!grown)
          memcpy(nk, local, sizeof(local));
        grown = nk;
        checks = nk;
        ccap = ncap;
      }
      if (more) {
        struct brand_sib *s;
        if (sp == scap) {
          int ncap = !scap ? 66 : (scap > deep / 2 ? deep : scap * 2);
          struct brand_sib *nh =
              (struct brand_sib *)realloc(heap, (size_t)ncap * sizeof(*nh));
          if (!nh)
            return -1;
          heap = nh;
          scap = ncap;
        }
        s = &heap[sp++];
        s->scopes = scopes;
        s->binds = binds;
        s->si = si;
        s->bi = bi + 1;
        s->n = n;
        s->nb = nb;
        s->depth = depth;
        s->nc_mark = nc;
      }
      checks[nc] = schema_u16(&typ, 0);
      if (checks[nc] == TY_ENUM) {
        if (ne == ecap) {
          bound_enum_t *ng = (bound_enum_t *)realloc(
              egrown, (size_t)ecap * 2u * sizeof(*ng));
          if (!ng)
            return -1;
          if (!egrown)
            memcpy(ng, elocal, sizeof(elocal));
          egrown = ng;
          enums = ng;
          ecap *= 2;
        }
        enums[ne].id = capnp_get_u64(&typ, 8, 0);
        enums[ne].brand = 0;
        ne++;
        bound_at = 1;
      }
      nc++;
      cur = typ;
      as_brand = 0;
      depth++;
      phase = 0;
    }
  }
}

/* Brand.scopes and a bind list are struct lists. A failed read is the
 * same failure load() throws; it is not an empty brand. */
__attribute__((hot)) static int validate_brand(schema_walk_t *w, const capnp_ptr_t *brand, int depth) {
  if (!brand || brand->kind != CAPNP_PK_STRUCT)
    return 0;
  return walk_tb(w, *brand, 1, depth);
}

/* validate(method.getParamBrand()) and the result brand, read from the
 * validator's unchecked copy. */
static int method_brand_bad(schema_walk_t *w, const capnp_ptr_t *m,
                            uint16_t idx) {
  free_read_t fr;
  capnp_ptr_t br;
  int rc;
  free_read_begin(w->d, &fr);
  rc = capnp_getp(m, idx, &br);
  if (rc != CAPNP_OK) {
    fault_text(w);
    rc = 1;
  } else if (br.kind == CAPNP_PK_NULL) {
    rc = 0;
  } else if (br.kind != CAPNP_PK_STRUCT) {
    capnp_load_set(&w->d->msg, CAPNP_FAULT_NEED_STRUCT, 0, 0,
                   br.kind == CAPNP_PK_LIST ? CAPNP_WK_LIST : CAPNP_WK_CAP);
    fault_text(w);
    rc = 1;
  } else {
    rc = validate_brand(w, &br, 0);
  }
  free_read_end(w->d, &fr);
  return rc;
}

typedef struct {
  capnp_ptr_t *v;
  uint32_t n, cap;
  int deep;
} dep_stack_t;

static int dep_push(dep_stack_t *s, const capnp_ptr_t *p) {
  if (p->kind != CAPNP_PK_STRUCT)
    return 0;
  if (s->n == s->cap) {
    uint32_t ncap = s->cap ? s->cap * 2u : 16u;
    capnp_ptr_t *nv;
    if (ncap < s->cap)
      return -1;
    nv = (capnp_ptr_t *)realloc(s->v, (size_t)ncap * sizeof(*nv));
    if (!nv)
      return -1;
    s->v = nv;
    s->cap = ncap;
  }
  s->v[s->n] = *p;
  if (s->v[s->n].depth_left < s->deep)
    s->v[s->n].depth_left = s->deep;
  s->n++;
  return 0;
}

/* Elements of a list with no pointer section name no type. */
static uint32_t dep_list_len(const capnp_ptr_t *list) {
  if (list->kind != CAPNP_PK_LIST ||
      (list->esize != CAPNP_SZ_COMPOSITE && list->esize != CAPNP_SZ_PTR))
    return 0;
  return capnp_list_len(list);
}

/* The bound types of a brand. An inherit scope and an unbound binding
 * name no type. */
static int dep_push_brand(dep_stack_t *s, const capnp_ptr_t *brand) {
  capnp_ptr_t scopes, scope, binds, bnd, typ;
  uint32_t i, j, n, nb;
  if (brand->kind != CAPNP_PK_STRUCT)
    return 0;
  if (capnp_getp(brand, 0, &scopes) != CAPNP_OK)
    return 0;
  n = dep_list_len(&scopes);
  for (i = 0; i < n; i++) {
    if (walk_list_struct(&scopes, i, &scope) != CAPNP_OK ||
        scope.kind != CAPNP_PK_STRUCT || schema_u16(&scope, 8) != 0)
      continue;
    if (capnp_getp(&scope, 0, &binds) != CAPNP_OK)
      continue;
    nb = dep_list_len(&binds);
    for (j = 0; j < nb; j++) {
      if (walk_list_struct(&binds, j, &bnd) != CAPNP_OK ||
          bnd.kind != CAPNP_PK_STRUCT || schema_u16(&bnd, 0) != 1)
        continue;
      if (capnp_getp(&bnd, 0, &typ) == CAPNP_OK && dep_push(s, &typ))
        return -1;
    }
  }
  return 0;
}

static int dep_push_at(dep_stack_t *s, const capnp_ptr_t *st, uint16_t idx,
                       int brand) {
  capnp_ptr_t p;
  if (st->kind != CAPNP_PK_STRUCT || capnp_getp(st, idx, &p) != CAPNP_OK)
    return 0;
  return brand ? dep_push_brand(s, &p) : dep_push(s, &p);
}

/* makeBrandedDependencies runs on a node that passed validation. It
 * reaches KJ_UNREACHABLE on a Type or an AnyPointer kind that
 * schema.capnp does not name, in a slot or const type, or in a type bound
 * by any brand those types, superclasses, and methods carry. walked is 1
 * when the validation of w->node passed walk_tb over each of those types,
 * so a clear odd_kind means this walk finds nothing. */
static int node_deps_bad(schema_walk_t *w, uint16_t which, int walked) {
  dep_stack_t s;
  free_read_t fr;
  capnp_ptr_t list, el;
  uint32_t i, n;
  int rc = 0;
  if (which != ND_STRUCT && which != ND_CONST && which != ND_IFACE)
    return 0;
  if (walked && !w->odd_kind)
    return 0;
  memset(&s, 0, sizeof(s));
  s.deep = schema_deep(w->d);
  free_read_begin(w->d, &fr);
  if (which == ND_CONST) {
    rc = dep_push_at(&s, w->node, 3, 0);
  } else if (which == ND_STRUCT) {
    if (capnp_getp(w->node, 3, &list) == CAPNP_OK) {
      n = dep_list_len(&list);
      for (i = 0; i < n && !rc; i++) {
        if (walk_list_struct(&list, i, &el) == CAPNP_OK &&
            el.kind == CAPNP_PK_STRUCT && schema_u16(&el, 8) == 0)
          rc = dep_push_at(&s, &el, 2, 0);
      }
    }
  } else {
    if (capnp_getp(w->node, 4, &list) == CAPNP_OK) {
      n = dep_list_len(&list);
      for (i = 0; i < n && !rc; i++) {
        if (walk_list_struct(&list, i, &el) == CAPNP_OK)
          rc = dep_push_at(&s, &el, 0, 1);
      }
    }
    if (!rc && capnp_getp(w->node, 3, &list) == CAPNP_OK) {
      n = dep_list_len(&list);
      for (i = 0; i < n && !rc; i++) {
        if (walk_list_struct(&list, i, &el) != CAPNP_OK)
          continue;
        rc = dep_push_at(&s, &el, 2, 1);
        if (!rc)
          rc = dep_push_at(&s, &el, 3, 1);
      }
    }
  }
  while (!rc && s.n) {
    capnp_ptr_t t = s.v[--s.n];
    uint16_t tw = schema_u16(&t, 0);
    if (tw > TY_ANY || (tw == TY_ANY && schema_u16(&t, 8) > 2)) {
      snprintf(w->err, w->errn,
               "no schema node loaded; Supposedly-unreachable branch "
               "executed.");
      rc = 1;
    } else if (tw == TY_LIST) {
      rc = dep_push_at(&s, &t, 0, 0);
    } else if (tw == TY_STRUCT || tw == TY_ENUM || tw == TY_IFACE) {
      rc = dep_push_at(&s, &t, 0, 1);
    }
  }
  free_read_end(w->d, &fr);
  free(s.v);
  return rc;
}

/* Text of the fault the pointer reader recorded. totalSize's wording
 * wins where it throws before getList. */
__attribute__((hot)) static void fault_text(schema_walk_t *w) {
  capnp_fault_t fault = capnp_load_fault(w->d ? &w->d->msg : NULL);
  const capnp_fault_t *f = &fault;
  const char *list_check = "totalWords";
  switch (f->what) {
  case CAPNP_FAULT_STRUCT_OOB:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected boundsCheck(segment, ptr, "
             "ref->structRef.wordSize()); Message contained out-of-bounds "
             "struct pointer. %s",
             k_bounds_tail);
    break;
  case CAPNP_FAULT_LIST_OOB:
    if (f->k == CAPNP_SZ_COMPOSITE)
      list_check = "wordCount + POINTER_SIZE_IN_WORDS";
    else if (f->k == CAPNP_SZ_PTR)
      list_check = "count * WORDS_PER_POINTER";
    snprintf(w->err, w->errn,
             "no schema node loaded; expected boundsCheck(segment, ptr, %s); "
             "Message contained out-of-bounds list pointer. %s",
             list_check, k_bounds_tail);
    break;
  case CAPNP_FAULT_OVERRUN:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected actualSize <= wordCount "
             "[%llu <= %u]; Struct list pointer's elements overran size. %s",
             (unsigned long long)f->a, (unsigned)f->b, k_bounds_tail);
    break;
  case CAPNP_FAULT_BIT:
    snprintf(w->err, w->errn,
             "no schema node loaded; Found bit list where struct list was "
             "expected; upgrading boolean lists to structs is no longer "
             "supported.");
    break;
  case CAPNP_FAULT_NEED_STRUCT:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected ref->kind() == "
             "WirePointer::STRUCT [%d == 0]; Schema mismatch: Message "
             "contains non-struct pointer where struct pointerwas expected.",
             f->k);
    break;
  case CAPNP_FAULT_NEED_LIST:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected ref->kind() == "
             "WirePointer::LIST [%d == 1]; Schema mismatch: Message contains "
             "non-list pointer where list pointer was expected.",
             f->k);
    break;
  case CAPNP_FAULT_TAG:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected elementTag->kind() == "
             "WirePointer::STRUCT [%d == 0]; Don't know how to handle "
             "non-STRUCT inline composite.",
             f->k);
    break;
  case CAPNP_FAULT_TRAVERSAL:
    snprintf(w->err, w->errn,
             "no schema node loaded; Exceeded message traversal limit.  "
             "See capnp::ReaderOptions.");
    break;
  case CAPNP_FAULT_DEPTH:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected nestingLimit > 0 [0 > 0]; "
             "Message is too deeply-nested.");
    break;
  case CAPNP_FAULT_SEGMENT:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected segment != nullptr "
             "[0 != nullptr]; Message contains far pointer to unknown "
             "segment.");
    break;
  case CAPNP_FAULT_SEGMENT2:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected newSegment != nullptr "
             "[0 != nullptr]; Message contains double-far pointer to "
             "unknown segment.");
    break;
  case CAPNP_FAULT_FAR:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected boundsCheck(segment, ptr, "
             "padWords); Message contains out-of-bounds far pointer. %s",
             k_bounds_tail);
    break;
  case CAPNP_FAULT_CAP:
    snprintf(w->err, w->errn,
             "no schema node loaded; Message contained invalid capability "
             "pointer.");
    break;
  case CAPNP_FAULT_OTHER:
    snprintf(w->err, w->errn, "no schema node loaded; Unknown pointer type.");
    break;
  case CAPNP_FAULT_FAR_TAG:
    snprintf(w->err, w->errn, "no schema node loaded; Unexpected FAR pointer.");
    break;
  case CAPNP_FAULT_FAR_PAD:
    snprintf(w->err, w->errn,
             "no schema node loaded; expected pad->kind() == "
             "WirePointer::FAR [%d == 2]; Second word of double-far pad must "
             "be far pointer.",
             f->k);
    break;
  default:
    snprintf(w->err, w->errn,
             "no schema node loaded; Message contained out-of-bounds "
             "struct pointer. %s",
             k_bounds_tail);
    break;
  }
}

__attribute__((noinline)) static void note_fault_reject(capnp_dyn_t *d,
                                                        const char *name,
                                                        uint64_t id) {
  schema_walk_t walk;
  char msg[512];
  memset(&walk, 0, sizeof(walk));
  walk.d = d;
  walk.err = msg;
  walk.errn = sizeof(msg);
  fault_text(&walk);
  note_reject(d, name, id, msg);
}

static int ann_fault(capnp_dyn_t *d, char **slot) {
  static const char pre[] = "no schema node loaded; ";
  schema_walk_t walk;
  char msg[512];
  const char *text = msg;
  if (*slot)
    return 0;
  memset(&walk, 0, sizeof(walk));
  walk.d = d;
  walk.err = msg;
  walk.errn = sizeof(msg);
  fault_text(&walk);
  if (strncmp(text, pre, sizeof(pre) - 1) == 0)
    text += sizeof(pre) - 1;
  *slot = name_dup(text);
  return *slot ? 0 : -1;
}

__attribute__((aligned(64))) static int validate_iface(schema_walk_t *w) {
  capnp_ptr_t prefix, supers, methods, params, sc, brand;
  uint8_t *saw __attribute__((cleanup(free_u8p))) = NULL;
  name_set_t names __attribute__((cleanup(name_set_free))) = {NULL, 0};
  uint32_t i, n;
  int rc;
  /* Pointers are charged in slot order, the order a copy walks them.
   * Superclass checks still run before method checks. */
  if (capnp_getp(w->node, 0, &prefix) || capnp_getp(w->node, 1, &prefix) ||
      capnp_getp(w->node, 2, &prefix)) {
    fault_text(w);
    return 1;
  }
  rc = capnp_get_struct_list(w->node, 3, &methods);
  if (rc) {
    fault_text(w);
    return 1;
  }
  rc = capnp_get_struct_list(w->node, 4, &supers);
  if (rc) {
    fault_text(w);
    return 1;
  }
  /* Parameters are copied after the superclass list, then checked before
   * any superclass id is recorded. A failing check must not leave a
   * placeholder that a later node would see as a kind change. */
  rc = capnp_get_struct_list(w->node, 5, &params);
  if (rc) {
    fault_text(w);
    return 1;
  }
  if (params.kind == CAPNP_PK_LIST && capnp_list_len(&params) > 0 &&
      !capnp_get_bool(w->node, 288, 0)) {
    snprintf(w->err, w->errn,
             "no schema node loaded; expected node.getIsGeneric(); "
             "if parameter list is non-empty, isGeneric must be true");
    return 1;
  }
  if (supers.kind == CAPNP_PK_LIST) {
    n = capnp_list_len(&supers);
    /* Void elements share one empty body. The count was charged once. */
    if (supers.esize == CAPNP_SZ_VOID && n > 1)
      n = 1;
    for (i = 0; i < n; i++) {
      uint64_t sid;
      if (capnp_list_get_struct(&supers, i, &sc) != CAPNP_OK ||
          sc.kind != CAPNP_PK_STRUCT) {
        fault_text(w);
        return 1;
      }
      /* getId on a data-less view is 0 and does not throw. The brand
       * pointer is read after that id is recorded. */
      sid = capnp_get_u64(&sc, 0, 0);
      rc = validate_type_id(w, sid, ND_IFACE);
      if (rc)
        return rc;
      rc = capnp_get_struct_ptr(&sc, 0, &brand);
      if (rc) {
        fault_text(w);
        return 1;
      }
      if (brand.kind == CAPNP_PK_NULL)
        continue;
      rc = validate_brand(w, &brand, 0);
      if (rc)
        return rc;
    }
  }
  if (methods.kind != CAPNP_PK_LIST)
    return 0;
  n = capnp_list_len(&methods);
  if (n == 0)
    return 0;
  saw = (uint8_t *)calloc((size_t)n, 1);
  if (!saw || name_set_init(&names, n))
    return -1;
  for (i = 0; i < n; i++) {
    capnp_ptr_t m;
    uint16_t co;
    const char *mname;
    if (capnp_list_get_struct(&methods, i, &m) != CAPNP_OK) {
      fault_text(w);
      return 1;
    }
    if (member_name_bad(w->d, &m, w->err, w->errn))
      return 1;
    if (kept_text(&m, 0, &mname)) {
      fault_text(w);
      return 1;
    }
    if (name_set_seen(&names, mname)) {
      snprintf(w->err, w->errn,
               "no schema node loaded; duplicate name; name = %s",
               mname);
      return 1;
    }
    co = capnp_get_u16(&m, 0, 0);
    if ((uint32_t)co >= n || saw[co]) {
      snprintf(w->err, w->errn,
               "no schema node loaded; expected method.getCodeOrder() < "
               "methods.size() && !sawCodeOrder[method.getCodeOrder()]; "
               "invalid codeOrder");
      return 1;
    }
    saw[co] = 1;
    rc = validate_type_id(w, capnp_get_u64(&m, 8, 0), ND_STRUCT);
    if (!rc)
      rc = method_brand_bad(w, &m, 2);
    if (!rc)
      rc = validate_type_id(w, capnp_get_u64(&m, 16, 0), ND_STRUCT);
    if (!rc)
      rc = method_brand_bad(w, &m, 3);
    if (rc)
      return rc;
  }
  return 0;
}

/* Text::Reader checks on a name the validator reads from its copy of the
 * node. The copy is unchecked, so these reads are not charged. */
static int blob_bad(schema_walk_t *w, const capnp_ptr_t *s, uint16_t idx,
                    int data) {
  const char *what = data ? "data" : "text";
  capnp_ptr_t list;
  const char *t;
  const uint8_t *b;
  size_t n;
  if (data ? capnp_get_data(s, idx, &b, &n) == CAPNP_OK
           : capnp_get_text(s, idx, &t, &n) == CAPNP_OK)
    return 0;
  if (capnp_getp(s, idx, &list) != CAPNP_OK) {
    fault_text(w);
    return 1;
  }
  if (list.kind != CAPNP_PK_LIST)
    snprintf(w->err, w->errn,
             "no schema node loaded; expected ref->kind() == "
             "WirePointer::LIST [%d == 1]; Schema mismatch: Message contains "
             "non-list pointer where %s was expected.",
             list.kind == CAPNP_PK_STRUCT ? CAPNP_WK_STRUCT : CAPNP_WK_CAP,
             what);
  else if (list.esize != CAPNP_SZ_BYTE)
    snprintf(w->err, w->errn,
             "no schema node loaded; expected ref->listRef.elementSize() == "
             "ElementSize::BYTE [(can't stringify) == (can't stringify)]; "
             "Schema mismatch: Message contains list pointer of non-bytes "
             "where %s was expected.",
             what);
  else if (data)
    fault_text(w);
  else if (list.count == 0)
    snprintf(w->err, w->errn,
             "no schema node loaded; expected size > ZERO * BYTES [0 > 0]; "
             "Message contains text that is not NUL-terminated.");
  else
    /* KJ prints the byte, then the NUL it expected, which ends the text. */
    snprintf(w->err, w->errn,
             "no schema node loaded; expected cptr[unboundedSize] == '\\0' "
             "[%c == ",
             ((const char *)(list.msg->segs[list.seg].data +
                             list.word * CAPNP_WORD_BYTES))[list.count - 1]);
  return 1;
}

static int text_bad(schema_walk_t *w, const capnp_ptr_t *s, uint16_t idx) {
  return blob_bad(w, s, idx, 0);
}

static int ann_text_fault(capnp_dyn_t *d, const capnp_ptr_t *s, uint16_t idx,
                          char **slot) {
  return blob_fault(d, s, idx, 0, slot);
}

/* Keeps in *slot the fault of reading blob pointer idx of s, if any. */
static int blob_fault(capnp_dyn_t *d, const capnp_ptr_t *s, uint16_t idx,
                      int data, char **slot) {
  static const char pre[] = "no schema node loaded; ";
  schema_walk_t walk;
  char msg[512];
  if (*slot)
    return 0;
  memset(&walk, 0, sizeof(walk));
  walk.d = d;
  walk.err = msg;
  walk.errn = sizeof(msg);
  if (!blob_bad(&walk, s, idx, data))
    return 0;
  *slot = name_dup(strncmp(msg, pre, sizeof(pre) - 1) == 0 ? msg + sizeof(pre) - 1
                                                          : msg);
  return *slot ? 0 : -1;
}

/* The display name. Each member name is read where validateMemberName
 * reads it, after the struct checks and the earlier members. */
static int display_name_bad(schema_walk_t *w) {
  free_read_t fr;
  int bad;
  free_read_begin(w->d, &fr);
  bad = text_bad(w, w->node, 0);
  free_read_end(w->d, &fr);
  return bad;
}

static int member_name_bad(capnp_dyn_t *d, const capnp_ptr_t *m, char *msg,
                           size_t n) {
  schema_walk_t walk;
  free_read_t fr;
  int bad;
  memset(&walk, 0, sizeof(walk));
  walk.d = d;
  walk.err = msg;
  walk.errn = n;
  free_read_begin(d, &fr);
  bad = text_bad(&walk, m, 0);
  free_read_end(d, &fr);
  return bad;
}

/* 0 = the node is in the schema map, 1 = rejected, -1 = alloc. */
static int consider_other(schema_walk_t *w, uint16_t which) {
  capnp_ptr_t params, slot;
  if (which == ND_IFACE)
    return validate_iface(w);
  if (capnp_get_struct_list(w->node, 5, &params)) {
    fault_text(w);
    return 1;
  }
  if (params.kind == CAPNP_PK_LIST && capnp_list_len(&params) > 0 &&
      !capnp_get_bool(w->node, 288, 0)) {
    snprintf(w->err, w->errn,
             "no schema node loaded; expected node.getIsGeneric(); "
             "if parameter list is non-empty, isGeneric must be true");
    return 1;
  }
  /* Const type and value are structs. Annotation values stay unread. */
  if (which == ND_CONST) {
    capnp_ptr_t val;
    uint16_t tw, vw;
    int rc;
    if (capnp_get_struct_ptr(w->node, 3, &slot) ||
        capnp_get_struct_ptr(w->node, 4, &val)) {
      fault_text(w);
      return 1;
    }
    rc = validate_type_kind(w, slot);
    if (rc)
      return rc;
    tw = slot.kind == CAPNP_PK_STRUCT ? schema_u16(&slot, 0) : 0;
    vw = val.kind == CAPNP_PK_STRUCT ? schema_u16(&val, 0) : 0;
    if (tw <= TY_ANY && vw != tw) {
      snprintf(w->err, w->errn,
               "no schema node loaded; expected value.which() == "
               "expectedValueType [%u == %u]; Value did not match type.; "
               "(uint)value.which() = %u; (uint)expectedValueType = %u",
               (unsigned)vw, (unsigned)tw, (unsigned)vw, (unsigned)tw);
      return 1;
    }
  }
  if (which == ND_ANN) {
    free_read_t fr;
    int rc;
    free_read_begin(w->d, &fr);
    rc = capnp_get_struct_ptr(w->node, 3, &slot);
    if (rc)
      fault_text(w);
    free_read_end(w->d, &fr);
    if (rc)
      return 1;
    return validate_type_kind(w, slot);
  }
  return 0;
}

/* SchemaLoader's CompatibilityChecker for a node whose id has a loaded
 * node of the same kind. Each check reads the 2 nodes uncharged, as 1.6.1
 * reads its own copies. A change of a field to or from a group, and of a
 * list element to or from a struct, makes 1.6.1 load a node it builds
 * for that struct id. That load is not done here. */
enum { CO_EQUAL, CO_OLDER, CO_NEWER, CO_BAD };

typedef struct {
  int c;
  char *err;
  size_t n;
} compat_t;

static const char k_mixed[] =
    "no schema node loaded; Schema node contains some changes that are "
    "upgrades and some that are downgrades.  All changes must be in the "
    "same direction for compatibility.";

static int co_dir(compat_t *co, int newer) {
  if (co->c == CO_EQUAL) {
    co->c = newer ? CO_NEWER : CO_OLDER;
  } else if (co->c == (newer ? CO_OLDER : CO_NEWER)) {
    snprintf(co->err, co->n, "%s", k_mixed);
    co->c = CO_BAD;
    return 1;
  }
  return 0;
}

static int co_cmp(compat_t *co, uint64_t have, uint64_t repl) {
  return repl == have ? 0 : co_dir(co, repl > have);
}

static int co_fail(compat_t *co, const char *cond, unsigned long long a,
                   unsigned long long b, const char *what) {
  snprintf(co->err, co->n, "no schema node loaded; expected %s [%llu == %llu]; %s",
           cond, a, b, what);
  co->c = CO_BAD;
  return 1;
}

static uint32_t co_len(const capnp_ptr_t *s, uint16_t slot, capnp_ptr_t *list) {
  if (capnp_getp(s, slot, list) != CAPNP_OK)
    return 0;
  return dep_list_len(list);
}

static void co_el(const capnp_ptr_t *list, uint32_t i, capnp_ptr_t *out) {
  if (walk_list_struct(list, i, out) != CAPNP_OK)
    memset(out, 0, sizeof(*out));
}

static void co_ptr(const capnp_ptr_t *s, uint16_t slot, capnp_ptr_t *out) {
  if (capnp_getp(s, slot, out) != CAPNP_OK || out->kind != CAPNP_PK_STRUCT)
    memset(out, 0, sizeof(*out));
}

static int co_to_data(const capnp_ptr_t *t) {
  capnp_ptr_t el;
  uint16_t k = schema_u16(t, 0);
  if (k == TY_TEXT)
    return 1;
  if (k != TY_LIST)
    return 0;
  co_ptr(t, 0, &el);
  k = schema_u16(&el, 0);
  return k == TY_I8 || k == TY_U8;
}

static int co_to_any(const capnp_ptr_t *t) {
  uint16_t k = schema_u16(t, 0);
  return k < TY_TEXT || k == TY_ENUM ? 0 : 1;
}

static int co_type(compat_t *co, capnp_ptr_t t, capnp_ptr_t r) {
  int in_list = 0;
  for (;;) {
    uint16_t k = schema_u16(&t, 0), rk = schema_u16(&r, 0);
    uint64_t a, b;
    if (k != rk) {
      if (rk == TY_DATA && co_to_data(&t))
        return co_dir(co, 1);
      if (k == TY_DATA && co_to_data(&r))
        return co_dir(co, 0);
      if (rk == TY_ANY && co_to_any(&t))
        return co_dir(co, 1);
      if (k == TY_ANY && co_to_any(&r))
        return co_dir(co, 0);
      if (in_list && (k == TY_STRUCT || rk == TY_STRUCT))
        return 0;
      snprintf(co->err, co->n, "no schema node loaded; a type was changed");
      co->c = CO_BAD;
      return 1;
    }
    a = capnp_get_u64(&t, 8, 0);
    b = capnp_get_u64(&r, 8, 0);
    switch (k) {
    case TY_LIST:
      co_ptr(&t, 0, &t);
      co_ptr(&r, 0, &r);
      in_list = 1;
      continue;
    case TY_ENUM:
      return b == a ? 0
                    : co_fail(co, "replacement.getEnum().getTypeId() == "
                                  "type.getEnum().getTypeId()",
                              b, a, "type changed enum type");
    case TY_STRUCT:
      return b == a ? 0
                    : co_fail(co, "replacement.getStruct().getTypeId() == "
                                  "type.getStruct().getTypeId()",
                              b, a, "type changed to incompatible struct type");
    case TY_IFACE:
      return b == a ? 0
                    : co_fail(co, "replacement.getInterface().getTypeId() == "
                                  "type.getInterface().getTypeId()",
                              b, a,
                              "type changed to incompatible interface type");
    default:
      return 0;
    }
  }
}

/* Value and Type share the kind numbers. */
static int64_t co_sint(const capnp_ptr_t *v, uint16_t k) {
  if (k == TY_I8)
    return (int8_t)capnp_get_u8(v, 2, 0);
  if (k == TY_I16)
    return (int16_t)capnp_get_u16(v, 2, 0);
  if (k == TY_I32)
    return (int32_t)capnp_get_u32(v, 4, 0);
  return (int64_t)capnp_get_u64(v, 8, 0);
}

static uint64_t co_uint(const capnp_ptr_t *v, uint16_t k) {
  if (k == TY_U8)
    return capnp_get_u8(v, 2, 0);
  if (k == TY_U32)
    return capnp_get_u32(v, 4, 0);
  if (k == TY_U64)
    return capnp_get_u64(v, 8, 0);
  return capnp_get_u16(v, 2, 0);
}

static int co_default(compat_t *co, const capnp_ptr_t *v,
                      const capnp_ptr_t *r) {
  static const char *const names[] = {"Void",   "Bool",   "Int8",   "Int16",
                                      "Int32",  "Int64",  "Uint8",  "Uint16",
                                      "Uint32", "Uint64", "Float32", "Float64"};
  uint16_t k = schema_u16(v, 0), rk = schema_u16(r, 0);
  char cond[96], a[40], b[40];
  int same = 1;
  if (k != rk) {
    snprintf(co->err, co->n,
             "no schema node loaded; expected value.which() == "
             "replacement.which() [%u == %u]",
             (unsigned)k, (unsigned)rk);
    co->c = CO_BAD;
    return 1;
  }
  switch (k) {
  case TY_BOOL: {
    int x = capnp_get_bool(v, 16, 0), y = capnp_get_bool(r, 16, 0);
    same = x == y;
    snprintf(a, sizeof(a), "%s", x ? "true" : "false");
    snprintf(b, sizeof(b), "%s", y ? "true" : "false");
    break;
  }
  case TY_I8:
  case TY_I16:
  case TY_I32:
  case TY_I64: {
    int64_t x = co_sint(v, k), y = co_sint(r, k);
    same = x == y;
    snprintf(a, sizeof(a), "%lld", (long long)x);
    snprintf(b, sizeof(b), "%lld", (long long)y);
    break;
  }
  case TY_U8:
  case TY_U16:
  case TY_U32:
  case TY_U64:
  case TY_ENUM: {
    uint64_t x = co_uint(v, k), y = co_uint(r, k);
    same = x == y;
    snprintf(a, sizeof(a), "%llu", (unsigned long long)x);
    snprintf(b, sizeof(b), "%llu", (unsigned long long)y);
    break;
  }
  case TY_F32: {
    float x = capnp_get_f32(v, 4, 0), y = capnp_get_f32(r, 4, 0);
    same = x == y;
    snprintf(a, sizeof(a), "%.9g", (double)x);
    snprintf(b, sizeof(b), "%.9g", (double)y);
    break;
  }
  case TY_F64: {
    double x = capnp_get_f64(v, 8, 0), y = capnp_get_f64(r, 8, 0);
    same = x == y;
    snprintf(a, sizeof(a), "%.17g", x);
    snprintf(b, sizeof(b), "%.17g", y);
    break;
  }
  default:
    return 0;
  }
  if (same)
    return 0;
  snprintf(cond, sizeof(cond), "value.get%s() == replacement.get%s()",
           k == TY_ENUM ? "Enum" : names[k], k == TY_ENUM ? "Enum" : names[k]);
  snprintf(co->err, co->n,
           "no schema node loaded; expected %s [%s == %s]; default value changed",
           cond, a, b);
  co->c = CO_BAD;
  return 1;
}

static int co_field(compat_t *co, const capnp_ptr_t *f, const capnp_ptr_t *r) {
  uint16_t dv = (uint16_t)(capnp_get_u16(f, 2, 0) ^ 0xffffu);
  uint16_t rdv = (uint16_t)(capnp_get_u16(r, 2, 0) ^ 0xffffu);
  uint16_t fw = schema_u16(f, 8), rw = schema_u16(r, 8);
  capnp_ptr_t a, b;
  dv = dv == 0xffffu ? 0 : dv;
  rdv = rdv == 0xffffu ? 0 : rdv;
  if (dv != rdv)
    return co_fail(co, "discriminant == replacementDiscriminant", dv, rdv,
                   "Field discriminant changed.");
  if (fw == 1 && rw == 1) {
    uint64_t g = capnp_get_u64(f, 16, 0), rg = capnp_get_u64(r, 16, 0);
    return g == rg ? 0
                   : co_fail(co, "field.getGroup().getTypeId() == "
                                 "replacement.getGroup().getTypeId()",
                             g, rg, "group id changed");
  }
  if (fw != 0 || rw != 0)
    return 0;
  co_ptr(f, 2, &a);
  co_ptr(r, 2, &b);
  if (co_type(co, a, b))
    return 1;
  co_ptr(f, 3, &a);
  co_ptr(r, 3, &b);
  if (co_default(co, &a, &b))
    return 1;
  if (capnp_get_u32(f, 4, 0) != capnp_get_u32(r, 4, 0))
    return co_fail(co, "slot.getOffset() == replacementSlot.getOffset()",
                   capnp_get_u32(f, 4, 0), capnp_get_u32(r, 4, 0),
                   "field position changed");
  return 0;
}

static int co_u64_cmp(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return x < y ? -1 : x > y;
}

static int co_sorted_supers(const capnp_ptr_t *node, uint64_t **out,
                            uint32_t *n) {
  capnp_ptr_t l, el;
  uint32_t i, k = co_len(node, 4, &l);
  *out = NULL;
  *n = k;
  if (!k)
    return 0;
  *out = (uint64_t *)malloc((size_t)k * sizeof(**out));
  if (!*out)
    return -1;
  for (i = 0; i < k; i++) {
    co_el(&l, i, &el);
    (*out)[i] = capnp_get_u64(&el, 0, 0);
  }
  qsort(*out, k, sizeof(**out), co_u64_cmp);
  return 0;
}

/* Elements of sorted a[0..n) equal to v. */
static uint32_t co_count(const uint64_t *a, uint32_t n, uint64_t v) {
  uint32_t lo = 0, hi = n, m, first;
  while (lo < hi) {
    m = lo + (hi - lo) / 2;
    if (a[m] < v)
      lo = m + 1;
    else
      hi = m;
  }
  first = lo;
  hi = n;
  while (lo < hi) {
    m = lo + (hi - lo) / 2;
    if (a[m] <= v)
      lo = m + 1;
    else
      hi = m;
  }
  return lo - first;
}

/* The sorted merge of 1.6.1 finds an id only the node has (older) and
 * an id only the replacement has (newer); both fail with the same text
 * in either order. The kept node's ids are sorted once in `ox`, so each
 * compare costs the replacement's list, which the load charged. */
static int co_supers(compat_t *co, const capnp_ptr_t *node,
                     const capnp_ptr_t *repl, aux_id_t *ox) {
  uint64_t *a, *b;
  uint32_t na, nb, i, j, ca;
  uint64_t matched = 0;
  int newer = 0, rc = 0;
  if (ox && ox->sup_ok) {
    a = ox->sup;
    na = ox->nsup;
  } else {
    if (co_sorted_supers(node, &a, &na))
      return -1;
    if (ox) {
      ox->sup = a;
      ox->nsup = na;
      ox->sup_ok = 1;
    }
  }
  if (co_sorted_supers(repl, &b, &nb)) {
    if (!ox)
      free(a);
    return -1;
  }
  for (i = 0; i < nb; i = j) {
    for (j = i + 1; j < nb && b[j] == b[i]; j++)
      ;
    ca = co_count(a, na, b[i]);
    if (j - i > ca)
      newer = 1;
    matched += j - i < ca ? j - i : ca;
  }
  if (matched < na)
    rc = co_dir(co, 0);
  if (!rc && newer)
    rc = co_dir(co, 1);
  free(b);
  if (!ox)
    free(a);
  return rc;
}

/* CO_EQUAL, CO_OLDER or CO_NEWER, CO_BAD with the 1.6.1 text in err, or
 * -1 when out of memory. */
static int node_compat(capnp_dyn_t *d, const capnp_ptr_t *node,
                       const capnp_ptr_t *repl, aux_id_t *ox, char *err,
                       size_t n) {
  compat_t co;
  free_read_t fr;
  capnp_ptr_t la, lb, a, b;
  uint32_t na, nb, i;
  uint16_t which = schema_u16(node, 12);
  int rc = 0;
  co.c = CO_EQUAL;
  co.err = err;
  co.n = n;
  free_read_begin(d, &fr);
  if (co_cmp(&co, co_len(node, 5, &la), co_len(repl, 5, &lb)))
    goto out;
  if (which == ND_STRUCT) {
    uint16_t dc = schema_u16(node, 30), rdc = schema_u16(repl, 30);
    if (co_cmp(&co, schema_u16(node, 14), schema_u16(repl, 14)) ||
        co_cmp(&co, schema_u16(node, 24), schema_u16(repl, 24)) ||
        co_cmp(&co, dc, rdc))
      goto out;
    if (dc > 0 && rdc > 0 &&
        capnp_get_u32(node, 32, 0) != capnp_get_u32(repl, 32, 0)) {
      co_fail(&co, "replacement.getDiscriminantOffset() == "
                   "structNode.getDiscriminantOffset()",
              capnp_get_u32(repl, 32, 0), capnp_get_u32(node, 32, 0),
              "union discriminant position changed");
      goto out;
    }
    na = co_len(node, 3, &la);
    nb = co_len(repl, 3, &lb);
    if (co_cmp(&co, na, nb))
      goto out;
    for (i = 0; i < na && i < nb; i++) {
      co_el(&la, i, &a);
      co_el(&lb, i, &b);
      if (co_field(&co, &a, &b))
        goto out;
    }
    if (capnp_get_bool(node, 224, 0)) {
      if (!capnp_get_bool(repl, 224, 0))
        co_dir(&co, 0);
      else if (capnp_get_u64(repl, 16, 0) != capnp_get_u64(node, 16, 0))
        co_fail(&co, "replacementScopeId == scopeId",
                capnp_get_u64(repl, 16, 0), capnp_get_u64(node, 16, 0),
                "group node's scope changed");
    } else if (capnp_get_bool(repl, 224, 0)) {
      co_dir(&co, 1);
    }
  } else if (which == ND_ENUM) {
    co_cmp(&co, co_len(node, 3, &la), co_len(repl, 3, &lb));
  } else if (which == ND_IFACE) {
    rc = co_supers(&co, node, repl, ox);
    if (rc)
      goto out;
    na = co_len(node, 3, &la);
    nb = co_len(repl, 3, &lb);
    if (co_cmp(&co, na, nb))
      goto out;
    for (i = 0; i < na && i < nb; i++) {
      uint64_t p, rp;
      co_el(&la, i, &a);
      co_el(&lb, i, &b);
      p = capnp_get_u64(&a, 8, 0);
      rp = capnp_get_u64(&b, 8, 0);
      if (p != rp) {
        co_fail(&co, "method.getParamStructType() == "
                     "replacement.getParamStructType()",
                p, rp, "Updated method has different parameters.");
        break;
      }
      p = capnp_get_u64(&a, 16, 0);
      rp = capnp_get_u64(&b, 16, 0);
      if (p != rp) {
        co_fail(&co, "method.getResultStructType() == "
                     "replacement.getResultStructType()",
                p, rp, "Updated method has different results.");
        break;
      }
    }
  }
out:
  free_read_end(d, &fr);
  return rc < 0 ? -1 : co.c;
}

static void kind_change(char *err, size_t n, uint16_t have, uint16_t want) {
  snprintf(err, n,
           "no schema node loaded; expected node.which() == "
           "replacement.which() [%u == %u]; kind of declaration changed",
           (unsigned)have, (unsigned)want);
}

/* A rejection under the short name of the node. */
static void note_node_reject(capnp_dyn_t *d, const capnp_ptr_t *node,
                             uint64_t id, const char *msg) {
  free_read_t fr;
  const char *dname, *colon;
  free_read_begin(d, &fr);
  dname = node_text(node, 0);
  colon = strrchr(dname, ':');
  note_reject(d, colon ? colon + 1 : dname, id, msg);
  free_read_end(d, &fr);
}

/* The name check is not part of the size walk, so that read is given back.
 * A walk that has spent the limit leaves no words for the name. The name
 * is read on the counter from before the walk, and the walk's counter is
 * restored afterward, so the fault still belongs to the node the caller
 * asked for. */
__attribute__((noinline)) static int schema_named(capnp_dyn_t *d, const capnp_ptr_t *node,
                                                  const char *want, uint64_t name_budget) {
  uint64_t held = d->msg.traversal_left;
  int named;
  if (name_budget > held)
    d->msg.traversal_left = name_budget;
  named = node_named(node, want);
  d->msg.traversal_left = held;
  return named;
}

/* The load exception text. A reject recorded for a later use starts with
 * the SchemaLoader::get prefix, which load itself does not print. */
static void load_fail_text(char *out, size_t outn, const char *msg) {
  static const char pre[] = "no schema node loaded; ";
  if (strncmp(msg, pre, sizeof(pre) - 1) == 0)
    msg += sizeof(pre) - 1;
  snprintf(out, outn, "%s", msg);
}

CAPNP_OPT_SIZE static int walk_schemas(capnp_dyn_t *d, int live, const char *want, char *out,
                        size_t outn) {
  schema_walk_t w;
  /* Per call, on the stack. 512 bytes holds a bounds sentence. */
  char err[512];
  aux_id_t scratch[16];
  walk_ix_t ix, *outer_ix = walk_ix;
  uint32_t i, n, nrej = d->nrejects;
  int rc = 0;
  if (out && outn)
    out[0] = 0;
  /* One charge for the message. A later walk starts from the counter the load recorded. */
  if (live)
    d->walk_budget = d->msg.traversal_left;
  else if (d->walk_budget)
    d->msg.traversal_left = d->walk_budget;
  memset(&w, 0, sizeof(w));
  w.d = d;
  w.aux = scratch;
  w.caux = 16;
  w.err = err;
  w.errn = sizeof(err);
  memset(&ix, 0, sizeof(ix));
  ix.d = d;
  ix.aux_w = &w;
  walk_ix = &ix;
  n = capnp_list_len(&d->nodes_list);
  /* Each node of the walk looks its id up in the struct and enum tables,
   * so a request of IX_MIN nodes indexes them from the first row. */
  if (n >= IX_MIN) {
    tab_ix_reserve(&ix.s);
    tab_ix_reserve(&ix.e);
  }
  err[0] = 0;
  load_oom = 0;
  for (i = 0;; i++) {
    capnp_ptr_t node;
    uint16_t which, prev = 0;
    uint64_t id;
    uint64_t name_budget;
    int bad = 0, rejected = 0, new_src = 0;
    if (load_oom) {
      rc = -1;
      goto done;
    }
    /* SchemaLoader::load throws on the first node it rejects. A node's
     * last note is the load text; earlier ones are the text on use. */
    if (live && out && (err[0] || d->nrejects > nrej)) {
      load_fail_text(out, outn,
                     err[0] ? err : d->rejects[d->nrejects - 1].msg);
      rc = 1;
      goto done;
    }
    if (i >= n)
      break;
    nrej = d->nrejects;
    err[0] = 0;
    w.odd_kind = 0;
    capnp_amp_clear(&d->msg);
    if (capnp_list_get_struct(&d->nodes_list, i, &node) != CAPNP_OK) {
      fault_text(&w);
      continue;
    }
    which = schema_u16(&node, 12);
    id = capnp_get_u64(&node, 0, 0);
    {
      struct capnp_load_st *ld = load_ids(d);
      if (ld)
        ld->load_i = i;
    }
    w.node = &node;
    name_budget = d->msg.traversal_left;
    if (node.kind == CAPNP_PK_STRUCT) {
      /* Every Type and Brand is walked to a depth of 1 for each word of the
       * message, as a SchemaLoader over a request read with no nesting limit
       * loads it. A value keeps the reader limit of 64 unless deep_values. */
      capnp_amp_clear(&d->msg);
      capnp_load_set(&d->msg, CAPNP_FAULT_NONE, 0, 0, 0);
      if (capnp_struct_pads_node(&node, schema_deep(d),
                                 d->load.deep_values) ||
          capnp_amp_over(node.msg)) {
        fault_text(&w);
        rejected = 1;
      } else {
        capnp_load_held(node.msg, 1);
        /* The walk just gave these words back, so the counter holds them. */
        if (which == ND_STRUCT && pending_grows(d, &node))
          d->msg.traversal_left -= (uint64_t)node.dwords + node.pwords;
      }
    }
    /* 1.6.1 copies the node before these checks, so a copy past the
     * limit fails first. The copy was charged, so the name is free. */
    if (!rejected && !group_node_consistent(d, &node)) {
      note_node_reject(d, &node, id,
                       "group node does not belong to the struct that "
                       "references it");
      if (out)
        snprintf(err, sizeof(err),
                 "expected loader.isGroupScopeConsistent(node); group node "
                 "does not belong to the struct that references it");
      continue;
    }
    if (!rejected && is_ph(d, id) && which != ND_STRUCT) {
      char msg[384];
      snprintf(msg, sizeof(msg),
               "expected node.which() == replacement.which() [%u == %u]; "
               "kind of declaration changed",
               (unsigned)ND_STRUCT, (unsigned)which);
      note_node_reject(d, &node, id, msg);
      continue;
    }
    w.node_i = i;
    if (!rejected && node.kind == CAPNP_PK_STRUCT && display_name_bad(&w))
      rejected = 1;
    if (which == ND_STRUCT || which == ND_ENUM) {
      int kept = 0;
      capnp_ptr_t old_node;
      dyn_enum_t *old_en = NULL;
      uint32_t old_ei = 0;
      memset(&old_node, 0, sizeof(old_node));
      if (rejected) {
        if (want && err[0] && schema_named(d, &node, want, name_budget))
          goto copy_err;
        continue;
      }
      if (live) {
        if (which == ND_STRUCT) {
          uint32_t before = d->nstructs;
          dyn_struct_t *old = find_struct_id(d, id);
          if (old)
            old_node = old->node_ptr;
          if (load_struct_node(d, &node)) {
            rc = -1;
            goto done;
          }
          kept = d->nstructs > before;
          if (kept && prior_kind(&w, id, which, &prev) && prev != which) {
            drop_last_struct(d);
            kept = 0;
            kind_change(err, sizeof(err), prev, which);
          }
        } else {
          uint32_t before = d->nenums;
          old_en = find_enum_id(d, id);
          if (old_en) {
            old_node = old_en->node_ptr;
            old_ei = (uint32_t)(old_en - d->enums);
          }
          if (load_enum_node(d, &node)) {
            rc = -1;
            goto done;
          }
          kept = d->nenums > before;
          if (kept && prior_kind(&w, id, which, &prev) && prev != which) {
            drop_last_enum(d);
            kept = 0;
            kind_change(err, sizeof(err), prev, which);
          }
        }
      } else if (prior_kind(&w, id, which, &prev) && prev != which) {
        kind_change(err, sizeof(err), prev, which);
      } else {
        kept = kept_node(d, &node, which);
      }
      if (!rejected && capnp_amp_rest(node.msg)) {
        fault_text(&w);
        if (kept) {
          if (which == ND_STRUCT)
            drop_last_struct(d);
          else
            drop_last_enum(d);
          kept = 0;
        }
      }
      if (kept && which == ND_STRUCT) {
        dyn_struct_t *ks = find_struct_id(d, id);
        int kr = ks ? validate_field_kinds(&w, ks) : 0;
        if (ks && !kr && old_node.kind == CAPNP_PK_STRUCT) {
          int c = node_compat(d, &old_node, &node, NULL, err, sizeof(err));
          if (c < 0)
            kr = -1;
          else if (c == CO_BAD)
            kr = 1;
          else if (c != CO_NEWER) {
            drop_last_struct(d);
            kept = 0;
            ks = NULL;
          }
        }
        if (ks && !kr)
          kr = node_deps_bad(&w, which,
                             ks->node_ptr.msg == node.msg &&
                                 ks->node_ptr.seg == node.seg &&
                                 ks->node_ptr.word == node.word);
        if (kr < 0) {
          rc = -1;
          goto done;
        }
        if (kr) {
          if (live) {
            note_reject(d, ks->name, id, err);
            drop_last_struct(d);
          }
          kept = 0;
        }
      }
      if (kept && which == ND_ENUM && old_node.kind == CAPNP_PK_STRUCT) {
        int c = node_compat(d, &old_node, &node, NULL, err, sizeof(err));
        if (c < 0) {
          rc = -1;
          goto done;
        }
        if (c == CO_NEWER) {
          dyn_enum_t t = d->enums[old_ei];
          d->enums[old_ei] = d->enums[d->nenums - 1];
          d->enums[d->nenums - 1] = t;
        } else {
          kept = 0;
        }
        drop_last_enum(d);
      }
      if (kept && (which == ND_STRUCT || which == ND_ENUM)) {
        aux_id_t *ex = aux_find(&w, id);
        if (ex && ex->which == which && ex->placeholder) {
          ex->placeholder = 0;
          ex->src = i;
        }
      }
      if (!kept && want && err[0] && schema_named(d, &node, want, name_budget))
        goto copy_err;
      continue;
    }
    bad = rejected ? 1 : consider_other(&w, which);
    if (bad == 0 && capnp_amp_rest(node.msg)) {
      fault_text(&w);
      bad = 1;
    }
    if (bad < 0) {
      rc = -1;
      goto done;
    }
    if (!bad && prior_kind(&w, id, which, &prev) && prev != which) {
      kind_change(err, sizeof(err), prev, which);
      bad = 1;
    }
    if (!bad) {
      aux_id_t *ox = aux_find(&w, id);
      capnp_ptr_t on;
      if (ox && ox->which == which && !ox->placeholder && ox->src != i &&
          capnp_list_get_struct(&d->nodes_list, ox->src, &on) == CAPNP_OK) {
        int c = node_compat(d, &on, &node, ox, err, sizeof(err));
        if (c < 0) {
          rc = -1;
          goto done;
        }
        if (c == CO_BAD)
          bad = 1;
        else if (c != CO_NEWER)
          continue;
        else
          new_src = 1;
      }
    }
    if (!bad) {
      bad = node_deps_bad(&w, which, 1);
      if (bad < 0) {
        rc = -1;
        goto done;
      }
    }
    if (!bad) {
      if (aux_add(&w, id, which, i, 0)) {
        rc = -1;
        goto done;
      }
      if (new_src) {
        aux_id_t *nx = aux_find(&w, id);
        aux_sup_reset(nx);
        nx->src = i;
      }
    } else if (want && err[0] && schema_named(d, &node, want, name_budget))
      goto copy_err;
  }
  capnp_amp_clear(&d->msg);
  goto done;
copy_err:
  snprintf(out, outn, "%s", err);
done:
  capnp_amp_clear(&d->msg);
  walk_ix = outer_ix;
  walk_ix_free(&ix);
  for (i = 0; i < w.naux; i++)
    aux_sup_reset(&w.aux[i]);
  if (w.heap_aux)
    free(w.aux);
  return rc;
}

/* A group field's $Json.discriminator applies to its group node. The id
 * lookups run on a walk index, as a request can hold many such fields. */
static int apply_sub_disc(capnp_dyn_t *d) {
  walk_ix_t ix, *outer_ix = walk_ix;
  uint32_t i;
  int rc = CAPNP_OK;
  memset(&ix, 0, sizeof(ix));
  ix.d = d;
  walk_ix = &ix;
  for (i = 0; i < d->nstructs; i++) {
    uint32_t j;
    for (j = 0; j < d->structs[i].nfields; j++) {
      dyn_field_t *f = &d->structs[i].fields[j];
      if (f->is_group && f->sub_disc.present) {
        dyn_struct_t *g = find_struct_id(d, f->group_id);
        if (g && !g->disc_opts.present) {
          g->disc_opts.present = f->sub_disc.present;
          g->disc_opts.has_name = f->sub_disc.has_name;
          g->disc_opts.has_value_name = f->sub_disc.has_value_name;
          if (f->sub_disc.has_name) {
            g->disc_opts.name = name_dup(f->sub_disc.name ? f->sub_disc.name : "");
            if (!g->disc_opts.name) {
              rc = CAPNP_ERR_ALLOC;
              goto done;
            }
          }
          if (f->sub_disc.has_value_name) {
            g->disc_opts.value_name =
                name_dup(f->sub_disc.value_name ? f->sub_disc.value_name : "");
            if (!g->disc_opts.value_name) {
              rc = CAPNP_ERR_ALLOC;
              goto done;
            }
          }
          if (!g->disc_opts.has_name && f->json_flatten) {
            g->disc_opts.has_name = 1;
            g->disc_opts.name = name_dup(f->name ? f->name : "");
            if (!g->disc_opts.name) {
              rc = CAPNP_ERR_ALLOC;
              goto done;
            }
          }
        }
      }
    }
  }
done:
  walk_ix = outer_ix;
  walk_ix_free(&ix);
  return rc;
}

/* copy_on is the copy's second charge of a composite list. Zero leaves
 * that charge out, so a body at the traversal limit stays loaded. */
static int dyn_init(capnp_dyn_t **out, const uint8_t *request, size_t len,
                    uint64_t limit, int deep_values, int copy_on, int strict,
                    char *err, size_t errn) {
  capnp_dyn_t *d;
  capnp_ptr_t root, nodes;
  int rc;
  char why[512];
  if (err && errn)
    err[0] = 0;
  if (!out || !request)
    return CAPNP_ERR_ARG;
  *out = NULL;
  d = (capnp_dyn_t *)calloc(1, sizeof(*d));
  if (!d)
    return CAPNP_ERR_ALLOC;
  rc = capnp_message_from_flat(&d->msg, request, len);
  if (rc != CAPNP_OK) {
    capnp_dyn_free(d);
    return rc == CAPNP_ERR_ALLOC ? rc : CAPNP_ERR_FRAMING;
  }
  d->msg.traversal_left = limit;
  d->load.deep_values = deep_values ? 1 : 0;
  d->load.copy_on = copy_on ? 1 : 0;
  capnp_load_bind(&d->msg, &d->load);
  if (capnp_root(&d->msg, &root) != CAPNP_OK) {
    capnp_dyn_free(d);
    return CAPNP_ERR_FRAMING;
  }
  /* getNodes is a struct list. A bit list or a struct pointer is the
   * load error. A null pointer is still a framing error. */
  if (capnp_get_struct_list(&root, 0, &nodes)) {
    load_oom = 0;
    note_fault_reject(d, "", ~(uint64_t)0);
    if (load_oom) {
      capnp_dyn_free(d);
      return CAPNP_ERR_ALLOC;
    }
    if (strict) {
      if (err && errn)
        load_fail_text(err, errn, d->nrejects ? d->rejects[0].msg : "");
      capnp_dyn_free(d);
      return CAPNP_ERR_SCHEMA;
    }
    memset(&nodes, 0, sizeof(nodes));
    d->nodes_list = nodes;
    clear_load_ids(d);
    d->call_budget = limit;
    *out = d;
    return CAPNP_OK;
  }
  if (nodes.kind != CAPNP_PK_LIST) {
    capnp_dyn_free(d);
    return CAPNP_ERR_FRAMING;
  }
  d->nodes_list = nodes;
  d->ptr_words = capnp_msg_ptr_words(&d->msg);
  if (!d->ptr_words) {
    capnp_dyn_free(d);
    return CAPNP_ERR_ALLOC;
  }
  rc = walk_schemas(d, 1, NULL, strict ? why : NULL, sizeof(why));
  if (rc) {
    if (rc > 0 && err && errn)
      snprintf(err, errn, "%s", why);
    capnp_dyn_free(d);
    return rc > 0 ? CAPNP_ERR_SCHEMA : CAPNP_ERR_ALLOC;
  }
  if (apply_sub_disc(d) != CAPNP_OK) {
    capnp_dyn_free(d);
    return CAPNP_ERR_ALLOC;
  }
  clear_load_ids(d);
  d->call_budget = limit;
  *out = d;
  return CAPNP_OK;
}

/* Each node is loaded as if by its own SchemaLoader::load call whose
 * exception the caller catches. A rejected node is left out, and a use
 * of it reports the description. Tests read every node's check this way. */
int capnp_dyn_init_copy(capnp_dyn_t **out, const uint8_t *request, size_t len,
                        int copy_on) {
  return dyn_init(out, request, len, CAPNP_DEFAULT_TRAVERSAL_WORDS, 0, copy_on,
                  0, NULL, 0);
}

static void dyn_call_begin(const capnp_dyn_t *d) {
  ((capnp_dyn_t *)d)->msg.traversal_left = d->call_budget;
}

__attribute__((hot)) int capnp_dyn_init(capnp_dyn_t **out, const uint8_t *request,
                                       size_t len) {
  return dyn_init(out, request, len, CAPNP_DEFAULT_TRAVERSAL_WORDS, 0, 1, 1,
                  NULL, 0);
}

int capnp_dyn_init_limit(capnp_dyn_t **out, const uint8_t *request, size_t len,
                         uint64_t traversal_words, int deep_values, char *err,
                         size_t err_len) {
  return dyn_init(out, request, len, traversal_words, deep_values, 1, 1, err,
                  err_len);
}

int capnp_dyn_init_ex(capnp_dyn_t **out, const uint8_t *request, size_t len,
                      char *err, size_t err_len) {
  return dyn_init(out, request, len, CAPNP_DEFAULT_TRAVERSAL_WORDS, 0, 1, 1,
                  err, err_len);
}

static void dyn_set_err(capnp_dyn_t *d, const char *msg) {
  size_t n;
  if (!d)
    return;
  free(d->err_ext);
  d->err_ext = NULL;
  if (!msg)
    msg = "";
  n = strlen(msg);
  if (n >= sizeof(d->err)) {
    d->err_ext = (char *)malloc(n + 1);
    if (d->err_ext)
      memcpy(d->err_ext, msg, n + 1);
  }
  snprintf(d->err, sizeof(d->err), "%s", msg);
}

static void dyn_err_text(capnp_dyn_t *d, const char *what, const char *text,
                         size_t n) {
  char tok[49];
  size_t i;
  if (!d)
    return;
  if (n > sizeof(tok) - 1)
    n = sizeof(tok) - 1;
  for (i = 0; i < n; i++) {
    unsigned char c = (unsigned char)text[i];
    tok[i] = (c < 32 || c == '"' || c == '\'') ? '?' : (char)c;
  }
  tok[n] = 0;
  if (n == 0)
    snprintf(d->err, sizeof(d->err), "%s", what);
  else
    snprintf(d->err, sizeof(d->err), "%s: %s", what, tok);
}

const char *capnp_dyn_error(const capnp_dyn_t *d) {
  if (!d)
    return "";
  if (d->err_ext && d->err_ext[0])
    return d->err_ext;
  if (!d->err[0])
    return "";
  return d->err;
}

void capnp_dyn_set_max_depth(int depth) {
  dyn_max_depth = depth < 1 ? 1 : depth;
}

int capnp_dyn_value_nest_limit(void) {
  return JSON_MAX_DEPTH > TEXT_LEX_DEPTH ? JSON_MAX_DEPTH : TEXT_LEX_DEPTH;
}

void capnp_dyn_free(capnp_dyn_t *d) {
  uint32_t i;
  if (!d)
    return;
  for (i = 0; i < d->nstructs; i++) {
    release_fields(&d->structs[i]);
    free(d->structs[i].disc_opts.name);
    free(d->structs[i].disc_opts.value_name);
    free(d->structs[i].json_err);
    free_param_names(&d->structs[i]);
    free(d->structs[i].name);
    free(d->structs[i].short_name);
  }
  for (i = 0; i < d->nenums; i++) {
    free_enum_vals(&d->enums[i]);
    free(d->enums[i].name);
    free(d->enums[i].short_name);
  }
  for (i = 0; i < d->nrejects; i++)
    free(d->rejects[i].name);
  free(d->structs);
  free(d->enums);
  free(d->rejects);
  while (d->gscopes) {
    dyn_gscope_t *g = d->gscopes;
    d->gscopes = g->next;
    free(g);
  }
  clear_load_ids(d);
  free(d->err_ext);
  capnp_message_free(&d->msg);
  free(d);
}

static int resolve_type_proto(const capnp_dyn_t *d, const capnp_ptr_t *typ,
                              const brand_env_t *env, rtype_t *out, int depth);

/* Scopes are ordered by scope id, matching SchemaLoader.
 * 2 brands compare equal when their scope ids and bindings match. */
static void sort_brand_scopes(brand_env_t *env) {
  uint32_t i, j;
  if (!env || !env->scopes)
    return;
  for (i = 1; i < env->nscopes; i++) {
    brand_scope_t key = env->scopes[i];
    j = i;
    while (j > 0 && env->scopes[j - 1].scope_id > key.scope_id) {
      env->scopes[j] = env->scopes[j - 1];
      j--;
    }
    env->scopes[j] = key;
  }
}

static int copy_scope_binds(const brand_scope_t *src, brand_scope_t *dst) {
  uint32_t j;
  dst->scope_id = src->scope_id;
  dst->binds = NULL;
  dst->nbinds = 0;
  if (!src->nbinds)
    return 0;
  dst->binds = (rtype_t *)calloc(src->nbinds, sizeof(rtype_t));
  if (!dst->binds)
    return -1;
  for (j = 0; j < src->nbinds; j++) {
    if (clone_rtype(&src->binds[j], &dst->binds[j])) {
      dst->nbinds = j;
      return -1;
    }
  }
  dst->nbinds = src->nbinds;
  return 0;
}

static int ensure_brand_scope(brand_env_t *out, uint64_t sid,
                              brand_scope_t **target) {
  uint32_t j;
  brand_scope_t *ns_arr;
  for (j = 0; j < out->nscopes; j++) {
    if (out->scopes[j].scope_id == sid) {
      *target = &out->scopes[j];
      return 0;
    }
  }
  ns_arr = (brand_scope_t *)realloc(out->scopes,
                                    (out->nscopes + 1) * sizeof(brand_scope_t));
  if (!ns_arr)
    return -1;
  out->scopes = ns_arr;
  *target = &out->scopes[out->nscopes];
  memset(*target, 0, sizeof(**target));
  (*target)->scope_id = sid;
  out->nscopes++;
  return 0;
}

static void clear_scope_binds(brand_scope_t *target) {
  uint32_t j;
  for (j = 0; j < target->nbinds; j++)
    free_rtype(&target->binds[j]);
  free(target->binds);
  target->binds = NULL;
  target->nbinds = 0;
}

/* 1 type whose brand is still being read. dest is inside the brand of the
 * frame below, or the caller's result for the first frame. */
typedef struct {
  capnp_ptr_t scopes;
  capnp_ptr_t binds;
  rtype_t *dest;
  brand_env_t bld;
  uint32_t ns, si, nb, bj, ti;
} rs_frame_t;

/* 1 brand level reads a type, a brand, a scope list and a binding list,
 * at least 4 pointer words when no word repeats. */
static uint32_t rs_frame_max(const capnp_dyn_t *d) {
  uint64_t n = d->ptr_words / 4u;
  if (n < 512u)
    return 512u;
  return n > UINT32_MAX / 2u ? UINT32_MAX / 2u : (uint32_t)n;
}

/* Reads the list levels and the kind of 1 type. 0 is a finished dest,
 * 1 is a brand left for frame f, -1 is a failure. Each type read spends
 * 1 from bind_copies. */
static int rs_start(const capnp_ptr_t *typ, const brand_env_t *env,
                    rtype_t *dest, rs_frame_t *f) {
  capnp_ptr_t held = *typ, br, scopes;
  uint32_t lists = 0;
  uint16_t w;
  memset(dest, 0, sizeof(*dest));
  for (;;) {
    if (bind_copies != UINT32_MAX) {
      if (bind_copies == 0)
        return -1;
      bind_copies--;
    }
    if (held.kind != CAPNP_PK_STRUCT)
      return -1;
    /* The field type sits under the schema node, so its saved depth_left
     * is the remainder at that field. A chain of 10 flattened Wrap structs
     * reads the brand again and that remainder is 0. The binding would
     * stay AnyPointer, and flat_names_build would report that only struct
     * types can be flattened. Each type read starts with 1 reader budget.
     * The stored pointer is unchanged. */
    if (held.depth_left < CAPNP_DEFAULT_DEPTH_LIMIT)
      held.depth_left = CAPNP_DEFAULT_DEPTH_LIMIT;
    w = schema_u16(&held, 0);
    if (w != TY_LIST)
      break;
    if (++lists > TYPE_MAX_DEPTH)
      return -1;
    if (capnp_getp(&held, 0, &br) != CAPNP_OK || br.kind != CAPNP_PK_STRUCT)
      return -1;
    held = br;
  }
  if (w == TY_ANY) {
    uint16_t aw = schema_u16(&held, 8);
    if (aw == 1) { /* parameter */
      uint64_t sid = capnp_get_u64(&held, 16, 0);
      uint16_t pidx = capnp_get_u16(&held, 10, 0);
      if (env) {
        uint32_t i;
        for (i = 0; i < env->nscopes; i++) {
          if (env->scopes[i].scope_id == sid) {
            if (pidx < env->scopes[i].nbinds) {
              /* Only the JSON walk nests bindings this deep, so the
               * overflow reports as its spent budget. */
              if (lists > (uint32_t)UINT16_MAX -
                              env->scopes[i].binds[pidx].list_depth) {
                if (bind_copies != UINT32_MAX)
                  bind_copies = 0;
                return -1;
              }
              if (clone_rtype(&env->scopes[i].binds[pidx], dest))
                return -1;
              dest->list_depth = (uint16_t)(dest->list_depth + lists);
              return 0;
            }
            break;
          }
        }
      }
      dest->which = TY_ANY;
      dest->list_depth = (uint16_t)lists;
      return 0;
    }
    dest->which = TY_ANY;
    dest->any_kind = capnp_get_u16(&held, 10, 0);
    dest->list_depth = (uint16_t)lists;
    return 0;
  }
  dest->which = w;
  dest->list_depth = (uint16_t)lists;
  if (w != TY_STRUCT && w != TY_ENUM && w != TY_IFACE)
    return 0;
  dest->type_id = capnp_get_u64(&held, 8, 0);
  /* An absent brand is empty. Parent scopes are not copied onto it. */
  if (capnp_getp(&held, 0, &br) != CAPNP_OK || br.kind != CAPNP_PK_STRUCT)
    return 0;
  if (capnp_getp(&br, 0, &scopes) != CAPNP_OK || scopes.kind != CAPNP_PK_LIST)
    return 0;
  memset(f, 0, sizeof(*f));
  f->scopes = scopes;
  f->ns = capnp_list_len(&scopes);
  f->dest = dest;
  return 1;
}

/* The brand is the scopes named on this type.
 * A parent scope is copied only when this brand says inherit.
 * Other parent scopes stay off the key.
 * A lap around a cycle meets the same struct id and the same brand.
 * Bindings resolve against env, the brand of the struct that holds the
 * type. The frames live on the heap, so a nest of 1 brand per level of
 * the message needs no C stack. */
static int resolve_type_proto(const capnp_dyn_t *d, const capnp_ptr_t *typ,
                              const brand_env_t *env, rtype_t *out, int depth) {
  rs_frame_t local[8];
  rs_frame_t *fr = local;
  uint32_t sp = 0, cap = 8, max;
  int r;
  (void)depth;
  memset(out, 0, sizeof(*out));
  if (!typ || typ->kind != CAPNP_PK_STRUCT)
    return -1;
  r = rs_start(typ, env, out, &fr[0]);
  if (r <= 0) {
    if (r < 0)
      free_rtype(out);
    return r;
  }
  sp = 1;
  max = rs_frame_max(d);
  while (sp) {
    rs_frame_t *f = &fr[sp - 1];
    if (f->bj < f->nb) {
      capnp_ptr_t bnd, btype;
      uint32_t j = f->bj++;
      brand_scope_t *target = &f->bld.scopes[f->ti];
      rtype_t *slot = &target->binds[j];
      slot->which = TY_ANY;
      target->nbinds = j + 1;
      if (capnp_list_get_struct(&f->binds, j, &bnd) != CAPNP_OK)
        continue;
      if (schema_u16(&bnd, 0) != 1 || capnp_getp(&bnd, 0, &btype) != CAPNP_OK ||
          btype.kind != CAPNP_PK_STRUCT)
        continue;
      if (sp == cap) {
        uint32_t ncap = cap * 2u;
        rs_frame_t *nf;
        if (sp >= max)
          goto fail;
        if (ncap > max)
          ncap = max;
        nf = (rs_frame_t *)malloc((size_t)ncap * sizeof(*nf));
        if (!nf)
          goto fail;
        memcpy(nf, fr, (size_t)sp * sizeof(*nf));
        if (fr != local)
          free(fr);
        fr = nf;
        cap = ncap;
      }
      r = rs_start(&btype, env, slot, &fr[sp]);
      if (r < 0)
        goto fail;
      if (r > 0)
        sp++;
      continue;
    }
    if (f->si < f->ns) {
      capnp_ptr_t sc, binds;
      uint64_t sid;
      uint16_t swhich;
      uint32_t j, nb;
      brand_scope_t *target = NULL;
      if (capnp_list_get_struct(&f->scopes, f->si++, &sc) != CAPNP_OK)
        continue;
      sid = capnp_get_u64(&sc, 0, 0);
      swhich = schema_u16(&sc, 8);
      if (ensure_brand_scope(&f->bld, sid, &target))
        goto fail;
      f->ti = (uint32_t)(target - f->bld.scopes);
      if (swhich == 1) { /* inherit */
        clear_scope_binds(target);
        if (env) {
          for (j = 0; j < env->nscopes; j++) {
            if (env->scopes[j].scope_id != sid)
              continue;
            if (copy_scope_binds(&env->scopes[j], target))
              goto fail;
            break;
          }
        }
        continue;
      }
      if (capnp_getp(&sc, 0, &binds) != CAPNP_OK || binds.kind != CAPNP_PK_LIST)
        continue;
      nb = capnp_list_len(&binds);
      clear_scope_binds(target);
      if (nb > 0) {
        target->binds = (rtype_t *)calloc(nb, sizeof(rtype_t));
        if (!target->binds)
          goto fail;
      }
      f->binds = binds;
      f->nb = nb;
      f->bj = 0;
      continue;
    }
    if (brand_seal(&f->bld))
      goto fail;
    f->dest->brand = f->bld;
    memset(&f->bld, 0, sizeof(f->bld));
    sp--;
  }
  if (fr != local)
    free(fr);
  return 0;
fail:
  while (sp) {
    free_brand_build(&fr[sp - 1].bld);
    sp--;
  }
  if (fr != local)
    free(fr);
  free_rtype(out);
  memset(out, 0, sizeof(*out));
  return -1;
}

static int resolve_field_type(const capnp_dyn_t *d, const dyn_field_t *f,
                              const brand_env_t *env, rtype_t *out) {
  memset(out, 0, sizeof(*out));
  if (f->is_group) {
    out->which = TY_STRUCT;
    out->type_id = f->group_id;
    return clone_brand_env(env, &out->brand);
  }
  if (!f->has_type_proto)
    return -1;
  return resolve_type_proto(d, &f->type_proto, env, out, 0);
}

static void skip_spaces(const char **pp) {
  while (**pp && isspace((unsigned char)**pp))
    (*pp)++;
}

static int alias_type_id(capnp_dyn_t *d, const char *name, size_t len,
                         uint64_t *id);

static int parse_type_expr(const capnp_dyn_t *d, const char **pp, rtype_t *out,
                           int depth) {
  char *name __attribute__((cleanup(free_charp))) = NULL;
  const char *start;
  size_t nlen;
  int r;
  memset(out, 0, sizeof(*out));
  if (depth > TYPE_MAX_DEPTH)
    return -1;
  skip_spaces(pp);
  if (**pp == '.')
    (*pp)++;
  start = *pp;
  while (**pp && (isalnum((unsigned char)**pp) || **pp == '_' || **pp == '.'))
    (*pp)++;
  nlen = (size_t)(*pp - start);
  if (!nlen)
    return -1;
  name = (char *)malloc(nlen + 1u);
  if (!name)
    return -2;
  memcpy(name, start, nlen);
  name[nlen] = 0;
  skip_spaces(pp);
  if (strcmp(name, "Void") == 0) {
    out->which = TY_VOID;
    return 0;
  }
  if (strcmp(name, "Bool") == 0) {
    out->which = TY_BOOL;
    return 0;
  }
  if (strcmp(name, "Int8") == 0) {
    out->which = TY_I8;
    return 0;
  }
  if (strcmp(name, "Int16") == 0) {
    out->which = TY_I16;
    return 0;
  }
  if (strcmp(name, "Int32") == 0) {
    out->which = TY_I32;
    return 0;
  }
  if (strcmp(name, "Int64") == 0) {
    out->which = TY_I64;
    return 0;
  }
  if (strcmp(name, "UInt8") == 0) {
    out->which = TY_U8;
    return 0;
  }
  if (strcmp(name, "UInt16") == 0) {
    out->which = TY_U16;
    return 0;
  }
  if (strcmp(name, "UInt32") == 0) {
    out->which = TY_U32;
    return 0;
  }
  if (strcmp(name, "UInt64") == 0) {
    out->which = TY_U64;
    return 0;
  }
  if (strcmp(name, "Float32") == 0) {
    out->which = TY_F32;
    return 0;
  }
  if (strcmp(name, "Float64") == 0) {
    out->which = TY_F64;
    return 0;
  }
  if (strcmp(name, "Text") == 0) {
    out->which = TY_TEXT;
    return 0;
  }
  if (strcmp(name, "Data") == 0) {
    out->which = TY_DATA;
    return 0;
  }
  if (strcmp(name, "AnyPointer") == 0) {
    out->which = TY_ANY;
    out->any_kind = 0;
    return 0;
  }
  if (strcmp(name, "AnyStruct") == 0) {
    out->which = TY_ANY;
    out->any_kind = 1;
    return 0;
  }
  if (strcmp(name, "AnyList") == 0) {
    out->which = TY_ANY;
    out->any_kind = 2;
    return 0;
  }
  if (strcmp(name, "Capability") == 0) {
    out->which = TY_ANY;
    out->any_kind = 3;
    return 0;
  }
  if (strcmp(name, "List") == 0) {
    if (**pp != '(')
      return -1;
    (*pp)++;
    r = parse_type_expr(d, pp, out, depth + 1);
    if (r)
      return r;
    skip_spaces(pp);
    if (**pp != ')') {
      free_rtype(out);
      return -1;
    }
    (*pp)++;
    out->list_depth++;
    return 0;
  }
  {
    dyn_struct_t *st = NULL;
    dyn_enum_t *en = NULL;
    uint64_t id;
    if (alias_type_id((capnp_dyn_t *)d, name, nlen, &id) == 0) {
      st = find_struct_id(d, id);
      en = st ? NULL : find_enum_id((capnp_dyn_t *)d, id);
    }
    if (!st && !en) {
      st = find_struct_by_simple_name(d, name);
      en = st ? NULL : find_enum_by_simple_name(d, name);
    }
    if (!st && !en)
      return -1;
    if (en) {
      out->which = TY_ENUM;
      out->type_id = en->id;
      return 0;
    }
    out->which = TY_STRUCT;
    out->type_id = st->id;
    if (**pp == '(') {
      brand_env_t bld;
      brand_scope_t *sc;
      uint32_t cap = 4, nb = 0;
      (*pp)++;
      memset(&bld, 0, sizeof(bld));
      bld.scopes = (brand_scope_t *)calloc(1, sizeof(brand_scope_t));
      if (!bld.scopes)
        return -2;
      bld.nscopes = 1;
      sc = &bld.scopes[0];
      sc->scope_id = st->id;
      sc->binds = (rtype_t *)calloc(cap, sizeof(rtype_t));
      if (!sc->binds) {
        free_brand_build(&bld);
        return -2;
      }
      skip_spaces(pp);
      while (**pp && **pp != ')') {
        if (nb == cap) {
          rtype_t *nb_arr =
              (rtype_t *)realloc(sc->binds, (cap * 2) * sizeof(rtype_t));
          if (!nb_arr) {
            sc->nbinds = nb;
            free_brand_build(&bld);
            return -2;
          }
          memset(nb_arr + cap, 0, cap * sizeof(rtype_t));
          sc->binds = nb_arr;
          cap *= 2;
        }
        r = parse_type_expr(d, pp, &sc->binds[nb], depth + 1);
        if (r) {
          sc->nbinds = nb;
          free_brand_build(&bld);
          return r;
        }
        nb++;
        skip_spaces(pp);
        if (**pp == ',') {
          (*pp)++;
          skip_spaces(pp);
        } else if (**pp != ')') {
          sc->nbinds = nb;
          free_brand_build(&bld);
          return -1;
        }
      }
      sc->nbinds = nb;
      if (**pp != ')') {
        free_brand_build(&bld);
        return -1;
      }
      (*pp)++;
      if (brand_seal(&bld))
        return -2;
      out->brand = bld;
    }
    return 0;
  }
}

static int resolve_root_type_name(const capnp_dyn_t *d, const char *type_name,
                                  rtype_t *out, dyn_struct_t **st_out) {
  const char *p = type_name;
  dyn_struct_t *st;
  int r;
  if (!type_name)
    return CAPNP_ERR_KIND;
  r = parse_type_expr(d, &p, out, 0);
  if (r)
    return r == -2 ? CAPNP_ERR_ALLOC : CAPNP_ERR_KIND;
  skip_spaces(&p);
  if (*p != 0 || out->list_depth != 0 || out->which != TY_STRUCT) {
    free_rtype(out);
    return CAPNP_ERR_KIND;
  }
  st = find_struct_id(d, out->type_id);
  if (!st) {
    free_rtype(out);
    return CAPNP_ERR_KIND;
  }
  /* A group has no pointer. Every codec that takes a root schema stops
   * here, before it writes. */
  if (st->is_group) {
    dyn_set_err((capnp_dyn_t *)d,
                "expected !schema.getProto().getStruct().getIsGroup(); "
                "Cannot form pointer to group type.");
    free_rtype(out);
    return CAPNP_ERR_KIND;
  }
  *st_out = st;
  return CAPNP_OK;
}

static int struct_which(const capnp_ptr_t *s, const dyn_struct_t *st,
                        uint16_t *out) {
  if (!st->disc_count) {
    *out = 0xffff;
    return CAPNP_OK;
  }
  *out = s && s->kind == CAPNP_PK_STRUCT ? capnp_get_u16(s, st->disc_byte, 0) : 0;
  return CAPNP_OK;
}

static int logical_bits_for_type(const capnp_ptr_t *s, const dyn_field_t *f,
                                 uint16_t which, uint64_t *out) {
  uint32_t b = data_byte(which, f->offset);
  uint64_t wire = 0;
  if (s && s->kind == CAPNP_PK_STRUCT) {
    switch (which) {
    case TY_BOOL:
      wire = (uint64_t)capnp_get_bool(s, f->offset, 0);
      break;
    case TY_I8:
    case TY_U8:
      wire = capnp_get_u8(s, b, 0);
      break;
    case TY_I16:
    case TY_U16:
    case TY_ENUM:
      wire = capnp_get_u16(s, b, 0);
      break;
    case TY_I32:
    case TY_U32:
    case TY_F32:
      wire = capnp_get_u32(s, b, 0);
      break;
    case TY_I64:
    case TY_U64:
    case TY_F64:
      wire = capnp_get_u64(s, b, 0);
      break;
    default:
      return CAPNP_ERR_KIND;
    }
  }
  *out = wire ^ f->def_bits;
  return CAPNP_OK;
}

static int64_t sext(uint64_t bits, uint16_t which) {
  switch (which) {
  case TY_I8:
    return (int8_t)bits;
  case TY_I16:
    return (int16_t)bits;
  case TY_I32:
    return (int32_t)bits;
  default:
    return (int64_t)bits;
  }
}

static int lookup_active(const capnp_dyn_t *d, const capnp_ptr_t *s,
                         const char *type_name, const char *field,
                         dyn_struct_t **st, dyn_field_t **f, rtype_t *ft) {
  rtype_t rt;
  uint16_t active = 0xffff;
  int rc;
  if (!type_name || !field)
    return CAPNP_ERR_ARG;
  rc = resolve_root_type_name(d, type_name, &rt, st);
  if (rc != CAPNP_OK)
    return rc;
  *f = find_field(*st, field);
  if (!*f) {
    free_rtype(&rt);
    return CAPNP_ERR_KIND;
  }
  if ((*f)->disc != 0xffff && (*st)->disc_count) {
    struct_which(s, *st, &active);
    if ((*f)->disc != active) {
      free_rtype(&rt);
      return CAPNP_ERR_KIND;
    }
  }
  if (resolve_field_type(d, *f, &rt.brand, ft)) {
    free_rtype(&rt);
    return CAPNP_ERR_KIND;
  }
  free_rtype(&rt);
  return CAPNP_OK;
}

int capnp_dyn_which(const capnp_dyn_t *d, const capnp_ptr_t *s,
                    const char *type_name, const char **out) {
  rtype_t rt;
  dyn_struct_t *st;
  uint16_t active = 0xffff;
  uint32_t i;
  int rc;
  if (!d || !s || !type_name || !out)
    return CAPNP_ERR_ARG;
  dyn_call_begin(d);
  rc = resolve_root_type_name(d, type_name, &rt, &st);
  if (rc != CAPNP_OK)
    return rc;
  free_rtype(&rt);
  if (!st->disc_count)
    return CAPNP_ERR_KIND;
  struct_which(s, st, &active);
  for (i = 0; i < st->nfields; i++) {
    if (st->fields[i].disc != 0xffff && st->fields[i].disc == active) {
      *out = st->fields[i].name;
      return CAPNP_OK;
    }
  }
  return CAPNP_ERR_KIND;
}

int capnp_dyn_get_bool(const capnp_dyn_t *d, const capnp_ptr_t *s,
                       const char *type_name, const char *field, int *out) {
  dyn_struct_t *st;
  dyn_field_t *f;
  rtype_t ft;
  uint64_t bits;
  int rc;
  if (!d || !s || !out)
    return CAPNP_ERR_ARG;
  dyn_call_begin(d);
  rc = lookup_active(d, s, type_name, field, &st, &f, &ft);
  if (rc)
    return rc;
  if (ft.list_depth != 0 || ft.which != TY_BOOL) {
    free_rtype(&ft);
    return CAPNP_ERR_KIND;
  }
  rc = logical_bits_for_type(s, f, ft.which, &bits);
  free_rtype(&ft);
  if (rc)
    return rc;
  *out = bits != 0;
  return CAPNP_OK;
}

int capnp_dyn_get_i64(const capnp_dyn_t *d, const capnp_ptr_t *s,
                      const char *type_name, const char *field, int64_t *out) {
  dyn_struct_t *st;
  dyn_field_t *f;
  rtype_t ft;
  uint64_t bits;
  int rc;
  if (!d || !s || !out)
    return CAPNP_ERR_ARG;
  dyn_call_begin(d);
  rc = lookup_active(d, s, type_name, field, &st, &f, &ft);
  if (rc)
    return rc;
  if (ft.list_depth != 0 ||
      (ft.which != TY_I8 && ft.which != TY_I16 && ft.which != TY_I32 &&
       ft.which != TY_I64 && ft.which != TY_U8 && ft.which != TY_U16 &&
       ft.which != TY_U32 && ft.which != TY_U64 && ft.which != TY_ENUM)) {
    free_rtype(&ft);
    return CAPNP_ERR_KIND;
  }
  rc = logical_bits_for_type(s, f, ft.which, &bits);
  if (rc == CAPNP_OK)
    *out = sext(bits, ft.which);
  free_rtype(&ft);
  return rc;
}

int capnp_dyn_get_u64(const capnp_dyn_t *d, const capnp_ptr_t *s,
                      const char *type_name, const char *field, uint64_t *out) {
  dyn_struct_t *st;
  dyn_field_t *f;
  rtype_t ft;
  uint64_t bits;
  int rc;
  if (!d || !s || !out)
    return CAPNP_ERR_ARG;
  dyn_call_begin(d);
  rc = lookup_active(d, s, type_name, field, &st, &f, &ft);
  if (rc)
    return rc;
  if (ft.list_depth != 0 ||
      (ft.which != TY_U8 && ft.which != TY_U16 && ft.which != TY_U32 &&
       ft.which != TY_U64 && ft.which != TY_ENUM && ft.which != TY_I8 &&
       ft.which != TY_I16 && ft.which != TY_I32 && ft.which != TY_I64)) {
    free_rtype(&ft);
    return CAPNP_ERR_KIND;
  }
  rc = logical_bits_for_type(s, f, ft.which, &bits);
  free_rtype(&ft);
  if (rc)
    return rc;
  *out = bits;
  return CAPNP_OK;
}

int capnp_dyn_get_f64(const capnp_dyn_t *d, const capnp_ptr_t *s,
                      const char *type_name, const char *field, double *out) {
  dyn_struct_t *st;
  dyn_field_t *f;
  rtype_t ft;
  uint64_t bits;
  int rc;
  if (!d || !s || !out)
    return CAPNP_ERR_ARG;
  dyn_call_begin(d);
  rc = lookup_active(d, s, type_name, field, &st, &f, &ft);
  if (rc)
    return rc;
  if (ft.list_depth != 0 || (ft.which != TY_F32 && ft.which != TY_F64)) {
    free_rtype(&ft);
    return CAPNP_ERR_KIND;
  }
  rc = logical_bits_for_type(s, f, ft.which, &bits);
  if (rc == CAPNP_OK) {
    if (ft.which == TY_F32) {
      uint32_t u = (uint32_t)bits;
      float fv;
      memcpy(&fv, &u, sizeof(fv));
      *out = (double)fv;
    } else {
      memcpy(out, &bits, sizeof(*out));
    }
  }
  free_rtype(&ft);
  return rc;
}

/* C++ readTextPointer and readDataPointer do not check the nesting limit,
 * so a Text or Data field reads even where a struct could not. */
static int getp_blob(const capnp_ptr_t *s, uint16_t idx, capnp_ptr_t *out) {
  capnp_ptr_t holder = *s;
  if (holder.depth_left < 1)
    holder.depth_left = 1;
  return capnp_getp(&holder, idx, out);
}

static int list_fits(const capnp_ptr_t *l, int want);
static int elem_esize(const rtype_t *elem);

/* The kind checks DynamicStruct::Reader::get makes through the layout
 * readers before it returns a pointer field. */
static int ptr_fits_type(const capnp_ptr_t *p, const rtype_t *ft) {
  rtype_t elem;
  if (p->kind == CAPNP_PK_NULL)
    return 1;
  if (ft->list_depth > 0) {
    elem = *ft;
    elem.list_depth--;
    return p->kind == CAPNP_PK_LIST && list_fits(p, elem_esize(&elem));
  }
  switch (ft->which) {
  case TY_TEXT:
  case TY_DATA:
    return p->kind == CAPNP_PK_LIST && p->esize == CAPNP_SZ_BYTE;
  case TY_STRUCT:
    return p->kind == CAPNP_PK_STRUCT;
  case TY_IFACE:
    return p->kind == CAPNP_PK_CAP;
  case TY_ANY:
    if (ft->any_kind == 1)
      return p->kind == CAPNP_PK_STRUCT;
    if (ft->any_kind == 2)
      return p->kind == CAPNP_PK_LIST;
    if (ft->any_kind == 3)
      return p->kind == CAPNP_PK_CAP;
    return 1;
  default:
    return 1;
  }
}

int capnp_dyn_get_text(const capnp_dyn_t *d, const capnp_ptr_t *s,
                       const char *type_name, const char *field,
                       const char **out, size_t *len) {
  dyn_struct_t *st;
  dyn_field_t *f;
  rtype_t ft;
  capnp_ptr_t p;
  int rc;
  if (!d || !s || !out)
    return CAPNP_ERR_ARG;
  dyn_call_begin(d);
  rc = lookup_active(d, s, type_name, field, &st, &f, &ft);
  if (rc)
    return rc;
  if (ft.list_depth != 0 || ft.which != TY_TEXT) {
    free_rtype(&ft);
    return CAPNP_ERR_KIND;
  }
  free_rtype(&ft);
  rc = getp_blob(s, (uint16_t)f->offset, &p);
  if (rc)
    return rc;
  if (p.kind != CAPNP_PK_NULL)
    return capnp_get_text(s, (uint16_t)f->offset, out, len);
  if (f->has_def_val && capnp_get_u16(&f->def_val, 0, 0xffff) == TY_TEXT) {
    if (capnp_getp(&f->def_val, 0, &p) == CAPNP_OK && p.kind != CAPNP_PK_NULL)
      return capnp_get_text(&f->def_val, 0, out, len);
  }
  *out = "";
  if (len)
    *len = 0;
  return CAPNP_OK;
}

int capnp_dyn_get_ptr(const capnp_dyn_t *d, const capnp_ptr_t *s,
                      const char *type_name, const char *field,
                      capnp_ptr_t *out) {
  dyn_struct_t *st;
  dyn_field_t *f;
  rtype_t ft;
  capnp_ptr_t p;
  int rc;
  if (!d || !s || !out)
    return CAPNP_ERR_ARG;
  dyn_call_begin(d);
  rc = lookup_active(d, s, type_name, field, &st, &f, &ft);
  if (rc)
    return rc;
  if (f->is_group) {
    free_rtype(&ft);
    *out = *s;
    return CAPNP_OK;
  }
  if (ft.list_depth == 0 && !is_ptr_type(ft.which)) {
    free_rtype(&ft);
    return CAPNP_ERR_KIND;
  }
  if (ft.list_depth == 0 && (ft.which == TY_TEXT || ft.which == TY_DATA))
    rc = getp_blob(s, (uint16_t)f->offset, &p);
  else
    rc = capnp_getp(s, (uint16_t)f->offset, &p);
  if (rc == CAPNP_OK && !ptr_fits_type(&p, &ft))
    rc = CAPNP_ERR_KIND;
  free_rtype(&ft);
  if (rc != CAPNP_OK)
    return rc;
  if (p.kind == CAPNP_PK_NULL && f->has_def_val) {
    uint16_t vw = capnp_get_u16(&f->def_val, 0, 0xffff);
    if (vw == TY_STRUCT || vw == TY_LIST || vw == TY_ANY || vw == TY_TEXT ||
        vw == TY_DATA) {
      capnp_ptr_t dp;
      if (capnp_getp(&f->def_val, 0, &dp) == CAPNP_OK &&
          dp.kind != CAPNP_PK_NULL) {
        *out = dp;
        return CAPNP_OK;
      }
    }
  }
  *out = p;
  return CAPNP_OK;
}
/* --- Float and string formatting (KJ DoubleToBuffer / FloatToBuffer / encodeCEscape) --- */

static void remove_plus(char *buf) {
  char *p;
  while ((p = strchr(buf, '+')) != NULL)
    memmove(p, p + 1, strlen(p + 1) + 1);
}

static void fmt_f64(double value, char *buf, size_t n) {
  volatile double parsed;
  if (isnan(value)) {
    snprintf(buf, n, "nan");
    return;
  }
  if (isinf(value)) {
    snprintf(buf, n, value < 0 ? "-inf" : "inf");
    return;
  }
  snprintf(buf, n, "%.*g", DBL_DIG, value);
  parsed = strtod(buf, NULL);
  if (parsed != value)
    snprintf(buf, n, "%.*g", DBL_DIG + 2, value);
  remove_plus(buf);
}

static void fmt_f32(float value, char *buf, size_t n) {
  char *endp = NULL;
  float parsed;
  if (isnan(value)) {
    snprintf(buf, n, "nan");
    return;
  }
  if (isinf(value)) {
    snprintf(buf, n, value < 0 ? "-inf" : "inf");
    return;
  }
  snprintf(buf, n, "%.*g", FLT_DIG, value);
  errno = 0;
  parsed = strtof(buf, &endp);
  if (!buf[0] || (endp && *endp != 0) || errno != 0 || parsed != value)
    snprintf(buf, n, "%.*g", FLT_DIG + 2, value);
  remove_plus(buf);
}

static int quote_text_capnp(buf_t *b, const uint8_t *s, size_t n, int is_binary) {
  size_t i;
  if (buf_ch(b, '"'))
    return -1;
  for (i = 0; i < n; i++) {
    uint8_t c = s[i];
    switch (c) {
    case '\a':
      if (buf_str(b, "\\a"))
        return -1;
      break;
    case '\b':
      if (buf_str(b, "\\b"))
        return -1;
      break;
    case '\f':
      if (buf_str(b, "\\f"))
        return -1;
      break;
    case '\n':
      if (buf_str(b, "\\n"))
        return -1;
      break;
    case '\r':
      if (buf_str(b, "\\r"))
        return -1;
      break;
    case '\t':
      if (buf_str(b, "\\t"))
        return -1;
      break;
    case '\v':
      if (buf_str(b, "\\v"))
        return -1;
      break;
    case '\'':
      if (buf_str(b, "\\'"))
        return -1;
      break;
    case '\"':
      if (buf_str(b, "\\\""))
        return -1;
      break;
    case '\\':
      if (buf_str(b, "\\\\"))
        return -1;
      break;
    default:
      if (c < 0x20 || c == 0x7f || (is_binary && c > 0x7f)) {
        char oct[5];
        oct[0] = '\\';
        oct[1] = (char)('0' + (c / 64));
        oct[2] = (char)('0' + ((c / 8) % 8));
        oct[3] = (char)('0' + (c % 8));
        oct[4] = 0;
        if (buf_add(b, oct, 4))
          return -1;
      } else if (buf_ch(b, (char)c)) {
        return -1;
      }
      break;
    }
  }
  return buf_ch(b, '"');
}

static int quote_json_string(buf_t *b, const char *s, size_t n) {
  static const char hex[] = "0123456789abcdef";
  size_t i;
  if (buf_ch(b, '"'))
    return -1;
  for (i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    switch (c) {
    case '\"':
      if (buf_str(b, "\\\""))
        return -1;
      break;
    case '\\':
      if (buf_str(b, "\\\\"))
        return -1;
      break;
    case '\b':
      if (buf_str(b, "\\b"))
        return -1;
      break;
    case '\f':
      if (buf_str(b, "\\f"))
        return -1;
      break;
    case '\n':
      if (buf_str(b, "\\n"))
        return -1;
      break;
    case '\r':
      if (buf_str(b, "\\r"))
        return -1;
      break;
    case '\t':
      if (buf_str(b, "\\t"))
        return -1;
      break;
    default:
      if (c < 0x20) {
        char u[7];
        u[0] = '\\';
        u[1] = 'u';
        u[2] = '0';
        u[3] = '0';
        u[4] = hex[c / 16];
        u[5] = hex[c % 16];
        u[6] = 0;
        if (buf_add(b, u, 6))
          return -1;
      } else if (buf_ch(b, (char)c)) {
        return -1;
      }
      break;
    }
  }
  return buf_ch(b, '"');
}

static int encode_base64(buf_t *b, const uint8_t *data, size_t len) {
  static const char tbl[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t i = 0;
  if (buf_ch(b, '"'))
    return -1;
  while (i + 3 <= len) {
    uint32_t v = ((uint32_t)data[i] << 16) | ((uint32_t)data[i + 1] << 8) |
                 (uint32_t)data[i + 2];
    char out[4];
    out[0] = tbl[(v >> 18) & 0x3f];
    out[1] = tbl[(v >> 12) & 0x3f];
    out[2] = tbl[(v >> 6) & 0x3f];
    out[3] = tbl[v & 0x3f];
    if (buf_add(b, out, 4))
      return -1;
    i += 3;
  }
  if (len - i == 1) {
    uint32_t v = (uint32_t)data[i] << 16;
    char out[4];
    out[0] = tbl[(v >> 18) & 0x3f];
    out[1] = tbl[(v >> 12) & 0x3f];
    out[2] = '=';
    out[3] = '=';
    if (buf_add(b, out, 4))
      return -1;
  } else if (len - i == 2) {
    uint32_t v = ((uint32_t)data[i] << 16) | ((uint32_t)data[i + 1] << 8);
    char out[4];
    out[0] = tbl[(v >> 18) & 0x3f];
    out[1] = tbl[(v >> 12) & 0x3f];
    out[2] = tbl[(v >> 6) & 0x3f];
    out[3] = '=';
    if (buf_add(b, out, 4))
      return -1;
  }
  return buf_ch(b, '"');
}

static int encode_hex(buf_t *b, const uint8_t *data, size_t len) {
  static const char hex[] = "0123456789abcdef";
  size_t i;
  if (buf_ch(b, '"'))
    return -1;
  for (i = 0; i < len; i++) {
    char pair[2];
    pair[0] = hex[data[i] >> 4];
    pair[1] = hex[data[i] & 0x0f];
    if (buf_add(b, pair, 2))
      return -1;
  }
  return buf_ch(b, '"');
}

/* --- Text encoder (KJ stringify / prettyPrint) --- */

enum { TMODE_BARE = 0, TMODE_PREFIXED = 1 };

/* Pieces of a struct or list, written straight into the output buffer.
 * prettyPrint puts them on 1 line when each is at most 24 bytes without
 * a newline (and a record's total is at most 64), else 1 per line. Until
 * that is known, each piece follows a gap the size of its multi-line
 * separator, so the separators fill the gaps in place, or the short
 * pieces move left over them. A piece is never copied once it is known
 * to be long, so encoding is linear in the output size. */
enum { TLAY_UNDECIDED = 0, TLAY_INLINE = 1, TLAY_MULTI = 2 };

/* Lengths of the pieces of an undecided layout. A longer piece decides
 * it, so each fits in a byte, and the pieces sit one gap apart from
 * `start`, so their offsets follow from the lengths. Most structs and
 * lists have at most LAY_SMALL pieces and need no allocation. */
enum { LAY_SMALL = 16 };

typedef struct {
  uint8_t *heap;
  uint32_t cap;
  uint8_t small[LAY_SMALL];
} lay_lens_t;

static uint8_t *lay_lens(lay_lens_t *l) {
  return l->heap ? l->heap : l->small;
}

static int lay_lens_push(lay_lens_t *l, uint32_t i, size_t len) {
  if (!l->heap && i < LAY_SMALL) {
    l->small[i] = (uint8_t)len;
    return 0;
  }
  if (!l->heap || i == l->cap) {
    uint32_t ncap = l->heap ? l->cap : 2u * LAY_SMALL;
    uint8_t *p;
    if (ncap > UINT32_MAX / 2u) {
      encode_oom = 1;
      return -1;
    }
    ncap *= 2u;
    p = (uint8_t *)realloc(l->heap, ncap);
    if (!p) {
      encode_oom = 1;
      return -1;
    }
    if (!l->heap)
      memcpy(p, l->small, LAY_SMALL);
    l->heap = p;
    l->cap = ncap;
  }
  l->heap[i] = (uint8_t)len;
  return 0;
}

typedef struct {
  lay_lens_t lens;
  uint32_t count;
  size_t start;
  size_t cur;
  size_t total;
  int state;
  int indent;
  int mode;
  int is_record;
} tlay_t;

static void tlay_init(tlay_t *t, int indent, int mode, int is_record) {
  t->lens.heap = NULL;
  t->lens.cap = 0;
  t->count = 0;
  t->start = 0;
  t->cur = 0;
  t->total = 0;
  t->state = indent == 0 ? TLAY_INLINE : TLAY_UNDECIDED;
  t->indent = indent;
  t->mode = mode;
  t->is_record = is_record;
}

static void tlay_free(tlay_t *t) {
  free(t->lens.heap);
  t->lens.heap = NULL;
}

static size_t tlay_sep_len(const tlay_t *t, uint32_t i) {
  size_t ind = (size_t)t->indent * 2u;
  if (i > 0)
    return 2u + ind;
  return t->mode == TMODE_BARE ? 1u : 1u + ind;
}

static void tlay_write_sep(const tlay_t *t, uint32_t i, char *at) {
  size_t ind = (size_t)t->indent * 2u;
  if (i > 0) {
    at[0] = ',';
    at[1] = '\n';
    memset(at + 2, ' ', ind);
  } else if (t->mode == TMODE_BARE) {
    at[0] = ' ';
  } else {
    at[0] = '\n';
    memset(at + 1, ' ', ind);
  }
}

static int buf_room(buf_t *b, size_t n) {
  if (buf_reserve(b, n))
    return -1;
  memset(b->data + b->n, ' ', n);
  COUNT_COPIED(n);
  b->n += n;
  b->data[b->n] = 0;
  return 0;
}

static int tlay_open(buf_t *b, tlay_t *t) {
  if (t->count == 0)
    t->start = b->n;
  if (t->state == TLAY_INLINE) {
    if (t->count > 0 && buf_str(b, ", "))
      return -1;
  } else if (buf_room(b, tlay_sep_len(t, t->count))) {
    return -1;
  } else if (t->state == TLAY_MULTI) {
    tlay_write_sep(t, t->count, b->data + b->n - tlay_sep_len(t, t->count));
  }
  t->cur = b->n;
  return 0;
}

static int tlay_close(buf_t *b, tlay_t *t) {
  size_t len = b->n - t->cur, at;
  const uint8_t *lens;
  uint32_t i;
  if (t->state == TLAY_UNDECIDED) {
    t->total += len;
    if (len > 24 || memchr(b->data + t->cur, '\n', len) != NULL ||
        (t->is_record && t->total > 64)) {
      lens = lay_lens(&t->lens);
      at = t->start;
      for (i = 0; i <= t->count; i++) {
        tlay_write_sep(t, i, b->data + at);
        if (i < t->count)
          at += tlay_sep_len(t, i) + lens[i];
      }
      t->state = TLAY_MULTI;
    } else if (lay_lens_push(&t->lens, t->count, len)) {
      return -1;
    }
  }
  t->count++;
  return 0;
}

static int tlay_finish(buf_t *b, tlay_t *t) {
  const uint8_t *lens;
  size_t w, r;
  uint32_t i;
  if (t->count == 0)
    return 0;
  if (t->state == TLAY_MULTI)
    return buf_ch(b, ' ');
  if (t->state == TLAY_INLINE)
    return 0;
  lens = lay_lens(&t->lens);
  w = r = t->start;
  for (i = 0; i < t->count; i++) {
    if (i > 0) {
      memcpy(b->data + w, ", ", 2);
      w += 2;
    }
    r += tlay_sep_len(t, i);
    memmove(b->data + w, b->data + r, lens[i]);
    COUNT_COPIED(lens[i]);
    w += lens[i];
    r += lens[i];
  }
  b->n = w;
  b->data[w] = 0;
  return 0;
}

/* First reader error met while encoding. A corrupt pointer reads as
 * null so the walk can go on, and the public encoder then fails with
 * this code, as `capnp convert` fails after printing defaults. */
static _Thread_local int encode_wire_err;
/* Set when the walk met a segment that is not there to read, which
 * `capnp convert` cannot recover from. */
static _Thread_local int encode_io_err;
/* Set by capnp_dyn_encode_recover. `capnp` has no capability context, so
 * reading any capability fails there and ends the conversion. */
static _Thread_local int encode_no_caps;
static _Thread_local int encode_cap_err;
#define NO_CAP_CONTEXT_ERR                                                   \
  "capnp/layout.c++:2226: failed: expected brokenCapFactory != nullptr [0 " \
  "!= nullptr]; Trying to read capabilities without ever having created a " \
  "capability context.  To read capabilities from a message, you must "     \
  "imbue it with CapReaderContext, or use the Cap'n Proto RPC system."

static void note_wire(int rc) {
  if (rc == CAPNP_ERR_IO)
    encode_io_err = 1;
  if (rc != CAPNP_OK && encode_wire_err == CAPNP_OK)
    encode_wire_err = rc;
}

static void null_ptr(capnp_ptr_t *p) {
  memset(p, 0, sizeof(*p));
  p->kind = CAPNP_PK_NULL;
}

static void enc_getp(const capnp_ptr_t *s, uint16_t idx, capnp_ptr_t *out) {
  int rc;
  null_ptr(out);
  if (!s || s->kind != CAPNP_PK_STRUCT)
    return;
  rc = capnp_getp(s, idx, out);
  if (rc != CAPNP_OK) {
    note_wire(rc);
    null_ptr(out);
  }
}

static void enc_expect_struct(capnp_ptr_t *p) {
  if (p->kind != CAPNP_PK_NULL && p->kind != CAPNP_PK_STRUCT) {
    note_wire(CAPNP_ERR_KIND);
    null_ptr(p);
  }
}

static int elem_esize(const rtype_t *elem) {
  if (elem->list_depth > 0)
    return CAPNP_SZ_PTR;
  switch (elem->which) {
  case TY_VOID:
    return CAPNP_SZ_VOID;
  case TY_BOOL:
    return CAPNP_SZ_BIT;
  case TY_I8:
  case TY_U8:
    return CAPNP_SZ_BYTE;
  case TY_I16:
  case TY_U16:
  case TY_ENUM:
    return CAPNP_SZ_TWO;
  case TY_I32:
  case TY_U32:
  case TY_F32:
    return CAPNP_SZ_FOUR;
  case TY_I64:
  case TY_U64:
  case TY_F64:
    return CAPNP_SZ_EIGHT;
  case TY_STRUCT:
    return CAPNP_SZ_COMPOSITE;
  default:
    return CAPNP_SZ_PTR;
  }
}

static uint32_t esize_data_bits(int es) {
  static const uint32_t bits[] = {0, 1, 8, 16, 32, 64, 0, 0};
  return bits[es & 7];
}

/* readListPointer's element checks: a wider element reads as its low
 * bytes, a narrower one or a bit list read as anything else fails. */
static int list_fits(const capnp_ptr_t *l, int want) {
  if (l->esize == CAPNP_SZ_COMPOSITE) {
    if (want == CAPNP_SZ_BIT)
      return 0;
    if (want == CAPNP_SZ_PTR)
      return l->pwords > 0;
    if (want != CAPNP_SZ_VOID && want != CAPNP_SZ_COMPOSITE)
      return l->dwords > 0;
    return 1;
  }
  if (l->esize == CAPNP_SZ_BIT && want != CAPNP_SZ_BIT)
    return 0;
  if (want == CAPNP_SZ_COMPOSITE)
    return 1;
  if (esize_data_bits(want) > esize_data_bits(l->esize))
    return 0;
  return want != CAPNP_SZ_PTR || l->esize == CAPNP_SZ_PTR;
}

static void enc_expect_cap(capnp_ptr_t *p) {
  if (encode_no_caps)
    encode_cap_err = 1;
  if (p->kind != CAPNP_PK_NULL && p->kind != CAPNP_PK_CAP) {
    note_wire(CAPNP_ERR_KIND);
    null_ptr(p);
  }
}

static void enc_expect_list(capnp_ptr_t *p, const rtype_t *elem) {
  if (p->kind == CAPNP_PK_NULL)
    return;
  if (p->kind != CAPNP_PK_LIST || !list_fits(p, elem_esize(elem))) {
    note_wire(CAPNP_ERR_KIND);
    null_ptr(p);
  }
}

static void enc_expect_struct_list(capnp_ptr_t *p) {
  if (p->kind == CAPNP_PK_NULL)
    return;
  if (p->kind != CAPNP_PK_LIST || !list_fits(p, CAPNP_SZ_COMPOSITE)) {
    note_wire(CAPNP_ERR_KIND);
    null_ptr(p);
  }
}

static void enc_get_text(const capnp_ptr_t *s, uint16_t idx, const char **t,
                         size_t *tn) {
  int rc;
  *t = "";
  *tn = 0;
  if (!s || s->kind != CAPNP_PK_STRUCT)
    return;
  rc = capnp_get_text(s, idx, t, tn);
  if (rc != CAPNP_OK) {
    note_wire(rc);
    *t = "";
    *tn = 0;
  }
}

/* Pointer element of a list. List(List) and List(AnyPointer) use
 * getPointerElement, including when the wire list is a composite upgrade
 * of a pointer list. That read does not call getStructElement. */
static void enc_list_ptr(const capnp_ptr_t *list, uint32_t i,
                         capnp_ptr_t *out) {
  int rc;
  null_ptr(out);
  rc = capnp_list_follow_elem(list, i, out);
  if (rc != CAPNP_OK) {
    note_wire(rc);
    null_ptr(out);
  }
}

static void enc_list_struct(const capnp_ptr_t *list, uint32_t i,
                            capnp_ptr_t *out) {
  int rc = capnp_list_get_struct(list, i, out);
  if (rc != CAPNP_OK) {
    note_wire(rc);
    null_ptr(out);
  }
}

static void enc_list_text(const capnp_ptr_t *list, uint32_t i, const char **t,
                          size_t *tn) {
  int rc = capnp_list_get_text(list, i, t, tn);
  if (rc != CAPNP_OK) {
    note_wire(rc);
    *t = "";
    *tn = 0;
  }
}

static void enc_list_data(const capnp_ptr_t *list, uint32_t i,
                          const uint8_t **p, size_t *pn) {
  int rc = capnp_list_get_elem_data(list, i, p, pn);
  if (rc != CAPNP_OK) {
    note_wire(rc);
    *p = NULL;
    *pn = 0;
  }
}

/* A Text or Data field. readTextPointer and readDataPointer fall back
 * to the default for a null pointer and for one they cannot read. */
static int enc_field_blob(capnp_dyn_t *d, const capnp_ptr_t *s,
                          const dyn_field_t *f, uint16_t which,
                          const void **p, size_t *n) {
  capnp_ptr_t q;
  *p = which == TY_TEXT ? (const void *)"" : NULL;
  *n = 0;
  if (f->get_err) {
    dyn_set_err(d, f->get_err);
    return -1;
  }
  enc_getp(s, (uint16_t)f->offset, &q);
  if (q.kind != CAPNP_PK_NULL) {
    int rc = which == TY_TEXT
                 ? capnp_get_text(s, (uint16_t)f->offset, (const char **)p, n)
                 : capnp_get_data(s, (uint16_t)f->offset,
                                  (const uint8_t **)p, n);
    if (rc == CAPNP_OK)
      return 0;
    note_wire(rc);
  }
  *p = which == TY_TEXT ? (const void *)"" : NULL;
  *n = 0;
  if (f->has_def_val && capnp_get_u16(&f->def_val, 0, 0xffff) == which) {
    if (which == TY_TEXT)
      capnp_get_text(&f->def_val, 0, (const char **)p, n);
    else
      capnp_get_data(&f->def_val, 0, (const uint8_t **)p, n);
  }
  return 0;
}

static int far_segment_ok(const capnp_message_t *m, uint32_t seg) {
  if (seg < m->nsegs && !m->segs[seg].data) {
    note_wire(CAPNP_ERR_IO);
    return 0;
  }
  /* tryGetSegment: zero words and an id past the end are both nullptr. */
  if (capnp_far_seg(m, seg)) {
    note_wire(CAPNP_ERR_KIND);
    return 0;
  }
  return 1;
}

/* DynamicStruct::Reader::has for a pointer field: PointerReader::isNull,
 * which follows far pointers but not the object. A pointer it cannot
 * follow is absent after a recoverable error; one to a corrupt object is
 * present and then reads as its default. */
static int pointer_present(const capnp_ptr_t *s, uint32_t idx) {
  const capnp_message_t *m = s->msg;
  uint64_t w;
  if (idx >= s->pwords)
    return 0;
  w = capnp_load_le64(m->segs[s->seg].data +
                      (s->word + (size_t)s->dwords + idx) * CAPNP_WORD_BYTES);
  if (w == 0)
    return 0;
  if (capnp_wp_kind(w) == CAPNP_WK_FAR) {
    uint32_t seg = capnp_wp_far_seg(w);
    size_t pos = capnp_wp_far_off(w);
    int two = capnp_wp_far_two(w);
    uint64_t pad;
    if (!far_segment_ok(m, seg))
      return 0;
    if (pos + (two ? 2u : 1u) > m->segs[seg].words) {
      note_wire(CAPNP_ERR_BOUNDS);
      return 0;
    }
    pad = capnp_load_le64(m->segs[seg].data + pos * CAPNP_WORD_BYTES);
    if (two) {
      if (!far_segment_ok(m, capnp_wp_far_seg(pad)))
        return 0;
      if (capnp_wp_kind(pad) != CAPNP_WK_FAR) {
        note_wire(CAPNP_ERR_KIND);
        return 0;
      }
      w = capnp_load_le64(m->segs[seg].data + (pos + 1u) * CAPNP_WORD_BYTES);
    } else {
      w = pad;
    }
    if (capnp_wp_kind(w) == CAPNP_WK_FAR) {
      note_wire(CAPNP_ERR_KIND);
      return 0;
    }
  }
  if (capnp_wp_kind(w) == CAPNP_WK_CAP && (uint32_t)w != CAPNP_WK_CAP) {
    note_wire(CAPNP_ERR_KIND);
    return 0;
  }
  return 1;
}

/* A struct pointer that is null or could not be read gives C++ an empty
 * StructReader, whose fields all read as their defaults. */
static const capnp_ptr_t *as_struct(const capnp_ptr_t *s, capnp_ptr_t *tmp) {
  if (s && s->kind != CAPNP_PK_NULL)
    return s;
  memset(tmp, 0, sizeof(*tmp));
  if (s)
    *tmp = *s;
  tmp->kind = CAPNP_PK_STRUCT;
  tmp->dwords = 0;
  tmp->pwords = 0;
  tmp->data_bits = 0;
  tmp->body_byte = 0;
  return tmp;
}

static int field_has_wire(capnp_dyn_t *d, const capnp_ptr_t *s,
                          const dyn_field_t *f, const brand_env_t *env,
                          int non_null) {
  rtype_t ft;
  if (f->is_group)
    return 1;
  if (!s || s->kind != CAPNP_PK_STRUCT)
    return 0;
  if (resolve_field_type(d, f, env, &ft))
    return 0;
  if (ft.list_depth > 0 || is_ptr_type(ft.which)) {
    free_rtype(&ft);
    return pointer_present(s, f->offset);
  }
  if (non_null) {
    free_rtype(&ft);
    return 1;
  }
  {
    uint32_t b = data_byte(ft.which, f->offset);
    uint64_t wire = 0;
    uint16_t w = ft.which;
    free_rtype(&ft);
    switch (w) {
    case TY_VOID:
      return 0;
    case TY_BOOL:
      wire = (uint64_t)capnp_get_bool(s, f->offset, 0);
      break;
    case TY_I8:
    case TY_U8:
      wire = capnp_get_u8(s, b, 0);
      break;
    case TY_I16:
    case TY_U16:
    case TY_ENUM:
      wire = capnp_get_u16(s, b, 0);
      break;
    case TY_I32:
    case TY_U32:
    case TY_F32:
      wire = capnp_get_u32(s, b, 0);
      break;
    case TY_I64:
    case TY_U64:
    case TY_F64:
      wire = capnp_get_u64(s, b, 0);
      break;
    default:
      return 0;
    }
    return wire != 0;
  }
}

static int encode_text_struct(buf_t *b, capnp_dyn_t *d,
                              const dyn_struct_t *st, const brand_env_t *env,
                              const capnp_ptr_t *s, int indent, int mode,
                              int depth);

static int encode_text_enum(buf_t *b, capnp_dyn_t *d, uint64_t enum_id,
                            uint16_t ord) {
  dyn_enum_t *en = find_enum_id(d, enum_id);
  if (en && ord < en->nvals)
    return buf_str(b, en->vals[ord].name);
  if (buf_ch(b, '(') || buf_fmt_u(b, ord) || buf_ch(b, ')'))
    return -1;
  return 0;
}

/* Bytes @n list elements add to the buffer at the least: each element's
 * shortest text and the separator or gap before it. Reserving them first
 * makes a list too long for memory fail before it is walked, as
 * stringify.c++ fails allocating its array of @n element strings. */
static size_t tlay_least(const tlay_t *t, const rtype_t *elem_rt,
                         uint32_t n) {
  uint64_t piece = 1, first, sep, total;
  if (elem_rt->list_depth > 0)
    piece = 2;
  else if (elem_rt->which == TY_VOID || elem_rt->which == TY_BOOL)
    piece = 4;
  else if (elem_rt->which == TY_STRUCT || elem_rt->which == TY_TEXT ||
           elem_rt->which == TY_DATA)
    piece = 2;
  if (t->state == TLAY_INLINE) {
    first = 0;
    sep = 2;
  } else {
    first = tlay_sep_len(t, 0);
    sep = tlay_sep_len(t, 1);
  }
  total = first + (uint64_t)(n - 1u) * sep + (uint64_t)n * piece;
  if (total > SIZE_MAX)
    return SIZE_MAX;
  return (size_t)total;
}

static int encode_text_list(buf_t *b, capnp_dyn_t *d,
                            const rtype_t *elem_rt, const capnp_ptr_t *list,
                            int indent, int mode, int depth) {
  tlay_t pl;
  uint32_t i, n;
  int next_ind = indent ? indent + 1 : 0;
  if (depth > value_depth)
    return -1;
  if (buf_ch(b, '['))
    return -1;
  if (!list || list->kind != CAPNP_PK_LIST)
    return buf_ch(b, ']');
  tlay_init(&pl, indent, mode, 0);
  n = capnp_list_len(list);
  if (n > 0 && buf_reserve(b, tlay_least(&pl, elem_rt, n)))
    return -1;
  for (i = 0; i < n; i++) {
    if (tlay_open(b, &pl)) {
      tlay_free(&pl);
      return -1;
    }
    if (elem_rt->list_depth > 0) {
      capnp_ptr_t sub;
      rtype_t inner = *elem_rt;
      inner.list_depth--;
      enc_list_ptr(list, i, &sub);
      enc_expect_list(&sub, &inner);
      if (encode_text_list(b, d, &inner, &sub, next_ind, TMODE_BARE,
                           depth + 1)) {
        tlay_free(&pl);
        return -1;
      }
    } else {
      switch (elem_rt->which) {
      case TY_VOID:
        if (buf_str(b, "void")) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_BOOL:
        if (buf_str(b, capnp_list_get_bool(list, i, 0) ? "true" : "false")) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_I8:
        if (buf_fmt_i(b, (int8_t)capnp_list_get_u8(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_U8:
        if (buf_fmt_u(b, capnp_list_get_u8(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_I16:
        if (buf_fmt_i(b, (int16_t)capnp_list_get_u16(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_U16:
        if (buf_fmt_u(b, capnp_list_get_u16(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_I32:
        if (buf_fmt_i(b, (int32_t)capnp_list_get_u32(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_U32:
        if (buf_fmt_u(b, capnp_list_get_u32(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_I64:
        if (buf_fmt_i(b, (int64_t)capnp_list_get_u64(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_U64:
        if (buf_fmt_u(b, capnp_list_get_u64(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_F32: {
        char tmp[64];
        fmt_f32(capnp_list_get_f32(list, i, 0), tmp, sizeof(tmp));
        if (buf_str(b, tmp)) {
          tlay_free(&pl);
          return -1;
        }
        break;
      }
      case TY_F64: {
        char tmp[64];
        fmt_f64(capnp_list_get_f64(list, i, 0), tmp, sizeof(tmp));
        if (buf_str(b, tmp)) {
          tlay_free(&pl);
          return -1;
        }
        break;
      }
      case TY_ENUM:
        if (encode_text_enum(b, d, elem_rt->type_id,
                             capnp_list_get_u16(list, i, 0))) {
          tlay_free(&pl);
          return -1;
        }
        break;
      case TY_TEXT: {
        const char *t = "";
        size_t tn = 0;
        enc_list_text(list, i, &t, &tn);
        if (quote_text_capnp(b, (const uint8_t *)t, tn, 0)) {
          tlay_free(&pl);
          return -1;
        }
        break;
      }
      case TY_DATA: {
        const uint8_t *p = NULL;
        size_t pn = 0;
        enc_list_data(list, i, &p, &pn);
        if (quote_text_capnp(b, p, pn, 1)) {
          tlay_free(&pl);
          return -1;
        }
        break;
      }
      case TY_STRUCT: {
        capnp_ptr_t el;
        dyn_struct_t *es = find_struct_id(d, elem_rt->type_id);
        if (es)
          enc_list_struct(list, i, &el);
        if (!es || encode_text_struct(b, d, es, &elem_rt->brand, &el,
                                      next_ind, TMODE_BARE, depth + 1)) {
          tlay_free(&pl);
          return -1;
        }
        break;
      }
      case TY_IFACE: {
        capnp_ptr_t c;
        enc_list_ptr(list, i, &c);
        enc_expect_cap(&c);
        if (buf_str(b, "<external capability>")) {
          tlay_free(&pl);
          return -1;
        }
        break;
      }
      case TY_ANY:
        if (buf_str(b, "<opaque pointer>")) {
          tlay_free(&pl);
          return -1;
        }
        break;
      default:
        tlay_free(&pl);
        return -1;
      }
    }
    if (tlay_close(b, &pl)) {
      tlay_free(&pl);
      return -1;
    }
  }
  if (tlay_finish(b, &pl)) {
    tlay_free(&pl);
    return -1;
  }
  tlay_free(&pl);
  return buf_ch(b, ']');
}

static int encode_text_field_value(buf_t *b, capnp_dyn_t *d,
                                   const dyn_field_t *f,
                                   const brand_env_t *env,
                                   const capnp_ptr_t *s, int indent,
                                   int depth) {
  rtype_t ft;
  int rc = 0;
  if (f->is_group) {
    dyn_struct_t *g = find_struct_id(d, f->group_id);
    if (!g)
      return buf_str(b, "()");
    return encode_text_struct(b, d, g, env, s, indent, TMODE_PREFIXED,
                              depth + 1);
  }
  if (resolve_field_type(d, f, env, &ft))
    return -1;
  if (ft.list_depth > 0) {
    capnp_ptr_t list;
    rtype_t elem = ft;
    elem.list_depth--;
    enc_getp(s, (uint16_t)f->offset, &list);
    enc_expect_list(&list, &elem);
    if (list.kind == CAPNP_PK_NULL && f->has_def_val)
      capnp_getp(&f->def_val, 0, &list);
    rc = encode_text_list(b, d, &elem, &list, indent, TMODE_PREFIXED,
                          depth + 1);
    free_rtype(&ft);
    return rc;
  }
  switch (ft.which) {
  case TY_VOID:
    rc = buf_str(b, "void");
    break;
  case TY_BOOL: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, TY_BOOL, &bits);
    rc = buf_str(b, bits ? "true" : "false");
    break;
  }
  case TY_I8:
  case TY_I16:
  case TY_I32:
  case TY_I64: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, ft.which, &bits);
    rc = buf_fmt_i(b, sext(bits, ft.which));
    break;
  }
  case TY_U8:
  case TY_U16:
  case TY_U32:
  case TY_U64: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, ft.which, &bits);
    rc = buf_fmt_u(b, bits);
    break;
  }
  case TY_F32: {
    uint64_t bits = 0;
    uint32_t u;
    float fv;
    char tmp[64];
    logical_bits_for_type(s, f, TY_F32, &bits);
    u = (uint32_t)bits;
    memcpy(&fv, &u, sizeof(fv));
    fmt_f32(fv, tmp, sizeof(tmp));
    rc = buf_str(b, tmp);
    break;
  }
  case TY_F64: {
    uint64_t bits = 0;
    double dv;
    char tmp[64];
    logical_bits_for_type(s, f, TY_F64, &bits);
    memcpy(&dv, &bits, sizeof(dv));
    fmt_f64(dv, tmp, sizeof(tmp));
    rc = buf_str(b, tmp);
    break;
  }
  case TY_ENUM: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, TY_ENUM, &bits);
    rc = encode_text_enum(b, d, ft.type_id, (uint16_t)bits);
    break;
  }
  case TY_TEXT: {
    const char *t = "";
    size_t tn = 0;
    if (enc_field_blob(d, s, f, TY_TEXT, (const void **)&t, &tn)) {
      rc = -1;
      break;
    }
    rc = quote_text_capnp(b, (const uint8_t *)t, tn, 0);
    break;
  }
  case TY_DATA: {
    const uint8_t *p = NULL;
    size_t pn = 0;
    if (enc_field_blob(d, s, f, TY_DATA, (const void **)&p, &pn)) {
      rc = -1;
      break;
    }
    rc = quote_text_capnp(b, p, pn, 1);
    break;
  }
  case TY_STRUCT: {
    capnp_ptr_t child;
    dyn_struct_t *cs = find_struct_id(d, ft.type_id);
    memset(&child, 0, sizeof(child));
    if (!cs) {
      free_rtype(&ft);
      return -1;
    }
    enc_getp(s, (uint16_t)f->offset, &child);
    enc_expect_struct(&child);
    if (child.kind == CAPNP_PK_NULL && f->has_def_val)
      capnp_getp(&f->def_val, 0, &child);
    rc = encode_text_struct(b, d, cs, &ft.brand, &child, indent,
                            TMODE_PREFIXED, depth + 1);
    break;
  }
  case TY_IFACE: {
    capnp_ptr_t c;
    enc_getp(s, (uint16_t)f->offset, &c);
    enc_expect_cap(&c);
    rc = buf_str(b, "<external capability>");
    break;
  }
  case TY_ANY:
    rc = buf_str(b, "<opaque pointer>");
    break;
  default:
    rc = -1;
    break;
  }
  free_rtype(&ft);
  return rc;
}

static int encode_text_struct(buf_t *b, capnp_dyn_t *d,
                              const dyn_struct_t *st, const brand_env_t *env,
                              const capnp_ptr_t *s, int indent, int mode,
                              int depth) {
  tlay_t pl;
  uint32_t i;
  uint16_t which = 0xffff;
  int next_ind = indent ? indent + 1 : 0;
  capnp_ptr_t empty;
  if (depth > value_depth)
    return -1;
  s = as_struct(s, &empty);
  if (buf_ch(b, '('))
    return -1;
  tlay_init(&pl, indent, mode, 1);
  struct_which(s, st, &which);
  for (i = 0; i < st->nfields; i++) {
    const dyn_field_t *f = &st->fields[i];
    /* stringify.c++ asks `has` only of non-union fields and of an active
     * member with discriminant 0. */
    if (f->disc != 0xffff && st->disc_count && f->disc != which)
      continue;
    if (f->no_type) {
      dyn_set_err(d, k_unreachable);
      tlay_free(&pl);
      return -1;
    }
    if (f->disc != 0xffff && st->disc_count) {
      if (f->disc == 0 && !field_has_wire(d, s, f, env, 1))
        continue;
    } else if (!field_has_wire(d, s, f, env, 1)) {
      continue;
    }
    if (tlay_open(b, &pl) || buf_str(b, f->name) || buf_str(b, " = ") ||
        encode_text_field_value(b, d, f, env, s, next_ind, depth) ||
        tlay_close(b, &pl)) {
      tlay_free(&pl);
      return -1;
    }
  }
  if (tlay_finish(b, &pl)) {
    tlay_free(&pl);
    return -1;
  }
  tlay_free(&pl);
  return buf_ch(b, ')');
}
/* --- JSON encoder (JsonCodec + AnnotatedHandler + JsonValueHandler) --- */

/* Items of a JSON array, object or call, written straight into the
 * output buffer as the text encoder writes its pieces. JsonCodec puts
 * more than 1 item on separate lines when any item is multi-line or
 * longer than 50 bytes. The item count is known before the first item,
 * so only a list of more than 1 item leaves gaps for its separators. */
typedef struct {
  lay_lens_t lens;
  uint32_t count;
  size_t start;
  size_t cur;
  int state;
  int indent;
  int has_prefix;
  int pretty;
} jlay_t;

static void jlay_init(jlay_t *t, size_t n, int indent, int has_prefix,
                      int pretty) {
  t->lens.heap = NULL;
  t->lens.cap = 0;
  t->count = 0;
  t->start = 0;
  t->cur = 0;
  t->state = pretty && n > 1 ? TLAY_UNDECIDED : TLAY_INLINE;
  t->indent = indent;
  t->has_prefix = has_prefix;
  t->pretty = pretty;
}

static void jlay_free(jlay_t *t) {
  free(t->lens.heap);
  t->lens.heap = NULL;
}

static size_t jlay_sep_len(const jlay_t *t, uint32_t i) {
  size_t ind = ((size_t)t->indent + 1u) * 2u;
  if (i > 0)
    return 2u + ind;
  return t->has_prefix ? 1u + ind : 1u;
}

static void jlay_write_sep(const jlay_t *t, uint32_t i, char *at) {
  size_t ind = ((size_t)t->indent + 1u) * 2u;
  if (i > 0) {
    at[0] = ',';
    at[1] = '\n';
    memset(at + 2, ' ', ind);
  } else if (t->has_prefix) {
    at[0] = '\n';
    memset(at + 1, ' ', ind);
  } else {
    at[0] = ' ';
  }
}

static int jlay_open(buf_t *b, jlay_t *t) {
  if (t->count == 0)
    t->start = b->n;
  if (t->state == TLAY_INLINE) {
    if (t->count > 0 && buf_str(b, t->pretty ? ", " : ","))
      return -1;
  } else if (buf_room(b, jlay_sep_len(t, t->count))) {
    return -1;
  } else if (t->state == TLAY_MULTI) {
    jlay_write_sep(t, t->count, b->data + b->n - jlay_sep_len(t, t->count));
  }
  t->cur = b->n;
  return 0;
}

static int jlay_close(buf_t *b, jlay_t *t, int multi) {
  size_t len = b->n - t->cur, at;
  const uint8_t *lens;
  uint32_t i;
  if (t->state == TLAY_UNDECIDED) {
    if (multi || len > 50) {
      lens = lay_lens(&t->lens);
      at = t->start;
      for (i = 0; i <= t->count; i++) {
        jlay_write_sep(t, i, b->data + at);
        if (i < t->count)
          at += jlay_sep_len(t, i) + lens[i];
      }
      t->state = TLAY_MULTI;
    } else if (lay_lens_push(&t->lens, t->count, len)) {
      return -1;
    }
  }
  t->count++;
  return 0;
}

static int jlay_finish(buf_t *b, jlay_t *t, int *multiline) {
  const uint8_t *lens;
  size_t w, r;
  uint32_t i;
  if (t->count == 0 || t->state == TLAY_INLINE)
    return 0;
  if (t->state == TLAY_MULTI) {
    *multiline = 1;
    return buf_ch(b, ' ');
  }
  lens = lay_lens(&t->lens);
  w = r = t->start;
  for (i = 0; i < t->count; i++) {
    if (i > 0) {
      memcpy(b->data + w, ", ", 2);
      w += 2;
    }
    r += jlay_sep_len(t, i);
    memmove(b->data + w, b->data + r, lens[i]);
    COUNT_COPIED(lens[i]);
    w += lens[i];
    r += lens[i];
  }
  b->n = w;
  b->data[w] = 0;
  return 0;
}

typedef struct {
  char *name;
  int is_tag_text;
  char *tag_text;
  const dyn_struct_t *st;
  const dyn_field_t *f;
  brand_env_t env;
  capnp_ptr_t s;
} flat_json_field_t;

typedef struct {
  flat_json_field_t *items;
  uint32_t count;
  uint32_t cap;
} flat_json_list_t;

static void free_flat_json_list(flat_json_list_t *fl) {
  uint32_t i;
  for (i = 0; i < fl->count; i++) {
    free(fl->items[i].name);
    free(fl->items[i].tag_text);
    free_brand_env(&fl->items[i].env);
  }
  free(fl->items);
  memset(fl, 0, sizeof(*fl));
}

static int push_flat_json_item(flat_json_list_t *fl,
                               const flat_json_field_t *item) {
  char *namecopy = NULL;
  char *tagcopy = NULL;
  if (fl->count == fl->cap) {
    uint32_t ncap = fl->cap ? fl->cap * 2u : 8u;
    flat_json_field_t *ni;
    if (fl->cap > UINT32_MAX / 2u)
      return -1;
    ni = (flat_json_field_t *)realloc(fl->items,
                                     (size_t)ncap * sizeof(flat_json_field_t));
    if (!ni)
      return -1;
    fl->items = ni;
    fl->cap = ncap;
  }
  if (item->name) {
    size_t nb = strlen(item->name);
    namecopy = (char *)malloc(nb + 1u);
    if (!namecopy)
      return -1;
    memcpy(namecopy, item->name, nb + 1u);
  }
  if (item->is_tag_text) {
    tagcopy = name_dup(item->tag_text ? item->tag_text : "");
    if (!tagcopy) {
      free(namecopy);
      return -1;
    }
  }
  fl->items[fl->count] = *item;
  fl->items[fl->count].name = namecopy;
  fl->items[fl->count].tag_text = tagcopy;
  memset(&fl->items[fl->count].env, 0, sizeof(brand_env_t));
  if (clone_brand_env(&item->env, &fl->items[fl->count].env)) {
    free(namecopy);
    free(tagcopy);
    fl->items[fl->count].name = NULL;
    fl->items[fl->count].tag_text = NULL;
    return -1;
  }
  fl->count++;
  return 0;
}

static int push_flat_json(flat_json_list_t *fl, const flat_json_field_t *item) {
  if (push_flat_json_item(fl, item)) {
    encode_oom = 1;
    return -1;
  }
  return 0;
}

static const char *json_out_name(const dyn_field_t *f) {
  if (!drop_json_ann && f->json_name)
    return f->json_name;
  return f->name ? f->name : "";
}

/* A flattened group, struct, or union arm adds 0 steps.
 * The walk keeps the caller's depth.
 * A repeated struct id with the same brand stops that branch.
 * A different brand is another handler.
 * Each pointer still observes the reader nesting limit.
 * The frames live on the heap.
 * The frame list starts at 1 slot per schema struct, plus 1.
 * A different brand grows that list.
 * The prefix lives on the heap. */
typedef struct {
  const dyn_struct_t *st;
  brand_env_t brand;
  int has_brand;
  capnp_ptr_t s;
  disc_opts_t dopts;
  const disc_opts_t *disc_override;
  const char *union_decl_name;
  char *prefix;
  uint32_t i;
  int state;
} gather_fr_t;

static char *gather_prefix(const char *prefix, const char *leaf) {
  size_t np = prefix ? strlen(prefix) : 0;
  size_t nl = leaf ? strlen(leaf) : 0;
  char *p;
  if (np > SIZE_MAX - nl - 1u ||
      !(p = (char *)malloc(np + nl + 1u))) {
    encode_oom = 1;
    return NULL;
  }
  if (np)
    memcpy(p, prefix, np);
  if (nl)
    memcpy(p + np, leaf, nl);
  p[np + nl] = 0;
  return p;
}

static int gather_grow(gather_fr_t **frs, uint32_t *cap) {
  uint32_t ncap;
  gather_fr_t *p;
  ncap = *cap ? *cap * 2u : 8u;
  if (*cap > UINT32_MAX / 2u ||
      !(p = (gather_fr_t *)realloc(*frs, (size_t)ncap * sizeof(*p)))) {
    encode_oom = 1;
    return -1;
  }
  memset(p + *cap, 0, (size_t)(ncap - *cap) * sizeof(*p));
  *frs = p;
  *cap = ncap;
  return 0;
}

static void gather_pop(gather_fr_t *frs, uint32_t *nfr) {
  if (!nfr || *nfr == 0)
    return;
  (*nfr)--;
  free(frs[*nfr].prefix);
  frs[*nfr].prefix = NULL;
  if (frs[*nfr].has_brand) {
    free_brand_env(&frs[*nfr].brand);
    frs[*nfr].has_brand = 0;
  }
}

/* Frames past state 0 are in ps, so 1 walk stays linear in its depth. */
static void gather_leave(gather_fr_t *frs, uint32_t *nfr, path_set_t *ps) {
  const gather_fr_t *fr;
  if (!nfr || *nfr == 0)
    return;
  fr = &frs[*nfr - 1];
  if (fr->state != 0 && fr->st)
    path_del(ps, fr->st->id, &fr->brand);
  gather_pop(frs, nfr);
}

static const char *gather_tag_name(const gather_fr_t *fr) {
  if (!fr->dopts.present)
    return NULL;
  if (fr->dopts.has_name)
    return fr->dopts.name;
  if (fr->union_decl_name && fr->union_decl_name[0])
    return fr->union_decl_name;
  return NULL;
}

/* Snapshot env before a grow. The scopes pointer stays valid. */
static int gather_push(gather_fr_t **frs, uint32_t *nfr, uint32_t *cap,
                       const dyn_struct_t *st, const brand_env_t *env,
                       const capnp_ptr_t *body, const disc_opts_t *disc,
                       const char *udecl, const char *prefix) {
  brand_env_t env_copy;
  capnp_ptr_t body_copy;
  int has_body = 0;
  gather_fr_t *c;

  memset(&env_copy, 0, sizeof(env_copy));
  memset(&body_copy, 0, sizeof(body_copy));
  if (env)
    env_copy = *env;
  if (body) {
    body_copy = *body;
    has_body = 1;
  }
  if (*nfr >= *cap && gather_grow(frs, cap))
    return -1;
  c = &(*frs)[*nfr];
  memset(c, 0, sizeof(*c));
  c->st = st;
  if (clone_brand_env(env ? &env_copy : NULL, &c->brand)) {
    encode_oom = 1;
    return -1;
  }
  c->has_brand = 1;
  if (has_body)
    c->s = body_copy;
  c->disc_override = disc;
  c->union_decl_name = udecl;
  c->prefix = gather_prefix(prefix, "");
  if (!c->prefix) {
    free_brand_env(&c->brand);
    c->has_brand = 0;
    return -1;
  }
  (*nfr)++;
  return 0;
}

static int gather_json_fields(capnp_dyn_t *d, const dyn_struct_t *st,
                              const brand_env_t *env, const capnp_ptr_t *s,
                              const disc_opts_t *disc_override,
                              const char *union_decl_name, const char *prefix,
                              flat_json_list_t *out, int depth) {
  gather_fr_t *frs;
  uint32_t cap, nfr, fi;
  path_set_t ps;
  int rc;

  if (depth > value_depth)
    return -1;
  cap = 2u;
  if (d && d->nstructs && d->nstructs < UINT32_MAX)
    cap = d->nstructs + 1u;
  else if (d && d->nstructs == UINT32_MAX)
    cap = d->nstructs;
  frs = (gather_fr_t *)calloc(cap, sizeof(*frs));
  if (!frs) {
    encode_oom = 1;
    return -1;
  }
  nfr = 0;
  rc = 0;
  memset(&ps, 0, sizeof(ps));
  if (gather_push(&frs, &nfr, &cap, st, env, s, disc_override, union_decl_name,
                  prefix)) {
    free(frs);
    return -1;
  }
  while (nfr > 0 && rc == 0) {
    gather_fr_t *fr = &frs[nfr - 1];
    int pushed = 0;

    if (fr->state == 2 || fr->state == 4) {
      if (fr->state == 4) {
        gather_leave(frs, &nfr, &ps);
        continue;
      }
      fr->i++;
      fr->state = 1;
    }
    if (fr->state == 0) {
      capnp_ptr_t empty;
      const capnp_ptr_t *sp;
      if (!fr->st) {
        rc = -1;
        break;
      }
      if (path_has(&ps, fr->st->id, &fr->brand)) {
        gather_pop(frs, &nfr);
        continue;
      }
      if (path_add(&ps, fr->st->id, &fr->brand)) {
        encode_oom = 1;
        rc = -1;
        break;
      }
      /* A null root is a zeroed pointer, which is 1 empty struct. */
      sp = as_struct(&fr->s, &empty);
      fr->s = *sp;
      memset(&fr->dopts, 0, sizeof(fr->dopts));
      if (!drop_json_ann && fr->disc_override && fr->disc_override->present)
        fr->dopts = *fr->disc_override;
      else if (!drop_json_ann && fr->st->disc_opts.present)
        fr->dopts = fr->st->disc_opts;
      fr->i = 0;
      fr->state = 1;
    }
    if (fr->state == 1) {
      while (fr->i < fr->st->nfields && !pushed && rc == 0) {
        const dyn_field_t *f = &fr->st->fields[fr->i];
        if (f->disc != 0xffff && fr->st->disc_count) {
          fr->i++;
          continue;
        }
        if (!field_has_wire(d, &fr->s, f, &fr->brand, 1)) {
          fr->i++;
          continue;
        }
        if (!drop_json_ann && f->json_flatten) {
          char *next_prefix = gather_prefix(fr->prefix, f->flatten_prefix);
          uint32_t parent = nfr - 1;
          if (!next_prefix) {
            rc = -1;
            break;
          }
          if (f->is_group) {
            dyn_struct_t *g = find_struct_id(d, f->group_id);
            if (!g || gather_push(&frs, &nfr, &cap, g, &frs[parent].brand,
                                  &frs[parent].s, &f->sub_disc, f->name,
                                  next_prefix)) {
              free(next_prefix);
              rc = -1;
              break;
            }
            free(next_prefix);
            frs[parent].state = 2;
            pushed = 1;
            break;
          }
          {
            rtype_t ft;
            capnp_ptr_t child;
            dyn_struct_t *cs;
            if (resolve_field_type(d, f, &frs[parent].brand, &ft)) {
              free(next_prefix);
              rc = -1;
              break;
            }
            cs = find_struct_id(d, ft.type_id);
            enc_getp(&frs[parent].s, (uint16_t)f->offset, &child);
            enc_expect_struct(&child);
            if (!cs || gather_push(&frs, &nfr, &cap, cs, &ft.brand, &child,
                                   NULL, NULL, next_prefix)) {
              free(next_prefix);
              free_rtype(&ft);
              rc = -1;
              break;
            }
            free(next_prefix);
            free_rtype(&ft);
            frs[parent].state = 2;
            pushed = 1;
            break;
          }
        }
        {
          flat_json_field_t item;
          memset(&item, 0, sizeof(item));
          item.name = gather_prefix(fr->prefix, json_out_name(f));
          item.st = fr->st;
          item.f = f;
          item.env = fr->brand;
          item.s = fr->s;
          if (!item.name || push_flat_json(out, &item)) {
            free(item.name);
            rc = -1;
            break;
          }
          free(item.name);
        }
        fr->i++;
      }
      if (rc || pushed)
        continue;
      fr = &frs[nfr - 1];
      fr->state = 3;
    }
    if (fr->state == 3) {
      uint16_t which = 0xffff;
      const dyn_field_t *uf = NULL;
      const char *tag_name;
      fr = &frs[nfr - 1];
      tag_name = gather_tag_name(fr);
      if (fr->st->disc_count) {
        struct_which(&fr->s, fr->st, &which);
        for (fi = 0; fi < fr->st->nfields; fi++) {
          if (fr->st->fields[fi].disc != 0xffff &&
              fr->st->fields[fi].disc == which) {
            uf = &fr->st->fields[fi];
            break;
          }
        }
      }
      if (uf) {
        if (tag_name) {
          flat_json_field_t tag_item;
          memset(&tag_item, 0, sizeof(tag_item));
          tag_item.name = gather_prefix(fr->prefix, tag_name);
          tag_item.is_tag_text = 1;
          tag_item.tag_text = uf->disc_name ? uf->disc_name : "";
          if (!tag_item.name || push_flat_json(out, &tag_item)) {
            free(tag_item.name);
            rc = -1;
            break;
          }
          free(tag_item.name);
        }
        if (!drop_json_ann && uf->json_flatten) {
          char *next_prefix = gather_prefix(frs[nfr - 1].prefix, uf->flatten_prefix);
          uint32_t parent = nfr - 1;
          if (!next_prefix) {
            rc = -1;
            break;
          }
          if (uf->is_group) {
            dyn_struct_t *g = find_struct_id(d, uf->group_id);
            if (!g || gather_push(&frs, &nfr, &cap, g, &frs[parent].brand,
                                  &frs[parent].s, &uf->sub_disc, uf->name,
                                  next_prefix)) {
              free(next_prefix);
              rc = -1;
              break;
            }
            free(next_prefix);
            frs[parent].state = 4;
            continue;
          }
          {
            rtype_t ft;
            capnp_ptr_t child;
            dyn_struct_t *cs;
            if (resolve_field_type(d, uf, &frs[parent].brand, &ft)) {
              free(next_prefix);
              rc = -1;
              break;
            }
            cs = find_struct_id(d, ft.type_id);
            enc_getp(&frs[parent].s, (uint16_t)uf->offset, &child);
            enc_expect_struct(&child);
            if (!cs || gather_push(&frs, &nfr, &cap, cs, &ft.brand, &child,
                                   NULL, NULL, next_prefix)) {
              free(next_prefix);
              free_rtype(&ft);
              rc = -1;
              break;
            }
            free(next_prefix);
            free_rtype(&ft);
            frs[parent].state = 4;
            continue;
          }
        } else {
          rtype_t ft;
          if (resolve_field_type(d, uf, &fr->brand, &ft)) {
            rc = -1;
            break;
          }
          if (ft.list_depth == 0 && ft.which == TY_VOID && tag_name != NULL) {
            /* When we have an explicit union discriminant, we don't need to encode void fields. */
            free_rtype(&ft);
          } else {
            flat_json_field_t item;
            const char *fname = json_out_name(uf);
            if (fr->dopts.present && fr->dopts.has_value_name)
              fname = fr->dopts.value_name;
            memset(&item, 0, sizeof(item));
            item.name = gather_prefix(fr->prefix, fname);
            item.st = fr->st;
            item.f = uf;
            item.env = fr->brand;
            item.s = fr->s;
            free_rtype(&ft);
            if (!item.name || push_flat_json(out, &item)) {
              free(item.name);
              rc = -1;
              break;
            }
            free(item.name);
          }
        }
      }
      gather_leave(frs, &nfr, &ps);
    }
  }
  while (nfr > 0)
    gather_pop(frs, &nfr);
  free(frs);
  path_free(&ps);
  return rc;
}
static int encode_json_struct(buf_t *b, capnp_dyn_t *d,
                              const dyn_struct_t *st, const brand_env_t *env,
                              const capnp_ptr_t *s,
                              const disc_opts_t *disc_override,
                              const char *union_decl_name, int indent,
                              int *multiline, int has_prefix, int pretty,
                              int depth);

static int encode_json_enum(buf_t *b, capnp_dyn_t *d, uint64_t enum_id,
                            uint16_t ord) {
  dyn_enum_t *en = find_enum_id(d, enum_id);
  if (en && ord < en->nvals) {
    const char *nm =
        drop_json_ann ? en->vals[ord].name : en->vals[ord].json_name;
    return quote_json_string(b, nm, strlen(nm));
  }
  return buf_fmt_u(b, ord);
}

static int encode_json_float(buf_t *b, double v) {
  char tmp[64];
  if (isnan(v))
    return buf_str(b, "\"NaN\"");
  if (isinf(v))
    return buf_str(b, v < 0 ? "\"-Infinity\"" : "\"Infinity\"");
  fmt_f64(v, tmp, sizeof(tmp));
  return buf_str(b, tmp);
}

/* JsonCodec::encode builds a JsonValue message first, and a JsonValue
 * array element takes 3 words. initStructListPointer fails when the
 * elements need more words than 1 segment holds. When the elements and
 * the list tag fill a segment exactly, allocate fails instead, because
 * the new segment also needs a landing pad word. */
#define JSON_ARRAY_MAX_ELEMS (((1u << 29) - 3u) / 3u)
#define JSON_ARRAY_FILLS_SEGMENT (((1u << 29) - 2u) / 3u)
#define JSON_ARRAY_NO_LANDING_PAD                                              \
  "capnp/layout.c++:505: failed: requested object size exceeds maximum "      \
  "segment size"
#define JSON_ARRAY_TOO_BIG                                                     \
  "capnp/layout.c++:1234: failed: total size of struct list is larger than "  \
  "max segment size"

static int json_array_fits(capnp_dyn_t *d, size_t n) {
  if (n <= JSON_ARRAY_MAX_ELEMS)
    return 1;
  dyn_set_err(d, n <= JSON_ARRAY_FILLS_SEGMENT ? JSON_ARRAY_NO_LANDING_PAD
                                               : JSON_ARRAY_TOO_BIG);
  return 0;
}

static int encode_json_data_bytes(buf_t *b, capnp_dyn_t *d,
                                  const uint8_t *data, size_t len, int mode,
                                  int indent, int *multiline, int has_prefix,
                                  int pretty) {
  jlay_t jl;
  size_t i;
  if (mode == 1)
    return encode_base64(b, data, len);
  if (mode == 2)
    return encode_hex(b, data, len);
  if (!json_array_fits(d, len))
    return -1;
  if (buf_ch(b, '['))
    return -1;
  jlay_init(&jl, len, indent, has_prefix, pretty);
  for (i = 0; i < len; i++) {
    if (jlay_open(b, &jl)) {
      jlay_free(&jl);
      return -1;
    }
    if (buf_fmt_u(b, data[i]) || jlay_close(b, &jl, 0)) {
      jlay_free(&jl);
      return -1;
    }
  }
  if (jlay_finish(b, &jl, multiline)) {
    jlay_free(&jl);
    return -1;
  }
  jlay_free(&jl);
  return buf_ch(b, ']');
}

/* An inline element is the list's own struct body. copyPointer reads
 * that element's pointers at the list's nesting limit. A null word
 * spends 0 steps. getStructElement stores 1 level less. This read uses
 * the list's limit. */
static int list_elem_at_list_depth(const capnp_ptr_t *list, uint32_t i,
                                   capnp_ptr_t *el) {
  capnp_ptr_t hold;
  int limit, rc;
  if (!list || list->kind != CAPNP_PK_LIST)
    return CAPNP_ERR_KIND;
  limit = list->depth_left;
  hold = *list;
  if (hold.depth_left <= 0)
    hold.depth_left = 1;
  rc = capnp_list_get_struct(&hold, i, el);
  if (rc != CAPNP_OK)
    return rc;
  el->depth_left = limit;
  return CAPNP_OK;
}

/* Follow every pointer under @p the way WireHelpers::copyPointer does,
 * noting the first one that cannot be read. */
static void check_copy_ptr(const capnp_ptr_t *p, int depth) {
  capnp_ptr_t c;
  uint32_t i;
  int rc;
  if (depth > value_depth)
    return;
  if (p->kind == CAPNP_PK_STRUCT) {
    for (i = 0; i < p->pwords; i++) {
      rc = capnp_getp(p, (uint16_t)i, &c);
      if (rc != CAPNP_OK)
        note_wire(rc);
      else
        check_copy_ptr(&c, depth + 1);
    }
  } else if (p->kind == CAPNP_PK_LIST && p->esize == CAPNP_SZ_PTR) {
    for (i = 0; i < p->count; i++) {
      rc = capnp_list_getp(p, i, &c);
      if (rc != CAPNP_OK)
        note_wire(rc);
      else
        check_copy_ptr(&c, depth + 1);
    }
  } else if (p->kind == CAPNP_PK_LIST && p->esize == CAPNP_SZ_COMPOSITE) {
    for (i = 0; i < p->count; i++) {
      rc = list_elem_at_list_depth(p, i, &c);
      if (rc != CAPNP_OK)
        note_wire(rc);
      else
        check_copy_ptr(&c, depth + 1);
    }
  } else if (p->kind == CAPNP_PK_CAP && encode_no_caps) {
    note_wire(CAPNP_ERR_KIND);
  }
}

static int encode_json_value_struct(buf_t *b, const capnp_ptr_t *s, int indent,
                                    int *multiline, int has_prefix, int pretty,
                                    int depth);

/* JsonValueHandler::encode copies the first pointer of a `Json.Value`
 * before printing it, and that copy reads its whole tree. */
static int encode_json_value_top(buf_t *b, const capnp_ptr_t *s, int indent,
                                 int *multiline, int has_prefix, int pretty,
                                 int depth) {
  capnp_ptr_t c;
  int rc;
  if (s && s->kind == CAPNP_PK_STRUCT && s->pwords > 0) {
    rc = capnp_getp(s, 0, &c);
    if (rc != CAPNP_OK)
      note_wire(rc);
    else
      check_copy_ptr(&c, depth + 1);
  }
  return encode_json_value_struct(b, s, indent, multiline, has_prefix, pretty,
                                  depth);
}

/* Encode a capnp/compat/json.capnp:Value struct directly as raw JSON */
static int encode_json_value_struct(buf_t *b, const capnp_ptr_t *s, int indent,
                                    int *multiline, int has_prefix, int pretty,
                                    int depth) {
  uint16_t which;
  if (depth > value_depth)
    return -1;
  which = (s && s->kind == CAPNP_PK_STRUCT) ? capnp_get_u16(s, 0, 0) : 0;
  switch (which) {
  case 0: /* null */
    return buf_str(b, "null");
  case 1: /* boolean */
    return buf_str(b, (s && capnp_get_bool(s, 16, 0)) ? "true" : "false");
  case 2: { /* number */
    double dv = s ? capnp_get_f64(s, 8, 0.0) : 0.0;
    char tmp[64];
    fmt_f64(dv, tmp, sizeof(tmp));
    return buf_str(b, tmp);
  }
  case 3: { /* string */
    const char *t = "";
    size_t tn = 0;
    enc_get_text(s, 0, &t, &tn);
    return quote_json_string(b, t, tn);
  }
  case 4: { /* array @0 :List(Value) */
    capnp_ptr_t arr;
    jlay_t jl;
    uint32_t i, n = 0;
    int sub_indent;
    if (buf_ch(b, '['))
      return -1;
    enc_getp(s, 0, &arr);
    enc_expect_struct_list(&arr);
    if (arr.kind == CAPNP_PK_LIST)
      n = capnp_list_len(&arr);
    sub_indent = indent + (n > 1 ? 1 : 0);
    jlay_init(&jl, n, indent, has_prefix, pretty);
    for (i = 0; i < n; i++) {
      capnp_ptr_t el;
      int cm = 0;
      if (jlay_open(b, &jl)) {
        jlay_free(&jl);
        return -1;
      }
      if (list_elem_at_list_depth(&arr, i, &el) != CAPNP_OK)
        note_wire(CAPNP_ERR_DEPTH);
      if (encode_json_value_struct(b, &el, sub_indent, &cm, 0, pretty,
                                   depth + 1) ||
          jlay_close(b, &jl, cm)) {
        jlay_free(&jl);
        return -1;
      }
    }
    if (jlay_finish(b, &jl, multiline)) {
      jlay_free(&jl);
      return -1;
    }
    jlay_free(&jl);
    return buf_ch(b, ']');
  }
  case 5: { /* object @0 :List(Field) */
    capnp_ptr_t obj;
    jlay_t jl;
    uint32_t i, n = 0;
    int sub_indent;
    if (buf_ch(b, '{'))
      return -1;
    enc_getp(s, 0, &obj);
    enc_expect_struct_list(&obj);
    if (obj.kind == CAPNP_PK_LIST)
      n = capnp_list_len(&obj);
    sub_indent = indent + (n > 1 ? 1 : 0);
    jlay_init(&jl, n, indent, has_prefix, pretty);
    for (i = 0; i < n; i++) {
      capnp_ptr_t fld, fval;
      const char *fn = "";
      size_t fn_len = 0;
      int cm = 0;
      if (jlay_open(b, &jl)) {
        jlay_free(&jl);
        return -1;
      }
      if (list_elem_at_list_depth(&obj, i, &fld) != CAPNP_OK)
        note_wire(CAPNP_ERR_DEPTH);
      enc_get_text(&fld, 0, &fn, &fn_len);
      enc_getp(&fld, 1, &fval);
      enc_expect_struct(&fval);
      if (quote_json_string(b, fn, fn_len) ||
          buf_str(b, pretty ? ": " : ":") ||
          encode_json_value_struct(b, &fval, sub_indent, &cm, 1, pretty,
                                   depth + 1) ||
          jlay_close(b, &jl, cm)) {
        jlay_free(&jl);
        return -1;
      }
    }
    if (jlay_finish(b, &jl, multiline)) {
      jlay_free(&jl);
      return -1;
    }
    jlay_free(&jl);
    return buf_ch(b, '}');
  }
  case 6: { /* call @0 :Call (function @0 :Text, params @1 :List(Value)) */
    capnp_ptr_t call, params;
    const char *fn = "";
    size_t fn_len = 0;
    jlay_t jl;
    uint32_t i, n = 0;
    int sub_indent;
    enc_getp(s, 0, &call);
    enc_expect_struct(&call);
    enc_get_text(&call, 0, &fn, &fn_len);
    enc_getp(&call, 1, &params);
    enc_expect_struct_list(&params);
    if (buf_add(b, fn, fn_len) || buf_ch(b, '('))
      return -1;
    if (params.kind == CAPNP_PK_LIST)
      n = capnp_list_len(&params);
    sub_indent = indent + (n > 1 ? 1 : 0);
    jlay_init(&jl, n, indent, 1, pretty);
    for (i = 0; i < n; i++) {
      capnp_ptr_t el;
      int cm = 0;
      if (jlay_open(b, &jl)) {
        jlay_free(&jl);
        return -1;
      }
      if (list_elem_at_list_depth(&params, i, &el) != CAPNP_OK)
        note_wire(CAPNP_ERR_DEPTH);
      if (encode_json_value_struct(b, &el, sub_indent, &cm, 1, pretty,
                                   depth + 1) ||
          jlay_close(b, &jl, cm)) {
        jlay_free(&jl);
        return -1;
      }
    }
    if (jlay_finish(b, &jl, multiline)) {
      jlay_free(&jl);
      return -1;
    }
    jlay_free(&jl);
    return buf_ch(b, ')');
  }
  case 7: { /* raw @0 :Text */
    const char *t = "";
    size_t tn = 0;
    enc_get_text(s, 0, &t, &tn);
    return buf_add(b, t, tn);
  }
  default:
    return -1;
  }
}

/* JsonCodec::encode has no default for an AnyPointer (json.c++). A
 * capability fails earlier, when `capnp convert` reads it with no
 * capability context (layout.c++). */
static void json_note_opaque(capnp_dyn_t *d, int which) {
  if (which == TY_ANY)
    dyn_set_err(d, "capnp/compat/json.c++:363: failed: don't know how to "
                   "JSON-encode AnyPointer; please register a "
                   "JsonCodec::Handler for this");
  else if (which == TY_IFACE)
    dyn_set_err(d, NO_CAP_CONTEXT_ERR);
}

static int encode_json_list(buf_t *b, capnp_dyn_t *d,
                            const rtype_t *elem_rt, const capnp_ptr_t *list,
                            int indent, int *multiline, int has_prefix,
                            int pretty, int depth) {
  jlay_t jl;
  uint32_t i, n;
  int sub_indent;
  if (depth > value_depth)
    return -1;
  if (buf_ch(b, '['))
    return -1;
  if (!list || list->kind != CAPNP_PK_LIST)
    return buf_ch(b, ']');
  n = capnp_list_len(list);
  if (!json_array_fits(d, n))
    return -1;
  sub_indent = indent + (n > 1 ? 1 : 0);
  jlay_init(&jl, n, indent, has_prefix, pretty);
  for (i = 0; i < n; i++) {
    int cm = 0;
    int rc = 0;
    if (jlay_open(b, &jl)) {
      jlay_free(&jl);
      return -1;
    }
    if (elem_rt->list_depth > 0) {
      capnp_ptr_t sub;
      rtype_t inner = *elem_rt;
      inner.list_depth--;
      enc_list_ptr(list, i, &sub);
      enc_expect_list(&sub, &inner);
      if (encode_json_list(b, d, &inner, &sub, sub_indent, &cm, 0, pretty,
                           depth + 1)) {
        jlay_free(&jl);
        return -1;
      }
    } else {
      switch (elem_rt->which) {
      case TY_VOID:
        rc = buf_str(b, "null");
        break;
      case TY_BOOL:
        rc = buf_str(b, capnp_list_get_bool(list, i, 0) ? "true" : "false");
        break;
      case TY_I8:
        rc = buf_fmt_i(b, (int8_t)capnp_list_get_u8(list, i, 0));
        break;
      case TY_U8:
        rc = buf_fmt_u(b, capnp_list_get_u8(list, i, 0));
        break;
      case TY_I16:
        rc = buf_fmt_i(b, (int16_t)capnp_list_get_u16(list, i, 0));
        break;
      case TY_U16:
        rc = buf_fmt_u(b, capnp_list_get_u16(list, i, 0));
        break;
      case TY_I32:
        rc = buf_fmt_i(b, (int32_t)capnp_list_get_u32(list, i, 0));
        break;
      case TY_U32:
        rc = buf_fmt_u(b, capnp_list_get_u32(list, i, 0));
        break;
      case TY_I64:
        rc = buf_ch(b, '"') ||
             buf_fmt_i(b, (int64_t)capnp_list_get_u64(list, i, 0)) ||
             buf_ch(b, '"');
        break;
      case TY_U64:
        rc = buf_ch(b, '"') ||
             buf_fmt_u(b, capnp_list_get_u64(list, i, 0)) || buf_ch(b, '"');
        break;
      case TY_F32:
        rc = encode_json_float(b, (double)capnp_list_get_f32(list, i, 0));
        break;
      case TY_F64:
        rc = encode_json_float(b, capnp_list_get_f64(list, i, 0));
        break;
      case TY_ENUM:
        rc = encode_json_enum(b, d, elem_rt->type_id,
                              capnp_list_get_u16(list, i, 0));
        break;
      case TY_TEXT: {
        const char *t = "";
        size_t tn = 0;
        enc_list_text(list, i, &t, &tn);
        rc = quote_json_string(b, t, tn);
        break;
      }
      case TY_DATA: {
        const uint8_t *p = NULL;
        size_t pn = 0;
        enc_list_data(list, i, &p, &pn);
        rc = encode_json_data_bytes(b, d, p, pn, 0, sub_indent, &cm, 0,
                                    pretty);
        break;
      }
      case TY_STRUCT: {
        capnp_ptr_t el;
        dyn_struct_t *es = find_struct_id(d, elem_rt->type_id);
        if (es)
          enc_list_struct(list, i, &el);
        if (!es)
          rc = -1;
        else if (es->id == JSON_VALUE_TYPE_ID)
          rc = encode_json_value_top(b, &el, sub_indent, &cm, 0, pretty,
                                     depth + 1);
        else
          rc = encode_json_struct(b, d, es, &elem_rt->brand, &el, NULL, NULL,
                                  sub_indent, &cm, 0, pretty, depth + 1);
        break;
      }
      default:
        json_note_opaque(d, elem_rt->which);
        rc = -1;
        break;
      }
      if (rc) {
        jlay_free(&jl);
        return -1;
      }
    }
    if (jlay_close(b, &jl, cm)) {
      jlay_free(&jl);
      return -1;
    }
  }
  if (jlay_finish(b, &jl, multiline)) {
    jlay_free(&jl);
    return -1;
  }
  jlay_free(&jl);
  return buf_ch(b, ']');
}

static int encode_json_field_item(buf_t *b, capnp_dyn_t *d,
                                  const flat_json_field_t *item, int indent,
                                  int *multiline, int pretty, int depth) {
  rtype_t ft;
  const dyn_field_t *f = item->f;
  const capnp_ptr_t *s = &item->s;
  int rc = 0;

  if (item->is_tag_text)
    return quote_json_string(b, item->tag_text, strlen(item->tag_text));

  if (f->is_group) {
    dyn_struct_t *g = find_struct_id(d, f->group_id);
    if (!g)
      return buf_str(b, "{}");
    /* A group that is not flattened has no default tag name.
     * The field name is that default only after $Json.flatten.
     * The flattened walk passes the field name itself. */
    return encode_json_struct(b, d, g, &item->env, s, &f->sub_disc, NULL,
                              indent, multiline, 1, pretty, depth + 1);
  }
  if (resolve_field_type(d, f, &item->env, &ft))
    return -1;
  if (ft.list_depth > 0) {
    capnp_ptr_t list;
    rtype_t elem = ft;
    elem.list_depth--;
    enc_getp(s, (uint16_t)f->offset, &list);
    enc_expect_list(&list, &elem);
    if (list.kind == CAPNP_PK_NULL && f->has_def_val)
      capnp_getp(&f->def_val, 0, &list);
    rc = encode_json_list(b, d, &elem, &list, indent, multiline, 1, pretty,
                          depth + 1);
    free_rtype(&ft);
    return rc;
  }
  switch (ft.which) {
  case TY_VOID:
    rc = buf_str(b, "null");
    break;
  case TY_BOOL: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, TY_BOOL, &bits);
    rc = buf_str(b, bits ? "true" : "false");
    break;
  }
  case TY_I8:
  case TY_I16:
  case TY_I32: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, ft.which, &bits);
    rc = buf_fmt_i(b, sext(bits, ft.which));
    break;
  }
  case TY_U8:
  case TY_U16:
  case TY_U32: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, ft.which, &bits);
    rc = buf_fmt_u(b, bits);
    break;
  }
  case TY_I64: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, TY_I64, &bits);
    rc = buf_ch(b, '"') || buf_fmt_i(b, (int64_t)bits) || buf_ch(b, '"');
    break;
  }
  case TY_U64: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, TY_U64, &bits);
    rc = buf_ch(b, '"') || buf_fmt_u(b, bits) || buf_ch(b, '"');
    break;
  }
  case TY_F32: {
    uint64_t bits = 0;
    uint32_t u;
    float fv;
    logical_bits_for_type(s, f, TY_F32, &bits);
    u = (uint32_t)bits;
    memcpy(&fv, &u, sizeof(fv));
    rc = encode_json_float(b, (double)fv);
    break;
  }
  case TY_F64: {
    uint64_t bits = 0;
    double dv;
    logical_bits_for_type(s, f, TY_F64, &bits);
    memcpy(&dv, &bits, sizeof(dv));
    rc = encode_json_float(b, dv);
    break;
  }
  case TY_ENUM: {
    uint64_t bits = 0;
    logical_bits_for_type(s, f, TY_ENUM, &bits);
    rc = encode_json_enum(b, d, ft.type_id, (uint16_t)bits);
    break;
  }
  case TY_TEXT: {
    const char *t = "";
    size_t tn = 0;
    if (enc_field_blob(d, s, f, TY_TEXT, (const void **)&t, &tn)) {
      rc = -1;
      break;
    }
    rc = quote_json_string(b, t, tn);
    break;
  }
  case TY_DATA: {
    const uint8_t *p = NULL;
    size_t pn = 0;
    if (enc_field_blob(d, s, f, TY_DATA, (const void **)&p, &pn)) {
      rc = -1;
      break;
    }
    rc = encode_json_data_bytes(b, d, p, pn,
                                drop_json_ann ? 0 : f->json_data_mode, indent,
                                multiline, 1, pretty);
    break;
  }
  case TY_STRUCT: {
    capnp_ptr_t child;
    dyn_struct_t *cs = find_struct_id(d, ft.type_id);
    memset(&child, 0, sizeof(child));
    if (!cs) {
      free_rtype(&ft);
      return -1;
    }
    enc_getp(s, (uint16_t)f->offset, &child);
    enc_expect_struct(&child);
    if (child.kind == CAPNP_PK_NULL && f->has_def_val)
      capnp_getp(&f->def_val, 0, &child);
    if (cs->id == JSON_VALUE_TYPE_ID)
      rc = encode_json_value_top(b, &child, indent, multiline, 1, pretty,
                                 depth + 1);
    else
      rc = encode_json_struct(b, d, cs, &ft.brand, &child, NULL, NULL, indent,
                              multiline, 1, pretty, depth + 1);
    break;
  }
  default:
    json_note_opaque(d, ft.which);
    rc = -1;
    break;
  }
  free_rtype(&ft);
  return rc;
}

static int encode_json_struct(buf_t *b, capnp_dyn_t *d,
                              const dyn_struct_t *st, const brand_env_t *env,
                              const capnp_ptr_t *s,
                              const disc_opts_t *disc_override,
                              const char *union_decl_name, int indent,
                              int *multiline, int has_prefix, int pretty,
                              int depth) {
  flat_json_list_t fl;
  jlay_t jl;
  uint32_t i;
  int sub_indent;
  capnp_ptr_t empty;

  if (depth > value_depth)
    return -1;
  if (st->id == JSON_VALUE_TYPE_ID)
    return encode_json_value_top(b, s, indent, multiline, has_prefix, pretty,
                                 depth);
  s = as_struct(s, &empty);
  memset(&fl, 0, sizeof(fl));
  if (gather_json_fields(d, st, env, s, disc_override, union_decl_name, "",
                         &fl, depth)) {
    free_flat_json_list(&fl);
    return -1;
  }
  if (buf_ch(b, '{')) {
    free_flat_json_list(&fl);
    return -1;
  }
  sub_indent = indent + (fl.count > 1 ? 1 : 0);
  jlay_init(&jl, fl.count, indent, has_prefix, pretty);
  for (i = 0; i < fl.count; i++) {
    int cm = 0;
    if (jlay_open(b, &jl)) {
      jlay_free(&jl);
      free_flat_json_list(&fl);
      return -1;
    }
    if (quote_json_string(b, fl.items[i].name, strlen(fl.items[i].name)) ||
        buf_str(b, pretty ? ": " : ":") ||
        encode_json_field_item(b, d, &fl.items[i], sub_indent, &cm, pretty,
                               depth) ||
        jlay_close(b, &jl, cm)) {
      jlay_free(&jl);
      free_flat_json_list(&fl);
      return -1;
    }
  }
  free_flat_json_list(&fl);
  if (jlay_finish(b, &jl, multiline)) {
    jlay_free(&jl);
    return -1;
  }
  jlay_free(&jl);
  return buf_ch(b, '}');
}
/* JsonCodec::loadAnnotatedHandler stores a null handler, then reads fields.
 * A group loads during that read. A flattened struct loads during that read.
 * The handler key is the struct id plus its brand.
 * A repeated key on that stack is cyclic JSON flattening.
 * Cap'n Proto 1.6.1 reports the cycle and writes 0 bytes.
 * A handler that has finished is reused.
 * 1 struct id reached with 2 brands is 2 handlers.
 * A field that is not flattened is read after the handler is stored.
 * The walk records 1 field before it reads the next field.
 * An earlier repeated name is the error that field reports.
 * The frames live on the heap.
 * Returns 0 when the graph has no cycle, -1 on a cycle, -2 on allocation. */

struct flat_nm {
  char *name;
  int kind;
};
typedef struct flat_nm flat_nm_t;

/* idx holds 1 more than the item index, and 0 for an empty slot.
 * idx has at least 2 slots for each item once n passes FLAT_NM_SMALL, and
 * a shorter list is searched in order. */
#define FLAT_NM_SMALL 16u
typedef struct flat_nms {
  flat_nm_t *items;
  uint32_t n;
  uint32_t cap;
  uint32_t *idx;
  uint32_t icap;
} flat_nms_t;

typedef struct flat_cyc_node {
  dyn_struct_t *st;
  brand_env_t brand;
  /* An enum dependency has no struct. */
  dyn_enum_t *en;
  uint32_t i;
  int state;
  /* Names recorded for this handler before it is stored.
   * Field i is recorded before field i + 1 is read. */
  flat_nms_t names;
  int names_ready;
  /* Discriminant values are a second table.
   * unionTagValues rejects a repeated value. */
  flat_nms_t tags;
} flat_cyc_node_t;

static void flat_nms_free(flat_nms_t *s);

static int cyc_grow(flat_cyc_node_t **arr, uint32_t *cap, uint32_t need) {
  uint32_t ncap;
  flat_cyc_node_t *p;
  if (need <= *cap)
    return 0;
  ncap = *cap ? *cap : 8u;
  while (ncap < need) {
    if (ncap > UINT32_MAX / 2u)
      return -1;
    ncap *= 2u;
  }
  p = (flat_cyc_node_t *)realloc(*arr, (size_t)ncap * sizeof(*p));
  if (!p)
    return -1;
  memset(p + *cap, 0, (size_t)(ncap - *cap) * sizeof(*p));
  *arr = p;
  *cap = ncap;
  return 0;
}

/* Subtracts 1 for the handler, and 1 for each type binding in the brand
 * and for each list level of that binding. A binding's own brand is
 * interned and was spent when it was read.
 * 0 is ok, -1 is a spent budget. */
static int brand_spend(const brand_env_t *env, uint32_t *left) {
  uint32_t i, j;
  if (!*left)
    return -1;
  (*left)--;
  if (!env || !env->scopes)
    return 0;
  for (i = 0; i < env->nscopes; i++) {
    for (j = 0; j < env->scopes[i].nbinds; j++) {
      const rtype_t *b = &env->scopes[i].binds[j];
      uint32_t n = 1u + b->list_depth;
      if (n > *left)
        return -1;
      *left -= n;
    }
  }
  return 0;
}

static void cyc_free_nodes(flat_cyc_node_t *arr, uint32_t n) {
  uint32_t i;
  if (!arr)
    return;
  for (i = 0; i < n; i++) {
    free_brand_env(&arr[i].brand);
    flat_nms_free(&arr[i].names);
    flat_nms_free(&arr[i].tags);
  }
}

/* 0 on no edge, -1 on allocation failure, -3 on a brand past the walk budget.
 * immediate is 1 for a group or a flattened struct.
 * depend is 1 for a struct read after the handler is stored.
 * A flattened Json.Value is 1 annotated handler.
 * Its List(Value) field is a dependency of that handler.
 * The special handler conflicts with that dependency, after this
 * handler's fields have been recorded. */
static int flat_take_edge(capnp_dyn_t *d, const dyn_field_t *f,
                          const brand_env_t *env, dyn_struct_t **sub,
                          brand_env_t *sub_brand, int *immediate, int *depend) {
  rtype_t ft;
  int lists, bad, spent;
  *sub = NULL;
  *immediate = 0;
  *depend = 0;
  memset(sub_brand, 0, sizeof(*sub_brand));
  if (!f)
    return 0;
  if (f->is_group) {
    *sub = find_struct_id(d, f->group_id);
    if (!*sub || (*sub)->id == JSON_VALUE_TYPE_ID)
      return 0;
    if (clone_brand_env(env, sub_brand))
      return -1;
    *immediate = 1;
    return 0;
  }
  if (!f->has_type_proto)
    return 0;
  bad = resolve_field_type(d, f, env, &ft);
  spent = bind_copies == 0;
  if (bad)
    return spent ? -3 : -1;
  lists = ft.list_depth;
  if (ft.which != TY_STRUCT) {
    free_rtype(&ft);
    return 0;
  }
  *sub = find_struct_id(d, ft.type_id);
  if (!*sub) {
    free_rtype(&ft);
    return 0;
  }
  *sub_brand = ft.brand;
  memset(&ft.brand, 0, sizeof(ft.brand));
  free_rtype(&ft);
  if (f->json_flatten && lists == 0)
    *immediate = 1;
  else
    *depend = 1;
  return 0;
}

/* The struct a field reaches, after list elements.
 * through_list is 1 when any element step was a list. */
static dyn_struct_t *flat_field_struct(const capnp_dyn_t *d, const dyn_field_t *f,
                                      int *through_list) {
  capnp_ptr_t cur;
  int depth = 0;

  if (through_list)
    *through_list = 0;
  if (!f)
    return NULL;
  if (f->is_group)
    return find_struct_id(d, f->group_id);
  if (!f->has_type_proto)
    return NULL;
  cur = f->type_proto;
  while (depth <= TYPE_MAX_DEPTH && cur.kind == CAPNP_PK_STRUCT) {
    uint16_t w = capnp_get_u16(&cur, 0, 0xffff);
    capnp_ptr_t el;
    if (w == TY_STRUCT)
      return find_struct_id(d, capnp_get_u64(&cur, 8, 0));
    if (w != TY_LIST)
      return NULL;
    if (through_list)
      *through_list = 1;
    if (capnp_getp(&cur, 0, &el) != CAPNP_OK || el.kind != CAPNP_PK_STRUCT)
      return NULL;
    cur = el;
    depth++;
  }
  return NULL;
}

static const char *struct_display_name(const dyn_struct_t *st) {
  const char *shown =
      st && st->name && st->name[0] ? st->name
                                    : (st && st->short_name ? st->short_name : "");
  if (st && st->node_ptr.kind == CAPNP_PK_STRUCT) {
    const char *disp = node_text(&st->node_ptr, 0);
    if (disp && disp[0])
      shown = disp;
  }
  return shown ? shown : "";
}

/* kind 0 is a normal field, a union tag, or a union value name.
 * kind 1 is flattened from an ordinary field.
 * kind 2 is flattened from a union arm.
 * JsonCodec inserts tags and ordinary fields.
 * A flattened name is upserted.
 * 2 flattened union arms may share a name.
 * Every other repeat is rejected.
 * The handler key is the struct id plus the brand.
 * A finished handler is reused, so a 2600 struct chain stays on the heap. */
typedef struct flat_name_set {
  const dyn_struct_t *st;
  brand_env_t brand;
  flat_nms_t names;
} flat_name_set_t;

typedef struct flat_name_cache {
  flat_name_set_t *items;
  uint32_t n;
  uint32_t cap;
  /* count is 1 more than the item index. */
  path_set_t idx;
} flat_name_cache_t;

typedef struct name_frame {
  const dyn_struct_t *st;
  const brand_env_t *brand;
  struct name_frame *prev;
} name_frame_t;

static void flat_nms_free(flat_nms_t *s) {
  uint32_t i;
  for (i = 0; i < s->n; i++)
    free(s->items[i].name);
  free(s->items);
  free(s->idx);
  memset(s, 0, sizeof(*s));
}

static void flat_name_cache_free(flat_name_cache_t *c) {
  uint32_t i;
  if (!c)
    return;
  for (i = 0; i < c->n; i++) {
    free_brand_env(&c->items[i].brand);
    flat_nms_free(&c->items[i].names);
  }
  free(c->items);
  c->items = NULL;
  c->n = 0;
  c->cap = 0;
  path_free(&c->idx);
}

static flat_name_set_t *flat_name_find(const flat_name_cache_t *c,
                                       const dyn_struct_t *st,
                                       const brand_env_t *brand) {
  const path_slot_t *sl;
  if (!c || !st)
    return NULL;
  sl = path_find(&c->idx, st->id, path_key(brand));
  if (!sl || !sl->count)
    return NULL;
  return (flat_name_set_t *)&c->items[sl->count - 1u];
}


static int flat_nm_find(const flat_nms_t *s, const char *name) {
  uint32_t i;
  if (!s->icap) {
    for (i = 0; i < s->n; i++) {
      if (strcmp(s->items[i].name, name) == 0)
        return (int)i;
    }
    return -1;
  }
  for (i = name_hash(name) & (s->icap - 1u); s->idx[i];
       i = (i + 1u) & (s->icap - 1u)) {
    if (strcmp(s->items[s->idx[i] - 1u].name, name) == 0)
      return (int)(s->idx[i] - 1u);
  }
  return -1;
}

static void flat_nm_slot(flat_nms_t *s, uint32_t item) {
  uint32_t i;
  for (i = name_hash(s->items[item].name) & (s->icap - 1u); s->idx[i];
       i = (i + 1u) & (s->icap - 1u))
    ;
  s->idx[i] = item + 1u;
}

static int flat_nm_push(flat_nms_t *s, const char *name, int kind) {
  size_t nb;
  char *copy;
  if (s->n >= INT_MAX)
    return -2;
  if (s->n == s->cap) {
    uint32_t ncap = s->cap ? s->cap * 2u : 8u;
    flat_nm_t *ni;
    if (s->cap > UINT32_MAX / 2u)
      return -2;
    ni = (flat_nm_t *)realloc(s->items, (size_t)ncap * sizeof(*ni));
    if (!ni)
      return -2;
    s->items = ni;
    s->cap = ncap;
  }
  if (s->n >= FLAT_NM_SMALL && (s->n + 1u) * 2u > s->icap) {
    uint32_t ncap = s->icap ? s->icap * 2u : FLAT_NM_SMALL * 4u, j;
    uint32_t *ni;
    if (s->icap > UINT32_MAX / 4u)
      return -2;
    ni = (uint32_t *)calloc(ncap, sizeof(*ni));
    if (!ni)
      return -2;
    free(s->idx);
    s->idx = ni;
    s->icap = ncap;
    for (j = 0; j < s->n; j++)
      flat_nm_slot(s, j);
  }
  nb = strlen(name);
  copy = (char *)malloc(nb + 1u);
  if (!copy)
    return -2;
  memcpy(copy, name, nb + 1u);
  s->items[s->n].name = copy;
  s->items[s->n].kind = kind;
  if (s->icap)
    flat_nm_slot(s, s->n);
  s->n++;
  return 0;
}

static char *flat_prefixed(const char *prefix, const char *name) {
  size_t pn = prefix ? strlen(prefix) : 0;
  size_t nn = strlen(name);
  char *s;
  if (pn > SIZE_MAX - nn - 1u)
    return NULL;
  s = (char *)malloc(pn + nn + 1u);
  if (!s)
    return NULL;
  if (pn)
    memcpy(s, prefix, pn);
  memcpy(s + pn, name, nn + 1u);
  return s;
}

/* A 640 byte buffer kept 639 bytes of the sentence.
 * A field name of 600 characters keeps every character.
 * A display name of 500 characters keeps every character.
 * The stored text is the full name. */
static char *flat_err_text(const char *fmt, const char *a, const char *b) {
  int n;
  char *msg;
  if (!a)
    a = "";
  if (!b)
    b = "";
  n = snprintf(NULL, 0, fmt, a, b);
  if (n < 0 || (size_t)n >= SIZE_MAX)
    return NULL;
  msg = (char *)malloc((size_t)n + 1u);
  if (!msg)
    return NULL;
  snprintf(msg, (size_t)n + 1u, fmt, a, b);
  return msg;
}

static void flat_err_set(capnp_dyn_t *d, const char *fmt, const char *a,
                         const char *b, const char *fallback) {
  char *msg = flat_err_text(fmt, a, b);
  if (!msg) {
    dyn_set_err(d, fallback ? fallback : "");
    return;
  }
  dyn_set_err(d, msg);
  free(msg);
}

static void flat_type_err(capnp_dyn_t *d, const dyn_field_t *f,
                          const dyn_struct_t *st) {
  /* The last pointer read names a type read that ran out of the
   * request's 8 Mi word traversal limit, not a type that is not a struct. */
  if (capnp_load_fault(&d->msg).what == CAPNP_FAULT_TRAVERSAL) {
    flat_err_set(d,
                 "Exceeded message traversal limit.  See capnp::ReaderOptions.; "
                 "fieldName = %s; typeName = %s",
                 f && f->name && f->name[0] ? f->name : "",
                 struct_display_name(st), "Exceeded message traversal limit");
    return;
  }
  flat_err_set(d,
               "expected type.isStruct(); only struct types can be flattened; "
               "fieldName = %s; typeName = %s",
               f && f->name && f->name[0] ? f->name : "",
               struct_display_name(st),
               "expected type.isStruct(); only struct types can be flattened");
}

static void flat_row_err(capnp_dyn_t *d) {
  dyn_set_err(d, "inserted row already exists in table");
}

static void flat_clash_err(capnp_dyn_t *d) {
  dyn_set_err(d, "expected existing.type == FieldNameInfo::FLATTENED_FROM_UNION "
                 "&& replacement.type == FieldNameInfo::FLATTENED_FROM_UNION; "
                 "flattened members have the same name and are not mutually "
                 "exclusive");
}

static _Thread_local int bind_reported;

static void flat_bind_err(capnp_dyn_t *d, const dyn_struct_t *st) {
  bind_reported = 1;
  flat_err_set(d, "too many generic type bindings for JSON; typeName = %s%s",
               struct_display_name(st), "",
               "too many generic type bindings for JSON");
}

static void flat_cycle_err(capnp_dyn_t *d, const dyn_struct_t *st) {
  const char *shown = struct_display_name(st);
  flat_err_set(d,
               "expected existing != nullptr [(can't stringify) != nullptr]; "
               "cyclic JSON flattening detected; "
               "schema.getProto().getDisplayName() = %s",
               shown ? shown : "", "",
               "cyclic JSON flattening detected");
}

/* 0 inserted. -1 the name is already present. -2 allocation failed.
 * An empty name is a name. */
static int flat_nm_insert(capnp_dyn_t *d, flat_nms_t *s, const char *name) {
  if (!name)
    return 0;
  if (flat_nm_find(s, name) >= 0) {
    flat_row_err(d);
    return -1;
  }
  return flat_nm_push(s, name, 0);
}

/* 0 upserted.
 * -1 reports a repeated name.
 * 2 union arms may share 1 name.
 * -2 reports allocation failure. */
static int flat_nm_upsert(capnp_dyn_t *d, flat_nms_t *s, const char *name,
                          int kind) {
  int i;
  if (!name)
    return 0;
  i = flat_nm_find(s, name);
  if (i >= 0) {
    if (s->items[i].kind == 2 && kind == 2)
      return 0;
    flat_clash_err(d);
    return -1;
  }
  return flat_nm_push(s, name, kind);
}

/* One dependency list. The next list sits above its caller. */
typedef struct dep_span {
  uint32_t next;
  uint32_t end;
} dep_span_t;

static int span_push(dep_span_t **spans, uint32_t *n, uint32_t *cap,
                     uint32_t next, uint32_t end) {
  dep_span_t *ni;
  uint32_t ncap;
  if (next >= end)
    return 0;
  if (*n == *cap) {
    ncap = *cap ? *cap * 2u : 8u;
    if (*cap > UINT32_MAX / 2u)
      return -1;
    ni = (dep_span_t *)realloc(*spans, (size_t)ncap * sizeof(*ni));
    if (!ni)
      return -1;
    *spans = ni;
    *cap = ncap;
  }
  (*spans)[*n].next = next;
  (*spans)[*n].end = end;
  (*n)++;
  return 0;
}

/* 0 when this enum's JSON names are unique.
 * -1 reports a repeated enumerant name.
 * -2 reports allocation failure.
 * AnnotatedEnumHandler inserts 1 name per enumerant. */
static int flat_enum_names(capnp_dyn_t *d, const dyn_enum_t *en) {
  flat_nms_t items;
  uint32_t i;
  int rc = 0;
  if (!en)
    return 0;
  memset(&items, 0, sizeof(items));
  for (i = 0; rc == 0 && i < en->nvals; i++) {
    const char *nm = en->vals[i].json_name ? en->vals[i].json_name : "";
    if (en->vals[i].json_err) {
      dyn_set_err(d, en->vals[i].json_err);
      rc = -1;
      break;
    }
    rc = flat_nm_insert(d, &items, nm);
  }
  flat_nms_free(&items);
  return rc;
}

/* 0 when an enum field is queued.
 * A group or a type other than an enum returns 0.
 * -1 reports allocation failure.
 * List elements unwrap to the enum.
 * An enum that already has a handler is not queued again.
 * A copy that is only queued, and not yet run, is not that handler.
 * The nested copy still runs before the next sibling. */
static int flat_queue_enum(capnp_dyn_t *d, const dyn_field_t *f,
                           const brand_env_t *env, flat_cyc_node_t **queue,
                           uint32_t *qcap, uint32_t *nq, dyn_enum_t **edone,
                           uint32_t nedone) {
  rtype_t ft;
  dyn_enum_t *en;
  uint32_t i;
  if (!f || f->is_group || !f->has_type_proto)
    return 0;
  if (resolve_field_type(d, f, env, &ft))
    return -1;
  if (ft.which != TY_ENUM) {
    free_rtype(&ft);
    return 0;
  }
  en = find_enum_id(d, ft.type_id);
  free_rtype(&ft);
  if (!en)
    return 0;
  for (i = 0; i < nedone; i++) {
    if (edone[i] == en)
      return 0;
  }
  if (cyc_grow(queue, qcap, *nq + 1u))
    return -1;
  memset(&(*queue)[*nq], 0, sizeof((*queue)[*nq]));
  (*queue)[*nq].en = en;
  (*nq)++;
  return 0;
}

static int flat_names_build(capnp_dyn_t *d, const dyn_struct_t *st,
                            const brand_env_t *brand, flat_name_cache_t *cache,
                            name_frame_t *stack);

/* 0 when the discriminator names are recorded.
 * -1 reports a repeated name.
 * -2 reports allocation failure.
 * JsonCodec inserts the tag and the value name before the fields.
 * An empty name is a name. */
static int flat_open_names(capnp_dyn_t *d, const dyn_struct_t *st,
                           flat_nms_t *items) {
  int rc;
  if (!st || !st->disc_opts.present)
    return 0;
  if (st->disc_opts.has_name) {
    rc = flat_nm_insert(d, items,
                        st->disc_opts.name ? st->disc_opts.name : "");
    if (rc)
      return rc;
  }
  if (st->disc_opts.has_value_name) {
    rc = flat_nm_insert(d, items,
                        st->disc_opts.value_name ? st->disc_opts.value_name
                                                 : "");
    if (rc)
      return rc;
  }
  return 0;
}

/* 0 when the discriminant value is recorded.
 * -1 reports a repeated value.
 * -2 reports allocation failure.
 * The value table is separate from the field names.
 * A union arm records its value after its field names. */
static int flat_note_disc(capnp_dyn_t *d, const dyn_field_t *f, int is_u,
                          flat_nms_t *tags) {
  const char *dn;
  if (!is_u)
    return 0;
  dn = f && f->disc_name ? f->disc_name : "";
  if (flat_nm_find(tags, dn) >= 0) {
    flat_row_err(d);
    return -1;
  }
  return flat_nm_push(tags, dn, 0);
}

/* 0 when this field is recorded.
 * -1 reports only struct types can be flattened, or a repeated name.
 * -2 reports allocation failure.
 * A finished child handler is reused.
 * A missing child is built by this same walk.
 * Json.Value keeps the special handler.
 * A union arm then records its discriminant value. */
static int flat_add_field(capnp_dyn_t *d, const dyn_struct_t *st,
                          const brand_env_t *brand, flat_name_cache_t *cache,
                          name_frame_t *stack, const dyn_field_t *f,
                          flat_nms_t *items, flat_nms_t *tags) {
  int is_u;
  if (!f)
    return 0;
  is_u = (f->disc != 0xffff && st && st->disc_count > 0);
  if (f->json_flatten) {
    const dyn_struct_t *sub = NULL;
    brand_env_t child_brand;
    flat_name_set_t *got;
    int kind = is_u ? 2 : 1;
    uint32_t k;
    memset(&child_brand, 0, sizeof(child_brand));
    if (f->is_group) {
      sub = find_struct_id(d, f->group_id);
      if (!sub) {
        flat_type_err(d, f, st);
        return -1;
      }
      if (clone_brand_env(brand, &child_brand))
        return -2;
    } else {
      rtype_t ft;
      if (!f->has_type_proto) {
        flat_type_err(d, f, st);
        return -1;
      }
      if (resolve_field_type(d, f, brand, &ft))
        return -1;
      if (ft.list_depth != 0 || ft.which != TY_STRUCT) {
        free_rtype(&ft);
        flat_type_err(d, f, st);
        return -1;
      }
      sub = find_struct_id(d, ft.type_id);
      if (!sub) {
        free_rtype(&ft);
        flat_type_err(d, f, st);
        return -1;
      }
      child_brand = ft.brand;
      memset(&ft.brand, 0, sizeof(ft.brand));
      free_rtype(&ft);
    }
    if (!flat_name_find(cache, sub, &child_brand)) {
      int cr = flat_names_build(d, sub, &child_brand, cache, stack);
      if (cr) {
        free_brand_env(&child_brand);
        return cr;
      }
    }
    got = flat_name_find(cache, sub, &child_brand);
    if (!got) {
      free_brand_env(&child_brand);
      return -2;
    }
    for (k = 0; k < got->names.n; k++) {
      char *full = flat_prefixed(f->flatten_prefix, got->names.items[k].name);
      int ur;
      if (!full) {
        free_brand_env(&child_brand);
        return -2;
      }
      ur = flat_nm_upsert(d, items, full, kind);
      free(full);
      if (ur) {
        free_brand_env(&child_brand);
        return ur;
      }
    }
    free_brand_env(&child_brand);
    return flat_note_disc(d, f, is_u, tags);
  }
  if (!(is_u && st->disc_opts.present && st->disc_opts.has_value_name)) {
    int ir = flat_nm_insert(d, items, json_out_name(f));
    if (ir)
      return ir;
  }
  return flat_note_disc(d, f, is_u, tags);
}

/* The finished name list moves into the cache.
 * On failure the caller still owns the list. */
static int flat_name_store(flat_name_cache_t *cache, const dyn_struct_t *st,
                           const brand_env_t *brand, flat_nms_t *items) {
  flat_name_set_t *slot;
  if (cache->n == cache->cap) {
    uint32_t ncap = cache->cap ? cache->cap * 2u : 8u;
    flat_name_set_t *ni;
    if (cache->cap > UINT32_MAX / 2u)
      return -2;
    ni = (flat_name_set_t *)realloc(cache->items, (size_t)ncap * sizeof(*ni));
    if (!ni)
      return -2;
    cache->items = ni;
    cache->cap = ncap;
  }
  slot = &cache->items[cache->n];
  memset(slot, 0, sizeof(*slot));
  slot->st = st;
  if (clone_brand_env(brand, &slot->brand))
    return -2;
  if (path_add(&cache->idx, st->id, brand)) {
    free_brand_env(&slot->brand);
    return -2;
  }
  path_find(&cache->idx, st->id, path_key(brand))->count = cache->n + 1u;
  slot->names = *items;
  cache->n++;
  memset(items, 0, sizeof(*items));
  return 0;
}

/* 0 when this struct's JSON names match JsonCodec.
 * -1 reports only struct types can be flattened, or a repeated name.
 * -2 reports allocation failure.
 * The handler key is the struct id plus the brand.
 * A finished handler is reused. */
static int flat_struct_require(capnp_dyn_t *d, const dyn_struct_t *st,
                               const brand_env_t *brand,
                               flat_name_cache_t *cache) {
  if (!st)
    return 0;
  if (flat_name_find(cache, st, brand))
    return 0;
  return flat_names_build(d, st, brand, cache, NULL);
}

static int flat_names_build(capnp_dyn_t *d, const dyn_struct_t *st,
                            const brand_env_t *brand, flat_name_cache_t *cache,
                            name_frame_t *stack) {
  flat_nms_t items, tags;
  uint32_t i;
  name_frame_t frame;
  name_frame_t *p;
  int rc = 0;

  if (!st)
    return 0;
  for (p = stack; p; p = p->prev) {
    if (p->st && p->st->id == st->id && brand_same(p->brand, brand)) {
      flat_cycle_err(d, st);
      return -1;
    }
  }
  frame.st = st;
  frame.brand = brand;
  frame.prev = stack;
  memset(&items, 0, sizeof(items));
  memset(&tags, 0, sizeof(tags));

  rc = flat_open_names(d, st, &items);
  for (i = 0; !rc && i < st->nfields; i++)
    rc = flat_add_field(d, st, brand, cache, &frame, &st->fields[i], &items,
                        &tags);
  if (!rc)
    rc = flat_name_store(cache, st, brand, &items);
  flat_nms_free(&items);
  flat_nms_free(&tags);
  return rc;
}

/* Record the field the frame is on.
 * The caller records this field before it reads the next field. */
static int flat_note_field(capnp_dyn_t *d, flat_cyc_node_t *fr,
                           flat_name_cache_t *cache) {
  name_frame_t frame;
  if (!fr->st || fr->i >= fr->st->nfields)
    return -1;
  frame.st = fr->st;
  frame.brand = &fr->brand;
  frame.prev = NULL;
  return flat_add_field(d, fr->st, &fr->brand, cache, &frame,
                        &fr->st->fields[fr->i], &fr->names, &fr->tags);
}

/* The checks JsonCodec makes as it reads the annotations of a field,
 * in annotation order. -1 sets the 1.6.1 error. */
static int json_field_checks(capnp_dyn_t *d, const dyn_field_t *f,
                             const dyn_struct_t *st, const brand_env_t *brand) {
  uint8_t i;
  for (i = 0; i < f->njson_chk; i++) {
    uint8_t c = f->json_chk[i];
    if (c == JCHK_FLATTEN && !f->is_group) {
      int through = 0;
      dyn_struct_t *raw = flat_field_struct(d, f, &through);
      if (through || !raw) {
        uint16_t tw = 0xffff;
        if (f->has_type_proto)
          tw = capnp_get_u16(&f->type_proto, 0, 0xffff);
        if (tw != TY_ANY) {
          flat_type_err(d, f, st);
          return -1;
        }
      }
    } else if (c == JCHK_DISC && !f->is_group) {
      dyn_set_err(d, "expected fieldProto.isGroup(); only unions can have "
                     "discriminator");
      return -1;
    } else if (c == JCHK_BASE64 || c == JCHK_HEX) {
      uint16_t tw = 0xffff;
      int data = 0;
      if (!f->is_group && f->has_type_proto)
        tw = capnp_get_u16(&f->type_proto, 0, 0xffff);
      if (tw == TY_DATA) {
        data = 1;
      } else if (tw == TY_ANY) {
        rtype_t ft;
        if (resolve_field_type(d, f, brand, &ft) == 0) {
          data = ft.list_depth == 0 && ft.which == TY_DATA;
          free_rtype(&ft);
        }
      }
      if (!data) {
        dyn_set_err(d, c == JCHK_BASE64
                           ? "expected field.getType().isData(); only Data "
                             "can be marked for base64 encoding"
                           : "expected field.getType().isData(); only Data "
                             "can be marked for hex encoding");
        return -1;
      }
    }
  }
  return 0;
}

static int flat_json_cycle_walk(capnp_dyn_t *d, dyn_struct_t *root,
                                const brand_env_t *root_brand) {
  flat_cyc_node_t *stack = NULL, *done = NULL, *queue = NULL;
  dep_span_t *spans = NULL;
  dyn_enum_t **edone = NULL;
  flat_name_cache_t ncache;
  path_set_t dset, sset;
  uint32_t scap = 0, dcap = 0, qcap = 0, nfr = 0, ndone = 0, nq = 0;
  uint32_t nspan = 0, spancap = 0, nedone = 0, edcap = 0;
  uint32_t child_base = 0;
  dyn_struct_t *hit = NULL;
  int json_value_annotated = 0;
  int walking_dep = 0;
  int span_ready = 0;
  int rc = 0;

  memset(&ncache, 0, sizeof(ncache));
  memset(&dset, 0, sizeof(dset));
  memset(&sset, 0, sizeof(sset));

  if (!d || !root)
    return 0;
  scap = d->nstructs ? d->nstructs : 1u;
  dcap = scap;
  stack = (flat_cyc_node_t *)calloc(scap, sizeof(*stack));
  done = (flat_cyc_node_t *)calloc(dcap, sizeof(*done));
  if (!stack || !done) {
    free(stack);
    free(done);
    free(spans);
    free(edone);
    flat_name_cache_free(&ncache);
    return -2;
  }
  stack[0].st = root;
  if (clone_brand_env(root_brand, &stack[0].brand)) {
    free(stack);
    free(done);
    free(spans);
    free(edone);
    flat_name_cache_free(&ncache);
    return -2;
  }
  nfr = 1;
  /* handleByAnnotation finishes 1 dependency before the next sibling.
   * A nested dependency is its own list.
   * An enum dependency inserts its enumerant names. */
  while (nfr > 0 || !span_ready || nspan > 0) {
    flat_cyc_node_t *fr;
    if (nfr == 0) {
      flat_cyc_node_t item;
      uint32_t idx;
      if (walking_dep) {
        if (span_push(&spans, &nspan, &spancap, child_base, nq)) {
          rc = -2;
          break;
        }
        walking_dep = 0;
      }
      if (!span_ready) {
        if (span_push(&spans, &nspan, &spancap, 0, nq)) {
          rc = -2;
          break;
        }
        span_ready = 1;
      }
      while (nspan > 0 && spans[nspan - 1].next >= spans[nspan - 1].end)
        nspan--;
      if (nspan == 0)
        break;
      idx = spans[nspan - 1].next++;
      item = queue[idx];
      memset(&queue[idx], 0, sizeof(queue[idx]));
      if (item.en) {
        uint32_t ei;
        int seen = 0;
        int er;
        for (ei = 0; ei < nedone; ei++) {
          if (edone[ei] == item.en) {
            seen = 1;
            break;
          }
        }
        if (seen)
          continue;
        er = flat_enum_names(d, item.en);
        if (er) {
          rc = er;
          break;
        }
        if (nedone == edcap) {
          uint32_t ncap = edcap ? edcap * 2u : 8u;
          dyn_enum_t **ni;
          if (edcap > UINT32_MAX / 2u) {
            rc = -2;
            break;
          }
          ni = (dyn_enum_t **)realloc(edone, (size_t)ncap * sizeof(*ni));
          if (!ni) {
            rc = -2;
            break;
          }
          edone = ni;
          edcap = ncap;
        }
        edone[nedone++] = item.en;
        continue;
      }
      /* The annotated handler is stored before this dependency runs.
       * handleByAnnotation then registers the special handler.
       * A plain Json.Value field never stored that annotated handler. */
      if (item.st && item.st->id == JSON_VALUE_TYPE_ID) {
        if (json_value_annotated) {
          dyn_set_err(d, "expected existing == replacement; "
                         "type already has a different registered handler");
          free_brand_env(&item.brand);
          rc = -1;
          break;
        }
        free_brand_env(&item.brand);
        continue;
      }
      if (!item.st || (item.st && path_has(&dset, item.st->id, &item.brand))) {
        free_brand_env(&item.brand);
        continue;
      }
      child_base = nq;
      walking_dep = 1;
      stack[0] = item;
      stack[0].i = 0;
      stack[0].state = 0;
      nfr = 1;
    }
    fr = &stack[nfr - 1];
    if (fr->state == 0) {
      if (!fr->st || path_has(&dset, fr->st->id, &fr->brand)) {
        free_brand_env(&fr->brand);
        memset(fr, 0, sizeof(*fr));
        nfr--;
        continue;
      }
      if (nfr > 1 && path_has(&sset, fr->st->id, &fr->brand)) {
        hit = fr->st;
        break;
      }
      if (path_add(&sset, fr->st->id, &fr->brand)) {
        rc = -2;
        break;
      }
      if (brand_spend(&fr->brand, &bind_copies)) {
        flat_bind_err(d, fr->st);
        rc = -1;
        break;
      }
      if (fr->st->json_err) {
        dyn_set_err(d, fr->st->json_err);
        rc = -1;
        break;
      }
      fr->i = 0;
      fr->state = 1;
      if (!fr->names_ready) {
        int ar = flat_open_names(d, fr->st, &fr->names);
        fr->names_ready = 1;
        if (ar) {
          rc = ar;
          break;
        }
      }
    }
    if (fr->state == 2) {
      /* The child handler has finished. Record this field, then read the next. */
      int ar = flat_note_field(d, fr, &ncache);
      if (ar) {
        rc = ar;
        break;
      }
      fr->i++;
      fr->state = 1;
    }
    if (fr->state == 1) {
      int pushed = 0;
      while (fr->i < fr->st->nfields) {
        const dyn_field_t *f = &fr->st->fields[fr->i];
        dyn_struct_t *sub = NULL;
        brand_env_t edge;
        int immediate = 0, depend = 0;
        memset(&edge, 0, sizeof(edge));
        if (f->no_type) {
          dyn_set_err(d, k_unreachable);
          rc = -1;
          break;
        }
        if (f->json_err) {
          dyn_set_err(d, f->json_err);
          rc = -1;
          break;
        }
        rc = json_field_checks(d, f, fr->st, &fr->brand);
        if (rc)
          break;
        {
          int er = flat_take_edge(d, f, &fr->brand, &sub, &edge, &immediate,
                                  &depend);
          if (er == -3)
            flat_bind_err(d, fr->st);
          if (er) {
            rc = er == -3 ? -1 : -2;
            break;
          }
        }
        if (depend && sub) {
          /* A struct already in the queue can belong to a later sibling.
           * handleByAnnotation still runs this nested copy first.
           * A finished handler is the only copy that is skipped. */
          if (!path_has(&dset, sub->id, &edge)) {
            if (cyc_grow(&queue, &qcap, nq + 1u)) {
              free_brand_env(&edge);
              rc = -2;
              break;
            }
            queue[nq].st = sub;
            queue[nq].brand = edge;
            queue[nq].en = NULL;
            queue[nq].i = 0;
            queue[nq].state = 0;
            memset(&edge, 0, sizeof(edge));
            nq++;
          }
        }
        if (flat_queue_enum(d, f, &fr->brand, &queue, &qcap, &nq, edone,
                            nedone)) {
          /* The field brand is still here when the enum queue fails. */
          free_brand_env(&edge);
          rc = -2;
          break;
        }
        if (immediate && sub) {
          if (path_has(&sset, sub->id, &edge)) {
            free_brand_env(&edge);
            hit = sub;
            break;
          }
          if (!path_has(&dset, sub->id, &edge)) {
            if (cyc_grow(&stack, &scap, nfr + 1u)) {
              free_brand_env(&edge);
              rc = -2;
              break;
            }
            fr = &stack[nfr - 1];
            fr->state = 2;
            stack[nfr].st = sub;
            stack[nfr].brand = edge;
            stack[nfr].i = 0;
            stack[nfr].state = 0;
            memset(&edge, 0, sizeof(edge));
            nfr++;
            pushed = 1;
            break;
          }
        }
        free_brand_env(&edge);
        {
          /* This field did not push a child. Record it before the next field. */
          int ar = flat_note_field(d, fr, &ncache);
          if (ar) {
            rc = ar;
            break;
          }
        }
        fr->i++;
      }
      if (rc || hit)
        break;
      if (pushed)
        continue;
      if (!flat_name_find(&ncache, fr->st, &fr->brand)) {
        int sr = flat_name_store(&ncache, fr->st, &fr->brand, &fr->names);
        if (sr) {
          rc = sr;
          break;
        }
      }
      {
        int nr = flat_struct_require(d, fr->st, &fr->brand, &ncache);
        if (nr) {
          rc = nr;
          break;
        }
      }
      /* A flattened Json.Value stores the annotated handler.
       * The root Json.Value keeps the special handler.
       * The List(Value) dependency then reports the handler conflict. */
      if (fr->st && fr->st->id == JSON_VALUE_TYPE_ID && nfr > 1)
        json_value_annotated = 1;
      if (cyc_grow(&done, &dcap, ndone + 1u) ||
          path_add(&dset, fr->st->id, &fr->brand)) {
        rc = -2;
        break;
      }
      path_del(&sset, fr->st->id, &fr->brand);
      done[ndone] = *fr;
      memset(fr, 0, sizeof(*fr));
      ndone++;
      nfr--;
    }
  }
  if (hit && !rc) {
    flat_cycle_err(d, hit);
    rc = -1;
  }
  /* A type read of the struct on top spent the budget. */
  if (rc && bind_copies == 0 && !bind_reported && nfr && stack[nfr - 1].st) {
    flat_bind_err(d, stack[nfr - 1].st);
    rc = -1;
  }
  cyc_free_nodes(stack, nfr);
  cyc_free_nodes(done, ndone);
  cyc_free_nodes(queue, nq);
  free(stack);
  free(done);
  free(queue);
  free(spans);
  free(edone);
  flat_name_cache_free(&ncache);
  path_free(&dset);
  path_free(&sset);
  return rc;
}

/* Every type read and every handler of 1 walk spends from a budget of
 * JSON_BIND_LIMIT plus 1 for each pointer word of the schema request. A type read
 * that finds the budget spent fails the walk, and is reported against the
 * root. */
static int flat_json_cycle(capnp_dyn_t *d, dyn_struct_t *root,
                           const brand_env_t *root_brand) {
  uint64_t words;
  int rc;
  if (!d || !root)
    return 0;
  words = d->ptr_words;
  if (words > UINT32_MAX - 1u - JSON_BIND_LIMIT)
    words = UINT32_MAX - 1u - JSON_BIND_LIMIT;
  bind_copies = JSON_BIND_LIMIT + (uint32_t)words;
  bind_reported = 0;
  rc = flat_json_cycle_walk(d, root, root_brand);
  if (rc && bind_copies == 0 && !bind_reported) {
    flat_bind_err(d, root);
    rc = -1;
  }
  bind_copies = UINT32_MAX;
  return rc;
}

/* With @wire_err set, a walk that met reader errors keeps its output and
 * reports the first error there. */
static int encode_root_impl(capnp_dyn_t *d, const char *type_name,
                            const capnp_ptr_t *s, int json, int pretty,
                            char **out, size_t *len, int *wire_err) {
  rtype_t rt;
  dyn_struct_t *st = NULL;
  capnp_ptr_t empty;
  buf_t b;
  int rc;
  if (!d || !s || !out || !len)
    return CAPNP_ERR_ARG;
  if (s->kind == CAPNP_PK_NULL) {
    empty = *s;
    empty.kind = CAPNP_PK_STRUCT;
    empty.dwords = 0;
    empty.pwords = 0;
    empty.data_bits = 0;
    empty.body_byte = 0;
    s = &empty;
  }
  *out = NULL;
  *len = 0;
  dyn_call_begin(d);
  dyn_set_err(d, "");
  encode_oom = 0;
  encode_wire_err = CAPNP_OK;
  encode_io_err = 0;
  encode_cap_err = 0;
  encode_no_caps = wire_err != NULL;
  if (wire_err)
    *wire_err = CAPNP_OK;
  value_depth = dyn_max_depth;
  if (s->kind != CAPNP_PK_STRUCT && s->kind != CAPNP_PK_NULL)
    return CAPNP_ERR_KIND;
  rc = resolve_root_type_name(d, type_name, &rt, &st);
  if (rc == CAPNP_ERR_ALLOC)
    return rc;
  if (rc != CAPNP_OK) {
    if (!d->err[0]) {
      const char *why = reject_named(d, type_name);
      if (why)
        dyn_set_err(d, why);
      else
        snprintf(d->err, sizeof(d->err), "no such type; name = %s",
                 type_name ? type_name : "");
    }
    return CAPNP_ERR_KIND;
  }
  if (json) {
    int cy = flat_json_cycle(d, st, &rt.brand);
    if (cy) {
      free_rtype(&rt);
      return cy == -2 ? CAPNP_ERR_ALLOC : CAPNP_ERR_KIND;
    }
  }
  memset(&b, 0, sizeof(b));
  if (json) {
    int multi = 0;
    rc = encode_json_struct(&b, d, st, &rt.brand, s, NULL, NULL, 0, &multi, 0,
                            pretty, 0);
  } else {
    rc = encode_text_struct(&b, d, st, &rt.brand, s, pretty ? 1 : 0, TMODE_BARE,
                            0);
  }
  free_rtype(&rt);
  encode_no_caps = 0;
  if (encode_io_err || encode_cap_err) {
    free(b.data);
    if (!encode_io_err)
      dyn_set_err(d, NO_CAP_CONTEXT_ERR);
    return encode_io_err ? CAPNP_ERR_IO : CAPNP_ERR_KIND;
  }
  if (rc || !b.data || (encode_wire_err && !wire_err)) {
    free(b.data);
    if (encode_oom)
      return CAPNP_ERR_ALLOC;
    if (encode_wire_err)
      return encode_wire_err;
    return CAPNP_ERR_KIND;
  }
  if (wire_err)
    *wire_err = encode_wire_err;
  *out = b.data;
  *len = b.n;
  return CAPNP_OK;
}

int capnp_dyn_encode_text(capnp_dyn_t *d, const char *type_name,
                          const capnp_ptr_t *s, char **out, size_t *len) {
  return encode_root_impl(d, type_name, s, 0, 1, out, len, NULL);
}

int capnp_dyn_encode_text_short(capnp_dyn_t *d, const char *type_name,
                                const capnp_ptr_t *s, char **out, size_t *len) {
  return encode_root_impl(d, type_name, s, 0, 0, out, len, NULL);
}

int capnp_dyn_encode_json(capnp_dyn_t *d, const char *type_name,
                          const capnp_ptr_t *s, char **out, size_t *len) {
  return encode_root_impl(d, type_name, s, 1, 1, out, len, NULL);
}

int capnp_dyn_encode_json_short(capnp_dyn_t *d, const char *type_name,
                                const capnp_ptr_t *s, char **out, size_t *len) {
  return encode_root_impl(d, type_name, s, 1, 0, out, len, NULL);
}

int capnp_dyn_encode_recover(capnp_dyn_t *d, const char *type_name,
                             const capnp_ptr_t *s, int json, int pretty,
                             char **out, size_t *len, int *wire_err) {
  int ignored;
  return encode_root_impl(d, type_name, s, json, pretty, out, len,
                          wire_err ? wire_err : &ignored);
}
/* --- JSON and Text AST parser & builder --- */

enum {
  VK_NULL = 0,
  VK_VOID = 1,
  VK_BOOL = 2,
  VK_INT = 3,
  VK_UINT = 4,
  VK_FLOAT = 5,
  VK_STR = 6,
  VK_BYTES = 7,
  VK_IDENT = 8,
  VK_LIST = 9,
  VK_OBJ = 10,
  /* Text: a list item the parser could not read, after a recoverable
   * error. */
  VK_UNKNOWN = 11,
  /* Text: a member access, application, absolute name, import or embed,
   * which only the resolver could evaluate. */
  VK_EXTERN = 12
};

typedef struct vnode vnode_t;

struct vnode {
  int kind;
  int bval;
  int64_t ival;
  uint64_t uval;
  double fval;
  char *str;
  size_t slen;
  char *key;
  vnode_t **kids;
  uint32_t count;
  uint32_t cap;
  const char *src;
  size_t src_n;
  /* Text: written as a bare name (void, true, false, inf, nan), which
   * ValueTranslator resolves as an enumerant first. */
  int ident;
  /* Text: a negative integer beyond INT64_MIN, which ValueTranslator
   * drops with "Integer is too big to be negative". */
  int neg_big;
  /* Text: a VK_EXTERN that is an embed, which the resolver reads as a
   * file rather than as a constant. */
  int embed;
};

static void key_free(char *key) {
  if (key)
    free((char *)key - 4);
}

/* The source offset sits in the four bytes in front of the characters,
 * inside the same allocation. */
static char *key_box(const char *s, size_t n, uint32_t at) {
  char *blk = (char *)malloc(n + 4u);
  if (!blk)
    return NULL;
  memcpy(blk, &at, 4);
  if (n)
    memcpy(blk + 4, s, n);
  return blk + 4;
}

static char *key_with_span(const char *s, size_t at) {
  uint32_t u = at > 0xffffffffu ? 0xffffffffu : (uint32_t)at;
  return key_box(s, strlen(s) + 1u, u);
}

static void free_vnode(vnode_t *v) {
  uint32_t i;
  if (!v)
    return;
  for (i = 0; i < v->count; i++)
    free_vnode(v->kids[i]);
  free(v->kids);
  free(v->str);
  key_free(v->key);
  free(v);
}

static void release_kid(const vnode_t *v, uint32_t i) {
  vnode_t *m = (vnode_t *)v;
  if (!m || !m->kids || i >= m->count)
    return;
  free_vnode(m->kids[i]);
  m->kids[i] = NULL;
}

static vnode_t *new_vnode(int kind) {
  vnode_t *v = (vnode_t *)calloc(1, sizeof(vnode_t));
  if (v)
    v->kind = kind;
  return v;
}

static int push_vnode(vnode_t *parent, vnode_t *child) {
  if (parent->count == parent->cap) {
    uint32_t ncap = parent->cap ? parent->cap * 2u : 8u;
    vnode_t **nk =
        (vnode_t **)realloc(parent->kids, (size_t)ncap * sizeof(vnode_t *));
    if (!nk)
      return -1;
    parent->kids = nk;
    parent->cap = ncap;
  }
  parent->kids[parent->count++] = child;
  return 0;
}

typedef struct {
  const char *s;
  size_t n;
  size_t i;
  int depth;
  /* Text: an error the C++ parser does not recover from. */
  int fatal;
} scan_t;

static int hex_nibble(unsigned char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static int oct_digit(unsigned char c) {
  if (c >= '0' && c <= '7')
    return c - '0';
  return -1;
}

static int buf_add_utf8(buf_t *b, uint32_t cp) {
  char bytes[4];
  size_t n;
  if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
    return -1;
  if (cp < 0x80) {
    bytes[0] = (char)cp;
    n = 1;
  } else if (cp < 0x800) {
    bytes[0] = (char)(0xc0 | (cp >> 6));
    bytes[1] = (char)(0x80 | (cp & 0x3f));
    n = 2;
  } else if (cp < 0x10000) {
    bytes[0] = (char)(0xe0 | (cp >> 12));
    bytes[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
    bytes[2] = (char)(0x80 | (cp & 0x3f));
    n = 3;
  } else {
    bytes[0] = (char)(0xf0 | (cp >> 18));
    bytes[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    bytes[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    bytes[3] = (char)(0x80 | (cp & 0x3f));
    n = 4;
  }
  return buf_add(b, bytes, n);
}

/* --- Strict JSON parser --- */

static void jskip(scan_t *sc) {
  while (sc->i < sc->n) {
    char c = sc->s[sc->i];
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
      sc->i++;
    else
      break;
  }
}

static int jpeek(scan_t *sc) {
  jskip(sc);
  if (sc->i >= sc->n || sc->s[sc->i] == '\0')
    return 0;
  return (unsigned char)sc->s[sc->i];
}

static int parse_json_str_raw(scan_t *sc, char **out, size_t *len) {
  buf_t b;
  memset(&b, 0, sizeof(b));
  jskip(sc);
  if (sc->i >= sc->n || sc->s[sc->i] != '"')
    return -1;
  sc->i++;
  while (sc->i < sc->n && sc->s[sc->i] != '\0' && sc->s[sc->i] != '"') {
    unsigned char c = (unsigned char)sc->s[sc->i++];
    if (c == '\\') {
      if (sc->i >= sc->n || sc->s[sc->i] == '\0') {
        free(b.data);
        return -1;
      }
      c = (unsigned char)sc->s[sc->i++];
      switch (c) {
      case '"':
      case '\\':
      case '/':
        if (buf_ch(&b, (char)c)) {
          free(b.data);
          return -1;
        }
        break;
      case 'b':
        if (buf_ch(&b, '\b')) {
          free(b.data);
          return -1;
        }
        break;
      case 'f':
        if (buf_ch(&b, '\f')) {
          free(b.data);
          return -1;
        }
        break;
      case 'n':
        if (buf_ch(&b, '\n')) {
          free(b.data);
          return -1;
        }
        break;
      case 'r':
        if (buf_ch(&b, '\r')) {
          free(b.data);
          return -1;
        }
        break;
      case 't':
        if (buf_ch(&b, '\t')) {
          free(b.data);
          return -1;
        }
        break;
      case 'u': {
        int d0, d1, d2, d3;
        uint32_t cp;
        if (sc->i + 4 > sc->n ||
            (d0 = hex_nibble((unsigned char)sc->s[sc->i])) < 0 ||
            (d1 = hex_nibble((unsigned char)sc->s[sc->i + 1])) < 0 ||
            (d2 = hex_nibble((unsigned char)sc->s[sc->i + 2])) < 0 ||
            (d3 = hex_nibble((unsigned char)sc->s[sc->i + 3])) < 0) {
          free(b.data);
          return -1;
        }
        sc->i += 4;
        cp = (uint32_t)((d0 << 12) | (d1 << 8) | (d2 << 4) | d3);
        /* JsonCodec decodes each escape alone with kj::decodeUtf16, so a
         * surrogate becomes its own three-byte sequence (CESU-8). */
        if (cp >= 0xd800 && cp <= 0xdfff) {
          char sur[3];
          sur[0] = (char)(0xe0 | (cp >> 12));
          sur[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
          sur[2] = (char)(0x80 | (cp & 0x3f));
          if (buf_add(&b, sur, 3)) {
            free(b.data);
            return -1;
          }
        } else if (buf_add_utf8(&b, cp)) {
          free(b.data);
          return -1;
        }
        break;
      }
      default:
        free(b.data);
        return -1;
      }
    } else {
      if (buf_ch(&b, (char)c)) {
        free(b.data);
        return -1;
      }
    }
  }
  if (sc->i >= sc->n || sc->s[sc->i] != '"') {
    free(b.data);
    return -1;
  }
  sc->i++;
  if (!b.data)
    b.data = (char *)calloc(1, 1);
  if (!b.data)
    return -1;
  *out = b.data;
  *len = b.n;
  return 0;
}

static vnode_t *parse_json_val(scan_t *sc);

/* strtod over exactly `len` bytes, which must all be consumed. Literals
 * have no length limit, as in kj. */
static int strtod_n(const char *s, size_t len, double *out) {
  char small[128];
  char *buf = small, *endp = NULL;
  int rc = 0;
  if (len >= sizeof(small)) {
    buf = (char *)malloc(len + 1);
    if (!buf)
      return -1;
  }
  memcpy(buf, s, len);
  buf[len] = 0;
  *out = strtod(buf, &endp);
  if (!endp || *endp != 0)
    rc = -1;
  if (buf != small)
    free(buf);
  return rc;
}

/* `capnp convert` goes on after a recoverable kj error in a text or
 * JSON value, using what kj substitutes or dropping the value, and fails
 * the run at the end. With dec_recover unset such an error fails the
 * decode. The first error of a decode keeps the description and the
 * code location kj gives it, which `capnp` prints under the message. */
static _Thread_local int dec_recover;
static _Thread_local int dec_soft;
static _Thread_local char dec_soft_desc[1024];
static _Thread_local char dec_soft_loc[64];
/* The text decode input, which ValueTranslator spans count from. */
static _Thread_local const char *dec_text;

static int soft_error(void) {
  if (!dec_recover)
    return -1;
  dec_soft = 1;
  return 0;
}

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static int soft_fail(const char *loc, const char *fmt, ...) {
  if (!dec_recover)
    return -1;
  if (!dec_soft) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dec_soft_desc, sizeof(dec_soft_desc), fmt, ap);
    va_end(ap);
    snprintf(dec_soft_loc, sizeof(dec_soft_loc), "%s", loc);
  }
  dec_soft = 1;
  return 0;
}

/* The first error of a decode that kj throws as a fatal exception, which
 * `capnp convert` prints as "<location>: failed: <description>". */
static _Thread_local char dec_fatal[1024];

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void fatal_note(int json_line, const char *fmt, ...) {
  va_list ap;
  int n;
  if (!dec_recover || dec_fatal[0])
    return;
  n = snprintf(dec_fatal, sizeof(dec_fatal),
               "capnp/compat/json.c++:%d: failed: ", json_line);
  if (n < 0 || (size_t)n >= sizeof(dec_fatal))
    return;
  va_start(ap, fmt);
  vsnprintf(dec_fatal + n, sizeof(dec_fatal) - (size_t)n, fmt, ap);
  va_end(ap);
}

/* A fatal error that TextCodec::decode throws, at a line of
 * capnp/serialize-text.c++. */
static void text_fatal_note(int line, const char *desc) {
  if (!dec_recover || dec_fatal[0])
    return;
  snprintf(dec_fatal, sizeof(dec_fatal),
           "capnp/serialize-text.c++:%d: failed: %s", line, desc);
}

/* Parser and Input in compat/json.c++, which read the whole message
 * before JsonCodec decodes it. Only the checks that throw are kept, so a
 * message this accepts can still fail in the decoder. */
typedef struct {
  const char *s;
  size_t i, n;
  size_t depth;
} cxx_json_t;

#define CXX_JSON_MAX_DEPTH 64

static int cj_exhausted(const cxx_json_t *p) {
  return p->i >= p->n || p->s[p->i] == '\0';
}

static int cj_next(cxx_json_t *p, char *c) {
  if (cj_exhausted(p)) {
    fatal_note(542, "expected !exhausted(); JSON message ends prematurely.");
    return -1;
  }
  *c = p->s[p->i];
  return 0;
}

static void cj_ws(cxx_json_t *p) {
  while (!cj_exhausted(p) && (p->s[p->i] == ' ' || p->s[p->i] == '\n' ||
                              p->s[p->i] == '\r' || p->s[p->i] == '\t'))
    p->i++;
}

static int cj_consume_char(cxx_json_t *p, char want) {
  char c;
  if (cj_next(p, &c))
    return -1;
  if (c != want) {
    fatal_note(566,
               "expected current == expected [%c == %c]; Unexpected input in "
               "JSON message.",
               c, want);
    return -1;
  }
  p->i++;
  return 0;
}

static int cj_try(cxx_json_t *p, char want) {
  if (cj_exhausted(p) || p->s[p->i] != want)
    return 0;
  p->i++;
  return 1;
}

static int cj_consume_word(cxx_json_t *p, const char *word) {
  size_t k = strlen(word);
  if (p->n - p->i < k) {
    fatal_note(572, "expected wrapped.size() >= expected.size() [%zu >= %zu]",
               p->n - p->i, k);
    return -1;
  }
  if (memcmp(p->s + p->i, word, k) != 0) {
    fatal_note(575,
               "expected prefix == expected [%.*s == %s]; Unexpected input in "
               "JSON message.",
               (int)k, p->s + p->i, word);
    return -1;
  }
  p->i += k;
  return 0;
}

static int cj_digits(cxx_json_t *p) {
  while (!cj_exhausted(p) && p->s[p->i] >= '0' && p->s[p->i] <= '9')
    p->i++;
  return 0;
}

static int cj_number(cxx_json_t *p) {
  cj_try(p, '-');
  if (!cj_try(p, '0')) {
    char c;
    if (cj_next(p, &c))
      return -1;
    if (!(c >= '1' && c <= '9')) {
      fatal_note(590, "expected predicate(current); Unexpected input in JSON "
                      "message.");
      return -1;
    }
    p->i++;
    cj_digits(p);
  }
  if (cj_try(p, '.'))
    cj_digits(p);
  if (cj_try(p, 'e') || cj_try(p, 'E')) {
    if (!cj_try(p, '+'))
      cj_try(p, '-');
    cj_digits(p);
  }
  return 0;
}

static int cj_string(cxx_json_t *p) {
  char c;
  if (cj_consume_char(p, '"'))
    return -1;
  do {
    while (!cj_exhausted(p) && p->s[p->i] != '"' && p->s[p->i] != '\\')
      p->i++;
    if (cj_next(p, &c))
      return -1;
    if (c == '\\') {
      p->i++;
      if (cj_next(p, &c))
        return -1;
      if (strchr("\"\\/bfnrt", c) && c != '\0') {
        p->i++;
      } else if (c == 'u') {
        size_t k;
        p->i++;
        if (p->n - p->i < 4) {
          fatal_note(547, "expected numBytes <= wrapped.size() [4 <= %zu]; "
                          "JSON message ends prematurely.",
                     p->n - p->i);
          return -1;
        }
        for (k = 0; k < 4; k++) {
          char h = p->s[p->i + k];
          if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') ||
                (h >= 'A' && h <= 'F'))) {
            fatal_note(830, "Invalid hex digit in unicode escape.; c = %c", h);
            return -1;
          }
        }
        p->i += 4;
      } else {
        fatal_note(774, "Invalid escape in JSON string.");
        return -1;
      }
    }
    if (cj_next(p, &c))
      return -1;
  } while (c != '"');
  p->i++;
  return 0;
}

static int cj_value(cxx_json_t *p);

static int cj_container(cxx_json_t *p, char open, char close, int line) {
  int expect_comma = 0;
  char c;
  if (cj_consume_char(p, open))
    return -1;
  if (++p->depth > CXX_JSON_MAX_DEPTH) {
    fatal_note(line,
               "expected ++nestingDepth <= maxNestingDepth [%zu <= %d]; JSON "
               "message nested too deeply.",
               p->depth, CXX_JSON_MAX_DEPTH);
    return -1;
  }
  for (;;) {
    cj_ws(p);
    if (cj_next(p, &c))
      return -1;
    if (c == close)
      break;
    if (expect_comma) {
      cj_ws(p);
      if (cj_consume_char(p, ','))
        return -1;
      cj_ws(p);
    }
    if (open == '{') {
      if (cj_string(p))
        return -1;
      cj_ws(p);
      if (cj_consume_char(p, ':'))
        return -1;
      cj_ws(p);
    }
    if (cj_value(p))
      return -1;
    expect_comma = 1;
  }
  p->depth--;
  p->i++;
  return 0;
}

static int cj_value(cxx_json_t *p) {
  char c;
  int rc;
  cj_ws(p);
  if (cj_exhausted(p)) {
    fatal_note(638,
               "expected !input.exhausted(); JSON message ends prematurely.");
    return -1;
  }
  c = p->s[p->i];
  switch (c) {
  case 'n':
    rc = cj_consume_word(p, "null");
    break;
  case 'f':
    rc = cj_consume_word(p, "false");
    break;
  case 't':
    rc = cj_consume_word(p, "true");
    break;
  case '"':
    rc = cj_string(p);
    break;
  case '[':
    rc = cj_container(p, '[', ']', 671);
    break;
  case '{':
    rc = cj_container(p, '{', '}', 706);
    break;
  default:
    if (c == '-' || (c >= '0' && c <= '9')) {
      rc = cj_number(p);
    } else {
      fatal_note(650, "Unexpected input in JSON message.");
      rc = -1;
    }
    break;
  }
  if (rc == 0)
    cj_ws(p);
  return rc;
}

/* JsonCodec::decodeRaw: 0 when Parser accepts the message. */
static int cxx_json_check(const char *s, size_t n) {
  cxx_json_t p;
  p.s = s;
  p.i = 0;
  p.n = n;
  p.depth = 0;
  if (cj_value(&p))
    return -1;
  if (!cj_exhausted(&p)) {
    fatal_note(857, "expected parser.inputExhausted(); Input remains after "
                    "parsing JSON.");
    return -1;
  }
  return 0;
}

/* KJ_REQUIRE(byte(x) == x) in JsonCodec::decode. byte(x) of a double
 * outside the byte range is undefined in C++; a release x86-64 build
 * truncates to 32 bits, keeps the low byte, and gives 0 past that range,
 * which is what the message shows. */
static void fatal_byte(double x) {
  char xs[40];
  unsigned b = 0;
  if (x > -2147483649.0 && x < 2147483648.0)
    b = (unsigned)(int32_t)x & 0xffu;
  fmt_f64(x, xs, sizeof(xs));
  fatal_note(488,
             "expected byte(x) == x [%u == %s]; Number in byte array is not "
             "an integer in [0, 255]",
             b, xs);
}

/* Line and columns as ThrowingErrorReporter (serialize-text.c++) counts
 * them: the line is 1-based and a column counts from the newline before
 * it, so it is 0-based on the first line only. */
static void text_span_pos(size_t a, size_t b, unsigned *line, size_t *ca,
                          size_t *cb) {
  size_t i, line_start = 0;
  *line = 1;
  for (i = 0; dec_text && i < a; i++) {
    if (dec_text[i] == '\n') {
      ++*line;
      line_start = i;
    }
  }
  *ca = a - line_start;
  *cb = b - line_start;
}

/* A ValueTranslator error over bytes [a, b) of the text input. */
static int soft_text(size_t a, size_t b, const char *msg) {
  char loc[48];
  unsigned line;
  size_t ca, cb;
  if (!dec_recover)
    return -1;
  if (dec_soft || !dec_text) {
    dec_soft = 1;
    return 0;
  }
  text_span_pos(a, b, &line, &ca, &cb);
  snprintf(loc, sizeof(loc), "(capnp text input):%u", line);
  return soft_fail(loc, "%zu-%zu: %s", ca, cb, msg);
}

static int soft_text_node(const vnode_t *v, const char *msg) {
  if (!dec_recover)
    return -1;
  if (!v || !v->src || !dec_text) {
    dec_soft = 1;
    return 0;
  }
  return soft_text((size_t)(v->src - dec_text),
                   (size_t)(v->src - dec_text) + v->src_n, msg);
}

/* NUL-terminated copy of s[0..n), as kj::String holds it. NULL when
 * memory runs out. */
static char *kj_cstr(const char *s, size_t n, char *small, size_t cap) {
  char *buf = small;
  if (n >= cap) {
    buf = (char *)malloc(n + 1);
    if (!buf)
      return NULL;
  }
  if (n)
    memcpy(buf, s, n);
  buf[n] = 0;
  return buf;
}

/* kj::parseDouble failing on s (kj/string.c++). */
static int soft_kj_double(const char *s, size_t n) {
  char small[128];
  char *buf, *endp = NULL;
  int rc;
  if (!dec_recover)
    return -1;
  if (n == 0)
    return soft_fail("kj/string.c++:591",
                     "expected s != nullptr [ != nullptr]; String does not "
                     "contain valid number; s = ");
  buf = kj_cstr(s, n, small, sizeof(small));
  if (!buf)
    return soft_error();
  (void)strtod(buf, &endp);
  rc = soft_fail("kj/string.c++:595",
                 "expected endPtr == s.end() [%s == ]; String does not "
                 "contain valid floating number; s = %s",
                 endp ? endp : "", buf);
  if (buf != small)
    free(buf);
  return rc;
}

static vnode_t *parse_json_num(scan_t *sc) {
  size_t start = sc->i;
  size_t len;
  double dv;
  vnode_t *v;

  if (sc->i < sc->n && sc->s[sc->i] == '-')
    sc->i++;
  if (sc->i >= sc->n || sc->s[sc->i] == '\0')
    return NULL;
  if (sc->s[sc->i] == '0') {
    sc->i++;
  } else if (sc->s[sc->i] >= '1' && sc->s[sc->i] <= '9') {
    while (sc->i < sc->n && sc->s[sc->i] >= '0' && sc->s[sc->i] <= '9')
      sc->i++;
  } else {
    return NULL;
  }
  if (sc->i < sc->n && sc->s[sc->i] == '.') {
    sc->i++;
    while (sc->i < sc->n && sc->s[sc->i] >= '0' && sc->s[sc->i] <= '9')
      sc->i++;
  }
  if (sc->i < sc->n && (sc->s[sc->i] == 'e' || sc->s[sc->i] == 'E')) {
    sc->i++;
    if (sc->i < sc->n && (sc->s[sc->i] == '+' || sc->s[sc->i] == '-'))
      sc->i++;
    while (sc->i < sc->n && sc->s[sc->i] >= '0' && sc->s[sc->i] <= '9')
      sc->i++;
  }
  len = sc->i - start;
  /* kj lexes an exponent without digits; `parseAs<double>` then
   * recovers with 0. */
  if (strtod_n(sc->s + start, len, &dv)) {
    if (soft_kj_double(sc->s + start, len))
      return NULL;
    dv = 0;
  }
  v = new_vnode(VK_FLOAT);
  if (!v)
    return NULL;
  v->fval = dv;
  return v;
}

static vnode_t *parse_json_arr(scan_t *sc) {
  vnode_t *arr;
  int expect_comma = 0;
  sc->i++; /* consume '[' */
  if (++sc->depth > JSON_MAX_DEPTH)
    return NULL;
  arr = new_vnode(VK_LIST);
  if (!arr)
    return NULL;
  while (jpeek(sc) != ']') {
    vnode_t *el;
    if (jpeek(sc) == 0) {
      free_vnode(arr);
      return NULL;
    }
    if (expect_comma) {
      if (jpeek(sc) != ',') {
        free_vnode(arr);
        return NULL;
      }
      sc->i++;
      if (jpeek(sc) == ']' || jpeek(sc) == 0) {
        free_vnode(arr);
        return NULL;
      }
    }
    el = parse_json_val(sc);
    if (!el || push_vnode(arr, el)) {
      free_vnode(el);
      free_vnode(arr);
      return NULL;
    }
    expect_comma = 1;
  }
  sc->i++; /* consume ']' */
  sc->depth--;
  return arr;
}

static vnode_t *parse_json_obj(scan_t *sc) {
  vnode_t *obj;
  int expect_comma = 0;
  sc->i++; /* consume '{' */
  if (++sc->depth > JSON_MAX_DEPTH)
    return NULL;
  obj = new_vnode(VK_OBJ);
  if (!obj)
    return NULL;
  while (jpeek(sc) != '}') {
    char *key = NULL;
    size_t klen = 0;
    vnode_t *val;
    if (jpeek(sc) == 0) {
      free_vnode(obj);
      return NULL;
    }
    if (expect_comma) {
      if (jpeek(sc) != ',') {
        free_vnode(obj);
        return NULL;
      }
      sc->i++;
      if (jpeek(sc) == '}' || jpeek(sc) == 0) {
        free_vnode(obj);
        return NULL;
      }
    }
    if (parse_json_str_raw(sc, &key, &klen)) {
      free_vnode(obj);
      return NULL;
    }
    if (jpeek(sc) != ':') {
      free(key);
      free_vnode(obj);
      return NULL;
    }
    sc->i++;
    val = parse_json_val(sc);
    if (!val) {
      free(key);
      free_vnode(obj);
      return NULL;
    }
    {
      char *boxed = key_box(key, klen + 1u, 0);
      free(key);
      if (!boxed) {
        free_vnode(val);
        free_vnode(obj);
        return NULL;
      }
      key = boxed;
    }
    val->key = key;
    if (push_vnode(obj, val)) {
      free_vnode(val);
      free_vnode(obj);
      return NULL;
    }
    expect_comma = 1;
  }
  sc->i++; /* consume '}' */
  sc->depth--;
  return obj;
}

static vnode_t *parse_json_val_raw(scan_t *sc) {
  int c = jpeek(sc);
  if (c == 0)
    return NULL;
  if (c == 'n') {
    if (sc->i + 4 <= sc->n && memcmp(sc->s + sc->i, "null", 4) == 0) {
      sc->i += 4;
      return new_vnode(VK_NULL);
    }
    return NULL;
  }
  if (c == 't') {
    if (sc->i + 4 <= sc->n && memcmp(sc->s + sc->i, "true", 4) == 0) {
      vnode_t *v = new_vnode(VK_BOOL);
      sc->i += 4;
      if (v)
        v->bval = 1;
      return v;
    }
    return NULL;
  }
  if (c == 'f') {
    if (sc->i + 5 <= sc->n && memcmp(sc->s + sc->i, "false", 5) == 0) {
      vnode_t *v = new_vnode(VK_BOOL);
      sc->i += 5;
      if (v)
        v->bval = 0;
      return v;
    }
    return NULL;
  }
  if (c == '"') {
    char *s = NULL;
    size_t slen = 0;
    vnode_t *v;
    if (parse_json_str_raw(sc, &s, &slen))
      return NULL;
    v = new_vnode(VK_STR);
    if (!v) {
      free(s);
      return NULL;
    }
    v->str = s;
    v->slen = slen;
    return v;
  }
  if (c == '[')
    return parse_json_arr(sc);
  if (c == '{')
    return parse_json_obj(sc);
  if (c == '-' || (c >= '0' && c <= '9'))
    return parse_json_num(sc);
  return NULL;
}

static vnode_t *parse_json_val(scan_t *sc) {
  size_t start;
  vnode_t *v;
  jskip(sc);
  start = sc->i;
  v = parse_json_val_raw(sc);
  if (v && sc->s && sc->i >= start) {
    v->src = sc->s + start;
    v->src_n = sc->i - start;
  }
  return v;
}
/* --- Cap'n Proto Text format parser --- */

static void tskip(scan_t *sc) {
  for (;;) {
    while (sc->i < sc->n) {
      unsigned char c = (unsigned char)sc->s[sc->i];
      if (c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\v' ||
          c == '\f') {
        sc->i++;
        continue;
      }
      if (sc->i + 3 <= sc->n && (unsigned char)sc->s[sc->i] == 0xef &&
          (unsigned char)sc->s[sc->i + 1] == 0xbb &&
          (unsigned char)sc->s[sc->i + 2] == 0xbf) {
        sc->i += 3;
        continue;
      }
      break;
    }
    if (sc->i < sc->n && sc->s[sc->i] == '#') {
      while (sc->i < sc->n && sc->s[sc->i] != '\n')
        sc->i++;
      continue;
    }
    break;
  }
}

static int tpeek(scan_t *sc) {
  tskip(sc);
  if (sc->i >= sc->n)
    return 0;
  return (unsigned char)sc->s[sc->i];
}

/* The C++ lexer reads a run of operator characters as one token, so `=-5`
 * contains the operator `=-` and is a parse error. */
static int op_ends(const scan_t *sc) {
  return sc->i >= sc->n || sc->s[sc->i] == '\0' ||
         strchr("!$%&*+-./:<=>?@^|~", sc->s[sc->i]) == NULL;
}

/* A backtick runs to the end of the line, and the lexer replaces a `\r`
 * or `\n` line end with `\n`. Adjacent string literals concatenate. */
static int text_string_start(int c) { return c == '"' || c == '`'; }

static int parse_text_quoted_one(scan_t *sc, buf_t *b) {
  char q;
  tskip(sc);
  if (sc->i < sc->n && sc->s[sc->i] == '`') {
    sc->i++;
    while (sc->i < sc->n && sc->s[sc->i] != '\r' && sc->s[sc->i] != '\n') {
      if (buf_ch(b, sc->s[sc->i++]))
        return -1;
    }
    return buf_ch(b, '\n') ? -1 : 0;
  }
  if (sc->i >= sc->n || sc->s[sc->i] != '"')
    return -1;
  q = sc->s[sc->i++];
  while (sc->i < sc->n && sc->s[sc->i] != q) {
    unsigned char c = (unsigned char)sc->s[sc->i++];
    if (c == '\n')
      return -1;
    if (c == '\\') {
      if (sc->i >= sc->n)
        return -1;
      c = (unsigned char)sc->s[sc->i++];
      switch (c) {
      case 'a':
        c = '\a';
        break;
      case 'b':
        c = '\b';
        break;
      case 'f':
        c = '\f';
        break;
      case 'n':
        c = '\n';
        break;
      case 'r':
        c = '\r';
        break;
      case 't':
        c = '\t';
        break;
      case 'v':
        c = '\v';
        break;
      case '\'':
      case '"':
      case '\\':
      case '?':
        break;
      case 'x': {
        int hi, lo;
        if (sc->i + 2 > sc->n ||
            (hi = hex_nibble((unsigned char)sc->s[sc->i])) < 0 ||
            (lo = hex_nibble((unsigned char)sc->s[sc->i + 1])) < 0)
          return -1;
        sc->i += 2;
        c = (unsigned char)((hi << 4) | lo);
        break;
      }
      case '0':
      case '1':
      case '2':
      case '3':
      case '4':
      case '5':
      case '6':
      case '7': {
        unsigned val = (unsigned)(c - '0');
        int d;
        if (sc->i < sc->n &&
            (d = oct_digit((unsigned char)sc->s[sc->i])) >= 0) {
          sc->i++;
          val = (val << 3) | (unsigned)d;
          if (sc->i < sc->n &&
              (d = oct_digit((unsigned char)sc->s[sc->i])) >= 0) {
            sc->i++;
            val = (val << 3) | (unsigned)d;
          }
        }
        c = (unsigned char)val;
        break;
      }
      default:
        return -1;
      }
    }
    if (buf_ch(b, (char)c))
      return -1;
  }
  if (sc->i >= sc->n || sc->s[sc->i] != q)
    return -1;
  sc->i++;
  return 0;
}

/* parse_text_quoted_one without the decoded bytes: the same position
 * and result. A string with an escape takes the full parse. */
static int text_skip_quoted(scan_t *sc) {
  size_t i;
  tskip(sc);
  i = sc->i;
  if (i < sc->n && sc->s[i] == '`') {
    while (++i < sc->n && sc->s[i] != '\r' && sc->s[i] != '\n')
      ;
    sc->i = i;
    return 0;
  }
  if (i >= sc->n || sc->s[i] != '"')
    return -1;
  for (i++; i < sc->n; i++) {
    char c = sc->s[i];
    if (c == '"') {
      sc->i = i + 1;
      return 0;
    }
    if (c == '\n')
      return -1;
    if (c == '\\') {
      buf_t b;
      int r;
      memset(&b, 0, sizeof(b));
      r = parse_text_quoted_one(sc, &b);
      free(b.data);
      return r;
    }
  }
  return -1;
}

static vnode_t *parse_text_hex_binary(scan_t *sc) {
  buf_t b;
  vnode_t *v;
  sc->i += 3; /* consume 0x" */
  memset(&b, 0, sizeof(b));
  for (;;) {
    int hi, lo;
    while (sc->i < sc->n && isspace((unsigned char)sc->s[sc->i]))
      sc->i++;
    if (sc->i < sc->n && sc->s[sc->i] == '"') {
      sc->i++;
      break;
    }
    if (sc->i + 2 > sc->n ||
        (hi = hex_nibble((unsigned char)sc->s[sc->i])) < 0 ||
        (lo = hex_nibble((unsigned char)sc->s[sc->i + 1])) < 0) {
      free(b.data);
      return NULL;
    }
    sc->i += 2;
    if (buf_ch(&b, (char)((hi << 4) | lo))) {
      free(b.data);
      return NULL;
    }
  }
  if (b.n == 0) {
    /* 0x"" requires oneOrMore hex bytes in kj::parse::doubleQuotedHexBinary */
    free(b.data);
    return NULL;
  }
  v = new_vnode(VK_BYTES);
  if (!v) {
    free(b.data);
    return NULL;
  }
  v->str = b.data;
  v->slen = b.n;
  return v;
}

static int parse_text_ident(scan_t *sc, char *out, size_t n) {
  size_t k = 0;
  tskip(sc);
  if (sc->i >= sc->n ||
      !(isalpha((unsigned char)sc->s[sc->i]) || sc->s[sc->i] == '_'))
    return -1;
  while (sc->i < sc->n &&
         (isalnum((unsigned char)sc->s[sc->i]) || sc->s[sc->i] == '_')) {
    if (k + 1 >= n)
      return -1;
    out[k++] = sc->s[sc->i++];
  }
  out[k] = 0;
  return 0;
}

static vnode_t *parse_text_expr(scan_t *sc);

#define TEXT_OPS "!$%&*+-./:<=>?@^|~"

/* Bytes that tskip or text_item_end acts on. Any other byte only
 * advances the scan. */
static const unsigned char text_item_stop[256] = {
    [' '] = 1, ['\n'] = 1, ['\r'] = 1, ['\t'] = 1, ['\v'] = 1, ['\f'] = 1,
    [0xef] = 1, ['#'] = 1, ['"'] = 1, ['`'] = 1, ['('] = 1, ['['] = 1,
    [')'] = 1, [']'] = 1, [','] = 1};

/* Offset of the ',' or closing bracket that ends the list item at
 * sc->i, or sc->n. The input has lexed, so brackets balance and strings
 * end. */
static size_t text_item_end(const scan_t *sc) {
  scan_t t = *sc;
  int depth = 0;
  for (;;) {
    int c;
    tskip(&t);
    if (t.i >= t.n)
      return t.n;
    c = (unsigned char)t.s[t.i];
    if (text_string_start(c)) {
      if (text_skip_quoted(&t))
        return t.n;
      continue;
    }
    if (c == '(' || c == '[') {
      depth++;
    } else if (c == ')' || c == ']') {
      if (depth == 0)
        return t.i;
      depth--;
    } else if (c == ',' && depth == 0) {
      return t.i;
    }
    t.i++;
    while (t.i < t.n && !text_item_stop[(unsigned char)t.s[t.i]])
      t.i++;
  }
}

/* The items of a parenthesized or bracketed list, each parsed alone as
 * ParseListItems does (compiler/parser.c++). An item that does not
 * parse, or is empty, becomes an unnamed VK_UNKNOWN after a recoverable
 * error. The lexer drops one trailing empty item. */
/* Bytes from the first token of the item at sc->i to the end of its
 * last token, as ParseListItems reports a parse error over them. */
static void text_item_span(const scan_t *sc, size_t end, size_t *a,
                           size_t *b) {
  scan_t t = *sc;
  t.n = end;
  tskip(&t);
  *a = *b = t.i;
  for (;;) {
    tskip(&t);
    if (t.i >= t.n)
      return;
    if (text_string_start((unsigned char)t.s[t.i])) {
      if (text_skip_quoted(&t)) {
        *b = end;
        return;
      }
    } else {
      t.i++;
    }
    *b = t.i;
  }
}

/* Offset just past the bracket that closes the one at @open. */
static size_t text_group_close(const scan_t *sc, size_t open) {
  scan_t t = *sc;
  t.i = open + 1;
  for (;;) {
    size_t e = text_item_end(&t);
    if (e >= t.n)
      return t.n;
    if (t.s[e] != ',')
      return e + 1;
    t.i = e + 1;
  }
}

/* Offset just past the lexer token at sc->i, which tskip has reached. */
static size_t text_token_end(const scan_t *sc) {
  scan_t t = *sc;
  unsigned char c = (unsigned char)t.s[t.i];
  if (c == '(' || c == '[')
    return text_group_close(sc, t.i);
  if (c == '0' && t.i + 2 < t.n && t.s[t.i + 1] == 'x' && t.s[t.i + 2] == '"')
    t.i += 2;
  if (text_string_start((unsigned char)t.s[t.i]))
    return text_skip_quoted(&t) ? t.n : t.i;
  if (strchr(TEXT_OPS, c)) {
    while (t.i < t.n && t.s[t.i] && strchr(TEXT_OPS, t.s[t.i]))
      t.i++;
    return t.i;
  }
  if (isalnum(c) || c == '_') {
    while (t.i < t.n &&
           (isalnum((unsigned char)t.s[t.i]) || t.s[t.i] == '_' ||
            (isdigit(c) && t.s[t.i] == '.') ||
            (isdigit(c) && (t.s[t.i] == '+' || t.s[t.i] == '-') &&
             (t.s[t.i - 1] == 'e' || t.s[t.i - 1] == 'E'))))
      t.i++;
    return t.i;
  }
  return t.i + 1;
}

static vnode_t *parse_text_items(scan_t *sc, int tuple) {
  vnode_t *arr = new_vnode(tuple ? VK_OBJ : VK_LIST);
  int commas = 0;
  size_t open = sc->i;
  if (!arr)
    return NULL;
  sc->i++; /* consume '(' or '[' */
  /* 1 count for this parenthesis or bracket. 64 empty parentheses
   * decode, and depth 65 is a parse error. A value token inside those
   * delimiters counts as 1 more level. A leaf inside 63 groups is the
   * 64th token and decodes. A leaf inside 64 groups is a parse error. */
  if (++sc->depth > TEXT_LEX_DEPTH) {
    sc->fatal = 1;
    free_vnode(arr);
    return NULL;
  }
  for (;;) {
    size_t end = text_item_end(sc);
    scan_t sub = *sc;
    vnode_t *val = NULL;
    char *key = NULL;
    size_t ks = 0;
    int last, bad = 0;
    if (end >= sc->n) {
      sc->fatal = 1;
      free_vnode(arr);
      return NULL;
    }
    sub.n = end;
    last = sc->s[end] != ',';
    if (last && tpeek(&sub) == 0 && (commas > 0 || arr->count == 0)) {
      sc->i = end + 1;
      break;
    }
    if (tuple) {
      size_t save = sub.i;
      char id[128];
      scan_t look = sub;
      tskip(&look);
      ks = look.i;
      if (parse_text_ident(&sub, id, sizeof(id)) == 0 && tpeek(&sub) == '=') {
        sub.i++;
        if (!op_ends(&sub))
          bad = 1;
        else if (!(key = key_with_span(id, ks))) {
          free_vnode(arr);
          return NULL;
        }
      } else {
        sub.i = save;
      }
    }
    if (!bad)
      val = parse_text_expr(&sub);
    if (sub.fatal) {
      sc->fatal = 1;
      key_free(key);
      free_vnode(val);
      free_vnode(arr);
      return NULL;
    }
    if (!val || tpeek(&sub) != 0) {
      size_t a, b;
      int bad_rc;
      text_item_span(sc, end, &a, &b);
      /* The parser's best position is 1 past the furthest token it
       * looked at. After a whole value that is the token after the
       * first one left over, and the error runs from there to the end
       * of the item, or over the whole item when there is none. */
      if (val) {
        scan_t t = sub;
        t.i = text_token_end(&sub);
        if (tpeek(&t) != 0)
          a = t.i;
      }
      free_vnode(val);
      key_free(key);
      key = NULL;
      if (sc->s != dec_text)
        bad_rc = soft_error();
      else if (a == b)
        bad_rc = soft_text(open, text_group_close(sc, open),
                           "Parse error: Empty list item.");
      else
        bad_rc = soft_text(a, b, "Parse error.");
      if (bad_rc || !(val = new_vnode(VK_UNKNOWN))) {
        free_vnode(arr);
        return NULL;
      }
    }
    val->key = key;
    if (push_vnode(arr, val)) {
      free_vnode(val);
      free_vnode(arr);
      return NULL;
    }
    sc->i = end + 1;
    sc->depth = sub.depth;
    if (last)
      break;
    commas++;
  }
  sc->depth--;
  return arr;
}

/* A tuple of one unnamed value is that value. */
static vnode_t *parse_text_tuple(scan_t *sc) {
  vnode_t *t = parse_text_items(sc, 1);
  if (t && t->count == 1 && !t->kids[0]->key) {
    vnode_t *v = t->kids[0];
    t->count = 0;
    free_vnode(t);
    return v;
  }
  return t;
}

static vnode_t *parse_text_list(scan_t *sc) {
  return parse_text_items(sc, 0);
}

static int text_num_end_ok(const scan_t *sc, size_t i) {
  return i >= sc->n || !(isalpha((unsigned char)sc->s[i]) ||
                         sc->s[i] == '_' || sc->s[i] == '.');
}

/* Lexes a token that starts with a digit as kj::parse does: a hex
 * binary, then `integer`, then `number`. Both numbers may not run into a
 * letter, `_` or `.`. */
static int text_lex_number(scan_t *sc) {
  const char *s = sc->s;
  size_t n = sc->n, i = sc->i, j;
  if (i + 2 < n && s[i] == '0' && s[i + 1] == 'x' && s[i + 2] == '"') {
    scan_t t = *sc;
    vnode_t *v = parse_text_hex_binary(&t);
    if (v) {
      free_vnode(v);
      sc->i = t.i;
      return 0;
    }
  }
  j = i;
  if (s[i] == '0' && i + 2 < n && s[i + 1] == 'x' &&
      hex_nibble((unsigned char)s[i + 2]) >= 0) {
    j = i + 2;
    while (j < n && hex_nibble((unsigned char)s[j]) >= 0)
      j++;
  } else if (s[i] == '0') {
    j = i + 1;
    while (j < n && oct_digit((unsigned char)s[j]) >= 0)
      j++;
  } else {
    while (j < n && isdigit((unsigned char)s[j]))
      j++;
  }
  if (text_num_end_ok(sc, j)) {
    sc->i = j;
    return 0;
  }
  j = i;
  while (j < n && isdigit((unsigned char)s[j]))
    j++;
  if (j < n && s[j] == '.') {
    j++;
    while (j < n && isdigit((unsigned char)s[j]))
      j++;
  }
  if (j < n && (s[j] == 'e' || s[j] == 'E')) {
    j++;
    if (j < n && (s[j] == '+' || s[j] == '-'))
      j++;
    while (j < n && isdigit((unsigned char)s[j]))
      j++;
  }
  if (text_num_end_ok(sc, j)) {
    sc->i = j;
    return 0;
  }
  return -1;
}

/* Whether the C++ lexer reads @s as one token sequence. When it does
 * not, it returns no tokens and `capnp` fails the message outright.
 * Splits it makes differently, such as `0x""` into `0`, `x` and `""`,
 * still lex; their parse errors are recoverable. */
static int text_lexes(const char *s, size_t n) {
  scan_t sc;
  char *stack = NULL;
  size_t depth = 0, cap = 0;
  int ok = 0;
  memset(&sc, 0, sizeof(sc));
  sc.s = s;
  sc.n = n;
  for (;;) {
    int c;
    tskip(&sc);
    if (sc.i >= n) {
      ok = depth == 0;
      break;
    }
    c = (unsigned char)s[sc.i];
    /* Every token, a group included, counts the groups around it plus
     * 1, and the lexer fails past TEXT_LEX_DEPTH. */
    if (depth >= TEXT_LEX_DEPTH && c != ')' && c != ']' && c != ',')
      break;
    if (text_string_start(c)) {
      if (text_skip_quoted(&sc))
        break;
      continue;
    }
    if (c == '(' || c == '[') {
      if (depth == cap) {
        size_t ncap = cap ? cap * 2 : 16;
        char *ns = (char *)realloc(stack, ncap);
        if (!ns)
          break;
        stack = ns;
        cap = ncap;
      }
      stack[depth++] = (char)c;
    } else if (c == ')' || c == ']') {
      if (depth == 0 || stack[depth - 1] != (c == ')' ? '(' : '['))
        break;
      depth--;
    } else if (c == ',') {
      if (depth == 0)
        break;
    } else if (isdigit(c)) {
      if (text_lex_number(&sc))
        break;
      continue;
    } else if (isalpha(c) || c == '_') {
      while (sc.i < n && (isalnum((unsigned char)s[sc.i]) || s[sc.i] == '_'))
        sc.i++;
      continue;
    } else if (!(isalnum(c) || c == '_' || (c != 0 && strchr(TEXT_OPS, c)))) {
      break;
    }
    sc.i++;
  }
  free(stack);
  return ok;
}

/* A number token may not run into a letter, `_` or `.`. */
static int number_ends(const scan_t *sc, size_t q) {
  int c;
  if (q >= sc->n)
    return 1;
  c = (unsigned char)sc->s[q];
  return !(isalpha(c) || c == '_' || c == '.');
}

static vnode_t *parse_text_number(scan_t *sc, int neg) {
  size_t start = sc->i, q;
  int is_flt = 0;
  int base = 10;
  size_t len;
  vnode_t *v;

  /* kj tries an integer first: `0x` hex, `0` octal, or decimal. A leading
   * zero stops at the first non-octal digit, so `08` is two tokens. */
  if (start + 2 < sc->n && sc->s[start] == '0' && sc->s[start + 1] == 'x' &&
      isxdigit((unsigned char)sc->s[start + 2])) {
    base = 16;
    q = start + 2;
    while (q < sc->n && isxdigit((unsigned char)sc->s[q]))
      q++;
  } else if (start < sc->n && sc->s[start] == '0') {
    base = 8;
    q = start + 1;
    while (q < sc->n && sc->s[q] >= '0' && sc->s[q] <= '7')
      q++;
  } else {
    q = start;
    while (q < sc->n && isdigit((unsigned char)sc->s[q]))
      q++;
  }
  if (!number_ends(sc, q)) {
    is_flt = 1;
    q = start;
    while (q < sc->n && isdigit((unsigned char)sc->s[q]))
      q++;
    if (q < sc->n && sc->s[q] == '.') {
      q++;
      while (q < sc->n && isdigit((unsigned char)sc->s[q]))
        q++;
    }
    if (q < sc->n && (sc->s[q] == 'e' || sc->s[q] == 'E')) {
      q++;
      if (q < sc->n && (sc->s[q] == '+' || sc->s[q] == '-'))
        q++;
      while (q < sc->n && isdigit((unsigned char)sc->s[q]))
        q++;
    }
    if (!number_ends(sc, q))
      return NULL;
  }
  sc->i = q;
  len = sc->i - start;
  if (len == 0)
    return NULL;

  if (is_flt) {
    double dv;
    /* kj lexes an exponent without digits; `parseAs<double>` then
     * recovers with 0, which a unary minus negates. */
    if (strtod_n(sc->s + start, len, &dv)) {
      if (soft_kj_double(sc->s + start, len))
        return NULL;
      dv = 0;
    }
    v = new_vnode(VK_FLOAT);
    if (!v)
      return NULL;
    v->fval = neg ? -dv : dv;
    return v;
  } else {
    /* kj's ParseInteger wraps modulo 2^64 without complaint. */
    uint64_t uv = 0;
    size_t k;
    for (k = start + (base == 16 ? 2u : 0u); k < sc->i; k++) {
      int c = (unsigned char)sc->s[k];
      uv = uv * (uint64_t)base +
           (uint64_t)(isdigit(c) ? c - '0' : tolower(c) - 'a' + 10);
    }
    if (neg) {
      v = new_vnode(VK_INT);
      if (!v)
        return NULL;
      if (uv > (uint64_t)INT64_MAX + 1ull)
        v->neg_big = 1;
      else
        v->ival = (uv == (uint64_t)INT64_MAX + 1ull) ? INT64_MIN : -(int64_t)uv;
      return v;
    } else {
      v = new_vnode(VK_UINT);
      if (!v)
        return NULL;
      v->uval = uv;
      return v;
    }
  }
}

/* A standalone `.` operator token, not part of a longer run. */
static int text_dot(const scan_t *sc) {
  return sc->i < sc->n && sc->s[sc->i] == '.' &&
         (sc->i + 1 >= sc->n || sc->s[sc->i + 1] == '\0' ||
          strchr(TEXT_OPS, sc->s[sc->i + 1]) == NULL);
}

static vnode_t *parse_text_base(scan_t *sc);

/* An expression with its suffixes. A member access or application can
 * only be resolved as an external constant, so it is VK_EXTERN. */
static vnode_t *parse_text_expr_raw(scan_t *sc);

/* Each value keeps the bytes it was parsed from. A negative number keeps
 * those after the minus, as the compiler parser locates it. */
static vnode_t *parse_text_expr(scan_t *sc) {
  size_t start;
  vnode_t *v;
  tskip(sc);
  start = sc->i;
  v = parse_text_expr_raw(sc);
  if (v && sc->s && sc->i >= start) {
    if (!v->ident && start < sc->i && sc->s[start] == '-' &&
        (v->kind == VK_INT || v->kind == VK_UINT || v->kind == VK_FLOAT)) {
      scan_t t = *sc;
      t.i = start + 1;
      tskip(&t);
      start = t.i;
    }
    v->src = sc->s + start;
    v->src_n = sc->i - start;
  }
  return v;
}

static vnode_t *parse_text_expr_raw(scan_t *sc) {
  vnode_t *v = parse_text_base(sc);
  while (v) {
    size_t at = sc->i;
    int c = tpeek(sc);
    if (c == '.' && text_dot(sc)) {
      char id[128];
      sc->i++;
      free_vnode(v);
      v = NULL;
      if (parse_text_ident(sc, id, sizeof(id)) == 0)
        v = new_vnode(VK_EXTERN);
    } else if (c == '(') {
      vnode_t *params = parse_text_tuple(sc);
      free_vnode(v);
      v = params ? new_vnode(VK_EXTERN) : NULL;
      free_vnode(params);
    } else {
      sc->i = at;
      break;
    }
  }
  return v;
}

/* The compiler lexer counts every token, including the leaf inside a
 * parenthesized or bracketed list. Depth here is the number of groups
 * already open. A leaf at that depth is 1 token deeper. */
static int text_leaf_limited(scan_t *sc) {
  if (sc->depth >= TEXT_LEX_DEPTH) {
    sc->fatal = 1;
    return 1;
  }
  return 0;
}

static vnode_t *parse_text_base(scan_t *sc) {
  int c = tpeek(sc);
  if (c == 0)
    return NULL;
  if (c != '(' && c != '[' && text_leaf_limited(sc))
    return NULL;
  if (c == '.' && text_dot(sc)) {
    char id[128];
    sc->i++;
    if (parse_text_ident(sc, id, sizeof(id)))
      return NULL;
    return new_vnode(VK_EXTERN);
  }
  if (c == '(')
    return parse_text_tuple(sc);
  if (c == '[')
    return parse_text_list(sc);
  if (c == '0' && sc->i + 3 <= sc->n && sc->s[sc->i + 1] == 'x' &&
      sc->s[sc->i + 2] == '"') {
    return parse_text_hex_binary(sc);
  }
  if (text_string_start(c)) {
    buf_t b;
    vnode_t *v;
    size_t last_end = sc->i;
    memset(&b, 0, sizeof(b));
    while (text_string_start(tpeek(sc))) {
      if (parse_text_quoted_one(sc, &b)) {
        free(b.data);
        return NULL;
      }
      last_end = sc->i;
    }
    sc->i = last_end;
    if (!b.data)
      b.data = (char *)calloc(1, 1);
    if (!b.data)
      return NULL;
    v = new_vnode(VK_STR);
    if (!v) {
      free(b.data);
      return NULL;
    }
    v->str = b.data;
    v->slen = b.n;
    return v;
  }
  if (c == '-') {
    sc->i++;
    if (!op_ends(sc))
      return NULL;
    tskip(sc);
    if (sc->i + 3 <= sc->n && memcmp(sc->s + sc->i, "inf", 3) == 0 &&
        (sc->i + 3 == sc->n ||
         !(isalnum((unsigned char)sc->s[sc->i + 3]) ||
           sc->s[sc->i + 3] == '_'))) {
      vnode_t *v = new_vnode(VK_FLOAT);
      sc->i += 3;
      if (v)
        v->fval = -INFINITY;
      return v;
    }
    return parse_text_number(sc, 1);
  }
  if (isdigit(c))
    return parse_text_number(sc, 0);
  if (isalpha(c) || c == '_') {
    char id[128];
    vnode_t *v;
    if (parse_text_ident(sc, id, sizeof(id)))
      return NULL;
    if ((strcmp(id, "import") == 0 || strcmp(id, "embed") == 0) &&
        text_string_start(tpeek(sc))) {
      buf_t b;
      int r;
      memset(&b, 0, sizeof(b));
      r = parse_text_quoted_one(sc, &b);
      free(b.data);
      if (r || !(v = new_vnode(VK_EXTERN)))
        return NULL;
      v->embed = id[0] == 'e';
      return v;
    }
    if (strcmp(id, "void") == 0) {
      v = new_vnode(VK_VOID);
      if (v)
        v->ident = 1;
      return v;
    }
    if (strcmp(id, "true") == 0 || strcmp(id, "false") == 0) {
      v = new_vnode(VK_BOOL);
      if (v) {
        v->bval = id[0] == 't';
        v->ident = 1;
      }
      return v;
    }
    if (strcmp(id, "inf") == 0 || strcmp(id, "nan") == 0) {
      v = new_vnode(VK_FLOAT);
      if (v) {
        v->fval = id[0] == 'i' ? INFINITY : NAN;
        v->ident = 1;
      }
      return v;
    }
    v = new_vnode(VK_IDENT);
    if (!v)
      return NULL;
    v->str = (char *)malloc(strlen(id) + 1);
    if (!v->str) {
      free_vnode(v);
      return NULL;
    }
    memcpy(v->str, id, strlen(id) + 1);
    v->slen = strlen(id);
    return v;
  }
  return NULL;
}
/* --- Builder from AST (vnode_t) --- */

static int parse_str_f64(const char *s, size_t n, double *out) {
  char *endp = NULL;
  double v;
  if (!s || n == 0 || memchr(s, 0, n) != NULL)
    return -1;
  errno = 0;
  v = strtod(s, &endp);
  if (endp != s + n)
    return -1;
  *out = v;
  return 0;
}

/* JsonCodec reaches an integer field with a double that passed its
 * range check, then casts it. 2^63 and 2^64 pass that check and are
 * outside int64 and uint64, so the C++ cast has no defined result. These
 * helpers return what a release build of capnp 1.6.1 gives on x86-64 on
 * every CPU, without casting a double out of range. CVTTSD2SI returns
 * the integer indefinite value, INT64_MIN or INT32_MIN, for NaN and for
 * a value out of range (Intel SDM volume 2A). */

/* static_cast<int64_t>(double) for d in [-2^63, 2^63]: CVTTSD2SI. */
static int64_t f2i64_x86(double d) {
  if (d >= 9223372036854775808.0)
    return INT64_MIN;
  return (int64_t)d;
}

/* static_cast<uint64_t>(double) for d in [0, 2^64]. x86-64 compilers
 * convert d - 2^63 with CVTTSD2SI from 2^63 up and flip bit 63, so 2^64
 * reads as the indefinite value with bit 63 flipped, 0. */
static uint64_t f2u64_x86(double d) {
  if (d >= 18446744073709551616.0)
    return 0;
  if (d >= 9223372036854775808.0)
    return (uint64_t)(d - 9223372036854775808.0) + ((uint64_t)1 << 63);
  return (uint64_t)d;
}

/* static_cast<uint16_t>(double), for any double. x86-64 compilers
 * truncate to a 32-bit integer with CVTTSD2SI, which reads INT32_MIN out
 * of range, and keep the low 16 bits, so NaN and every double outside
 * (-2^31 - 1, 2^31) give 0. */
static uint16_t f2u16_x86(double d) {
  if (!(d > -2147483649.0 && d < 2147483648.0))
    return 0;
  return (uint16_t)(uint32_t)(int32_t)d;
}

/* checkRoundTripFromFloat (capnp/dynamic.c++) failing a bound. */
static int soft_float_range(double value, const char *op, const char *bound,
                            double limit, const char *line) {
  char loc[40], vs[40], ls[40];
  if (!dec_recover)
    return -1;
  fmt_f64(value, vs, sizeof(vs));
  fmt_f64(limit, ls, sizeof(ls));
  snprintf(loc, sizeof(loc), "capnp/dynamic.c++:%s", line);
  return soft_fail(loc,
                   "expected value %s U(%s) [%s %s %s]; Value out-of-range "
                   "for requested type.; value = %s",
                   op, bound, vs, op, ls, vs);
}

/* checkRoundTripFromFloat failing its round trip. */
static int soft_float_trunc(double result, double value) {
  char rs[40], vs[40];
  if (!dec_recover)
    return -1;
  fmt_f64(result, rs, sizeof(rs));
  fmt_f64(value, vs, sizeof(vs));
  return soft_fail("capnp/dynamic.c++:1759",
                   "expected U(result) == value [%s == %s]; Value "
                   "out-of-range for requested type.; value = %s",
                   rs, vs, vs);
}

/* kj parseSigned or parseUnsigned (kj/string.c++) on a JSON string.
 * 0 when it parses, 1 after a recoverable error with *out 0, -1 when the
 * decode fails. */
static int kj_parse_int(const vnode_t *v, int is_signed, uint64_t *out) {
  char small[128];
  char *buf, *endp = NULL;
  const char *p;
  int base, rc = 0, range, ok = 0;
  unsigned long long u = 0;
  *out = 0;
  if (v->slen == 0 || !v->str)
    return soft_fail(is_signed ? "kj/string.c++:39" : "kj/string.c++:61",
                     "expected s != nullptr [ != nullptr]; String does not "
                     "contain valid number; s = ");
  buf = kj_cstr(v->str, v->slen, small, sizeof(small));
  if (!buf)
    return -1;
  p = buf[0] == '-' ? buf + 1 : buf;
  base = p[0] == '0' && (p[1] == 'x' || p[1] == 'X') ? 16 : 10;
  errno = 0;
  if (is_signed)
    u = (unsigned long long)strtoll(buf, &endp, base);
  else
    u = strtoull(buf, &endp, base);
  range = errno == ERANGE;
  if (endp != buf + v->slen)
    rc = soft_fail(is_signed ? "kj/string.c++:43" : "kj/string.c++:65",
                   "expected endPtr == s.end() [%s == ]; String does not "
                   "contain valid number; s = %s",
                   endp ? endp : "", buf);
  else if (range)
    rc = soft_fail(is_signed ? "kj/string.c++:44" : "kj/string.c++:66",
                   "expected errno != ERANGE [%d != %d]; Value out-of-range; "
                   "s = %s",
                   ERANGE, ERANGE, buf);
  else if (!is_signed && buf[0] == '-')
    rc = soft_fail("kj/string.c++:69",
                   "expected s[0] != '-' [- != -]; Value out-of-range; s = %s",
                   buf);
  else
    ok = 1;
  if (ok)
    *out = (uint64_t)u;
  if (buf != small)
    free(buf);
  if (ok)
    return 0;
  return rc ? -1 : 1;
}

static int vnode_to_int(const vnode_t *v, uint16_t which, int json,
                        uint64_t *out_bits) {
  int64_t smin = 0, smax = 0;
  uint64_t umax = 0;
  int is_signed = (which == TY_I8 || which == TY_I16 || which == TY_I32 ||
                   which == TY_I64);
  switch (which) {
  case TY_I8:
    smin = INT8_MIN;
    smax = INT8_MAX;
    break;
  case TY_I16:
    smin = INT16_MIN;
    smax = INT16_MAX;
    break;
  case TY_I32:
    smin = INT32_MIN;
    smax = INT32_MAX;
    break;
  case TY_I64:
    smin = INT64_MIN;
    smax = INT64_MAX;
    break;
  case TY_U8:
    umax = UINT8_MAX;
    break;
  case TY_U16:
    umax = UINT16_MAX;
    break;
  case TY_U32:
    umax = UINT32_MAX;
    break;
  case TY_U64:
    umax = UINT64_MAX;
    break;
  default:
    return -1;
  }
  /* ValueTranslator::matchesType clamps an integer out of range to the
   * type's bound and reports it. */
  if (v->kind == VK_INT && v->ival < 0) {
    if (!is_signed) {
      *out_bits = 0;
      return soft_text_node(v, "Integer value out of range.");
    }
    if (v->ival < smin) {
      *out_bits = (uint64_t)smin;
      return soft_text_node(v, "Integer value out of range.");
    }
    *out_bits = (uint64_t)v->ival;
    return 0;
  }
  if (v->kind == VK_INT || v->kind == VK_UINT) {
    uint64_t u = v->kind == VK_INT ? (uint64_t)v->ival : v->uval;
    uint64_t max = is_signed ? (uint64_t)smax : umax;
    *out_bits = u > max ? max : u;
    return u > max ? soft_text_node(v, "Integer value out of range.") : 0;
  }
  /* JSON numbers are doubles, converted by checkRoundTripFromFloat:
   * clamped to the range, then truncated, then checked for a round trip. */
  if (json && v->kind == VK_FLOAT) {
    double d = v->fval;
    double lo = is_signed ? (double)smin : 0.0;
    double hi = is_signed ? (double)smax : (double)umax;
    double back;
    if (!(d >= lo)) {
      *out_bits = is_signed ? (uint64_t)smin : 0;
      return soft_float_range(d, ">=", "MIN", lo, "1752");
    }
    if (!(d <= hi)) {
      *out_bits = is_signed ? (uint64_t)smax : umax;
      return soft_float_range(d, "<=", "MAX", hi, "1755");
    }
    if (is_signed) {
      int64_t iv = f2i64_x86(d);
      *out_bits = (uint64_t)iv;
      back = (double)iv;
    } else {
      uint64_t uv = f2u64_x86(d);
      *out_bits = uv;
      back = (double)uv;
    }
    if (back == d)
      return 0;
    return soft_float_trunc(back, d);
  }
  /* Strings go through kj parseAs<int64_t> or parseAs<uint64_t>, which
   * read a bad number as 0, and then wrap to the field's width. */
  if (json && v->kind == VK_STR) {
    uint64_t raw = 0;
    int prc = kj_parse_int(v, is_signed, &raw);
    if (prc) {
      *out_bits = 0;
      return prc < 0 ? -1 : 0;
    }
    *out_bits = raw;
    if (is_signed) {
      int64_t iv = (int64_t)raw;
      int64_t wrapped;
      if (iv >= smin && iv <= smax)
        return 0;
      wrapped = which == TY_I8    ? (int64_t)(int8_t)(uint8_t)raw
                : which == TY_I16 ? (int64_t)(int16_t)(uint16_t)raw
                                  : (int64_t)(int32_t)(uint32_t)raw;
      return soft_fail("capnp/dynamic.c++:1739",
                       "expected U(result) == value [%lld == %lld]; Value "
                       "out-of-range for requested type.; value = %lld",
                       (long long)wrapped, (long long)iv, (long long)iv);
    }
    if (raw <= umax)
      return 0;
    return soft_fail("capnp/dynamic.c++:1739",
                     "expected U(result) == value [%llu == %llu]; Value "
                     "out-of-range for requested type.; value = %llu",
                     (unsigned long long)(raw & umax),
                     (unsigned long long)raw, (unsigned long long)raw);
  }
  if (json)
    fatal_note(is_signed ? 446 : 459, "Expected integer value");
  return -1;
}

/* An element of a JSON byte array, which JsonCodec checks with
 * KJ_REQUIRE(byte(x) == x) and cannot recover from. JsonCodec reads
 * every element with getNumber(), and a release build reads 0 from an
 * element that is not a number, because no other JsonValue member
 * shares that data word. */
static int json_byte(const vnode_t *v, uint64_t *out) {
  if (v->kind != VK_FLOAT) {
    *out = 0;
    return 0;
  }
  if (!(v->fval >= 0.0 && v->fval <= 255.0) ||
      v->fval != (double)(int)v->fval)
    return -1;
  *out = (uint64_t)v->fval;
  return 0;
}

static int vnode_to_float(const vnode_t *v, uint16_t which, int json,
                          uint64_t *out_bits) {
  double dv = 0.0;
  if (v->kind == VK_FLOAT) {
    dv = v->fval;
  } else if (v->kind == VK_INT) {
    dv = (double)v->ival;
  } else if (v->kind == VK_UINT) {
    dv = (double)v->uval;
  } else if (json && v->kind == VK_NULL) {
    dv = NAN;
  } else if (json && v->kind == VK_STR) {
    if (parse_str_f64(v->str, v->slen, &dv)) {
      dv = 0.0;
      if (soft_kj_double(v->str, v->slen))
        return -1;
    }
  } else {
    if (json)
      fatal_note(471, "Expected float value");
    return -1;
  }
  if (which == TY_F32) {
    float fv = (float)dv;
    uint32_t u = 0;
    memcpy(&u, &fv, sizeof(u));
    *out_bits = u;
  } else {
    memcpy(out_bits, &dv, sizeof(*out_bits));
  }
  return 0;
}

static int vnode_to_enum(capnp_dyn_t *d, uint64_t enum_id,
                         const vnode_t *v, int json, uint16_t *out_ord) {
  dyn_enum_t *en = find_enum_id(d, enum_id);
  uint32_t i;
  if (!en) {
    const char *why = reject_by_id(d, enum_id);
    if (why)
      dyn_set_err(d, why);
    return -1;
  }
  if (json) {
    if (v->kind == VK_FLOAT) {
      /* static_cast<uint16_t> of the double. */
      *out_ord = f2u16_x86(v->fval);
      return 0;
    }
    if (v->kind == VK_STR) {
      for (i = 0; i < en->nvals; i++) {
        if (strlen(en->vals[i].json_name) == v->slen &&
            memcmp(en->vals[i].json_name, v->str, v->slen) == 0) {
          *out_ord = (uint16_t)i;
          return 0;
        }
      }
    }
    fatal_note(1375,
               "expected nameToValue.find(input.getString()) != nullptr; "
               "invalid enum value; input.getString() = %.*s",
               v->kind == VK_STR ? (int)v->slen : 0,
               v->kind == VK_STR && v->str ? v->str : "");
    return -1;
  }
  if (v->kind == VK_IDENT) {
    for (i = 0; i < en->nvals; i++) {
      if (strlen(en->vals[i].name) == v->slen &&
          memcmp(en->vals[i].name, v->str, v->slen) == 0) {
        *out_ord = (uint16_t)i;
        return 0;
      }
    }
  }
  return -1;
}

static int base64_sextet(unsigned char c) {
  if (c >= 'A' && c <= 'Z')
    return c - 'A';
  if (c >= 'a' && c <= 'z')
    return c - 'a' + 26;
  if (c >= '0' && c <= '9')
    return c - '0' + 52;
  if (c == '+')
    return 62;
  if (c == '/')
    return 63;
  return -1;
}

/* `capnp convert` decodes with kj::decodeBase64 and drops its error flag:
 * characters outside the alphabet are skipped, padding included, and a
 * trailing partial byte is lost. */
static int decode_base64_str(const char *s, size_t n, uint8_t **out,
                             size_t *out_len) {
  uint8_t *buf;
  size_t i, w = 0;
  uint32_t acc = 0;
  unsigned nbits = 0;
  buf = (uint8_t *)malloc(n / 4 * 3 + 3);
  if (!buf)
    return -1;
  for (i = 0; i < n; i++) {
    int v = base64_sextet((unsigned char)s[i]);
    if (v < 0)
      continue;
    acc = (acc << 6) | (uint32_t)v;
    nbits += 6;
    if (nbits >= 8) {
      nbits -= 8;
      buf[w++] = (uint8_t)(acc >> nbits);
      acc &= (1u << nbits) - 1u;
    }
  }
  *out = buf;
  *out_len = w;
  return 0;
}

/* kj::decodeHex with its error flag dropped: a bad digit reads as zero and
 * an odd final character is ignored. */
static int decode_hex_str(const char *s, size_t n, uint8_t **out,
                          size_t *out_len) {
  uint8_t *buf;
  size_t i;
  buf = (uint8_t *)malloc(n / 2 + 1);
  if (!buf)
    return -1;
  for (i = 0; i < n / 2; i++) {
    int hi = hex_nibble((unsigned char)s[2 * i]);
    int lo = hex_nibble((unsigned char)s[2 * i + 1]);
    buf[i] = (uint8_t)(((hi < 0 ? 0 : hi) << 4) | (lo < 0 ? 0 : lo));
  }
  *out = buf;
  *out_len = n / 2;
  return 0;
}

static int store_bits_for_type(const capnp_bptr_t *body, const dyn_field_t *f,
                               uint16_t which, uint64_t logical) {
  uint64_t wire = logical ^ f->def_bits;
  uint32_t b = data_byte(which, f->offset);
  switch (which) {
  case TY_BOOL:
    return capnp_builder_set_bool(body, f->offset, (int)(wire & 1u));
  case TY_I8:
  case TY_U8:
    return capnp_builder_set_u8(body, b, (uint8_t)wire);
  case TY_I16:
  case TY_U16:
  case TY_ENUM:
    return capnp_builder_set_u16(body, b, (uint16_t)wire);
  case TY_I32:
  case TY_U32:
  case TY_F32:
    return capnp_builder_set_u32(body, b, (uint32_t)wire);
  case TY_I64:
  case TY_U64:
  case TY_F64:
    return capnp_builder_set_u64(body, b, wire);
  default:
    return CAPNP_ERR_KIND;
  }
}

static void clear_field_wire(capnp_dyn_t *d, const dyn_struct_t *st,
                             const dyn_field_t *f, const brand_env_t *env,
                             const capnp_bptr_t *body,
                             const capnp_bptr_t *overlay, int depth);

/* The discriminant is two bytes inside the data section. body_span only
 * checks the segment, so a tag past dwords would overwrite a pointer. */
static int write_disc(const capnp_bptr_t *body, const dyn_struct_t *st,
                      uint16_t tag) {
  int rc;
  if (!st || !st->disc_count)
    return 0;
  rc = capnp_builder_set_u16(body, st->disc_byte, tag);
  if (rc == CAPNP_ERR_BOUNDS)
    return 0;
  return rc ? -1 : 0;
}

static void clear_group_wire(capnp_dyn_t *d, const dyn_struct_t *g,
                             const brand_env_t *env, const capnp_bptr_t *body,
                             const capnp_bptr_t *overlay, int depth) {
  uint32_t i;
  if (d && d->err[0])
    return;
  if (!g || depth > value_depth)
    return;
  if (g->disc_count) {
    if (write_disc(body, g, 0))
      return;
    for (i = 0; i < g->nfields; i++) {
      if (g->fields[i].disc == 0) {
        clear_field_wire(d, g, &g->fields[i], env, body, overlay, depth + 1);
        break;
      }
    }
  }
  for (i = 0; i < g->nfields; i++) {
    if (g->fields[i].disc == 0xffff || !g->disc_count)
      clear_field_wire(d, g, &g->fields[i], env, body, overlay, depth + 1);
  }
}

static dyn_struct_t group_view(const dyn_struct_t *g, const dyn_struct_t *lay) {
  dyn_struct_t v = *g;
  v.dwords = lay->dwords;
  v.pwords = lay->pwords;
  return v;
}

static void clear_field_wire(capnp_dyn_t *d, const dyn_struct_t *st,
                             const dyn_field_t *f, const brand_env_t *env,
                             const capnp_bptr_t *body,
                             const capnp_bptr_t *overlay, int depth) {
  rtype_t ft;
  if (d && d->err[0])
    return;
  if (depth > value_depth)
    return;
  if (f->is_group) {
    dyn_struct_t *g = find_struct_id(d, f->group_id);
    if (g) {
      dyn_struct_t view = group_view(g, st);
      clear_group_wire(d, &view, env, body, overlay, depth + 1);
    }
    return;
  }
  if (resolve_field_type(d, f, env, &ft))
    return;
  if (ft.list_depth > 0 || is_ptr_type(ft.which)) {
    if (capnp_builder_clear_ptr(body, st->dwords, (uint16_t)f->offset)) {
      const char *why = body ? capnp_builder_failure(body->b) : NULL;
      dyn_set_err(d, why && why[0] ? why : "Unknown pointer type.");
    }
  } else {
    uint32_t b = ft.which == TY_BOOL ? f->offset / 8u
                                     : data_byte(ft.which, f->offset);
    switch (ft.which) {
    case TY_BOOL:
      capnp_builder_set_bool(body, f->offset, 0);
      break;
    case TY_I8:
    case TY_U8:
      capnp_builder_set_u8(body, b, 0);
      break;
    case TY_I16:
    case TY_U16:
    case TY_ENUM:
      capnp_builder_set_u16(body, b, 0);
      break;
    case TY_I32:
    case TY_U32:
    case TY_F32:
      capnp_builder_set_u32(body, b, 0);
      break;
    case TY_I64:
    case TY_U64:
    case TY_F64:
      capnp_builder_set_u64(body, b, 0);
      break;
    default:
      break;
    }
  }
  free_rtype(&ft);
}
static void dyn_note_bad(capnp_dyn_t *d, const vnode_t *v) {
  if (!d || d->bad_src || !v || !v->src || v->src_n == 0)
    return;
  d->bad_src = v->src;
  d->bad_n = v->src_n;
}

static void dyn_err_bad_json(capnp_dyn_t *d, const char *field) {
  char tok[49];
  char name[97];
  size_t i, n, fn;
  if (!d || d->err[0])
    return;
  fn = field ? strlen(field) : 0;
  if (fn > sizeof(name) - 1)
    fn = sizeof(name) - 1;
  for (i = 0; i < fn; i++) {
    unsigned char c = (unsigned char)field[i];
    name[i] = (c < 32 || c == '"') ? '?' : (char)c;
  }
  name[fn] = 0;
  n = d->bad_n;
  if (n > sizeof(tok) - 1)
    n = sizeof(tok) - 1;
  if (!d->bad_src)
    n = 0;
  for (i = 0; i < n; i++) {
    unsigned char c = (unsigned char)d->bad_src[i];
    tok[i] = (c < 32 || c == 127) ? '?' : (char)c;
  }
  tok[n] = 0;
  if (n == 0)
    snprintf(d->err, sizeof(d->err), "bad value for field %s", name);
  else
    snprintf(d->err, sizeof(d->err), "bad value for field %s: %s", name, tok);
  d->bad_src = NULL;
  d->bad_n = 0;
}

static const char *field_json_name(const dyn_field_t *f) {
  if (f && f->json_name)
    return f->json_name;
  return f && f->name ? f->name : "";
}

/* Emit a field error once a type or range check has failed. An earlier
 * nested field may already have written err, in which case it stands. */
static void dyn_finish_json_field(capnp_dyn_t *d, const dyn_field_t *f,
                                  const vnode_t *v, int rc, int value_bad) {
  if (!d || rc == 0 || d->err[0])
    return;
  if (!value_bad && !d->bad_src)
    return;
  if (!d->bad_src)
    dyn_note_bad(d, v);
  if (d->bad_src)
    dyn_err_bad_json(d, field_json_name(f));
}

static int build_json_value_struct(const vnode_t *v, const capnp_bptr_t *body,
                                   int depth) {
  uint32_t i;
  if (depth > value_depth || !v)
    return -1;
  switch (v->kind) {
  case VK_NULL:
    return capnp_builder_set_u16(body, 0, 0);
  case VK_BOOL:
    if (capnp_builder_set_u16(body, 0, 1))
      return -1;
    return capnp_builder_set_bool(body, 16, v->bval);
  case VK_FLOAT:
  case VK_INT:
  case VK_UINT: {
    double dv = v->kind == VK_FLOAT
                    ? v->fval
                    : (v->kind == VK_INT ? (double)v->ival : (double)v->uval);
    if (capnp_builder_set_u16(body, 0, 2))
      return -1;
    return capnp_builder_set_f64(body, 8, dv);
  }
  case VK_STR:
    if (capnp_builder_set_u16(body, 0, 3))
      return -1;
    return capnp_builder_adopt_text(body, 2, 0, v->str ? v->str : "", v->slen);
  case VK_LIST: {
    capnp_bptr_t first;
    if (capnp_builder_set_u16(body, 0, 4))
      return -1;
    if (capnp_builder_set_list_struct(body, 2, 0, v->count, 2, 1, &first))
      return -1;
    for (i = 0; i < v->count; i++) {
      capnp_bptr_t el = capnp_bptr_add(first, (size_t)i * 3u);
      if (build_json_value_struct(v->kids[i], &el, depth + 1))
        return -1;
    }
    return 0;
  }
  case VK_OBJ: {
    capnp_bptr_t first;
    if (capnp_builder_set_u16(body, 0, 5))
      return -1;
    if (capnp_builder_set_list_struct(body, 2, 0, v->count, 0, 2, &first))
      return -1;
    for (i = 0; i < v->count; i++) {
      capnp_bptr_t fld = capnp_bptr_add(first, (size_t)i * 2u);
      capnp_bptr_t slot, val_body;
      const char *k = v->kids[i]->key ? v->kids[i]->key : "";
      if (capnp_builder_adopt_text(&fld, 0, 0, k, strlen(k)) ||
          capnp_builder_slot(&fld, 0, 1, &slot) ||
          capnp_builder_struct(&slot, 2, 1, &val_body) ||
          build_json_value_struct(v->kids[i], &val_body, depth + 1))
        return -1;
    }
    return 0;
  }
  default:
    return -1;
  }
}

static int build_struct_from_vnode(capnp_dyn_t *d,
                                   const dyn_struct_t *st,
                                   const brand_env_t *env, const vnode_t *v,
                                   const capnp_bptr_t *body, int json,
                                   int depth);

/* What ValueTranslator::compileValue does with a text value, decided
 * before anything is written (compiler/node-translator.c++). TV_OK
 * compiles it, TV_SKIP drops it with a recoverable error, and TV_FATAL
 * is a name the resolver must look up, which `capnp` cannot do. */
enum { TV_OK = 0, TV_SKIP = 1, TV_FATAL = 2 };

/* The ExternalResolver of TextCodec throws for every constant or embed. */
static int text_extern(const vnode_t *v) {
  if (v->embed)
    text_fatal_note(74, "External embeds not allowed.");
  else
    text_fatal_note(69, "External constants not allowed.");
  return TV_FATAL;
}
enum { TR_VOID, TR_BOOL, TR_INT, TR_FLOAT, TR_TEXT, TR_DATA };

static int text_matches(int r, uint16_t which, uint16_t list_depth) {
  if (list_depth > 0)
    return 0;
  switch (r) {
  case TR_VOID:
    return which == TY_VOID;
  case TR_BOOL:
    return which == TY_BOOL;
  case TR_INT:
    return (which >= TY_I8 && which <= TY_U64) || which == TY_F32 ||
           which == TY_F64;
  case TR_FLOAT:
    return which == TY_F32 || which == TY_F64;
  case TR_TEXT:
    return which == TY_TEXT;
  case TR_DATA:
    return which == TY_DATA;
  default:
    return 0;
  }
}

static int text_verdict(capnp_dyn_t *d, uint16_t which, uint16_t list_depth,
                        uint64_t type_id, const brand_env_t *env,
                        const vnode_t *v) {
  int is_enum = list_depth == 0 && which == TY_ENUM;
  int is_data = list_depth == 0 && which == TY_DATA;
  int is_struct = list_depth == 0 && which == TY_STRUCT;
  int r;
  switch (v->kind) {
  case VK_IDENT: {
    uint16_t ord;
    if (is_enum && vnode_to_enum(d, type_id, v, 0, &ord) == 0)
      return TV_OK;
    return text_extern(v);
  }
  case VK_VOID:
  case VK_BOOL:
  case VK_FLOAT:
    if (v->ident && is_enum)
      return text_extern(v);
    r = v->kind == VK_VOID ? TR_VOID : v->kind == VK_BOOL ? TR_BOOL : TR_FLOAT;
    break;
  case VK_INT:
    if (v->neg_big)
      return TV_SKIP;
    r = TR_INT;
    break;
  case VK_UINT:
    r = TR_INT;
    break;
  case VK_STR:
    r = is_data ? TR_DATA : TR_TEXT;
    break;
  case VK_EXTERN:
    return text_extern(v);
  case VK_BYTES:
    return is_data ? TV_OK : TV_SKIP;
  case VK_LIST:
    return list_depth > 0 ? TV_OK : TV_SKIP;
  case VK_OBJ:
    return is_struct ? TV_OK : TV_SKIP;
  default:
    return TV_SKIP;
  }
  if (text_matches(r, which, list_depth))
    return TV_OK;
  /* A struct takes a value that matches its first field. */
  if (is_struct) {
    dyn_struct_t *st = find_struct_id(d, type_id);
    rtype_t f0;
    int ok = 0;
    if (st && st->nfields > 0 && !st->fields[0].is_group &&
        resolve_field_type(d, &st->fields[0], env, &f0) == 0) {
      ok = text_matches(r, f0.which, f0.list_depth);
      free_rtype(&f0);
    }
    if (ok)
      return TV_OK;
  }
  return TV_SKIP;
}

/* ValueTranslator::makeTypeName: a named type is its display name
 * after the scope prefix. */
static void text_type_name(const capnp_dyn_t *d, uint16_t which,
                           uint16_t list_depth, uint64_t type_id, char *buf,
                           size_t n) {
  static const char *const prim[] = {
      "Void",   "Bool",   "Int8",   "Int16",   "Int32",   "Int64", "UInt8",
      "UInt16", "UInt32", "UInt64", "Float32", "Float64", "Text",  "Data"};
  const char *base = "AnyPointer";
  size_t len = 0;
  uint16_t k;
  if (which <= TY_DATA) {
    base = prim[which];
  } else if (which == TY_ENUM || which == TY_STRUCT || which == TY_IFACE) {
    uint32_t i, cnt = d && d->nodes_list.kind == CAPNP_PK_LIST
                          ? capnp_list_len(&d->nodes_list)
                          : 0;
    base = "";
    for (i = 0; i < cnt; i++) {
      capnp_ptr_t node;
      const char *full, *shortn;
      if (capnp_list_get_struct(&d->nodes_list, i, &node) != CAPNP_OK ||
          capnp_get_u64(&node, 0, 0) != type_id)
        continue;
      name_parts(&node, &full, &shortn);
      base = shortn;
      break;
    }
  }
  buf[0] = 0;
  for (k = 0; k < list_depth && len + 6 < n; k++)
    len += (size_t)snprintf(buf + len, n - len, "List(");
  if (len < n)
    len += (size_t)snprintf(buf + len, n - len, "%s", base);
  for (k = 0; k < list_depth && len < n; k++)
    len += (size_t)snprintf(buf + len, n - len, ")");
}

/* The recoverable error for a text value text_verdict skips. */
static int text_skip(const capnp_dyn_t *d, uint16_t which,
                     uint16_t list_depth, uint64_t type_id, const vnode_t *v) {
  char name[200], msg[240];
  if (!dec_recover)
    return -1;
  if (v->kind == VK_UNKNOWN)
    return soft_error();
  if (v->kind == VK_INT && v->neg_big)
    return soft_text_node(v, "Integer is too big to be negative.");
  text_type_name(d, which, list_depth, type_id, name, sizeof(name));
  snprintf(msg, sizeof(msg), "Type mismatch; expected %s.", name);
  return soft_text_node(v, msg);
}

/* For a text list element: 1 to fill it, 0 to leave it default after a
 * recoverable error, -1 to fail. JSON elements are always filled. */
static int text_elem(capnp_dyn_t *d, const rtype_t *rt, const vnode_t *kv,
                     int json) {
  int tv;
  if (json)
    return 1;
  tv = text_verdict(d, rt->which, rt->list_depth, rt->type_id, &rt->brand, kv);
  if (tv == TV_FATAL)
    return -1;
  if (tv == TV_SKIP)
    return text_skip(d, rt->which, rt->list_depth, rt->type_id, kv) ? -1 : 0;
  return 1;
}

static void note_builder_failure(capnp_dyn_t *d, const capnp_bptr_t *body);

static int build_list_from_vnode(capnp_dyn_t *d, const rtype_t *elem_rt,
                                 const vnode_t *v, const capnp_bptr_t *body,
                                 uint16_t dwords, uint16_t index, int json,
                                 int depth) {
  uint32_t n, i;
  if (depth > value_depth || !v)
    return -1;
  /* JsonCodec reads a non-array as an empty list, recoverably. */
  if (v->kind != VK_LIST &&
      (!json ||
       soft_fail("capnp/compat/json.c++:501", "Expected list value")))
    return -1;
  n = v->kind == VK_LIST ? v->count : 0;
  if (elem_rt->list_depth > 0) {
    capnp_bptr_t first;
    rtype_t inner = *elem_rt;
    inner.list_depth--;
    if (capnp_builder_init_ptr_list(body, dwords, index, n, &first))
      return -1;
    for (i = 0; i < n; i++) {
      capnp_bptr_t el = capnp_bptr_add(first, i);
      int use = text_elem(d, elem_rt, v->kids[i], json);
      if (use < 0)
        return -1;
      if (use &&
          build_list_from_vnode(d, &inner, v->kids[i], &el, 0, 0, json,
                                depth + 1))
        return -1;
    }
    return 0;
  }
  switch (elem_rt->which) {
  case TY_VOID:
    for (i = 0; i < n; i++) {
      if (text_elem(d, elem_rt, v->kids[i], json) < 0)
        return -1;
    }
    return capnp_builder_set_list_void(body, dwords, index, n);
  case TY_BOOL: {
    uint8_t *items = n ? (uint8_t *)malloc(n) : NULL;
    int rc;
    if (n && !items)
      return -1;
    for (i = 0; i < n; i++) {
      int use = text_elem(d, elem_rt, v->kids[i], json);
      if (use < 0 || (use && v->kids[i]->kind != VK_BOOL)) {
        if (json)
          fatal_note(433, "Expected boolean value");
        dyn_note_bad(d, v->kids[i]);
        free(items);
        return -1;
      }
      items[i] = (uint8_t)(use && v->kids[i]->bval ? 1 : 0);
    }
    rc = capnp_builder_set_list_bool(body, dwords, index, items, n);
    free(items);
    return rc;
  }
  case TY_I8:
  case TY_U8: {
    uint8_t *items = n ? (uint8_t *)malloc(n) : NULL;
    int rc;
    if (n && !items)
      return -1;
    for (i = 0; i < n; i++) {
      uint64_t bits = 0;
      int use = text_elem(d, elem_rt, v->kids[i], json);
      if (use < 0 ||
          (use && vnode_to_int(v->kids[i], elem_rt->which, json, &bits))) {
        dyn_note_bad(d, v->kids[i]);
        free(items);
        return -1;
      }
      items[i] = (uint8_t)bits;
    }
    rc = capnp_builder_set_list_u8(body, dwords, index, items, n);
    free(items);
    return rc;
  }
  case TY_I16:
  case TY_U16:
  case TY_ENUM: {
    uint16_t *items = n ? (uint16_t *)malloc((size_t)n * sizeof(uint16_t)) : NULL;
    int rc;
    if (n && !items)
      return -1;
    for (i = 0; i < n; i++) {
      int use = text_elem(d, elem_rt, v->kids[i], json);
      if (use < 0) {
        free(items);
        return -1;
      }
      items[i] = 0;
      if (!use)
        continue;
      if (elem_rt->which == TY_ENUM) {
        if (vnode_to_enum(d, elem_rt->type_id, v->kids[i], json, &items[i])) {
          dyn_note_bad(d, v->kids[i]);
          free(items);
          return -1;
        }
      } else {
        uint64_t bits = 0;
        if (vnode_to_int(v->kids[i], elem_rt->which, json, &bits)) {
          dyn_note_bad(d, v->kids[i]);
          free(items);
          return -1;
        }
        items[i] = (uint16_t)bits;
      }
    }
    rc = capnp_builder_set_list_u16(body, dwords, index, items, n);
    free(items);
    return rc;
  }
  case TY_I32:
  case TY_U32:
  case TY_F32: {
    uint32_t *items = n ? (uint32_t *)malloc((size_t)n * sizeof(uint32_t)) : NULL;
    int rc;
    if (n && !items)
      return -1;
    for (i = 0; i < n; i++) {
      uint64_t bits = 0;
      int use = text_elem(d, elem_rt, v->kids[i], json);
      int err = use < 0 ? -1
                : !use  ? 0
                : (elem_rt->which == TY_F32)
                    ? vnode_to_float(v->kids[i], TY_F32, json, &bits)
                    : vnode_to_int(v->kids[i], elem_rt->which, json, &bits);
      if (err) {
        dyn_note_bad(d, v->kids[i]);
        free(items);
        return -1;
      }
      items[i] = (uint32_t)bits;
    }
    rc = capnp_builder_set_list_u32(body, dwords, index, items, n);
    free(items);
    return rc;
  }
  case TY_I64:
  case TY_U64:
  case TY_F64: {
    uint64_t *items = n ? (uint64_t *)malloc((size_t)n * sizeof(uint64_t)) : NULL;
    int rc;
    if (n && !items)
      return -1;
    for (i = 0; i < n; i++) {
      uint64_t bits = 0;
      int use = text_elem(d, elem_rt, v->kids[i], json);
      int err = use < 0 ? -1
                : !use  ? 0
                : (elem_rt->which == TY_F64)
                    ? vnode_to_float(v->kids[i], TY_F64, json, &bits)
                    : vnode_to_int(v->kids[i], elem_rt->which, json, &bits);
      if (err) {
        dyn_note_bad(d, v->kids[i]);
        free(items);
        return -1;
      }
      items[i] = bits;
    }
    rc = capnp_builder_set_list_u64(body, dwords, index, items, n);
    free(items);
    return rc;
  }
  case TY_TEXT: {
    const char **texts =
        n ? (const char **)malloc((size_t)n * sizeof(const char *)) : NULL;
    size_t *lens = n ? (size_t *)malloc((size_t)n * sizeof(size_t)) : NULL;
    capnp_bptr_t first;
    int rc;
    if (n && (!texts || !lens)) {
      free(texts);
      free(lens);
      return -1;
    }
    for (i = 0; i < n; i++) {
      int use = text_elem(d, elem_rt, v->kids[i], json);
      if (use < 0 || (use && v->kids[i]->kind != VK_STR)) {
        if (json)
          fatal_note(478, "Expected text value");
        dyn_note_bad(d, v->kids[i]);
        free(texts);
        free(lens);
        return -1;
      }
      texts[i] = use ? (v->kids[i]->str ? v->kids[i]->str : "") : NULL;
      lens[i] = use ? v->kids[i]->slen : 0;
    }
    /* A dropped element stays null. Each kept string is an orphan blob. */
    rc = capnp_builder_init_ptr_list(body, dwords, index, n, &first);
    for (i = 0; i < n && rc == 0; i++) {
      capnp_bptr_t el = capnp_bptr_add(first, i);
      if (texts[i])
        rc = capnp_builder_adopt_text(&el, 0, 0, texts[i], lens[i]);
    }
    free(texts);
    free(lens);
    return rc;
  }
  case TY_DATA: {
    capnp_bptr_t first;
    if (capnp_builder_init_ptr_list(body, dwords, index, n, &first))
      return -1;
    for (i = 0; i < n; i++) {
      capnp_bptr_t el = capnp_bptr_add(first, i);
      const vnode_t *kv = v->kids[i];
      int use = text_elem(d, elem_rt, kv, json);
      if (use < 0)
        return -1;
      if (!use)
        continue;
      if (!json && (kv->kind == VK_STR || kv->kind == VK_BYTES)) {
        if (capnp_builder_adopt_data(&el, 0, 0,
                                   (const uint8_t *)(kv->str ? kv->str : ""),
                                   kv->slen))
          return -1;
      } else if (json && kv->kind == VK_LIST) {
        uint32_t j, bn = kv->count;
        uint8_t *bytes = bn ? (uint8_t *)malloc(bn) : NULL;
        int rc;
        if (bn && !bytes)
          return -1;
        for (j = 0; j < bn; j++) {
          uint64_t bval = 0;
          if (json_byte(kv->kids[j], &bval)) {
            fatal_byte(kv->kids[j]->fval);
            dyn_note_bad(d, kv->kids[j]);
            free(bytes);
            return -1;
          }
          bytes[j] = (uint8_t)bval;
        }
        rc = capnp_builder_adopt_data(&el, 0, 0, bytes, bn);
        free(bytes);
        if (rc)
          return -1;
      } else {
        if (json)
          fatal_note(494, "Expected data value");
        dyn_note_bad(d, kv);
        return -1;
      }
    }
    return 0;
  }
  case TY_STRUCT: {
    dyn_struct_t *es = find_struct_id(d, elem_rt->type_id);
    capnp_bptr_t first;
    if (!es)
      return -1;
    if (capnp_builder_set_list_struct(body, dwords, index, n, es->dwords,
                                      es->pwords, &first))
      return -1;
    {
      uint64_t saved = 0, tag = 0;
      capnp_bptr_t tagp;
      if (capnp_builder_read_slot(body, dwords, index, &saved) ||
          capnp_builder_write_slot_raw(body, dwords, index, 0))
        return -1;
      tagp = first;
      if (tagp.word > 0)
        tagp.word--;
      for (i = 0; i < n; i++) {
        capnp_bptr_t el =
            capnp_bptr_add(first, (size_t)i * (es->dwords + es->pwords));
        capnp_bptr_t ob;
        int use = text_elem(d, elem_rt, v->kids[i], json);
        int rc = 0;
        if (use < 0)
          return -1;
        /* Each element is filled in an orphan and adopted into the list
         * slot. The orphan body stays in the segment as zero words. */
        if (capnp_builder_scratch_struct(body->b, es->dwords, es->pwords, &ob))
          return -1;
        if (use) {
          if (es->id == JSON_VALUE_TYPE_ID && json)
            rc = build_json_value_struct(v->kids[i], &ob, depth);
          else
            rc = build_struct_from_vnode(d, es, &elem_rt->brand, v->kids[i],
                                         &ob, json, depth);
        }
        if (!rc)
          rc = capnp_builder_transfer_struct(&el, &ob, es->dwords, es->pwords);
        if (capnp_builder_finish_orphan(NULL, &ob, es->dwords, es->pwords) &&
            !rc)
          rc = -1;
        if (rc) {
          note_builder_failure(d, body);
          return -1;
        }
      }
      if (capnp_builder_read_slot(&tagp, 0, 0, &tag))
        return -1;
      if (tag == 0) {
        if (capnp_builder_set_list_struct(body, dwords, index, 0, es->dwords,
                                          es->pwords, NULL))
          return -1;
      } else if (capnp_builder_write_slot_raw(body, dwords, index, saved)) {
        return -1;
      }
    }
    return 0;
  }
  default:
    return -1;
  }
}

static int copy_ptr_full(capnp_builder_t *b, uint32_t slot_seg, size_t slot_word,
                         const capnp_ptr_t *src, int depth);

/* Copy a list at the size it was built, the way adopt moves an orphan.
 * The canonical copier trims composite elements and would not match
 * capnp convert. */
static int copy_list_full(capnp_builder_t *b, uint32_t slot_seg, size_t slot_word,
                          const capnp_ptr_t *list, int depth) {
  uint32_t n = list->count;
  int esize = list->esize;
  if (esize == CAPNP_SZ_COMPOSITE) {
    int nd = list->dwords;
    int np = list->pwords;
    size_t step = (size_t)nd + (size_t)np;
    capnp_bptr_t slot, first;
    uint32_t i, k;
    slot.b = b;
    slot.seg = slot_seg;
    slot.word = slot_word;
    if (capnp_builder_set_list_struct(&slot, 0, 0, n, (uint16_t)nd,
                                      (uint16_t)np, &first))
      return -1;
    for (i = 0; i < n; i++) {
      capnp_ptr_t el;
      if (capnp_list_getp(list, i, &el) != CAPNP_OK)
        return -1;
      for (k = 0; k < (uint32_t)nd; k++) {
        uint64_t w = (k < el.dwords) ? capnp_get_u64(&el, k * 8u, 0) : 0;
        capnp_store_le64(b->segs[first.seg].data +
                             (first.word + (size_t)i * step + k) * 8u,
                         w);
      }
      for (k = 0; k < (uint32_t)np; k++) {
        capnp_ptr_t child;
        size_t cslot = first.word + (size_t)i * step + (size_t)nd + k;
        if (k < el.pwords) {
          if (capnp_getp(&el, (uint16_t)k, &child) != CAPNP_OK)
            return -1;
          if (copy_ptr_full(b, first.seg, cslot, &child, depth + 1))
            return -1;
        }
      }
    }
    return 0;
  }
  if (esize == CAPNP_SZ_PTR) {
    capnp_bptr_t slot, first;
    uint32_t i;
    slot.b = b;
    slot.seg = slot_seg;
    slot.word = slot_word;
    if (capnp_builder_init_ptr_list(&slot, 0, 0, n, &first))
      return -1;
    for (i = 0; i < n; i++) {
      capnp_ptr_t el;
      if (capnp_list_getp(list, i, &el) != CAPNP_OK)
        return -1;
      if (copy_ptr_full(b, first.seg, first.word + i, &el, depth + 1))
        return -1;
    }
    return 0;
  }
  {
    capnp_bptr_t slot;
    const uint8_t *srcb =
        list->msg->segs[list->seg].data + list->word * 8u;
    slot.b = b;
    slot.seg = slot_seg;
    slot.word = slot_word;
    switch (esize) {
    case CAPNP_SZ_VOID:
      return capnp_builder_set_list_void(&slot, 0, 0, n);
    case CAPNP_SZ_BIT: {
      size_t nbytes = ((size_t)n + 7u) / 8u;
      capnp_orphan_t o;
      capnp_bptr_t start;
      if (capnp_builder_new_orphan_list(b, CAPNP_SZ_BIT, n, &o, &start))
        return -1;
      if (nbytes) {
        uint8_t *dst = b->segs[start.seg].data + start.word * 8u;
        memcpy(dst, srcb, nbytes);
        if (n % 8u)
          dst[nbytes - 1] &= (uint8_t)((1u << (n % 8u)) - 1u);
      }
      return capnp_builder_adopt(&slot, &o);
    }
    case CAPNP_SZ_BYTE:
      return capnp_builder_set_list_u8(&slot, 0, 0, srcb, n);
    case CAPNP_SZ_TWO:
    case CAPNP_SZ_FOUR:
    case CAPNP_SZ_EIGHT: {
      size_t nbytes = (size_t)n * (esize == CAPNP_SZ_TWO ? 2u : esize == CAPNP_SZ_FOUR ? 4u : 8u);
      capnp_orphan_t o;
      capnp_bptr_t start;
      if (capnp_builder_new_orphan_list(b, esize, n, &o, &start))
        return -1;
      if (nbytes)
        memcpy(b->segs[start.seg].data + start.word * 8u, srcb, nbytes);
      return capnp_builder_adopt(&slot, &o);
    }
    default:
      return -1;
    }
  }
}

static int copy_ptr_full(capnp_builder_t *b, uint32_t slot_seg, size_t slot_word,
                         const capnp_ptr_t *src, int depth) {
  if (depth > value_depth)
    return -1;
  if (!src || src->kind == CAPNP_PK_NULL) {
    if (capnp_builder_drop_word(b, slot_seg, slot_word))
      return -1;
    return 0;
  }
  if (src->kind == CAPNP_PK_LIST)
    return copy_list_full(b, slot_seg, slot_word, src, depth);
  if (src->kind == CAPNP_PK_STRUCT) {
    int nd = src->dwords;
    int np = src->pwords;
    capnp_bptr_t slot, body;
    int k;
    slot.b = b;
    slot.seg = slot_seg;
    slot.word = slot_word;
    if (capnp_builder_struct(&slot, (uint16_t)nd, (uint16_t)np, &body))
      return -1;
    for (k = 0; k < nd; k++) {
      uint64_t w = capnp_get_u64(src, (uint32_t)k * 8u, 0);
      capnp_store_le64(b->segs[body.seg].data + (body.word + (size_t)k) * 8u, w);
    }
    for (k = 0; k < np; k++) {
      capnp_ptr_t child;
      if (capnp_getp(src, (uint16_t)k, &child) != CAPNP_OK)
        return -1;
      if (copy_ptr_full(b, body.seg, body.word + (size_t)nd + (size_t)k, &child,
                        depth + 1))
        return -1;
    }
    return 0;
  }
  return -1;
}

static uint64_t read_width(const capnp_bptr_t *body, uint32_t byte,
                           size_t width) {
  const uint8_t *p;
  size_t words, off;
  uint8_t tmp[8];
  if (!body || !body->b || width == 0 || width > 8 ||
      body->seg >= body->b->nsegs)
    return 0;
  p = capnp_builder_seg_data(body->b, body->seg);
  words = capnp_builder_seg_words(body->b, body->seg);
  if (!p || (size_t)byte > SIZE_MAX - width)
    return 0;
  off = (size_t)body->word * 8u + (size_t)byte;
  if (off + width > words * 8u)
    return 0;
  memset(tmp, 0, sizeof(tmp));
  memcpy(tmp, p + off, width);
  return capnp_load_le64(tmp);
}

static int adopt_group_body(capnp_dyn_t *d, const dyn_struct_t *g,
                            const dyn_struct_t *lay, const brand_env_t *env,
                            const capnp_bptr_t *src, uint16_t src_dw,
                            const capnp_bptr_t *dst, int depth);

static int copy_adopted_field(capnp_dyn_t *d, const dyn_struct_t *g,
                              const dyn_field_t *f, const brand_env_t *env,
                              const capnp_bptr_t *src, uint16_t src_dw,
                              const capnp_bptr_t *dst, const dyn_struct_t *lay,
                              int depth) {
  rtype_t ft;
  int rc = 0;
  if (f->disc != 0xffff && g->disc_count) {
    if (write_disc(dst, g, f->disc))
      return -1;
  }
  if (f->is_group) {
    dyn_struct_t *ng = find_struct_id(d, f->group_id);
    capnp_bptr_t ob;
    if (!ng || !dst)
      return -1;
    if (capnp_builder_scratch_struct(dst->b, ng->dwords, ng->pwords, &ob))
      return -1;
    rc = adopt_group_body(d, ng, ng, env, src, src_dw, &ob, depth + 1);
    if (!rc)
      rc = adopt_group_body(d, ng, lay, env, &ob, ng->dwords, dst, depth + 1);
    if (capnp_builder_finish_orphan(NULL, &ob, ng->dwords, ng->pwords) && !rc)
      rc = -1;
    if (rc)
      note_builder_failure(d, dst);
    return rc;
  }
  if (resolve_field_type(d, f, env, &ft))
    return -1;
  if (ft.list_depth > 0 || is_ptr_type(ft.which)) {
    uint32_t at = (uint32_t)src_dw * 8u + f->offset * 8u;
    uint64_t w = read_width(src, at, 8);
    int kind;
    if (w != 0) {
      kind = capnp_wp_kind(w);
      /* A far pointer names the list in its landing pad. */
      if ((ft.which == TY_TEXT || ft.which == TY_DATA || ft.list_depth > 0) &&
          kind != CAPNP_WK_LIST && kind != CAPNP_WK_FAR) {
        char msg[192];
        const char *op = ft.which == TY_TEXT   ? "getText"
                         : ft.which == TY_DATA ? "getData"
                                               : "getList";
        snprintf(msg, sizeof(msg),
                 "expected ref->kind() == WirePointer::LIST [%d == 1]; "
                 "Schema mismatch: Called %s{Field,Element}() but existing "
                 "pointer is not a list.",
                 kind, op);
        dyn_set_err(d, msg);
        free_rtype(&ft);
        return -1;
      }
      rc = capnp_builder_take_pointer(dst, lay->dwords, (uint16_t)f->offset,
                                      src, src_dw, (uint16_t)f->offset);
      if (rc) {
        note_builder_failure(d, dst);
        if (!d->err[0])
          dyn_set_err(d, "Unknown pointer type.");
        rc = -1;
      }
    }
    free_rtype(&ft);
    return rc;
  }
  switch (ft.which) {
  case TY_VOID:
    break;
  case TY_BOOL: {
    uint64_t w = read_width(src, f->offset / 8u, 1);
    int bit = (int)((w >> (f->offset % 8u)) & 1u);
    rc = capnp_builder_set_bool(dst, f->offset, bit);
    if (!rc)
      capnp_builder_set_bool(src, f->offset, 0);
    break;
  }
  case TY_I8:
  case TY_U8: {
    uint32_t b = data_byte(ft.which, f->offset);
    uint8_t v = (uint8_t)read_width(src, b, 1);
    rc = capnp_builder_set_u8(dst, b, v);
    if (!rc)
      capnp_builder_set_u8(src, b, 0);
    break;
  }
  case TY_I16:
  case TY_U16:
  case TY_ENUM: {
    uint32_t b = data_byte(ft.which, f->offset);
    uint16_t v = (uint16_t)read_width(src, b, 2);
    rc = capnp_builder_set_u16(dst, b, v);
    if (!rc)
      capnp_builder_set_u16(src, b, 0);
    break;
  }
  case TY_I32:
  case TY_U32:
  case TY_F32: {
    uint32_t b = data_byte(ft.which, f->offset);
    uint32_t v = (uint32_t)read_width(src, b, 4);
    rc = capnp_builder_set_u32(dst, b, v);
    if (!rc)
      capnp_builder_set_u32(src, b, 0);
    break;
  }
  case TY_I64:
  case TY_U64:
  case TY_F64: {
    uint32_t b = data_byte(ft.which, f->offset);
    uint64_t v = read_width(src, b, 8);
    rc = capnp_builder_set_u64(dst, b, v);
    if (!rc)
      capnp_builder_set_u64(src, b, 0);
    break;
  }
  default:
    rc = -1;
    break;
  }
  free_rtype(&ft);
  if (rc)
    note_builder_failure(d, dst);
  return rc ? -1 : 0;
}

static int adopt_group_body(capnp_dyn_t *d, const dyn_struct_t *g,
                            const dyn_struct_t *lay, const brand_env_t *env,
                            const capnp_bptr_t *src, uint16_t src_dw,
                            const capnp_bptr_t *dst, int depth) {
  dyn_struct_t view;
  uint32_t i;
  uint16_t which = 0;
  const dyn_struct_t *owner = lay ? lay : g;
  if (!g || !owner || depth > value_depth)
    return -1;
  view = group_view(g, owner);
  clear_group_wire(d, &view, env, dst, NULL, depth + 1);
  if (d->err[0])
    return -1;
  if (g->disc_count) {
    const dyn_field_t *af = NULL;
    uint64_t tag = read_width(src, g->disc_byte, 2);
    which = (uint16_t)tag;
    for (i = 0; i < g->nfields; i++) {
      if (g->fields[i].disc != 0xffff && g->fields[i].disc == which) {
        af = &g->fields[i];
        break;
      }
    }
    if (af && copy_adopted_field(d, g, af, env, src, src_dw, dst, owner,
                                 depth + 1))
      return -1;
  }
  for (i = 0; i < g->nfields; i++) {
    const dyn_field_t *f = &g->fields[i];
    if (g->disc_count && f->disc != 0xffff)
      continue;
    if (copy_adopted_field(d, g, f, env, src, src_dw, dst, owner,
                           depth + 1))
      return -1;
  }
  return 0;
}

static int adopt_json_group(capnp_dyn_t *d, const dyn_struct_t *g,
                            const dyn_struct_t *lay, const brand_env_t *env,
                            const vnode_t *v, const capnp_bptr_t *dst,
                            int depth) {
  capnp_bptr_t ob;
  int rc;
  if (!g || !dst)
    return -1;
  if (capnp_builder_scratch_struct(dst->b, g->dwords, g->pwords, &ob))
    return -1;
  rc = build_struct_from_vnode(d, g, env, v, &ob, 1, depth);
  if (!rc)
    rc = adopt_group_body(d, g, lay ? lay : g, env, &ob, g->dwords, dst,
                          depth + 1);
  if (capnp_builder_finish_orphan(NULL, &ob, g->dwords, g->pwords) && !rc)
    rc = -1;
  if (rc)
    note_builder_failure(d, dst);
  return rc;
}

static void note_builder_failure(capnp_dyn_t *d, const capnp_bptr_t *body) {
  const char *f;
  if (!d || d->err[0] || !body)
    return;
  f = capnp_builder_failure(body->b);
  if (f && f[0])
    dyn_set_err(d, f);
}

static int build_field_from_vnode(capnp_dyn_t *d, const dyn_struct_t *st,
                                  const dyn_field_t *f, const brand_env_t *env,
                                  const vnode_t *v, const capnp_bptr_t *body,
                                  int json, int depth) {
  rtype_t ft;
  int rc = 0;
  int value_bad = 0;

  if (depth > value_depth || !v)
    return -1;
  if (f->disc != 0xffff && st->disc_count) {
    /* DynamicStruct::Builder::set calls setInUnion, which stores the
     * discriminant and leaves every other arm in place (dynamic.c++).
     * JsonCodec::decodeField reaches that set through adopt
     * (compat/json.c++). */
    if (write_disc(body, st, f->disc))
      return -1;
  }
  if (f->is_group) {
    dyn_struct_t *g = find_struct_id(d, f->group_id);
    dyn_struct_t view;
    dyn_struct_t empty;
    if (!g) {
      memset(&empty, 0, sizeof(empty));
      empty.dwords = st->dwords;
      empty.pwords = st->pwords;
      rc = build_struct_from_vnode(d, &empty, env, v, body, json, depth);
      if (rc)
        note_builder_failure(d, body);
      if (json)
        dyn_finish_json_field(d, f, v, rc, value_bad);
      return rc;
    }
    view = group_view(g, st);
    if (json) {
      rc = adopt_json_group(d, g, st, env, v, body, depth);
    } else {
      clear_group_wire(d, &view, env, body, NULL, depth + 1);
      if (d->err[0])
        rc = -1;
      else
        rc = build_struct_from_vnode(d, &view, env, v, body, 0, depth);
    }
    if (json && v->kind != VK_OBJ)
      value_bad = 1;
    if (rc)
      note_builder_failure(d, body);
    if (json)
      dyn_finish_json_field(d, f, v, rc, value_bad);
    return rc;
  }
  if (resolve_field_type(d, f, env, &ft))
    return -1;
  if (ft.list_depth > 0) {
    rtype_t elem = ft;
    elem.list_depth--;
    if (json && v->kind != VK_LIST)
      value_bad = 1;
    rc = build_list_from_vnode(d, &elem, v, body, st->dwords,
                               (uint16_t)f->offset, json, depth + 1);
    free_rtype(&ft);
    if (rc)
      note_builder_failure(d, body);
    if (json)
      dyn_finish_json_field(d, f, v, rc, value_bad);
    return rc;
  }
  switch (ft.which) {
  case TY_VOID:
    /* JsonCodec reads any JSON value as Void. */
    if (!json && v->kind != VK_VOID) {
      rc = -1;
      value_bad = 1;
    }
    break;
  case TY_BOOL:
    if (v->kind != VK_BOOL) {
      if (json)
        fatal_note(433, "Expected boolean value");
      rc = -1;
      value_bad = 1;
    } else
      rc = store_bits_for_type(body, f, TY_BOOL, v->bval ? 1 : 0);
    break;
  case TY_I8:
  case TY_I16:
  case TY_I32:
  case TY_I64:
  case TY_U8:
  case TY_U16:
  case TY_U32:
  case TY_U64: {
    uint64_t bits = 0;
    if (vnode_to_int(v, ft.which, json, &bits)) {
      rc = -1;
      value_bad = 1;
    } else
      rc = store_bits_for_type(body, f, ft.which, bits);
    break;
  }
  case TY_F32:
  case TY_F64: {
    uint64_t bits = 0;
    if (vnode_to_float(v, ft.which, json, &bits)) {
      rc = -1;
      value_bad = 1;
    } else
      rc = store_bits_for_type(body, f, ft.which, bits);
    break;
  }
  case TY_ENUM: {
    uint16_t ord = 0;
    if (vnode_to_enum(d, ft.type_id, v, json, &ord)) {
      rc = -1;
      value_bad = 1;
    } else
      rc = store_bits_for_type(body, f, TY_ENUM, ord);
    break;
  }
  case TY_TEXT:
    if (v->kind != VK_STR) {
      if (json)
        fatal_note(478, "Expected text value");
      rc = -1;
      value_bad = 1;
    } else {
      const char *t = v->str ? v->str : "";
      rc = capnp_builder_adopt_text(body, st->dwords, (uint16_t)f->offset, t,
                                  v->slen);
    }
    break;
  case TY_DATA:
    if (!json) {
      if (v->kind != VK_STR && v->kind != VK_BYTES)
        rc = -1;
      else
        rc = capnp_builder_adopt_data(
            body, st->dwords, (uint16_t)f->offset,
            (const uint8_t *)(v->str ? v->str : ""), v->slen);
    } else if (f->json_data_mode && v->kind != VK_STR) {
      /* Base64Handler and HexHandler call JsonValue::getString() without a
       * type check. A release build reads the array or object pointer as
       * Text, fails recoverably, and decodes "". Other values have a null
       * pointer and decode "" silently. */
      if ((v->kind == VK_LIST || v->kind == VK_OBJ) &&
          soft_fail("capnp/layout.c++:2468",
                    "expected ref->listRef.elementSize() == "
                    "ElementSize::BYTE [(can't stringify) == (can't "
                    "stringify)]; Schema mismatch: Message contains list "
                    "pointer of non-bytes where text was expected.")) {
        rc = -1;
        value_bad = 1;
      } else
        rc = capnp_builder_adopt_data(body, st->dwords, (uint16_t)f->offset,
                                      (const uint8_t *)"", 0);
    } else if (f->json_data_mode == 1) {
      uint8_t *raw = NULL;
      size_t rlen = 0;
      if (v->kind != VK_STR || decode_base64_str(v->str, v->slen, &raw, &rlen)) {
        rc = -1;
        value_bad = 1;
      } else
        rc = capnp_builder_adopt_data(body, st->dwords, (uint16_t)f->offset, raw,
                                    rlen);
      free(raw);
    } else if (f->json_data_mode == 2) {
      uint8_t *raw = NULL;
      size_t rlen = 0;
      if (v->kind != VK_STR || decode_hex_str(v->str, v->slen, &raw, &rlen)) {
        rc = -1;
        value_bad = 1;
      } else
        rc = capnp_builder_adopt_data(body, st->dwords, (uint16_t)f->offset, raw,
                                    rlen);
      free(raw);
    } else if (v->kind == VK_LIST) {
      uint32_t i, bn = v->count;
      uint8_t *bytes = bn ? (uint8_t *)malloc(bn) : NULL;
      if (bn && !bytes) {
        free_rtype(&ft);
        return -1;
      }
      for (i = 0; i < bn && rc == 0; i++) {
        uint64_t bval = 0;
        if (json_byte(v->kids[i], &bval)) {
          fatal_byte(v->kids[i]->fval);
          dyn_note_bad(d, v->kids[i]);
          rc = -1;
          value_bad = 1;
        } else {
          bytes[i] = (uint8_t)bval;
        }
      }
      if (rc == 0)
        rc = capnp_builder_adopt_data(body, st->dwords, (uint16_t)f->offset,
                                    bytes, bn);
      free(bytes);
    } else {
      fatal_note(494, "Expected data value");
      rc = -1;
      value_bad = 1;
      if (v->kind == VK_STR)
        dyn_set_err(d, "Expected data value");
    }
    break;
  case TY_STRUCT: {
    dyn_struct_t *cs = find_struct_id(d, ft.type_id);
    capnp_bptr_t slot, child;
    if (!cs ||
        capnp_builder_slot(body, st->dwords, (uint16_t)f->offset, &slot))
      rc = -1;
    else if (cs->id == JSON_VALUE_TYPE_ID && json) {
      if (capnp_builder_struct(&slot, cs->dwords, cs->pwords, &child))
        rc = -1;
      else
        rc = build_json_value_struct(v, &child, depth);
    } else {
      /* Fill the struct before its pointer is stored, then place that
       * pointer in the field slot. Placing releases the slot being
       * replaced. A data word is released only when the body was
       * allocated on that slot, so the word being replaced is the data.
       * Parent pointers are stored by their own later place. */
      if (cs->dwords + cs->pwords == 0) {
        if (capnp_builder_struct(&slot, 0, 0, &child))
          rc = -1;
        else
          rc = build_struct_from_vnode(d, cs, &ft.brand, v, &child, json,
                                       depth);
      } else if (capnp_builder_scratch_struct(slot.b, cs->dwords, cs->pwords,
                                              &child)) {
        rc = -1;
      } else {
        rc = build_struct_from_vnode(d, cs, &ft.brand, v, &child, json,
                                     depth);
        if (!rc && capnp_builder_place_struct(&slot, &child, cs->dwords,
                                              cs->pwords))
          rc = -1;
      }
    }
    break;
  }
  default:
    rc = -1;
    if (json) {
      if (ft.which == TY_ANY)
        fatal_note(522, "don't know how to JSON-decode AnyPointer; please "
                        "register a JsonCodec::Handler for this");
      else if (ft.which == TY_IFACE)
        fatal_note(519, "don't know how to JSON-decode capabilities; please "
                        "register a JsonCodec::Handler for this");
      value_bad = 1;
    }
    break;
  }
  free_rtype(&ft);
  if (rc)
    note_builder_failure(d, body);
  if (json)
    dyn_finish_json_field(d, f, v, rc, value_bad);
  return rc;
}
typedef struct {
  const capnp_builder_t *b;
  uint32_t seg;
  size_t word;
  uint32_t disc_byte;
} union_seen_t;

typedef struct {
  union_seen_t *items;
  uint32_t count;
  uint32_t cap;
} union_seen_set_t;

/* JsonCodec identifies a union by the discriminant in that body.
 * A flattened struct has its own body, so the same disc_byte is a
 * different union. A second tag for one discriminant still fails. */
static int has_union_seen(const union_seen_set_t *us, const capnp_bptr_t *body,
                          const dyn_struct_t *st) {
  uint32_t i;
  if (!us || !body || !st || !st->disc_count)
    return 0;
  for (i = 0; i < us->count; i++) {
    if (us->items[i].b == body->b && us->items[i].seg == body->seg &&
        us->items[i].word == body->word &&
        us->items[i].disc_byte == st->disc_byte)
      return 1;
  }
  return 0;
}

static int mark_union_seen(union_seen_set_t *us, const capnp_bptr_t *body,
                           const dyn_struct_t *st) {
  /* json.c++ inserts the tag and throws when that row exists. */
  if (has_union_seen(us, body, st))
    return -1;
  if (us->count == us->cap) {
    uint32_t ncap = us->cap ? us->cap * 2u : 8u;
    union_seen_t *ni =
        (union_seen_t *)realloc(us->items, (size_t)ncap * sizeof(union_seen_t));
    if (!ni)
      return -1;
    us->items = ni;
    us->cap = ncap;
  }
  us->items[us->count].b = body->b;
  us->items[us->count].seg = body->seg;
  us->items[us->count].word = body->word;
  us->items[us->count].disc_byte = st->disc_byte;
  us->count++;
  return 0;
}

/* Claim frames that matched a key during 1 field entry. The flattened
 * graph is acyclic by the time a value is decoded, so a match does not
 * depend on the path above the frame. */
typedef struct {
  uint64_t id;
  const void *brand, *key, *disc, *udecl;
} claim_hit_t;

typedef struct {
  claim_hit_t *s;
  uint32_t cap;
  uint32_t n;
} claim_memo_t;

static uint32_t claim_hash(const claim_hit_t *h) {
  uint64_t x =
      brand_mix(h->id ^ capnp_hash_seed(), (uint64_t)(uintptr_t)h->brand);
  x = brand_mix(x, (uint64_t)(uintptr_t)h->key);
  x = brand_mix(x, (uint64_t)(uintptr_t)h->disc);
  x = brand_mix(x, (uint64_t)(uintptr_t)h->udecl);
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ull;
  x ^= x >> 29;
  return (uint32_t)x;
}

static int claim_hit_eq(const claim_hit_t *a, const claim_hit_t *b) {
  return a->id == b->id && a->brand == b->brand && a->key == b->key &&
         a->disc == b->disc && a->udecl == b->udecl;
}

static int claim_memo_has(const claim_memo_t *m, const claim_hit_t *h) {
  uint32_t i;
  if (!m || !m->cap)
    return 0;
  for (i = claim_hash(h) & (m->cap - 1u); m->s[i].key;
       i = (i + 1u) & (m->cap - 1u)) {
    if (claim_hit_eq(&m->s[i], h))
      return 1;
  }
  return 0;
}

static void claim_memo_put(claim_hit_t *s, uint32_t cap, const claim_hit_t *h) {
  uint32_t i;
  for (i = claim_hash(h) & (cap - 1u); s[i].key; i = (i + 1u) & (cap - 1u))
    ;
  s[i] = *h;
}

/* A failed insert only loses the shortcut. */
static void claim_memo_add(claim_memo_t *m, const claim_hit_t *h) {
  if (!m || !h->key || claim_memo_has(m, h))
    return;
  if ((m->n + 1u) * 2u > m->cap) {
    uint32_t ncap = m->cap ? m->cap * 2u : 16u, j;
    claim_hit_t *ns;
    if (m->cap > UINT32_MAX / 4u)
      return;
    ns = (claim_hit_t *)calloc(ncap, sizeof(*ns));
    if (!ns)
      return;
    for (j = 0; j < m->cap; j++) {
      if (m->s[j].key)
        claim_memo_put(ns, ncap, &m->s[j]);
    }
    free(m->s);
    m->s = ns;
    m->cap = ncap;
  }
  claim_memo_put(m->s, m->cap, h);
  m->n++;
}

typedef struct flat_claim_fr {
  const dyn_struct_t *st;
  const disc_opts_t *disc_override;
  const char *union_decl_name;
  const char *key;
  brand_env_t brand;
  uint32_t i;
  int in_union;
  int state;
} flat_claim_fr_t;

static claim_hit_t claim_hit_of(const flat_claim_fr_t *fr) {
  claim_hit_t h;
  h.id = fr->st ? fr->st->id : 0;
  h.brand = path_key(&fr->brand);
  h.key = fr->key;
  h.disc = fr->disc_override;
  h.udecl = fr->union_decl_name;
  return h;
}

static int claim_grow(flat_claim_fr_t **frs, uint32_t *cap) {
  uint32_t ncap;
  flat_claim_fr_t *p;
  if (*cap > UINT32_MAX / 2u)
    return -1;
  ncap = *cap ? *cap * 2u : 8u;
  p = (flat_claim_fr_t *)realloc(*frs, (size_t)ncap * sizeof(*p));
  if (!p)
    return -1;
  memset(p + *cap, 0, (size_t)(ncap - *cap) * sizeof(*p));
  *frs = p;
  *cap = ncap;
  return 0;
}

static void claim_release(flat_claim_fr_t *frs, uint32_t nfr) {
  while (nfr > 0) {
    nfr--;
    free_brand_env(&frs[nfr].brand);
  }
}

static const disc_opts_t *flat_disc_src(const dyn_struct_t *st,
                                       const disc_opts_t *disc_override) {
  if (disc_override && disc_override->present)
    return disc_override;
  if (st && st->disc_opts.present)
    return &st->disc_opts;
  return NULL;
}

/* 1 means the walk is finished. 0 means the parent frame resumes. */
static int flat_claim_leave(flat_claim_fr_t *frs, uint32_t *nfr, uint32_t *nseen,
                            path_set_t *ps, claim_memo_t *memo, int *child_ok,
                            int ok, int *result) {
  if (*nfr > 0) {
    if (ok && frs[*nfr - 1].st) {
      claim_hit_t h = claim_hit_of(&frs[*nfr - 1]);
      claim_memo_add(memo, &h);
    }
    if (frs[*nfr - 1].st)
      path_del(ps, frs[*nfr - 1].st->id, &frs[*nfr - 1].brand);
    free_brand_env(&frs[*nfr - 1].brand);
    (*nfr)--;
  }
  if (*nseen > 0)
    (*nseen)--;
  *child_ok = ok;
  if (*nfr == 0) {
    *result = ok ? 1 : 0;
    return 1;
  }
  frs[*nfr - 1].state = 2;
  return 0;
}

/* A flattened struct or group can match key before the union tag is seen.
 * A flattened group, struct, or union arm adds 0 steps.
 * The walk keeps the caller's depth.
 * A repeated struct id with the same brand stops that branch.
 * A different brand is another handler.
 * Frames for the walk live on the heap.
 * The frame list starts at 1 slot per schema struct. */
static int schema_claims_flat_key(capnp_dyn_t *d, const dyn_struct_t *st,
                                  const disc_opts_t *disc_override,
                                  const char *union_decl_name, const char *key,
                                  int *needs_union_tag, const brand_env_t *brand,
                                  int depth, claim_memo_t *memo) {
  flat_claim_fr_t *frs;
  path_set_t ps;
  uint32_t cap, nfr, nseen;
  int child_ok, result;

  if (!st || depth > value_depth)
    return 0;
  cap = (d && d->nstructs) ? d->nstructs : 1u;
  frs = (flat_claim_fr_t *)calloc(cap, sizeof(*frs));
  if (!frs)
    return 0;
  memset(&ps, 0, sizeof(ps));
  if (clone_brand_env(brand, &frs[0].brand)) {
    free(frs);
    return 0;
  }
  frs[0].st = st;
  frs[0].disc_override = disc_override;
  frs[0].union_decl_name = union_decl_name;
  frs[0].key = key;
  nfr = 1;
  nseen = 0;
  child_ok = 0;
  result = 0;
  while (nfr > 0) {
    flat_claim_fr_t *fr = &frs[nfr - 1];
    const disc_opts_t *src;
    const char *tag_name = NULL;

    if (fr->state == 2) {
      if (child_ok) {
        if (fr->in_union && nfr == 1 && needs_union_tag)
          *needs_union_tag = 1;
        if (flat_claim_leave(frs, &nfr, &nseen, &ps, memo, &child_ok, 1, &result))
          break;
        continue;
      }
      fr->i++;
      fr->state = 1;
    }
    if (fr->state == 0) {
      /* The first frame still reads its fields, which may report that the
       * key needs the union tag. */
      if (nfr > 1 && fr->st) {
        claim_hit_t h = claim_hit_of(fr);
        if (claim_memo_has(memo, &h)) {
          free_brand_env(&fr->brand);
          nfr--;
          child_ok = 1;
          frs[nfr - 1].state = 2;
          continue;
        }
      }
      if (!fr->st || path_has(&ps, fr->st->id, &fr->brand)) {
        free_brand_env(&fr->brand);
        nfr--;
        child_ok = 0;
        if (nfr == 0)
          break;
        frs[nfr - 1].state = 2;
        continue;
      }
      if (path_add(&ps, fr->st->id, &fr->brand)) {
        claim_release(frs, nfr);
        free(frs);
        path_free(&ps);
        return 0;
      }
      nseen++;
      src = flat_disc_src(fr->st, fr->disc_override);
      if (src) {
        if (src->has_name)
          tag_name = src->name;
        else if (fr->union_decl_name && fr->union_decl_name[0])
          tag_name = fr->union_decl_name;
        if (tag_name && strcmp(fr->key, tag_name) == 0) {
          if (flat_claim_leave(frs, &nfr, &nseen, &ps, memo, &child_ok, 1, &result))
            break;
          continue;
        }
        if (src->has_value_name && strcmp(fr->key, src->value_name) == 0) {
          if (nfr == 1 && needs_union_tag)
            *needs_union_tag = 1;
          if (flat_claim_leave(frs, &nfr, &nseen, &ps, memo, &child_ok, 1, &result))
            break;
          continue;
        }
      }
      fr->i = 0;
      fr->state = 1;
    }
    src = flat_disc_src(fr->st, fr->disc_override);
    while (fr->state == 1 && fr->i < fr->st->nfields) {
      const dyn_field_t *f = &fr->st->fields[fr->i];
      int in_union = (f->disc != 0xffff && fr->st->disc_count > 0);
      if (f->json_flatten) {
        size_t plen = strlen(f->flatten_prefix);
        if (strncmp(fr->key, f->flatten_prefix, plen) == 0) {
          const char *sub_key = fr->key + plen;
          const dyn_struct_t *sub_st = NULL;
          brand_env_t sub_brand;
          int have_brand = 0;
          memset(&sub_brand, 0, sizeof(sub_brand));
          if (f->is_group) {
            sub_st = find_struct_id(d, f->group_id);
            if (sub_st && clone_brand_env(&fr->brand, &sub_brand) == 0)
              have_brand = 1;
            else
              sub_st = NULL;
          } else if (f->has_type_proto) {
            rtype_t ft;
            if (resolve_field_type(d, f, &fr->brand, &ft) == 0) {
              if (ft.list_depth == 0 && ft.which == TY_STRUCT) {
                sub_st = find_struct_id(d, ft.type_id);
                sub_brand = ft.brand;
                memset(&ft.brand, 0, sizeof(ft.brand));
                have_brand = 1;
              }
              free_rtype(&ft);
            }
          }
          if (sub_st && have_brand &&
              !path_has(&ps, sub_st->id, &sub_brand)) {
            if (nfr >= cap && claim_grow(&frs, &cap)) {
              free_brand_env(&sub_brand);
              claim_release(frs, nfr);
              free(frs);
              path_free(&ps);
              return 0;
            }
            fr = &frs[nfr - 1];
            fr->in_union = in_union;
            fr->state = 2;
            memset(&frs[nfr], 0, sizeof(frs[nfr]));
            frs[nfr].st = sub_st;
            frs[nfr].brand = sub_brand;
            frs[nfr].disc_override = f->is_group ? &f->sub_disc : NULL;
            frs[nfr].union_decl_name = f->is_group ? f->name : NULL;
            frs[nfr].key = sub_key;
            frs[nfr].state = 0;
            nfr++;
            break;
          }
          free_brand_env(&sub_brand);
        }
      } else if (!(in_union && src && src->present && src->has_value_name) &&
                 strcmp(fr->key, f->json_name) == 0) {
        if (flat_claim_leave(frs, &nfr, &nseen, &ps, memo, &child_ok, 1, &result))
          break;
        break;
      }
      fr->i++;
    }
    if (result || nfr == 0)
      break;
    fr = &frs[nfr - 1];
    if (fr->state == 1 && fr->i >= fr->st->nfields) {
      if (flat_claim_leave(frs, &nfr, &nseen, &ps, memo, &child_ok, 0, &result))
        break;
    }
  }
  claim_release(frs, nfr);
  free(frs);
  path_free(&ps);
  return result;
}

static int ensure_flattened_struct_slot(const dyn_struct_t *st,
                                        const dyn_field_t *f,
                                        const dyn_struct_t *cs,
                                        const capnp_bptr_t *body,
                                        capnp_bptr_t *child) {
  capnp_bptr_t slot;
  uint64_t w;
  if (capnp_builder_slot(body, st->dwords, (uint16_t)f->offset, &slot))
    return -1;
  w = capnp_load_le64(slot.b->segs[slot.seg].data +
                      slot.word * CAPNP_WORD_BYTES);
  if (w == 0) {
    return capnp_builder_struct(&slot, cs->dwords, cs->pwords, child);
  }
  if (capnp_wp_kind(w) == CAPNP_WK_STRUCT) {
    if (cs->dwords == 0 && cs->pwords == 0) {
      *child = slot;
      return 0;
    }
    child->b = slot.b;
    child->seg = slot.seg;
    child->word = (size_t)((int64_t)slot.word + 1 + capnp_wp_offset(w));
    return 0;
  }
  if (capnp_wp_kind(w) == CAPNP_WK_FAR && !capnp_wp_far_two(w)) {
    uint32_t tseg = capnp_wp_far_seg(w);
    size_t toff = capnp_wp_far_off(w);
    uint64_t pad =
        capnp_load_le64(slot.b->segs[tseg].data + toff * CAPNP_WORD_BYTES);
    child->b = slot.b;
    child->seg = tseg;
    child->word = (size_t)((int64_t)toff + 1 + capnp_wp_offset(pad));
    return 0;
  }
  return -1;
}

static int read_disc(const capnp_bptr_t *body, uint32_t disc_byte, uint16_t dwords,
                     uint16_t *out) {
  size_t nbytes, abs, seg_bytes;
  nbytes = (size_t)dwords * 8u;
  if ((size_t)disc_byte > nbytes || nbytes - (size_t)disc_byte < 2u)
    return -1;
  if (!body || !body->b || body->seg >= body->b->nsegs ||
      body->word > SIZE_MAX / 8u ||
      (size_t)disc_byte > SIZE_MAX - body->word * 8u)
    return -1;
  abs = body->word * 8u + (size_t)disc_byte;
  seg_bytes = body->b->segs[body->seg].words * 8u;
  if (abs > seg_bytes || seg_bytes - abs < 2u)
    return -1;
  *out = capnp_load_le16(body->b->segs[body->seg].data + abs);
  return 0;
}

typedef struct flat_held {
  rtype_t rt;
  struct flat_held *next;
} flat_held_t;

/* The brand lives until this decode returns. Each held brand keeps its address. */
static int hold_flat_rtype(flat_held_t **head, rtype_t *ft) {
  flat_held_t *h = (flat_held_t *)malloc(sizeof(*h));
  if (!h)
    return -1;
  h->rt = *ft;
  memset(ft, 0, sizeof(*ft));
  h->next = *head;
  *head = h;
  return 0;
}

static void free_flat_held(flat_held_t *h) {
  while (h) {
    flat_held_t *next = h->next;
    free_rtype(&h->rt);
    free(h);
    h = next;
  }
}

/* Return: 1 = handled (or unknown ignored), 0 = defer (waiting on union tag),
 * -1 = error.
 * A flattened group, struct, or union arm adds 0 steps.
 * The re-entry stays in this frame.
 * The claim walk keeps 1 heap slot per schema struct. */
static int decode_json_field_entry(
    capnp_dyn_t *d, const dyn_struct_t *st, const brand_env_t *env,
    const disc_opts_t *disc_override, const char *union_decl_name,
    const char *key, const vnode_t *val, const capnp_bptr_t *body,
    union_seen_set_t *unions_seen, int depth) {
  flat_held_t *held = NULL;
  claim_memo_t memo;
  dyn_struct_t view;
  capnp_bptr_t slot;
  uint32_t i;
  disc_opts_t dopts;
  const char *tag_name;
  int result;

  memset(&memo, 0, sizeof(memo));
decode_field_again:
  tag_name = NULL;
  if (depth > value_depth) {
    result = -1;
    goto decode_field_out;
  }
  memset(&dopts, 0, sizeof(dopts));
  if (disc_override && disc_override->present)
    dopts = *disc_override;
  else if (st->disc_opts.present)
    dopts = st->disc_opts;
  if (dopts.present) {
    if (dopts.has_name)
      tag_name = dopts.name;
    else if (union_decl_name && union_decl_name[0])
      tag_name = union_decl_name;
  }

  /* 1. Check if `key` is the union discriminator tag */
  if (tag_name && strcmp(key, tag_name) == 0) {
    if (val->kind != VK_STR) {
      fatal_note(1284, "expected value.isString(); Expected string value.");
      dyn_note_bad(d, val);
      dyn_err_bad_json(d, key);
      result = -1;
      goto decode_field_out;
    }
    for (i = 0; i < st->nfields; i++) {
      const dyn_field_t *uf = &st->fields[i];
      if (uf->disc != 0xffff && st->disc_count &&
          strlen(uf->disc_name) == val->slen &&
          memcmp(uf->disc_name, val->str, val->slen) == 0) {
        /* A discriminator tag is Builder::clear on that arm only
         * (compat/json.c++). clear() stores the discriminant and
         * zeroes this arm. Other arms stay. */
        if (write_disc(body, st, uf->disc)) {
          result = -1;
          goto decode_field_out;
        }
        clear_field_wire(d, st, uf, env, body, NULL, depth + 1);
        if (mark_union_seen(unions_seen, body, st)) {
          result = -1;
          goto decode_field_out;
        }
        break;
      }
    }
    result = 1;
    goto decode_field_out;
  }

  /* 2. Check if `key` is the union valueName */
  if (dopts.present && dopts.has_value_name &&
      strcmp(key, dopts.value_name) == 0) {
    uint16_t active = 0xffff;
    if (!has_union_seen(unions_seen, body, st)) {
      result = 0; /* retry after union tag is seen */
      goto decode_field_out;
    }
    if (read_disc(body, st->disc_byte, st->dwords, &active)) {
      result = -1;
      goto decode_field_out;
    }
    for (i = 0; i < st->nfields; i++) {
      if (st->fields[i].disc != 0xffff && st->fields[i].disc == active) {
        if (build_field_from_vnode(d, st, &st->fields[i], env, val, body, 1,
                                   depth + 1)) {
          result = -1;
          goto decode_field_out;
        }
        result = 1;
        goto decode_field_out;
      }
    }
    result = -1;
    goto decode_field_out;
  }

  /* 3. Check normal (non-flattened) fields */
  for (i = 0; i < st->nfields; i++) {
    const dyn_field_t *f = &st->fields[i];
    int in_union = (f->disc != 0xffff && st->disc_count > 0);
    if (f->json_flatten)
      continue;
    if (in_union && dopts.present && dopts.has_value_name)
      continue;
    if (strcmp(key, f->json_name) == 0) {
      if (build_field_from_vnode(d, st, f, env, val, body, 1, depth + 1)) {
        result = -1;
        goto decode_field_out;
      }
      result = 1;
      goto decode_field_out;
    }
  }

  /* 4. Check flattened non-union fields */
  for (i = 0; i < st->nfields; i++) {
    const dyn_field_t *f = &st->fields[i];
    size_t plen;
    const char *sub_key;
    if (!f->json_flatten || (f->disc != 0xffff && st->disc_count > 0))
      continue;
    plen = strlen(f->flatten_prefix);
    if (strncmp(key, f->flatten_prefix, plen) != 0)
      continue;
    sub_key = key + plen;
    if (f->is_group) {
      dyn_struct_t *g = find_struct_id(d, f->group_id);
      int needs_tag = 0;
      if (g && schema_claims_flat_key(d, g, &f->sub_disc, f->name, sub_key,
                                      &needs_tag, env, depth + 1, &memo)) {
        /* A flattened group adds 0 steps. It stays in the parent JSON object. */
        view = group_view(g, st);
        st = &view;
        disc_override = &f->sub_disc;
        union_decl_name = f->name;
        key = sub_key;
        goto decode_field_again;
      }
    } else {
      rtype_t ft;
      dyn_struct_t *cs;
      int needs_tag = 0;
      if (resolve_field_type(d, f, env, &ft)) {
        result = -1;
        goto decode_field_out;
      }
      cs = find_struct_id(d, ft.type_id);
      if (cs && schema_claims_flat_key(d, cs, NULL, NULL, sub_key, &needs_tag,
                                       &ft.brand, depth + 1, &memo)) {
        capnp_bptr_t child;
        if (ensure_flattened_struct_slot(st, f, cs, body, &child)) {
          free_rtype(&ft);
          result = -1;
          goto decode_field_out;
        }
        if (hold_flat_rtype(&held, &ft)) {
          free_rtype(&ft);
          result = -1;
          goto decode_field_out;
        }
        slot = child;
        st = cs;
        env = &held->rt.brand;
        disc_override = NULL;
        union_decl_name = NULL;
        key = sub_key;
        body = &slot;
        goto decode_field_again;
      }
      free_rtype(&ft);
    }
  }

  /* 5. Check flattened union fields */
  for (i = 0; i < st->nfields; i++) {
    const dyn_field_t *f = &st->fields[i];
    size_t plen;
    const char *sub_key;
    int claims = 0;
    if (!f->json_flatten || f->disc == 0xffff || !st->disc_count)
      continue;
    plen = strlen(f->flatten_prefix);
    if (strncmp(key, f->flatten_prefix, plen) != 0)
      continue;
    sub_key = key + plen;
    if (f->is_group) {
      dyn_struct_t *g = find_struct_id(d, f->group_id);
      if (g && schema_claims_flat_key(d, g, &f->sub_disc, f->name, sub_key,
                                      NULL, env, depth + 1, &memo))
        claims = 1;
    } else {
      rtype_t ft;
      if (resolve_field_type(d, f, env, &ft) == 0) {
        dyn_struct_t *cs = find_struct_id(d, ft.type_id);
        if (cs &&
            schema_claims_flat_key(d, cs, NULL, NULL, sub_key, NULL, &ft.brand,
                                   depth + 1, &memo))
          claims = 1;
        free_rtype(&ft);
      }
    }
    if (claims) {
      uint16_t active;
      const dyn_field_t *af = NULL;
      uint32_t j;
      if (!has_union_seen(unions_seen, body, st)) {
        result = 0; /* wait for union tag */
        goto decode_field_out;
      }
      if (read_disc(body, st->disc_byte, st->dwords, &active)) {
        result = -1;
        goto decode_field_out;
      }
      for (j = 0; j < st->nfields; j++) {
        if (st->fields[j].disc != 0xffff && st->fields[j].disc == active) {
          af = &st->fields[j];
          break;
        }
      }
      if (!af || !af->json_flatten) {
        /* json.c++ asserts the active arm's flatten handler.
         * A flattened name from another arm returns the flatten handler assert. */
        dyn_set_err(d, "expected fields[variant.getIndex()].flattenHandler "
                       "!= nullptr");
        result = -1;
        goto decode_field_out;
      }
      /* json.c++ slices the prefix of the name that matched.
       * The active arm's flatten handler then reads that remainder.
       * The active arm prefix is a different string. */
      if (af->is_group) {
        dyn_struct_t *g = find_struct_id(d, af->group_id);
        if (!g) {
          result = -1;
          goto decode_field_out;
        }
        view = group_view(g, st);
        st = &view;
        disc_override = &af->sub_disc;
        union_decl_name = af->name;
        key = sub_key;
        goto decode_field_again;
      } else {
        rtype_t ft;
        dyn_struct_t *cs;
        capnp_bptr_t child;
        if (resolve_field_type(d, af, env, &ft)) {
          result = -1;
          goto decode_field_out;
        }
        cs = find_struct_id(d, ft.type_id);
        if (!cs || ensure_flattened_struct_slot(st, af, cs, body, &child)) {
          free_rtype(&ft);
          result = -1;
          goto decode_field_out;
        }
        if (hold_flat_rtype(&held, &ft)) {
          free_rtype(&ft);
          result = -1;
          goto decode_field_out;
        }
        slot = child;
        st = cs;
        env = &held->rt.brand;
        disc_override = NULL;
        union_decl_name = NULL;
        key = sub_key;
        body = &slot;
        goto decode_field_again;
      }
    }
  }

  /* Unknown field in JSON is ignored by default (schema evolution) */
  result = 1;
decode_field_out:
  free_flat_held(held);
  free(memo.s);
  return result;
}

static void dyn_err_no_field(capnp_dyn_t *d, const vnode_t *kv,
                             const char *key) {
  size_t i, line_start = 0, a, b, at, n;
  if (!d)
    return;
  if (!kv || !kv->key || !dec_text || !key) {
    dyn_err_text(d, "unknown field", key ? key : "", key ? strlen(key) : 0);
    return;
  }
  {
    uint32_t raw;
    memcpy(&raw, kv->key - 4, 4);
    if (raw == 0xffffffffu) {
      dyn_err_text(d, "unknown field", key, strlen(key));
      return;
    }
    at = raw;
  }
  n = strlen(key);
  for (i = 0; i < at; i++) {
    if (dec_text[i] == '\n')
      line_start = i;
  }
  a = at - line_start;
  b = at + n - line_start;
  snprintf(d->err, sizeof(d->err),
           "%zu-%zu: Struct has no field named '%s'.", a, b, key);
}

static int build_struct_from_vnode(capnp_dyn_t *d,
                                   const dyn_struct_t *st,
                                   const brand_env_t *env, const vnode_t *v,
                                   const capnp_bptr_t *body, int json,
                                   int depth) {
  uint32_t i;
  if (depth > value_depth || !v)
    return -1;
  if (st->id == JSON_VALUE_TYPE_ID && json)
    return build_json_value_struct(v, body, depth);

  if (v->kind != VK_OBJ) {
    /* In text format, C++ coerces a non-tuple value to the struct's first field
     * if it matches */
    if (!json) {
      int tv = text_verdict(d, TY_STRUCT, 0, st->id, env, v);
      if (tv == TV_FATAL)
        return -1;
      if (tv == TV_SKIP)
        return text_skip(d, TY_STRUCT, 0, st->id, v);
      return build_field_from_vnode(d, st, &st->fields[0], env, v, body, 0,
                                    depth + 1);
    }
    if (json) {
      fatal_note(1127, "expected input.isObject()");
      dyn_note_bad(d, v);
    }
    return -1;
  }

  if (!json) {
    /* ValueTranslator::fillStructValue adopts each assignment in
     * order (compiler/node-translator.c++). TextCodec::decode calls
     * it (serialize-text.c++). A repeated name overwrites the slot,
     * so the last value remains. */
    for (i = 0; i < v->count; i++) {
      const vnode_t *kv = v->kids[i];
      const char *key = kv->key ? kv->key : "";
      const dyn_field_t *f;
      f = find_field(st, key);
      if (!f) {
        int rc;
        uint32_t at = 0xffffffffu;
        if (kv->key)
          memcpy(&at, kv->key - 4, 4);
        if (!kv->key) {
          rc = soft_text_node(kv, "Missing field name.");
        } else if (at != 0xffffffffu) {
          char msg[200];
          snprintf(msg, sizeof(msg), "Struct has no field named '%s'.", key);
          rc = soft_text(at, at + strlen(key), msg);
        } else {
          rc = soft_error();
        }
        if (rc) {
          dyn_err_no_field(d, kv, key);
          return -1;
        }
        continue;
      }
      if (f->no_type) {
        dyn_set_err(d, k_unreachable);
        return -1;
      }
      /* A value compileValue rejects is dropped before adopt, so a union
       * member's discriminant is not written either. */
      if (!f->is_group) {
        rtype_t ft;
        int tv;
        if (resolve_field_type(d, f, env, &ft))
          return -1;
        tv = text_verdict(d, ft.which, ft.list_depth, ft.type_id, &ft.brand,
                          kv);
        if (tv == TV_SKIP &&
            text_skip(d, ft.which, ft.list_depth, ft.type_id, kv))
          tv = TV_FATAL;
        free_rtype(&ft);
        if (tv == TV_FATAL) {
          if (!d->err[0])
            dyn_err_text(d, "bad value", key, strlen(key));
          return -1;
        }
        if (tv == TV_SKIP)
          continue;
      }
      if (build_field_from_vnode(d, st, f, env, kv, body, 0, depth + 1)) {
        if (!d->err[0]) {
          const char *fail = capnp_builder_failure(body->b);
          if (fail && fail[0])
            dyn_set_err(d, fail);
          else
            dyn_err_text(d, "bad value", key, strlen(key));
        }
        return -1;
      }
      release_kid(v, i);
    }
    return 0;
  }

  {
    union_seen_set_t unions_seen;
    uint8_t *done = v->count ? (uint8_t *)calloc(v->count, 1) : NULL;
    uint32_t remaining = v->count;
    memset(&unions_seen, 0, sizeof(unions_seen));
    if (v->count && !done)
      return -1;
    /* JsonCodec keeps the last value when a name is repeated. */
    while (remaining > 0) {
      uint32_t progressed = 0;
      for (i = 0; i < v->count; i++) {
        int rc;
        if (done[i])
          continue;
        rc = decode_json_field_entry(
            d, st, env, NULL, NULL,
            v->kids[i]->key ? v->kids[i]->key : "",
            v->kids[i], body, &unions_seen, depth);
        if (rc < 0) {
          free(done);
          free(unions_seen.items);
          return -1;
        }
        if (rc > 0) {
          done[i] = 1;
          remaining--;
          progressed++;
          release_kid(v, i);
        }
      }
      if (progressed == 0)
        break;
    }
    free(done);
    free(unions_seen.items);
    return 0;
  }
}

static void dyn_err_scan(capnp_dyn_t *d, const char *what, const scan_t *sc) {
  const char *s;
  size_t n = 0;
  if (!sc || sc->i >= sc->n) {
    dyn_set_err(d, what);
    return;
  }
  s = sc->s + sc->i;
  while (n < 48 && sc->i + n < sc->n) {
    char c = s[n];
    if (c == 0 || c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == ',' ||
        c == ')' || c == '(' || c == '}' || c == '{' || c == ']')
      break;
    n++;
  }
  if (n == 0)
    n = 1;
  dyn_err_text(d, what, s, n);
}

static int decode_root_impl(capnp_dyn_t *d, const char *type_name,
                            const char *text, size_t len, int json,
                            uint8_t **out, size_t *out_len) {
  rtype_t rt;
  dyn_struct_t *st = NULL;
  scan_t sc;
  vnode_t *root_v = NULL;
  capnp_builder_t b;
  capnp_bptr_t root, body;
  int rc;

  if (!d || !text || !out || !out_len)
    return CAPNP_ERR_ARG;
  *out = NULL;
  *out_len = 0;
  dyn_call_begin(d);
  dyn_set_err(d, "");
  d->bad_src = NULL;
  d->bad_n = 0;
  value_depth = dyn_max_depth;
  rc = resolve_root_type_name(d, type_name, &rt, &st);
  if (rc == CAPNP_ERR_ALLOC)
    return rc;
  if (rc != CAPNP_OK) {
    if (!d->err[0]) {
      char extra[512];
      const char *why = reject_named(d, type_name);
      extra[0] = 0;
      if (!why && walk_schemas(d, 0, type_name, extra, sizeof(extra)) == 0 &&
          extra[0])
        why = extra;
      if (!why)
        why = reject_prelude(d);
      dyn_set_err(d, why ? why : "unknown type");
    }
    return CAPNP_ERR_KIND;
  }
  if (json) {
    int cy = flat_json_cycle(d, st, &rt.brand);
    if (cy) {
      free_rtype(&rt);
      return cy == -2 ? CAPNP_ERR_ALLOC : CAPNP_ERR_KIND;
    }
  }

  memset(&sc, 0, sizeof(sc));
  sc.s = text;
  sc.n = len;
  if (json) {
    root_v = parse_json_val(&sc);
    if (!root_v || jpeek(&sc) != 0 || root_v->kind != VK_OBJ) {
      dyn_err_scan(d, "json", &sc);
      free_vnode(root_v);
      free_rtype(&rt);
      return CAPNP_ERR_KIND;
    }
  } else {
    if (!text_lexes(text, len) || tpeek(&sc) == 0) {
      /* The lexer reports a recoverable parse error and returns no
       * tokens, and lexAndParseExpression then throws. */
      if (dec_recover && !dec_fatal[0])
        snprintf(dec_fatal, sizeof(dec_fatal),
                 "capnp/serialize-text.c++:107: failed: Failed to read "
                 "input.");
      dyn_err_scan(d, "text", &sc);
      free_rtype(&rt);
      return CAPNP_ERR_KIND;
    }
    root_v = parse_text_expr(&sc);
    if (root_v && !sc.fatal && tpeek(&sc) != 0)
      text_fatal_note(95, "expected parserInput.getPosition() == "
                          "tokens.end() [(can't stringify) == (can't "
                          "stringify)]; Extra tokens in input.");
    if (!root_v || sc.fatal || tpeek(&sc) != 0 ||
        (root_v->kind != VK_OBJ &&
         soft_fail("capnp/serialize-text.c++:134",
                   "expected expression.isTuple(); Input does not contain "
                   "a struct."))) {
      dyn_err_scan(d, "text", &sc);
      free_vnode(root_v);
      free_rtype(&rt);
      return CAPNP_ERR_KIND;
    }
    /* TextCodec::decode recovers from "Input does not contain a struct"
     * and leaves the root empty. */
    if (root_v->kind != VK_OBJ) {
      free_vnode(root_v);
      root_v = new_vnode(VK_OBJ);
      if (!root_v) {
        free_rtype(&rt);
        return CAPNP_ERR_ALLOC;
      }
    }
  }

  capnp_builder_init_malloc(&b, CAPNP_BUILDER_DEFAULT_FIRST_WORDS,
                           CAPNP_ALLOC_GROW_HEURISTICALLY);
  if (capnp_builder_root(&b, &root) ||
      capnp_builder_struct(&root, st->dwords, st->pwords, &body)) {
    capnp_builder_free(&b);
    free_vnode(root_v);
    free_rtype(&rt);
    return CAPNP_ERR_ALLOC;
  }
  if (build_struct_from_vnode(d, st, &rt.brand, root_v, &body, json, 0)) {
    if (!d->err[0]) {
      const char *f = capnp_builder_failure(&b);
      dyn_set_err(d, f && f[0] ? f : "parse error");
    }
    capnp_builder_free(&b);
    free_vnode(root_v);
    free_rtype(&rt);
    return CAPNP_ERR_KIND;
  }
  free_vnode(root_v);
  free_rtype(&rt);
  rc = capnp_builder_serialize(&b, out, out_len);
  capnp_builder_free(&b);
  return rc;
}

int capnp_dyn_decode_text(capnp_dyn_t *d, const char *type_name,
                          const char *text, size_t len, uint8_t **out,
                          size_t *out_len) {
  int rc;
  dec_text = text;
  rc = decode_root_impl(d, type_name, text, len, 0, out, out_len);
  dec_text = NULL;
  return rc;
}

int capnp_dyn_decode_json(capnp_dyn_t *d, const char *type_name,
                          const char *text, size_t len, uint8_t **out,
                          size_t *out_len) {
  return decode_root_impl(d, type_name, text, len, 1, out, out_len);
}

int capnp_dyn_decode_json_recover(capnp_dyn_t *d, const char *type_name,
                                  const char *text, size_t len, uint8_t **out,
                                  size_t *out_len, int *soft) {
  int rc;
  dec_recover = 1;
  dec_soft = 0;
  dec_soft_desc[0] = 0;
  dec_soft_loc[0] = 0;
  dec_fatal[0] = 0;
  dec_text = NULL;
  if (cxx_json_check(text, len)) {
    dec_recover = 0;
    dyn_set_err(d, "json: the input is not valid JSON");
    return CAPNP_ERR_ARG;
  }
  rc = decode_root_impl(d, type_name, text, len, 1, out, out_len);
  dec_recover = 0;
  dec_text = NULL;
  if (soft)
    *soft = dec_soft;
  return rc;
}

int capnp_dyn_decode_text_recover(capnp_dyn_t *d, const char *type_name,
                                  const char *text, size_t len, uint8_t **out,
                                  size_t *out_len, int *soft) {
  int rc;
  dec_recover = 1;
  dec_soft = 0;
  dec_soft_desc[0] = 0;
  dec_soft_loc[0] = 0;
  dec_fatal[0] = 0;
  dec_text = text;
  rc = decode_root_impl(d, type_name, text, len, 0, out, out_len);
  dec_recover = 0;
  dec_text = NULL;
  if (soft)
    *soft = dec_soft;
  return rc;
}
int capnp_dyn_root_sections(capnp_dyn_t *d, const char *type_name,
                            uint16_t *dwords, uint16_t *pwords) {
  rtype_t rt;
  dyn_struct_t *st = NULL;
  *dwords = 0;
  *pwords = 0;
  if (!d || !type_name)
    return CAPNP_ERR_ARG;
  dyn_call_begin(d);
  memset(&rt, 0, sizeof(rt));
  if (resolve_root_type_name(d, type_name, &rt, &st) != CAPNP_OK) {
    dyn_set_err(d, "");
    return CAPNP_ERR_KIND;
  }
  free_rtype(&rt);
  *dwords = st->dwords;
  *pwords = st->pwords;
  return CAPNP_OK;
}

int capnp_dyn_main_scope_has(capnp_dyn_t *d, const char *name,
                             size_t n) {
  capnp_ptr_t root, files, file;
  uint64_t file_id;
  uint32_t i, cnt;
  if (!d || !name)
    return 1;
  dyn_call_begin(d);
  if (capnp_root(&d->msg, &root) != CAPNP_OK ||
      capnp_getp(&root, 1, &files) != CAPNP_OK ||
      files.kind != CAPNP_PK_LIST || capnp_list_len(&files) == 0 ||
      capnp_list_get_struct(&files, 0, &file) != CAPNP_OK ||
      file.kind != CAPNP_PK_STRUCT)
    return 1;
  file_id = capnp_get_u64(&file, 0, 0);
  cnt = d->nodes_list.kind == CAPNP_PK_LIST ? capnp_list_len(&d->nodes_list)
                                            : 0;
  for (i = 0; i < cnt; i++) {
    capnp_ptr_t node;
    const char *full, *shortn;
    if (capnp_list_get_struct(&d->nodes_list, i, &node) != CAPNP_OK ||
        capnp_get_u64(&node, 16, 0) != file_id)
      continue;
    name_parts(&node, &full, &shortn);
    if (strlen(shortn) == n && memcmp(shortn, name, n) == 0)
      return 1;
  }
  return 0;
}

const char *capnp_dyn_soft_desc(void) { return dec_soft_desc; }

const char *capnp_dyn_soft_loc(void) { return dec_soft_loc; }

const char *capnp_dyn_fatal_desc(void) { return dec_fatal; }

/* --- capnp eval implementation --- */

enum { EV_BITS = 1, EV_PTR = 2, EV_TEXT_SLICE = 3, EV_DATA_SLICE = 4 };

typedef struct {
  int kind;
  rtype_t rt;
  uint64_t bits;
  capnp_ptr_t ptr;
  const char *slice_ptr;
  size_t slice_len;
} ev_t;

static void free_ev(ev_t *ev) {
  if (ev)
    free_rtype(&ev->rt);
}

static int ev_from_value(capnp_dyn_t *d, const capnp_ptr_t *value,
                         const capnp_ptr_t *type, const brand_env_t *env,
                         ev_t *ev) {
  uint16_t which;
  memset(ev, 0, sizeof(*ev));
  if (!value || value->kind != CAPNP_PK_STRUCT || !type ||
      type->kind != CAPNP_PK_STRUCT)
    return CAPNP_ERR_KIND;
  if (resolve_type_proto(d, type, env, &ev->rt, 0))
    return CAPNP_ERR_KIND;
  which = capnp_get_u16(value, 0, 0xffff);
  if (ev->rt.list_depth > 0) {
    ev->kind = EV_PTR;
    if (which == TY_LIST)
      capnp_getp(value, 0, &ev->ptr);
    return CAPNP_OK;
  }
  if (ev->rt.which == TY_TEXT) {
    const char *t = "";
    size_t tn = 0;
    capnp_ptr_t p;
    ev->kind = EV_TEXT_SLICE;
    if (which == TY_TEXT && capnp_getp(value, 0, &p) == CAPNP_OK &&
        p.kind != CAPNP_PK_NULL) {
      if (capnp_get_text(value, 0, &t, &tn) != CAPNP_OK) {
        free_ev(ev);
        return CAPNP_ERR_KIND;
      }
    }
    ev->slice_ptr = t;
    ev->slice_len = tn;
    return CAPNP_OK;
  }
  if (ev->rt.which == TY_DATA) {
    const uint8_t *p = NULL;
    size_t pn = 0;
    capnp_ptr_t q;
    ev->kind = EV_DATA_SLICE;
    if (which == TY_DATA && capnp_getp(value, 0, &q) == CAPNP_OK &&
        q.kind != CAPNP_PK_NULL) {
      if (capnp_get_data(value, 0, &p, &pn) != CAPNP_OK) {
        free_ev(ev);
        return CAPNP_ERR_KIND;
      }
    }
    ev->slice_ptr = (const char *)p;
    ev->slice_len = pn;
    return CAPNP_OK;
  }
  if (ev->rt.which == TY_STRUCT || ev->rt.which == TY_ANY ||
      ev->rt.which == TY_IFACE) {
    ev->kind = EV_PTR;
    if (which == TY_STRUCT || which == TY_ANY)
      capnp_getp(value, 0, &ev->ptr);
    return CAPNP_OK;
  }
  ev->kind = EV_BITS;
  switch (ev->rt.which) {
  case TY_VOID:
    ev->bits = 0;
    break;
  case TY_BOOL:
    ev->bits = (uint64_t)capnp_get_bool(value, 16, 0);
    break;
  case TY_I8:
  case TY_U8:
    ev->bits = capnp_get_u8(value, 2, 0);
    break;
  case TY_I16:
  case TY_U16:
  case TY_ENUM:
    ev->bits = capnp_get_u16(value, 2, 0);
    break;
  case TY_I32:
  case TY_U32:
  case TY_F32:
    ev->bits = capnp_get_u32(value, 4, 0);
    break;
  case TY_I64:
  case TY_U64:
  case TY_F64:
    ev->bits = capnp_get_u64(value, 8, 0);
    break;
  default:
    free_ev(ev);
    return CAPNP_ERR_KIND;
  }
  return CAPNP_OK;
}

static int ev_step_field(capnp_dyn_t *d, ev_t *ev, const char *name) {
  dyn_struct_t *st;
  dyn_field_t *f;
  rtype_t ft;
  uint16_t active = 0xffff;

  if (ev->kind != EV_PTR || ev->rt.list_depth != 0 ||
      ev->rt.which != TY_STRUCT)
    return CAPNP_ERR_KIND;
  st = find_struct_id(d, ev->rt.type_id);
  f = find_field(st, name);
  if (!f)
    return CAPNP_ERR_KIND;
  if (f->disc != 0xffff && st->disc_count) {
    struct_which(&ev->ptr, st, &active);
    if (f->disc != active)
      return CAPNP_ERR_KIND;
  }
  if (f->is_group) {
    ev->rt.type_id = f->group_id;
    return CAPNP_OK;
  }
  if (resolve_field_type(d, f, &ev->rt.brand, &ft))
    return CAPNP_ERR_KIND;
  if (ft.list_depth == 0 && !is_ptr_type(ft.which)) {
    uint64_t bits = 0;
    if (logical_bits_for_type(&ev->ptr, f, ft.which, &bits)) {
      free_rtype(&ft);
      return CAPNP_ERR_KIND;
    }
    free_rtype(&ev->rt);
    ev->rt = ft;
    ev->kind = EV_BITS;
    ev->bits = bits;
    return CAPNP_OK;
  }
  if (ft.list_depth == 0 && ft.which == TY_TEXT) {
    const char *t = "";
    size_t tn = 0;
    capnp_ptr_t p;
    memset(&p, 0, sizeof(p));
    if (ev->ptr.kind == CAPNP_PK_STRUCT)
      capnp_getp(&ev->ptr, (uint16_t)f->offset, &p);
    if (p.kind != CAPNP_PK_NULL) {
      if (capnp_get_text(&ev->ptr, (uint16_t)f->offset, &t, &tn) != CAPNP_OK) {
        free_rtype(&ft);
        return CAPNP_ERR_KIND;
      }
    } else if (f->has_def_val &&
               capnp_get_u16(&f->def_val, 0, 0xffff) == TY_TEXT) {
      capnp_get_text(&f->def_val, 0, &t, &tn);
    }
    free_rtype(&ev->rt);
    ev->rt = ft;
    ev->kind = EV_TEXT_SLICE;
    ev->slice_ptr = t;
    ev->slice_len = tn;
    return CAPNP_OK;
  }
  if (ft.list_depth == 0 && ft.which == TY_DATA) {
    const uint8_t *p = NULL;
    size_t pn = 0;
    capnp_ptr_t q;
    memset(&q, 0, sizeof(q));
    if (ev->ptr.kind == CAPNP_PK_STRUCT)
      capnp_getp(&ev->ptr, (uint16_t)f->offset, &q);
    if (q.kind != CAPNP_PK_NULL) {
      if (capnp_get_data(&ev->ptr, (uint16_t)f->offset, &p, &pn) != CAPNP_OK) {
        free_rtype(&ft);
        return CAPNP_ERR_KIND;
      }
    } else if (f->has_def_val &&
               capnp_get_u16(&f->def_val, 0, 0xffff) == TY_DATA) {
      capnp_get_data(&f->def_val, 0, &p, &pn);
    }
    free_rtype(&ev->rt);
    ev->rt = ft;
    ev->kind = EV_DATA_SLICE;
    ev->slice_ptr = (const char *)p;
    ev->slice_len = pn;
    return CAPNP_OK;
  }
  {
    capnp_ptr_t child;
    memset(&child, 0, sizeof(child));
    if (ev->ptr.kind == CAPNP_PK_STRUCT) {
      if (capnp_getp(&ev->ptr, (uint16_t)f->offset, &child) != CAPNP_OK) {
        free_rtype(&ft);
        return CAPNP_ERR_KIND;
      }
    }
    if (child.kind == CAPNP_PK_NULL && f->has_def_val)
      capnp_getp(&f->def_val, 0, &child);
    free_rtype(&ev->rt);
    ev->rt = ft;
    ev->kind = EV_PTR;
    ev->ptr = child;
    return CAPNP_OK;
  }
}

static int ev_step_index(ev_t *ev, uint32_t index) {
  if (ev->kind != EV_PTR || ev->rt.list_depth == 0 ||
      ev->ptr.kind != CAPNP_PK_LIST || index >= capnp_list_len(&ev->ptr))
    return CAPNP_ERR_KIND;
  ev->rt.list_depth--;
  if (ev->rt.list_depth > 0) {
    capnp_ptr_t sub;
    if (capnp_list_follow_elem(&ev->ptr, index, &sub) != CAPNP_OK)
      return CAPNP_ERR_KIND;
    ev->ptr = sub;
    return CAPNP_OK;
  }
  if (ev->rt.which == TY_TEXT) {
    const char *t = "";
    size_t tn = 0;
    if (capnp_list_get_text(&ev->ptr, index, &t, &tn) != CAPNP_OK)
      return CAPNP_ERR_KIND;
    ev->kind = EV_TEXT_SLICE;
    ev->slice_ptr = t;
    ev->slice_len = tn;
    return CAPNP_OK;
  }
  if (ev->rt.which == TY_DATA) {
    const uint8_t *p = NULL;
    size_t pn = 0;
    if (capnp_list_get_elem_data(&ev->ptr, index, &p, &pn) != CAPNP_OK)
      return CAPNP_ERR_KIND;
    ev->kind = EV_DATA_SLICE;
    ev->slice_ptr = (const char *)p;
    ev->slice_len = pn;
    return CAPNP_OK;
  }
  if (ev->rt.which == TY_STRUCT) {
    capnp_ptr_t el;
    if (capnp_list_get_struct(&ev->ptr, index, &el) != CAPNP_OK)
      return CAPNP_ERR_KIND;
    ev->ptr = el;
    return CAPNP_OK;
  }
  if (ev->rt.which == TY_ANY || ev->rt.which == TY_IFACE) {
    capnp_ptr_t el;
    if (capnp_list_follow_elem(&ev->ptr, index, &el) != CAPNP_OK)
      return CAPNP_ERR_KIND;
    ev->ptr = el;
    return CAPNP_OK;
  }
  ev->kind = EV_BITS;
  switch (ev->rt.which) {
  case TY_VOID:
    ev->bits = 0;
    break;
  case TY_BOOL:
    ev->bits = (uint64_t)capnp_list_get_bool(&ev->ptr, index, 0);
    break;
  case TY_I8:
  case TY_U8:
    ev->bits = capnp_list_get_u8(&ev->ptr, index, 0);
    break;
  case TY_I16:
  case TY_U16:
  case TY_ENUM:
    ev->bits = capnp_list_get_u16(&ev->ptr, index, 0);
    break;
  case TY_I32:
  case TY_U32:
  case TY_F32:
    ev->bits = capnp_list_get_u32(&ev->ptr, index, 0);
    break;
  case TY_I64:
  case TY_U64:
  case TY_F64:
    ev->bits = capnp_list_get_u64(&ev->ptr, index, 0);
    break;
  default:
    return CAPNP_ERR_KIND;
  }
  return CAPNP_OK;
}

static int read_ident_eval(const char **pp, char *out, size_t n) {
  const char *p = *pp;
  size_t i = 0;
  if (!isalpha((unsigned char)*p) && *p != '_')
    return -1;
  while (isalnum((unsigned char)*p) || *p == '_') {
    if (i + 1 >= n)
      return -1;
    out[i++] = *p++;
  }
  out[i] = 0;
  *pp = p;
  return 0;
}

/* The `capnp eval` message for the last failed path, or "". */
static _Thread_local char eval_msg[512];

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static int eval_fail(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(eval_msg, sizeof(eval_msg), fmt, ap);
  va_end(ap);
  return CAPNP_ERR_KIND;
}

#define EVAL_MAX_PARTS 64
#define EVAL_MAX_SUBS 16

typedef struct {
  char name[160];
  uint64_t subs[EVAL_MAX_SUBS];
  int nsubs;
} eval_part_t;

/* kj::parse::integer: 0x hex, octal after a leading 0, or decimal, each
 * read modulo 2^64. */
static int eval_integer(const char **pp, uint64_t *out) {
  const char *p = *pp;
  uint64_t v = 0;
  if (p[0] == '0' && p[1] == 'x') {
    p += 2;
    if (!isxdigit((unsigned char)*p))
      return -1;
    while (isxdigit((unsigned char)*p)) {
      int c = *p++;
      v = v * 16u + (uint64_t)(isdigit(c) ? c - '0' : (c | 0x20) - 'a' + 10);
    }
  } else if (p[0] == '0') {
    p++;
    while (*p >= '0' && *p <= '7')
      v = v * 8u + (uint64_t)(*p++ - '0');
  } else if (*p >= '1' && *p <= '9') {
    while (isdigit((unsigned char)*p))
      v = v * 10u + (uint64_t)(*p++ - '0');
  } else {
    return -1;
  }
  *out = v;
  *pp = p;
  return 0;
}

/* The path grammar of CompilerMain::evalConst (compiler/capnp.c++). */
static int eval_parse(const char *p, eval_part_t *parts, int *nparts) {
  int n = 0;
  while (*p) {
    eval_part_t *pt;
    if (n == EVAL_MAX_PARTS)
      return -1;
    pt = &parts[n++];
    pt->nsubs = 0;
    if (read_ident_eval(&p, pt->name, sizeof(pt->name)))
      return -1;
    while (*p == '[') {
      p++;
      if (pt->nsubs == EVAL_MAX_SUBS || eval_integer(&p, &pt->subs[pt->nsubs]))
        return -1;
      pt->nsubs++;
      if (*p++ != ']')
        return -1;
    }
    if (*p == '.') {
      p++;
      if (!*p)
        return -1;
    } else if (*p) {
      return -1;
    }
  }
  *nparts = n;
  return 0;
}

/* Request nodes by id and nested names by scope and name, as the scans
 * of eval_node and eval_child find them. The alias lookups of 1 eval
 * path build it, and the path frees it when it ends. */
typedef struct {
  const capnp_dyn_t *d;
  id_map_t nodes;
  uint64_t *scope;
  uint64_t *child;
  const char **nm;
  size_t *nl;
  uint32_t mask;
  int built, off;
} eval_ix_t;

static _Thread_local eval_ix_t eval_ix;

static void eval_ix_free(void) {
  id_map_free(&eval_ix.nodes);
  free(eval_ix.scope);
  free(eval_ix.child);
  free((void *)eval_ix.nm);
  free(eval_ix.nl);
  memset(&eval_ix, 0, sizeof(eval_ix));
}

static uint32_t eval_ix_slot(uint64_t scope, const char *nm, size_t nl) {
  uint64_t h = 14695981039346656037ull ^ scope;
  uint32_t i;
  size_t k;
  for (k = 0; k < nl; k++)
    h = (h ^ (unsigned char)nm[k]) * 1099511628211ull;
  for (i = id_hash(h) & eval_ix.mask; eval_ix.nm[i];
       i = (i + 1u) & eval_ix.mask) {
    if (eval_ix.scope[i] == scope && eval_ix.nl[i] == nl &&
        memcmp(eval_ix.nm[i], nm, nl) == 0)
      break;
  }
  return i;
}

/* The build is not charged: 1.6.1 looks names up in maps. */
static void eval_ix_build(capnp_dyn_t *d) {
  capnp_message_t *m = &d->msg;
  struct capnp_load_st *ld = load_ids(d), keep = *ld;
  uint64_t left = m->traversal_left, total = 0, cap = 16;
  uint32_t i, j, n = capnp_list_len(&d->nodes_list);
  eval_ix_free();
  eval_ix.d = d;
  eval_ix.off = 1;
  m->traversal_left = UINT64_MAX;
  for (i = 0; i < n; i++) {
    capnp_ptr_t node, nested;
    uint64_t id;
    if (capnp_list_get_struct(&d->nodes_list, i, &node) != CAPNP_OK ||
        node.kind != CAPNP_PK_STRUCT)
      continue;
    id = capnp_get_u64(&node, 0, 0);
    if (id_map_get(&eval_ix.nodes, id))
      continue;
    if (id_map_put(&eval_ix.nodes, id, i))
      goto out;
    if (capnp_getp(&node, 1, &nested) == CAPNP_OK &&
        nested.kind == CAPNP_PK_LIST)
      total += capnp_list_len(&nested);
  }
  while (cap < total * 2u && cap <= (1u << 30))
    cap *= 2u;
  if (cap < total * 2u)
    goto out;
  eval_ix.mask = (uint32_t)cap - 1u;
  eval_ix.scope = (uint64_t *)malloc(cap * sizeof(uint64_t));
  eval_ix.child = (uint64_t *)malloc(cap * sizeof(uint64_t));
  eval_ix.nm = (const char **)calloc(cap, sizeof(char *));
  eval_ix.nl = (size_t *)malloc(cap * sizeof(size_t));
  if (!eval_ix.scope || !eval_ix.child || !eval_ix.nm || !eval_ix.nl)
    goto out;
  for (i = 0; i < n; i++) {
    capnp_ptr_t node, nested;
    uint64_t id, *row;
    if (capnp_list_get_struct(&d->nodes_list, i, &node) != CAPNP_OK ||
        node.kind != CAPNP_PK_STRUCT)
      continue;
    id = capnp_get_u64(&node, 0, 0);
    row = id_map_get(&eval_ix.nodes, id);
    if (!row || *row != i || capnp_getp(&node, 1, &nested) != CAPNP_OK ||
        nested.kind != CAPNP_PK_LIST)
      continue;
    for (j = 0; j < capnp_list_len(&nested); j++) {
      capnp_ptr_t nn;
      const char *nm = NULL;
      size_t nl = 0;
      uint32_t s;
      if (capnp_list_get_struct(&nested, j, &nn) != CAPNP_OK ||
          capnp_get_text(&nn, 0, &nm, &nl) != CAPNP_OK || !nm || !nl)
        continue;
      s = eval_ix_slot(id, nm, nl);
      if (eval_ix.nm[s])
        continue;
      eval_ix.scope[s] = id;
      eval_ix.child[s] = capnp_get_u64(&nn, 0, 0);
      eval_ix.nm[s] = nm;
      eval_ix.nl[s] = nl;
    }
  }
  eval_ix.built = 1;
  eval_ix.off = 0;
out:
  if (eval_ix.off) {
    eval_ix_free();
    eval_ix.d = d;
    eval_ix.off = 1;
  }
  m->traversal_left = left;
  *ld = keep;
}

static int eval_node(capnp_dyn_t *d, uint64_t id, capnp_ptr_t *node) {
  uint32_t i, n = capnp_list_len(&d->nodes_list);
  if (eval_ix.built && eval_ix.d == d) {
    uint64_t *row = id_map_get(&eval_ix.nodes, id);
    return row && capnp_list_get_struct(&d->nodes_list, (uint32_t)*row,
                                        node) == CAPNP_OK
               ? 0
               : -1;
  }
  for (i = 0; i < n; i++) {
    if (capnp_list_get_struct(&d->nodes_list, i, node) == CAPNP_OK &&
        node->kind == CAPNP_PK_STRUCT && capnp_get_u64(node, 0, 0) == id)
      return 0;
  }
  return -1;
}

/* Compiler::lookup of a nested node by name. */
static int eval_child(capnp_dyn_t *d, uint64_t scope, const char *name,
                      uint64_t *child) {
  capnp_ptr_t node, nested;
  uint32_t i, n;
  if (eval_ix.built && eval_ix.d == d) {
    i = eval_ix_slot(scope, name, strlen(name));
    if (!eval_ix.nm[i])
      return -1;
    *child = eval_ix.child[i];
    return 0;
  }
  if (eval_node(d, scope, &node) ||
      capnp_getp(&node, 1, &nested) != CAPNP_OK ||
      nested.kind != CAPNP_PK_LIST)
    return -1;
  n = capnp_list_len(&nested);
  for (i = 0; i < n; i++) {
    capnp_ptr_t nn;
    const char *nm = NULL;
    size_t nl = 0;
    if (capnp_list_get_struct(&nested, i, &nn) != CAPNP_OK ||
        capnp_get_text(&nn, 0, &nm, &nl) != CAPNP_OK)
      continue;
    if (strlen(name) == nl && memcmp(nm, name, nl) == 0) {
      *child = capnp_get_u64(&nn, 0, 0);
      return 0;
    }
  }
  return -1;
}

static _Thread_local const capnp_eval_alias_t *eval_alias_tab;
static _Thread_local size_t eval_alias_n;
/* Rows of eval_alias_tab with a name, by name, scope and row. NULL
 * when it could not be allocated, and lookups scan the table. */
static _Thread_local uint32_t *eval_alias_ix;
static _Thread_local size_t eval_alias_nix;
/* Lookups left for the aliases of one eval path. Each lookup and each
 * alias row its name and scope text select costs 1. The compiler has
 * resolved every alias, so only a file the request does not hold makes
 * a lookup fail. */
static _Thread_local uint32_t eval_alias_steps;

/* capnp 1.6.1 follows an alias chain until its stack runs out, at 2206
 * to 2552 hops with an 8 MiB stack. A longer chain than this is
 * refused, so no chain that 1.6.1 crashes on resolves. */
#define EVAL_MAX_ALIAS 2048
#define EVAL_ALIAS_STEPS (1u << 20)

static const char *eval_alias_scope_text(const capnp_eval_alias_t *a) {
  return a->scope ? a->scope : "";
}

static int eval_alias_row_cmp(const void *x, const void *y) {
  uint32_t i = *(const uint32_t *)x, j = *(const uint32_t *)y;
  int c = strcmp(eval_alias_tab[i].name, eval_alias_tab[j].name);
  if (!c)
    c = strcmp(eval_alias_scope_text(&eval_alias_tab[i]),
               eval_alias_scope_text(&eval_alias_tab[j]));
  return c ? c : (i > j) - (i < j);
}

void capnp_dyn_eval_aliases(const capnp_eval_alias_t *a, size_t n) {
  size_t i;
  eval_alias_tab = a;
  eval_alias_n = a ? n : 0;
  free(eval_alias_ix);
  eval_alias_ix = NULL;
  eval_alias_nix = 0;
  if (!eval_alias_n || eval_alias_n > UINT32_MAX)
    return;
  eval_alias_ix = (uint32_t *)malloc(eval_alias_n * sizeof(uint32_t));
  if (!eval_alias_ix)
    return;
  for (i = 0; i < eval_alias_n; i++) {
    if (a[i].name)
      eval_alias_ix[eval_alias_nix++] = (uint32_t)i;
  }
  qsort(eval_alias_ix, eval_alias_nix, sizeof(uint32_t), eval_alias_row_cmp);
}

static int requested_file_ptr(capnp_dyn_t *d, uint32_t i, capnp_ptr_t *file) {
  capnp_ptr_t root, files;
  if (capnp_root(&d->msg, &root) != CAPNP_OK ||
      capnp_getp(&root, 1, &files) != CAPNP_OK ||
      files.kind != CAPNP_PK_LIST || i >= capnp_list_len(&files) ||
      capnp_list_get_struct(&files, i, file) != CAPNP_OK ||
      file->kind != CAPNP_PK_STRUCT)
    return -1;
  return 0;
}

static int requested_import_ptr(capnp_dyn_t *d, uint32_t i, uint32_t j,
                                capnp_ptr_t *imp) {
  capnp_ptr_t file, imports;
  if (requested_file_ptr(d, i, &file) ||
      capnp_getp(&file, 1, &imports) != CAPNP_OK ||
      imports.kind != CAPNP_PK_LIST || j >= capnp_list_len(&imports) ||
      capnp_list_get_struct(&imports, j, imp) != CAPNP_OK ||
      imp->kind != CAPNP_PK_STRUCT)
    return -1;
  return 0;
}

int capnp_dyn_requested_file(capnp_dyn_t *d, uint32_t i, uint64_t *id,
                             uint32_t *nimports) {
  capnp_ptr_t file, imports;
  if (!d)
    return -1;
  dyn_call_begin(d);
  if (requested_file_ptr(d, i, &file))
    return -1;
  *id = capnp_get_u64(&file, 0, 0);
  *nimports = capnp_getp(&file, 1, &imports) == CAPNP_OK &&
                      imports.kind == CAPNP_PK_LIST
                  ? capnp_list_len(&imports)
                  : 0;
  return 0;
}

static int eval_import_id(capnp_dyn_t *d, uint64_t file, const char *name,
                          uint64_t *id) {
  capnp_ptr_t f, imp;
  uint32_t i, j;
  for (i = 0; requested_file_ptr(d, i, &f) == 0; i++) {
    if (capnp_get_u64(&f, 0, 0) != file)
      continue;
    for (j = 0; requested_import_ptr(d, i, j, &imp) == 0; j++) {
      const char *nm = NULL;
      size_t nl = 0;
      if (capnp_get_text(&imp, 0, &nm, &nl) == CAPNP_OK && nm &&
          strlen(name) == nl && memcmp(name, nm, nl) == 0) {
        *id = capnp_get_u64(&imp, 0, 0);
        return 0;
      }
    }
    return -1;
  }
  return -1;
}

/* Next name of a dotted alias path into part. */
static int eval_alias_part(const char **pp, char *part, size_t cap) {
  const char *p = *pp;
  size_t n;
  if (*p == '.')
    p++;
  n = strcspn(p, ".");
  if (n == 0 || n >= cap)
    return -1;
  memcpy(part, p, n);
  part[n] = 0;
  *pp = p + n;
  return 0;
}

static int eval_alias_scope(capnp_dyn_t *d, const capnp_eval_alias_t *a,
                            uint64_t *id) {
  const char *p = a->scope ? a->scope : "";
  uint64_t s = a->file;
  char part[160];
  while (*p) {
    if (eval_alias_part(&p, part, sizeof(part)) || eval_child(d, s, part, &s))
      return -1;
  }
  *id = s;
  return 0;
}

static int eval_lookup(capnp_dyn_t *d, uint64_t scope, const char *name,
                       uint64_t *out, int hops);

/* Compiler resolution of an alias target declared in @scope. */
static int eval_alias_target(capnp_dyn_t *d, const capnp_eval_alias_t *a,
                             uint64_t scope, uint64_t *out, int hops) {
  const char *p = a->path;
  uint64_t cur = scope, got;
  char part[160];
  int relative = 1;
  if (!p)
    return -1;
  if (a->import_name) {
    if (eval_import_id(d, a->file, a->import_name, &cur))
      return -1;
    relative = 0;
  } else if (*p == '.') {
    cur = a->file;
    relative = 0;
  }
  while (*p) {
    if (eval_alias_part(&p, part, sizeof(part)))
      return -1;
    while (eval_lookup(d, cur, part, &got, hops)) {
      capnp_ptr_t node;
      if (!relative || eval_node(d, cur, &node))
        return -1;
      cur = capnp_get_u64(&node, 16, 0);
      if (cur == 0)
        return -1;
    }
    cur = got;
    relative = 0;
  }
  if (relative)
    return -1;
  *out = cur;
  return 0;
}

static int eval_alias_key_cmp(const capnp_eval_alias_t *a, const char *name,
                              const char *scope, size_t sl) {
  const char *as = eval_alias_scope_text(a);
  size_t al = strlen(as);
  int c = strcmp(a->name, name);
  if (c)
    return c;
  c = memcmp(as, scope, al < sl ? al : sl);
  return c ? c : (al > sl) - (al < sl);
}

/* Lowers @best to the first row with @name and scope text @key that
 * declares @name in @scope. The rows of 1 key are in table order, so
 * rows from @best on are not read. Charges 1 step per row read, and
 * returns -2 when the steps run out. */
static long eval_alias_rows(capnp_dyn_t *d, uint64_t scope, const char *name,
                            const char *key, size_t kl, size_t *best) {
  size_t lo = 0, hi = eval_alias_nix;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (eval_alias_key_cmp(&eval_alias_tab[eval_alias_ix[mid]], name, key,
                           kl) < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  for (; lo < eval_alias_nix &&
         eval_alias_key_cmp(&eval_alias_tab[eval_alias_ix[lo]], name, key,
                            kl) == 0;
       lo++) {
    uint32_t r = eval_alias_ix[lo];
    uint64_t s;
    if (r >= *best)
      break;
    if (eval_alias_steps == 0)
      return -2;
    eval_alias_steps--;
    if (eval_alias_scope(d, &eval_alias_tab[r], &s) == 0 && s == scope) {
      *best = r;
      break;
    }
  }
  return 0;
}

/* First row of the table that declares @name in @scope. A row whose
 * scope is not "" names @scope only when the display name of @scope
 * ends in ":" and that scope. Scope text holds no ":", so only the text
 * after the last ":" is tried, whatever the file path holds. -1 when
 * there is none, -2 when the steps run out. */
static long eval_alias_find(capnp_dyn_t *d, uint64_t scope, const char *name) {
  capnp_ptr_t node;
  const char *disp = NULL;
  size_t dl = 0, best = SIZE_MAX, at = 0, i;
  if (eval_alias_ix && eval_node(d, scope, &node) == 0 &&
      capnp_get_text(&node, 0, &disp, &dl) == CAPNP_OK && disp) {
    if (eval_alias_rows(d, scope, name, "", 0, &best))
      return -2;
    for (at = dl; at > 0 && disp[at - 1] != ':'; at--)
      ;
    if (at > 0 && at < dl &&
        eval_alias_rows(d, scope, name, disp + at, dl - at, &best))
      return -2;
    return best == SIZE_MAX ? -1 : (long)best;
  }
  for (i = 0; i < eval_alias_n; i++) {
    const capnp_eval_alias_t *a = &eval_alias_tab[i];
    uint64_t s;
    if (!a->name || strcmp(a->name, name) != 0)
      continue;
    if (eval_alias_steps == 0)
      return -2;
    eval_alias_steps--;
    if (eval_alias_scope(d, a, &s) == 0 && s == scope)
      return (long)i;
  }
  return -1;
}

/* eval_child, then the `using` declarations of @scope. */
static int eval_lookup(capnp_dyn_t *d, uint64_t scope, const char *name,
                       uint64_t *out, int hops) {
  long r;
  if (eval_alias_n && !(eval_ix.d == d && (eval_ix.built || eval_ix.off)))
    eval_ix_build(d);
  if (eval_alias_steps == 0)
    return -1;
  eval_alias_steps--;
  if (eval_child(d, scope, name, out) == 0)
    return 0;
  if (hops >= EVAL_MAX_ALIAS || (r = eval_alias_find(d, scope, name)) < 0)
    return -1;
  return eval_alias_target(d, &eval_alias_tab[r], scope, out, hops + 1);
}

static int eval_file_id(capnp_dyn_t *d, uint64_t *id) {
  capnp_ptr_t root, files, file;
  if (capnp_root(&d->msg, &root) != CAPNP_OK ||
      capnp_getp(&root, 1, &files) != CAPNP_OK ||
      files.kind != CAPNP_PK_LIST || capnp_list_len(&files) == 0 ||
      capnp_list_get_struct(&files, 0, &file) != CAPNP_OK ||
      file.kind != CAPNP_PK_STRUCT)
    return -1;
  *id = capnp_get_u64(&file, 0, 0);
  return 0;
}

/* 1 also when the steps run out, so the caller cannot tell. */
static int eval_alias_named(capnp_dyn_t *d, uint64_t scope, const char *name) {
  return eval_alias_find(d, scope, name) != -1;
}

static int eval_type_path_at(capnp_dyn_t *d, const char *name, size_t len,
                             uint64_t *id, size_t *bad);

/* See capnp_dyn_type_path. */
static int eval_type_path(capnp_dyn_t *d, const char *name, size_t len,
                          uint64_t *id, size_t *bad) {
  int r;
  eval_ix_free();
  r = eval_type_path_at(d, name, len, id, bad);
  eval_ix_free();
  return r;
}

static int eval_type_path_at(capnp_dyn_t *d, const char *name, size_t len,
                             uint64_t *id, size_t *bad) {
  uint64_t cur;
  size_t i = 0;
  char part[160];
  capnp_ptr_t node;
  if (eval_file_id(d, &cur))
    return -1;
  eval_alias_steps = EVAL_ALIAS_STEPS;
  if (len > 0 && name[0] == '.')
    i = 1;
  for (;;) {
    size_t n = 0;
    uint64_t child;
    while (i + n < len && name[i + n] != '.')
      n++;
    if (n == 0 || n >= sizeof(part))
      return -1;
    memcpy(part, name + i, n);
    part[n] = 0;
    if (eval_lookup(d, cur, part, &child, 0)) {
      if (eval_node(d, cur, &node) || eval_alias_named(d, cur, part))
        return -1;
      *id = cur;
      *bad = i;
      return 1;
    }
    cur = child;
    i += n;
    if (i >= len)
      break;
    i++;
  }
  *id = cur;
  return 0;
}

/* The node a root type name resolves to when aliases are in use. */
static int alias_type_id(capnp_dyn_t *d, const char *name, size_t len,
                         uint64_t *id) {
  size_t bad;
  if (!eval_alias_n)
    return -1;
  return eval_type_path(d, name, len, id, &bad) == 0 ? 0 : -1;
}

int capnp_dyn_path_node(capnp_dyn_t *d, const char *expr, uint64_t *id,
                        size_t *stop) {
  if (!d || !expr)
    return -1;
  dyn_call_begin(d);
  *stop = strcspn(expr, "[");
  return eval_type_path(d, expr, *stop, id, stop);
}

#define USES_MAX_NODES 4096u
#define USES_MAX_LIST 64
/* Type reads of 1 walk. Brand pointers may share targets, so the bound
 * types of a request can be far more than its words. */
#define USES_MAX_STEPS 65536u

typedef struct {
  uint64_t id[USES_MAX_NODES];
  uint32_t n;
  uint32_t steps;
} uses_t;

static void uses_push(uses_t *u, uint64_t id) {
  uint32_t i;
  for (i = 0; i < u->n; i++) {
    if (u->id[i] == id)
      return;
  }
  if (u->n < USES_MAX_NODES)
    u->id[u->n++] = id;
}

static void uses_type(uses_t *u, const capnp_ptr_t *type, int depth);

/* The types a brand binds. An inherit scope and an unbound binding name
 * none. */
static void uses_brand(uses_t *u, const capnp_ptr_t *brand, int depth) {
  capnp_ptr_t scopes, scope, binds, bnd, typ;
  uint32_t i, j, n, nb;
  if (depth >= USES_MAX_LIST || brand->kind != CAPNP_PK_STRUCT ||
      capnp_getp(brand, 0, &scopes) != CAPNP_OK ||
      scopes.kind != CAPNP_PK_LIST)
    return;
  n = capnp_list_len(&scopes);
  for (i = 0; i < n; i++) {
    if (capnp_list_get_struct(&scopes, i, &scope) != CAPNP_OK ||
        scope.kind != CAPNP_PK_STRUCT || schema_u16(&scope, 8) != 0 ||
        capnp_getp(&scope, 0, &binds) != CAPNP_OK ||
        binds.kind != CAPNP_PK_LIST)
      continue;
    nb = capnp_list_len(&binds);
    for (j = 0; j < nb; j++) {
      if (capnp_list_get_struct(&binds, j, &bnd) != CAPNP_OK ||
          bnd.kind != CAPNP_PK_STRUCT || schema_u16(&bnd, 0) != 1 ||
          capnp_getp(&bnd, 0, &typ) != CAPNP_OK)
        continue;
      uses_type(u, &typ, depth + 1);
    }
  }
}

/* A struct, enum or interface type uses its node and the types its brand
 * binds, which 1.6.1 loads with it. */
static void uses_type(uses_t *u, const capnp_ptr_t *type, int depth) {
  capnp_ptr_t t = *type, brand;
  int k;
  for (k = 0; k < USES_MAX_LIST && t.kind == CAPNP_PK_STRUCT; k++) {
    uint16_t which;
    if (u->steps >= USES_MAX_STEPS)
      return;
    u->steps++;
    which = schema_u16(&t, 0);
    if (which == 14) {
      capnp_ptr_t el;
      if (capnp_getp(&t, 0, &el) != CAPNP_OK)
        return;
      t = el;
      continue;
    }
    if (which >= 15 && which <= 17) {
      uses_push(u, capnp_get_u64(&t, 8, 0));
      if (capnp_getp(&t, 0, &brand) == CAPNP_OK)
        uses_brand(u, &brand, depth);
    }
    return;
  }
}

/* The declarations of the annotations in list @idx of @st, which the
 * JSON codec of 1.6.1 loads with their types. */
static void uses_annotations(uses_t *u, const capnp_ptr_t *st, uint16_t idx) {
  capnp_ptr_t list, ann, brand;
  uint32_t i, n;
  if (capnp_getp(st, idx, &list) != CAPNP_OK || list.kind != CAPNP_PK_LIST)
    return;
  n = capnp_list_len(&list);
  for (i = 0; i < n; i++) {
    if (capnp_list_get_struct(&list, i, &ann) != CAPNP_OK ||
        ann.kind != CAPNP_PK_STRUCT)
      continue;
    uses_push(u, capnp_get_u64(&ann, 0, 0));
    if (capnp_getp(&ann, 1, &brand) == CAPNP_OK)
      uses_brand(u, &brand, 0);
  }
}

int capnp_dyn_node_uses(capnp_dyn_t *d, uint64_t id, int json,
                        void (*cb)(void *ctx, uint64_t file, const char *path,
                                   size_t len),
                        void *ctx) {
  uses_t *u;
  uint32_t k;
  if (!d || !cb)
    return -1;
  dyn_call_begin(d);
  u = (uses_t *)malloc(sizeof(*u));
  if (!u)
    return -1;
  u->n = 0;
  u->steps = 0;
  uses_push(u, id);
  for (k = 0; k < u->n; k++) {
    capnp_ptr_t node, up, list, type;
    uint64_t file = u->id[k];
    const char *name, *fname;
    int hops;
    if (eval_node(d, u->id[k], &node))
      continue;
    up = node;
    for (hops = 0; hops < 256 && schema_u16(&up, 12) != 0; hops++) {
      file = capnp_get_u64(&up, 16, 0);
      if (eval_node(d, file, &up))
        break;
    }
    name = node_text(&node, 0);
    fname = node_text(&up, 0);
    if (schema_u16(&node, 12) == 0)
      cb(ctx, u->id[k], "", 0);
    else if (schema_u16(&up, 12) == 0 &&
        strncmp(name, fname, strlen(fname)) == 0 &&
        name[strlen(fname)] == ':')
      cb(ctx, capnp_get_u64(&up, 0, 0), name + strlen(fname) + 1,
         strlen(name + strlen(fname) + 1));
    if (json)
      uses_annotations(u, &node, 2);
    switch (schema_u16(&node, 12)) {
    case ND_STRUCT:
      if (capnp_getp(&node, 3, &list) == CAPNP_OK &&
          list.kind == CAPNP_PK_LIST) {
        uint32_t f, nf = capnp_list_len(&list);
        for (f = 0; f < nf; f++) {
          capnp_ptr_t field;
          if (capnp_list_get_struct(&list, f, &field) != CAPNP_OK)
            continue;
          if (json)
            uses_annotations(u, &field, 1);
          if (schema_u16(&field, 8) == 1)
            uses_push(u, capnp_get_u64(&field, 16, 0));
          else if (capnp_getp(&field, 2, &type) == CAPNP_OK)
            uses_type(u, &type, 0);
        }
      }
      break;
    case ND_ENUM:
      if (json && capnp_getp(&node, 3, &list) == CAPNP_OK &&
          list.kind == CAPNP_PK_LIST) {
        uint32_t e, ne = capnp_list_len(&list);
        for (e = 0; e < ne; e++) {
          capnp_ptr_t en;
          if (capnp_list_get_struct(&list, e, &en) == CAPNP_OK)
            uses_annotations(u, &en, 1);
        }
      }
      break;
    case ND_CONST:
    case ND_ANN:
      if (capnp_getp(&node, 3, &type) == CAPNP_OK)
        uses_type(u, &type, 0);
      break;
    default:
      break;
    }
  }
  free(u);
  return 0;
}

int capnp_dyn_type_path(capnp_dyn_t *d, const char *name, int *is_struct,
                        size_t *bad) {
  uint64_t id;
  capnp_ptr_t node;
  int r;
  if (!d || !name)
    return -1;
  dyn_call_begin(d);
  r = eval_type_path(d, name, strlen(name), &id, bad);
  if (r)
    return r;
  if (eval_node(d, id, &node))
    return -1;
  *is_struct = schema_u16(&node, 12) == ND_STRUCT;
  return 0;
}

static int ev_is_struct(const ev_t *ev) {
  return ev->kind == EV_PTR && ev->rt.list_depth == 0 &&
         ev->rt.which == TY_STRUCT;
}

static void eval_subs_text(char *buf, size_t n, const eval_part_t *pt,
                           int upto) {
  int k;
  size_t used = 0;
  buf[0] = 0;
  for (k = 0; k < upto && used < n; k++) {
    int w = snprintf(buf + used, n - used, "%s%llu", k ? "][" : "",
                     (unsigned long long)pt->subs[k]);
    if (w < 0)
      break;
    used += (size_t)w;
  }
}

static int resolve_eval_expr(capnp_dyn_t *d, const char *expr, ev_t *ev) {
  eval_part_t *parts;
  int nparts = 0, pos = 0, stopped = 0, rc = CAPNP_ERR_KIND;
  uint64_t scope;
  capnp_ptr_t node;
  const char *full, *shortn;

  memset(ev, 0, sizeof(*ev));
  eval_msg[0] = 0;
  parts = (eval_part_t *)malloc(sizeof(eval_part_t) * EVAL_MAX_PARTS);
  if (!parts)
    return CAPNP_ERR_ALLOC;
  if (eval_parse(expr, parts, &nparts)) {
    rc = eval_fail("invalid syntax");
    goto out;
  }
  if (eval_file_id(d, &scope))
    goto out;
  eval_alias_steps = EVAL_ALIAS_STEPS;
  eval_ix_free();
  for (; pos < nparts; pos++) {
    uint64_t child;
    if (eval_lookup(d, scope, parts[pos].name, &child, 0))
      break;
    scope = child;
    if (parts[pos].nsubs > 0) {
      stopped = 1;
      break;
    }
  }
  eval_ix_free();
  if (eval_node(d, scope, &node))
    goto out;
  name_parts(&node, &full, &shortn);
  switch (schema_u16(&node, 12)) {
  case ND_CONST: {
    capnp_ptr_t value, type;
    if (capnp_getp(&node, 4, &value) != CAPNP_OK ||
        capnp_getp(&node, 3, &type) != CAPNP_OK)
      goto out;
    /* A loaded const reads with no nesting limit, as a default does. */
    if (value.depth_left < schema_deep(d))
      value.depth_left = schema_deep(d);
    if (ev_from_value(d, &value, &type, NULL, ev))
      goto out;
    break;
  }
  case ND_STRUCT:
    if (pos == nparts) {
      rc = eval_fail("'%s' cannot be evaluated.", shortn);
      goto out;
    }
    ev->kind = EV_PTR;
    ev->rt.which = TY_STRUCT;
    ev->rt.type_id = capnp_get_u64(&node, 0, 0);
    break;
  default:
    if (stopped)
      rc = eval_fail("'%s' is not a list.", shortn);
    else if (pos != nparts)
      rc = eval_fail("'%s' is not defined.", parts[pos].name);
    else
      rc = eval_fail("'%s' cannot be evaluated.", shortn);
    goto out;
  }

  for (; pos < nparts; pos++) {
    const eval_part_t *pt = &parts[pos];
    int k;
    if (!stopped) {
      if (!ev_is_struct(ev)) {
        rc = eval_fail("'%s' is not a struct.", parts[pos - 1].name);
        goto out_ev;
      }
      {
        dyn_struct_t *st = find_struct_id(d, ev->rt.type_id);
        dyn_field_t *f = find_field(st, pt->name);
        uint16_t active = 0xffff;
        capnp_ptr_t sn;
        if (!f) {
          rc = eval_fail("'%s' has no member '%s'.", parts[pos - 1].name,
                         pt->name);
          goto out_ev;
        }
        if (f->disc != 0xffff && st->disc_count) {
          struct_which(&ev->ptr, st, &active);
          if (f->disc != active && eval_node(d, st->id, &sn) == 0) {
            const char *disp = node_text(&sn, 0);
            rc = eval_fail("capnp/dynamic.c++:141: failed: expected "
                           "isSetInUnion(field); Tried to get() a union member "
                           "which is not currently initialized.; "
                           "field.getProto().getName() = %s; "
                           "schema.getProto().getDisplayName() = %s",
                           pt->name, disp ? disp : "");
            goto out_ev;
          }
        }
      }
      if (ev_step_field(d, ev, pt->name))
        goto out_ev;
    }
    for (k = 0; k < pt->nsubs; k++) {
      char subs[EVAL_MAX_SUBS * 24];
      uint32_t len;
      if (ev->kind != EV_PTR || ev->rt.list_depth == 0) {
        eval_subs_text(subs, sizeof(subs), pt, k);
        rc = k > 0 ? eval_fail("'%s[%s]' is not a list.", pt->name, subs)
                   : eval_fail("'%s' is not a list.", pt->name);
        goto out_ev;
      }
      len = ev->ptr.kind == CAPNP_PK_LIST ? capnp_list_len(&ev->ptr) : 0;
      if (pt->subs[k] >= len) {
        eval_subs_text(subs, sizeof(subs), pt, k + 1);
        rc = eval_fail("'%s[%s]' is out-of-bounds.", pt->name, subs);
        goto out_ev;
      }
      if (ev_step_index(ev, (uint32_t)pt->subs[k]))
        goto out_ev;
    }
    stopped = 0;
  }
  free(parts);
  return CAPNP_OK;
out_ev:
  free_ev(ev);
out:
  free(parts);
  return rc;
}

const char *capnp_dyn_eval_msg(void) { return eval_msg; }

static int format_ev(capnp_dyn_t *d, const ev_t *ev, int json, int pretty,
                     char **out, size_t *len) {
  buf_t b;
  int rc = 0;

  memset(&b, 0, sizeof(b));
  if (json) {
    /* In C++ `capnp eval -ojson`, only struct values are allowed (`not a struct;
     * binary output is only available on structs`). */
    int multi = 0;
    dyn_struct_t *st;
    if (ev->kind != EV_PTR || ev->rt.list_depth != 0 ||
        ev->rt.which != TY_STRUCT) {
      dyn_set_err(d, CAPNP_DYN_EVAL_NOT_STRUCT);
      return CAPNP_ERR_KIND;
    }
    st = find_struct_id(d, ev->rt.type_id);
    if (!st)
      return CAPNP_ERR_KIND;
    /* JSON decode and encode stop on the walk budget before they write.
     * eval -ojson uses that same walk. 20 nested Twice values would
     * otherwise copy each larger brand. */
    {
      int cy = flat_json_cycle(d, st, &ev->rt.brand);
      if (cy)
        return cy == -2 ? CAPNP_ERR_ALLOC : CAPNP_ERR_KIND;
    }
    if (encode_json_struct(&b, d, st, &ev->rt.brand, &ev->ptr, NULL, NULL, 0,
                           &multi, 0, pretty, 0)) {
      free(b.data);
      return CAPNP_ERR_KIND;
    }
    *out = b.data;
    *len = b.n;
    return CAPNP_OK;
  }

  if (ev->kind == EV_BITS) {
    switch (ev->rt.which) {
    case TY_VOID:
      rc = buf_str(&b, "void");
      break;
    case TY_BOOL:
      rc = buf_str(&b, ev->bits ? "true" : "false");
      break;
    case TY_I8:
    case TY_I16:
    case TY_I32:
    case TY_I64:
      rc = buf_fmt_i(&b, sext(ev->bits, ev->rt.which));
      break;
    case TY_U8:
    case TY_U16:
    case TY_U32:
    case TY_U64:
      rc = buf_fmt_u(&b, ev->bits);
      break;
    case TY_F32: {
      uint32_t u = (uint32_t)ev->bits;
      float fv;
      double dv;
      char tmp[64];
      memcpy(&fv, &u, sizeof(fv));
      /* stringify(DynamicValue) prints a bare Float32 with the double
       * formatter. A field still uses fmt_f32. */
      dv = (double)fv;
      fmt_f64(dv, tmp, sizeof(tmp));
      rc = buf_str(&b, tmp);
      break;
    }
    case TY_F64: {
      double dv;
      char tmp[64];
      memcpy(&dv, &ev->bits, sizeof(dv));
      fmt_f64(dv, tmp, sizeof(tmp));
      rc = buf_str(&b, tmp);
      break;
    }
    case TY_ENUM:
      rc = encode_text_enum(&b, d, ev->rt.type_id, (uint16_t)ev->bits);
      break;
    default:
      rc = -1;
      break;
    }
  } else if (ev->kind == EV_TEXT_SLICE) {
    rc = quote_text_capnp(
        &b, (const uint8_t *)(ev->slice_ptr ? ev->slice_ptr : ""),
        ev->slice_len, 0);
  } else if (ev->kind == EV_DATA_SLICE) {
    rc = quote_text_capnp(
        &b, (const uint8_t *)(ev->slice_ptr ? ev->slice_ptr : ""),
        ev->slice_len, 1);
  } else if (ev->kind == EV_PTR) {
    if (ev->rt.list_depth > 0) {
      rtype_t elem = ev->rt;
      elem.list_depth--;
      rc = encode_text_list(&b, d, &elem, &ev->ptr, pretty ? 1 : 0, TMODE_BARE,
                            0);
    } else if (ev->rt.which == TY_STRUCT) {
      dyn_struct_t *st = find_struct_id(d, ev->rt.type_id);
      if (!st)
        rc = -1;
      else
        rc = encode_text_struct(&b, d, st, &ev->rt.brand, &ev->ptr,
                                pretty ? 1 : 0, TMODE_BARE, 0);
    } else if (ev->rt.which == TY_ANY) {
      rc = buf_str(&b, "<opaque pointer>");
    } else if (ev->rt.which == TY_IFACE) {
      rc = buf_str(&b, "<external capability>");
    } else {
      rc = -1;
    }
  } else {
    rc = -1;
  }

  if (rc || !b.data) {
    free(b.data);
    return CAPNP_ERR_KIND;
  }
  *out = b.data;
  *len = b.n;
  return CAPNP_OK;
}

int capnp_dyn_eval_ex(capnp_dyn_t *d, const char *expr, int json,
                      int pretty, char **out, size_t *len) {
  ev_t ev;
  int rc;
  int prev_drop;
  if (!d || !expr || !out || !len)
    return CAPNP_ERR_ARG;
  *out = NULL;
  *len = 0;
  dyn_call_begin(d);
  dyn_set_err(d, "");
  prev_drop = drop_json_ann;
  if (json)
    drop_json_ann = 1;
  value_depth = dyn_max_depth;
  rc = resolve_eval_expr(d, expr, &ev);
  if (rc) {
    drop_json_ann = prev_drop;
    return rc;
  }
  rc = format_ev(d, &ev, json, pretty, out, len);
  free_ev(&ev);
  drop_json_ann = prev_drop;
  return rc;
}

int capnp_dyn_eval(capnp_dyn_t *d, const char *expr, char **out,
                   size_t *len) {
  return capnp_dyn_eval_ex(d, expr, 0, 1, out, len);
}

int capnp_dyn_eval_struct(capnp_dyn_t *d, const char *expr, uint8_t **out,
                          size_t *out_len) {
  ev_t ev;
  dyn_struct_t *st;
  capnp_builder_t b;
  capnp_bptr_t root;
  int rc;
  if (!d || !expr || !out || !out_len)
    return CAPNP_ERR_ARG;
  *out = NULL;
  *out_len = 0;
  dyn_call_begin(d);
  dyn_set_err(d, "");
  value_depth = dyn_max_depth;
  rc = resolve_eval_expr(d, expr, &ev);
  if (rc)
    return rc;
  if (ev.kind != EV_PTR || ev.rt.list_depth != 0 || ev.rt.which != TY_STRUCT) {
    dyn_set_err(d, CAPNP_DYN_EVAL_NOT_STRUCT);
    free_ev(&ev);
    return CAPNP_ERR_KIND;
  }
  st = find_struct_id(d, ev.rt.type_id);
  if (!st) {
    free_ev(&ev);
    return CAPNP_ERR_KIND;
  }
  capnp_builder_init(&b);
  if (capnp_builder_root(&b, &root)) {
    capnp_builder_free(&b);
    free_ev(&ev);
    return CAPNP_ERR_ALLOC;
  }
  if (ev.ptr.kind == CAPNP_PK_STRUCT) {
    /* setRoot copies the struct at the size it was built. The canonical
     * copier drops trailing zero words. */
    if (copy_ptr_full(&b, root.seg, root.word, &ev.ptr, 0)) {
      capnp_builder_free(&b);
      free_ev(&ev);
      return CAPNP_ERR_ALLOC;
    }
  } else {
    capnp_bptr_t body;
    if (capnp_builder_struct(&root, st->dwords, st->pwords, &body)) {
      capnp_builder_free(&b);
      free_ev(&ev);
      return CAPNP_ERR_ALLOC;
    }
  }
  free_ev(&ev);
  rc = capnp_builder_serialize(&b, out, out_len);
  capnp_builder_free(&b);
  return rc;
}
