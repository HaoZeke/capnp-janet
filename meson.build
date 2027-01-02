project(
  'capnp-janet',
  'c',
  version: files('VERSION.txt'),
  license: 'MIT',
  meson_version: '>=1.2',
  default_options: [
    'c_std=c11',
    'warning_level=2',
    'werror=false',
  ],
)

inc = include_directories('include')

cc = meson.get_compiler('c')

# glibc 2.33 added mallinfo2. The pixi sysroot is older, and mallinfo
# still reports the bytes the reparse check compares.
robust_c_args = []
if cc.compiles(
  '#include <malloc.h>\nint main(void){struct mallinfo2 i=mallinfo2();return (int)i.uordblks;}',
  name: 'mallinfo2',
)
  robust_c_args += ['-DCAPNP_HAS_MALLINFO2']
elif cc.compiles(
  '#include <malloc.h>\nint main(void){struct mallinfo i=mallinfo();return (int)i.uordblks;}',
  name: 'mallinfo',
)
  robust_c_args += ['-DCAPNP_HAS_MALLINFO']
else
  message('robust heap check: no mallinfo2 or mallinfo; that check is skipped')
endif

# dlsym lives in libdl on glibc before 2.34 and in libc after that.
libdl = cc.find_library('dl', required: false)
threads = dependency('threads')

lib_sources = files(
  'src/capnp_message.c',
  'src/capnp_builder.c',
  'src/capnp_packed.c',
  'src/capnp_canonical.c',
  'src/capnp_rpc.c',
  'src/capnp_transport.c',
  'src/capnp_dyn.c',
  'src/capnp_elem.c',
  'src/capnp_view.c',
)

# MSVC writes an import library only when something is dllexport, so a
# shared build without this produces no capnp_janet.lib and a consumer
# cannot link. CAPNP_JANET_BUILDING marks the library objects;
# CAPNP_JANET_STATIC keeps the headers from saying dllimport when the
# archive is static.
capnp_janet_consumer_args = []
if get_option('default_library') == 'static'
  capnp_janet_consumer_args += '-DCAPNP_JANET_STATIC'
endif

capnp_janet_lib = library(
  'capnp_janet',
  lib_sources,
  include_directories: inc,
  dependencies: threads,
  c_args: capnp_janet_consumer_args + ['-DCAPNP_JANET_BUILDING'],
  install: true,
)

# Pure C Cap'n runtime. pkg-config / subproject consumers use this.
capnp_janet_dep = declare_dependency(
  link_with: capnp_janet_lib,
  include_directories: inc,
  compile_args: capnp_janet_consumer_args,
)

# Janet CFUN TU for hosts that embed their own Janet amalgamation.
capnp_janet_mod_src = files('src/janet_mod.c')

meson.override_dependency('capnp-janet', capnp_janet_dep)

install_headers(
  'include/capnp-janet/capnp_kinds.h',
  'include/capnp-janet/capnp_pointer.h',
  'include/capnp-janet/capnp_message.h',
  'include/capnp-janet/capnp_builder.h',
  'include/capnp-janet/capnp_packed.h',
  'include/capnp-janet/capnp_canonical.h',
  'include/capnp-janet/capnp_copy.h',
  'include/capnp-janet/capnp_janet.h',
  'include/capnp-janet/capnp_rpc.h',
  'include/capnp-janet/capnp_transport.h',
  'include/capnp-janet/capnp_dyn.h',
  'include/capnp-janet/capnp_view.h',
  subdir: 'capnp-janet',
)

capnpc_janet = executable(
  'capnpc-janet',
  'app/capnpc_janet.c',
  dependencies: capnp_janet_dep,
  install: true,
)

dump_request = executable(
  'dump-request',
  'app/dump_request.c',
)

# capnp-eval links the library objects so it can reach the hidden entry
# points in src/capnp_internal.h, which the shared library does not export.
capnp_eval = executable(
  'capnp-eval',
  'app/capnp_eval.c',
  'app/kj_stream.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, include_directories('src')],
  c_args: capnp_janet_consumer_args,
  dependencies: threads,
  install: true,
)

# Tests that load capnp.so depend on it, so `meson test` builds the
# module and they never skip for want of it.
janet_dep = dependency('janet', required: get_option('janet'))
janet_module = []
janet_hook_module = []
janet_hook_path = ''
if janet_dep.found()
  janet_module = [shared_module(
    'capnp',
    capnp_janet_mod_src,
    dependencies: [capnp_janet_dep, janet_dep],
    name_prefix: '',
    install: true,
    install_dir: get_option('libdir') / 'janet',
  )]
  # Separate file: Janet imports capnp.so by name, and the installed
  # module must not contain the test cfuns.
  subdir('test/hooks')
  test_rpc_restore_gc = executable(
    'test_rpc_restore_gc',
    ['test/test_rpc_restore_gc.c', capnp_janet_mod_src],
    dependencies: [capnp_janet_dep, janet_dep],
  )
  test(
    'rpc_restore_gc',
    test_rpc_restore_gc,
    args: [meson.project_source_root() / 'test/fixtures/rpc-bootstrap-named.bin'],
  )
endif

test_inc = include_directories('test')

test_wire = executable(
  'test_wire',
  'test/test_wire.c',
  dependencies: capnp_janet_dep,
)
test('wire', test_wire)

test_robust = executable(
  'test_robust',
  'test/test_robust.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
  c_args: robust_c_args,
)
test('robust', test_robust)

test_size32 = executable(
  'test_size32',
  'test/test_size32.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, test_inc, include_directories('src')],
  dependencies: [threads],
)
test('size32', test_size32, timeout: 120)

test_flat_root = executable(
  'test_flat_root',
  'test/test_flat_root.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
  c_args: robust_c_args,
)
test(
  'flat_root',
  test_flat_root,
  args: [meson.project_source_root() / 'test/fixtures/flat-root/request.bin'],
)

test_doc_bounds = executable(
  'test_doc_bounds',
  'test/test_doc_bounds.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
  c_args: robust_c_args,
)
test(
  'doc_bounds',
  test_doc_bounds,
  args: [meson.project_source_root() / 'test/fixtures/doc-bounds/node-request.bin'],
)

# Linked from the objects because the test replaces malloc.
test_segment_table = executable(
  'test_segment_table',
  'test/test_segment_table.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, test_inc],
  c_args: robust_c_args,
  dependencies: [threads, libdl],
)
test('segment_table', test_segment_table)

test_orphan = executable(
  'test_orphan',
  'test/test_orphan.c',
  dependencies: capnp_janet_dep,
)
test('orphan', test_orphan)

test_clear_zero = executable(
  'test_clear_zero',
  'test/test_clear_zero.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, test_inc],
  dependencies: [threads],
)
test('clear_zero', test_clear_zero)

test_list_text = executable(
  'test_list_text',
  'test/test_list_text.c',
  dependencies: capnp_janet_dep,
)
test('list_text', test_list_text)

# Cap'n C++ / pycapnp sample parity (AddressBook + calculator Expression trees).
test_addressbook = executable(
  'test_addressbook',
  'test/test_addressbook.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test(
  'addressbook',
  test_addressbook,
  workdir: meson.project_source_root(),
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
)

test_calculator = executable(
  'test_calculator',
  'test/test_calculator.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test(
  'calculator',
  test_calculator,
  workdir: meson.project_source_root(),
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
)

test_packed = executable(
  'test_packed',
  'test/test_packed.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test(
  'packed',
  test_packed,
  workdir: meson.project_source_root(),
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
)

test_lists = executable(
  'test_lists',
  'test/test_lists.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test('lists', test_lists)

test_frame_checksum = executable(
  'test_frame_checksum',
  'test/test_frame_checksum.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test('frame_checksum', test_frame_checksum)

test_list_evolution = executable(
  'test_list_evolution',
  'test/test_list_evolution.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test('list_evolution', test_list_evolution)

test_builder_edit = executable(
  'test_builder_edit',
  'test/test_builder_edit.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test('builder_edit', test_builder_edit)

# Linked from the objects so the test can fail the allocator calls.
test_builder_edit_fail = executable(
  'test_builder_edit_fail',
  'test/test_builder_edit_fail.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, test_inc],
  dependencies: [threads],
  link_args: [
    '-Wl,--wrap=calloc',
    '-Wl,--wrap=malloc',
    '-Wl,--wrap=realloc',
  ],
)
test('builder_edit_fail', test_builder_edit_fail)

test_multiseg = executable(
  'test_multiseg',
  'test/test_multiseg.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test('multiseg', test_multiseg)


test_canonical = executable(
  'test_canonical',
  'test/test_canonical.c',
  include_directories: test_inc,
  dependencies: [capnp_janet_dep, threads],
)
test(
  'canonical',
  test_canonical,
  workdir: meson.project_source_root(),
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
)

test_list_depth = executable(
  'test_list_depth',
  'test/test_list_depth.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, test_inc, include_directories('src')],
  dependencies: [threads, libdl],
)
test('list_depth', test_list_depth)

# Builds its own capnp_dyn.c with the copy count compiled in.
test_encode_linear = executable(
  'test_encode_linear',
  'test/test_encode_linear.c',
  'src/capnp_dyn.c',
  objects: capnp_janet_lib.extract_objects(
    'src/capnp_message.c',
    'src/capnp_builder.c',
    'src/capnp_packed.c',
    'src/capnp_canonical.c',
    'src/capnp_rpc.c',
    'src/capnp_transport.c',
    'src/capnp_elem.c',
    'src/capnp_view.c',
  ),
  c_args: capnp_janet_consumer_args + [
    '-DCAPNP_JANET_BUILDING',
    '-DCAPNP_DYN_COUNT_COPIES',
  ],
  include_directories: [inc, test_inc, include_directories('src')],
  dependencies: [threads, libdl],
)

# Linked from the objects so the poisoned-message case can reach the
# hidden capnp_poison_msg and capnp_poison_read.
test_list_access_diff = executable(
  'test_list_access_diff',
  'test/test_list_access_diff.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, include_directories('src')],
  c_args: capnp_janet_consumer_args,
  dependencies: [threads],
)
test(
  'list_access_diff',
  test_list_access_diff,
  args: [meson.project_source_root() / 'test/fixtures/list-access-diff/expected.txt'],
)

# Linked from the objects so the test can reach the poisoned message.
test_struct_list_view = executable(
  'test_struct_list_view',
  'test/test_struct_list_view.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, test_inc, include_directories('src')],
  dependencies: [threads, libdl],
)
test('struct_list_view', test_struct_list_view)

test_handle_alias = executable(
  'test_handle_alias',
  'test/test_handle_alias.c',
  dependencies: capnp_janet_dep,
)
test('handle_alias', test_handle_alias)

# Documented programs. They exercise the public headers and exit non-zero
# when a read-back disagrees with the value just written, or when the
# segment sizes disagree with the usage guide.
example_hello = executable(
  'hello',
  'examples/hello.c',
  dependencies: capnp_janet_dep,
)
test('example_hello', example_hello)

example_wire_tour = executable(
  'wire_tour',
  'examples/wire_tour.c',
  dependencies: capnp_janet_dep,
)
test('example_wire_tour', example_wire_tour)

example_dyn_note = executable(
  'dyn_note',
  'examples/dyn_note.c',
  dependencies: capnp_janet_dep,
)

python3 = find_program('python3', required: false)
if python3.found()
  test(
    'doc_api',
    python3,
    args: [
      meson.project_source_root() / 'scripts/check_doc_api.py',
      example_hello,
      example_wire_tour,
    ],
    depends: [example_hello, example_wire_tour],
    workdir: meson.project_source_root(),
  )
endif

# The library sources build under Clang with no warning, whichever
# compiler this build uses.
clang = find_program('clang', required: false)
if clang.found() and host_machine.system() != 'windows'
  test(
    'clang_warnings',
    clang,
    args: [
      '-fsyntax-only', '-std=c11', '-Wall', '-Wextra', '-Werror',
      '-D_FILE_OFFSET_BITS=64', '-DCAPNP_JANET_BUILDING',
      '-I' + (meson.project_source_root() / 'include'),
      lib_sources,
    ],
  )
endif

# capnpc-janet smoke (needs bash and the system `capnp` CLI; the script
# skips itself without capnp). Optional: a musl host has no bash, and a
# consumer pulling this in as a subproject should not be told to install
# one to build the library.
bash = find_program('bash', required: false)
test_conform = executable(
  'test_conform',
  'test/test_conform.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)

dyn_deps = [capnp_janet_dep]
if libdl.found()
  dyn_deps += [libdl]
endif

test_dyn = executable(
  'test_dyn',
  'test/test_dyn.c',
  include_directories: test_inc,
  dependencies: dyn_deps,
)
test_verify_161 = executable(
  'test_verify_161',
  'test/test_verify_161.c',
  include_directories: test_inc,
  dependencies: dyn_deps,
)
test(
  'verify_161',
  test_verify_161,
  args: [meson.project_source_root() / 'test/fixtures/verify161'],
)

test_flat_encode_chain = executable(
  'test_flat_encode_chain',
  'test/test_flat_encode_chain.c',
  include_directories: test_inc,
  dependencies: dyn_deps,
)
test(
  'flat_encode_chain',
  bash,
  args: [
    meson.project_source_root() / 'test/test_flat_encode_chain.sh',
    test_flat_encode_chain.full_path(),
  ],
  depends: [test_flat_encode_chain],
  timeout: 180,
)

test_flat_names = executable(
  'test_flat_names',
  'test/test_flat_names.c',
  include_directories: test_inc,
  dependencies: dyn_deps,
)
test(
  'flat_names',
  bash,
  args: [
    meson.project_source_root() / 'test/test_flat_names.sh',
    test_flat_names.full_path(),
  ],
  depends: [test_flat_names],
  timeout: 180,
)

# Linked from the objects so the test can count capnp_list_get_struct
# and calloc.
test_schema_parity = executable(
  'test_schema_parity',
  'test/test_schema_parity.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, test_inc],
  dependencies: [threads],
  link_args: ['-Wl,--wrap=capnp_list_get_struct', '-Wl,--wrap=calloc'],
)
test(
  'schema_parity',
  test_schema_parity,
  args: [meson.project_source_root() / 'test/fixtures/schema-parity'],
  timeout: 120,
)
test_schema_race = executable(
  'test_schema_race',
  'test/test_schema_race.c',
  include_directories: test_inc,
  dependencies: [capnp_janet_dep, threads],
)
test(
  'schema_race',
  test_schema_race,
  args: [meson.project_source_root() / 'test/fixtures/schema-parity'],
)

test_load_161 = executable(
  'test_load_161',
  'test/test_load_161.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test(
  'load_161',
  test_load_161,
  args: [
    meson.project_source_root() / 'test/fixtures',
    meson.project_source_root() / 'test/fixtures/load-161.tsv',
    meson.project_source_root() / 'test/fixtures/load-161-gaps.tsv',
  ],
  timeout: 300,
)

peak_preload = shared_library(
  'peak_preload',
  'test/peak_preload.c',
  name_prefix: '',
  dependencies: libdl,
)
test_schema_group_write = executable(
  'test_schema_group_write',
  'test/test_schema_group_write.c',
  objects: capnp_janet_lib.extract_all_objects(recursive: true),
  include_directories: [inc, test_inc, include_directories('src')],
  c_args: robust_c_args,
  dependencies: [threads, libdl],
)
test(
  'schema_group_write',
  test_schema_group_write,
  args: [meson.project_source_root() / 'test/fixtures/schema-parity'],
  depends: peak_preload,
  env: {'CAPNP_PEAK_SO': peak_preload.full_path()},
)

if bash.found()
  test(
    'list_depth_oracle',
    bash,
    args: [meson.project_source_root() / 'scripts/check-list-depth-oracle.sh'],
    workdir: meson.project_source_root(),
  )
  test(
    'example_dyn_note',
    bash,
    args: [meson.project_source_root() / 'examples/run_dyn_note.sh'],
    depends: [example_dyn_note],
    workdir: meson.project_source_root(),
    env: {'CAPNP_JANET_BUILD': meson.project_build_root()},
  )
  test(
    'codegen',
    bash,
    args: [meson.project_source_root() / 'test/test_codegen.sh'],
    depends: [capnpc_janet] + janet_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'codegen_stream',
    bash,
    args: [meson.project_source_root() / 'test/test_codegen_stream.sh'],
    depends: [capnpc_janet],
    workdir: meson.project_source_root(),
    env: {'CAPNP_JANET_BUILD': meson.project_build_root()},
  )
  test(
    'list_bytes',
    bash,
    args: [meson.project_source_root() / 'test/test_list_bytes.sh'],
    depends: janet_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'bytes_view',
    bash,
    args: [meson.project_source_root() / 'test/test_bytes_view.sh'],
    depends: janet_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'list_field',
    bash,
    args: [meson.project_source_root() / 'test/test_list_field.sh'],
    depends: janet_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
    timeout: 300,
  )
  test(
    'native_load',
    bash,
    args: [meson.project_source_root() / 'test/test_native_load.sh'],
    depends: janet_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
    timeout: 400,
  )
  test(
    'float_nan',
    bash,
    args: [meson.project_source_root() / 'test/test_float_nan.sh'],
    depends: [capnpc_janet] + janet_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'ptr_index',
    bash,
    args: [meson.project_source_root() / 'test/test_ptr_index.sh'],
    depends: janet_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'differential',
    bash,
    args: [meson.project_source_root() / 'test/test_differential.sh'],
    depends: [test_conform],
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'dyn',
    bash,
    args: [meson.project_source_root() / 'test/test_dyn.sh'],
    depends: [test_dyn],
    workdir: meson.project_source_root(),
    timeout: 300,
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'eval',
    bash,
    args: [meson.project_source_root() / 'test/test_eval.sh'],
    depends: [capnp_eval],
    workdir: meson.project_source_root(),
    timeout: 90,
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'convert_parity',
    bash,
    args: [meson.project_source_root() / 'test/test_convert_parity.sh'],
    depends: [capnp_eval],
    workdir: meson.project_source_root(),
    # 24 s and 56 s alone on debug pixi builds on 2 machines.
    # 180 s covers a parallel CI run.
    timeout: 180,
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  read_guard_deps = [capnp_eval, capnpc_janet, dump_request]
  if host_machine.system() == 'linux'
    read_guard_deps += shared_module(
      'read_guard_shim',
      'test/read_guard_shim.c',
      dependencies: libdl,
      override_options: ['b_sanitize=none'],
    )
  endif
  test(
    'read_guard',
    bash,
    args: [meson.project_source_root() / 'test/test_read_guard.sh'],
    depends: read_guard_deps,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'random_parity',
    bash,
    args: [meson.project_source_root() / 'test/test_random_parity.sh'],
    depends: [capnp_eval],
    workdir: meson.project_source_root(),
    # 5 s and 23 s alone on debug pixi builds on 2 machines.
    timeout: 120,
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'cli_161',
    bash,
    args: [meson.project_source_root() / 'test/test_cli_161.sh'],
    depends: [capnp_eval],
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'encode_linear',
    bash,
    args: [meson.project_source_root() / 'test/test_encode_linear.sh'],
    depends: [test_encode_linear],
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'eval_depth',
    bash,
    args: [meson.project_source_root() / 'test/test_eval_depth.sh'],
    depends: [capnp_eval],
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'bump_hooks',
    bash,
    args: [meson.project_source_root() / 'test/test_bump_hooks.sh'],
  )
else
  message('codegen smoke: skipped (no bash).')
endif

test_copy = executable(
  'test_copy',
  'test/test_copy.c',
  include_directories: test_inc,
  dependencies: capnp_janet_dep,
)
test(
  'copy',
  test_copy,
  workdir: meson.project_source_root(),
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
)

test_rpc_join = executable(
  'test_rpc_join',
  'test/test_rpc_join.c',
  dependencies: capnp_janet_dep,
  include_directories: test_inc,
)
test(
  'rpc_join',
  test_rpc_join,
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
)

test_rpc_client = executable(
  'test_rpc_client',
  'test/test_rpc_client.c',
  dependencies: capnp_janet_dep,
  include_directories: test_inc,
)
test('rpc_client', test_rpc_client)

test_rpc_cpp14 = executable(
  'test_rpc_cpp14',
  'test/test_rpc_cpp14.c',
  dependencies: capnp_janet_dep,
  include_directories: test_inc,
)
test(
  'rpc_cpp14',
  test_rpc_cpp14,
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
)

test_rpc_restorer = executable(
  'test_rpc_restorer',
  'test/test_rpc_restorer.c',
  dependencies: capnp_janet_dep,
  include_directories: test_inc,
)
test(
  'rpc_restorer',
  test_rpc_restorer,
  workdir: meson.project_source_root(),
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
)

# The traversal-limit frame is built here, not in test_rpc_restorer:
# copying it is 64MiB, and that peak is not part of the restorer binary.
test_rpc_traversal = executable(
  'test_rpc_traversal',
  'test/test_rpc_traversal.c',
  dependencies: capnp_janet_dep,
  include_directories: test_inc,
)
test(
  'rpc_traversal',
  test_rpc_traversal,
  workdir: meson.project_source_root(),
  env: {'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root()},
  timeout: 120,
)

test_rpc_flow = executable(
  'test_rpc_flow',
  'test/test_rpc_flow.c',
  dependencies: capnp_janet_dep,
  include_directories: test_inc,
  c_args: ['-D_POSIX_C_SOURCE=200809L'],
)
test('rpc_flow', test_rpc_flow)

test_transport = executable(
  'test_transport',
  'test/test_transport.c',
  dependencies: [capnp_janet_dep, threads],
  c_args: ['-D_POSIX_C_SOURCE=200809L'] + robust_c_args,
)
test('transport', test_transport)

test_abi_layout = executable(
  'test_abi_layout',
  'test/test_abi_layout.c',
  dependencies: capnp_janet_dep,
)
test('abi_layout', test_abi_layout)

test_inline_redirect = executable(
  'test_inline_redirect',
  ['test/test_inline_redirect.c', 'test/inline_redirect_peer.c'],
  dependencies: capnp_janet_dep,
)
test('inline_redirect', test_inline_redirect)

# --- live-peer RPC interop: this vat against capnp-C++ ---------------
#
# Byte equality against our own encoders says nothing about whether the
# reference implementation will talk to us, so this bootstraps a real
# EzRpcServer and calls it.
cpp_ok = add_languages('cpp', required: false, native: false)
if not cpp_ok
  warning('no C++ compiler found: every interop test against capnp-C++ is skipped; set CXX (CC=gcc CXX=g++) to run them.')
endif
capnp_rpc_dep = dependency('capnp-rpc', required: false)
capnp_tool = find_program('capnp', required: false)
capnpc_cpp = find_program('capnpc-c++', required: false)

if cpp_ok and capnp_rpc_dep.found() and capnp_tool.found() and capnpc_cpp.found() and bash.found()
  # `capnp compile` searches only /usr/include and /usr/local/include for
  # `/capnp/c++.capnp`, so a prefixed install must be named.
  capnp_include = capnp_rpc_dep.get_variable(
    pkgconfig: 'includedir',
    default_value: '/usr/include',
  )

  adder_cpp = custom_target(
    'adder-capnp-cpp',
    input: 'schema' / 'adder.capnp',
    output: ['adder.capnp.c++', 'adder.capnp.h'],
    command: [
      capnp_tool, 'compile',
      '--src-prefix=' + meson.current_source_dir() / 'schema',
      '-I' + capnp_include,
      '-o' + capnpc_cpp.full_path() + ':@OUTDIR@',
      '@INPUT@',
    ],
  )

  wide_cpp = custom_target(
    'wide-capnp-cpp',
    input: 'schema' / 'wide.capnp',
    output: ['wide.capnp.c++', 'wide.capnp.h'],
    command: [
      capnp_tool, 'compile',
      '--src-prefix=' + meson.current_source_dir() / 'schema',
      '-o' + capnpc_cpp.full_path() + ':@OUTDIR@',
      '@INPUT@',
    ],
  )

  wide_server = executable(
    'wide_server',
    'interop' / 'wide_server.c',
    dependencies: capnp_janet_dep,
    c_args: ['-D_POSIX_C_SOURCE=200809L'],
  )

  wide_client = executable(
    'wide_client',
    ['interop' / 'wide_client.c++', wide_cpp],
    dependencies: capnp_rpc_dep,
    override_options: ['cpp_std=c++17'],
  )

  test(
    'wide_result',
    bash,
    args: [meson.project_source_root() / 'test/test_wide.sh'],
    depends: [wide_server, wide_client],
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
    timeout: 60,
  )

  rpc_peer_client = executable(
    'rpc_peer_client',
    ['interop' / 'rpc_peer_client.c++', adder_cpp],
    dependencies: capnp_rpc_dep,
    override_options: ['cpp_std=c++17'],
  )

  rpc_peer_server = executable(
    'rpc_peer_server',
    ['interop' / 'rpc_peer_server.c++', adder_cpp],
    dependencies: capnp_rpc_dep,
    override_options: ['cpp_std=c++17'],
  )

  flow_peer = executable(
    'flow_peer',
    ['interop' / 'flow_peer.c++', adder_cpp],
    dependencies: capnp_rpc_dep,
    override_options: ['cpp_std=c++17'],
  )

  test(
    'rpc_flow_peer',
    bash,
    args: [
      meson.project_source_root() / 'test/test_rpc_flow_peer.sh',
      flow_peer.full_path(),
      test_rpc_flow.full_path(),
    ],
    depends: [flow_peer, test_rpc_flow],
    timeout: 120,
  )

  rpc_client_c = executable(
    'rpc_client_c',
    'interop' / 'rpc_client.c',
    dependencies: capnp_janet_dep,
    c_args: ['-D_POSIX_C_SOURCE=200809L'],
  )

  test(
    'rpc_interop_cpp',
    bash,
    args: [
      meson.current_source_dir() / 'interop' / 'run_rpc_interop.sh',
      rpc_peer_server.full_path(),
      rpc_client_c.full_path(),
    ],
    depends: [rpc_peer_server, rpc_client_c],
    timeout: 60,
  )
  test(
    'rpc_janet',
    bash,
    args: [meson.project_source_root() / 'test/test_rpc_janet.sh'],
    depends: [rpc_peer_server] + janet_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
  )
  test(
    'transport_peer',
    bash,
    args: [meson.project_source_root() / 'test/test_transport_peer.sh'],
    depends: [test_transport, rpc_peer_server, rpc_peer_client],
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
    },
    timeout: 60,
  )
  test(
    'rpc_janet_host',
    bash,
    args: [meson.project_source_root() / 'test/test_rpc_janet_host.sh'],
    depends: [rpc_peer_server, rpc_peer_client] + janet_module + janet_hook_module,
    workdir: meson.project_source_root(),
    env: {
      'CAPNP_JANET_NEED_MODULE': janet_dep.found() ? '1' : '',
      'CAPNP_JANET_BUILD': meson.project_build_root(),
      'CAPNP_JANET_MODULE': janet_hook_path,
    },
    timeout: 60,
  )
else
  warning('interop/rpc: skipped (needs a C++ toolchain, capnp-rpc, and the capnp tools).')
endif

if bash.found()
  test('clear_zero_i386', bash, args: [meson.project_source_root() / 'test/test_valgrind.sh', 'i386'], workdir: meson.project_source_root(), env: {'CAPNP_JANET_BUILD': meson.project_build_root()}, timeout: 120)
  valgrind_bins = [
    test_wire,
    test_robust,
    test_orphan,
    test_clear_zero,
    test_list_text,
    test_addressbook,
    test_calculator,
    test_packed,
    test_lists,
    test_list_evolution,
    test_builder_edit,
    test_builder_edit_fail,
    test_multiseg,
    test_canonical,
    test_list_depth,
    test_copy,
    test_rpc_join,
    test_rpc_client,
    test_rpc_cpp14,
    test_rpc_restorer,
    test_transport,
    test_abi_layout,
    test_struct_list_view,
  ]
  test(
    'valgrind_c',
    bash,
    args: [meson.project_source_root() / 'test/test_valgrind.sh'],
    depends: valgrind_bins,
    workdir: meson.project_source_root(),
    timeout: 600,
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
      'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root(),
    },
  )
  test(
    'valgrind_guard',
    bash,
    args: [meson.project_source_root() / 'test/test_valgrind_guard.sh'],
    depends: valgrind_bins,
    workdir: meson.project_source_root(),
    timeout: 600,
    env: {
      'CAPNP_JANET_BUILD': meson.project_build_root(),
      'CAPNP_JANET_SOURCE_ROOT': meson.project_source_root(),
    },
  )
  test(
    'abi_diff',
    bash,
    args: [meson.project_source_root() / 'scripts/abi-diff.sh'],
    workdir: meson.project_source_root(),
    timeout: 600,
  )
  capnp_cli = find_program('capnp', required: false)
  gen_cxx = find_program('g++', required: false)
  if capnp_cli.found() and gen_cxx.found()
    test(
      'rpc_restorer_frames',
      bash,
      args: [meson.project_source_root() / 'scripts/gen-rpc-restorer-frames.sh', '--check'],
      workdir: meson.project_source_root(),
      timeout: 120,
    )
    test(
      'load_161_oracle',
      bash,
      args: [meson.project_source_root() / 'scripts/gen-load-161.sh', '--check'],
      workdir: meson.project_source_root(),
      timeout: 300,
    )
  endif
endif

install_data(
  'janet/policy.janet',
  install_dir: get_option('datadir') / 'capnp-janet' / 'janet',
)

pkg = import('pkgconfig')
pkg.generate(
  capnp_janet_lib,
  name: 'capnp-janet',
  description: 'Native Cap\'n Proto runtime for Janet (and C embedders)',
  filebase: 'capnp-janet',
)
