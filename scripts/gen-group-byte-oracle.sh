#!/usr/bin/env bash
# Regenerate test/fixtures/schema-parity/group-byte-oracle.bin.
#
# capnp on PATH must be 1.6.1, with the matching pkg-config. CAPNP_SRC
# is the capnproto c++/src tree, which has the private arena header the
# sized rows include. Pass `--check` to compare.
# The 34 Hold JSON rows, kind 2 and kind 3, follow this 1.6.1 file.
# Kind 2 is 176 bytes and kind 3 is 80 bytes. Cap'n Proto 1.4.0 writes
# 112 bytes and 48 bytes for those rows.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
fix=$here/test/fixtures/schema-parity/group-byte-oracle.bin
src=$here/scripts/gen-group-byte-oracle.cc
ybin=$here/test/fixtures/schema-parity/group-write-y.bin
probe=$here/test/fixtures/schema-parity/schema-loader-probe.bin
cxx=${CXX:-g++}
capnp_src=${CAPNP_SRC:-}

command -v capnp >/dev/null || {
  echo "gen-group-byte-oracle: no capnp CLI on PATH" >&2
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
  echo "gen-group-byte-oracle: no capnp.pc beside $capnp_bin" >&2
  exit 1
fi
export PKG_CONFIG_PATH="$pc_dir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
ver=$(capnp --version)
pcver=$(pkg-config --modversion capnp)
cli_ver=${ver##* }
if [[ $cli_ver != "$pcver" ]]; then
  echo "gen-group-byte-oracle: capnp CLI ($ver) and pkg-config ($pcver) disagree" >&2
  exit 1
fi
case $ver in
  *'1.6.1'*) ;;
  *)
    echo "gen-group-byte-oracle: need capnp 1.6.1, have $ver" >&2
    exit 1
    ;;
esac
if [[ -z $capnp_src || ! -f $capnp_src/capnp/arena.h ]]; then
  echo "gen-group-byte-oracle: set CAPNP_SRC to the capnproto c++/src tree" >&2
  exit 1
fi
command -v "$cxx" >/dev/null || {
  echo "gen-group-byte-oracle: no C++ compiler ($cxx)" >&2
  exit 1
}

check=0
[[ "${1:-}" == "--check" ]] && check=1

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# arena.h is private to the source tree.
# Put that tree before the installed headers so common.h is read once.
# The other order includes common.h from arena.h:33 after the installed
# message.h, and g++ reports a redefinition of capnp::Void at common.h:68.
# The installed capnp binary carries the libdir as its run path.
# This generator needs that same path, or the dynamic loader exits 127.
libdir=$(pkg-config --variable=libdir capnp)
if [[ -z $libdir || ! -d $libdir ]]; then
  echo "gen-group-byte-oracle: capnp libdir is missing" >&2
  exit 1
fi
# shellcheck disable=SC2046
"$cxx" -std=c++17 -O2 -I"$capnp_src" -o "$work/gen" "$src" \
  $(pkg-config --cflags --libs capnp-json capnp) \
  -Wl,-rpath,"$libdir"
"$work/gen" "$ybin" "$probe" >"$work/group-byte-oracle.bin"

if [[ $check -eq 1 ]]; then
  if cmp -s "$work/group-byte-oracle.bin" "$fix"; then
    echo "ok   group-byte-oracle.bin matches $ver"
  else
    echo "FAIL group-byte-oracle.bin differs from $ver" >&2
    exit 1
  fi
  exit 0
fi

cp "$work/group-byte-oracle.bin" "$fix"
echo "wrote $fix with $ver"
