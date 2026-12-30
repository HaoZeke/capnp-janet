#include "inline_redirect.h"

const any_fn *inline_redirect_peer(size_t *count) {
  static const any_fn table[] = {INLINE_REDIRECTED(INLINE_REDIRECT_ADDRESS)};
  *count = sizeof table / sizeof table[0];
  return table;
}
