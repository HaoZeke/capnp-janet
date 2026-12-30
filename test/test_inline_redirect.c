/* The redirects from the exported readers to the inline bodies are
 * function-like macros. A call compiles the inline body. The bare name,
 * taken as a pointer or called in parentheses, is the exported symbol and
 * has the same address in every translation unit, as in C. A member that
 * shares the name, declared before the header, still compiles. */
struct names {
  int capnp_list_get_u8;
};

#include "inline_redirect.h"

#include <stdio.h>
#include <string.h>

static const char *const redirect_names[] = {
#define INLINE_REDIRECT_NAME(name) #name,
    INLINE_REDIRECTED(INLINE_REDIRECT_NAME)
#undef INLINE_REDIRECT_NAME
};

int main(void) {
  static const uint8_t frame[] = {
      0, 0, 0, 0, 2, 0, 0, 0, /* segment table: 1 segment of 2 words */
      1, 0, 0, 0, 26, 0, 0, 0, /* list pointer: offset 0, u8, 3 elements */
      7, 8, 9, 0, 0, 0, 0, 0,
  };
  static const any_fn here[] = {INLINE_REDIRECTED(INLINE_REDIRECT_ADDRESS)};
  const any_fn *peer;
  size_t count = 0;
  size_t i;
  capnp_message_t msg;
  capnp_ptr_t list;
  struct names n;
  int fails = 0;
  capnp_message_init(&msg);
  memset(&n, 0, sizeof n);
  n.capnp_list_get_u8 = 1;
  if (capnp_message_view_flat(&msg, frame, sizeof frame) != CAPNP_OK ||
      capnp_root(&msg, &list) != CAPNP_OK) {
    fprintf(stderr, "frame did not parse\n");
    return 1;
  }
  peer = inline_redirect_peer(&count);
  if (count != sizeof here / sizeof here[0]) {
    fprintf(stderr, "tables differ in length\n");
    return 1;
  }
  for (i = 0; i < count; i++) {
    if (here[i] != peer[i]) {
      fprintf(stderr, "%s: address differs between units\n",
              redirect_names[i]);
      fails++;
    }
  }
  if (capnp_list_get_u8(&list, 2, 0) != 9 ||
      (capnp_list_get_u8)(&list, 2, 0) != 9 || n.capnp_list_get_u8 != 1) {
    fprintf(stderr, "reader results differ\n");
    fails++;
  }
  capnp_message_free(&msg);
  if (fails)
    return 1;
  puts("ok inline redirects");
  return 0;
}
