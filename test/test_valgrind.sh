#!/usr/bin/env bash
# Run the standalone C tests under valgrind. A zeroed capnp_message_t
# is part of the from_flat contract; an uninitialized ready field shows
# up here as a conditional on an undefined value.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
if [[ "${1:-}" == i386 ]]; then
  out="$BUILD/i386"; mkdir -p "$out"; cc=; objs=
  for c in ${I386_CC:-} gcc /usr/bin/gcc; do
    [[ -n "$c" ]] && "$c" -m32 -x c -o "$out/p" - >/dev/null 2>&1 <<'EOF' && cc=$c && break
int main(void){return 0;}
EOF
  done
  rm -f "$out/p"
  [[ -n "$cc" ]] || { echo "SKIP: no -m32 toolchain"; exit 77; }
  for s in capnp_message capnp_builder capnp_packed capnp_canonical capnp_rpc capnp_transport capnp_dyn capnp_elem capnp_view; do
    "$cc" -m32 -std=c11 -Wall -Wextra -I"$ROOT/include" -DCAPNP_JANET_BUILDING -c "$ROOT/src/$s.c" -o "$out/$s.o"
    objs="$objs $out/$s.o"
  done
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -I"$ROOT/include" -I"$ROOT/test" "$ROOT/test/test_clear_zero.c" $objs -o "$out/test_clear_zero"
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/test" "$ROOT/test/test_list_depth.c" $objs -o "$out/test_list_depth"
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/test" "$ROOT/test/test_list_access_diff.c" $objs -o "$out/test_list_access_diff"
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -I"$ROOT/include" -I"$ROOT/test" "$ROOT/test/test_inline_redirect.c" "$ROOT/test/inline_redirect_peer.c" $objs -o "$out/test_inline_redirect"
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/test" "$ROOT/test/test_struct_list_view.c" $objs -o "$out/test_struct_list_view"
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -I"$ROOT/include" -I"$ROOT/src" "$ROOT/test/test_abi_layout.c" $objs -o "$out/test_abi_layout"
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/test" "$ROOT/test/test_size32.c" $objs -o "$out/test_size32"
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -D_POSIX_C_SOURCE=200809L -I"$ROOT/include" "$ROOT/test/test_transport.c" $objs -o "$out/test_transport"
  "$cc" -m32 -std=c11 -Wall -Wextra -pthread -I"$ROOT/include" -I"$ROOT/src" "$ROOT/app/capnp_eval.c" "$ROOT/app/kj_stream.c" $objs -o "$out/capnp-eval"
  # With a random layout, about 1 in 3 runs has no gap for the 2 GiB
  # output of unpack-growth, so the case runs with randomization off
  # where the system allows it.
  norand=
  setarch -R true >/dev/null 2>&1 && norand="setarch -R"
  $norand "$out/test_size32"
  "$out/test_transport"
  # 1 segment of 1 word and 16 of 2^28 words take 2^32 + 1 words, which a
  # 32-bit size_t wraps to 1, and the root is a far pointer into segment
  # 2. Under a 1 GiB address space the message cannot be allocated.
  if command -v capnp >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
    python3 -c 'import struct, sys
sizes = [1] + [1 << 28] * 16
hdr = struct.pack("<I", len(sizes) - 1) + b"".join(struct.pack("<I", s) for s in sizes)
sys.stdout.buffer.write(hdr + struct.pack("<Q", 0x0000000200000002) + b"\0" * 64)' >"$out/segments-2e32.bin"
    err=$(ulimit -v 1048576; "$out/capnp-eval" convert binary:text \
      "$ROOT/test/fixtures/node.capnp" Node <"$out/segments-2e32.bin" 2>&1 \
      >"$out/segments-2e32.out") || true
    if [[ $err != *"message cannot be read"* || -s "$out/segments-2e32.out" ]]; then
      echo "FAIL segments-2^32-words: $err" >&2
      exit 1
    fi
  else
    echo "skip segments-2^32-words: needs capnp and python3"
  fi
  "$out/test_clear_zero"
  "$out/test_list_access_diff" "$ROOT/test/fixtures/list-access-diff/expected.txt"
  "$out/test_inline_redirect"
  "$out/test_struct_list_view" >/dev/null
  "$out/test_abi_layout"
  exec "$out/test_list_depth"
fi
if ! command -v valgrind >/dev/null 2>&1; then
  echo "SKIP: no valgrind" >&2
  exit 77
fi
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
# Valgrind and AddressSanitizer cannot instrument the same binary. A
# pipe into `grep -q` could end `ldd` with SIGPIPE, which pipefail
# reports as a miss.
deps=$(ldd "$BUILD/test_wire" 2>/dev/null || true)
if [[ "$deps" == *libasan* ]]; then
  echo "SKIP: address sanitizer build" >&2
  exit 77
fi
export CAPNP_JANET_SOURCE_ROOT="${CAPNP_JANET_SOURCE_ROOT:-$ROOT}"
bins=(
  test_wire
  test_robust
  test_orphan
  test_clear_zero
  test_list_text
  test_addressbook
  test_calculator
  test_packed
  test_lists
  test_list_evolution
  test_builder_edit
  test_builder_edit_fail
  test_multiseg
  test_canonical
  test_list_depth
  test_copy
  test_rpc_join
  test_rpc_client
  test_rpc_cpp14
  test_rpc_restorer
  test_transport
  test_abi_layout
  test_struct_list_view
)
for b in "${bins[@]}"; do
  exe="$BUILD/$b"
  if [[ ! -x "$exe" ]]; then
    echo "SKIP: $b not built" >&2
    exit 77
  fi
done
for b in "${bins[@]}"; do
  exe="$BUILD/$b"
  echo "valgrind $b"
  valgrind --error-exitcode=42 --quiet --track-origins=yes --leak-check=no \
    "$exe"
done
# Printing an error that panics has to release its buffer. This test
# covers that path, which the leak check of the C binaries leaves out.
module="$BUILD/capnp.so"
if command -v janet >/dev/null 2>&1 && [[ -f "$module" ]]; then
  echo "valgrind rpc-restore panic"
  moddir=$(cd "$(dirname "$module")" && pwd)
  JANET_PATH="$moddir" \
  LD_LIBRARY_PATH="$moddir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
  valgrind --error-exitcode=42 --quiet --leak-check=full \
    janet "$ROOT/test/rpc_restorer.janet" unprintable
fi
echo "ok valgrind"
