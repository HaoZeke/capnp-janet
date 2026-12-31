#ifndef CAPNP_JANET_INTERNAL_H
#define CAPNP_JANET_INTERNAL_H

/*
 * Entry points that capnp-eval needs and that are not part of the library
 * ABI. They have hidden visibility, so the shared library does not export
 * them; capnp-eval links the library objects directly. Not installed.
 */

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_dyn.h>
#include <capnp-janet/capnp_message.h>

#include <stddef.h>
#include <stdint.h>

#if (defined(__GNUC__) || defined(__clang__)) && !defined(_WIN32) &&          \
    !defined(__CYGWIN__)
#define CAPNP_JANET_HIDDEN __attribute__((visibility("hidden")))
#else
#define CAPNP_JANET_HIDDEN
#endif

/* Clang has no optimize attribute and warns on it. */
#if defined(__GNUC__) && !defined(__clang__)
#define CAPNP_OPT_SIZE __attribute__((optimize("Os")))
#else
#define CAPNP_OPT_SIZE
#endif

/* tryGetSegment. An id past the end and a zero-word segment are both
 * nullptr. A single far throws expected segment != nullptr before the
 * landing-pad bounds check. A double-far content segment throws
 * expected newSegment != nullptr after that bounds check and before
 * the pad kind check. The list-depth classifier maps both texts to
 * CAPNP_ERR_KIND. Every far reader calls this one function. */
static inline int capnp_far_seg(const capnp_message_t *m, uint32_t seg) {
  if (!m || seg >= m->nsegs || m->segs[seg].words == 0)
    return CAPNP_ERR_KIND;
  return CAPNP_OK;
}

/* The params of a call whose content pointer rpc.c++ refuses: the method
 * is handed a null pointer into this message, and the first read through
 * it, whatever it asks for, sets `capnp_poison_read`. rpc.c++ throws from
 * getParams() at that point, so the call fails with the pointer's reason. */
CAPNP_JANET_HIDDEN extern capnp_message_t capnp_poison_msg;
CAPNP_JANET_HIDDEN extern _Thread_local int capnp_poison_read;

/* MallocMessageBuilder's allocation, for byte-identical output. Every
 * segment keeps the capacity it was created with. An object goes in the
 * segment of the pointer naming it when it fits; otherwise it goes in the
 * newest segment, or a new one of max(need, next size), behind a landing
 * pad. FIXED_SIZE keeps the next size at first_words; GROW_HEURISTICALLY
 * adds each new segment's size to it. max_seg_words and force_single do
 * not apply. */
enum { CAPNP_ALLOC_FIXED_SIZE = 0, CAPNP_ALLOC_GROW_HEURISTICALLY = 1 };

CAPNP_JANET_HIDDEN void capnp_builder_init_malloc(capnp_builder_t *b,
                                                  size_t first_words,
                                                  int strategy);

/* Last zeroObject refusal, or NULL. The word is left as it was. */
CAPNP_JANET_HIDDEN const char *capnp_builder_failure(const capnp_builder_t *b);

CAPNP_JANET_HIDDEN int capnp_builder_drop_word(capnp_builder_t *b, uint32_t seg,
                                               size_t word);

/* Point `slot` at an existing struct body. The slot is the word being
 * replaced, so it is released first. The body itself is left in place. */
CAPNP_JANET_HIDDEN int capnp_builder_place_struct(const capnp_bptr_t *slot,
                                                  const capnp_bptr_t *body,
                                                  uint16_t dwords,
                                                  uint16_t pwords);

CAPNP_JANET_HIDDEN int capnp_builder_transfer_struct(const capnp_bptr_t *dst,
                                                     const capnp_bptr_t *src,
                                                     uint16_t dwords,
                                                     uint16_t pwords);
CAPNP_JANET_HIDDEN int capnp_builder_take_pointer(const capnp_bptr_t *dst,
                                                  uint16_t dst_dw,
                                                  uint16_t dst_ix,
                                                  const capnp_bptr_t *src,
                                                  uint16_t src_dw,
                                                  uint16_t src_ix);
CAPNP_JANET_HIDDEN int capnp_builder_finish_orphan(capnp_orphan_t *o,
                                                   const capnp_bptr_t *body,
                                                   uint16_t dwords,
                                                   uint16_t pwords);
/* Text and data allocated as orphans: the blob has no landing pad, and
 * the pointer write supplies one. */
/* Flat copy of the root with each struct at its full size. */
CAPNP_JANET_HIDDEN int capnp_message_set_root_flat(const capnp_message_t *m,
                                                   uint8_t **out,
                                                   size_t *out_len);

CAPNP_JANET_HIDDEN int capnp_builder_adopt_text(const capnp_bptr_t *body,
                                                uint16_t dwords,
                                                uint16_t ptr_index,
                                                const char *text,
                                                size_t text_len);
CAPNP_JANET_HIDDEN int capnp_builder_adopt_data(const capnp_bptr_t *body,
                                                uint16_t dwords,
                                                uint16_t ptr_index,
                                                const uint8_t *data,
                                                size_t data_len);
CAPNP_JANET_HIDDEN int capnp_builder_read_slot(const capnp_bptr_t *body,
                                               uint16_t dwords,
                                               uint16_t ptr_index,
                                               uint64_t *out);
CAPNP_JANET_HIDDEN int capnp_builder_write_slot_raw(const capnp_bptr_t *body,
                                                    uint16_t dwords,
                                                    uint16_t ptr_index,
                                                    uint64_t w);

CAPNP_JANET_HIDDEN int capnp_builder_scratch_struct(capnp_builder_t *b,
                                                    uint16_t dwords,
                                                    uint16_t pwords,
                                                    capnp_bptr_t *body);

/* A zeroed list of void, bit or 1/2/4/8-byte elements. `start` (may be
 * NULL) receives the first content word, to fill in little-endian. */
CAPNP_JANET_HIDDEN int capnp_builder_init_list(const capnp_bptr_t *body,
                                               uint16_t dwords,
                                               uint16_t ptr_index, int esize,
                                               uint32_t nitems,
                                               capnp_bptr_t *start);

/* capnp_dyn_init_ex reading the request with a traversal limit of
 * traversal_words instead of CAPNP_DEFAULT_TRAVERSAL_WORDS. A nonzero
 * deep_values walks default, const and annotation values to the depth of
 * a type, as `capnp` does with the schema it compiles in-process. Zero
 * keeps the reader nesting limit of 64 for them, as a plugin that reads
 * the request with the default ReaderOptions does. */
CAPNP_JANET_HIDDEN int capnp_dyn_init_limit(capnp_dyn_t **out,
                                            const uint8_t *request, size_t len,
                                            uint64_t traversal_words,
                                            int deep_values, char *err,
                                            size_t err_len);

/* Nesting allowed when a `capnp_dyn_t` encodes text or JSON, or parses
 * text, for every instance in the process. Defaults to
 * CAPNP_DEFAULT_DEPTH_LIMIT. JSON parsing keeps the limit of 64 that C++
 * JsonCodec has. */
CAPNP_JANET_HIDDEN void capnp_dyn_set_max_depth(int depth);

/* Parentheses, braces and brackets a text or JSON value may open before
 * the decoders refuse it, which they check before building the value. */
CAPNP_JANET_HIDDEN int capnp_dyn_value_nest_limit(void);

/* Bytes the text and JSON encoders of this thread have appended to or
 * moved within their output buffers, for the linear-time test. Defined
 * only when capnp_dyn.c is built with CAPNP_DYN_COUNT_COPIES. */
CAPNP_JANET_HIDDEN uint64_t capnp_dyn_encode_bytes_copied(void);

/* Text (@json 0) or JSON encoding that reads a corrupt pointer as its
 * default and goes on, as `capnp convert` does. *wire_err receives the
 * first reader error, or CAPNP_OK. Fails with CAPNP_ERR_IO when the walk
 * enters a segment whose data is NULL. */
CAPNP_JANET_HIDDEN int capnp_dyn_encode_recover(capnp_dyn_t *d,
                                                const char *type_name,
                                                const capnp_ptr_t *s,
                                                int json, int pretty,
                                                char **out, size_t *len,
                                                int *wire_err);

/* capnp_dyn_decode_json, going on after the errors JsonCodec recovers
 * from: an integer out of range or a bad numeric string takes the value
 * kj substitutes, and a list field that is not an array is empty.
 * *soft is set when one occurred; `capnp convert` then fails the run. */
CAPNP_JANET_HIDDEN int capnp_dyn_decode_json_recover(capnp_dyn_t *d,
                                                     const char *type_name,
                                                     const char *text,
                                                     size_t len, uint8_t **out,
                                                     size_t *out_len,
                                                     int *soft);
/* capnp_dyn_decode_text, going on after the errors ValueTranslator
 * reports: a value of the wrong type or an unknown field is dropped, and
 * an integer out of range is clamped. *soft is set as above. */
CAPNP_JANET_HIDDEN int capnp_dyn_decode_text_recover(capnp_dyn_t *d,
                                                     const char *type_name,
                                                     const char *text,
                                                     size_t len, uint8_t **out,
                                                     size_t *out_len,
                                                     int *soft);
/* The `capnp eval` message for the last eval path that failed, such as
 * "'nums[8]' is out-of-bounds.", or "". A message that starts with
 * "capnp/" is the "<location>: failed: <description>" line of an
 * uncaught exception in 1.6.1. */
CAPNP_JANET_HIDDEN const char *capnp_dyn_eval_msg(void);
/* capnp_dyn_error() after eval of a value that has no message form. */
#define CAPNP_DYN_EVAL_NOT_STRUCT \
  "not a struct; binary output is only available on structs"
/* Whether name[0..n) is declared at the top level of the first
 * requested file, where the compiler looks up the first name of a
 * `capnp eval` expression or a root type. 1 when the request names no
 * file. */
CAPNP_JANET_HIDDEN int capnp_dyn_main_scope_has(capnp_dyn_t *d,
                                                const char *name, size_t n);
/* Data and pointer section words of root type @type_name. Both are 0
 * when the type does not resolve. */
CAPNP_JANET_HIDDEN int capnp_dyn_root_sections(capnp_dyn_t *d,
                                               const char *type_name,
                                               uint16_t *dwords,
                                               uint16_t *pwords);
/* A `using` declaration of a schema file. The request has no node for
 * it. `scope` is the dotted name of the declaration it is nested in, ""
 * at the top level of the file. `import_name` is the string of an
 * `import` that starts the target, or NULL. `path` is the rest of the
 * target as written: ".a.b" after an import or from the file scope,
 * "a.b" looked up from the declaring scope outward. NULL when the target
 * is not a plain name path, such as a generic instance. */
typedef struct {
  uint64_t file;
  const char *scope;
  const char *name;
  const char *import_name;
  const char *path;
} capnp_eval_alias_t;
/* Aliases that capnp_dyn_eval* follows on this thread. Not copied; the
 * table must outlive those calls. */
CAPNP_JANET_HIDDEN void capnp_dyn_eval_aliases(const capnp_eval_alias_t *a,
                                               size_t n);
/* Looks up the dotted name @name, with an optional leading ".", from the
 * first requested file through nested nodes and the aliases of
 * capnp_dyn_eval_aliases, as the compiler reads a root type. 0 when it
 * names a node, with *is_struct set. 1 when the name starting at byte
 * *bad is not a member of the node before it. -1 when the request
 * cannot tell, such as for a node it does not hold. */
CAPNP_JANET_HIDDEN int capnp_dyn_type_path(capnp_dyn_t *d, const char *name,
                                           int *is_struct, size_t *bad);
/* Walks the names of eval path @expr up to its first "[" as
 * capnp_dyn_type_path does. 0 when all of them name nodes, with *id the
 * last. 1 when the name at byte *stop is not a member of node *id. -1
 * otherwise. */
CAPNP_JANET_HIDDEN int capnp_dyn_path_node(capnp_dyn_t *d, const char *expr,
                                           uint64_t *id, size_t *stop);
/* Calls @cb with the file id and the dotted path in that file of node
 * @id and of each struct, enum, interface and group its fields or its
 * const type use, directly or not, with the types their brands bind.
 * With @json, also each annotation on those nodes, their fields and
 * enumerants, and the annotation's type. */
CAPNP_JANET_HIDDEN int capnp_dyn_node_uses(
    capnp_dyn_t *d, uint64_t id, int json,
    void (*cb)(void *ctx, uint64_t file, const char *path, size_t len),
    void *ctx);
/* Id of requested file @i, and in *nimports the number of its imports.
 * Nonzero past the last file. */
CAPNP_JANET_HIDDEN int capnp_dyn_requested_file(capnp_dyn_t *d, uint32_t i,
                                                uint64_t *id,
                                                uint32_t *nimports);
/* The kj description and code location of the first error the last
 * decode_*_recover call went on after, or "" when there was none. */
CAPNP_JANET_HIDDEN const char *capnp_dyn_soft_desc(void);
/* "<location>: failed: <description>" of the kj exception `capnp convert`
 * would not catch for the last decode_*_recover call, or "". */
CAPNP_JANET_HIDDEN const char *capnp_dyn_fatal_desc(void);
CAPNP_JANET_HIDDEN const char *capnp_dyn_soft_loc(void);
/* Canonical copy of @root, a struct, list, or null. A corrupt pointer is
 * written as null and sets *soft, and a section is truncated by its raw
 * words. The result may not be canonical then; callers check. A list root
 * whose message depth_limit is zero returns CAPNP_ERR_DEPTH, as
 * copyPointer does. Fails with CAPNP_ERR_IO as above. */
CAPNP_JANET_HIDDEN int capnp_canonicalize_recover(const capnp_ptr_t *root,
                                                  uint8_t **out,
                                                  size_t *out_len, int *soft);

/* getRoot<AnyStruct>: capnp_root for a struct or null root. Any other
 * root returns CAPNP_ERR_KIND once its far pointers resolve. A non-null
 * root at depth_limit 0 returns CAPNP_ERR_DEPTH before those. */
CAPNP_JANET_HIDDEN int capnp_root_struct(capnp_message_t *m, capnp_ptr_t *out);

/* capnp_copy_ptr_to_word that keeps each struct's full size, the copy
 * C++ makes for setRoot and for a default value. Not reentrant with the
 * other copies on the same thread. */
CAPNP_JANET_HIDDEN int capnp_copy_ptr_keep_size(capnp_builder_t *b,
                                                uint32_t slot_seg,
                                                size_t slot_word,
                                                const capnp_ptr_t *src);

/* Segment bytes of one pointer, with no segment table. keep_size 0
 * trims like canonicalize. keep_size 1 keeps each struct's full size,
 * which is the copy capnp_message_set_root_flat makes of a root. */
CAPNP_JANET_HIDDEN int capnp_copy_ptr_segment(const capnp_ptr_t *src,
                                              int keep_size, uint8_t **out,
                                              size_t *out_len);

/* Bytes read ahead of the frame being handled, as C++
 * BufferedMessageStream buffers them: `data[begin..end)` is unread. */
#define CAPNP_RPC_INBUF_WORDS 8192u
typedef struct {
  uint8_t *data;
  size_t begin, end;
} capnp_rpc_inbuf_t;

struct capnp_rpc_conn;
/* The read-ahead buffer of a connection, NULL when out of memory. */
CAPNP_JANET_HIDDEN capnp_rpc_inbuf_t *
capnp_rpc_inbuf(const struct capnp_rpc_conn *c);
/* Hold senderLoopback aborts for capnp_rpc_idle from the first frame. */
CAPNP_JANET_HIDDEN void capnp_rpc_defer_loopback(struct capnp_rpc_conn *c);
/* Send an Abort of Exception.type `type`, as rpc.c++ disconnect does,
 * unless this vat has sent one already, and fail every open question. */
CAPNP_JANET_HIDDEN int capnp_rpc_abort_typed(struct capnp_rpc_conn *c,
                                             uint16_t type,
                                             const char *reason);

/* Why the last pointer read failed. Schema loading prints the 1.6.1
 * text from this. Cleared at the start of each resolve. */
enum {
  CAPNP_FAULT_NONE = 0,
  CAPNP_FAULT_STRUCT_OOB,
  CAPNP_FAULT_LIST_OOB,
  CAPNP_FAULT_OVERRUN,
  CAPNP_FAULT_BIT,
  CAPNP_FAULT_NEED_STRUCT,
  CAPNP_FAULT_NEED_LIST,
  CAPNP_FAULT_TAG,
  CAPNP_FAULT_TRAVERSAL,
  CAPNP_FAULT_DEPTH,
  CAPNP_FAULT_SEGMENT,
  CAPNP_FAULT_SEGMENT2,
  CAPNP_FAULT_FAR,
  CAPNP_FAULT_CAP,
  CAPNP_FAULT_OTHER,
  CAPNP_FAULT_FAR_TAG,
  CAPNP_FAULT_FAR_PAD
};

typedef struct {
  int what;
  uint64_t a;
  uint64_t b;
  int k;
} capnp_fault_t;

/* One schema load. The loader object holds this record, and the segment
 * table points at it for the life of that object. amp and hold are the
 * size walk's pending counts. ph is the placeholder id list for that
 * load. copy_on is the copy's second charge of a composite list body. */
struct capnp_load_st {
  capnp_fault_t fault;
  uint64_t amp;
  uint64_t hold;
  int held;
  int copy_on;
  /* Nonzero walks default, const and annotation values on load to the
   * depth of a type. Zero keeps the reader nesting limit for them. */
  int deep_values;
  uint32_t load_i;
  uint32_t early;
  uint32_t nph;
  uint32_t phcap;
  uint64_t *ph;
};

CAPNP_JANET_HIDDEN void capnp_load_bind(capnp_message_t *m,
                                       struct capnp_load_st *st);
CAPNP_JANET_HIDDEN struct capnp_load_st *
capnp_load_state(const capnp_message_t *m);
CAPNP_JANET_HIDDEN void capnp_load_set(capnp_message_t *m, int what,
                                      uint64_t a, uint64_t b, int k);
CAPNP_JANET_HIDDEN capnp_fault_t capnp_load_fault(const capnp_message_t *m);
/* Set while a schema node is read again after its size walk. A void
 * list or zero-size composite this read charges is taken off the walk's
 * pending amplification. capnp_amp_rest spends what is left. */
CAPNP_JANET_HIDDEN void capnp_load_held(capnp_message_t *m, int on);
/* Spend the amplification left after the second read. Returns 0 or a fault. */
CAPNP_JANET_HIDDEN int capnp_amp_rest(capnp_message_t *m);
/* 1, with the traversal fault set, when the pending amplification alone
 * already passes the traversal limit, as totalSize() fails in 1.6.1
 * before the node is validated. */
CAPNP_JANET_HIDDEN int capnp_amp_over(capnp_message_t *m);
/* Drop pending amplification. Used between schema nodes. */
CAPNP_JANET_HIDDEN void capnp_amp_clear(capnp_message_t *m);
/* Seed for the hash indexes of the schema loader. 1 value per process. */
CAPNP_JANET_HIDDEN uint64_t capnp_hash_seed(void);

/* Pointer `idx` as a struct, PointerReader::getStruct. A null pointer is
 * the default empty struct. Any other kind is a schema mismatch. */
CAPNP_JANET_HIDDEN int capnp_get_struct_ptr(const capnp_ptr_t *s, uint16_t idx,
                                            capnp_ptr_t *out);
/* Pointer `idx` as List(struct), PointerReader::getList(INLINE_COMPOSITE).
 * A null pointer is an empty list. A bit list is refused. Other element
 * sizes are the upgrade readListPointer allows. */
CAPNP_JANET_HIDDEN int capnp_get_struct_list(const capnp_ptr_t *s,
                                             uint16_t idx, capnp_ptr_t *out);

/* List<Data> element. getPointerElement plus readDataPointer. A composite
 * list is the upgrade of a pointer list and does not spend a struct
 * nesting level. A null pointer yields a null address and length 0. */
CAPNP_JANET_HIDDEN int capnp_list_get_elem_data(const capnp_ptr_t *list,
                                                uint32_t index,
                                                const uint8_t **out,
                                                size_t *len);
/* Composite element at the list's own nesting. Copy uses this instead of
 * getStructElement, which would spend a level. */
CAPNP_JANET_HIDDEN int capnp_composite_elem(const capnp_ptr_t *list,
                                            uint32_t index, capnp_ptr_t *out);
/* Struct-element read with no nesting left. Defined in src/capnp_builder.c. */
CAPNP_JANET_HIDDEN int capnp_nest_struct_fail(const capnp_ptr_t *list);
/* List or AnyPointer element, followed once at the list's nesting limit.
 * getPointerElement does not call getStructElement first. */
CAPNP_JANET_HIDDEN int capnp_list_follow_elem(const capnp_ptr_t *list,
                                              uint32_t index,
                                              capnp_ptr_t *out);

/* StructReader::totalSize, then the copy's amplification of pointers
 * the later read leaves closed. Bodies come back only when the size
 * walk finishes. A far pad stays charged, and a failed pointer leaves
 * those words spent. A struct body and a second far landing stay pending
 * until that read opens them. A void list counts one word per element. A
 * zero-size composite counts its tag and one word per element. The
 * later read spends that for lists it opens. The rest stays pending. */
CAPNP_JANET_HIDDEN int capnp_struct_pads(const capnp_ptr_t *node);
/* Same walk over a schema Node. Every Type and Brand under the node is
 * walked to `depth`, and every default, const and annotation value too
 * when `values` is nonzero. Every other pointer keeps the node's reader
 * depth. */
CAPNP_JANET_HIDDEN int capnp_struct_pads_node(const capnp_ptr_t *node, int depth,
                                              int values);
/* Distinct pointer words reachable from the root of m, without charging
 * the traversal limit. Data, Text and other primitive bodies count 0.
 * 0 when the message is empty or memory runs out. */
CAPNP_JANET_HIDDEN uint64_t capnp_msg_ptr_words(const capnp_message_t *m);

/* StructReader::totalSize, then unread, for capnp_canonicalize of a
 * struct root. The struct body is counted and given back, including a
 * trailing zero data word. Far landing pads are charged and are not
 * part of that count, so they stay spent. A void list and a zero-size
 * composite are not amplified here. copyPointer does that on the copy.
 * A failure leaves every charge spent and skips the unread. */
CAPNP_JANET_HIDDEN int capnp_canon_account(const capnp_ptr_t *node);

#endif
