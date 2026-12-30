#ifndef CAPNP_JANET_TEST_INLINE_REDIRECT_H
#define CAPNP_JANET_TEST_INLINE_REDIRECT_H

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>
#include <capnp-janet/capnp_view.h>

#include <stddef.h>

typedef void (*any_fn)(void);

/* Every exported reader or setter that the headers redirect to an inline
 * body for callers. */
#define INLINE_REDIRECTED(X)                                                \
  X(capnp_list_get_u8)                                                      \
  X(capnp_list_get_u16)                                                     \
  X(capnp_list_get_u32)                                                     \
  X(capnp_list_get_u64)                                                     \
  X(capnp_list_get_f32)                                                     \
  X(capnp_list_get_f64)                                                     \
  X(capnp_list_get_bool)                                                    \
  X(capnp_get_u8)                                                           \
  X(capnp_get_u16)                                                          \
  X(capnp_get_u32)                                                          \
  X(capnp_get_u64)                                                          \
  X(capnp_get_f32)                                                          \
  X(capnp_get_f64)                                                          \
  X(capnp_get_bool)                                                         \
  X(capnp_list_get_struct)                                                  \
  X(capnp_list_getp)                                                        \
  X(capnp_builder_set_u8)                                                   \
  X(capnp_builder_set_u16)                                                  \
  X(capnp_builder_set_u32)                                                  \
  X(capnp_builder_set_u64)                                                  \
  X(capnp_builder_set_f32)                                                  \
  X(capnp_builder_set_f64)                                                  \
  X(capnp_builder_set_bool)                                                 \
  X(capnp_struct_list_view_get_u8)                                          \
  X(capnp_struct_list_view_get_u16)                                         \
  X(capnp_struct_list_view_get_u32)                                         \
  X(capnp_struct_list_view_get_u64)                                         \
  X(capnp_struct_list_view_get_f32)                                         \
  X(capnp_struct_list_view_get_f64)                                         \
  X(capnp_struct_list_view_get_bool)

#define INLINE_REDIRECT_ADDRESS(name) (any_fn)name,

const any_fn *inline_redirect_peer(size_t *count);

#endif
