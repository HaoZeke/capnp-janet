#!/usr/bin/env bash
# Regenerate test/fixtures/load-161.tsv.
#
# capnp on PATH must be 1.6.1, with its headers and libraries under the
# same prefix. Every request fixture is loaded node by node with
# capnp::SchemaLoader at the default traversal limit and a nesting limit
# of 1 << 30. A line is "<path>\tok" or "<path>\terr\t<description>".
# Files that read as an empty request are data messages and are left out.
# A fixture that crashes 1.6.1, such as a cyclic brand, has no line.
# Pass --check to compare.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
out=$here/test/fixtures/load-161.tsv
src=$here/scripts/load-161-probe.cc
cxx=${CXX:-g++}

command -v capnp >/dev/null || {
  echo "gen-load-161: no capnp CLI on PATH" >&2
  exit 1
}
ver=$(capnp --version)
case $ver in
  *'1.6.1'*) ;;
  *)
    echo "gen-load-161: need capnp 1.6.1, have $ver" >&2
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

"$cxx" -std=c++17 -O2 -I"$prefix/include" -o "$work/probe" "$src" -L"$libdir" \
  -Wl,-rpath,"$libdir" -lcapnp -lkj -lpthread
cd "$here/test/fixtures"
find . -type f \( -name '*.bin' -o -name '*.req' \) | sed 's|^\./||' | LC_ALL=C sort |
  while read -r f; do
    r=$("$work/probe" "$f" 2>/dev/null) || r="crash $?"
    case $r in
      'ok 0' | *'too many segments'* | crash\ *) ;;
      ok\ *) printf '%s\tok\n' "$f" ;;
      err\ *) printf '%s\terr\t%s\n' "$f" "${r#err }" ;;
    esac
  done >"$work/load-161.tsv"

if [[ $check -eq 1 ]]; then
  if cmp -s "$work/load-161.tsv" "$out"; then
    echo "ok   load-161.tsv matches $ver"
  else
    echo "FAIL load-161.tsv differs from $ver" >&2
    exit 1
  fi
else
  cp "$work/load-161.tsv" "$out"
fi
