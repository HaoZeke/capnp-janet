# GC regression hooks. The parent installs a capnp.so without them.
capnp_test_hooks_so = shared_module(
  'capnp_test_hooks',
  capnp_janet_mod_src,
  dependencies: [capnp_janet_dep, janet_dep],
  name_prefix: '',
  c_args: ['-DCAPNP_JANET_TEST_HOOKS'],
  install: false,
)

janet_hook_so = custom_target(
  'capnp-test-hooks-module',
  input: capnp_test_hooks_so,
  output: 'capnp.so',
  command: [find_program('cp'), '@INPUT@', '@OUTPUT@'],
  build_by_default: true,
)

janet_hook_module = [janet_hook_so]
janet_hook_path = janet_hook_so.full_path()
