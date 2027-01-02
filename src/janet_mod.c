/*
 * Janet native module "capnp": Cap'n message view + builder for embeds/packs.
 */
/* The jpm bundle defines CAPNP_JANET_BUILDING for every source. This file
 * calls the list readers and does not define them. */
#ifndef CAPNP_JANET_INLINE_READERS
#define CAPNP_JANET_INLINE_READERS
#endif
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_rpc.h>
#include <capnp-janet/capnp_transport.h>

#include <janet.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
  capnp_message_t msg;
  JanetBuffer *view_buf;
  size_t view_len;
  /* Byte offset of each segment from the buffer data, or SIZE_MAX when
   * that segment has no bytes. The offsets stay valid when the buffer
   * moves, so a later read does not use the old address. */
  size_t *seg_off;
} capnp_msg_wrap;

typedef struct {
  capnp_ptr_t ptr;
  Janet message_abs;
  /* The message when it aliases a Janet buffer, or NULL. make_ptr sets
   * it once, so a read of an owned message does no rebind work. */
  capnp_msg_wrap *view;
} capnp_ptr_wrap;

typedef struct {
  capnp_builder_t builder;
  int root_initialized;
} capnp_builder_wrap;

/* A stack builder lives only for the RPC callback that created it.
 * Heap builders leave this NULL. The epoch is heap memory so a check
 * after the callback returns is not a use of the builder itself. */
typedef struct {
  int live;
  int refs;
} builder_scope_t;

typedef struct {
  capnp_bptr_t body;
  uint16_t dwords;
  uint16_t pwords;
  Janet builder_abs;
  builder_scope_t *scope;
} capnp_builder_ptr_wrap;

typedef struct {
  capnp_bptr_t first;
  uint16_t elem_dwords;
  uint16_t elem_pwords;
  uint32_t count;
  Janet builder_abs;
  builder_scope_t *scope;
} capnp_builder_list_wrap;

static void scope_retain(builder_scope_t *s) {
  if (s)
    s->refs++;
}

static void scope_release(builder_scope_t *s) {
  if (!s)
    return;
  if (--s->refs <= 0)
    free(s);
}

static builder_scope_t *scope_open(void) {
  builder_scope_t *s = (builder_scope_t *)calloc(1, sizeof(*s));
  if (!s)
    janet_panic("capnp: out of memory");
  s->live = 1;
  s->refs = 1;
  return s;
}

static void scope_close(builder_scope_t *s) {
  if (!s)
    return;
  s->live = 0;
  scope_release(s);
}

static void require_live_scope(builder_scope_t *s) {
  if (s && !s->live)
    janet_panic("capnp/builder: value is no longer valid");
}

static int msg_gc(void *p, size_t len) {
  (void)len;
  capnp_msg_wrap *w = (capnp_msg_wrap *)p;
  free(w->seg_off);
  w->seg_off = NULL;
  capnp_message_free(&w->msg);
  w->view_buf = NULL;
  return 0;
}

static int msg_gcmark(void *p, size_t len) {
  (void)len;
  capnp_msg_wrap *w = (capnp_msg_wrap *)p;
  if (w->view_buf)
    janet_mark(janet_wrap_buffer(w->view_buf));
  return 0;
}

static int ptr_gcmark(void *p, size_t len) {
  (void)len;
  capnp_ptr_wrap *w = (capnp_ptr_wrap *)p;
  janet_mark(w->message_abs);
  return 0;
}

static int builder_gc(void *p, size_t len) {
  (void)len;
  capnp_builder_wrap *w = (capnp_builder_wrap *)p;
  capnp_builder_free(&w->builder);
  return 0;
}

#ifdef CAPNP_JANET_TEST_HOOKS
static int32_t builder_ptr_live;
#endif

static int builder_ptr_gc(void *p, size_t len) {
  (void)len;
  capnp_builder_ptr_wrap *w = (capnp_builder_ptr_wrap *)p;
#ifdef CAPNP_JANET_TEST_HOOKS
  builder_ptr_live--;
#endif
  scope_release(w->scope);
  w->scope = NULL;
  return 0;
}

static int builder_ptr_gcmark(void *p, size_t len) {
  (void)len;
  capnp_builder_ptr_wrap *w = (capnp_builder_ptr_wrap *)p;
  janet_mark(w->builder_abs);
  return 0;
}

static int builder_list_gc(void *p, size_t len) {
  (void)len;
  capnp_builder_list_wrap *w = (capnp_builder_list_wrap *)p;
  scope_release(w->scope);
  w->scope = NULL;
  return 0;
}

static int builder_list_gcmark(void *p, size_t len) {
  (void)len;
  capnp_builder_list_wrap *w = (capnp_builder_list_wrap *)p;
  janet_mark(w->builder_abs);
  return 0;
}

static void builder_tostring(void *p, JanetBuffer *buffer) {
  capnp_builder_wrap *w = (capnp_builder_wrap *)p;
  char tmp[64];
  snprintf(tmp, sizeof tmp, "arena %u segment%s",
           (unsigned)capnp_builder_nsegs(&w->builder),
           capnp_builder_nsegs(&w->builder) == 1 ? "" : "s");
  janet_buffer_push_cstring(buffer, tmp);
}

static void builder_ptr_tostring(void *p, JanetBuffer *buffer) {
  capnp_builder_ptr_wrap *w = (capnp_builder_ptr_wrap *)p;
  char tmp[64];
  snprintf(tmp, sizeof tmp, "struct %u data/%u pointer words",
           (unsigned)w->dwords, (unsigned)w->pwords);
  janet_buffer_push_cstring(buffer, tmp);
}

static void builder_list_tostring(void *p, JanetBuffer *buffer) {
  capnp_builder_list_wrap *w = (capnp_builder_list_wrap *)p;
  char tmp[48];
  snprintf(tmp, sizeof tmp, "struct-list %u", (unsigned)w->count);
  janet_buffer_push_cstring(buffer, tmp);
}

/* Protocol hooks, so a message and a pointer behave like built-in data
 * structures: (:root msg), (length people), (in people 0) and every
 * iteration form that rests on next. Defined below the CFUNs they
 * dispatch to. */
static int msg_get(void *p, Janet key, Janet *out);
static void msg_tostring(void *p, JanetBuffer *buffer);
static int ptr_get(void *p, Janet key, Janet *out);
static Janet ptr_next(void *p, Janet key);
static size_t ptr_length(void *p, size_t len);
static void ptr_tostring(void *p, JanetBuffer *buffer);

static const JanetAbstractType msg_type = {
    .name = "capnp/message",
    .gc = msg_gc,
    .gcmark = msg_gcmark,
    .get = msg_get,
    .tostring = msg_tostring,
};

static const JanetAbstractType ptr_type = {
    .name = "capnp/ptr",
    .gcmark = ptr_gcmark,
    .get = ptr_get,
    .tostring = ptr_tostring,
    .next = ptr_next,
    .length = ptr_length,
};

static const JanetAbstractType builder_type = {
    .name = "capnp/builder",
    .gc = builder_gc,
    .tostring = builder_tostring,
};

static const JanetAbstractType builder_ptr_type = {
    .name = "capnp/builder-ptr",
    .gc = builder_ptr_gc,
    .gcmark = builder_ptr_gcmark,
    .tostring = builder_ptr_tostring,
};

static const JanetAbstractType builder_list_type = {
    .name = "capnp/builder-list",
    .gc = builder_list_gc,
    .gcmark = builder_list_gcmark,
    .tostring = builder_list_tostring,
};

static const char *ptr_kind_name(const capnp_ptr_t *p) {
  switch (p->kind) {
  case CAPNP_PK_STRUCT:
    return "struct";
  case CAPNP_PK_LIST:
    return "list";
  case CAPNP_PK_CAP:
    return "cap";
  default:
    return "null";
  }
}

static Janet make_ptr(Janet msg_abs, const capnp_ptr_t *p) {
  capnp_ptr_wrap *w = janet_abstract(&ptr_type, sizeof(capnp_ptr_wrap));
  w->ptr = *p;
  w->message_abs = msg_abs;
  w->view = NULL;
  if (janet_checktype(msg_abs, JANET_ABSTRACT)) {
    capnp_msg_wrap *m = (capnp_msg_wrap *)janet_unwrap_abstract(msg_abs);
    if (janet_abstract_type(m) == &msg_type && m->view_buf)
      w->view = m;
  }
  return janet_wrap_abstract(w);
}

/* An aliased Janet buffer can move when it grows. Segment pointers
 * address that buffer, so each read writes them from the stored offsets.
 * The framed bytes are unchanged. */
static void rebind_view(capnp_msg_wrap *w) {
  const uint8_t *now;
  uint32_t i;
  if (!w->view_buf)
    return;
  if ((size_t)w->view_buf->count < w->view_len ||
      (w->view_len > 0 && !w->view_buf->data))
    janet_panic("capnp/message-view-buffer: buffer no longer holds the message");
  now = w->view_buf->data;
  if (!w->seg_off)
    return;
  for (i = 0; i < w->msg.nsegs; i++) {
    if (w->seg_off[i] == SIZE_MAX)
      continue;
    if (!now || w->seg_off[i] > w->view_len)
      janet_panic("capnp/message-view-buffer: buffer no longer holds the message");
    w->msg.segs[i].data = now + w->seg_off[i];
  }
}

static capnp_msg_wrap *get_msg(Janet *argv, int32_t n) {
  capnp_msg_wrap *w = (capnp_msg_wrap *)janet_getabstract(argv, n, &msg_type);
  rebind_view(w);
  return w;
}

static capnp_ptr_wrap *get_ptr(Janet *argv, int32_t n) {
  capnp_ptr_wrap *w = (capnp_ptr_wrap *)janet_getabstract(argv, n, &ptr_type);
  if (w->view)
    rebind_view(w->view);
  return w;
}

static capnp_builder_wrap *get_builder(Janet *argv, int32_t n) {
  return (capnp_builder_wrap *)janet_getabstract(argv, n, &builder_type);
}

static capnp_builder_ptr_wrap *get_builder_ptr(Janet *argv, int32_t n) {
  capnp_builder_ptr_wrap *w = (capnp_builder_ptr_wrap *)janet_getabstract(
      argv, n, &builder_ptr_type);
  require_live_scope(w->scope);
  return w;
}

static capnp_builder_list_wrap *get_builder_list(Janet *argv, int32_t n) {
  capnp_builder_list_wrap *w = (capnp_builder_list_wrap *)janet_getabstract(
      argv, n, &builder_list_type);
  require_live_scope(w->scope);
  return w;
}

static Janet make_builder_ptr(Janet builder_abs, const capnp_bptr_t *body,
                              uint16_t dwords, uint16_t pwords,
                              builder_scope_t *scope) {
  capnp_builder_ptr_wrap *w =
      janet_abstract(&builder_ptr_type, sizeof(capnp_builder_ptr_wrap));
#ifdef CAPNP_JANET_TEST_HOOKS
  builder_ptr_live++;
#endif
  w->body = *body;
  w->dwords = dwords;
  w->pwords = pwords;
  w->builder_abs = builder_abs;
  w->scope = scope;
  scope_retain(scope);
  return janet_wrap_abstract(w);
}

/* janet_abstract can panic. Close the scope before that panic leaves
 * this frame, and restore the try before the caller runs user code so
 * a later pcall still has its fiber. */
static Janet make_scoped_ptr(const capnp_bptr_t *body, uint16_t dwords,
                             uint16_t pwords, builder_scope_t **out_scope) {
  builder_scope_t *volatile scope = scope_open();
  JanetTryState ts;
  JanetSignal sig = janet_try(&ts);
  Janet ptr;
  *out_scope = NULL;
  if (sig) {
    janet_restore(&ts);
    scope_close(scope);
    janet_signalv(sig, ts.payload);
  }
  ptr = make_builder_ptr(janet_wrap_nil(), body, dwords, pwords, scope);
  janet_restore(&ts);
  *out_scope = scope;
  return ptr;
}

static Janet make_builder_list(Janet builder_abs, const capnp_bptr_t *first,
                               uint32_t count, uint16_t elem_dwords,
                               uint16_t elem_pwords, builder_scope_t *scope) {
  capnp_builder_list_wrap *w =
      janet_abstract(&builder_list_type, sizeof(capnp_builder_list_wrap));
  w->first = *first;
  w->count = count;
  w->elem_dwords = elem_dwords;
  w->elem_pwords = elem_pwords;
  w->builder_abs = builder_abs;
  w->scope = scope;
  scope_retain(scope);
  return janet_wrap_abstract(w);
}

static Janet cfun_message_from_buffer(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 1);
  JanetBuffer *buf = janet_getbuffer(argv, 0);
  capnp_msg_wrap *w = janet_abstract(&msg_type, sizeof(capnp_msg_wrap));
  memset(w, 0, sizeof(*w));
  if (capnp_message_from_flat(&w->msg, buf->data, (size_t)buf->count) !=
      CAPNP_OK)
    janet_panicf("capnp/message-from-buffer: framing error");
  w->view_buf = NULL;
  return janet_wrap_abstract(w);
}

static Janet cfun_message_view_buffer(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 1);
  JanetBuffer *buf = janet_getbuffer(argv, 0);
  capnp_msg_wrap *w = janet_abstract(&msg_type, sizeof(capnp_msg_wrap));
  memset(w, 0, sizeof(*w));
  if (capnp_message_view_flat(&w->msg, buf->data, (size_t)buf->count) !=
      CAPNP_OK)
    janet_panicf("capnp/message-view-buffer: framing error");
  w->view_buf = buf;
  w->view_len = (size_t)buf->count;
  w->seg_off = NULL;
  if (w->msg.nsegs > 0) {
    uint32_t i;
    const uint8_t *base = buf->data;
    w->seg_off = (size_t *)malloc((size_t)w->msg.nsegs * sizeof(size_t));
    if (!w->seg_off)
      janet_panic("capnp/message-view-buffer: out of memory");
    for (i = 0; i < w->msg.nsegs; i++) {
      const uint8_t *at = w->msg.segs[i].data;
      if (!at) {
        w->seg_off[i] = SIZE_MAX;
        continue;
      }
      if (!base || at < base || (size_t)(at - base) > w->view_len)
        janet_panic("capnp/message-view-buffer: segment is outside the buffer");
      w->seg_off[i] = (size_t)(at - base);
    }
  }
  return janet_wrap_abstract(w);
}

static Janet cfun_root(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 1);
  Janet msg_j = argv[0];
  capnp_msg_wrap *w = get_msg(argv, 0);
  capnp_ptr_t root;
  if (capnp_root(&w->msg, &root) != CAPNP_OK)
    janet_panicf("capnp/root: error");
  return make_ptr(msg_j, &root);
}

static Janet cfun_kind(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 1);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  return janet_ckeywordv(ptr_kind_name(&p->ptr));
}

static Janet cfun_getp(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  int32_t idx = janet_getinteger(argv, 1);
  if (idx < 0 || idx > UINT16_MAX)
    janet_panic("capnp/getp: pointer index out of range");
  capnp_ptr_t out;
  if (capnp_getp(&p->ptr, (uint16_t)idx, &out) != CAPNP_OK)
    janet_panicf("capnp/getp: error");
  return make_ptr(p->message_abs, &out);
}

/* janet_getinteger with the common case inline. Any other value takes
 * janet_getinteger, so the panic is unchanged. */
static inline int32_t arg_int(const Janet *argv, int32_t n) {
  if (janet_checktype(argv[n], JANET_NUMBER)) {
    double d = janet_unwrap_number(argv[n]);
    if (d >= INT32_MIN && d <= INT32_MAX && d == (double)(int32_t)d)
      return (int32_t)d;
  }
  return janet_getinteger(argv, n);
}

/* janet_getuinteger with the common case inline, as arg_int. */
static inline uint32_t arg_uint(const Janet *argv, int32_t n) {
  if (janet_checktype(argv[n], JANET_NUMBER)) {
    double d = janet_unwrap_number(argv[n]);
    if (d >= 0 && d <= UINT32_MAX && d == (double)(uint32_t)d)
      return (uint32_t)d;
  }
  return janet_getuinteger(argv, n);
}

/* An integer default for a field narrower than 32 bits. */
static int32_t get_narrow_default(const Janet *argv, int32_t n, int32_t lo,
                                  int32_t hi, const char *where) {
  if (!janet_checktype(argv[n], JANET_NUMBER))
    return janet_getinteger(argv, n);
  if (!janet_checkint(argv[n]) || janet_unwrap_integer(argv[n]) < lo ||
      janet_unwrap_integer(argv[n]) > hi)
    janet_panicf("%s: default out of range, got %v", where, argv[n]);
  return janet_unwrap_integer(argv[n]);
}

/* Field readers shared by the struct getters and the struct-list field
 * getters. argv[n] is the offset and argv[n + 1] the optional default. */
static Janet field_get_u8(const capnp_ptr_t *s, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  int32_t off = arg_int(argv, n);
  uint8_t dflt =
      argc > n + 1 ? (uint8_t)get_narrow_default(argv, n + 1, 0, UINT8_MAX,
                                                 where)
                   : 0;
  uint8_t raw = capnp_get_u8(s, (uint32_t)off, 0);
  return janet_wrap_number((double)(raw ^ dflt));
}

static Janet field_get_i8(const capnp_ptr_t *s, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  int32_t off = arg_int(argv, n);
  int8_t dflt =
      argc > n + 1 ? (int8_t)get_narrow_default(argv, n + 1, INT8_MIN,
                                                INT8_MAX, where)
                   : 0;
  uint8_t raw = capnp_get_u8(s, (uint32_t)off, 0);
  return janet_wrap_number((double)(int8_t)(raw ^ (uint8_t)dflt));
}

static Janet field_get_u16(const capnp_ptr_t *s, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  int32_t off = arg_int(argv, n);
  uint16_t dflt =
      argc > n + 1 ? (uint16_t)get_narrow_default(argv, n + 1, 0, UINT16_MAX,
                                                  where)
                   : 0;
  uint16_t raw = capnp_get_u16(s, (uint32_t)off, 0);
  return janet_wrap_number((double)(raw ^ dflt));
}

static Janet field_get_i16(const capnp_ptr_t *s, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  int32_t off = arg_int(argv, n);
  int16_t dflt =
      argc > n + 1 ? (int16_t)get_narrow_default(argv, n + 1, INT16_MIN,
                                                 INT16_MAX, where)
                   : 0;
  uint16_t raw = capnp_get_u16(s, (uint32_t)off, 0);
  return janet_wrap_number((double)(int16_t)(raw ^ (uint16_t)dflt));
}

static Janet field_get_u32(const capnp_ptr_t *s, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  (void)where;
  int32_t off = arg_int(argv, n);
  uint32_t dflt = argc > n + 1 ? janet_getuinteger(argv, n + 1) : 0;
  uint32_t raw = capnp_get_u32(s, (uint32_t)off, 0);
  return janet_wrap_number((double)(raw ^ dflt));
}

static Janet field_get_i32(const capnp_ptr_t *s, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  (void)where;
  int32_t off = arg_int(argv, n);
  int32_t dflt = argc > n + 1 ? janet_getinteger(argv, n + 1) : 0;
  uint32_t raw = capnp_get_u32(s, (uint32_t)off, 0);
  return janet_wrap_number((double)(int32_t)(raw ^ (uint32_t)dflt));
}

static Janet wrap_u64_lossless(uint64_t value) {
  if (value <= (uint64_t)JANET_INTMAX_INT64)
    return janet_wrap_number((double)value);
  return janet_wrap_u64(value);
}

static Janet wrap_i64_lossless(int64_t value) {
  if (value >= JANET_INTMIN_INT64 && value <= JANET_INTMAX_INT64)
    return janet_wrap_number((double)value);
  return janet_wrap_s64(value);
}

static Janet field_get_u64(const capnp_ptr_t *s, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  (void)where;
  int32_t off = arg_int(argv, n);
  uint64_t dflt = argc > n + 1 ? janet_getuinteger64(argv, n + 1) : 0;
  uint64_t raw = capnp_get_u64(s, (uint32_t)off, 0);
  return wrap_u64_lossless(raw ^ dflt);
}

static Janet field_get_i64(const capnp_ptr_t *s, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  (void)where;
  int32_t off = arg_int(argv, n);
  int64_t dflt = argc > n + 1 ? janet_getinteger64(argv, n + 1) : 0;
  uint64_t bits = capnp_get_u64(s, (uint32_t)off, 0) ^ (uint64_t)dflt;
  int64_t value;
  memcpy(&value, &bits, sizeof(value));
  return wrap_i64_lossless(value);
}

static Janet field_get_f32(const capnp_ptr_t *s, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  (void)where;
  int32_t off = arg_int(argv, n);
  float dflt = argc > n + 1 ? (float)janet_getnumber(argv, n + 1) : 0.0f;
  uint32_t dflt_bits;
  uint32_t bits;
  float value;
  memcpy(&dflt_bits, &dflt, sizeof(dflt_bits));
  bits = capnp_get_u32(s, (uint32_t)off, 0) ^ dflt_bits;
  memcpy(&value, &bits, sizeof(value));
  return janet_wrap_number_safe((double)value);
}

static Janet field_get_f64(const capnp_ptr_t *s, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  (void)where;
  int32_t off = arg_int(argv, n);
  double dflt = argc > n + 1 ? janet_getnumber(argv, n + 1) : 0.0;
  uint64_t dflt_bits;
  uint64_t bits;
  double value;
  memcpy(&dflt_bits, &dflt, sizeof(dflt_bits));
  bits = capnp_get_u64(s, (uint32_t)off, 0) ^ dflt_bits;
  memcpy(&value, &bits, sizeof(value));
  return janet_wrap_number_safe(value);
}

static Janet field_get_bool(const capnp_ptr_t *s, int32_t argc,
                            const Janet *argv, int32_t n, const char *where) {
  (void)where;
  int32_t bit = arg_int(argv, n);
  int dflt = argc > n + 1 ? janet_getboolean(argv, n + 1) : 0;
  return janet_wrap_boolean(capnp_get_bool(s, (uint32_t)bit, 0) != dflt);
}

/* Element `index` of a list as a struct, with the checks and messages
 * of capnp/list-getp. The element lives on the caller's stack. */
static void list_field_elem(int32_t argc, Janet *argv, const char *where,
                            capnp_ptr_t *elem) {
  capnp_ptr_wrap *list;
  int32_t idx;
  janet_arity(argc, 3, 4);
  if (janet_checktype(argv[0], JANET_ABSTRACT) &&
      janet_abstract_type(janet_unwrap_abstract(argv[0])) == &ptr_type) {
    list = (capnp_ptr_wrap *)janet_unwrap_abstract(argv[0]);
    if (list->view)
      rebind_view(list->view);
  } else {
    list = get_ptr(argv, 0);
  }
  idx = arg_int(argv, 1);
  if (idx < 0)
    janet_panicf("%s: negative", where);
  if (capnp_list_getp(&list->ptr, (uint32_t)idx, elem) != CAPNP_OK)
    janet_panicf("%s: error", where);
}

#define DEFINE_FIELD_GETTER(name)                                              \
  static Janet cfun_get_##name(int32_t argc, Janet *argv) {                    \
    capnp_ptr_wrap *p;                                                         \
    janet_arity(argc, 2, 3);                                                   \
    p = get_ptr(argv, 0);                                                      \
    return field_get_##name(&p->ptr, argc, argv, 1, "capnp/get-" #name);       \
  }                                                                            \
  static Janet cfun_list_get_field_##name(int32_t argc, Janet *argv) {         \
    capnp_ptr_t elem;                                                          \
    list_field_elem(argc, argv, "capnp/list-get-field-" #name, &elem);         \
    return field_get_##name(&elem, argc, argv, 2,                              \
                            "capnp/list-get-field-" #name);                    \
  }

DEFINE_FIELD_GETTER(u8)
DEFINE_FIELD_GETTER(i8)
DEFINE_FIELD_GETTER(u16)
DEFINE_FIELD_GETTER(i16)
DEFINE_FIELD_GETTER(u32)
DEFINE_FIELD_GETTER(i32)
DEFINE_FIELD_GETTER(u64)
DEFINE_FIELD_GETTER(i64)
DEFINE_FIELD_GETTER(f32)
DEFINE_FIELD_GETTER(f64)
DEFINE_FIELD_GETTER(bool)

#undef DEFINE_FIELD_GETTER

static Janet cfun_get_text(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  int32_t idx = janet_getinteger(argv, 1);
  const char *s = NULL;
  size_t n = 0;
  if (idx < 0 || idx > UINT16_MAX)
    janet_panic("capnp/get-text: pointer index out of range");
  if (capnp_get_text(&p->ptr, (uint16_t)idx, &s, &n) != CAPNP_OK)
    janet_panicf("capnp/get-text: error");
  if (n > INT32_MAX)
    janet_panic("capnp/get-text: value exceeds Janet's string limit");
  return janet_stringv((const uint8_t *)s, (int32_t)n);
}

static Janet cfun_get_data(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  int32_t idx = janet_getinteger(argv, 1);
  const uint8_t *data = NULL;
  size_t len = 0;
  if (idx < 0 || idx > UINT16_MAX)
    janet_panic("capnp/get-data: pointer index out of range");
  if (capnp_get_data(&p->ptr, (uint16_t)idx, &data, &len) != CAPNP_OK)
    janet_panicf("capnp/get-data: error");
  if (len > INT32_MAX)
    janet_panic("capnp/get-data: value exceeds Janet's string limit");
  return janet_stringv(data, (int32_t)len);
}

/* Borrowed text or data. The bytes belong to the message. Marking the
 * message keeps them live for as long as the view is reachable.
 * An aliased Janet buffer can move when it grows, so that case stores
 * an offset and reads the buffer's current data pointer. An owned
 * message has no buffer, and its pointer addresses the malloc copy.
 * get-text and get-data still return an owned string. */
typedef struct {
  const uint8_t *data;
  size_t len;
  size_t offset;
  /* Snapshot when the pointer is not borrowed. An aliased pointer is
   * borrowed only at byte 0 of the buffer, and only when the next byte
   * is inside that buffer and is 0. An owned pointer of 1 or more
   * bytes is borrowed when the next byte is inside the message and
   * is 0. A view of 0 bytes returns a static empty string. buffer/push,
   * buffer/push-string, buffer/push-at, and buffer/blit retarget a
   * bytes view only when the pointer is byte 0 of the destination.
   * buffer/format reads the bytes callback with strlen, so the
   * allocation is 1 byte longer than the payload and that byte is 0.
   * snap_cap is the payload size. */
  uint8_t *snap;
  size_t snap_cap;
  JanetBuffer *buf;
  Janet message_abs;
} capnp_bytes_view;

static JanetBuffer *message_alias_buf(Janet message_abs) {
  capnp_msg_wrap *msg;
  if (!janet_checktype(message_abs, JANET_ABSTRACT))
    return NULL;
  msg = (capnp_msg_wrap *)janet_unwrap_abstract(message_abs);
  if (janet_abstract_type(msg) != &msg_type || !msg->view_buf)
    return NULL;
  return msg->view_buf;
}

static const uint8_t *bytes_view_ptr(capnp_bytes_view *w) {
  size_t cap;
  if (!w->buf)
    return w->data;
  cap = w->buf->capacity > 0 ? (size_t)w->buf->capacity : 0;
  if (!w->buf->data || w->offset > cap || w->len > cap - w->offset)
    janet_panic("capnp/bytes-view: buffer no longer holds the view");
  return w->buf->data + w->offset;
}

static int bytes_view_gc(void *p, size_t len) {
  capnp_bytes_view *w = (capnp_bytes_view *)p;
  (void)len;
  free(w->snap);
  w->snap = NULL;
  w->snap_cap = 0;
  return 0;
}

static int bytes_view_gcmark(void *p, size_t len) {
  capnp_bytes_view *w = (capnp_bytes_view *)p;
  (void)len;
  janet_mark(w->message_abs);
  if (w->buf)
    janet_mark(janet_wrap_buffer(w->buf));
  return 0;
}

static size_t bytes_view_length(void *p, size_t len) {
  (void)len;
  return ((capnp_bytes_view *)p)->len;
}

static int bytes_view_get(void *p, Janet key, Janet *out) {
  capnp_bytes_view *w = (capnp_bytes_view *)p;
  int32_t i;
  if (!janet_checktype(key, JANET_NUMBER) || !janet_checkint(key))
    return 0;
  i = janet_unwrap_integer(key);
  if (i < 0 || (size_t)i >= w->len)
    return 0;
  *out = janet_wrap_integer(bytes_view_ptr(w)[i]);
  return 1;
}

static Janet bytes_view_call(void *p, int32_t argc, Janet *argv) {
  Janet out;
  janet_fixarity(argc, 1);
  if (!bytes_view_get(p, argv[0], &out))
    return janet_wrap_nil();
  return out;
}

static int bytes_view_compare(void *lhs, void *rhs) {
  capnp_bytes_view *a = (capnp_bytes_view *)lhs;
  capnp_bytes_view *b = (capnp_bytes_view *)rhs;
  size_t n = a->len < b->len ? a->len : b->len;
  int cmp = 0;
  if (n > 0)
    cmp = memcmp(bytes_view_ptr(a), bytes_view_ptr(b), n);
  if (cmp != 0)
    return cmp;
  if (a->len < b->len)
    return -1;
  if (a->len > b->len)
    return 1;
  return 0;
}

static int32_t bytes_view_hash(void *p, size_t len) {
  capnp_bytes_view *v = (capnp_bytes_view *)p;
  const uint8_t *s = bytes_view_ptr(v);
  const uint8_t *end = s + v->len;
  uint32_t hash = 5381;
  (void)len;
  while (s < end)
    hash = (hash << 5) + hash + *s++;
  hash ^= (uint32_t)v->len;
  return (int32_t)hash;
}

static Janet bytes_view_next(void *p, Janet key) {
  capnp_bytes_view *v = (capnp_bytes_view *)p;
  int32_t i = 0;
  if (!janet_checktype(key, JANET_NIL)) {
    if (!janet_checkint(key))
      return janet_wrap_nil();
    i = janet_unwrap_integer(key);
    if (i < 0 || i == INT32_MAX)
      return janet_wrap_nil();
    i++;
  }
  if ((size_t)i >= v->len)
    return janet_wrap_nil();
  return janet_wrap_integer(i);
}

/* True when src[len] is inside [base, base + n) and is 0. strlen then
 * stops on that byte instead of reading the next allocation. */
static int terminator_inside(const uint8_t *src, size_t len,
                             const uint8_t *base, size_t n) {
  size_t off;
  if (!src || !base || !n || (uintptr_t)src < (uintptr_t)base)
    return 0;
  off = (size_t)((uintptr_t)src - (uintptr_t)base);
  if (off > n || len > n - off || n - off == len)
    return 0;
  return src[len] == 0;
}

static int borrow_terminated(capnp_bytes_view *w, const uint8_t *src) {
  capnp_msg_wrap *msg;
  size_t cap;
  /* Janet 1.40.1 retargets a bytes view only when the pointer is byte 0
   * of the destination. buffer/push, buffer/push-string, buffer/push-at,
   * and buffer/blit do that. An aliased pointer is copied unless it is
   * byte 0 and the next byte is inside the buffer and is 0. An owned
   * pointer of 1 or more bytes is copied unless the next byte is
   * inside the message and is 0. */
  if (w->buf) {
    if (src != w->buf->data)
      return 0;
    cap = w->buf->capacity > 0 ? (size_t)w->buf->capacity : 0;
    return terminator_inside(src, w->len, w->buf->data, cap);
  }
  if (!janet_checktype(w->message_abs, JANET_ABSTRACT))
    return 0;
  msg = (capnp_msg_wrap *)janet_unwrap_abstract(w->message_abs);
  if (janet_abstract_type(msg) != &msg_type || !msg->msg.owned)
    return 0;
  return terminator_inside(src, w->len, msg->msg.owned, msg->msg.owned_len);
}

static JanetByteView bytes_view_bytes(void *p, size_t len) {
  capnp_bytes_view *w = (capnp_bytes_view *)p;
  JanetByteView view;
  const uint8_t *src;
  (void)len;
  if (w->len > INT32_MAX)
    janet_panic("capnp/bytes-view: value exceeds Janet's string limit");
  view.len = (int32_t)w->len;
  if (w->len == 0) {
    view.bytes = (const uint8_t *)"";
    return view;
  }
  src = bytes_view_ptr(w);
  if (borrow_terminated(w, src)) {
    view.bytes = src;
    return view;
  }
  if (w->len > w->snap_cap) {
    uint8_t *grown = (uint8_t *)realloc(w->snap, w->len + 1);
    if (!grown)
      janet_panic("capnp/bytes-view: out of memory");
    w->snap = grown;
    w->snap_cap = w->len;
  }
  memcpy(w->snap, src, w->len);
  w->snap[w->len] = 0;
  view.bytes = w->snap;
  return view;
}

static const JanetAbstractType bytes_view_type = {
    .name = "capnp/bytes-view",
    .gc = bytes_view_gc,
    .gcmark = bytes_view_gcmark,
    .get = bytes_view_get,
    .compare = bytes_view_compare,
    .hash = bytes_view_hash,
    .next = bytes_view_next,
    .length = bytes_view_length,
    .call = bytes_view_call,
    .bytes = bytes_view_bytes,
};

static Janet make_bytes_view(Janet message_abs, const uint8_t *data,
                             size_t len) {
  capnp_bytes_view *w = janet_abstract(&bytes_view_type, sizeof(*w));
  JanetBuffer *buf;
  const uint8_t *base;
  size_t cap;
  size_t off;
  w->data = data ? data : (const uint8_t *)"";
  w->len = len;
  w->offset = 0;
  w->snap = NULL;
  w->snap_cap = 0;
  w->buf = NULL;
  w->message_abs = message_abs;
  buf = data ? message_alias_buf(message_abs) : NULL;
  base = buf ? buf->data : NULL;
  cap = buf && buf->capacity > 0 ? (size_t)buf->capacity : 0;
  if (base) {
    uintptr_t at = (uintptr_t)data;
    uintptr_t start = (uintptr_t)base;
    if (at >= start && (size_t)(at - start) <= cap) {
      off = (size_t)(at - start);
      if (len <= cap - off) {
        w->buf = buf;
        w->offset = off;
        w->data = NULL;
      }
    }
  }
  return janet_wrap_abstract(w);
}

static Janet cfun_text_view(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  int32_t idx = janet_getinteger(argv, 1);
  const char *s = NULL;
  size_t n = 0;
  if (idx < 0 || idx > UINT16_MAX)
    janet_panic("capnp/text-view: pointer index out of range");
  if (capnp_get_text(&p->ptr, (uint16_t)idx, &s, &n) != CAPNP_OK)
    janet_panic("capnp/text-view: error");
  return make_bytes_view(p->message_abs, (const uint8_t *)s, n);
}

static Janet cfun_data_view(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  int32_t idx = janet_getinteger(argv, 1);
  const uint8_t *data = NULL;
  size_t len = 0;
  if (idx < 0 || idx > UINT16_MAX)
    janet_panic("capnp/data-view: pointer index out of range");
  if (capnp_get_data(&p->ptr, (uint16_t)idx, &data, &len) != CAPNP_OK)
    janet_panic("capnp/data-view: error");
  return make_bytes_view(p->message_abs, data, len);
}

static Janet cfun_list_len(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 1);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  return janet_wrap_number((double)capnp_list_len(&p->ptr));
}

static Janet cfun_list_getp(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  int32_t idx = janet_getinteger(argv, 1);
  if (idx < 0)
    janet_panic("capnp/list-getp: negative");
  capnp_ptr_t out;
  if (capnp_list_getp(&p->ptr, (uint32_t)idx, &out) != CAPNP_OK)
    janet_panicf("capnp/list-getp: error");
  return make_ptr(p->message_abs, &out);
}

static Janet cfun_list_get_text(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  int32_t idx = janet_getinteger(argv, 1);
  if (idx < 0)
    janet_panic("capnp/list-get-text: negative");
  const char *s = NULL;
  size_t n = 0;
  if (capnp_list_get_text(&p->ptr, (uint32_t)idx, &s, &n) != CAPNP_OK)
    janet_panicf("capnp/list-get-text: error");
  if (n > INT32_MAX)
    janet_panic("capnp/list-get-text: value exceeds Janet's string limit");
  return janet_stringv((const uint8_t *)s, (int32_t)n);
}

static Janet cfun_list_text_view(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_ptr_wrap *p = get_ptr(argv, 0);
  int32_t idx = janet_getinteger(argv, 1);
  const char *s = NULL;
  size_t n = 0;
  if (idx < 0)
    janet_panic("capnp/list-text-view: negative");
  if (capnp_list_get_text(&p->ptr, (uint32_t)idx, &s, &n) != CAPNP_OK)
    janet_panicf("capnp/list-text-view: error");
  return make_bytes_view(p->message_abs, (const uint8_t *)s, n);
}

static uint16_t get_word_count(const Janet *argv, int32_t n,
                               const char *where) {
  int32_t value = janet_getinteger(argv, n);
  if (value < 0 || value > UINT16_MAX)
    janet_panicf("%s: word count out of range", where);
  return (uint16_t)value;
}

static uint16_t get_u16_arg(const Janet *argv, int32_t n, const char *where,
                            const char *what) {
  if (!janet_checkuint16(argv[n]))
    janet_panicf("%s: %s out of range, got %v", where, what, argv[n]);
  return (uint16_t)janet_unwrap_number(argv[n]);
}

static uint32_t get_u32_arg(const Janet *argv, int32_t n, const char *where,
                            const char *what) {
  if (!janet_checkuint(argv[n]))
    janet_panicf("%s: %s out of range, got %v", where, what, argv[n]);
  return (uint32_t)janet_unwrap_number(argv[n]);
}

static void require_data_range(const capnp_builder_ptr_wrap *p,
                               uint32_t byte_offset, size_t width,
                               const char *where) {
  size_t data_bytes = (size_t)p->dwords * CAPNP_WORD_BYTES;
  if ((size_t)byte_offset > data_bytes || width > data_bytes - byte_offset)
    janet_panicf("%s: data offset exceeds the struct section", where);
}

static void require_bool_range(const capnp_builder_ptr_wrap *p,
                               uint32_t bit_offset, const char *where) {
  size_t data_bits = (size_t)p->dwords * CAPNP_WORD_BYTES * 8;
  if ((size_t)bit_offset >= data_bits)
    janet_panicf("%s: bit offset exceeds the struct section", where);
}

static uint16_t get_pointer_index(const capnp_builder_ptr_wrap *p,
                                  const Janet *argv, int32_t n,
                                  const char *where) {
  int32_t index = janet_getinteger(argv, n);
  if (index < 0 || index >= p->pwords)
    janet_panicf("%s: pointer index exceeds the struct section", where);
  return (uint16_t)index;
}

static void check_builder_result(int rc, const char *where) {
  if (rc != CAPNP_OK)
    janet_panicf("%s: builder error %d", where, rc);
}

static Janet cfun_new_builder(int32_t argc, Janet *argv) {
  janet_arity(argc, 0, 1);
  capnp_builder_wrap *w =
      janet_abstract(&builder_type, sizeof(capnp_builder_wrap));
  memset(w, 0, sizeof(*w));
  if (argc == 0) {
    capnp_builder_init(&w->builder);
  } else {
    size_t first_words = janet_getsize(argv, 0);
    if (first_words == 0 || first_words > CAPNP_BUILDER_MAX_SEGMENT_WORDS)
      janet_panic("capnp/new-builder: segment word count out of range");
    capnp_builder_init_sized(&w->builder, first_words);
  }
  if (capnp_builder_nsegs(&w->builder) == 0)
    janet_panic("capnp/new-builder: arena allocation failed");
  return janet_wrap_abstract(w);
}

static Janet cfun_init_root(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 3);
  capnp_builder_wrap *w = get_builder(argv, 0);
  uint16_t dwords = get_word_count(argv, 1, "capnp/init-root");
  uint16_t pwords = get_word_count(argv, 2, "capnp/init-root");
  capnp_bptr_t root;
  capnp_bptr_t body;
  if (w->root_initialized)
    janet_panic("capnp/init-root: root is already initialized");
  check_builder_result(capnp_builder_root(&w->builder, &root),
                       "capnp/init-root");
  w->root_initialized = 1;
  check_builder_result(capnp_builder_struct(&root, dwords, pwords, &body),
                       "capnp/init-root");
  return make_builder_ptr(argv[0], &body, dwords, pwords, NULL);
}

static Janet cfun_init_struct(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 4);
  capnp_builder_ptr_wrap *parent = get_builder_ptr(argv, 0);
  uint16_t index =
      get_pointer_index(parent, argv, 1, "capnp/init-struct");
  uint16_t dwords = get_word_count(argv, 2, "capnp/init-struct");
  uint16_t pwords = get_word_count(argv, 3, "capnp/init-struct");
  capnp_bptr_t slot;
  capnp_bptr_t body;
  check_builder_result(
      capnp_builder_slot(&parent->body, parent->dwords, index, &slot),
      "capnp/init-struct");
  check_builder_result(capnp_builder_struct(&slot, dwords, pwords, &body),
                       "capnp/init-struct");
  return make_builder_ptr(parent->builder_abs, &body, dwords, pwords,
                          parent->scope);
}

static Janet cfun_alloc_struct(int32_t argc, Janet *argv) {
  capnp_builder_ptr_wrap *slot = get_builder_ptr(argv, 0);
  uint16_t dwords = get_word_count(argv, 1, "capnp/alloc-struct");
  uint16_t pwords = get_word_count(argv, 2, "capnp/alloc-struct");
  capnp_bptr_t body;
  janet_fixarity(argc, 3);
  if (capnp_builder_struct(&slot->body, dwords, pwords, &body))
    janet_panic("capnp/alloc-struct: allocation failed");
  return make_builder_ptr(slot->builder_abs, &body, dwords, pwords, slot->scope);
}

static Janet cfun_init_struct_list(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 5);
  capnp_builder_ptr_wrap *parent = get_builder_ptr(argv, 0);
  uint16_t index =
      get_pointer_index(parent, argv, 1, "capnp/init-struct-list");
  uint32_t count = janet_getuinteger(argv, 2);
  uint16_t dwords = get_word_count(argv, 3, "capnp/init-struct-list");
  uint16_t pwords = get_word_count(argv, 4, "capnp/init-struct-list");
  capnp_bptr_t first;
  check_builder_result(capnp_builder_set_list_struct(
                           &parent->body, parent->dwords, index, count, dwords,
                           pwords, &first),
                       "capnp/init-struct-list");
  return make_builder_list(parent->builder_abs, &first, count, dwords, pwords,
                           parent->scope);
}

static Janet cfun_init_ptr_list(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 3);
  capnp_builder_ptr_wrap *parent = get_builder_ptr(argv, 0);
  uint16_t index = get_pointer_index(parent, argv, 1, "capnp/init-ptr-list");
  uint32_t count = janet_getuinteger(argv, 2);
  capnp_bptr_t first;
  check_builder_result(capnp_builder_init_ptr_list(&parent->body, parent->dwords,
                                                   index, count, &first),
                       "capnp/init-ptr-list");
  return make_builder_list(parent->builder_abs, &first, count, 0, 1,
                           parent->scope);
}

static Janet cfun_struct_list_at(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_builder_list_wrap *list = get_builder_list(argv, 0);
  uint32_t index = janet_getuinteger(argv, 1);
  size_t step = (size_t)list->elem_dwords + list->elem_pwords;
  capnp_bptr_t body;
  if (index >= list->count)
    janet_panic("capnp/struct-list-at: index out of range");
  body = capnp_bptr_add(list->first, (size_t)index * step);
  return make_builder_ptr(list->builder_abs, &body, list->elem_dwords,
                          list->elem_pwords, list->scope);
}

static uint8_t get_u8_arg(const Janet *argv, int32_t n, const char *where) {
  int32_t value = janet_getinteger(argv, n);
  if (value < 0 || value > UINT8_MAX)
    janet_panicf("%s: UInt8 value out of range", where);
  return (uint8_t)value;
}

static int8_t get_i8_arg(const Janet *argv, int32_t n, const char *where) {
  int32_t value = janet_getinteger(argv, n);
  if (value < INT8_MIN || value > INT8_MAX)
    janet_panicf("%s: Int8 value out of range", where);
  return (int8_t)value;
}

/* Field writers shared by the struct setters and the struct-list field
 * setters. argv[n] is the offset, argv[n + 1] the value and argv[n + 2]
 * the optional default. */
static void field_set_u8(const capnp_builder_ptr_wrap *p, int32_t argc,
                         const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  uint8_t value = get_u8_arg(argv, n + 1, where);
  uint8_t dflt = argc > n + 2 ? get_u8_arg(argv, n + 2, where) : 0;
  require_data_range(p, offset, sizeof(uint8_t), where);
  check_builder_result(capnp_builder_set_u8(&p->body, offset, value ^ dflt),
                       where);
}

static void field_set_i8(const capnp_builder_ptr_wrap *p, int32_t argc,
                         const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  int8_t value = get_i8_arg(argv, n + 1, where);
  int8_t dflt = argc > n + 2 ? get_i8_arg(argv, n + 2, where) : 0;
  require_data_range(p, offset, sizeof(uint8_t), where);
  check_builder_result(capnp_builder_set_u8(&p->body, offset,
                                            (uint8_t)value ^ (uint8_t)dflt),
                       where);
}

static void field_set_u16(const capnp_builder_ptr_wrap *p, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  uint16_t value = janet_getuinteger16(argv, n + 1);
  uint16_t dflt = argc > n + 2 ? janet_getuinteger16(argv, n + 2) : 0;
  require_data_range(p, offset, sizeof(uint16_t), where);
  check_builder_result(capnp_builder_set_u16(&p->body, offset, value ^ dflt),
                       where);
}

static void field_set_i16(const capnp_builder_ptr_wrap *p, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  int16_t value = janet_getinteger16(argv, n + 1);
  int16_t dflt = argc > n + 2 ? janet_getinteger16(argv, n + 2) : 0;
  require_data_range(p, offset, sizeof(uint16_t), where);
  check_builder_result(capnp_builder_set_u16(&p->body, offset,
                                             (uint16_t)value ^ (uint16_t)dflt),
                       where);
}

static void field_set_u32(const capnp_builder_ptr_wrap *p, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  uint32_t value = janet_getuinteger(argv, n + 1);
  uint32_t dflt = argc > n + 2 ? janet_getuinteger(argv, n + 2) : 0;
  require_data_range(p, offset, sizeof(uint32_t), where);
  check_builder_result(capnp_builder_set_u32(&p->body, offset, value ^ dflt),
                       where);
}

static void field_set_i32(const capnp_builder_ptr_wrap *p, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  int32_t value = janet_getinteger(argv, n + 1);
  int32_t dflt = argc > n + 2 ? janet_getinteger(argv, n + 2) : 0;
  require_data_range(p, offset, sizeof(uint32_t), where);
  check_builder_result(capnp_builder_set_u32(&p->body, offset,
                                             (uint32_t)value ^ (uint32_t)dflt),
                       where);
}

static void field_set_u64(const capnp_builder_ptr_wrap *p, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  uint64_t value = janet_getuinteger64(argv, n + 1);
  uint64_t dflt = argc > n + 2 ? janet_getuinteger64(argv, n + 2) : 0;
  require_data_range(p, offset, sizeof(uint64_t), where);
  check_builder_result(capnp_builder_set_u64(&p->body, offset, value ^ dflt),
                       where);
}

static void field_set_i64(const capnp_builder_ptr_wrap *p, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  int64_t value = janet_getinteger64(argv, n + 1);
  int64_t dflt = argc > n + 2 ? janet_getinteger64(argv, n + 2) : 0;
  require_data_range(p, offset, sizeof(uint64_t), where);
  check_builder_result(capnp_builder_set_u64(&p->body, offset,
                                             (uint64_t)value ^ (uint64_t)dflt),
                       where);
}

static void field_set_f32(const capnp_builder_ptr_wrap *p, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  float value = (float)janet_getnumber(argv, n + 1);
  float dflt = argc > n + 2 ? (float)janet_getnumber(argv, n + 2) : 0.0f;
  uint32_t value_bits;
  uint32_t dflt_bits;
  require_data_range(p, offset, sizeof(uint32_t), where);
  memcpy(&value_bits, &value, sizeof(value_bits));
  memcpy(&dflt_bits, &dflt, sizeof(dflt_bits));
  check_builder_result(
      capnp_builder_set_u32(&p->body, offset, value_bits ^ dflt_bits), where);
}

static void field_set_f64(const capnp_builder_ptr_wrap *p, int32_t argc,
                          const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  double value = janet_getnumber(argv, n + 1);
  double dflt = argc > n + 2 ? janet_getnumber(argv, n + 2) : 0.0;
  uint64_t value_bits;
  uint64_t dflt_bits;
  require_data_range(p, offset, sizeof(uint64_t), where);
  memcpy(&value_bits, &value, sizeof(value_bits));
  memcpy(&dflt_bits, &dflt, sizeof(dflt_bits));
  check_builder_result(
      capnp_builder_set_u64(&p->body, offset, value_bits ^ dflt_bits), where);
}

static void field_set_bool(const capnp_builder_ptr_wrap *p, int32_t argc,
                           const Janet *argv, int32_t n, const char *where) {
  uint32_t offset = arg_uint(argv, n);
  int value = janet_getboolean(argv, n + 1);
  int dflt = argc > n + 2 ? janet_getboolean(argv, n + 2) : 0;
  require_bool_range(p, offset, where);
  check_builder_result(capnp_builder_set_bool(&p->body, offset, value != dflt),
                       where);
}

/* Element `index` of a builder struct list, with the checks of
 * capnp/struct-list-at. The element lives on the caller's stack. */
static void struct_list_elem(int32_t argc, Janet *argv, const char *where,
                             capnp_builder_ptr_wrap *elem) {
  capnp_builder_list_wrap *list;
  uint32_t index;
  janet_arity(argc, 4, 5);
  if (janet_checktype(argv[0], JANET_ABSTRACT) &&
      janet_abstract_type(janet_unwrap_abstract(argv[0])) ==
          &builder_list_type) {
    list = (capnp_builder_list_wrap *)janet_unwrap_abstract(argv[0]);
    require_live_scope(list->scope);
  } else {
    list = get_builder_list(argv, 0);
  }
  index = arg_uint(argv, 1);
  if (index >= list->count)
    janet_panicf("%s: index out of range", where);
  elem->body = capnp_bptr_add(
      list->first,
      (size_t)index * ((size_t)list->elem_dwords + list->elem_pwords));
  elem->dwords = list->elem_dwords;
  elem->pwords = list->elem_pwords;
  elem->builder_abs = list->builder_abs;
  elem->scope = list->scope;
}

#define DEFINE_FIELD_SETTER(name)                                              \
  static Janet cfun_set_##name(int32_t argc, Janet *argv) {                    \
    capnp_builder_ptr_wrap *p;                                                 \
    janet_arity(argc, 3, 4);                                                   \
    p = get_builder_ptr(argv, 0);                                              \
    field_set_##name(p, argc, argv, 1, "capnp/set-" #name);                    \
    return argv[0];                                                            \
  }                                                                            \
  static Janet cfun_struct_list_set_##name(int32_t argc, Janet *argv) {        \
    capnp_builder_ptr_wrap elem;                                               \
    struct_list_elem(argc, argv, "capnp/struct-list-set-" #name, &elem);       \
    field_set_##name(&elem, argc, argv, 2, "capnp/struct-list-set-" #name);    \
    return argv[0];                                                            \
  }

DEFINE_FIELD_SETTER(u8)
DEFINE_FIELD_SETTER(i8)
DEFINE_FIELD_SETTER(u16)
DEFINE_FIELD_SETTER(i16)
DEFINE_FIELD_SETTER(u32)
DEFINE_FIELD_SETTER(i32)
DEFINE_FIELD_SETTER(u64)
DEFINE_FIELD_SETTER(i64)
DEFINE_FIELD_SETTER(f32)
DEFINE_FIELD_SETTER(f64)
DEFINE_FIELD_SETTER(bool)

#undef DEFINE_FIELD_SETTER

static Janet cfun_set_text(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 3);
  capnp_builder_ptr_wrap *p = get_builder_ptr(argv, 0);
  uint16_t index = get_pointer_index(p, argv, 1, "capnp/set-text");
  JanetByteView value = janet_getbytes(argv, 2);
  check_builder_result(capnp_builder_set_text(
                           &p->body, p->dwords, index,
                           (const char *)value.bytes, (size_t)value.len),
                       "capnp/set-text");
  return argv[0];
}

static Janet cfun_set_data(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 3);
  capnp_builder_ptr_wrap *p = get_builder_ptr(argv, 0);
  uint16_t index = get_pointer_index(p, argv, 1, "capnp/set-data");
  JanetByteView value = janet_getbytes(argv, 2);
  check_builder_result(capnp_builder_set_data(
                           &p->body, p->dwords, index, value.bytes,
                           (size_t)value.len),
                       "capnp/set-data");
  return argv[0];
}

static Janet cfun_clear_pointer(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  capnp_builder_ptr_wrap *p = get_builder_ptr(argv, 0);
  uint16_t index = get_pointer_index(p, argv, 1, "capnp/clear-pointer");
  check_builder_result(
      capnp_builder_clear_ptr(&p->body, p->dwords, index),
      "capnp/clear-pointer");
  return argv[0];
}

typedef enum {
  JANET_LIST_BOOL,
  JANET_LIST_I8,
  JANET_LIST_U8,
  JANET_LIST_I16,
  JANET_LIST_U16,
  JANET_LIST_I32,
  JANET_LIST_U32,
  JANET_LIST_I64,
  JANET_LIST_U64,
  JANET_LIST_F32,
  JANET_LIST_F64
} janet_list_kind;

static size_t list_item_size(janet_list_kind kind) {
  switch (kind) {
  case JANET_LIST_BOOL:
  case JANET_LIST_I8:
  case JANET_LIST_U8:
    return 1;
  case JANET_LIST_I16:
  case JANET_LIST_U16:
    return 2;
  case JANET_LIST_I32:
  case JANET_LIST_U32:
  case JANET_LIST_F32:
    return 4;
  case JANET_LIST_I64:
  case JANET_LIST_U64:
  case JANET_LIST_F64:
    return 8;
  }
  return 0;
}

static void validate_list_item(const Janet *item, janet_list_kind kind,
                               const char *where) {
  switch (kind) {
  case JANET_LIST_BOOL:
    (void)janet_getboolean(item, 0);
    break;
  case JANET_LIST_I8:
    (void)get_i8_arg(item, 0, where);
    break;
  case JANET_LIST_U8:
    (void)get_u8_arg(item, 0, where);
    break;
  case JANET_LIST_I16:
    (void)janet_getinteger16(item, 0);
    break;
  case JANET_LIST_U16:
    (void)janet_getuinteger16(item, 0);
    break;
  case JANET_LIST_I32:
    (void)janet_getinteger(item, 0);
    break;
  case JANET_LIST_U32:
    (void)janet_getuinteger(item, 0);
    break;
  case JANET_LIST_I64:
    (void)janet_getinteger64(item, 0);
    break;
  case JANET_LIST_U64:
    (void)janet_getuinteger64(item, 0);
    break;
  case JANET_LIST_F32:
  case JANET_LIST_F64:
    (void)janet_getnumber(item, 0);
    break;
  }
}

static void *alloc_list_items(int32_t count, size_t item_size,
                              const char *where) {
  void *items;
  if (count == 0)
    return NULL;
  if ((size_t)count > SIZE_MAX / item_size)
    janet_panicf("%s: list is too large", where);
  items = malloc((size_t)count * item_size);
  if (!items)
    janet_panicf("%s: temporary allocation failed", where);
  return items;
}

static Janet cfun_set_list_values(int32_t argc, Janet *argv,
                                  janet_list_kind kind, const char *where) {
  capnp_builder_ptr_wrap *p;
  uint16_t index;
  JanetView values;
  size_t item_size;
  void *items;
  int rc = CAPNP_ERR_ARG;
  int32_t i;
  janet_fixarity(argc, 3);
  p = get_builder_ptr(argv, 0);
  index = get_pointer_index(p, argv, 1, where);
  values = janet_getindexed(argv, 2);
  item_size = list_item_size(kind);
  for (i = 0; i < values.len; i++)
    validate_list_item(values.items + i, kind, where);
  items = alloc_list_items(values.len, item_size, where);

  switch (kind) {
  case JANET_LIST_BOOL:
    for (i = 0; i < values.len; i++)
      ((uint8_t *)items)[i] = (uint8_t)janet_getboolean(values.items + i, 0);
    rc = capnp_builder_set_list_bool(&p->body, p->dwords, index, items,
                                     (uint32_t)values.len);
    break;
  case JANET_LIST_I8:
    for (i = 0; i < values.len; i++)
      ((uint8_t *)items)[i] =
          (uint8_t)get_i8_arg(values.items + i, 0, where);
    rc = capnp_builder_set_list_u8(&p->body, p->dwords, index, items,
                                   (uint32_t)values.len);
    break;
  case JANET_LIST_U8:
    for (i = 0; i < values.len; i++)
      ((uint8_t *)items)[i] = get_u8_arg(values.items + i, 0, where);
    rc = capnp_builder_set_list_u8(&p->body, p->dwords, index, items,
                                   (uint32_t)values.len);
    break;
  case JANET_LIST_I16:
    for (i = 0; i < values.len; i++)
      ((uint16_t *)items)[i] =
          (uint16_t)janet_getinteger16(values.items + i, 0);
    rc = capnp_builder_set_list_u16(&p->body, p->dwords, index, items,
                                    (uint32_t)values.len);
    break;
  case JANET_LIST_U16:
    for (i = 0; i < values.len; i++)
      ((uint16_t *)items)[i] = janet_getuinteger16(values.items + i, 0);
    rc = capnp_builder_set_list_u16(&p->body, p->dwords, index, items,
                                    (uint32_t)values.len);
    break;
  case JANET_LIST_I32:
    for (i = 0; i < values.len; i++)
      ((uint32_t *)items)[i] =
          (uint32_t)janet_getinteger(values.items + i, 0);
    rc = capnp_builder_set_list_u32(&p->body, p->dwords, index, items,
                                    (uint32_t)values.len);
    break;
  case JANET_LIST_U32:
    for (i = 0; i < values.len; i++)
      ((uint32_t *)items)[i] = janet_getuinteger(values.items + i, 0);
    rc = capnp_builder_set_list_u32(&p->body, p->dwords, index, items,
                                    (uint32_t)values.len);
    break;
  case JANET_LIST_I64:
    for (i = 0; i < values.len; i++)
      ((uint64_t *)items)[i] =
          (uint64_t)janet_getinteger64(values.items + i, 0);
    rc = capnp_builder_set_list_u64(&p->body, p->dwords, index, items,
                                    (uint32_t)values.len);
    break;
  case JANET_LIST_U64:
    for (i = 0; i < values.len; i++)
      ((uint64_t *)items)[i] = janet_getuinteger64(values.items + i, 0);
    rc = capnp_builder_set_list_u64(&p->body, p->dwords, index, items,
                                    (uint32_t)values.len);
    break;
  case JANET_LIST_F32:
    for (i = 0; i < values.len; i++)
      ((float *)items)[i] = (float)janet_getnumber(values.items + i, 0);
    rc = capnp_builder_set_list_f32(&p->body, p->dwords, index, items,
                                    (uint32_t)values.len);
    break;
  case JANET_LIST_F64:
    for (i = 0; i < values.len; i++)
      ((double *)items)[i] = janet_getnumber(values.items + i, 0);
    rc = capnp_builder_set_list_f64(&p->body, p->dwords, index, items,
                                    (uint32_t)values.len);
    break;
  }
  free(items);
  check_builder_result(rc, where);
  return argv[0];
}

#define DEFINE_LIST_SETTER(name, kind)                                         \
  static Janet cfun_set_list_##name(int32_t argc, Janet *argv) {               \
    return cfun_set_list_values(argc, argv, kind, "capnp/set-list-" #name);    \
  }

DEFINE_LIST_SETTER(bool, JANET_LIST_BOOL)
DEFINE_LIST_SETTER(i8, JANET_LIST_I8)
DEFINE_LIST_SETTER(u8, JANET_LIST_U8)
DEFINE_LIST_SETTER(i16, JANET_LIST_I16)
DEFINE_LIST_SETTER(u16, JANET_LIST_U16)
DEFINE_LIST_SETTER(i32, JANET_LIST_I32)
DEFINE_LIST_SETTER(u32, JANET_LIST_U32)
DEFINE_LIST_SETTER(i64, JANET_LIST_I64)
DEFINE_LIST_SETTER(u64, JANET_LIST_U64)
DEFINE_LIST_SETTER(f32, JANET_LIST_F32)
DEFINE_LIST_SETTER(f64, JANET_LIST_F64)

#undef DEFINE_LIST_SETTER

static Janet cfun_set_list_text(int32_t argc, Janet *argv) {
  capnp_builder_ptr_wrap *p;
  uint16_t index;
  JanetView values;
  const char **items;
  size_t *lengths;
  int32_t i;
  int rc;
  janet_fixarity(argc, 3);
  p = get_builder_ptr(argv, 0);
  index = get_pointer_index(p, argv, 1, "capnp/set-list-text");
  values = janet_getindexed(argv, 2);
  for (i = 0; i < values.len; i++)
    (void)janet_getbytes(values.items + i, 0);
  items = alloc_list_items(values.len, sizeof(*items), "capnp/set-list-text");
  lengths =
      alloc_list_items(values.len, sizeof(*lengths), "capnp/set-list-text");
  for (i = 0; i < values.len; i++) {
    JanetByteView value = janet_getbytes(values.items + i, 0);
    items[i] = (const char *)value.bytes;
    lengths[i] = (size_t)value.len;
  }
  rc = capnp_builder_set_list_text_n(&p->body, p->dwords, index, items,
                                     lengths, (uint32_t)values.len);
  free(lengths);
  free(items);
  check_builder_result(rc, "capnp/set-list-text");
  return argv[0];
}

static Janet cfun_set_list_void(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 3);
  capnp_builder_ptr_wrap *p = get_builder_ptr(argv, 0);
  uint16_t index =
      get_pointer_index(p, argv, 1, "capnp/set-list-void");
  uint32_t count = janet_getuinteger(argv, 2);
  check_builder_result(capnp_builder_set_list_void(
                           &p->body, p->dwords, index, count),
                       "capnp/set-list-void");
  return argv[0];
}

static Janet cfun_list_get_value(int32_t argc, Janet *argv,
                                 janet_list_kind kind) {
  capnp_ptr_wrap *list;
  uint32_t index;
  janet_arity(argc, 2, 3);
  list = get_ptr(argv, 0);
  index = arg_uint(argv, 1);
  switch (kind) {
  case JANET_LIST_BOOL: {
    int dflt = argc > 2 ? janet_getboolean(argv, 2) : 0;
    return janet_wrap_boolean(capnp_list_get_bool(&list->ptr, index, dflt));
  }
  case JANET_LIST_I8: {
    int8_t dflt = argc > 2 ? get_i8_arg(argv, 2, "capnp/list-get-i8") : 0;
    return janet_wrap_number((double)(int8_t)capnp_list_get_u8(
        &list->ptr, index, (uint8_t)dflt));
  }
  case JANET_LIST_U8: {
    uint8_t dflt = argc > 2 ? get_u8_arg(argv, 2, "capnp/list-get-u8") : 0;
    return janet_wrap_number(
        (double)capnp_list_get_u8(&list->ptr, index, dflt));
  }
  case JANET_LIST_I16: {
    int16_t dflt = argc > 2 ? janet_getinteger16(argv, 2) : 0;
    return janet_wrap_number((double)(int16_t)capnp_list_get_u16(
        &list->ptr, index, (uint16_t)dflt));
  }
  case JANET_LIST_U16: {
    uint16_t dflt = argc > 2 ? janet_getuinteger16(argv, 2) : 0;
    return janet_wrap_number(
        (double)capnp_list_get_u16(&list->ptr, index, dflt));
  }
  case JANET_LIST_I32: {
    int32_t dflt = argc > 2 ? janet_getinteger(argv, 2) : 0;
    return janet_wrap_number((double)(int32_t)capnp_list_get_u32(
        &list->ptr, index, (uint32_t)dflt));
  }
  case JANET_LIST_U32: {
    uint32_t dflt = argc > 2 ? janet_getuinteger(argv, 2) : 0;
    return janet_wrap_number(
        (double)capnp_list_get_u32(&list->ptr, index, dflt));
  }
  case JANET_LIST_I64: {
    int64_t dflt = argc > 2 ? janet_getinteger64(argv, 2) : 0;
    uint64_t bits =
        capnp_list_get_u64(&list->ptr, index, (uint64_t)dflt);
    int64_t value;
    memcpy(&value, &bits, sizeof(value));
    return wrap_i64_lossless(value);
  }
  case JANET_LIST_U64: {
    uint64_t dflt = argc > 2 ? janet_getuinteger64(argv, 2) : 0;
    return wrap_u64_lossless(capnp_list_get_u64(&list->ptr, index, dflt));
  }
  case JANET_LIST_F32: {
    float dflt = argc > 2 ? (float)janet_getnumber(argv, 2) : 0.0f;
    return janet_wrap_number_safe(
        (double)capnp_list_get_f32(&list->ptr, index, dflt));
  }
  case JANET_LIST_F64: {
    double dflt = argc > 2 ? janet_getnumber(argv, 2) : 0.0;
    return janet_wrap_number_safe(
        capnp_list_get_f64(&list->ptr, index, dflt));
  }
  }
  return janet_wrap_nil();
}

#define DEFINE_LIST_GETTER(name, kind)                                         \
  static Janet cfun_list_get_##name(int32_t argc, Janet *argv) {               \
    return cfun_list_get_value(argc, argv, kind);                              \
  }

DEFINE_LIST_GETTER(bool, JANET_LIST_BOOL)
DEFINE_LIST_GETTER(i8, JANET_LIST_I8)
DEFINE_LIST_GETTER(u8, JANET_LIST_U8)
DEFINE_LIST_GETTER(i16, JANET_LIST_I16)
DEFINE_LIST_GETTER(u16, JANET_LIST_U16)
DEFINE_LIST_GETTER(i32, JANET_LIST_I32)
DEFINE_LIST_GETTER(u32, JANET_LIST_U32)
DEFINE_LIST_GETTER(i64, JANET_LIST_I64)
DEFINE_LIST_GETTER(u64, JANET_LIST_U64)
DEFINE_LIST_GETTER(f32, JANET_LIST_F32)
DEFINE_LIST_GETTER(f64, JANET_LIST_F64)

#undef DEFINE_LIST_GETTER

static int primitive_payload(const capnp_ptr_t *list, size_t *nbytes) {
  size_t width;
  if (!list || list->kind != CAPNP_PK_LIST)
    return -1;
  switch (list->esize) {
  case CAPNP_SZ_VOID:
    *nbytes = 0;
    return 0;
  case CAPNP_SZ_BIT:
    *nbytes = ((size_t)list->count + 7u) / 8u;
    return 0;
  case CAPNP_SZ_BYTE:
    width = 1;
    break;
  case CAPNP_SZ_TWO:
    width = 2;
    break;
  case CAPNP_SZ_FOUR:
    width = 4;
    break;
  case CAPNP_SZ_EIGHT:
    width = 8;
    break;
  default:
    return -1;
  }
  if (width && (size_t)list->count > SIZE_MAX / width)
    return -1;
  *nbytes = (size_t)list->count * width;
  return 0;
}

static int list_bytes_kind(const uint8_t *kw, int *esize, size_t *width) {
  if (!strcmp((const char *)kw, "bool")) {
    *esize = CAPNP_SZ_BIT;
    *width = 0;
    return 0;
  }
  if (!strcmp((const char *)kw, "u8") || !strcmp((const char *)kw, "i8")) {
    *esize = CAPNP_SZ_BYTE;
    *width = 1;
    return 0;
  }
  if (!strcmp((const char *)kw, "u16") || !strcmp((const char *)kw, "i16")) {
    *esize = CAPNP_SZ_TWO;
    *width = 2;
    return 0;
  }
  if (!strcmp((const char *)kw, "u32") || !strcmp((const char *)kw, "i32") ||
      !strcmp((const char *)kw, "f32")) {
    *esize = CAPNP_SZ_FOUR;
    *width = 4;
    return 0;
  }
  if (!strcmp((const char *)kw, "u64") || !strcmp((const char *)kw, "i64") ||
      !strcmp((const char *)kw, "f64")) {
    *esize = CAPNP_SZ_EIGHT;
    *width = 8;
    return 0;
  }
  return -1;
}

static Janet cfun_list_bytes(int32_t argc, Janet *argv) {
  const char *where = "capnp/list-bytes";
  if (argc == 1 || argc == 2) {
    capnp_ptr_wrap *list = get_ptr(argv, 0);
    const capnp_ptr_t *p = &list->ptr;
    const capnp_segment_t *seg;
    size_t nbytes = 0;
    JanetBuffer *out;
    if (primitive_payload(p, &nbytes))
      janet_panicf("%s: not a primitive list", where);
    if (nbytes > (size_t)INT32_MAX)
      janet_panicf("%s: list exceeds Janet's buffer limit", where);
    if (!nbytes) {
      out = argc == 2 ? janet_getbuffer(argv, 1) : janet_buffer(0);
      janet_buffer_setcount(out, 0);
      return janet_wrap_buffer(out);
    }
    if (!p->msg || p->seg >= p->msg->nsegs ||
        p->word >= p->msg->segs[p->seg].words)
      janet_panicf("%s: list is out of range", where);
    seg = &p->msg->segs[p->seg];
    if (nbytes > (seg->words - p->word) * (size_t)CAPNP_WORD_BYTES)
      janet_panicf("%s: list is out of range", where);
    {
      /* dest can be the buffer this message aliases. The copy writes
       * nbytes at the start of that buffer, and the payload may overlap
       * those bytes. Move the bytes before setcount, while this
       * allocation still holds them. A different dest keeps memcpy. */
      const uint8_t *src = seg->data + p->word * CAPNP_WORD_BYTES;
      JanetBuffer *alias = message_alias_buf(list->message_abs);
      out = argc == 2 ? janet_getbuffer(argv, 1) : janet_buffer((int32_t)nbytes);
      if (alias && out == alias) {
        if (!out->data || (size_t)out->count < nbytes ||
            (size_t)out->capacity < nbytes)
          janet_panicf("%s: list is out of range", where);
        memmove(out->data, src, nbytes);
        janet_buffer_setcount(out, (int32_t)nbytes);
      } else {
        janet_buffer_setcount(out, (int32_t)nbytes);
        memcpy(out->data, src, nbytes);
      }
    }
    return janet_wrap_buffer(out);
  }

  {
    capnp_builder_ptr_wrap *p;
    uint16_t index;
    int esize = 0;
    size_t width = 0;
    JanetByteView bytes;
    uint32_t nitems;
    size_t expect;
    janet_arity(argc, 4, 5);
    p = get_builder_ptr(argv, 0);
    index = get_pointer_index(p, argv, 1, where);
    if (list_bytes_kind(janet_getkeyword(argv, 2), &esize, &width))
      janet_panicf("%s: kind must be a primitive list type", where);
    bytes = janet_getbytes(argv, 3);
    if (argc == 5) {
      nitems = janet_getuinteger(argv, 4);
    } else if (esize == CAPNP_SZ_BIT) {
      /* 1 byte holds 8 elements, so the byte length is not the count. */
      janet_panicf("%s: a bool list needs an element count", where);
    } else if (width == 0 || (size_t)bytes.len % width != 0 ||
               (size_t)bytes.len / width > UINT32_MAX) {
      janet_panicf("%s: buffer length is not a multiple of the element width",
                   where);
    } else {
      nitems = (uint32_t)((size_t)bytes.len / width);
    }
    if (esize == CAPNP_SZ_BIT)
      expect = ((size_t)nitems + 7u) / 8u;
    else if (width && nitems > SIZE_MAX / width)
      janet_panicf("%s: list is too large", where);
    else
      expect = (size_t)nitems * width;
    if (expect != (size_t)bytes.len)
      janet_panicf("%s: buffer length does not match the element count", where);
    check_builder_result(
        capnp_builder_set_list_bytes(&p->body, p->dwords, index, esize,
                                     bytes.bytes, (size_t)bytes.len, nitems),
        where);
    return argv[0];
  }
}

static Janet cfun_finish_builder(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 1);
  capnp_builder_wrap *w = get_builder(argv, 0);
  uint8_t *flat = NULL;
  size_t flat_len = 0;
  JanetBuffer *out;
  if (!w->root_initialized)
    janet_panic("capnp/finish-builder: root is not initialized");
  check_builder_result(capnp_builder_serialize(&w->builder, &flat, &flat_len),
                       "capnp/finish-builder");
  if (flat_len > INT32_MAX) {
    free(flat);
    janet_panic("capnp/finish-builder: message exceeds Janet's buffer limit");
  }
  out = janet_buffer((int32_t)flat_len);
  janet_buffer_push_bytes(out, flat, (int32_t)flat_len);
  free(flat);
  return janet_wrap_buffer(out);
}

static Janet cfun_build_message(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 3);
  int32_t dwords = janet_getinteger(argv, 0);
  int32_t pwords = janet_getinteger(argv, 1);
  if (dwords < 0 || dwords > 0xffff || pwords < 0 || pwords > 0xffff)
    janet_panic("capnp/build-message: bad dwords/pwords");
  JanetView fields = janet_getindexed(argv, 2);

  /* A Janet abstract, so a panic below leaves the builder to the GC. */
  capnp_builder_wrap *w =
      janet_abstract(&builder_type, sizeof(capnp_builder_wrap));
  memset(w, 0, sizeof(*w));
  capnp_builder_t *b = &w->builder;
  capnp_builder_init(b);
  capnp_bptr_t root, body;
  if (capnp_builder_root(b, &root) ||
      capnp_builder_struct(&root, (uint16_t)dwords, (uint16_t)pwords, &body)) {
    capnp_builder_free(b);
    janet_panic("capnp/build-message: struct alloc failed");
  }

  for (int32_t i = 0; i < fields.len; i++) {
    const Janet *tup;
    int32_t tlen;
    if (!janet_indexed_view(fields.items[i], &tup, &tlen))
      janet_panicf("capnp/build-message: field %d must be indexed", i);
    if (tlen < 3)
      janet_panicf("capnp/build-message: field %d needs [kind off val]", i);
    if (!janet_checktype(tup[0], JANET_KEYWORD))
      janet_panic("capnp/build-message: field kind must be keyword");
    const uint8_t *kind = janet_unwrap_keyword(tup[0]);
    if (!janet_checktype(tup[1], JANET_NUMBER))
      janet_panic("capnp/build-message: field offset must be number");
    if (!janet_checkint(tup[1]))
      janet_panicf("capnp/build-message: field offset out of range, got %v",
                   tup[1]);
    int32_t off = (int32_t)janet_unwrap_number(tup[1]);
    if (off < 0)
      janet_panic("capnp/build-message: negative offset");

    if (strcmp((const char *)kind, "u16") == 0) {
      uint16_t v = get_u16_arg(tup, 2, "capnp/build-message", "u16 value");
      if (capnp_builder_set_u16(&body, (uint32_t)off, v))
        janet_panic("capnp/build-message: set-u16 failed");
    } else if (strcmp((const char *)kind, "u32") == 0) {
      uint32_t v = get_u32_arg(tup, 2, "capnp/build-message", "u32 value");
      if (capnp_builder_set_u32(&body, (uint32_t)off, v))
        janet_panic("capnp/build-message: set-u32 failed");
    } else if (strcmp((const char *)kind, "u64") == 0) {
      uint64_t v = janet_getuinteger64(&tup[2], 0);
      if (capnp_builder_set_u64(&body, (uint32_t)off, v))
        janet_panic("capnp/build-message: set-u64 failed");
    } else if (strcmp((const char *)kind, "f64") == 0) {
      if (!janet_checktype(tup[2], JANET_NUMBER))
        janet_panic("capnp/build-message: f64 value must be number");
      {
        double v = janet_unwrap_number(tup[2]);
        if (capnp_builder_set_f64(&body, (uint32_t)off, v))
          janet_panic("capnp/build-message: set-f64 failed");
      }
    } else if (strcmp((const char *)kind, "bool") == 0) {
      int v = janet_truthy(tup[2]);
      if (capnp_builder_set_bool(&body, (uint32_t)off, v))
        janet_panic("capnp/build-message: set-bool failed");
    } else if (strcmp((const char *)kind, "text") == 0) {
      if (!janet_checktype(tup[2], JANET_STRING))
        janet_panic("capnp/build-message: text value must be string");
      const uint8_t *s = janet_unwrap_string(tup[2]);
      int32_t slen = (int32_t)janet_string_length(s);
      if (off > UINT16_MAX)
        janet_panic("capnp/build-message: pointer index out of range");
      if (off >= pwords)
        janet_panic(
            "capnp/build-message: pointer index exceeds the struct section");
      if (capnp_builder_set_text(&body, (uint16_t)dwords,
                                 (uint16_t)off, (const char *)s,
                                 (size_t)slen))
        janet_panic("capnp/build-message: set-text failed");
    } else {
      janet_panicf("capnp/build-message: unknown field kind %s", kind);
    }
  }

  uint8_t *flat = NULL;
  size_t flat_len = 0;
  if (capnp_builder_serialize(b, &flat, &flat_len)) {
    capnp_builder_free(b);
    janet_panic("capnp/build-message: serialize failed");
  }
  capnp_builder_free(b);
  JanetBuffer *out = janet_buffer((int32_t)flat_len);
  janet_buffer_push_bytes(out, flat, (int32_t)flat_len);
  free(flat);
  return janet_wrap_buffer(out);
}

/* Method tables back the (:verb receiver ...) call form. The receiver is
 * already argv[0] of each CFUN, so they need no wrappers. */
static const JanetMethod msg_methods[] = {
    {"root", cfun_root},
    {NULL, NULL},
};

static const JanetMethod ptr_methods[] = {
    {"kind", cfun_kind},
    {"ptr", cfun_getp},
    {"u8", cfun_get_u8},
    {"i8", cfun_get_i8},
    {"u16", cfun_get_u16},
    {"i16", cfun_get_i16},
    {"u32", cfun_get_u32},
    {"i32", cfun_get_i32},
    {"u64", cfun_get_u64},
    {"i64", cfun_get_i64},
    {"f32", cfun_get_f32},
    {"f64", cfun_get_f64},
    {"bool", cfun_get_bool},
    {"text", cfun_get_text},
    {"text-view", cfun_text_view},
    {"data-view", cfun_data_view},
    {"text-view-at", cfun_list_text_view},
    {"bool-at", cfun_list_get_bool},
    {"i8-at", cfun_list_get_i8},
    {"u8-at", cfun_list_get_u8},
    {"i16-at", cfun_list_get_i16},
    {"u16-at", cfun_list_get_u16},
    {"i32-at", cfun_list_get_i32},
    {"u32-at", cfun_list_get_u32},
    {"i64-at", cfun_list_get_i64},
    {"u64-at", cfun_list_get_u64},
    {"f32-at", cfun_list_get_f32},
    {"f64-at", cfun_list_get_f64},
    {"text-at", cfun_list_get_text},
    {NULL, NULL},
};

static int msg_get(void *p, Janet key, Janet *out) {
  (void)p;
  if (!janet_checktype(key, JANET_KEYWORD))
    return 0;
  return janet_getmethod(janet_unwrap_keyword(key), msg_methods, out);
}

static void msg_tostring(void *p, JanetBuffer *buffer) {
  capnp_msg_wrap *w = (capnp_msg_wrap *)p;
  janet_buffer_push_cstring(buffer, w->view_buf ? "view" : "owned");
}

/* Keyword keys dispatch methods; an integer key indexes a list, which is
 * what makes (in lst i), (each x lst ...) and the rest of the sequence
 * forms work without a wrapper layer in Janet. */
static int ptr_get(void *p, Janet key, Janet *out) {
  capnp_ptr_wrap *w = (capnp_ptr_wrap *)p;
  if (janet_checktype(key, JANET_KEYWORD))
    return janet_getmethod(janet_unwrap_keyword(key), ptr_methods, out);
  if (!janet_checktype(key, JANET_NUMBER))
    return 0;
  if (w->ptr.kind != CAPNP_PK_LIST)
    janet_panicf("capnp/ptr: cannot index a %s, only a list",
                 ptr_kind_name(&w->ptr));
  if (w->view)
    rebind_view(w->view);
  int32_t i = (int32_t)janet_unwrap_number(key);
  int32_t n = (int32_t)capnp_list_len(&w->ptr);
  if (i < 0 || i >= n)
    return 0; /* out of range reads as nil, as for a Janet array */
  capnp_ptr_t el;
  if (capnp_list_getp(&w->ptr, (uint32_t)i, &el) != CAPNP_OK)
    janet_panicf("capnp/ptr: element %d unreadable", (int)i);
  *out = make_ptr(w->message_abs, &el);
  return 1;
}

static Janet ptr_next(void *p, Janet key) {
  capnp_ptr_wrap *w = (capnp_ptr_wrap *)p;
  /* A non-list has no elements to walk, so iteration exposes the method
   * table instead, matching how Janet's own abstract types behave. */
  if (w->ptr.kind != CAPNP_PK_LIST)
    return janet_nextmethod(ptr_methods, key);
  int32_t n = (int32_t)capnp_list_len(&w->ptr);
  if (janet_checktype(key, JANET_NIL))
    return n > 0 ? janet_wrap_number(0) : janet_wrap_nil();
  if (!janet_checktype(key, JANET_NUMBER))
    return janet_wrap_nil();
  int32_t i = (int32_t)janet_unwrap_number(key) + 1;
  return i < n ? janet_wrap_number(i) : janet_wrap_nil();
}

static size_t ptr_length(void *p, size_t len) {
  (void)len;
  capnp_ptr_wrap *w = (capnp_ptr_wrap *)p;
  if (w->ptr.kind != CAPNP_PK_LIST)
    janet_panicf("capnp/ptr: length needs a list, got a %s",
                 ptr_kind_name(&w->ptr));
  return (size_t)capnp_list_len(&w->ptr);
}

static void ptr_tostring(void *p, JanetBuffer *buffer) {
  capnp_ptr_wrap *w = (capnp_ptr_wrap *)p;
  if (w->ptr.kind == CAPNP_PK_LIST) {
    char tmp[48];
    snprintf(tmp, sizeof tmp, "list %u", (unsigned)capnp_list_len(&w->ptr));
    janet_buffer_push_cstring(buffer, tmp);
  } else {
    janet_buffer_push_cstring(buffer, ptr_kind_name(&w->ptr));
  }
}

typedef struct {
  uint8_t *data;
  size_t len;
} rpc_frame;

typedef struct rpc_conn_wrap rpc_conn_wrap;
typedef struct janet_cap {
  rpc_conn_wrap *conn;
  Janet handler;
  struct janet_cap *next;
} janet_cap;

typedef struct rpc_conn_wrap {
  capnp_rpc_conn_t conn;
  rpc_frame *frames;
  uint32_t nframes;
  uint32_t cap_frames;
  int fd;
  Janet handler;
  int has_handler;
  int panic;
  JanetSignal panic_sig;
  Janet panic_err;
  JanetFiber *panic_fib;
} rpc_conn_wrap;

/* A callback runs on its own fiber and then returns. Re-raising from
 * this fiber drops that stack unless it stays linked as the child,
 * which is what a stack trace walks. */
static void attach_error_fiber(JanetFiber *fib) {
  JanetFiber *cur = janet_current_fiber();
  if (!fib || !cur || cur == fib)
    return;
  cur->child = fib;
}

static void raise_pending(rpc_conn_wrap *w) {
  Janet err;
  JanetSignal sig;
  JanetFiber *fib;
  if (!w->panic)
    return;
  err = w->panic_err;
  sig = w->panic_sig;
  fib = w->panic_fib;
  w->panic = 0;
  w->panic_fib = NULL;
  attach_error_fiber(fib);
  if (fib)
    janet_gcunroot(janet_wrap_fiber(fib));
  janet_gcunroot(err);
  janet_signalv(sig, err);
}

static void rpc_free_frames(rpc_conn_wrap *w) {
  uint32_t i;
  for (i = 0; i < w->nframes; i++)
    free(w->frames[i].data);
  free(w->frames);
  w->frames = NULL;
  w->nframes = 0;
  w->cap_frames = 0;
}

/* Restorer state is off the connection object. The object is already
 * a megabyte, and another word on it changes what malloc asks for. */
typedef struct rpc_extra {
  rpc_conn_wrap *conn;
  Janet restorer;
  janet_cap *caps;
  struct rpc_extra *next;
} rpc_extra;

static rpc_extra *extras;

static rpc_extra *extra_find(rpc_conn_wrap *w) {
  rpc_extra *e;
  for (e = extras; e != NULL; e = e->next)
    if (e->conn == w)
      return e;
  return NULL;
}

static rpc_extra *extra_get(rpc_conn_wrap *w) {
  rpc_extra *e;
  e = extra_find(w);
  if (e == NULL) {
    e = (rpc_extra *)calloc(1, sizeof *e);
    if (e != NULL) {
      e->conn = w;
      e->next = extras;
      extras = e;
    }
  }
  return e;
}

static void extra_drop(rpc_conn_wrap *w) {
  rpc_extra **p, *e = NULL;
  janet_cap *cap, *next;
  for (p = &extras; *p != NULL; p = &(*p)->next) {
    if ((*p)->conn == w) {
      e = *p;
      *p = e->next;
      break;
    }
  }
  if (e == NULL)
    return;
  for (cap = e->caps; cap != NULL; cap = next) {
    next = cap->next;
    free(cap);
  }
  free(e);
}

static int rpc_gc(void *p, size_t len) {
  (void)len;
  rpc_conn_wrap *w = (rpc_conn_wrap *)p;
  rpc_free_frames(w);
  capnp_rpc_free(&w->conn);
  extra_drop(w);
  if (w->fd >= 0)
    close(w->fd);
  w->fd = -1;
  return 0;
}

static int rpc_gcmark(void *p, size_t len) {
  janet_cap *cap = NULL;
  rpc_extra *e;
  Janet restorer = janet_wrap_nil();
  int have = 0;
  (void)len;
  rpc_conn_wrap *w = (rpc_conn_wrap *)p;
  if (w->has_handler)
    janet_mark(w->handler);
  /* Same thread as the caller. A restorer that points at this
   * connection marks it again, so do not hold a lock across the mark. */
  e = extra_find(w);
  if (e != NULL) {
    restorer = e->restorer;
    cap = e->caps;
    have = 1;
  }
  if (have) {
    janet_mark(restorer);
    for (; cap != NULL; cap = cap->next)
      janet_mark(cap->handler);
  }
  return 0;
}

static const JanetAbstractType rpc_type = {
    .name = "capnp/rpc-conn",
    .gc = rpc_gc,
    .gcmark = rpc_gcmark,
};

static rpc_conn_wrap *get_rpc(Janet *argv, int32_t n) {
  return (rpc_conn_wrap *)janet_getabstract(argv, n, &rpc_type);
}

static int rpc_send_cb(void *ctx, const uint8_t *data, size_t len) {
  rpc_conn_wrap *w = (rpc_conn_wrap *)ctx;
  uint8_t *copy;
  if (w->fd >= 0)
    return capnp_write_all(w->fd, data, len) == CAPNP_OK ? 0 : -1;
  if (w->nframes == w->cap_frames) {
    uint32_t ncap;
    size_t nbytes;
    rpc_frame *p;
    if (capnp_u32_grow(w->cap_frames, sizeof(*p), &ncap, &nbytes))
      return -1;
    p = (rpc_frame *)realloc(w->frames, nbytes);
    if (!p)
      return -1;
    w->frames = p;
    w->cap_frames = ncap;
  }
  copy = (uint8_t *)malloc(len ? len : 1);
  if (!copy)
    return -1;
  if (len)
    memcpy(copy, data, len);
  w->frames[w->nframes].data = copy;
  w->frames[w->nframes].len = len;
  w->nframes++;
  return 0;
}

static Janet cfun_rpc_connect(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w;
  janet_fixarity(argc, 0);
  (void)argv;
  w = janet_abstract(&rpc_type, sizeof(*w));
  memset(w, 0, sizeof(*w));
  w->fd = -1;
  capnp_rpc_init(&w->conn, rpc_send_cb, w);
  return janet_wrap_abstract(w);
}

static Janet cfun_rpc_flush(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  JanetArray *arr;
  uint32_t i;
  janet_fixarity(argc, 1);
  {
    int32_t nframes = 0;
    if (capnp_size_to_i32(w->nframes, &nframes))
      janet_panic("capnp/rpc-flush: too many frames");
    for (i = 0; i < w->nframes; i++) {
      int32_t nbytes = 0;
      if (capnp_size_to_i32(w->frames[i].len, &nbytes))
        janet_panic("capnp/rpc-flush: frame exceeds a Janet buffer");
    }
    arr = janet_array(nframes);
  }
  for (i = 0; i < w->nframes; i++) {
    int32_t nbytes = 0;
    JanetBuffer *buf;
    if (capnp_size_to_i32(w->frames[i].len, &nbytes))
      janet_panic("capnp/rpc-flush: frame exceeds a Janet buffer");
    buf = janet_buffer(nbytes);
    janet_buffer_push_bytes(buf, w->frames[i].data, nbytes);
    janet_array_push(arr, janet_wrap_buffer(buf));
    free(w->frames[i].data);
  }
  w->nframes = 0;
  return janet_wrap_array(arr);
}

static Janet cfun_rpc_handle(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  JanetByteView bytes;
  janet_fixarity(argc, 2);
  bytes = janet_getbytes(argv, 1);
  if (capnp_rpc_handle(&w->conn, bytes.bytes, (size_t)bytes.len) != 0) {
    raise_pending(w);
    janet_panic("capnp/rpc-handle: rejected frame");
  }
  raise_pending(w);
  return janet_wrap_nil();
}

static Janet cfun_rpc_bootstrap(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  uint32_t q;
  janet_fixarity(argc, 1);
  q = capnp_rpc_send_bootstrap(&w->conn);
  if (q == (uint32_t)-1)
    janet_panic("capnp/rpc-bootstrap: question table full");
  return janet_wrap_number((double)q);
}

typedef struct {
  Janet fill;
  uint16_t dwords;
  uint16_t pwords;
  int failed;
  JanetSignal sig;
  Janet err;
  JanetFiber *fib;
} rpc_fill;

static void require_fill(Janet fill) {
  if (janet_checktype(fill, JANET_FUNCTION) ||
      janet_checktype(fill, JANET_CFUNCTION))
    return;
  janet_panic("capnp/rpc-call: fill must be a function");
}

/* janet_collect marks the root fiber only. A callback runs on a fresh
 * fiber, or directly for a cfunction. Root the callable and its
 * arguments before that fiber exists, and root the fiber once it does,
 * so a collection cannot sweep them or values the callback still holds.
 * A cfunction is handed the same argv array and may replace a slot.
 * Copy the callable, the arguments, and the fiber before the call, and
 * unroot those copies on every return, including an error, a yield, or
 * a panic. Nil, booleans, and numbers are not roots: janet_gcunroot
 * treats every value of those types as the same root. A cfunction is
 * invoked inside janet_try, because janet_unwrap_function crashes on
 * one. */
static int needs_gc_root(Janet v) {
  JanetType t = janet_type(v);
  return t != JANET_NIL && t != JANET_BOOLEAN && t != JANET_NUMBER;
}

static void root_janet(Janet v) {
  if (needs_gc_root(v))
    janet_gcroot(v);
}

static void unroot_janet(Janet v) {
  if (needs_gc_root(v))
    janet_gcunroot(v);
}

static void root_call(Janet callable, int32_t argc, const Janet *argv) {
  int32_t i;
  root_janet(callable);
  for (i = 0; i < argc; i++)
    root_janet(argv[i]);
}

static void unroot_call(Janet callable, int32_t argc, const Janet *argv) {
  int32_t i;
  for (i = argc; i > 0; i--)
    unroot_janet(argv[i - 1]);
  unroot_janet(callable);
}

static JanetSignal call_janet(Janet callable, int32_t argc, Janet *argv,
                              Janet *out, JanetFiber **fib) {
  enum { k_max_argv = 8 };
  JanetSignal sig = JANET_SIGNAL_ERROR;
  Janet saved_callable = callable;
  Janet saved_argv[k_max_argv];
  Janet saved_fiber = janet_wrap_nil();
  int have_fiber = 0;
  *fib = NULL;
  if (argc < 0 || argc > k_max_argv)
    janet_panic("capnp/rpc: callback arity");
  if (argc > 0)
    memcpy(saved_argv, argv, (size_t)argc * sizeof(Janet));
  root_call(saved_callable, argc, saved_argv);
  if (janet_checktype(saved_callable, JANET_FUNCTION)) {
    JanetFiber *f =
        janet_fiber(janet_unwrap_function(saved_callable), 64, argc, argv);
    if (!f) {
      *out = janet_cstringv("arity mismatch");
    } else {
      saved_fiber = janet_wrap_fiber(f);
      janet_gcroot(saved_fiber);
      have_fiber = 1;
      sig = janet_continue(f, janet_wrap_nil(), out);
      *fib = f;
    }
  } else if (janet_checktype(saved_callable, JANET_CFUNCTION)) {
    JanetTryState ts;
    sig = janet_try(&ts);
    if (sig) {
      janet_restore(&ts);
      *out = ts.payload;
    } else {
      *out = janet_unwrap_cfunction(saved_callable)(argc, argv);
      janet_restore(&ts);
      sig = JANET_SIGNAL_OK;
    }
  } else {
    *out = janet_cstringv("capnp/rpc: callback must be a function");
  }
  if (have_fiber)
    janet_gcunroot(saved_fiber);
  unroot_call(saved_callable, argc, saved_argv);
  return sig;
}

static int rpc_fill_cb(void *ctx, const capnp_bptr_t *params) {
  rpc_fill *f = (rpc_fill *)ctx;
  builder_scope_t *scope = NULL;
  Janet ptr = make_scoped_ptr(params, f->dwords, f->pwords, &scope);
  Janet out;
  JanetFiber *fib = NULL;
  JanetSignal sig = call_janet(f->fill, 1, &ptr, &out, &fib);
  scope_close(scope);
  if (sig != JANET_SIGNAL_OK) {
    /* Leave the call unsent. The caller frees the builder, then
     * raises this error. */
    f->failed = 1;
    f->sig = sig;
    f->err = out;
    f->fib = fib;
    janet_gcroot(out);
    if (fib)
      janet_gcroot(janet_wrap_fiber(fib));
    return -1;
  }
  return 0;
}

static void raise_fill(rpc_fill *f) {
  Janet err;
  JanetSignal sig;
  JanetFiber *fib;
  if (!f->failed)
    return;
  err = f->err;
  sig = f->sig;
  fib = f->fib;
  f->failed = 0;
  f->fib = NULL;
  attach_error_fiber(fib);
  if (fib)
    janet_gcunroot(janet_wrap_fiber(fib));
  janet_gcunroot(err);
  janet_signalv(sig, err);
}

static Janet cfun_rpc_call(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  uint32_t cap, q;
  uint64_t iface;
  uint16_t method, dwords, pwords;
  rpc_fill fill;
  janet_arity(argc, 6, 7);
  memset(&fill, 0, sizeof(fill));
  cap = get_u32_arg(argv, 1, "capnp/rpc-call", "capability id");
  iface = janet_getuinteger64(argv, 2);
  method = get_u16_arg(argv, 3, "capnp/rpc-call", "method id");
  dwords = get_word_count(argv, 4, "capnp/rpc-call");
  pwords = get_word_count(argv, 5, "capnp/rpc-call");
  fill.fill = argc == 7 ? argv[6] : janet_wrap_nil();
  fill.dwords = dwords;
  fill.pwords = pwords;
  if (argc == 7)
    require_fill(argv[6]);
  q = capnp_rpc_send_call(&w->conn, cap, iface, method, dwords, pwords,
                          argc == 7 ? rpc_fill_cb : NULL,
                          argc == 7 ? &fill : NULL);
  raise_fill(&fill);
  if (q == (uint32_t)-1)
    janet_panic("capnp/rpc-call: question table full");
  return janet_wrap_number((double)q);
}

static Janet cfun_rpc_answered(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  janet_fixarity(argc, 2);
  return janet_wrap_boolean(
      capnp_rpc_is_answered(&w->conn, get_u32_arg(argv, 1, "capnp/rpc-answered?",
                                                   "question id")));
}

static Janet cfun_rpc_failed(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  janet_fixarity(argc, 2);
  return janet_wrap_boolean(
      capnp_rpc_is_failed(&w->conn, get_u32_arg(argv, 1, "capnp/rpc-failed?",
                                                 "question id")));
}

static Janet cfun_rpc_answer(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  capnp_msg_wrap *msg;
  capnp_ptr_t content;
  Janet msg_abs;
  uint32_t qid;
  janet_fixarity(argc, 2);
  qid = get_u32_arg(argv, 1, "capnp/rpc-answer", "question id");
  msg = janet_abstract(&msg_type, sizeof(*msg));
  memset(msg, 0, sizeof(*msg));
  if (capnp_rpc_answer_content(&w->conn, qid, &msg->msg, &content) !=
      CAPNP_OK)
    janet_panic("capnp/rpc-answer: no results");
  msg_abs = janet_wrap_abstract(msg);
  return make_ptr(msg_abs, &content);
}

static Janet cfun_rpc_finish(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  janet_fixarity(argc, 2);
  if (capnp_rpc_send_finish(&w->conn, get_u32_arg(argv, 1, "capnp/rpc-finish",
                                                   "question id")) != 0)
    janet_panic("capnp/rpc-finish: send failed");
  return janet_wrap_nil();
}

static void note_panic(rpc_conn_wrap *w, JanetSignal sig, Janet res,
                       JanetFiber *fib);

/* Copy `src` into `msg` so the Janet value does not alias the peer's
 * frame. Shared by a method call and a named-export restore. */
static int own_message_ptr(capnp_msg_wrap *msg, const capnp_ptr_t *src,
                           capnp_ptr_t *owned) {
  uint8_t *flat = NULL;
  size_t flen = 0;
  *owned = *src;
  if (src->msg == NULL || src->msg->nsegs == 0)
    return 0;
  if (capnp_message_copy_flat(src->msg, &flat, &flen) != CAPNP_OK ||
      capnp_message_from_flat(&msg->msg, flat, flen) != CAPNP_OK) {
    free(flat);
    return -1;
  }
  free(flat);
  owned->msg = &msg->msg;
  return 0;
}

static const char unprintable_error[] = "could not print error";

static int jdn_bad(Janet x, int depth);

static int janet_invoke(rpc_conn_wrap *w, Janet handler, uint64_t interface_id,
                        uint16_t method_id, const capnp_ptr_t *params,
                        const capnp_bptr_t *results) {
  capnp_msg_wrap *msg;
  Janet args[4];
  Janet res;
  JanetFiber *fib = NULL;
  JanetSignal sig;
  builder_scope_t *scope;
  capnp_ptr_t owned;
  if (!params)
    return -1;
  msg = janet_abstract(&msg_type, sizeof(*msg));
  memset(msg, 0, sizeof(*msg));
  capnp_message_init(&msg->msg);
  if (own_message_ptr(msg, params, &owned) != 0)
    return -1;
  args[0] = janet_wrap_u64(interface_id);
  args[1] = janet_wrap_number((double)method_id);
  args[2] = make_ptr(janet_wrap_abstract(msg), &owned);
  /* `results` is the empty content slot. The handler allocates the
   * struct at the method's real size with capnp/alloc-struct.
   * The slot is a stack builder; close it when the handler returns
   * so a stashed handle cannot write into a dead frame. */
  args[3] = make_scoped_ptr(results, 0, 0, &scope);
  sig = call_janet(handler, 4, args, &res, &fib);
  scope_close(scope);
  if (sig != JANET_SIGNAL_OK) {
    /* A value %j can print is re-raised, and the wire reason stays
     * "method failed". Building that text here kept a second copy of
     * it on the heap for the whole call. An unprintable value is the
     * fixed reason, and that does not raise. */
    if (jdn_bad(res, JANET_RECURSION_GUARD)) {
      capnp_rpc_fail(CAPNP_RPC_EXCEPTION_FAILED, unprintable_error);
      return -1;
    }
    note_panic(w, sig, res, fib);
    return -1;
  }
  if (janet_checktype(res, JANET_NUMBER) && janet_unwrap_number(res) != 0)
    return -1;
  return 0;
}

static int janet_dispatch(void *server, uint64_t interface_id, uint16_t method_id,
                          const capnp_ptr_t *params, const capnp_bptr_t *results) {
  rpc_conn_wrap *w = (rpc_conn_wrap *)server;
  if (!w->has_handler)
    return -1;
  return janet_invoke(w, w->handler, interface_id, method_id, params, results);
}

static int janet_cap_dispatch(void *server, uint64_t interface_id,
                              uint16_t method_id, const capnp_ptr_t *params,
                              const capnp_bptr_t *results) {
  janet_cap *cap = (janet_cap *)server;
  if (cap == NULL)
    return -1;
  return janet_invoke(cap->conn, cap->handler, interface_id, method_id, params,
                      results);
}

static void note_panic(rpc_conn_wrap *w, JanetSignal sig, Janet res,
                       JanetFiber *fib) {
  w->panic = 1;
  w->panic_sig = sig;
  w->panic_err = res;
  w->panic_fib = fib;
  janet_gcroot(res);
  if (fib)
    janet_gcroot(janet_wrap_fiber(fib));
}

/* janet_collect marks the root fiber only. This callback runs on its
 * own fiber, so the function, that fiber, the object id and the result
 * are rooted for the call and unrooted on every way out. */
#define RESTORE_ROOTS 6
typedef struct {
  Janet v[RESTORE_ROOTS];
  int n;
} restore_roots;

static void restore_root(restore_roots *r, Janet v) {
  janet_gcroot(v);
  r->v[r->n++] = v;
}

static void restore_unroot(restore_roots *r) {
  while (r->n > 0)
    janet_gcunroot(r->v[--r->n]);
}

/* Same failure rules as Janet's %j (jdn), without building the text.
 * A call that will re-raise must not allocate that string. */
static int symbol_char(uint8_t c) {
  static const uint32_t symchars[8] = {
      0x00000000, 0xf7ffec72, 0xc7ffffff, 0x07fffffe,
      0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff};
  return (symchars[c >> 5] & ((uint32_t)1u << (c & 0x1f))) != 0;
}

static int utf8_ok(const uint8_t *str, int32_t len) {
  int32_t i = 0;
  while (i < len) {
    int32_t nexti, j;
    uint8_t c = str[i];
    if (c < 0x80)
      nexti = i + 1;
    else if ((c >> 5) == 0x06)
      nexti = i + 2;
    else if ((c >> 4) == 0x0E)
      nexti = i + 3;
    else if ((c >> 3) == 0x1E)
      nexti = i + 4;
    else
      return 0;
    if (nexti > len)
      return 0;
    for (j = i + 1; j < nexti; j++)
      if ((str[j] >> 6) != 2)
        return 0;
    if ((nexti == i + 2) && str[i] < 0xC2)
      return 0;
    if ((str[i] == 0xE0) && str[i + 1] < 0xA0)
      return 0;
    if ((str[i] == 0xF0) && str[i + 1] < 0x90)
      return 0;
    i = nexti;
  }
  return 1;
}

static int symbol_bad(const uint8_t *sym, int issym) {
  int32_t len = janet_string_length(sym);
  int32_t i;
  if (len && issym && sym[0] >= '0' && sym[0] <= '9')
    return 1;
  if (!utf8_ok(sym, len))
    return 1;
  for (i = 0; i < len; i++)
    if (!symbol_char(sym[i]))
      return 1;
  return 0;
}

static int jdn_bad(Janet x, int depth) {
  if (depth == 0)
    return 1;
  switch (janet_type(x)) {
  case JANET_NIL:
  case JANET_BOOLEAN:
  case JANET_BUFFER:
  case JANET_STRING:
    return 0;
  case JANET_NUMBER: {
    double n = janet_unwrap_number(x);
    return n * 0.0 != 0.0;
  }
  case JANET_SYMBOL:
    return symbol_bad(janet_unwrap_symbol(x), 1);
  case JANET_KEYWORD:
    return symbol_bad(janet_unwrap_keyword(x), 0);
  case JANET_TUPLE: {
    JanetTuple t = janet_unwrap_tuple(x);
    int32_t i, n = janet_tuple_length(t);
    for (i = 0; i < n; i++)
      if (jdn_bad(t[i], depth - 1))
        return 1;
    return 0;
  }
  case JANET_ARRAY: {
    JanetArray *a = janet_unwrap_array(x);
    int32_t i;
    for (i = 0; i < a->count; i++)
      if (jdn_bad(a->data[i], depth - 1))
        return 1;
    return 0;
  }
  case JANET_TABLE: {
    JanetTable *tab = janet_unwrap_table(x);
    int32_t i;
    for (i = 0; i < tab->capacity; i++) {
      const JanetKV *kv = tab->data + i;
      if (janet_checktype(kv->key, JANET_NIL))
        continue;
      if (jdn_bad(kv->key, depth - 1) || jdn_bad(kv->value, depth - 1))
        return 1;
    }
    return 0;
  }
  case JANET_STRUCT: {
    JanetStruct st = janet_unwrap_struct(x);
    int32_t i, n = janet_struct_capacity(st);
    for (i = 0; i < n; i++) {
      const JanetKV *kv = st + i;
      if (janet_checktype(kv->key, JANET_NIL))
        continue;
      if (jdn_bad(kv->key, depth - 1) || jdn_bad(kv->value, depth - 1))
        return 1;
    }
    return 0;
  }
  default:
    return 1;
  }
}

/* Printed length of a tuple of integers, the way %j writes it, or 0
 * when the value is not that shape. The formatter then gets a buffer
 * of that size instead of doubling past it. */
static size_t int_tuple_chars(Janet x) {
  JanetTuple t;
  int32_t i, n;
  size_t len;
  if (!janet_checktype(x, JANET_TUPLE))
    return 0;
  t = janet_unwrap_tuple(x);
  n = janet_tuple_length(t);
  len = 2;
  for (i = 0; i < n; i++) {
    double d;
    int64_t v;
    uint64_t u;
    size_t part;
    if (!janet_checktype(t[i], JANET_NUMBER))
      return 0;
    d = janet_unwrap_number(t[i]);
    if (d > (double)INT64_MAX || d < (double)INT64_MIN)
      return 0;
    v = (int64_t)d;
    if ((double)v != d)
      return 0;
    if (v == INT64_MIN)
      return 0;
    part = v < 0 ? 1 : 0;
    u = v < 0 ? (uint64_t)(-v) : (uint64_t)v;
    do {
      part++;
      u /= 10;
    } while (u);
    if (i)
      len++;
    len += part;
  }
  return len;
}

/* A string is its text. Anything else is %j into the caller's buffer,
 * which the caller then owns. A panic releases that buffer; the reason
 * is then the fixed string. */
static const char *error_text(Janet res, JanetBuffer *buf, int *heap) {
  JanetTryState ts;
  JanetSignal sig;
  if (heap != NULL)
    *heap = 0;
  if (janet_checktype(res, JANET_STRING))
    return (const char *)janet_unwrap_string(res);
  sig = janet_try(&ts);
  if (sig) {
    janet_restore(&ts);
    buf->data = *(uint8_t *volatile *)&buf->data;
    janet_buffer_deinit(buf);
    buf->data = NULL;
    buf->capacity = 0;
    buf->count = 0;
    return unprintable_error;
  }
  {
    size_t need = int_tuple_chars(res);
    if (need > 0 && need < (size_t)INT32_MAX - 1)
      janet_buffer_ensure(buf, (int32_t)need + 64, 1);
  }
  janet_formatb(buf, "%j", res);
  janet_buffer_push_u8(buf, 0);
  janet_restore(&ts);
  if (heap != NULL)
    *heap = 1;
  return (const char *)buf->data;
}

static capnp_rpc_capability_t rpc_restore_cb(void *ctx, const capnp_ptr_t *object_id) {
  rpc_conn_wrap *w = (rpc_conn_wrap *)ctx;
  capnp_rpc_capability_t out;
  restore_roots roots;
  capnp_msg_wrap *msg;
  capnp_ptr_t owned;
  Janet args[1];
  Janet res = janet_wrap_nil();
  JanetFiber *fib;
  JanetSignal sig;
  janet_cap *cap;
  rpc_extra *extra;
  memset(&out, 0, sizeof out);
  memset(&roots, 0, sizeof roots);
  extra = extra_find(w);
  if (extra == NULL || !janet_checktype(extra->restorer, JANET_FUNCTION) ||
      object_id == NULL)
    return out;
  restore_root(&roots, extra->restorer);
  msg = janet_abstract(&msg_type, sizeof(*msg));
  memset(msg, 0, sizeof(*msg));
  capnp_message_init(&msg->msg);
  restore_root(&roots, janet_wrap_abstract(msg));
  if (own_message_ptr(msg, object_id, &owned) != 0)
    goto done;
  args[0] = make_ptr(janet_wrap_abstract(msg), &owned);
  restore_root(&roots, args[0]);
  fib = janet_fiber(janet_unwrap_function(extra->restorer), 64, 1, args);
  if (fib == NULL) {
    capnp_rpc_fail(CAPNP_RPC_EXCEPTION_FAILED, "arity mismatch");
    goto done;
  }
  restore_root(&roots, janet_wrap_fiber(fib));
  sig = janet_continue(fib, janet_wrap_nil(), &res);
  if (sig != JANET_SIGNAL_OK) {
    JanetBuffer buf;
    const char *why;
    int heap = 0;
    janet_buffer_init(&buf, 0);
    why = error_text(res, &buf, &heap);
    if (heap) {
      /* Drop the slack past the text before the reply copies the reason. */
      if (buf.count > 0 && buf.capacity > buf.count) {
        uint8_t *shrunk = janet_realloc(buf.data, buf.count);
        if (shrunk != NULL) {
          buf.data = shrunk;
          buf.capacity = buf.count;
          why = (const char *)shrunk;
        }
      }
      buf.data = NULL;
      buf.count = 0;
      buf.capacity = 0;
      capnp_rpc_fail_owned(CAPNP_RPC_EXCEPTION_FAILED, (char *)why);
    } else {
      /* Init reserves 4 bytes. A string error does not adopt that block. */
      janet_buffer_deinit(&buf);
      capnp_rpc_fail(CAPNP_RPC_EXCEPTION_FAILED, why);
    }
    restore_unroot(&roots);
    return out;
  }
  if (janet_checktype(res, JANET_NIL))
    goto done;
  if (!janet_checktype(res, JANET_FUNCTION)) {
    char why[64];
    const char *tn = "value";
    unsigned t = (unsigned)janet_type(res);
    if (t < 16)
      tn = janet_type_names[t];
    snprintf(why, sizeof why, "restorer returned a %s", tn);
    capnp_rpc_fail(CAPNP_RPC_EXCEPTION_FAILED, why);
    goto done;
  }
  restore_root(&roots, res);
  cap = (janet_cap *)malloc(sizeof *cap);
  if (cap == NULL) {
    capnp_rpc_fail(CAPNP_RPC_EXCEPTION_FAILED, "out of memory");
    goto done;
  }
  cap->conn = w;
  cap->handler = res;
  cap->next = extra->caps;
  extra->caps = cap;
  out.server = cap;
  out.dispatch = janet_cap_dispatch;
done:
  restore_unroot(&roots);
  return out;
}

static Janet cfun_rpc_serve(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  janet_fixarity(argc, 2);
  janet_checktypes(argv[1], JANET_TFLAG_FUNCTION);
  w->handler = argv[1];
  w->has_handler = 1;
  capnp_rpc_set_bootstrap(&w->conn, w, janet_dispatch);
  return janet_wrap_nil();
}

static Janet cfun_rpc_restore(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w;
  rpc_extra *extra;
  janet_fixarity(argc, 2);
  w = get_rpc(argv, 0);
  if (!janet_checktype(argv[1], JANET_FUNCTION))
    janet_panicf("capnp/rpc-restore: expected a function, got %v", argv[1]);
  extra = extra_get(w);
  if (extra == NULL)
    janet_panic("capnp/rpc-restore: out of memory");
  extra->restorer = argv[1];
  capnp_rpc_set_restorer(&w->conn, w, rpc_restore_cb);
  return janet_wrap_nil();
}

static Janet cfun_rpc_fail(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 2);
  return janet_wrap_boolean(
      capnp_rpc_fail(janet_getinteger(argv, 0),
                     (const char *)janet_getstring(argv, 1)) == 0);
}

typedef struct {
  int fd;
} rpc_listen_wrap;

static int listen_gc(void *p, size_t len) {
  (void)len;
  rpc_listen_wrap *w = (rpc_listen_wrap *)p;
  if (w->fd >= 0)
    close(w->fd);
  w->fd = -1;
  return 0;
}

static const JanetAbstractType listen_type = {
    .name = "capnp/rpc-listener",
    .gc = listen_gc,
};

static Janet cfun_rpc_listen_tcp(int32_t argc, Janet *argv) {
  const char *host;
  uint16_t port, bound = 0;
  int fd = -1;
  rpc_listen_wrap *w;
  janet_fixarity(argc, 2);
  host = janet_getcstring(argv, 0);
  port = get_u16_arg(argv, 1, "capnp/rpc-listen-tcp", "port");
  if (capnp_listen_tcp(host, port, &fd, &bound) != CAPNP_OK)
    janet_panic("capnp/rpc-listen-tcp: bind failed");
  w = janet_abstract(&listen_type, sizeof(*w));
  w->fd = fd;
  {
    Janet pair[2];
    pair[0] = janet_wrap_abstract(w);
    pair[1] = janet_wrap_number((double)bound);
    return janet_wrap_tuple(janet_tuple_n(pair, 2));
  }
}

static Janet cfun_rpc_listen_unix(int32_t argc, Janet *argv) {
  const char *path;
  int fd = -1;
  rpc_listen_wrap *w;
  janet_fixarity(argc, 1);
  path = janet_getcstring(argv, 0);
  if (capnp_listen_unix(path, &fd) != CAPNP_OK)
    janet_panic("capnp/rpc-listen-unix: bind failed");
  w = janet_abstract(&listen_type, sizeof(*w));
  w->fd = fd;
  return janet_wrap_abstract(w);
}

static Janet accept_conn(int lfd) {
  int fd = -1;
  rpc_conn_wrap *w;
  if (capnp_accept_fd(lfd, &fd) != CAPNP_OK)
    janet_panic("capnp/rpc-accept: accept failed");
  w = janet_abstract(&rpc_type, sizeof(*w));
  memset(w, 0, sizeof(*w));
  w->fd = fd;
  capnp_rpc_init(&w->conn, rpc_send_cb, w);
  return janet_wrap_abstract(w);
}

static Janet cfun_rpc_accept(int32_t argc, Janet *argv) {
  rpc_listen_wrap *l;
  janet_fixarity(argc, 1);
  l = janet_getabstract(argv, 0, &listen_type);
  return accept_conn(l->fd);
}

static Janet dial_conn(int fd) {
  rpc_conn_wrap *w = janet_abstract(&rpc_type, sizeof(*w));
  memset(w, 0, sizeof(*w));
  w->fd = fd;
  capnp_rpc_init(&w->conn, rpc_send_cb, w);
  return janet_wrap_abstract(w);
}

static Janet cfun_rpc_dial_tcp(int32_t argc, Janet *argv) {
  int fd = -1;
  const char *host;
  uint16_t port;
  janet_fixarity(argc, 2);
  host = janet_getcstring(argv, 0);
  port = get_u16_arg(argv, 1, "capnp/rpc-dial-tcp", "port");
  if (capnp_dial_tcp(host, port, &fd) != CAPNP_OK)
    janet_panic("capnp/rpc-dial-tcp: connect failed");
  return dial_conn(fd);
}

static Janet cfun_rpc_dial_unix(int32_t argc, Janet *argv) {
  int fd = -1;
  janet_fixarity(argc, 1);
  if (capnp_dial_unix(janet_getcstring(argv, 0), &fd) != CAPNP_OK)
    janet_panic("capnp/rpc-dial-unix: connect failed");
  return dial_conn(fd);
}

static Janet cfun_rpc_recv(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  int bad;
  janet_fixarity(argc, 1);
  if (w->fd < 0)
    janet_panic("capnp/rpc-recv: connection has no socket");
  bad = capnp_rpc_recv_fd(&w->conn, w->fd);
  if (bad == CAPNP_ERR_FLOW) {
    raise_pending(w);
    janet_panic("capnp/rpc-recv: unanswered calls exceed the flow limit");
  }
  if (bad == CAPNP_ERR_FRAMING || bad == CAPNP_ERR_BOUNDS ||
      bad == CAPNP_ERR_IO || bad == CAPNP_ERR_ALLOC)
    janet_panic("capnp/rpc-recv: short frame");
  if (bad) {
    raise_pending(w);
    janet_panic("capnp/rpc-recv: rejected frame");
  }
  raise_pending(w);
  return janet_wrap_nil();
}

static Janet cfun_rpc_set_flow_limit(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  janet_fixarity(argc, 2);
  if (capnp_rpc_set_flow_limit(&w->conn, janet_getsize(argv, 1)) != CAPNP_OK)
    janet_panic("capnp/rpc-set-flow-limit: out of memory");
  return janet_wrap_nil();
}

static Janet cfun_rpc_answer_cap(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  int id;
  janet_fixarity(argc, 2);
  id = capnp_rpc_answer_cap_id(
      &w->conn, get_u32_arg(argv, 1, "capnp/rpc-answer-cap", "question id"));
  if (id < 0)
    janet_panic("capnp/rpc-answer-cap: no capability");
  return janet_wrap_number((double)id);
}

typedef struct {
  capnp_rpc_stream_t stream;
} rpc_stream_wrap;

static const JanetAbstractType stream_type = {
    .name = "capnp/rpc-stream",
};

static Janet cfun_rpc_stream(int32_t argc, Janet *argv) {
  rpc_stream_wrap *s;
  janet_fixarity(argc, 1);
  s = janet_abstract(&stream_type, sizeof(*s));
  capnp_rpc_stream_init(&s->stream, janet_getinteger(argv, 0));
  return janet_wrap_abstract(s);
}

static Janet cfun_rpc_stream_send(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  rpc_stream_wrap *s = janet_getabstract(argv, 1, &stream_type);
  rpc_fill fill;
  uint32_t cap;
  uint64_t iface;
  uint16_t method;
  int rc;
  janet_arity(argc, 7, 8);
  memset(&fill, 0, sizeof(fill));
  cap = get_u32_arg(argv, 2, "capnp/rpc-stream-send", "capability id");
  iface = janet_getuinteger64(argv, 3);
  method = get_u16_arg(argv, 4, "capnp/rpc-stream-send", "method id");
  fill.dwords = get_word_count(argv, 5, "capnp/rpc-stream-send");
  fill.pwords = get_word_count(argv, 6, "capnp/rpc-stream-send");
  fill.fill = argc == 8 ? argv[7] : janet_wrap_nil();
  if (argc == 8)
    require_fill(argv[7]);
  rc = capnp_rpc_stream_send(&w->conn, &s->stream, cap, iface, method,
                             fill.dwords, fill.pwords,
                             argc == 8 ? rpc_fill_cb : NULL,
                             argc == 8 ? &fill : NULL);
  raise_fill(&fill);
  if (rc)
    janet_panic("capnp/rpc-stream-send: rejected");
  return janet_wrap_number((double)s->stream.qids[s->stream.nout - 1]);
}

static Janet cfun_rpc_stream_finish(int32_t argc, Janet *argv) {
  rpc_conn_wrap *w = get_rpc(argv, 0);
  rpc_stream_wrap *s = janet_getabstract(argv, 1, &stream_type);
  janet_fixarity(argc, 2);
  if (capnp_rpc_stream_finish(&w->conn, &s->stream))
    janet_panic("capnp/rpc-stream-finish: a call failed");
  return janet_wrap_nil();
}

#ifdef CAPNP_JANET_TEST_HOOKS
static int victim_freed;
static Janet swap_victim;
static int swap_victim_rooted;

static int victim_gc(void *p, size_t len) {
  (void)p;
  (void)len;
  victim_freed++;
  return 0;
}

static const JanetAbstractType victim_type = {
    .name = "capnp/root-victim",
    .gc = victim_gc,
};

static void drop_swap_victim(void) {
  if (!swap_victim_rooted)
    return;
  janet_gcunroot(swap_victim);
  swap_victim = janet_wrap_nil();
  swap_victim_rooted = 0;
}

static Janet cfun_builder_ptr_live(int32_t argc, Janet *argv) {
  (void)argv;
  janet_fixarity(argc, 0);
  return janet_wrap_integer(builder_ptr_live);
}

/* A fill cfunction shares argv with the caller. Clearing the slot must
 * not keep the builder rooted, and storing another rooted abstract must
 * not unroot that abstract. */
static Janet cfun_fill_nil(int32_t argc, Janet *argv) {
  janet_fixarity(argc, 1);
  argv[0] = janet_wrap_nil();
  return janet_wrap_nil();
}

/* One root, taken here, is what makes a bad unroot observable. The call
 * unroots the copies it took before the call, so this root stays. A helper
 * that unroots the live slot drops it and the next collection frees the
 * abstract. victim-freed drops the root once the test has checked that. */
static Janet cfun_fill_swap(int32_t argc, Janet *argv) {
  Janet extra;
  janet_fixarity(argc, 1);
  extra = janet_wrap_abstract(janet_abstract(&victim_type, sizeof(int)));
  janet_gcroot(extra);
  swap_victim = extra;
  swap_victim_rooted = 1;
  argv[0] = extra;
  return janet_wrap_nil();
}

static Janet cfun_victim_freed(int32_t argc, Janet *argv) {
  janet_arity(argc, 0, 1);
  if (argc == 1 && janet_truthy(argv[0]))
    drop_swap_victim();
  return janet_wrap_integer(victim_freed);
}
#endif

static const JanetReg capnp_cfuns[] = {
    {"message-from-buffer", cfun_message_from_buffer,
     "(capnp/message-from-buffer buf)\n\n"
     "Deserialize a stream-framed Cap'n message (copy)."},
    {"message-view-buffer", cfun_message_view_buffer,
     "(capnp/message-view-buffer buf)\n\n"
     "Zero-copy view of a stream-framed Cap'n message; buf must stay live. "
     "A later read still sees the message bytes after the buffer grows."},
    {"root", cfun_root, "(capnp/root msg)\n\nRoot pointer of the message."},
    {"kind", cfun_kind, "(capnp/kind ptr)\n\n:null | :struct | :list | :cap"},
    {"getp", cfun_getp, "(capnp/getp struct-ptr index)\n\nPointer slot."},
    {"get-u8", cfun_get_u8,
     "(capnp/get-u8 struct-ptr byte-offset &opt schema-default)"},
    {"get-i8", cfun_get_i8,
     "(capnp/get-i8 struct-ptr byte-offset &opt schema-default)"},
    {"get-u16", cfun_get_u16,
     "(capnp/get-u16 struct-ptr byte-offset &opt schema-default)"},
    {"get-i16", cfun_get_i16,
     "(capnp/get-i16 struct-ptr byte-offset &opt schema-default)"},
    {"get-u32", cfun_get_u32,
     "(capnp/get-u32 struct-ptr byte-offset &opt schema-default)"},
    {"get-i32", cfun_get_i32,
     "(capnp/get-i32 struct-ptr byte-offset &opt schema-default)"},
    {"get-u64", cfun_get_u64,
     "(capnp/get-u64 struct-ptr byte-offset &opt schema-default)"},
    {"get-i64", cfun_get_i64,
     "(capnp/get-i64 struct-ptr byte-offset &opt schema-default)"},
    {"get-f32", cfun_get_f32,
     "(capnp/get-f32 struct-ptr byte-offset &opt schema-default)"},
    {"get-f64", cfun_get_f64,
     "(capnp/get-f64 struct-ptr byte-offset &opt schema-default)"},
    {"get-bool", cfun_get_bool,
     "(capnp/get-bool struct-ptr bit-offset &opt schema-default)"},
    {"get-text", cfun_get_text,
     "(capnp/get-text struct-ptr ptr-index)\n\n"
     "Text at pointer slot. On an aliased buffer, a later call still reads "
     "the message after the buffer grows."},
    {"get-data", cfun_get_data,
     "(capnp/get-data struct-ptr ptr-index)\n\n"
     "Data at pointer slot. On an aliased buffer, a later call still reads "
     "the message after the buffer grows."},
    {"text-view", cfun_text_view,
     "(capnp/text-view struct-ptr ptr-index)\n\n"
     "Borrowed text. Valid while the message is reachable. "
     "A view of an aliased buffer stores an offset into that buffer, "
     "so growth of the buffer keeps the view readable. "
     "capnp/get-text still returns an owned string."},
    {"data-view", cfun_data_view,
     "(capnp/data-view struct-ptr ptr-index)\n\n"
     "Borrowed data. Valid while the message is reachable. "
     "A view of an aliased buffer stores an offset into that buffer, "
     "so growth of the buffer keeps the view readable. "
     "capnp/get-data still returns an owned string."},
    {"list-len", cfun_list_len, "(capnp/list-len list-ptr)"},
    {"list-getp", cfun_list_getp, "(capnp/list-getp list-ptr index)"},
    {"list-get-text", cfun_list_get_text,
     "(capnp/list-get-text list-ptr index)\n\nElement of List(Text)."},
    {"list-text-view", cfun_list_text_view,
     "(capnp/list-text-view list-ptr index)\n\n"
     "Borrowed element of List(Text). Growth of an aliased buffer keeps "
     "the view readable. capnp/list-get-text still copies, and a later "
     "call still reads that element."},
    {"list-get-bool", cfun_list_get_bool,
     "(capnp/list-get-bool list index &opt default)"},
    {"list-get-i8", cfun_list_get_i8,
     "(capnp/list-get-i8 list index &opt default)"},
    {"list-get-u8", cfun_list_get_u8,
     "(capnp/list-get-u8 list index &opt default)"},
    {"list-get-i16", cfun_list_get_i16,
     "(capnp/list-get-i16 list index &opt default)"},
    {"list-get-u16", cfun_list_get_u16,
     "(capnp/list-get-u16 list index &opt default)"},
    {"list-get-i32", cfun_list_get_i32,
     "(capnp/list-get-i32 list index &opt default)"},
    {"list-get-u32", cfun_list_get_u32,
     "(capnp/list-get-u32 list index &opt default)"},
    {"list-get-i64", cfun_list_get_i64,
     "(capnp/list-get-i64 list index &opt default)"},
    {"list-get-u64", cfun_list_get_u64,
     "(capnp/list-get-u64 list index &opt default)"},
    {"list-get-f32", cfun_list_get_f32,
     "(capnp/list-get-f32 list index &opt default)"},
    {"list-get-f64", cfun_list_get_f64,
     "(capnp/list-get-f64 list index &opt default)"},
    {"list-get-field-bool", cfun_list_get_field_bool,
     "(capnp/list-get-field-bool list index bit-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-bool (capnp/list-getp list index) "
     "bit-offset schema-default), without a pointer value per element."},
    {"list-get-field-i8", cfun_list_get_field_i8,
     "(capnp/list-get-field-i8 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-i8 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-u8", cfun_list_get_field_u8,
     "(capnp/list-get-field-u8 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-u8 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-i16", cfun_list_get_field_i16,
     "(capnp/list-get-field-i16 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-i16 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-u16", cfun_list_get_field_u16,
     "(capnp/list-get-field-u16 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-u16 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-i32", cfun_list_get_field_i32,
     "(capnp/list-get-field-i32 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-i32 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-u32", cfun_list_get_field_u32,
     "(capnp/list-get-field-u32 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-u32 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-i64", cfun_list_get_field_i64,
     "(capnp/list-get-field-i64 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-i64 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-u64", cfun_list_get_field_u64,
     "(capnp/list-get-field-u64 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-u64 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-f32", cfun_list_get_field_f32,
     "(capnp/list-get-field-f32 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-f32 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-get-field-f64", cfun_list_get_field_f64,
     "(capnp/list-get-field-f64 list index byte-offset &opt schema-default)\n\n"
     "Same value and checks as (capnp/get-f64 (capnp/list-getp list index) "
     "byte-offset schema-default), without a pointer value per element."},
    {"list-bytes", cfun_list_bytes,
     "(capnp/list-bytes list &opt dest)\n\n"
     "Return a buffer of the raw little-endian bytes. dest, when passed, "
     "must be a buffer, and its length becomes the payload size. dest "
     "may be the buffer that holds the message.\n\n"
     "(capnp/list-bytes body pointer-index kind bytes &opt count)\n\n"
     "Write that buffer and return the body. kind is :bool, :i8, :u8, "
     ":i16, :u16, :i32, :u32, :i64, :u64, :f32, or :f64. count is the "
     "element count. A bool list requires count, because 1 byte holds 8 "
     "elements. Other kinds infer count when the byte length is a multiple "
     "of the width. Bits are packed least-significant bit first."},
    {"new-builder", cfun_new_builder,
     "(capnp/new-builder &opt first-segment-words)\n\n"
     "Create a growable message arena."},
    {"init-root", cfun_init_root,
     "(capnp/init-root builder data-words pointer-words)\n\n"
     "Initialize and return the root struct body."},
    {"alloc-struct", cfun_alloc_struct,
     "(capnp/alloc-struct slot data-words pointer-words)\n\n"
     "Allocate a struct at a bare pointer slot, such as an RPC result."},
    {"init-struct", cfun_init_struct,
     "(capnp/init-struct body pointer-index data-words pointer-words)\n\n"
     "Initialize and return a nested struct body."},
    {"init-struct-list", cfun_init_struct_list,
     "(capnp/init-struct-list body pointer-index count data-words "
     "pointer-words)\n\nInitialize a List(Struct) in the same arena."},
    {"init-ptr-list", cfun_init_ptr_list,
     "(capnp/init-ptr-list body pointer-index count)\n\n"
     "Initialize a list of pointers. Each element is a 0-data, 1-pointer "
     "body, so struct-list-at then set-text or init-struct fills it."},
    {"struct-list-at", cfun_struct_list_at,
     "(capnp/struct-list-at list index)\n\nMutable struct-list element."},
    {"struct-list-set-bool", cfun_struct_list_set_bool,
     "(capnp/struct-list-set-bool list index bit-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-bool (capnp/struct-list-at list "
     "index) bit-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-i8", cfun_struct_list_set_i8,
     "(capnp/struct-list-set-i8 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-i8 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-u8", cfun_struct_list_set_u8,
     "(capnp/struct-list-set-u8 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-u8 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-i16", cfun_struct_list_set_i16,
     "(capnp/struct-list-set-i16 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-i16 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-u16", cfun_struct_list_set_u16,
     "(capnp/struct-list-set-u16 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-u16 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-i32", cfun_struct_list_set_i32,
     "(capnp/struct-list-set-i32 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-i32 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-u32", cfun_struct_list_set_u32,
     "(capnp/struct-list-set-u32 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-u32 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-i64", cfun_struct_list_set_i64,
     "(capnp/struct-list-set-i64 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-i64 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-u64", cfun_struct_list_set_u64,
     "(capnp/struct-list-set-u64 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-u64 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-f32", cfun_struct_list_set_f32,
     "(capnp/struct-list-set-f32 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-f32 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"struct-list-set-f64", cfun_struct_list_set_f64,
     "(capnp/struct-list-set-f64 list index byte-offset value "
     "&opt schema-default)\n\n"
     "Same bytes and checks as (capnp/set-f64 (capnp/struct-list-at list "
     "index) byte-offset value schema-default), without a body value per "
     "element. Returns the list."},
    {"finish-builder", cfun_finish_builder,
     "(capnp/finish-builder builder)\n\nSerialize as a stream-framed buffer."},
    {"set-u8", cfun_set_u8,
     "(capnp/set-u8 body byte-offset value &opt schema-default)"},
    {"set-i8", cfun_set_i8,
     "(capnp/set-i8 body byte-offset value &opt schema-default)"},
    {"set-u16", cfun_set_u16,
     "(capnp/set-u16 body byte-offset value &opt schema-default)"},
    {"set-i16", cfun_set_i16,
     "(capnp/set-i16 body byte-offset value &opt schema-default)"},
    {"set-u32", cfun_set_u32,
     "(capnp/set-u32 body byte-offset value &opt schema-default)"},
    {"set-i32", cfun_set_i32,
     "(capnp/set-i32 body byte-offset value &opt schema-default)"},
    {"set-u64", cfun_set_u64,
     "(capnp/set-u64 body byte-offset value &opt schema-default)"},
    {"set-i64", cfun_set_i64,
     "(capnp/set-i64 body byte-offset value &opt schema-default)"},
    {"set-f32", cfun_set_f32,
     "(capnp/set-f32 body byte-offset value &opt schema-default)"},
    {"set-f64", cfun_set_f64,
     "(capnp/set-f64 body byte-offset value &opt schema-default)"},
    {"set-bool", cfun_set_bool,
     "(capnp/set-bool body bit-offset value &opt schema-default)"},
    {"set-text", cfun_set_text,
     "(capnp/set-text body pointer-index value)"},
    {"set-data", cfun_set_data,
     "(capnp/set-data body pointer-index value)"},
    {"clear-pointer", cfun_clear_pointer,
     "(capnp/clear-pointer body pointer-index)\n\nZero the object that pointer reaches, then the pointer word, and return the body. A live capability clears and the slot is zeroed. An unknown pointer word, a list of pointers whose elements run past the segment allocation, or a body larger than the segment allocation returns an error and leaves the words in place. A short pointer cycle zeroes the pointer words and returns the body. A cycle first seen with 65 pointer frames already on the walk returns an error and leaves the words in place. The segment used length stays where it was."},
    {"set-list-bool", cfun_set_list_bool,
     "(capnp/set-list-bool body pointer-index values)"},
    {"set-list-i8", cfun_set_list_i8,
     "(capnp/set-list-i8 body pointer-index values)"},
    {"set-list-u8", cfun_set_list_u8,
     "(capnp/set-list-u8 body pointer-index values)"},
    {"set-list-i16", cfun_set_list_i16,
     "(capnp/set-list-i16 body pointer-index values)"},
    {"set-list-u16", cfun_set_list_u16,
     "(capnp/set-list-u16 body pointer-index values)"},
    {"set-list-i32", cfun_set_list_i32,
     "(capnp/set-list-i32 body pointer-index values)"},
    {"set-list-u32", cfun_set_list_u32,
     "(capnp/set-list-u32 body pointer-index values)"},
    {"set-list-i64", cfun_set_list_i64,
     "(capnp/set-list-i64 body pointer-index values)"},
    {"set-list-u64", cfun_set_list_u64,
     "(capnp/set-list-u64 body pointer-index values)"},
    {"set-list-f32", cfun_set_list_f32,
     "(capnp/set-list-f32 body pointer-index values)"},
    {"set-list-f64", cfun_set_list_f64,
     "(capnp/set-list-f64 body pointer-index values)"},
    {"set-list-text", cfun_set_list_text,
     "(capnp/set-list-text body pointer-index values)"},
    {"set-list-void", cfun_set_list_void,
     "(capnp/set-list-void body pointer-index count)"},
    {"rpc-connect", cfun_rpc_connect,
     "(capnp/rpc-connect)\n\n"
     "Client vat. Outgoing frames queue until rpc-flush."},
    {"rpc-flush", cfun_rpc_flush,
     "(capnp/rpc-flush conn)\n\n"
     "Array of framed messages queued since the last flush."},
    {"rpc-handle", cfun_rpc_handle,
     "(capnp/rpc-handle conn frame)\n\nFeed one framed reply from the peer."},
    {"rpc-bootstrap", cfun_rpc_bootstrap,
     "(capnp/rpc-bootstrap conn)\n\nSend Bootstrap. Returns the question id."},
    {"rpc-call", cfun_rpc_call,
     "(capnp/rpc-call conn cap-id interface-id method-id data-words "
     "pointer-words &opt fill)\n\n"
     "fill receives the parameter struct and must not keep it."},
    {"rpc-answered?", cfun_rpc_answered,
     "(capnp/rpc-answered? conn question-id)"},
    {"rpc-failed?", cfun_rpc_failed, "(capnp/rpc-failed? conn question-id)"},
    {"rpc-answer", cfun_rpc_answer,
     "(capnp/rpc-answer conn question-id)\n\nResults struct of an answer."},
    {"rpc-finish", cfun_rpc_finish,
     "(capnp/rpc-finish conn question-id)\n\nSend Finish for a question."},
    {"rpc-serve", cfun_rpc_serve,
     "(capnp/rpc-serve conn handler)\n\n"
     "handler is (fn [interface-id method-id params results] ...). "
     "params and results are valid only for the call."},
    {"rpc-restore", cfun_rpc_restore,
     "(capnp/rpc-restore conn restorer)\n\n"
     "restorer is (fn [object-id] handler-or-nil). The id is Bootstrap "
     "text and is valid only for the call. Nil declines. A function is "
     "the rpc-serve handler. capnp/rpc-fail, then nil, sends that "
     "exception. A throw or any other return fails with its reason, or "
     "\"could not print error\" when the reason cannot be printed. A "
     "failed read, including zero-length text, a text past the traversal "
     "limit, or a byte list whose last byte is not NUL, does not call "
     "the restorer. With no id, the "
     "bootstrap is used when one is set, otherwise the empty name. When "
     "neither a bootstrap nor a restorer is set, the call is the "
     "no-bootstrap refusal. No restorer, or a decline, refuses the name.\n"},
    {"rpc-fail", cfun_rpc_fail,
     "(capnp/rpc-fail type reason)\n\n"
     "From inside an rpc-serve handler that then returns a non-zero "
     "number: answer the call with an exception of Exception.type `type` "
     "(0 failed, 1 overloaded, 2 disconnected, 3 unimplemented) carrying "
     "`reason`. Returns false outside a handler."},
    {"rpc-listen-tcp", cfun_rpc_listen_tcp,
     "(capnp/rpc-listen-tcp host port)\n\nReturns [listener bound-port]."},
    {"rpc-listen-unix", cfun_rpc_listen_unix,
     "(capnp/rpc-listen-unix path)"},
    {"rpc-accept", cfun_rpc_accept,
     "(capnp/rpc-accept listener)\n\nA connected vat."},
    {"rpc-dial-tcp", cfun_rpc_dial_tcp, "(capnp/rpc-dial-tcp host port)"},
    {"rpc-dial-unix", cfun_rpc_dial_unix, "(capnp/rpc-dial-unix path)"},
    {"rpc-recv", cfun_rpc_recv,
     "(capnp/rpc-recv conn)\n\nRead one frame from the socket and handle it. "
     "Panics without reading while unanswered calls exceed the flow limit."},
    {"rpc-set-flow-limit", cfun_rpc_set_flow_limit,
     "(capnp/rpc-set-flow-limit conn words)\n\n"
     "Stop reading while calls not yet returned hold more than words "
     "words of Call messages, as RpcSystem::setFlowLimit does."},
    {"rpc-answer-cap", cfun_rpc_answer_cap,
     "(capnp/rpc-answer-cap conn question-id)"},
    {"rpc-stream", cfun_rpc_stream,
     "(capnp/rpc-stream window-bytes)\n\n"
     "Byte budget for unacknowledged stream calls. Below 1 uses 65536."},
    {"rpc-stream-send", cfun_rpc_stream_send,
     "(capnp/rpc-stream-send conn stream cap-id interface-id method-id "
     "data-words pointer-words &opt fill)"},
    {"rpc-stream-finish", cfun_rpc_stream_finish,
     "(capnp/rpc-stream-finish conn stream)"},
    {"build-message", cfun_build_message,
     "(capnp/build-message dwords pwords fields)\n\n"
     "Build a framed root struct. fields: array of "
     "[:u16|:u32|:u64|:f64|:bool|:text off val]."},
#ifdef CAPNP_JANET_TEST_HOOKS
    {"builder-ptr-live", cfun_builder_ptr_live,
     "(capnp/builder-ptr-live)\n\n"
     "How many capnp/builder-ptr values have not been collected."},
    {"fill-nil", cfun_fill_nil,
     "(capnp/fill-nil params)\n\n"
     "Parameter fill that clears its argument slot."},
    {"fill-swap", cfun_fill_swap,
     "(capnp/fill-swap params)\n\n"
     "Parameter fill that stores a separately rooted abstract in the slot."},
    {"victim-freed", cfun_victim_freed,
     "(capnp/victim-freed &opt drop)\n\n"
     "How many abstracts fill-swap rooted have since been collected. "
     "A truthy drop unroots the one fill-swap is still holding."},
#endif
    {NULL, NULL, NULL}};

/* Embedding path: the host injects into a root env that applies no import
 * prefix of its own, so bind the qualified capnp/… names here. */
void capnp_janet_register(JanetTable *env) {
  janet_cfuns_prefix(env, "capnp", capnp_cfuns);
}

void capnp_janet_env(JanetTable *env) { capnp_janet_register(env); }

/* (import capnp) prefixes every binding with the module name, so the module
 * entry binds bare names; call sites stay at capnp/build-message. */
JANET_MODULE_ENTRY(JanetTable *env) {
  janet_cfuns(env, "capnp", capnp_cfuns);
}

void capnp_janet_lookup_into(JanetTable *lookup) {
  JanetTable *tmp;

  if (!lookup)
    return;
  tmp = janet_table(32);
  capnp_janet_register(tmp);
  janet_env_lookup_into(lookup, tmp, NULL, 1);
}
