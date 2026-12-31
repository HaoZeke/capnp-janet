#!/usr/bin/env bash
# Print Cap'n Proto 1.6.1 nesting results for test/list_depth_oracle.inc.
# capnp on PATH must be 1.6.1, with the matching pkg-config. The accept
# and reject rows in test/test_list_depth.c are this program's `row`
# lines. A byte, text, or data root is readable at nesting 0. setRoot of
# that root throws there, for every list element size.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
src=$here/scripts/gen-list-depth.cc
cxx=${CXX:-g++}

command -v capnp >/dev/null || {
  echo "gen-list-depth: no capnp CLI on PATH" >&2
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
  echo "gen-list-depth: no capnp.pc beside $capnp_bin" >&2
  exit 1
fi
export PKG_CONFIG_PATH="$pc_dir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
ver=$(capnp --version)
pcver=$(pkg-config --modversion capnp)
cli_ver=${ver##* }
if [[ $cli_ver != "$pcver" ]]; then
  echo "gen-list-depth: capnp CLI ($ver) and pkg-config ($pcver) disagree" >&2
  exit 1
fi
case $ver in
  *'1.6.1'*) ;;
  *)
    echo "gen-list-depth: need capnp 1.6.1, have $ver" >&2
    exit 1
    ;;
esac
command -v "$cxx" >/dev/null || {
  echo "gen-list-depth: no C++ compiler ($cxx)" >&2
  exit 1
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

( cd "$here/scripts" && capnp compile -o"c++:$work" depth-probe.capnp )
hdr=$(find "$work" -name 'depth-probe.capnp.h' -print -quit)
srcpp=$(find "$work" -name 'depth-probe.capnp.c++' -print -quit)
if [[ -z $hdr || -z $srcpp ]]; then
  echo "gen-list-depth: capnp compile did not write depth-probe" >&2
  exit 1
fi

# The installed capnp binary carries the libdir as its run path.
# This generator needs that same path, or the dynamic loader exits 127.
libdir=$(pkg-config --variable=libdir capnp)
if [[ -z $libdir || ! -d $libdir ]]; then
  echo "gen-list-depth: capnp libdir is missing" >&2
  exit 1
fi
# shellcheck disable=SC2046
"$cxx" -std=c++14 -O2 $(pkg-config --cflags capnp) -I"$(dirname "$hdr")" \
  -o "$work/gen" "$src" "$srcpp" $(pkg-config --libs capnp) \
  -Wl,-rpath,"$libdir"
"$work/gen"
