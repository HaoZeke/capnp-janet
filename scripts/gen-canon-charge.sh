#!/usr/bin/env bash
# Print Cap'n Proto 1.6.1 canonical bytes for the traversal cases in
# test/test_doc_bounds.c. capnp on PATH must be 1.6.1, with the matching
# pkg-config. The literals in that test are this program's output.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
src=$here/scripts/gen-canon-charge.cc
cxx=${CXX:-g++}

command -v capnp >/dev/null || {
  echo "gen-canon-charge: no capnp CLI on PATH" >&2
  exit 1
}
capnp_bin=$(readlink -f "$(command -v capnp)")
prefix=$(cd "$(dirname "$capnp_bin")/.." && pwd)
pc_dir=""
for d in "$prefix/lib/pkgconfig" "$prefix/lib64/pkgconfig"; do
  if [[ -f $d/capnp.pc ]]; then
    pc_dir=$d
    break
  fi
done
if [[ -z $pc_dir ]]; then
  echo "gen-canon-charge: no capnp.pc beside $capnp_bin" >&2
  exit 1
fi
export PKG_CONFIG_PATH="$pc_dir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
ver=$(capnp --version)
pcver=$(pkg-config --modversion capnp)
cli_ver=${ver##* }
if [[ $cli_ver != "$pcver" ]]; then
  echo "gen-canon-charge: capnp CLI ($ver) and pkg-config ($pcver) disagree" >&2
  exit 1
fi
case $ver in
  *'1.6.1'*) ;;
  *)
    echo "gen-canon-charge: need capnp 1.6.1, have $ver" >&2
    exit 1
    ;;
esac
command -v "$cxx" >/dev/null || {
  echo "gen-canon-charge: no C++ compiler ($cxx)" >&2
  exit 1
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# The installed capnp binary carries the libdir as its run path.
# This generator needs that same path, or the dynamic loader exits 127.
libdir=$(pkg-config --variable=libdir capnp)
if [[ -z $libdir || ! -d $libdir ]]; then
  echo "gen-canon-charge: capnp libdir is missing" >&2
  exit 1
fi
# shellcheck disable=SC2046
"$cxx" -std=c++14 -O2 -o "$work/gen" "$src" $(pkg-config --cflags --libs capnp) \
  -Wl,-rpath,"$libdir"
"$work/gen"
