/* SPDX-License-Identifier: MIT */
/*
 * capnp_list_get_struct, capnp_list_getp and capnp_struct_list_view_open
 * called with the output in the same storage as the input list handle.
 * Each result must equal the one the same call gives into separate
 * storage.
 */
#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_view.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                     \
      fprintf(stderr, __VA_ARGS__);                                            \
      fputc('\n', stderr);                                                     \
      g_fail++;                                                                \
    }                                                                          \
  } while (0)

static int same_ptr(const capnp_ptr_t *a, const capnp_ptr_t *b) {
  return a->msg == b->msg && a->seg == b->seg && a->word == b->word &&
         a->kind == b->kind && a->dwords == b->dwords &&
         a->pwords == b->pwords && a->esize == b->esize &&
         a->count == b->count && a->step_words == b->step_words &&
         a->body_byte == b->body_byte && a->data_bits == b->data_bits &&
         a->depth_left == b->depth_left;
}

static int same_view(const capnp_struct_list_view_t *a,
                     const capnp_struct_list_view_t *b) {
  return same_ptr(&a->list, &b->list) && a->data == b->data &&
         a->seg_words == b->seg_words && a->ready == b->ready &&
         a->elem0 == b->elem0 && a->stride == b->stride &&
         a->count == b->count && a->data_bits == b->data_bits &&
         a->bit_list == b->bit_list;
}

/* Root: 0 List(S) of 3, S = 2 data words and 1 Text. 1 List(UInt16) of 5.
 * 2 List(Bool) of 13. 3 List(Void) of 4. 4 List(Text) of 3. 5 List(S) of
 * 3 with 0 data words and 1 pointer. 6 List(UInt64) of 2. */
#define NLISTS 7
static const char *const k_names[NLISTS] = {"composite", "u16", "bit", "void",
                                            "ptr", "ptronly", "u64"};

static void build(capnp_builder_t *b) {
  capnp_bptr_t root, body, first, e;
  uint16_t u16s[5] = {0xB000u, 0xB001u, 0xB002u, 0xB003u, 0xB004u};
  uint64_t u64s[2] = {0xD000000000000001ull, 0xD000000000000002ull};
  uint8_t bools[13];
  const char *texts[3] = {"alpha", "", "gamma"};
  char tbuf[8];
  uint32_t i;
  if (capnp_builder_root(b, &root) ||
      capnp_builder_struct(&root, 0, NLISTS, &body))
    abort();
  if (capnp_builder_set_list_struct(&body, 0, 0, 3, 2, 1, &first))
    abort();
  for (i = 0; i < 3; i++) {
    e = capnp_bptr_add(first, (size_t)i * 3u);
    capnp_builder_set_u64(&e, 0, 0x0102030405060708ull * (i + 1u));
    snprintf(tbuf, sizeof tbuf, "t%u", i);
    capnp_builder_set_text(&e, 2, 0, tbuf, strlen(tbuf));
  }
  for (i = 0; i < 13; i++)
    bools[i] = (uint8_t)(i % 3 == 0);
  if (capnp_builder_set_list_u16(&body, 0, 1, u16s, 5) ||
      capnp_builder_set_list_bool(&body, 0, 2, bools, 13) ||
      capnp_builder_set_list_void(&body, 0, 3, 4) ||
      capnp_builder_set_list_text(&body, 0, 4, texts, 3) ||
      capnp_builder_set_list_struct(&body, 0, 5, 3, 0, 1, &first))
    abort();
  for (i = 0; i < 3; i++) {
    e = capnp_bptr_add(first, i);
    snprintf(tbuf, sizeof tbuf, "p%u", i);
    capnp_builder_set_text(&e, 0, 0, tbuf, strlen(tbuf));
  }
  if (capnp_builder_set_list_u64(&body, 0, 6, u64s, 2))
    abort();
}

typedef int (*get_fn)(const capnp_ptr_t *, uint32_t, capnp_ptr_t *);

/* Without parentheses after the name the header macros do not expand, so
 * the exported symbols are taken. */
static const struct {
  const char *name;
  get_fn fn;
} k_getters[] = {
    {"get_struct", capnp_list_get_struct},
    {"get_struct_inline", capnp_list_get_struct_inline},
    {"getp", capnp_list_getp},
    {"getp_inline", capnp_list_getp_inline},
};
#define NGETTERS (sizeof(k_getters) / sizeof(k_getters[0]))

static void check_get(const char *name, const char *how, get_fn fn,
                      const capnp_ptr_t *l) {
  capnp_ptr_t sep, alias;
  int sep_rc, alias_rc;
  uint32_t i;

  for (i = 0; i <= l->count; i++) {
    memset(&sep, 0, sizeof sep);
    sep_rc = fn(l, i, &sep);
    alias = *l;
    alias_rc = fn(&alias, i, &alias);
    CHECK(sep_rc == alias_rc, "%s %s[%u] rc %d, aliased %d", name, how, i,
          sep_rc, alias_rc);
    if (sep_rc != 0 || alias_rc != 0)
      continue;
    CHECK(same_ptr(&sep, &alias),
          "%s %s[%u] aliased handle differs (dwords %u/%u pwords %u/%u)", name,
          how, i, sep.dwords, alias.dwords, sep.pwords, alias.pwords);
    if (sep.kind == CAPNP_PK_STRUCT)
      CHECK(capnp_get_u16(&alias, 0, 0x5A5A) ==
                capnp_get_u16(&sep, 0, 0x5A5A),
            "%s %s[%u] aliased field 0 differs", name, how, i);
  }
}

static void check_list(const char *name, const capnp_ptr_t *l) {
  capnp_struct_list_view_t sep_v, alias_v;
  int sep_rc, alias_rc;
  size_t g;

  for (g = 0; g < NGETTERS; g++)
    check_get(name, k_getters[g].name, k_getters[g].fn, l);

  sep_rc = capnp_struct_list_view_open(l, &sep_v);
  memset(&alias_v, 0, sizeof alias_v);
  alias_v.list = *l;
  alias_rc = capnp_struct_list_view_open(&alias_v.list, &alias_v);
  CHECK(sep_rc == alias_rc, "%s view_open rc %d, aliased %d", name, sep_rc,
        alias_rc);
  if (sep_rc == 0 && alias_rc == 0)
    CHECK(same_view(&sep_v, &alias_v), "%s view_open aliased view differs",
          name);
}

int main(void) {
  capnp_builder_t b;
  capnp_message_t m;
  capnp_ptr_t root, l;
  uint8_t *bytes;
  size_t len;
  uint16_t i;
  int seen = 0;

  capnp_builder_init(&b);
  build(&b);
  if (capnp_builder_serialize(&b, &bytes, &len))
    abort();
  capnp_builder_free(&b);
  capnp_message_init(&m);
  if (capnp_message_from_flat(&m, bytes, len) || capnp_root(&m, &root))
    abort();
  for (i = 0; i < NLISTS; i++) {
    if (capnp_getp(&root, i, &l) || l.kind != CAPNP_PK_LIST) {
      CHECK(0, "%s: no list at pointer %u", k_names[i], i);
      continue;
    }
    check_list(k_names[i], &l);
    /* A composite handle without the span-check record takes the
     * segment walk in the exported getters. */
    if (l.esize == CAPNP_SZ_COMPOSITE) {
      char unchecked[32];
      snprintf(unchecked, sizeof unchecked, "%s-unchecked", k_names[i]);
      l.body_byte = 0;
      check_list(unchecked, &l);
    }
    seen++;
  }
  CHECK(seen == NLISTS, "read %d of %d lists", seen, NLISTS);
  capnp_message_free(&m);
  free(bytes);
  if (g_fail) {
    fprintf(stderr, "%d failure(s)\n", g_fail);
    return 1;
  }
  printf("ok %d lists\n", seen);
  return 0;
}
