#define _XOPEN_SOURCE 700
/*
 * capnp-eval: evaluate constants and convert messages between binary, packed,
 * flat, flat-packed, canonical, text, and json formats, matching the official
 * `capnp eval`, `capnp convert`, `capnp decode`, and `capnp encode` tools.
 *
 * The schema is parsed by `capnp compile -o-`, which is the compiler's
 * CodeGeneratorRequest. This program does not reimplement the schema language.
 */
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_canonical.h>
#include <capnp-janet/capnp_copy.h>
#include <capnp-janet/capnp_dyn.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_packed.h>
#include <capnp-janet/capnp_pointer.h>

#include "capnp_internal.h"
#include "kj_stream.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
  FMT_BINARY = 0,
  FMT_PACKED = 1,
  FMT_FLAT = 2,
  FMT_FLAT_PACKED = 3,
  FMT_CANONICAL = 4,
  FMT_TEXT = 5,
  FMT_JSON = 6
};

static int parse_fmt(const char *s) {
  if (strcmp(s, "binary") == 0)
    return FMT_BINARY;
  if (strcmp(s, "packed") == 0)
    return FMT_PACKED;
  if (strcmp(s, "flat") == 0)
    return FMT_FLAT;
  if (strcmp(s, "flat-packed") == 0)
    return FMT_FLAT_PACKED;
  if (strcmp(s, "canonical") == 0)
    return FMT_CANONICAL;
  if (strcmp(s, "text") == 0)
    return FMT_TEXT;
  if (strcmp(s, "json") == 0)
    return FMT_JSON;
  return -1;
}

static char *read_all(FILE *f, size_t *len) {
  char *buf = NULL;
  size_t n = 0, cap = 0;
  for (;;) {
    size_t got;
    if (n == cap) {
      size_t ncap = cap ? cap * 2 : 4096;
      char *p = cap > (SIZE_MAX - 1) / 2
                    ? NULL
                    : (char *)realloc(buf, ncap + 1);
      if (!p) {
        free(buf);
        return NULL;
      }
      buf = p;
      cap = ncap;
    }
    got = fread(buf + n, 1, cap - n, f);
    n += got;
    if (got == 0)
      break;
  }
  if (buf)
    buf[n] = 0;
  *len = n;
  return buf;
}

static int cmd_append(char **buf, size_t *len, size_t *cap, const char *fmt, ...) {
  va_list ap;
  int need;
  char *next;
  size_t ncap;
  va_start(ap, fmt);
  need = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (need < 0 || *len > SIZE_MAX - (size_t)need - 1)
    return -1;
  if (*len + (size_t)need + 1 > *cap) {
    ncap = *cap ? *cap : 128u;
    while (ncap < *len + (size_t)need + 1) {
      if (ncap > SIZE_MAX / 2u)
        return -1;
      ncap *= 2u;
    }
    next = (char *)realloc(*buf, ncap);
    if (!next)
      return -1;
    *buf = next;
    *cap = ncap;
  }
  va_start(ap, fmt);
  if (vsnprintf(*buf + *len, *cap - *len, fmt, ap) != need) {
    va_end(ap);
    return -1;
  }
  va_end(ap);
  *len += (size_t)need;
  return 0;
}

/* The limit capnpc-c++ and capnpc-capnp read a request from `capnp compile`
 * with. `capnp` itself loads the schema it compiles with no limit, so the
 * load also walks schema values past the nesting limit of 64. */
#define REQUEST_TRAVERSAL_WORDS (1ull << 30)

static int has_quote(const char *s) {
  return strpbrk(s, "'\"\n") != NULL;
}

/* Compiles @schema_path and the @nextra files after it, which the
 * request then lists in that order. With @quiet, the compiler's stderr
 * goes to the file @quiet names and a failure prints nothing. With @dir,
 * the compiler runs in that directory. */
static int compile_files(const char *schema_path, const char *const *extra,
                         int nextra, const char *quiet, const char *dir,
                         const char **import_dirs, int nimports,
                         capnp_dyn_t **out_dyn) {
  char *cmd = NULL;
  size_t len = 0, cap = 0;
  FILE *pipe;
  char *req = NULL;
  size_t req_len = 0;
  char why[1024];
  int i;

  if (has_quote(schema_path)) {
    fprintf(stderr, "capnp-eval: schema path has a quote\n");
    return -1;
  }
  for (i = 0; i < nextra; i++) {
    if (has_quote(extra[i]))
      return -1;
  }
  if ((quiet && has_quote(quiet)) || (dir && has_quote(dir)))
    return -1;
  if (cmd_append(&cmd, &len, &cap,
                 "INC=$(dirname \"$(dirname \"$(command -v capnp)\")\")/include; "
                 "%s%s%scapnp compile",
                 dir ? "cd '" : "", dir ? dir : "", dir ? "' && " : ""))
    goto fail;
  if (nimports == 0 && cmd_append(&cmd, &len, &cap, " -I\"$INC\""))
    goto fail;
  for (i = 0; i < nimports; i++) {
    int j;
    for (j = 0; import_dirs[i][j]; j++) {
      if (import_dirs[i][j] == '\'' || import_dirs[i][j] == '"' ||
          import_dirs[i][j] == '\n') {
        fprintf(stderr, "capnp-eval: import path has a quote\n");
        free(cmd);
        return -1;
      }
    }
    if (cmd_append(&cmd, &len, &cap, " -I'%s'", import_dirs[i]))
      goto fail;
  }
  if (cmd_append(&cmd, &len, &cap, " -o- '%s'", schema_path))
    goto fail;
  for (i = 0; i < nextra; i++) {
    if (cmd_append(&cmd, &len, &cap, " '%s'", extra[i]))
      goto fail;
  }
  if (quiet && cmd_append(&cmd, &len, &cap, " 2>'%s'", quiet))
    goto fail;
  pipe = popen(cmd, "r");
  free(cmd);
  cmd = NULL;
  if (!pipe) {
    if (!quiet)
      fprintf(stderr, "capnp-eval: could not run capnp compile\n");
    return -1;
  }
  req = read_all(pipe, &req_len);
  if (pclose(pipe) != 0 || !req) {
    if (!quiet)
      fprintf(stderr, "capnp-eval: capnp compile failed\n");
    free(req);
    return -1;
  }
  if (capnp_dyn_init_limit(out_dyn, (const uint8_t *)req, req_len,
                           REQUEST_TRAVERSAL_WORDS, 1, why,
                           sizeof(why)) != CAPNP_OK) {
    if (!quiet)
      fprintf(stderr, "capnp-eval: %s\n",
              why[0] ? why : "the schema request cannot be loaded");
    free(req);
    return -1;
  }
  free(req);
  return 0;
fail:
  fprintf(stderr, "capnp-eval: could not build the compile command\n");
  free(cmd);
  return -1;
}

static int compile_schema(const char *schema_path, const char **import_dirs,
                          int nimports, capnp_dyn_t **out_dyn) {
  return compile_files(schema_path, NULL, 0, NULL, NULL, import_dirs,
                       nimports, out_dyn);
}

/* Reader errors met converting one message. `capnp convert` recovers
 * from a soft one: it writes defaults, reports the error and goes on to
 * the next message. A fatal one ends the run. */
typedef struct {
  int soft;
  int fatal;
  /* The first soft error of the message being converted, which
   * ParseErrorCatcher prints after the message. */
  int pending;
  char desc[1024];
  char loc[64];
  /* Why the run ended, where `capnp` throws an uncaught exception. */
  char abort_msg[1024];
} conv_err_t;

static void conv_abort_note(conv_err_t *e, const char *msg) {
  if (!e->abort_msg[0])
    snprintf(e->abort_msg, sizeof(e->abort_msg), "%s", msg);
}

static void conv_abort(const conv_err_t *e) {
  fflush(stdout);
  fprintf(stderr, "capnp-eval: %s\n",
          e->abort_msg[0] ? e->abort_msg : "the message cannot be converted");
}

static void conv_note(conv_err_t *e, const char *desc, const char *loc) {
  e->soft = 1;
  if (e->pending)
    return;
  e->pending = 1;
  snprintf(e->desc, sizeof(e->desc), "%s", desc);
  snprintf(e->loc, sizeof(e->loc), "%s", loc);
}

/* The library reports a reader error by kind only, so these name the
 * kind with the kj text of its most common check. */
static void conv_note_rc(conv_err_t *e, int rc) {
  switch (rc) {
  case CAPNP_ERR_BOUNDS:
    conv_note(e, "Message contains an out-of-bounds pointer.",
              "capnp/layout.c++");
    break;
  case CAPNP_ERR_KIND:
    conv_note(e, "Schema mismatch: Message contains a pointer of the wrong "
                 "kind.",
              "capnp/layout.c++");
    break;
  case CAPNP_ERR_DEPTH:
    conv_note(e, "Message is too deeply-nested or contains cycles.  See "
                 "capnp::ReaderOptions.",
              "capnp/layout.c++");
    break;
  case CAPNP_ERR_TRAVERSAL:
    conv_note(e, "Exceeded message traversal limit.  See "
                 "capnp::ReaderOptions.",
              "capnp/arena.c++:153");
    break;
  case CAPNP_ERR_SEGMENT:
    conv_note(e, "Message contains far pointer to unknown segment.",
              "capnp/layout.c++");
    break;
  default:
    conv_note(e, "Message is invalid.", "capnp/layout.c++");
    break;
  }
}

/* getRoot on a message whose segment 0 is empty (capnp/message.c++). */
#define NO_ROOT_DESC                                                         \
  "expected segment != nullptr && segment->checkObject("                     \
  "segment->getStartPtr(), ONE * WORDS); Message did not contain a root "    \
  "pointer."
#define NO_ROOT_LOC "capnp/message.c++:99"

/* Records a reader error; nonzero when the conversion cannot go on. */
static int conv_failed(conv_err_t *e, int rc) {
  if (rc == CAPNP_ERR_IO) {
    e->fatal = 1;
    return -1;
  }
  conv_note_rc(e, rc);
  return 0;
}

/* ParseErrorCatcher::release in capnp.c++, after each message. */
static void conv_report(conv_err_t *e) {
  if (!e->pending)
    return;
  fflush(stdout);
  fprintf(stderr,
          "*** ERROR CONVERTING PREVIOUS MESSAGE ***\n"
          "The following error occurred while converting the message above.\n"
          "This probably means the input data is invalid/corrupted.\n"
          "Exception description: %s\n"
          "Code location: %s\n"
          "*** END ERROR ***\n",
          e->desc, e->loc);
  fflush(stderr);
  e->pending = 0;
}

static void store_null(capnp_builder_t *b, uint32_t seg, size_t word) {
  capnp_store_le64(b->segs[seg].data + word * CAPNP_WORD_BYTES, 0);
}

static int copy_ptr_untrimmed(capnp_builder_t *b, uint32_t slot_seg,
                              size_t slot_word, const capnp_ptr_t *src,
                              conv_err_t *e);

/* Copies child @k of struct @s to a slot. C++ copyPointer writes null
 * for a pointer it cannot follow. */
static int copy_child(capnp_builder_t *b, uint32_t seg, size_t word,
                      const capnp_ptr_t *s, int k, conv_err_t *e) {
  capnp_ptr_t child;
  int rc = capnp_getp(s, (uint16_t)k, &child);
  if (rc != CAPNP_OK) {
    store_null(b, seg, word);
    return conv_failed(e, rc);
  }
  return copy_ptr_untrimmed(b, seg, word, &child, e);
}

static int copy_list_untrimmed(capnp_builder_t *b, uint32_t slot_seg,
                               size_t slot_word, const capnp_ptr_t *list,
                               conv_err_t *e) {
  uint32_t n = list->count;
  int esize = list->esize;

  if (esize == CAPNP_SZ_COMPOSITE) {
    int nd = list->dwords;
    int np = list->pwords;
    size_t first, step = (size_t)nd + (size_t)np;
    uint32_t tag_seg, i;
    capnp_bptr_t first_bptr, body_bptr;

    body_bptr.b = b;
    body_bptr.seg = slot_seg;
    body_bptr.word = slot_word;
    if (capnp_builder_set_list_struct(&body_bptr, 0, 0, n, (uint16_t)nd,
                                      (uint16_t)np, &first_bptr))
      return -1;
    tag_seg = first_bptr.seg;
    first = first_bptr.word;
    for (i = 0; i < n; i++) {
      capnp_ptr_t el;
      int k;
      if (capnp_list_getp(list, i, &el) != CAPNP_OK)
        return -1;
      for (k = 0; k < nd; k++) {
        uint64_t w =
            (k < el.dwords) ? capnp_get_u64(&el, (uint32_t)k * 8, 0) : 0;
        capnp_store_le64(
            b->segs[tag_seg].data + (first + i * step + (size_t)k) * 8u, w);
      }
      for (k = 0; k < np && k < el.pwords; k++) {
        if (copy_child(b, tag_seg, first + i * step + (size_t)nd + (size_t)k,
                       &el, k, e))
          return -1;
      }
    }
    return 0;
  }

  if (esize == CAPNP_SZ_PTR) {
    capnp_bptr_t body_bptr, first_bptr;
    uint32_t i;
    body_bptr.b = b;
    body_bptr.seg = slot_seg;
    body_bptr.word = slot_word;
    if (capnp_builder_init_ptr_list(&body_bptr, 0, 0, n, &first_bptr))
      return -1;
    for (i = 0; i < n; i++) {
      capnp_ptr_t el;
      int rc = capnp_list_getp(list, i, &el);
      if (rc != CAPNP_OK) {
        store_null(b, first_bptr.seg, first_bptr.word + i);
        if (conv_failed(e, rc))
          return -1;
        continue;
      }
      if (copy_ptr_untrimmed(b, first_bptr.seg, first_bptr.word + i, &el, e))
        return -1;
    }
    return 0;
  }

  {
    capnp_bptr_t body_bptr;
    const uint8_t *srcb =
        list->msg->segs[list->seg].data + list->word * CAPNP_WORD_BYTES;
    body_bptr.b = b;
    body_bptr.seg = slot_seg;
    body_bptr.word = slot_word;
    switch (esize) {
    case CAPNP_SZ_VOID:
      return capnp_builder_set_list_void(&body_bptr, 0, 0, n) ? -1 : 0;
    case CAPNP_SZ_BIT: {
      size_t nbytes = ((size_t)n + 7u) / 8u;
      capnp_bptr_t start;
      if (capnp_builder_init_list(&body_bptr, 0, 0, CAPNP_SZ_BIT, n, &start))
        return -1;
      if (nbytes) {
        uint8_t *dst =
            b->segs[start.seg].data + start.word * CAPNP_WORD_BYTES;
        memcpy(dst, srcb, nbytes);
        if (n % 8u)
          dst[nbytes - 1] &= (uint8_t)((1u << (n % 8u)) - 1u);
      }
      return 0;
    }
    case CAPNP_SZ_BYTE:
    case CAPNP_SZ_TWO:
    case CAPNP_SZ_FOUR:
    case CAPNP_SZ_EIGHT: {
      static const size_t width[] = {0, 0, 1, 2, 4, 8};
      size_t nbytes = (size_t)n * width[esize];
      capnp_bptr_t start;
      if (capnp_builder_init_list(&body_bptr, 0, 0, esize, n, &start))
        return -1;
      if (nbytes)
        memcpy(b->segs[start.seg].data + start.word * CAPNP_WORD_BYTES, srcb,
               nbytes);
      return 0;
    }
    default:
      return -1;
    }
  }
}

static int copy_ptr_untrimmed(capnp_builder_t *b, uint32_t slot_seg,
                              size_t slot_word, const capnp_ptr_t *src,
                              conv_err_t *e) {
  if (!src || src->kind == CAPNP_PK_NULL) {
    store_null(b, slot_seg, slot_word);
    return 0;
  }
  if (src->kind == CAPNP_PK_LIST)
    return copy_list_untrimmed(b, slot_seg, slot_word, src, e);
  if (src->kind == CAPNP_PK_STRUCT) {
    int nd = src->dwords;
    int np = src->pwords;
    capnp_bptr_t slot_bptr, body_bptr;
    int k;
    slot_bptr.b = b;
    slot_bptr.seg = slot_seg;
    slot_bptr.word = slot_word;
    if (capnp_builder_struct(&slot_bptr, (uint16_t)nd, (uint16_t)np,
                             &body_bptr))
      return -1;
    for (k = 0; k < nd; k++) {
      uint64_t w = capnp_get_u64(src, (uint32_t)k * 8, 0);
      capnp_store_le64(
          b->segs[body_bptr.seg].data + (body_bptr.word + (size_t)k) * 8u, w);
    }
    for (k = 0; k < np; k++) {
      if (copy_child(b, body_bptr.seg, body_bptr.word + (size_t)nd + (size_t)k,
                     src, k, e))
        return -1;
    }
    return 0;
  }
  /* A message read without a capability table has no capabilities. */
  store_null(b, slot_seg, slot_word);
  return conv_failed(e, CAPNP_ERR_KIND);
}

/* Rebuild a message into a single-segment (or segment_size-bounded) builder
 * using copy_ptr_untrimmed, matching MallocMessageBuilder + setRoot(reader)
 * in C++ writeConversion. @root is a struct or null. */
static int rebuild_message(const capnp_ptr_t *root, size_t seg_words,
                           int single_flat, uint8_t **out_bytes,
                           size_t *out_len, conv_err_t *e) {
  capnp_builder_t b;
  capnp_bptr_t broot;
  int rc;

  if (single_flat) {
    capnp_builder_init_sized(&b, CAPNP_BUILDER_DEFAULT_FIRST_WORDS);
    b.force_single = 1;
  } else if (seg_words > 0) {
    capnp_builder_init_malloc(&b, seg_words, CAPNP_ALLOC_FIXED_SIZE);
  } else {
    capnp_builder_init_malloc(&b, CAPNP_BUILDER_DEFAULT_FIRST_WORDS,
                              CAPNP_ALLOC_GROW_HEURISTICALLY);
  }
  if (capnp_builder_root(&b, &broot)) {
    capnp_builder_free(&b);
    return -1;
  }
  /* setRoot(getRoot<AnyStruct>()) writes a null root as an empty struct. */
  if (root->kind == CAPNP_PK_NULL) {
    capnp_bptr_t body;
    if (capnp_builder_struct(&broot, 0, 0, &body)) {
      capnp_builder_free(&b);
      return -1;
    }
  } else if (copy_ptr_untrimmed(&b, broot.seg, broot.word, root, e)) {
    capnp_builder_free(&b);
    return -1;
  }
  if (single_flat) {
    size_t nbytes = b.segs[0].words * CAPNP_WORD_BYTES;
    uint8_t *buf = (uint8_t *)malloc(nbytes ? nbytes : 1);
    if (!buf) {
      capnp_builder_free(&b);
      return -1;
    }
    if (nbytes)
      memcpy(buf, b.segs[0].data, nbytes);
    capnp_builder_free(&b);
    *out_bytes = buf;
    *out_len = nbytes;
    return 0;
  }
  rc = capnp_builder_serialize(&b, out_bytes, out_len);
  capnp_builder_free(&b);
  return rc == CAPNP_OK ? 0 : -1;
}

/* Nesting limit of a conversion, set by run_convert. */
static int depth_cap = INT_MAX;

/* depth_cap, or the word count of @m plus 2 when that is lower. */
static int message_depth_cap(const capnp_message_t *m) {
  uint64_t words = 2;
  uint32_t i;
  for (i = 0; i < m->nsegs && words < (uint64_t)depth_cap; i++)
    words += m->segs[i].words;
  return words < (uint64_t)depth_cap ? (int)words : depth_cap;
}

/* C++ canonicalize ends with KJ_ASSERT(isCanonical()), which a copy that
 * wrote null for a corrupt pointer can fail. MessageBuilder::isCanonical
 * has no nesting limit and does not require every word to be read. */
static int is_canonical(const uint8_t *can, size_t clen) {
  capnp_segment_t seg;
  capnp_message_t m = {0};
  int ok = 0;
  seg.data = can;
  seg.words = clen / CAPNP_WORD_BYTES;
  if (capnp_message_from_segments(&m, &seg, 1) != CAPNP_OK)
    return 0;
  m.traversal_left = UINT64_MAX;
  m.depth_limit = message_depth_cap(&m);
  if (capnp_message_is_canonical(&m, &ok) != CAPNP_OK)
    ok = 0;
  capnp_message_free(&m);
  return ok;
}

/* kj writes stdout unbuffered, so output of earlier messages survives a
 * crash in a later one. */
static int write_bytes(const uint8_t *p, size_t n) {
  if (fwrite(p, 1, n, stdout) != n)
    return -1;
  return fflush(stdout) == 0 ? 0 : -1;
}

static int write_packed(const uint8_t *p, size_t n) {
  uint8_t *packed = NULL;
  size_t plen = 0;
  int rc;
  if (capnp_pack(p, n, &packed, &plen) != CAPNP_OK)
    return -1;
  rc = write_bytes(packed, plen);
  free(packed);
  return rc;
}

/* writeConversion in capnp.c++ for a struct or null @root. Nonzero when
 * nothing could be written. */
static int convert_root(capnp_dyn_t *dyn, const char *type_name,
                        const capnp_ptr_t *root, int to_fmt, int pretty,
                        size_t seg_words, conv_err_t *e) {
  uint8_t *bytes = NULL;
  size_t len = 0;
  int rc = -1;
  switch (to_fmt) {
  case FMT_BINARY:
  case FMT_PACKED:
  case FMT_FLAT:
  case FMT_FLAT_PACKED: {
    int flat = to_fmt == FMT_FLAT || to_fmt == FMT_FLAT_PACKED;
    if (rebuild_message(root, seg_words, flat, &bytes, &len, e))
      break;
    rc = (to_fmt == FMT_PACKED || to_fmt == FMT_FLAT_PACKED)
             ? write_packed(bytes, len)
             : write_bytes(bytes, len);
    break;
  }
  case FMT_CANONICAL: {
    int soft = 0;
    int crc = capnp_canonicalize_recover(root, &bytes, &len, &soft);
    if (crc != CAPNP_OK) {
      if (crc == CAPNP_ERR_DEPTH)
        conv_abort_note(e, "capnp/layout.c++: failed: Message is too "
                           "deeply-nested or contains cycles.  See "
                           "capnp::ReaderOptions.");
      conv_failed(e, crc);
      break;
    }
    if (soft) {
      conv_note_rc(e, 0);
      if (!is_canonical(bytes, len)) {
        conv_abort_note(e, "capnp/layout.c++:2998: failed: expected "
                           "builder.isCanonical()");
        break;
      }
    }
    rc = write_bytes(bytes, len);
    break;
  }
  case FMT_TEXT:
  case FMT_JSON: {
    char *text = NULL;
    int werr = CAPNP_OK, erc;
    if (!dyn || !type_name)
      break;
    erc = capnp_dyn_encode_recover(dyn, type_name, root, to_fmt == FMT_JSON,
                                   pretty, &text, &len, &werr);
    if (erc != CAPNP_OK) {
      if (capnp_dyn_error(dyn)[0])
        conv_abort_note(e, capnp_dyn_error(dyn));
      else if (erc == CAPNP_ERR_ALLOC)
        conv_abort_note(e, "(unknown):-1: overloaded: std::bad_alloc: "
                           "std::bad_alloc");
      conv_failed(e, erc);
      break;
    }
    if (werr != CAPNP_OK)
      conv_failed(e, werr);
    rc = write_bytes((const uint8_t *)text, len);
    if (rc == 0)
      rc = write_bytes((const uint8_t *)"\n", 1);
    free(text);
    break;
  }
  default:
    break;
  }
  free(bytes);
  if (rc)
    e->fatal = 1;
  return rc;
}

/* The readStructPointer check (capnp/layout.c++) a near root pointer
 * fails. A far root keeps the generic text. */
static void note_root_error(conv_err_t *e, const capnp_message_t *m, int rc) {
  uint64_t w = capnp_load_le64(m->segs[0].data);
  unsigned kind = (unsigned)(w & 3u);
  if (kind == 1u || kind == 3u) {
    char desc[200];
    snprintf(desc, sizeof(desc),
             "expected ref->kind() == WirePointer::STRUCT [%u == 0]; Schema "
             "mismatch: Message contains non-struct pointer where struct "
             "pointerwas expected.",
             kind);
    conv_note(e, desc, "capnp/layout.c++:2198");
  } else if (kind == 0u && rc == CAPNP_ERR_BOUNDS) {
    conv_note(e,
              "expected boundsCheck(segment, ptr, ref->structRef.wordSize()); "
              "Message contained out-of-bounds struct pointer. This usually "
              "indicates that the input data was corrupted, used a different "
              "encoding than specified (e.g. packed vs. non-packed), or was "
              "not a Cap'n Proto message to begin with. Note that this error "
              "is NOT due to a schema mismatch; the input is invalid "
              "regardless of schema.",
              "capnp/layout.c++:2204");
  }
}

/* getRoot<AnyStruct>(): a root that cannot be read as a struct reads as
 * an empty one after a recoverable error. */
static int message_root(capnp_message_t *view, const capnp_message_t *m,
                        capnp_ptr_t *root, conv_err_t *e) {
  int rc;
  *view = *m;
  view->owned = NULL;
  view->ready = 0;
  rc = capnp_root(view, root);
  if (rc == CAPNP_OK &&
      (root->kind == CAPNP_PK_STRUCT || root->kind == CAPNP_PK_NULL))
    return 0;
  if (rc == CAPNP_OK)
    rc = CAPNP_ERR_KIND;
  if (rc != CAPNP_ERR_IO && m->nsegs > 0 && m->segs[0].words > 0)
    note_root_error(e, m, rc);
  if (conv_failed(e, rc))
    return -1;
  memset(root, 0, sizeof(*root));
  root->kind = CAPNP_PK_NULL;
  root->msg = view;
  return 0;
}

static int convert_message(capnp_dyn_t *dyn, const char *type_name,
                           const capnp_message_t *m, int to_fmt, int pretty,
                           size_t seg_words, conv_err_t *e) {
  capnp_message_t view;
  capnp_ptr_t root;
  if (message_root(&view, m, &root, e))
    return -1;
  return convert_root(dyn, type_name, &root, to_fmt, pretty, seg_words, e);
}

static int write_converted_message(capnp_dyn_t *dyn, const char *type_name,
                                   const capnp_message_t *m, int to_fmt,
                                   int pretty, size_t seg_words) {
  conv_err_t e;
  memset(&e, 0, sizeof(e));
  if (convert_message(dyn, type_name, m, to_fmt, pretty, seg_words, &e))
    return -1;
  return e.soft ? -1 : 0;
}

static void take_stream_soft(kj_stream_t *st, conv_err_t *e) {
  if (!st->soft_pending)
    return;
  conv_note(e, st->soft_desc, st->soft_loc ? st->soft_loc : "");
  st->soft_pending = 0;
}

/* SEGMENT_WORD_COUNT_BITS in capnp/common.h. */
#define MAX_SEGMENT_WORDS ((size_t)((1u << 29) - 1u))

/* One message from InputStreamMessageReader, or PackedMessageReader when
 * @packed is set. Missing bytes read as zeros after a recoverable error.
 * Later segments are read eagerly here, where C++ reads them when first
 * used and skips the rest when done: a segment the input cannot fill is
 * left unread, so using it fails, and *late_fatal says the skip would
 * fail after the message is written. *body owns the segment data. */
static int read_stream_message(kj_stream_t *st, int packed,
                               capnp_message_t *m, uint8_t **body,
                               int *late_fatal, conv_err_t *e) {
  static const uint8_t null_root[CAPNP_WORD_BYTES];
  uint8_t first[8] = {0};
  uint8_t *sizes = NULL, *buf;
  capnp_segment_t *segs;
  uint32_t nseg, i;
  size_t s0, filled, off;
  uint64_t total;
  int rc;

  *body = NULL;
  *late_fatal = 0;
  kj_stream_read(st, packed, first, 8, 8, NULL);
  if (st->fatal)
    return -1;
  take_stream_soft(st, e);
  nseg = capnp_load_le32(first) + 1u;
  s0 = capnp_load_le32(first + 4);
  /* C++ takes the total from the first size before it recovers from too
   * many segments, so it still reads that many words. */
  total = s0;
  if (capnp_load_le32(first) >= 511u) {
    char desc[96];
    snprintf(desc, sizeof(desc),
             "expected firstWord[0].get() < 511 [%u < 511]; Message has too "
             "many segments.",
             (unsigned)capnp_load_le32(first));
    conv_note(e, desc, "capnp/serialize.c++:196");
    nseg = 1;
    s0 = 0;
  }
  if (nseg > 1) {
    size_t nmore = nseg & ~1u;
    sizes = (uint8_t *)calloc(nmore, 4);
    if (!sizes)
      return -1;
    kj_stream_read(st, packed, sizes, nmore * 4u, nmore * 4u, NULL);
    if (st->fatal) {
      free(sizes);
      return -1;
    }
    for (i = 0; i + 1 < nseg; i++)
      total += capnp_load_le32(sizes + 4u * i);
  }
  /* C++ allocates the whole message up front; failing that ends the run. */
  if (total > SIZE_MAX / CAPNP_WORD_BYTES ||
      !(buf = (uint8_t *)calloc(total ? (size_t)total : 1,
                                CAPNP_WORD_BYTES))) {
    free(sizes);
    return -1;
  }
  filled = (size_t)total * CAPNP_WORD_BYTES;
  if (nseg == 1) {
    kj_stream_read(st, packed, buf, filled, filled, NULL);
  } else {
    size_t got = kj_stream_read(st, packed, buf, s0 * CAPNP_WORD_BYTES,
                                filled, NULL);
    if (!st->fatal && got < filled) {
      size_t reached = 0;
      kj_stream_read(st, packed, buf + got, filled - got, filled - got,
                     &reached);
      if (st->fatal) {
        *late_fatal = 1;
        filled = got + reached;
      }
    }
  }
  /* A segment 0 over 2^29 - 1 words fails ReaderArena's check. */
  if ((st->fatal && !*late_fatal) || s0 > MAX_SEGMENT_WORDS) {
    free(sizes);
    free(buf);
    return -1;
  }
  segs = (capnp_segment_t *)calloc(nseg, sizeof(*segs));
  if (!segs) {
    free(sizes);
    free(buf);
    return -1;
  }
  off = 0;
  for (i = 0; i < nseg; i++) {
    size_t words = i == 0 ? s0 : capnp_load_le32(sizes + 4u * (i - 1));
    segs[i].data = buf + off * CAPNP_WORD_BYTES;
    segs[i].words = words > MAX_SEGMENT_WORDS ? 0 : words;
    off += words;
  }
  /* getRoot recovers from an empty segment 0 as an empty struct. */
  if (s0 == 0) {
    conv_note(e, NO_ROOT_DESC, NO_ROOT_LOC);
    segs[0].data = null_root;
    segs[0].words = 1;
  }
  rc = capnp_message_from_segments(m, segs, nseg);
  if (rc == CAPNP_OK) {
    off = s0;
    for (i = 1; i < nseg; i++) {
      size_t words = capnp_load_le32(sizes + 4u * (i - 1));
      if (words > MAX_SEGMENT_WORDS ||
          (words > 0 && (off + words) * CAPNP_WORD_BYTES > filled)) {
        m->segs[i].data = NULL;
        m->segs[i].words = 0;
      }
      off += words;
    }
  }
  free(segs);
  free(sizes);
  if (rc != CAPNP_OK) {
    free(buf);
    return -1;
  }
  take_stream_soft(st, e);
  *body = buf;
  return 0;
}

/* BufferedInputStream::getReadBuffer on an empty buffer, which kj_stream
 * reports as fatal. */
#define KJ_PREMATURE_EOF                                                       \
  "kj/io.c++:118: failed: expected result.size() > 0 [0 > 0]; Premature EOF"

/* computeUnpackedSizeInWords: its checks cannot be recovered from, and
 * @why gets the line `capnp` prints for the one that fails. kj prints
 * the 2 pointers of the ptr < end checks as hex. */
static int unpacked_words(const uint8_t *p, size_t n, size_t *out, char *why,
                          size_t why_n) {
  size_t pos = 0;
  uint64_t total = 0;
  while (pos < n) {
    unsigned tag = p[pos], count = 0, bit;
    for (bit = 0; bit < 8; bit++)
      count += (tag >> bit) & 1u;
    total += 1;
    if (n - pos < count) {
      snprintf(why, why_n,
               "capnp/serialize-packed.c++:489: failed: expected end - ptr "
               ">= count [%zu >= %u]; invalid packed data",
               n - pos, count);
      return -1;
    }
    pos += count + 1u;
    if ((tag == 0 || tag == 0xff) && pos >= n) {
      snprintf(why, why_n,
               "capnp/serialize-packed.c++:%d: failed: expected ptr < end "
               "[%" PRIxPTR " < %" PRIxPTR "]; invalid packed data",
               tag == 0 ? 493 : 496, (uintptr_t)p + pos, (uintptr_t)p + n);
      return -1;
    }
    if (tag == 0) {
      total += p[pos++];
    } else if (tag == 0xff) {
      size_t words = p[pos++];
      total += words;
      if (n - pos < words * CAPNP_WORD_BYTES) {
        snprintf(why, why_n,
                 "capnp/serialize-packed.c++:500: failed: expected end - ptr "
                 ">= bytes [%zu >= %zu]; invalid packed data",
                 n - pos, words * CAPNP_WORD_BYTES);
        return -1;
      }
      pos += words * CAPNP_WORD_BYTES;
    }
  }
  if (total > SIZE_MAX / CAPNP_WORD_BYTES)
    return -1;
  *out = (size_t)total;
  return 0;
}

/* The flat-packed reader in capnp.c++: unpack exactly the counted words
 * from a kj::ArrayInputStream, then require that nothing follows. */
/* verifySegmentSize in capnp/arena.c++: a segment has fewer than 2^29
 * words. */
#define SEGMENT_MAX_WORDS ((size_t)1 << 29)

static int segment_too_large(size_t words) {
  if (words < SEGMENT_MAX_WORDS)
    return 0;
  fflush(stdout);
  fprintf(stderr,
          "capnp-eval: capnp/arena.c++:70: failed: segment is too large; "
          "size = %zu\n",
          words);
  return 1;
}

static int read_flat_packed(const uint8_t *in, size_t len, uint8_t **out,
                            size_t *out_len, conv_err_t *e) {
  kj_stream_t st;
  uint8_t dummy[8];
  size_t words, extra;
  uint8_t *buf;
  char why[160];
  fflush(stdout);
  if (unpacked_words(in, len, &words, why, sizeof(why))) {
    fprintf(stderr, "capnp-eval: %s\n", why);
    return -1;
  }
  if (segment_too_large(words))
    return -1;
  buf = words <= SIZE_MAX / CAPNP_WORD_BYTES
            ? (uint8_t *)calloc(words ? words : 1, CAPNP_WORD_BYTES)
            : NULL;
  if (!buf) {
    fprintf(stderr, "capnp-eval: (unknown):-1: overloaded: std::bad_alloc: "
                    "std::bad_alloc\n");
    return -1;
  }
  kj_stream_init(&st, in, len, len);
  kj_stream_read(&st, 1, buf, words * CAPNP_WORD_BYTES,
                 words * CAPNP_WORD_BYTES, NULL);
  extra = st.fatal ? 0 : kj_stream_packed_try_read(&st, dummy, 8, 8);
  if (st.fatal)
    fprintf(stderr, "capnp-eval: %s\n", KJ_PREMATURE_EOF);
  else if (extra != 0)
    fprintf(stderr,
            "capnp-eval: capnp/compiler/capnp.c++:1071: failed: expected "
            "unpacker.tryRead(&dummy, sizeof(dummy), sizeof(dummy)) == 0 "
            "[%zu == 0]\n",
            extra);
  if (st.fatal || extra != 0) {
    free(buf);
    return -1;
  }
  if (st.soft)
    conv_note(e, st.soft_desc, st.soft_loc ? st.soft_loc : "");
  *out = buf;
  *out_len = words * CAPNP_WORD_BYTES;
  return 0;
}

/* Split one top-level parenthesized or brace-delimited message from `s + *pos`
 * like readOneText / readOneJson in capnp.c++. Their quote states are never
 * entered, so brackets and comment starts inside strings count too. */
static int next_delimited_chunk(const char *s, size_t n, size_t *pos, int json,
                                size_t *start_out, size_t *len_out) {
  char open_c = json ? '{' : '(';
  char close_c = json ? '}' : ')';
  int depth = 0;
  int saw_close = 0;
  int state = 0; /* 0 normal, 1 comment, 2 slash */
  size_t i = *pos;

  if (i >= n)
    return 0;
  *start_out = i;
  for (; i < n; i++) {
    char c = s[i];
    switch (state) {
    case 2:
      if (c == '/') {
        state = 1;
        break;
      }
      state = 0;
      /* fall through */
    case 0:
      if (c == '#') {
        state = 1;
      } else if (json && c == '/') {
        state = 2;
      } else if (c == open_c) {
        if (depth == 0 && saw_close) {
          *len_out = i - *start_out;
          *pos = i;
          return 1;
        }
        depth++;
      } else if (c == close_c) {
        if (depth > 0 && --depth == 0)
          saw_close = 1;
      }
      break;
    case 1:
      if (c == '\n')
        state = 0;
      break;
    }
  }
  *len_out = n - *start_out;
  *pos = n;
  return 1;
}

/* The IMPOSSIBLE verdicts of checkPlausibility in capnp.c++, which
 * refuses such input before reading it. Its other verdicts only warn. */
/* The plausibility classes of the format check in compiler/capnp.c++. */
enum { PL_PLAUSIBLE, PL_IMPLAUSIBLE, PL_WRONG_TYPE, PL_IMPOSSIBLE };

/* Section words of the root type, 0 and 0 without a schema. */
static uint16_t root_dwords, root_pwords;

static int plausible_or_wrong_type(int p) {
  return p == PL_PLAUSIBLE || p == PL_WRONG_TYPE;
}

static int flat_plausible(const uint8_t *p, size_t n, uint32_t nsegs) {
  unsigned data, ptrs;
  if (n < 8)
    return PL_PLAUSIBLE;
  if ((p[0] & 3) == 2) {
    uint32_t seg = capnp_load_le32(p + 4);
    return seg == 0 || seg >= nsegs ? PL_IMPOSSIBLE : PL_PLAUSIBLE;
  }
  if ((p[0] & 3) != 0)
    return PL_IMPOSSIBLE;
  if ((p[3] & 0x80) &&
      !(p[0] == 0xff && p[1] == 0xff && p[2] == 0xff && p[3] == 0xff &&
        capnp_load_le32(p + 4) == 0))
    return PL_IMPOSSIBLE;
  if (p[3] & 0xe0)
    return PL_IMPLAUSIBLE;
  data = (unsigned)p[4] | ((unsigned)p[5] << 8);
  ptrs = (unsigned)p[6] | ((unsigned)p[7] << 8);
  if (data + ptrs > 2048)
    return PL_IMPLAUSIBLE;
  if ((data < root_dwords && ptrs > root_pwords) ||
      (data > root_dwords && ptrs < root_pwords))
    return PL_WRONG_TYPE;
  if (data > root_dwords && data - root_dwords > 128)
    return PL_WRONG_TYPE;
  if (ptrs > root_pwords && ptrs - root_pwords > 128)
    return PL_WRONG_TYPE;
  return PL_PLAUSIBLE;
}

static int binary_plausible(const uint8_t *p, size_t n) {
  uint32_t count, off;
  if (n < 8)
    return PL_PLAUSIBLE;
  count = capnp_load_le32(p) + 1u;
  if (count > 65536u)
    return PL_IMPOSSIBLE;
  if (count > 256u || capnp_load_le32(p + 4) > (1u << 27))
    return PL_IMPLAUSIBLE;
  off = 4u + count * 4u;
  if (off % 8u)
    off += 4u;
  if (n < (size_t)off + 8u)
    return PL_PLAUSIBLE;
  return flat_plausible(p + off, n - off, count);
}

/* The checks read at most 1040 unpacked bytes, so only the length past
 * this buffer is kept. */
static void put_unpacked(uint8_t *out, size_t *len, const uint8_t *src,
                         size_t n) {
  size_t room = *len < 2048 ? 2048 - *len : 0;
  size_t k = n < room ? n : room;
  if (src)
    memcpy(out + *len, src, k);
  else
    memset(out + *len, 0, k);
  *len += n;
}

static int packed_plausible(const uint8_t *p, size_t n, int flat) {
  uint8_t out[2048];
  size_t pos = 0, len = 0, end = n > 1024 ? 1024 : n;
  while (pos < end) {
    uint8_t tag = p[pos++];
    unsigned i;
    for (i = 0; i < 8 && pos < end; i++) {
      if (tag & (1u << i)) {
        if (p[pos] == 0)
          return PL_IMPOSSIBLE;
        put_unpacked(out, &len, p + pos++, 1);
      } else {
        put_unpacked(out, &len, NULL, 1);
      }
    }
    if (pos == end)
      break;
    if (tag == 0) {
      put_unpacked(out, &len, NULL, (size_t)p[pos++] * 8u);
    } else if (tag == 0xff) {
      size_t count = (size_t)p[pos++] * 8u;
      if (count > end - pos)
        count = end - pos;
      put_unpacked(out, &len, p + pos, count);
      pos += count;
    }
  }
  if (len > sizeof(out))
    len = sizeof(out);
  return flat ? flat_plausible(out, len, 1) : binary_plausible(out, len);
}

static int text_plausible(const uint8_t *p, size_t n, int json) {
  enum { PREAMBLE, COMMENT, BODY } state = PREAMBLE;
  size_t i;
  for (i = 0; i < n; i++) {
    uint8_t c = p[i];
    if (state == PREAMBLE) {
      if (c == (json ? '{' : '(')) {
        state = BODY;
        continue;
      }
      if (c == '#' || (json && c == '/')) {
        state = COMMENT;
        continue;
      }
      if (c != ' ' && c != '\n' && c != '\r' && c != '\t' && c != '\v')
        return PL_IMPOSSIBLE;
    } else if (state == COMMENT) {
      if (c == '\n') {
        state = PREAMBLE;
        continue;
      }
    } else if (c == '"' || (!json && c == '\'')) {
      return PL_PLAUSIBLE;
    }
    /* The JSON check compares a signed char, so NUL and bytes from 0x80
     * pass there. */
    if (((json ? (c > 0 && c < 0x20) : c < 0x20) && c != '\n' && c != '\r' &&
         c != '\t' && c != '\v') ||
        c == 0x7f)
      return PL_IMPOSSIBLE;
  }
  return PL_PLAUSIBLE;
}

static int input_plausible(int fmt, const uint8_t *p, size_t n) {
  switch (fmt) {
  case FMT_BINARY:
    return binary_plausible(p, n);
  case FMT_PACKED:
    return packed_plausible(p, n, 0);
  case FMT_FLAT_PACKED:
    return packed_plausible(p, n, 1);
  case FMT_TEXT:
  case FMT_JSON:
    return text_plausible(p, n, fmt == FMT_JSON);
  default:
    return flat_plausible(p, n, 1);
  }
}

static const char *fmt_name(int fmt) {
  static const char *const names[] = {"binary",    "packed", "flat",
                                      "flat-packed", "canonical", "text",
                                      "json"};
  return names[fmt];
}

static int guess_format(const uint8_t *p, size_t n) {
  static const int order[] = {FMT_BINARY, FMT_TEXT, FMT_PACKED,
                              FMT_JSON,   FMT_FLAT, FMT_FLAT_PACKED};
  size_t i;
  for (i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
    if (plausible_or_wrong_type(input_plausible(order[i], p, n)))
      return order[i];
  }
  return -1;
}

/* The subcommand that kj::MainBuilder names in a usage error. */
static const char *subcommand = "convert";

/* checkPlausibility in compiler/capnp.c++ on the first read buffer.
 * Prints the warning for input that may be in another format or of
 * another type. 1, after the usage error of 1.6.1, when the input
 * cannot be in @fmt. */
static int check_plausibility(int fmt, const uint8_t *p, size_t n) {
  const char *f = fmt_name(fmt);
  int guess;
  if (n > 8192)
    n = 8192;
  switch (input_plausible(fmt, p, n)) {
  case PL_IMPOSSIBLE:
    guess = guess_format(p, n);
    fflush(stdout);
    fprintf(stderr, "capnp-eval %s: The input is not in \"%s\" format.",
            subcommand, f);
    if (guess >= 0)
      fprintf(stderr,
              " It looks like it is in \"%s\" format. Try that instead.",
              fmt_name(guess));
    fprintf(stderr, "\nTry 'capnp-eval %s --help' for more information.\n",
            subcommand);
    return 1;
  case PL_IMPLAUSIBLE:
    guess = guess_format(p, n);
    fflush(stdout);
    if (guess >= 0)
      fprintf(stderr,
              "*** WARNING ***\n"
              "The input data does not appear to be in \"%s\" format. It\n"
              "looks like it may be in \"%s\" format. I'll try to parse\n"
              "it in \"%s\" format as you requested, but if it doesn't "
              "work,\n"
              "try \"%s\" instead. Use --quiet to suppress this warning.\n"
              "*** END WARNING ***\n",
              f, fmt_name(guess), f, f);
    else
      fprintf(stderr,
              "*** WARNING ***\n"
              "The input data does not appear to be in \"%s\" format, nor\n"
              "in any other known format. I'll try to parse it in \"%s\"\n"
              "format anyway, as you requested. Use --quiet to suppress "
              "this warning.\n"
              "*** END WARNING ***\n",
              f, f);
    break;
  case PL_WRONG_TYPE:
    fflush(stdout);
    if (fmt == FMT_FLAT &&
        plausible_or_wrong_type(binary_plausible(p, n)))
      fputs("*** WARNING ***\n"
            "The input data does not appear to match the schema that you "
            "specified. I'll try\n"
            "to parse it anyway, but if it doesn't look right, please verify "
            "that you\n"
            "have the right schema. This could also be because the input is "
            "not in \"flat\"\n"
            "format; indeed, it looks like this input may be in regular "
            "binary format,\n"
            "so you might want to try \"binary\" instead.  Use --quiet to "
            "suppress this\n"
            "warning.\n"
            "*** END WARNING ***\n",
            stderr);
    else if (fmt == FMT_FLAT_PACKED &&
             plausible_or_wrong_type(packed_plausible(p, n, 0)))
      fputs("*** WARNING ***\n"
            "The input data does not appear to match the schema that you "
            "specified. I'll try\n"
            "to parse it anyway, but if it doesn't look right, please verify "
            "that you\n"
            "have the right schema. This could also be because the input is "
            "not in \"flat-packed\"\n"
            "format; indeed, it looks like this input may be in regular "
            "packed format,\n"
            "so you might want to try \"packed\" instead.  Use --quiet to "
            "suppress this\n"
            "warning.\n"
            "*** END WARNING ***\n",
            stderr);
    else
      fputs("*** WARNING ***\n"
            "The input data does not appear to be the type that you "
            "specified.  I'll try\n"
            "to parse it anyway, but if it doesn't look right, please verify "
            "that you\n"
            "have the right type.  Use --quiet to suppress this warning.\n"
            "*** END WARNING ***\n",
            stderr);
    break;
  default:
    break;
  }
  fflush(stderr);
  return 0;
}

/* `capnp` lifts the nesting and traversal limits for every conversion,
 * since it is a debugging tool. Every path through a message without a
 * cycle reads a different nonzero pointer word at each level, so only a
 * cycle nests deeper than the message has words. */
static void lift_limits(capnp_message_t *m) {
  m->traversal_left = UINT64_MAX;
  m->depth_limit = message_depth_cap(m);
}

static int convert_input(capnp_dyn_t *dyn, const char *type_name,
                         int from_fmt, int to_fmt, int pretty,
                         size_t seg_words, int quiet, char *in_buf,
                         size_t in_len);

typedef struct {
  capnp_dyn_t *dyn;
  const char *type_name;
  int from_fmt, to_fmt, pretty, quiet, rc;
  size_t seg_words, in_len;
  char *in_buf;
} convert_job_t;

static void use_alt_stack(void);

static void drop_alt_stack(void) {
  stack_t off;
  /* AddressSanitizer unmaps an alternate stack left at thread exit. */
  memset(&off, 0, sizeof(off));
  off.ss_flags = SS_DISABLE;
  sigaltstack(&off, NULL);
}

static void *convert_thread(void *arg) {
  convert_job_t *j = (convert_job_t *)arg;
  use_alt_stack();
  j->rc = convert_input(j->dyn, j->type_name, j->from_fmt, j->to_fmt,
                        j->pretty, j->seg_words, j->quiet, j->in_buf,
                        j->in_len);
  drop_alt_stack();
  return NULL;
}

/* Upper bound on the stack one nesting level takes in any conversion,
 * with room for sanitizer builds. */
#define STACK_PER_LEVEL ((uint64_t)32 * 1024)
#define STACK_BASE ((uint64_t)1024 * 1024)
#define STACK_ALIGN ((uint64_t)64 * 1024)

static int depth_for_stack(uint64_t stack, int want) {
  uint64_t d = stack > STACK_BASE ? (stack - STACK_BASE) / STACK_PER_LEVEL : 0;
  if (d < 1)
    d = 1;
  return d < (uint64_t)want ? (int)d : want;
}

/* Largest stack to ask for. A thread stack counts against RLIMIT_AS, and
 * since Linux 4.7 against RLIMIT_DATA too, so under a finite limit the
 * stack takes at most 1 / @share of it and leaves the rest for the heap. */
static uint64_t stack_ceiling(unsigned share) {
  static const int res[] = {RLIMIT_AS, RLIMIT_DATA};
  uint64_t ceiling = sizeof(size_t) < 8 ? (uint64_t)1 << 30 : (uint64_t)1 << 36;
  struct rlimit rl;
  size_t i;
  for (i = 0; i < sizeof(res) / sizeof(res[0]); i++) {
    uint64_t cap;
    if (getrlimit(res[i], &rl) != 0 || rl.rlim_cur == RLIM_INFINITY)
      continue;
    cap = (uint64_t)rl.rlim_cur / share;
    if (cap < 2 * STACK_BASE)
      cap = 2 * STACK_BASE;
    if (ceiling > cap)
      ceiling = cap;
  }
  return ceiling;
}

/* Runs @fn on a thread whose stack holds @want levels, from @lowest to
 * @ceiling bytes, halving while the thread cannot start, and sets
 * depth_cap to the levels that stack holds. Returns 0 once @fn has run.
 * macOS takes only a multiple of the page size, so each size is rounded
 * down to 64 KiB. */
static int run_on_thread(int want, uint64_t lowest, uint64_t ceiling,
                         void *(*fn)(void *), void *arg) {
  uint64_t stack = STACK_BASE + (uint64_t)want * STACK_PER_LEVEL;
  pthread_attr_t attr;
  pthread_t th;
  if (lowest < 2 * STACK_BASE)
    lowest = 2 * STACK_BASE;
  if (lowest > ceiling)
    lowest = ceiling;
  if (stack > ceiling)
    stack = ceiling;
  if (stack < lowest)
    stack = lowest;
  for (; stack >= 2 * STACK_BASE; stack /= 2) {
    int rc;
    stack &= ~(uint64_t)(STACK_ALIGN - 1);
    if (pthread_attr_init(&attr) != 0)
      break;
    rc = pthread_attr_setstacksize(&attr, (size_t)stack);
    if (rc == 0) {
      depth_cap = depth_for_stack(stack, want);
      rc = pthread_create(&th, &attr, fn, arg);
    }
    pthread_attr_destroy(&attr);
    if (rc == 0) {
      pthread_join(th, NULL);
      return 0;
    }
  }
  return -1;
}

/* Levels the deepest pointer path of @m takes, as the reader counts them,
 * plus 2. A message built from text or JSON shares no pointer, so the walk
 * reads each pointer word once; past that many reads it returns INT_MAX. */
static int built_depth(const capnp_message_t *m) {
  typedef struct {
    capnp_ptr_t p;
    uint32_t next;
  } walk_fr_t;
  capnp_message_t view;
  capnp_ptr_t c;
  walk_fr_t *st;
  size_t sp = 1, cap = 64;
  uint64_t budget = 2, top;
  int least, out = INT_MAX;
  uint32_t i;
  view = *m;
  view.owned = NULL;
  view.ready = 0;
  view.depth_limit = INT_MAX;
  view.traversal_left = UINT64_MAX;
  for (i = 0; i < view.nsegs; i++)
    budget += view.segs[i].words;
  if (capnp_root(&view, &c) != CAPNP_OK ||
      (c.kind != CAPNP_PK_STRUCT && c.kind != CAPNP_PK_LIST))
    return 2;
  st = (walk_fr_t *)malloc(cap * sizeof(*st));
  if (!st)
    return INT_MAX;
  st[0].p = c;
  st[0].next = 0;
  top = (uint64_t)c.depth_left;
  least = c.depth_left;
  while (sp > 0) {
    const capnp_ptr_t *p = &st[sp - 1].p;
    uint32_t n = 0;
    int rc;
    if (p->kind == CAPNP_PK_STRUCT)
      n = p->pwords;
    else if (p->esize == CAPNP_SZ_PTR || p->esize == CAPNP_SZ_COMPOSITE)
      n = p->count;
    if (st[sp - 1].next >= n) {
      sp--;
      continue;
    }
    if (budget-- == 0)
      goto done;
    i = st[sp - 1].next++;
    if (p->kind == CAPNP_PK_STRUCT)
      rc = capnp_getp(p, (uint16_t)i, &c);
    else if (p->esize == CAPNP_SZ_COMPOSITE)
      rc = capnp_list_get_struct(p, i, &c);
    else
      rc = capnp_list_getp(p, i, &c);
    if (rc != CAPNP_OK ||
        (c.kind != CAPNP_PK_STRUCT && c.kind != CAPNP_PK_LIST))
      continue;
    if (c.depth_left < least)
      least = c.depth_left;
    if (sp == cap) {
      walk_fr_t *ns;
      if (cap > SIZE_MAX / 2 / sizeof(*st))
        goto done;
      ns = (walk_fr_t *)realloc(st, 2 * cap * sizeof(*st));
      if (!ns)
        goto done;
      st = ns;
      cap *= 2;
    }
    st[sp].p = c;
    st[sp].next = 0;
    sp++;
  }
  top -= (uint64_t)least;
  out = top < (uint64_t)INT_MAX - 3 ? (int)top + 3 : INT_MAX;
done:
  free(st);
  return out;
}

typedef struct {
  capnp_dyn_t *dyn;
  const char *type_name;
  capnp_message_t *m;
  int to_fmt, pretty, rc;
  size_t seg_words;
  conv_err_t *e;
} built_job_t;

static void *built_thread(void *arg) {
  built_job_t *j = (built_job_t *)arg;
  use_alt_stack();
  capnp_dyn_set_max_depth(depth_cap);
  lift_limits(j->m);
  j->rc = convert_message(j->dyn, j->type_name, j->m, j->to_fmt, j->pretty,
                          j->seg_words, j->e);
  drop_alt_stack();
  return NULL;
}

/* A message built from JSON can nest deeper than its input is long,
 * through $Json.flatten. When it takes more levels than depth_cap, it
 * converts on a thread with a stack for its depth, which takes at most a
 * quarter of a finite address space or data limit. */
static int convert_built(capnp_dyn_t *dyn, const char *type_name,
                         capnp_message_t *m, int to_fmt, int pretty,
                         size_t seg_words, conv_err_t *e) {
  built_job_t j;
  uint64_t words = 2;
  uint32_t i;
  int saved = depth_cap, need = 0;
  for (i = 0; i < m->nsegs && words <= (uint64_t)depth_cap; i++)
    words += m->segs[i].words;
  if (words > (uint64_t)depth_cap)
    need = built_depth(m);
  if (need > depth_cap) {
    j.dyn = dyn;
    j.type_name = type_name;
    j.m = m;
    j.to_fmt = to_fmt;
    j.pretty = pretty;
    j.seg_words = seg_words;
    j.e = e;
    j.rc = 1;
    if (run_on_thread(need, 0, stack_ceiling(4), built_thread, &j) == 0) {
      depth_cap = saved;
      capnp_dyn_set_max_depth(saved);
      return j.rc;
    }
    depth_cap = saved;
  }
  lift_limits(m);
  return convert_message(dyn, type_name, m, to_fmt, pretty, seg_words, e);
}

/* `capnp` reads a message with no nesting limit, so a cycle or deep
 * enough nesting overflows its stack (capnp 1.6.1 ends with signal 11
 * on a message whose pointer refers back to its own struct). The
 * conversion runs on a thread with a stack for depth_cap levels, and
 * reports a nesting error when a limit is reached. A binary message
 * without a cycle nests no deeper than its input is long, because each
 * nonzero pointer word takes at least 1 input byte. Text and JSON input
 * open a parenthesis, brace or bracket for each level they decode, up to
 * capnp_dyn_value_nest_limit, and convert_built sizes the stack for a
 * message they build. Under a finite RLIMIT_AS or RLIMIT_DATA the stack
 * takes at most 1/4 of it, as in convert_built. A binary flat-wrap-1000
 * message nests 1002 levels and needs more than 32 MiB, 1/8 of the
 * 256 MiB limit under which 1.6.1 converts it. */
static int run_convert(capnp_dyn_t *dyn, const char *type_name,
                       int from_fmt, int to_fmt, int pretty, size_t seg_words,
                       int quiet) {
  convert_job_t j;
  struct rlimit rl;
  uint64_t lowest = 8u * 1024 * 1024, stack;
  int want;
  memset(&j, 0, sizeof(j));
  if (dyn && type_name)
    capnp_dyn_root_sections(dyn, type_name, &root_dwords, &root_pwords);
  j.in_buf = read_all(stdin, &j.in_len);
  if (!j.in_buf)
    return 1;
  j.dyn = dyn;
  j.type_name = type_name;
  j.from_fmt = from_fmt;
  j.to_fmt = to_fmt;
  j.pretty = pretty;
  j.seg_words = seg_words;
  j.quiet = quiet;
  want = j.in_len < (size_t)INT_MAX - 2 ? (int)j.in_len + 2 : INT_MAX;
  if ((from_fmt == FMT_TEXT || from_fmt == FMT_JSON) &&
      want > 2 * capnp_dyn_value_nest_limit() + 2)
    want = 2 * capnp_dyn_value_nest_limit() + 2;
  stack = getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY
              ? (uint64_t)rl.rlim_cur
              : lowest;
  if (stack > lowest)
    lowest = stack;
  /* The main thread's stack grows as it is used, where a thread stack
   * takes all of its address space up front. */
  if (depth_for_stack(stack, want) < want &&
      run_on_thread(want, lowest, stack_ceiling(4), convert_thread, &j) == 0)
    return j.rc;
  depth_cap = depth_for_stack(stack, want);
  return convert_input(dyn, type_name, from_fmt, to_fmt, pretty, seg_words,
                       quiet, j.in_buf, j.in_len);
}

static int convert_input(capnp_dyn_t *dyn, const char *type_name,
                         int from_fmt, int to_fmt, int pretty,
                         size_t seg_words, int quiet, char *in_buf,
                         size_t in_len) {
  conv_err_t e;
  memset(&e, 0, sizeof(e));
  capnp_dyn_set_max_depth(depth_cap);
  /* Without --quiet, `capnp` reads a first buffer to judge the format,
   * so empty input is a premature end of file. */
  if (!quiet && in_len == 0) {
    fprintf(stderr, "capnp-eval: %s\n", KJ_PREMATURE_EOF);
    free(in_buf);
    return 1;
  }
  if (!quiet && check_plausibility(from_fmt, (const uint8_t *)in_buf, in_len)) {
    free(in_buf);
    return 1;
  }
  if (in_len == 0) {
    free(in_buf);
    return 0;
  }

  if (from_fmt == FMT_BINARY || from_fmt == FMT_PACKED) {
    kj_stream_t st;
    kj_stream_init(&st, (const uint8_t *)in_buf, in_len, 8192);
    while (kj_stream_buffered(&st) > 0) {
      capnp_message_t m = {0};
      uint8_t *body = NULL;
      int late_fatal = 0, rc;
      size_t start = st.fdpos - st.avail;
      if (read_stream_message(&st, from_fmt == FMT_PACKED, &m, &body,
                              &late_fatal, &e)) {
        fprintf(stderr, "capnp-eval: %s\n",
                st.fatal ? "premature EOF" : "message cannot be read");
        free(in_buf);
        return 1;
      }
      lift_limits(&m);
      rc = convert_message(dyn, type_name, &m, to_fmt, pretty, seg_words, &e);
      capnp_message_free(&m);
      free(body);
      if (!rc)
        conv_report(&e);
      if (rc || late_fatal) {
        if (late_fatal && !rc)
          conv_abort_note(&e, "premature EOF");
        conv_abort(&e);
        free(in_buf);
        return 1;
      }
      /* PackedInputStream leaves a run that overshoots the message
       * unread, so the next message starts at the same byte and gets the
       * same result. C++ repeats it without end. */
      if (st.fdpos - st.avail == start) {
        conv_abort_note(&e, "packed input did not end cleanly on a message "
                            "boundary; the next message would repeat this "
                            "one");
        conv_abort(&e);
        free(in_buf);
        return 1;
      }
    }
    free(in_buf);
    return e.soft || st.soft ? 1 : 0;
  }

  if (from_fmt == FMT_FLAT || from_fmt == FMT_CANONICAL ||
      from_fmt == FMT_FLAT_PACKED) {
    uint8_t *raw = (uint8_t *)in_buf;
    size_t rlen = in_len;
    capnp_segment_t seg;
    capnp_message_t m = {0};
    if (from_fmt == FMT_FLAT_PACKED) {
      uint8_t *unpacked = NULL;
      size_t ulen = 0;
      if (read_flat_packed((const uint8_t *)in_buf, in_len, &unpacked, &ulen,
                           &e)) {
        free(in_buf);
        return 1;
      }
      free(in_buf);
      raw = unpacked;
      rlen = ulen;
    }
    seg.data = raw;
    seg.words = rlen / CAPNP_WORD_BYTES;
    if (segment_too_large(seg.words)) {
      free(raw);
      return 1;
    }
    /* An empty segment holds no root pointer, which getRoot recovers
     * from as an empty struct. A canonical check fails on it, but passes
     * a lone null root word, and ignores bytes past the last whole word. */
    if (seg.words == 0 && from_fmt != FMT_CANONICAL) {
      static const uint8_t null_root[CAPNP_WORD_BYTES];
      seg.data = null_root;
      seg.words = 1;
      conv_note(&e, NO_ROOT_DESC, NO_ROOT_LOC);
    }
    if (seg.words == 0 ||
        capnp_message_from_segments(&m, &seg, 1) != CAPNP_OK) {
      if (seg.words == 0)
        fprintf(stderr, "capnp-eval: capnp/compiler/capnp.c++:1059: failed: "
                        "expected message.isCanonical()\n");
      else
        conv_abort(&e);
      free(raw);
      return 1;
    }
    lift_limits(&m);
    if (from_fmt == FMT_CANONICAL) {
      int canon = 0;
      if (capnp_message_is_canonical(&m, &canon) != CAPNP_OK)
        canon = 0;
      if (!canon) {
        fprintf(stderr, "capnp-eval: capnp/compiler/capnp.c++:1059: failed: expected "
                        "message.isCanonical()\n");
        capnp_message_free(&m);
        free(raw);
        return 1;
      }
    }
    if (convert_message(dyn, type_name, &m, to_fmt, pretty, seg_words, &e)) {
      conv_abort(&e);
      capnp_message_free(&m);
      free(raw);
      return 1;
    }
    conv_report(&e);
    capnp_message_free(&m);
    free(raw);
    return e.soft ? 1 : 0;
  }

  if (from_fmt == FMT_TEXT || from_fmt == FMT_JSON) {
    size_t pos = 0, cstart = 0, clen = 0;
    int is_json = (from_fmt == FMT_JSON);
    if (!dyn || !type_name) {
      free(in_buf);
      return 1;
    }
    while (next_delimited_chunk(in_buf, in_len, &pos, is_json, &cstart,
                                &clen)) {
      uint8_t *msg_bytes = NULL;
      size_t mlen = 0;
      capnp_message_t m = {0};
      int soft = 0;
      int rc = is_json ? capnp_dyn_decode_json_recover(
                             dyn, type_name, in_buf + cstart, clen,
                             &msg_bytes, &mlen, &soft)
                       : capnp_dyn_decode_text_recover(
                             dyn, type_name, in_buf + cstart, clen,
                             &msg_bytes, &mlen, &soft);
      if (soft)
        conv_note(&e, capnp_dyn_soft_desc(), capnp_dyn_soft_loc());
      if (rc != CAPNP_OK ||
          capnp_message_from_flat(&m, msg_bytes, mlen) != CAPNP_OK) {
        if (rc != CAPNP_OK && capnp_dyn_fatal_desc()[0])
          fprintf(stderr, "capnp-eval: %s\n", capnp_dyn_fatal_desc());
        else if (rc != CAPNP_OK && capnp_dyn_error(dyn)[0])
          fprintf(stderr, "capnp-eval: %s\n", capnp_dyn_error(dyn));
        free(msg_bytes);
        free(in_buf);
        return 1;
      }
      free(msg_bytes);
      if (convert_built(dyn, type_name, &m, to_fmt, pretty, seg_words, &e)) {
        conv_abort(&e);
        capnp_message_free(&m);
        free(in_buf);
        return 1;
      }
      conv_report(&e);
      capnp_message_free(&m);
    }
    free(in_buf);
    return e.soft ? 1 : 0;
  }

  free(in_buf);
  return 1;
}

static void put_stderr(const char *s) {
  size_t n = strlen(s);
  while (n > 0) {
    ssize_t w = write(STDERR_FILENO, s, n);
    if (w <= 0)
      return;
    s += w;
    n -= (size_t)w;
  }
}

static void crash_handler(int signo) {
  char num[12];
  int i = (int)sizeof(num) - 1;
  int v = signo;
  const char *name = "Unknown signal";
  num[i] = 0;
  do {
    num[--i] = (char)('0' + v % 10);
    v /= 10;
  } while (v > 0 && i > 0);
  switch (signo) {
  case SIGSEGV:
    name = "Segmentation fault";
    break;
  case SIGBUS:
    name = "Bus error";
    break;
  case SIGFPE:
    name = "Floating point exception";
    break;
  case SIGABRT:
    name = "Aborted";
    break;
  case SIGILL:
    name = "Illegal instruction";
    break;
  case SIGSYS:
    name = "Bad system call";
    break;
  }
  put_stderr("*** Received signal #");
  put_stderr(num + i);
  put_stderr(": ");
  put_stderr(name);
  put_stderr("\n");
  _exit(1);
}

/* kj::TopLevelProcessContext reports these signals on an alternate stack,
 * so a stack overflow exits with status 1. */
static int use_alt_stack_in(char *buf, size_t n) {
  stack_t st;
  memset(&st, 0, sizeof(st));
  st.ss_sp = buf;
  st.ss_size = n;
  return sigaltstack(&st, NULL);
}

/* Each thread needs its own alternate stack. */
static void use_alt_stack(void) {
  static char alt_stack[65536];
  use_alt_stack_in(alt_stack, sizeof(alt_stack));
}

static void catch_crashes(void) {
  static char alt_stack[65536];
  static const int sigs[] = {SIGSEGV, SIGBUS, SIGFPE, SIGABRT, SIGILL, SIGSYS};
  struct sigaction sa;
  size_t i;
  if (use_alt_stack_in(alt_stack, sizeof(alt_stack)) != 0)
    return;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = crash_handler;
  sa.sa_flags = SA_ONSTACK | SA_NODEFER | SA_RESETHAND;
  sigemptyset(&sa.sa_mask);
  for (i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
    sigaction(sigs[i], &sa, NULL);
}

/* Length of the identifier at the start of @s. */
static size_t lead_ident(const char *s) {
  size_t n = 0;
  if (!isalpha((unsigned char)s[0]) && s[0] != '_')
    return 0;
  while (isalnum((unsigned char)s[n]) || s[n] == '_')
    n++;
  return n;
}

/* `using` declarations are not schema nodes, so the request does not
 * show them. They are read from the schema source. */
enum { TK_IDENT, TK_STR, TK_PUNCT, TK_OTHER };

typedef struct {
  int kind;
  size_t off, len;
} tok_t;

typedef struct {
  const char *text;
  tok_t *tok;
  size_t ntok;
  uint64_t file;
} scan_t;

static struct {
  capnp_eval_alias_t *a;
  size_t n, cap;
} aliases;

/* Declarations nested deeper than this are not read. */
#define SCAN_MAX_DEPTH 64

static void free_aliases(void) {
  size_t i;
  for (i = 0; i < aliases.n; i++) {
    free((char *)aliases.a[i].scope);
    free((char *)aliases.a[i].name);
    free((char *)aliases.a[i].import_name);
    free((char *)aliases.a[i].path);
  }
  free(aliases.a);
  memset(&aliases, 0, sizeof(aliases));
  capnp_dyn_eval_aliases(NULL, 0);
}

static int is_ident_start(int c) { return isalpha(c) || c == '_'; }
static int is_ident_char(int c) { return isalnum(c) || c == '_'; }

/* Tokens of the capnp lexer that matter for finding declarations:
 * comments and string contents are skipped. */
static tok_t *lex_schema(const char *s, size_t n, size_t *ntok) {
  tok_t *t = NULL;
  size_t nt = 0, cap = 0, i = 0;
  while (i < n) {
    unsigned char c = (unsigned char)s[i];
    tok_t k;
    if (isspace(c)) {
      i++;
      continue;
    }
    if (c == '#') {
      while (i < n && s[i] != '\n')
        i++;
      continue;
    }
    k.off = i;
    if (c == '"') {
      size_t j = i + 1;
      while (j < n && s[j] != '"')
        j += (s[j] == '\\' && j + 1 < n) ? 2 : 1;
      if (j >= n)
        break;
      k.kind = TK_STR;
      k.off = i + 1;
      k.len = j - i - 1;
      i = j + 1;
    } else if (is_ident_start(c)) {
      while (i < n && is_ident_char((unsigned char)s[i]))
        i++;
      k.kind = TK_IDENT;
      k.len = i - k.off;
    } else if (isdigit(c)) {
      while (i < n && (is_ident_char((unsigned char)s[i]) || s[i] == '.'))
        i++;
      k.kind = TK_OTHER;
      k.len = i - k.off;
    } else {
      k.kind = TK_PUNCT;
      k.len = 1;
      i++;
    }
    if (nt == cap) {
      size_t ncap = cap ? cap * 2 : 256;
      tok_t *nt2 = (tok_t *)realloc(t, ncap * sizeof(*t));
      if (!nt2) {
        free(t);
        return NULL;
      }
      t = nt2;
      cap = ncap;
    }
    t[nt++] = k;
  }
  *ntok = nt;
  return t ? t : (tok_t *)calloc(1, sizeof(*t));
}

static int tok_punct(const scan_t *sc, size_t i, char c) {
  return i < sc->ntok && sc->tok[i].kind == TK_PUNCT &&
         sc->text[sc->tok[i].off] == c;
}

static int tok_word(const scan_t *sc, size_t i, const char *w) {
  return i < sc->ntok && sc->tok[i].kind == TK_IDENT &&
         sc->tok[i].len == strlen(w) &&
         memcmp(sc->text + sc->tok[i].off, w, sc->tok[i].len) == 0;
}

static char *tok_dup(const scan_t *sc, size_t i) {
  char *s = (char *)malloc(sc->tok[i].len + 1);
  if (s) {
    memcpy(s, sc->text + sc->tok[i].off, sc->tok[i].len);
    s[sc->tok[i].len] = 0;
  }
  return s;
}

/* `using [<name> =] <target>;` in tokens [b, e) after the keyword.
 * Without `<name> =`, the name is the last name of the target. */
static int add_using(scan_t *sc, const char *scope, size_t b, size_t e) {
  capnp_eval_alias_t a;
  size_t k, last;
  char *path = NULL;
  size_t plen = 0, pcap = 0;
  int plain = 1;
  memset(&a, 0, sizeof(a));
  if (b + 1 < e && sc->tok[b].kind == TK_IDENT && tok_punct(sc, b + 1, '=')) {
    last = b;
    k = b + 2;
  } else {
    last = e - 1;
    k = b;
  }
  if (k >= e || last < b || sc->tok[last].kind != TK_IDENT)
    return 0;
  if (tok_word(sc, k, "import") && k + 1 < e &&
      sc->tok[k + 1].kind == TK_STR) {
    a.import_name = tok_dup(sc, k + 1);
    if (!a.import_name)
      return -1;
    if (memchr(a.import_name, '\\', sc->tok[k + 1].len))
      plain = 0;
    k += 2;
    if (k == e && last != b) {
      free((char *)a.import_name);
      return 0;
    }
  }
  while (plain && k < e) {
    int dot = tok_punct(sc, k, '.');
    size_t at = dot ? k + 1 : k;
    if ((!dot && (path || a.import_name)) || at >= e ||
        sc->tok[at].kind != TK_IDENT ||
        cmd_append(&path, &plen, &pcap, "%s%.*s", dot ? "." : "",
                   (int)sc->tok[at].len, sc->text + sc->tok[at].off)) {
      plain = 0;
      break;
    }
    k = at + 1;
  }
  if (plain && !path)
    path = (char *)calloc(1, 1);
  if (!plain) {
    free(path);
    path = NULL;
  }
  a.file = sc->file;
  a.scope = strdup(scope);
  a.name = tok_dup(sc, last);
  a.path = path;
  if (!a.scope || !a.name || (plain && !path)) {
    free((char *)a.scope);
    free((char *)a.name);
    free((char *)a.import_name);
    free(path);
    return -1;
  }
  if (aliases.n == aliases.cap) {
    size_t ncap = aliases.cap ? aliases.cap * 2 : 16;
    capnp_eval_alias_t *na =
        (capnp_eval_alias_t *)realloc(aliases.a, ncap * sizeof(*na));
    if (!na) {
      free((char *)a.scope);
      free((char *)a.name);
      free((char *)a.import_name);
      free(path);
      return -1;
    }
    aliases.a = na;
    aliases.cap = ncap;
  }
  aliases.a[aliases.n++] = a;
  return 0;
}

/* Reads one brace block from token *pi. @scope is NULL inside a block
 * that is not a named struct, interface or enum, whose aliases an eval
 * path cannot name. */
static int scan_block(scan_t *sc, size_t *pi, const char *scope, int depth) {
  size_t i = *pi;
  while (i < sc->ntok) {
    size_t j = i;
    int par = 0;
    const tok_t *name = NULL;
    if (tok_punct(sc, i, '}')) {
      *pi = i + 1;
      return 0;
    }
    if ((tok_word(sc, i, "struct") || tok_word(sc, i, "interface") ||
         tok_word(sc, i, "enum")) &&
        i + 1 < sc->ntok && sc->tok[i + 1].kind == TK_IDENT)
      name = &sc->tok[i + 1];
    while (j < sc->ntok &&
           !(par == 0 && (tok_punct(sc, j, ';') || tok_punct(sc, j, '{') ||
                          tok_punct(sc, j, '}')))) {
      if (tok_punct(sc, j, '(') || tok_punct(sc, j, '['))
        par++;
      else if (par > 0 && (tok_punct(sc, j, ')') || tok_punct(sc, j, ']')))
        par--;
      j++;
    }
    if (j >= sc->ntok)
      break;
    if (tok_punct(sc, j, ';')) {
      if (scope && tok_word(sc, i, "using") && add_using(sc, scope, i + 1, j))
        return -1;
      i = j + 1;
    } else if (tok_punct(sc, j, '}')) {
      i = j;
    } else {
      char *inner = NULL;
      size_t ilen = 0, icap = 0;
      int rc;
      if (depth >= SCAN_MAX_DEPTH)
        break;
      if (scope && name &&
          cmd_append(&inner, &ilen, &icap, "%s%s%.*s", scope,
                     scope[0] ? "." : "", (int)name->len,
                     sc->text + name->off))
        return -1;
      i = j + 1;
      rc = scan_block(sc, &i, inner, depth + 1);
      free(inner);
      if (rc)
        return rc;
    }
  }
  *pi = sc->ntok;
  return 0;
}

/* @p from @cwd as kj, and so the compiler, reads it: absolute, with "."
 * and ".." taken out by name before any symlink is followed. */
static char *norm_abs_path(const char *cwd, const char *p) {
  char *raw = NULL, *out, *dst;
  size_t rlen = 0, rcap = 0;
  const char *s;
  if (cmd_append(&raw, &rlen, &rcap, "%s/%s", p[0] == '/' ? "" : cwd, p)) {
    free(raw);
    return NULL;
  }
  out = (char *)malloc(strlen(raw) + 2);
  if (!out) {
    free(raw);
    return NULL;
  }
  dst = out;
  *dst++ = '/';
  s = raw;
  while (*s) {
    const char *e;
    size_t n;
    while (*s == '/')
      s++;
    if (!*s)
      break;
    e = s;
    while (*e && *e != '/')
      e++;
    n = (size_t)(e - s);
    if (n == 2 && s[0] == '.' && s[1] == '.') {
      while (dst > out + 1 && dst[-1] != '/')
        dst--;
      if (dst > out + 1)
        dst--;
    } else if (n != 1 || s[0] != '.') {
      if (dst > out + 1)
        *dst++ = '/';
      memcpy(dst, s, n);
      dst += n;
    }
    s = e;
  }
  *dst = 0;
  free(raw);
  return out;
}

/* The directory kj reads relative paths from: $PWD, with ".." taken by
 * name, when that path names the working directory and does not end in
 * a symlink, else getcwd(). */
static char *kj_cwd(void) {
  const char *pwd = getenv("PWD");
  char *norm = pwd && pwd[0] == '/' ? norm_abs_path("/", pwd) : NULL;
  struct stat a, b;
  if (norm && lstat(norm, &a) == 0 && lstat(".", &b) == 0 &&
      a.st_ino == b.st_ino && a.st_dev == b.st_dev)
    return norm;
  free(norm);
  return getcwd(NULL, 0);
}

/* Adds the aliases declared in the file at @path, whose node id is
 * @file. A file that cannot be read adds none. */
static int scan_aliases(const char *cwd, const char *path, uint64_t file) {
  char *lex = cwd ? norm_abs_path(cwd, path) : NULL;
  FILE *f = lex ? fopen(lex, "rb") : NULL;
  scan_t sc;
  size_t len = 0, i = 0;
  char *text;
  int rc;
  free(lex);
  if (!f)
    return 0;
  text = read_all(f, &len);
  fclose(f);
  if (!text)
    return -1;
  memset(&sc, 0, sizeof(sc));
  sc.text = text;
  sc.file = file;
  sc.tok = lex_schema(text, len, &sc.ntok);
  if (!sc.tok) {
    free(text);
    return -1;
  }
  do {
    rc = scan_block(&sc, &i, "", 0);
  } while (rc == 0 && i < sc.ntok);
  free(sc.tok);
  free(text);
  return rc;
}

static int main_alias(uint64_t file, const char *name, size_t n) {
  size_t i;
  for (i = 0; i < aliases.n; i++) {
    const capnp_eval_alias_t *a = &aliases.a[i];
    if (a->file == file && !a->scope[0] && strlen(a->name) == n &&
        memcmp(a->name, name, n) == 0)
      return 1;
  }
  return 0;
}

/* The include directory of the `capnp` on PATH, which compile_files
 * passes when no -I is given. */
static char *std_include_dir(void) {
  const char *p = getenv("PATH");
  while (p && *p) {
    size_t n = strcspn(p, ":");
    char *exe = NULL, *slash;
    size_t len = 0, cap = 0;
    if (n > 0 && cmd_append(&exe, &len, &cap, "%.*s/capnp", (int)n, p) == 0 &&
        access(exe, X_OK) == 0) {
      slash = strrchr(exe, '/');
      *slash = 0;
      slash = strrchr(exe, '/');
      if (slash)
        *slash = 0;
      else
        strcpy(exe, ".");
      len = strlen(exe);
      if (cmd_append(&exe, &len, &cap, "/include") == 0)
        return exe;
    }
    free(exe);
    p += n;
    if (*p == ':')
      p++;
  }
  return NULL;
}

/* Import directories `capnp compile` searches after those of -I. The
 * last one stands for the include directory it was built with. */
#define STD_DIRS 3
static void std_dirs(const char *out[STD_DIRS], char **std) {
  *std = std_include_dir();
  out[0] = "/usr/local/include";
  out[1] = "/usr/include";
  out[2] = *std;
}

static int lex_readable(const char *cwd, const char *path) {
  char *lex = norm_abs_path(cwd, path);
  int ok = lex && access(lex, R_OK) == 0;
  free(lex);
  return ok;
}

/* File path of `import "<name>"` in the file at @from, as the compiler
 * finds it: relative to that file, or for "/x" under each import
 * directory, with ".." read from @cwd by name. NULL when there is
 * none. */
static char *import_file(const char *cwd, const char *from, const char *name,
                         const char **import_dirs, int nimports) {
  char *out = NULL;
  size_t len = 0, cap = 0;
  if (name[0] == '/') {
    const char *sd[STD_DIRS];
    char *std;
    int i;
    std_dirs(sd, &std);
    for (i = 0; i < (nimports ? nimports : 1) + STD_DIRS; i++) {
      const char *dir = i < nimports ? import_dirs[i]
                        : nimports == 0 && i == 0
                            ? std
                            : sd[i - (nimports ? nimports : 1)];
      len = 0;
      if (!dir)
        continue;
      if (cmd_append(&out, &len, &cap, "%s%s", dir, name))
        break;
      if (lex_readable(cwd, out)) {
        free(std);
        return out;
      }
    }
    free(std);
    free(out);
    return NULL;
  }
  {
    const char *slash = strrchr(from, '/');
    int dir = slash ? (int)(slash - from + 1) : 0;
    if (cmd_append(&out, &len, &cap, "%s%.*s%s",
                   !dir && name[0] == '-' ? "./" : "", dir, from, name) ||
        !lex_readable(cwd, out)) {
      free(out);
      return NULL;
    }
  }
  return out;
}

#define CLOSURE_MAX_FILES 64
/* Compiles of the mirror before it gives up. Each one drops at least
 * one statement. */
#define MIRROR_ROUNDS 32
#define MIRROR_DIRS (32 + 1 + STD_DIRS)

/* Loads the aliases of every requested file. paths[i] is the source of
 * requested file i. */
static int load_aliases(capnp_dyn_t *dyn, char *const *paths, int npaths) {
  uint32_t i;
  uint64_t id;
  uint32_t nimp;
  char *cwd = kj_cwd();
  free_aliases();
  for (i = 0; (int)i < npaths &&
              capnp_dyn_requested_file(dyn, i, &id, &nimp) == 0;
       i++) {
    if (scan_aliases(cwd, paths[i], id)) {
      free(cwd);
      return -1;
    }
  }
  free(cwd);
  capnp_dyn_eval_aliases(aliases.a, aliases.n);
  return 0;
}

/* A schema file and every file it imports or embeds, directly or not.
 * path[i] is the name the compiler is given, real[i] the absolute path
 * the compiler reads it from, with ".." taken by name from cwd, and
 * text[i] its source. embed[i] marks a file read by `embed`, which the
 * compiler is not given. link[k] is another path of file link_of[k]
 * that the compiler loads as that file. */
typedef struct {
  char *cwd;
  char *path[CLOSURE_MAX_FILES];
  char *real[CLOSURE_MAX_FILES];
  char *text[CLOSURE_MAX_FILES];
  size_t len[CLOSURE_MAX_FILES];
  int embed[CLOSURE_MAX_FILES];
  dev_t dev[CLOSURE_MAX_FILES];
  ino_t ino[CLOSURE_MAX_FILES];
  int n;
  char *link[CLOSURE_MAX_FILES];
  int link_of[CLOSURE_MAX_FILES];
  int nlinks;
} closure_t;

static void free_closure(closure_t *c) {
  int i;
  for (i = 0; i < c->n; i++) {
    free(c->path[i]);
    free(c->real[i]);
    free(c->text[i]);
  }
  for (i = 0; i < c->nlinks; i++)
    free(c->link[i]);
  free(c->cwd);
  c->cwd = NULL;
  c->n = 0;
  c->nlinks = 0;
}

static const char *base_name(const char *p) {
  const char *s = strrchr(p, '/');
  return s ? s + 1 : p;
}

/* The compiler loads a file it reaches by 2 paths once when both name
 * the same file and end in the same name. */
static int closure_add(closure_t *c, char *path, int embed) {
  char *rp = norm_abs_path(c->cwd, path);
  struct stat st;
  FILE *f = NULL;
  int i, k;
  if (rp && stat(rp, &st)) {
    free(rp);
    rp = NULL;
  }
  for (i = 0; rp && i < c->n; i++) {
    if (strcmp(rp, c->real[i]) == 0)
      break;
    if (c->dev[i] == st.st_dev && c->ino[i] == st.st_ino &&
        strcmp(base_name(rp), base_name(c->real[i])) == 0) {
      for (k = 0; k < c->nlinks && strcmp(rp, c->link[k]) != 0; k++)
        ;
      if (k == c->nlinks && k < CLOSURE_MAX_FILES) {
        c->link[k] = rp;
        c->link_of[k] = i;
        c->nlinks++;
        rp = NULL;
      }
      break;
    }
  }
  if (!rp || i < c->n || c->n >= CLOSURE_MAX_FILES ||
      !(f = fopen(rp, "rb"))) {
    free(rp);
    free(path);
    return 0;
  }
  c->text[c->n] = read_all(f, &c->len[c->n]);
  fclose(f);
  if (!c->text[c->n]) {
    free(rp);
    free(path);
    return -1;
  }
  c->path[c->n] = path;
  c->real[c->n] = rp;
  c->dev[c->n] = st.st_dev;
  c->ino[c->n] = st.st_ino;
  c->embed[c->n++] = embed;
  return 0;
}

/* Reads `import "<name>"` and `embed "<name>"` from the sources. */
static int gather_closure(closure_t *c, const char *schema_path,
                          const char **import_dirs, int nimports) {
  int i;
  char *main_path = strdup(schema_path);
  memset(c, 0, sizeof(*c));
  c->cwd = kj_cwd();
  if (!main_path || !c->cwd) {
    free(main_path);
    return -1;
  }
  if (closure_add(c, main_path, 0) || c->n != 1)
    return -1;
  for (i = 0; i < c->n; i++) {
    size_t ntok = 0, k;
    tok_t *t;
    if (c->embed[i])
      continue;
    t = lex_schema(c->text[i], c->len[i], &ntok);
    if (!t)
      return -1;
    for (k = 0; k + 1 < ntok; k++) {
      const tok_t *w = &t[k];
      int embed = w->kind == TK_IDENT && w->len == 5 &&
                  memcmp(c->text[i] + w->off, "embed", 5) == 0;
      char *name, *file;
      if (!(embed || (w->kind == TK_IDENT && w->len == 6 &&
                      memcmp(c->text[i] + w->off, "import", 6) == 0)) ||
          t[k + 1].kind != TK_STR)
        continue;
      name = strndup(c->text[i] + t[k + 1].off, t[k + 1].len);
      if (!name) {
        free(t);
        return -1;
      }
      file = strlen(name) != t[k + 1].len || strchr(name, '\\')
                 ? NULL
                 : import_file(c->cwd, c->path[i], name, import_dirs,
                               nimports);
      free(name);
      if (file && closure_add(c, file, embed)) {
        free(t);
        return -1;
      }
    }
    free(t);
  }
  return 0;
}

/* Start and end of the innermost statement in the block from token @i
 * that holds byte @off: a declaration, a field, a method or an
 * enumerant. *first is its first token, and chain[0..*nchain) the name
 * tokens of the struct, interface and enum blocks around it. 0 when no
 * statement holds it. */
static int stmt_at(const scan_t *sc, size_t i, size_t textlen, size_t off,
                   size_t *from, size_t *to, size_t *first, size_t *chain,
                   int *nchain, int depth) {
  while (i < sc->ntok && !tok_punct(sc, i, '}')) {
    size_t j = i, end;
    int par = 0;
    while (j < sc->ntok &&
           !(par == 0 && (tok_punct(sc, j, ';') || tok_punct(sc, j, '{') ||
                          tok_punct(sc, j, '}')))) {
      if (tok_punct(sc, j, '(') || tok_punct(sc, j, '['))
        par++;
      else if (par > 0 && (tok_punct(sc, j, ')') || tok_punct(sc, j, ']')))
        par--;
      j++;
    }
    if (j >= sc->ntok || tok_punct(sc, j, '}')) {
      end = j < sc->ntok ? sc->tok[j].off : textlen;
      j = sc->ntok;
    } else if (tok_punct(sc, j, '{')) {
      size_t close = j + 1;
      int nest = 1, named;
      for (; close < sc->ntok; close++) {
        if (tok_punct(sc, close, '{'))
          nest++;
        else if (tok_punct(sc, close, '}') && --nest == 0)
          break;
      }
      end = close < sc->ntok ? sc->tok[close].off + 1 : textlen;
      named = (tok_word(sc, i, "struct") || tok_word(sc, i, "interface") ||
               tok_word(sc, i, "enum")) &&
              i + 1 < sc->ntok && sc->tok[i + 1].kind == TK_IDENT;
      if (off >= sc->tok[i].off && off < end && depth < SCAN_MAX_DEPTH) {
        if (named)
          chain[(*nchain)++] = i + 1;
        if (stmt_at(sc, j + 1, textlen, off, from, to, first, chain, nchain,
                    depth + 1))
          return 1;
        if (named)
          (*nchain)--;
      }
      j = close;
    } else {
      end = sc->tok[j].off + 1;
    }
    if (off >= sc->tok[i].off && off < end) {
      *from = sc->tok[i].off;
      *to = end;
      *first = i;
      return 1;
    }
    i = j + 1;
  }
  return 0;
}

/* A statement compile_mirror left out, and the compiler error that
 * reported it. @scope holds the dotted names of the struct, interface
 * and enum blocks around it. @name is the name it declares, NULL for a
 * field, method or enumerant, which the node around it needs. */
typedef struct {
  int src;
  uint64_t file;
  char *scope;
  char *name;
  char *msg;
  size_t from, to;
  int hit;
} blank_t;

static struct {
  blank_t *b;
  size_t n, cap;
} blanks;

static void free_blanks(void) {
  size_t i;
  for (i = 0; i < blanks.n; i++) {
    free(blanks.b[i].scope);
    free(blanks.b[i].name);
    free(blanks.b[i].msg);
  }
  free(blanks.b);
  memset(&blanks, 0, sizeof(blanks));
}

/* Records the statement that holds line @line, column @col of @text, as
 * the compiler counts them from 1. */
static int find_stmt(const char *text, size_t len, unsigned line,
                     unsigned col, blank_t *out) {
  static const char *const decls[] = {"using",     "const",     "struct",
                                      "enum",      "interface", "annotation"};
  scan_t sc;
  size_t off = 0, first = 0, chain[SCAN_MAX_DEPTH + 1], w, slen = 0,
         scap = 0;
  unsigned l;
  int r, nchain = 0, k, decl = 0;
  for (l = 1; l < line && off < len; off++) {
    if (text[off] == '\n')
      l++;
  }
  if (l != line || col == 0 || off + col - 1 >= len)
    return -1;
  off += col - 1;
  memset(&sc, 0, sizeof(sc));
  sc.text = text;
  sc.tok = lex_schema(text, len, &sc.ntok);
  if (!sc.tok)
    return -1;
  r = stmt_at(&sc, 0, len, off, &out->from, &out->to, &first, chain, &nchain,
              0);
  out->scope = r ? (char *)calloc(1, 1) : NULL;
  for (k = 0; out->scope && k < nchain; k++) {
    if (cmd_append(&out->scope, &slen, &scap, "%s%.*s", k ? "." : "",
                   (int)sc.tok[chain[k]].len, text + sc.tok[chain[k]].off)) {
      free(out->scope);
      out->scope = NULL;
    }
  }
  for (w = 0; w < sizeof(decls) / sizeof(decls[0]); w++)
    decl |= tok_word(&sc, first, decls[w]);
  out->name = NULL;
  if (out->scope && decl) {
    size_t at = first + 1;
    if (tok_word(&sc, first, "using") && !tok_punct(&sc, first + 2, '='))
      for (at = first + 1; at + 1 < sc.ntok && !tok_punct(&sc, at + 1, ';');
           at++)
        ;
    out->name = at < sc.ntok && sc.tok[at].kind == TK_IDENT
                    ? tok_dup(&sc, at)
                    : (char *)calloc(1, 1);
    if (!out->name) {
      free(out->scope);
      out->scope = NULL;
    }
  }
  free(sc.tok);
  return out->scope ? 0 : -1;
}

static void blank_span(char *text, size_t from, size_t to) {
  size_t k;
  for (k = from; k < to; k++) {
    if (text[k] != '\n')
      text[k] = ' ';
  }
}

static char *join_path(const char *a, const char *b) {
  char *out = NULL;
  size_t len = 0, cap = 0;
  if (cmd_append(&out, &len, &cap, "%s%s%s", a, b[0] == '/' ? "" : "/", b)) {
    free(out);
    return NULL;
  }
  return out;
}

/* Creates the directories of @path below @top. Each one must be a
 * directory and not a symlink, so nothing under @top leads out of it. */
static int make_parents(const char *top, char *path) {
  size_t n = strlen(top);
  char *p;
  if (strncmp(path, top, n) != 0 || path[n] != '/')
    return -1;
  for (p = path + n + 1; (p = strchr(p, '/')); p++) {
    struct stat st;
    int bad;
    *p = 0;
    bad = (mkdir(path, 0700) && errno != EEXIST) || lstat(path, &st) ||
          !S_ISDIR(st.st_mode);
    *p = '/';
    if (bad)
      return -1;
  }
  return 0;
}

static int write_file(const char *path, const char *text, size_t len) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
  FILE *f = fd < 0 ? NULL : fdopen(fd, "wb");
  int rc;
  if (!f) {
    if (fd >= 0)
      close(fd);
    return -1;
  }
  rc = fwrite(text, 1, len, f) == len ? 0 : -1;
  if (fclose(f))
    rc = -1;
  return rc;
}

static int remove_entry(const char *path, const struct stat *st, int flag,
                        struct FTW *ftw) {
  (void)st;
  (void)flag;
  (void)ftw;
  remove(path);
  return 0;
}

/* Index of the closure file a compiler error line names, with its line
 * and column. -1 when the line names none. */
static int error_site(const closure_t *c, const struct stat *mst,
                      const char *mcwd, const char *msg, unsigned *line,
                      unsigned *col) {
  const char *p;
  for (p = strchr(msg, ':'); p; p = strchr(p + 1, ':')) {
    char *end, *name, *full;
    struct stat st;
    unsigned long l, k;
    int i, ok;
    if (!isdigit((unsigned char)p[1]))
      continue;
    l = strtoul(p + 1, &end, 10);
    if (*end != ':' || !isdigit((unsigned char)end[1]))
      continue;
    k = strtoul(end + 1, &end, 10);
    name = strndup(msg, (size_t)(p - msg));
    full = name ? (name[0] == '/' ? strdup(name) : join_path(mcwd, name))
                : NULL;
    ok = full && stat(full, &st) == 0;
    free(name);
    free(full);
    for (i = 0; ok && i < c->n; i++) {
      if (mst[i].st_ino == st.st_ino && mst[i].st_dev == st.st_dev &&
          mst[i].st_nlink)
        break;
    }
    if (!ok || i >= c->n || l == 0 || l > UINT_MAX || k > UINT_MAX)
      return -1;
    *line = (unsigned)l;
    *col = (unsigned)k;
    return i;
  }
  return -1;
}

/* The compiler checks every declaration of a file it is given, but an
 * eval path or root type only loads the nodes it names. So when the
 * closure does not compile, it compiles from a copy of each file under a
 * temporary directory. The copies leave out each statement the compiler
 * reports an error in, until the compile succeeds. An error in the
 * schema file itself stops it. Each copy, the working directory and each
 * import directory sit at their path as the compiler reads it, with
 * ".." taken by name, under root/ of that directory, so the copies hold
 * no symlink, and the compiler prints the names it prints for the
 * files. */
static int compile_mirror(closure_t *c, const char **import_dirs,
                          int nimports, capnp_dyn_t **out) {
  const char *tmp = getenv("TMPDIR");
  char *mdir = NULL, *mroot = NULL, *mcwd = NULL, *errf = NULL;
  const char *cwd = c->cwd;
  char *args[CLOSURE_MAX_FILES], *mabs[CLOSURE_MAX_FILES],
      *dirs[MIRROR_DIRS];
  struct stat mst[CLOSURE_MAX_FILES];
  const char *dirp[MIRROR_DIRS];
  int i, nargs = 0, ndirs = 0, round, rc = -1, mdir_ok = 0;
  size_t len = 0, cap = 0, first = blanks.n, nb;
  memset(mabs, 0, sizeof(mabs));
  memset(mst, 0, sizeof(mst));
  memset(dirs, 0, sizeof(dirs));
  if (cmd_append(&mdir, &len, &cap, "%s/capnp-eval-XXXXXX",
                 tmp && tmp[0] ? tmp : "/tmp") ||
      !mkdtemp(mdir))
    goto out;
  mdir_ok = 1;
  {
    char *rd = realpath(mdir, NULL);
    mroot = rd ? join_path(rd, "root") : NULL;
    errf = rd ? join_path(rd, "err") : NULL;
    free(rd);
  }
  if (!cwd || !mroot || !errf || mkdir(mroot, 0700) ||
      !(mcwd = join_path(mroot, cwd)))
    goto out;
  for (i = 0; i < c->n; i++) {
    if (!(mabs[i] = join_path(mroot, c->real[i])) ||
        make_parents(mroot, mabs[i]) ||
        write_file(mabs[i], c->text[i], c->len[i]) ||
        lstat(mabs[i], &mst[i]))
      goto out;
  }
  for (i = 0; i < c->nlinks; i++) {
    char *lp = join_path(mroot, c->link[i]);
    int bad = !lp || make_parents(mroot, lp) || link(mabs[c->link_of[i]], lp);
    free(lp);
    if (bad)
      goto out;
  }
  {
    char *probe = join_path(mcwd, "x");
    int bad = !probe || make_parents(mroot, probe);
    free(probe);
    if (bad)
      goto out;
  }
  for (i = 0; i < c->n; i++) {
    if (c->embed[i])
      continue;
    args[nargs] = strdup(mabs[i]);
    if (!args[nargs++])
      goto out;
  }
  {
    const char *sd[STD_DIRS];
    char *std;
    int nd = (nimports ? nimports : 1) + STD_DIRS;
    std_dirs(sd, &std);
    for (i = 0; i < nd && i < MIRROR_DIRS; i++) {
      const char *d = i < nimports ? import_dirs[i]
                      : nimports == 0 && i == 0
                          ? std
                          : sd[i - (nimports ? nimports : 1)];
      char *rd = d ? norm_abs_path(cwd, d) : NULL;
      struct stat st;
      dirs[i] = rd && stat(rd, &st) == 0 && S_ISDIR(st.st_mode)
                    ? join_path(mroot, rd)
                    : NULL;
      free(rd);
      if (dirs[i]) {
        char *md = join_path(dirs[i], "x");
        int bad = !md || make_parents(mroot, md);
        free(md);
        if (bad) {
          free(std);
          goto out;
        }
        dirp[ndirs++] = dirs[i];
      }
    }
    free(std);
  }
  for (round = 0; round < MIRROR_ROUNDS; round++) {
    FILE *f;
    char *err, *line, *save = NULL;
    size_t elen = 0;
    int dropped = 0, fatal = 0;
    if (compile_files(args[0], (const char *const *)args + 1, nargs - 1, errf,
                      mcwd, dirp, ndirs, out) == 0) {
      rc = capnp_dyn_requested_file(*out, (uint32_t)nargs - 1, &(uint64_t){0},
                                    &(uint32_t){0}) == 0
               ? 0
               : -1;
      if (rc == 0) {
        char *src[CLOSURE_MAX_FILES];
        int ns = 0, req[CLOSURE_MAX_FILES];
        size_t b;
        for (i = 0; i < c->n; i++) {
          req[i] = ns;
          if (!c->embed[i])
            src[ns++] = mabs[i];
        }
        rc = load_aliases(*out, src, ns);
        for (b = 0; rc == 0 && b < blanks.n; b++) {
          uint32_t nimp;
          rc = capnp_dyn_requested_file(*out, (uint32_t)req[blanks.b[b].src],
                                        &blanks.b[b].file, &nimp);
        }
      }
      if (rc) {
        capnp_dyn_free(*out);
        *out = NULL;
      }
      break;
    }
    if (!(f = fopen(errf, "rb")))
      break;
    err = read_all(f, &elen);
    fclose(f);
    if (!err)
      break;
    for (line = strtok_r(err, "\n", &save); line && !fatal;
         line = strtok_r(NULL, "\n", &save)) {
      unsigned l = 0, k = 0;
      int at = error_site(c, mst, mcwd, line, &l, &k);
      blank_t b;
      memset(&b, 0, sizeof(b));
      if (at == 0) {
        fatal = 1;
      } else if (at > 0 && find_stmt(c->text[at], c->len[at], l, k, &b) == 0) {
        size_t ml = strlen(mroot);
        b.src = at;
        b.msg = strdup(strncmp(line, mroot, ml) == 0 ? line + ml : line);
        if (blanks.n == blanks.cap) {
          size_t ncap = blanks.cap ? blanks.cap * 2 : 16;
          blank_t *grown =
              (blank_t *)realloc(blanks.b, ncap * sizeof(*grown));
          if (grown) {
            blanks.b = grown;
            blanks.cap = ncap;
          }
        }
        if (!b.msg || blanks.n == blanks.cap) {
          free(b.scope);
          free(b.name);
          free(b.msg);
          fatal = 1;
        } else {
          blanks.b[blanks.n++] = b;
          dropped = 1;
        }
      }
    }
    free(err);
    if (fatal || !dropped)
      break;
    for (nb = first; nb < blanks.n; nb++)
      blank_span(c->text[blanks.b[nb].src], blanks.b[nb].from,
                 blanks.b[nb].to);
    first = blanks.n;
    for (i = 1; i < c->n; i++) {
      if (write_file(mabs[i], c->text[i], c->len[i]))
        fatal = 1;
    }
    if (fatal)
      break;
  }
out:
  for (i = 0; i < nargs; i++)
    free(args[i]);
  for (i = 0; i < MIRROR_DIRS; i++)
    free(dirs[i]);
  for (i = 0; i < c->n; i++) {
    free(mabs[i]);
  }
  if (rc)
    free_blanks();
  if (mdir_ok)
    nftw(mdir, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
  free(mdir);
  free(mroot);
  free(mcwd);
  free(errf);
  return rc;
}

/* An import reaches nodes the request of the main file leaves out, so
 * an eval path or root type that goes through an import alias compiles
 * the main file again with each file it imports, directly or not. When
 * that compile fails, the request of the main file stays, and
 * imports_kept_main says so. */
static int imports_kept_main;

static int compile_imports(const char *schema_path, const char **import_dirs,
                           int nimports, capnp_dyn_t **dyn) {
  closure_t c;
  char *paths[CLOSURE_MAX_FILES];
  capnp_dyn_t *next = NULL;
  int i, n = 0, rc;
  free_blanks();
  if (gather_closure(&c, schema_path, import_dirs, nimports)) {
    free_closure(&c);
    return -1;
  }
  for (i = 0; i < c.n; i++) {
    if (!c.embed[i])
      paths[n++] = c.path[i];
  }
  if (n > 1 &&
      compile_files(schema_path, (const char *const *)paths + 1, n - 1,
                    "/dev/null", NULL, import_dirs, nimports, &next) == 0 &&
      capnp_dyn_requested_file(next, (uint32_t)n - 1, &(uint64_t){0},
                               &(uint32_t){0}) == 0) {
    capnp_dyn_free(*dyn);
    *dyn = next;
    rc = load_aliases(*dyn, paths, n);
  } else {
    capnp_dyn_free(next);
    next = NULL;
    if (n > 1 &&
        compile_mirror(&c, import_dirs, nimports, &next) == 0) {
      capnp_dyn_free(*dyn);
      *dyn = next;
      rc = 0;
    } else {
      char *path = (char *)schema_path;
      imports_kept_main = 1;
      rc = load_aliases(*dyn, &path, 1);
    }
  }
  free_closure(&c);
  return rc;
}

/* Aliases an eval path may go through. */
static int prepare_eval_aliases(const char *schema_path,
                                const char **import_dirs, int nimports,
                                capnp_dyn_t **dyn) {
  char *path = (char *)schema_path;
  size_t i;
  if (load_aliases(*dyn, &path, 1))
    return -1;
  for (i = 0; i < aliases.n; i++) {
    if (aliases.a[i].import_name)
      return compile_imports(schema_path, import_dirs, nimports, dyn);
  }
  return 0;
}

/* The compiler looks up the first name of an expression or a root type
 * in the file's top-level scope only, not in nested scopes or imports. */
static int name_in_scope(capnp_dyn_t *dyn, const char *schema_path,
                         const char *expr, int as_type) {
  size_t n = lead_ident(expr);
  uint64_t main_id = 0;
  uint32_t nimp = 0;
  char *path = (char *)schema_path;
  if (n == 0 || capnp_dyn_main_scope_has(dyn, expr, n))
    return 1;
  if (capnp_dyn_requested_file(dyn, 0, &main_id, &nimp) == 0 &&
      load_aliases(dyn, &path, 1) == 0 && main_alias(main_id, expr, n))
    return 1;
  if (as_type)
    fprintf(stderr, "capnp-eval: %s: 1-%zu: Not defined: %.*s\n", expr, n,
            (int)n, expr);
  else
    fprintf(stderr, "capnp-eval: %s: '%.*s' is not defined.\n", expr, (int)n,
            expr);
  return 0;
}

typedef struct {
  int root;
  uint64_t file;
  char *path;
} uses_ctx_t;

static void mark_uses(void *ctx, uint64_t file, const char *path,
                      size_t len) {
  uses_ctx_t *u = (uses_ctx_t *)ctx;
  size_t i;
  if (!u->root) {
    u->root = 1;
    u->file = file;
    u->path = strndup(path, len);
  }
  for (i = 0; i < blanks.n; i++) {
    blank_t *b = &blanks.b[i];
    if (!b->name && b->file == file && strlen(b->scope) == len &&
        memcmp(b->scope, path, len) == 0)
      b->hit = 1;
  }
}

/* The compiler reports an error in a node when it loads it. A path or
 * root type loads its node and the nodes its fields and const type use,
 * so a statement the mirror left out of one of those, or the declaration
 * of the name the path stops at, prints its error. With @json, the JSON
 * codec also loads the annotations of those nodes. 1 when there was
 * one. */
static int report_blanked(capnp_dyn_t *dyn, const char *expr, int json) {
  uses_ctx_t u;
  uint64_t id = 0;
  size_t stop = 0, i, plen;
  int r, any = 0;
  if (!blanks.n)
    return 0;
  for (i = 0; i < blanks.n; i++)
    blanks.b[i].hit = 0;
  r = capnp_dyn_path_node(dyn, expr, &id, &stop);
  if (r < 0)
    return 0;
  memset(&u, 0, sizeof(u));
  capnp_dyn_node_uses(dyn, id, json, mark_uses, &u);
  plen = strcspn(expr + stop, ".[");
  for (i = 0; r == 1 && u.path && i < blanks.n; i++) {
    blank_t *b = &blanks.b[i];
    if (b->name && b->file == u.file && strcmp(b->scope, u.path) == 0 &&
        strlen(b->name) == plen && memcmp(b->name, expr + stop, plen) == 0)
      b->hit = 1;
  }
  free(u.path);
  fflush(stdout);
  for (i = 0; i < blanks.n; i++) {
    if (blanks.b[i].hit) {
      fprintf(stderr, "%s\n", blanks.b[i].msg);
      any = 1;
    }
  }
  return any;
}

static int plain_path(const char *s) {
  if (*s == '.')
    s++;
  for (;;) {
    if (!is_ident_start((unsigned char)*s))
      return 0;
    while (is_ident_char((unsigned char)*s))
      s++;
    if (*s == 0)
      return 1;
    if (*s++ != '.')
      return 0;
  }
}

/* Whether the root type loads a node with a compile error, after which
 * capnp exits 1 once it has written the output. */
static int type_blank_hit;

/* The compiler reads a root type that is a name path from the file scope
 * through nested nodes and aliases, imports included. 0 after printing
 * why it does not name a struct. */
static int type_in_scope(capnp_dyn_t **dyn, const char *schema_path,
                         const char **import_dirs, int nimports,
                         const char *type_name, int json) {
  int is_struct = 0, r;
  size_t bad = 0, i;
  if (type_name[0] == '.') {
    size_t n = lead_ident(type_name + 1);
    uint64_t main_id = 0;
    uint32_t nimp = 0;
    char *path = (char *)schema_path;
    if (n > 0 && !capnp_dyn_main_scope_has(*dyn, type_name + 1, n) &&
        !(capnp_dyn_requested_file(*dyn, 0, &main_id, &nimp) == 0 &&
          load_aliases(*dyn, &path, 1) == 0 &&
          main_alias(main_id, type_name + 1, n))) {
      fprintf(stderr, "capnp-eval: %s: 2-%zu: Not defined: %.*s\n", type_name,
              n + 1, (int)n, type_name + 1);
      return 0;
    }
  } else if (!name_in_scope(*dyn, schema_path, type_name, 1)) {
    return 0;
  }
  if (!plain_path(type_name))
    return 1;
  {
    char *path = (char *)schema_path;
    if (load_aliases(*dyn, &path, 1))
      return 1;
  }
  r = capnp_dyn_type_path(*dyn, type_name, &is_struct, &bad);
  if (r != 0) {
    for (i = 0; i < aliases.n && !aliases.a[i].import_name; i++)
      ;
    if (i < aliases.n &&
        compile_imports(schema_path, import_dirs, nimports, dyn) == 0)
      r = capnp_dyn_type_path(*dyn, type_name, &is_struct, &bad);
  }
  type_blank_hit = report_blanked(*dyn, type_name, json);
  /* The imports do not compile, even without the statements with an
   * error, and the request of the main file does not hold the type. A
   * conversion that reads no schema would otherwise still succeed. */
  if (r < 0 && imports_kept_main) {
    fprintf(stderr, "capnp-eval: no such type; name = %s\n", type_name);
    return 0;
  }
  if (r == 0 && !is_struct) {
    fprintf(stderr, "capnp-eval: %s: Type is not a struct.\n", type_name);
    return 0;
  }
  if (r == 1 && bad > 1) {
    size_t n = strcspn(type_name + bad, ".");
    fprintf(stderr,
            "capnp-eval: %s: %zu-%zu: '%.*s' has no member named '%.*s'\n",
            type_name, bad + 1, bad + n, (int)(bad - 1), type_name, (int)n,
            type_name + bad);
    return 0;
  }
  return 1;
}

static void report_eval_failure(capnp_dyn_t *dyn, const char *expr) {
  if (strncmp(capnp_dyn_eval_msg(), "capnp/", 6) == 0)
    fprintf(stderr, "capnp-eval: %s\n", capnp_dyn_eval_msg());
  else if (capnp_dyn_eval_msg()[0])
    fprintf(stderr, "capnp-eval: %s: %s\n", expr, capnp_dyn_eval_msg());
  else if (strcmp(capnp_dyn_error(dyn), CAPNP_DYN_EVAL_NOT_STRUCT) == 0)
    fprintf(stderr, "capnp-eval: %s: %s\n", expr, CAPNP_DYN_EVAL_NOT_STRUCT);
  else
    fprintf(stderr, "capnp-eval: could not evaluate %s\n", expr);
}

int main(int argc, char **argv) {
  const char *import_dirs[32];
  int nimports = 0;
  const char *pos_args[8];
  int npos = 0;
  int pretty = 1;
  int flag_flat = 0, flag_packed = 0, flag_binary = 0, flag_quiet = 0;
  int eval_fmt = FMT_TEXT;
  size_t seg_words = 0;
  int i;

  catch_crashes();
  for (i = 1; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "--help") == 0) {
      printf("usage: capnp-eval [eval|convert|decode|encode] ...\n");
      return 0;
    } else if (strcmp(a, "--short") == 0) {
      pretty = 0;
    } else if (strcmp(a, "--flat") == 0) {
      flag_flat = 1;
    } else if (strcmp(a, "-p") == 0 || strcmp(a, "--packed") == 0) {
      flag_packed = 1;
    } else if (strcmp(a, "-b") == 0 || strcmp(a, "--binary") == 0) {
      flag_binary = 1;
    } else if (strcmp(a, "--quiet") == 0) {
      flag_quiet = 1;
    } else if (strcmp(a, "--no-standard-import") == 0) {
      /* accepted for CLI compatibility */
    } else if (strncmp(a, "-I", 2) == 0) {
      const char *dir = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
      if (!dir || nimports >= 32)
        return 1;
      import_dirs[nimports++] = dir;
    } else if (strncmp(a, "--import-path=", 14) == 0) {
      if (nimports >= 32)
        return 1;
      import_dirs[nimports++] = a + 14;
    } else if (strncmp(a, "-o", 2) == 0) {
      const char *f = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
      if (!f || (eval_fmt = parse_fmt(f)) < 0)
        return 1;
    } else if (strncmp(a, "--output=", 9) == 0) {
      if ((eval_fmt = parse_fmt(a + 9)) < 0)
        return 1;
    } else if (strncmp(a, "--segment-size=", 15) == 0) {
      seg_words = (size_t)strtoul(a + 15, NULL, 0);
    } else if (strcmp(a, "--segment-size") == 0 && i + 1 < argc) {
      seg_words = (size_t)strtoul(argv[++i], NULL, 0);
    } else if (a[0] == '-') {
      fprintf(stderr, "capnp-eval: unknown option %s\n", a);
      return 1;
    } else {
      if (npos >= 8)
        return 1;
      pos_args[npos++] = a;
    }
  }

  if (npos < 1) {
    fprintf(stderr, "usage: capnp-eval [eval|convert|decode|encode] ...\n");
    return 1;
  }
  if (flag_quiet && strcmp(pos_args[0], "convert") != 0 &&
      strcmp(pos_args[0], "decode") != 0) {
    fprintf(stderr, "capnp-eval: unknown option --quiet\n");
    return 1;
  }

  /* Subcommand `convert <from>:<to> [<schema> <type>]` */
  if (strcmp(pos_args[0], "convert") == 0) {
    const char *spec, *colon;
    char from_s[32];
    int from_fmt, to_fmt;
    capnp_dyn_t *dyn = NULL;
    const char *type_name = NULL;
    int rc;
    if (npos != 2 && npos != 4)
      return 1;
    spec = pos_args[1];
    colon = strchr(spec, ':');
    if (!colon || (size_t)(colon - spec) >= sizeof(from_s))
      return 1;
    memcpy(from_s, spec, (size_t)(colon - spec));
    from_s[colon - spec] = 0;
    from_fmt = parse_fmt(from_s);
    to_fmt = parse_fmt(colon + 1);
    if (from_fmt < 0 || to_fmt < 0)
      return 1;
    if ((from_fmt == FMT_TEXT || from_fmt == FMT_JSON || to_fmt == FMT_TEXT ||
         to_fmt == FMT_JSON) &&
        npos < 4)
      return 1;
    if (npos == 4) {
      if (compile_schema(pos_args[2], import_dirs, nimports, &dyn))
        return 1;
      type_name = pos_args[3];
      if (!type_in_scope(&dyn, pos_args[2], import_dirs, nimports, type_name,
                         from_fmt == FMT_JSON || to_fmt == FMT_JSON)) {
        capnp_dyn_free(dyn);
        return 1;
      }
    }
    rc = run_convert(dyn, type_name, from_fmt, to_fmt, pretty, seg_words,
                     flag_quiet);
    capnp_dyn_free(dyn);
    return rc ? rc : type_blank_hit;
  }

  /* Subcommand `decode <schema> <type>` */
  if (strcmp(pos_args[0], "decode") == 0) {
    capnp_dyn_t *dyn = NULL;
    int from_fmt = flag_flat ? (flag_packed ? FMT_FLAT_PACKED : FMT_FLAT)
                             : (flag_packed ? FMT_PACKED : FMT_BINARY);
    int rc;
    if (npos != 3)
      return 1;
    subcommand = pos_args[0];
    if (compile_schema(pos_args[1], import_dirs, nimports, &dyn))
      return 1;
    if (!type_in_scope(&dyn, pos_args[1], import_dirs, nimports, pos_args[2],
                       0)) {
      capnp_dyn_free(dyn);
      return 1;
    }
    rc = run_convert(dyn, pos_args[2], from_fmt, FMT_TEXT, pretty, seg_words,
                     flag_quiet);
    capnp_dyn_free(dyn);
    return rc ? rc : type_blank_hit;
  }

  /* Subcommand `encode <schema> <type>` */
  if (strcmp(pos_args[0], "encode") == 0) {
    capnp_dyn_t *dyn = NULL;
    int to_fmt = flag_flat ? (flag_packed ? FMT_FLAT_PACKED : FMT_FLAT)
                           : (flag_packed ? FMT_PACKED : FMT_BINARY);
    int rc;
    if (npos != 3)
      return 1;
    subcommand = pos_args[0];
    if (compile_schema(pos_args[1], import_dirs, nimports, &dyn))
      return 1;
    if (!type_in_scope(&dyn, pos_args[1], import_dirs, nimports, pos_args[2],
                       0)) {
      capnp_dyn_free(dyn);
      return 1;
    }
    rc = run_convert(dyn, pos_args[2], FMT_TEXT, to_fmt, pretty, seg_words,
                     0);
    capnp_dyn_free(dyn);
    return rc ? rc : type_blank_hit;
  }

  /* Default or `eval`: `capnp-eval [eval] <schema> <name>` */
  {
    const char *schema_path;
    const char *expr;
    capnp_dyn_t *dyn = NULL;
    int blank_hit;
    if (strcmp(pos_args[0], "eval") == 0) {
      if (npos != 3)
        return 1;
      schema_path = pos_args[1];
      expr = pos_args[2];
    } else {
      if (npos != 2)
        return 1;
      schema_path = pos_args[0];
      expr = pos_args[1];
    }
    if (flag_flat)
      eval_fmt = flag_packed ? FMT_FLAT_PACKED : FMT_FLAT;
    else if (flag_packed)
      eval_fmt = FMT_PACKED;
    else if (flag_binary)
      eval_fmt = FMT_BINARY;

    if (compile_schema(schema_path, import_dirs, nimports, &dyn))
      return 1;
    if (!name_in_scope(dyn, schema_path, expr, 0) ||
        prepare_eval_aliases(schema_path, import_dirs, nimports, &dyn)) {
      capnp_dyn_free(dyn);
      return 1;
    }
    blank_hit = report_blanked(dyn, expr, eval_fmt == FMT_JSON);
    if (eval_fmt == FMT_TEXT || eval_fmt == FMT_JSON) {
      char *text = NULL;
      size_t text_len = 0;
      if (capnp_dyn_eval_ex(dyn, expr, eval_fmt == FMT_JSON, pretty, &text,
                            &text_len) != CAPNP_OK) {
        report_eval_failure(dyn, expr);
        capnp_dyn_free(dyn);
        return 1;
      }
      fwrite(text, 1, text_len, stdout);
      fputc('\n', stdout);
      free(text);
      capnp_dyn_free(dyn);
      return blank_hit;
    } else {
      uint8_t *msg_bytes = NULL;
      size_t mlen = 0;
      capnp_message_t m = {0};
      int rc;
      if (capnp_dyn_eval_struct(dyn, expr, &msg_bytes, &mlen) != CAPNP_OK) {
        report_eval_failure(dyn, expr);
        capnp_dyn_free(dyn);
        return 1;
      }
      if (capnp_message_from_flat(&m, msg_bytes, mlen) != CAPNP_OK) {
        free(msg_bytes);
        capnp_dyn_free(dyn);
        return 1;
      }
      free(msg_bytes);
      rc = write_converted_message(dyn, NULL, &m, eval_fmt, pretty, seg_words);
      capnp_message_free(&m);
      capnp_dyn_free(dyn);
      return rc || blank_hit ? 1 : 0;
    }
  }
}
