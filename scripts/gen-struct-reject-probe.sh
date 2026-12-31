#!/usr/bin/env bash
# Regenerate test/fixtures/schema-parity/struct-reject.bin.
#
# capnp on PATH must be 1.6.1, with its headers and libraries under the
# same prefix. Prints the SchemaLoader exception description of each
# node, which test/test_schema_parity.c expects. Pass --check to compare.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
fix=$here/test/fixtures/schema-parity/struct-reject.bin
src=$here/scripts/gen-struct-reject-probe.cc
cxx=${CXX:-g++}

command -v capnp >/dev/null || {
  echo "gen-struct-reject-probe: no capnp CLI on PATH" >&2
  exit 1
}
ver=$(capnp --version)
case $ver in
  *'1.6.1'*) ;;
  *)
    echo "gen-struct-reject-probe: need capnp 1.6.1, have $ver" >&2
    exit 1
    ;;
esac
prefix=$(cd "$(dirname "$(readlink -f "$(command -v capnp)")")/.." && pwd)
libdir=$prefix/lib
[[ -d $libdir ]] || libdir=$prefix/lib64

check=0
[[ "${1:-}" == "--check" ]] && check=1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

"$cxx" -std=c++17 -O2 -I"$prefix/include" -o "$work/gen" "$src" -L"$libdir" \
  -Wl,-rpath,"$libdir" -lcapnp -lkj -lpthread
"$work/gen" "$work/struct-reject.bin"

if [[ $check -eq 1 ]]; then
  if cmp -s "$work/struct-reject.bin" "$fix"; then
    echo "ok   struct-reject.bin matches $ver"
  else
    echo "FAIL struct-reject.bin differs from $ver" >&2
    exit 1
  fi
else
  cp "$work/struct-reject.bin" "$fix"
fi
