#!/usr/bin/env bash
# Regenerate test/fixtures/schema-parity/validate-probe.bin.
#
# capnp on PATH must be 1.6.1. The pkg-config file beside that binary
# must be the same release. Pass --check to compare. The script compiles
# validate-probe.capnp, then scripts/gen-validate-probe.cc applies the
# mutations listed in that schema and writes the probe.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
schema=$here/test/fixtures/schema-parity/validate-probe.capnp
fix=$here/test/fixtures/schema-parity/validate-probe.bin
src=$here/scripts/gen-validate-probe.cc
cxx=${CXX:-g++}

command -v capnp >/dev/null || {
  echo "gen-validate-probe: no capnp CLI on PATH" >&2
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
  echo "gen-validate-probe: no capnp.pc beside $capnp_bin" >&2
  exit 1
fi
export PKG_CONFIG_PATH="$pc_dir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
ver=$(capnp --version)
pcver=$(pkg-config --modversion capnp)
cli_ver=${ver##* }
if [[ $cli_ver != "$pcver" ]]; then
  echo "gen-validate-probe: capnp CLI ($ver) and pkg-config ($pcver) disagree" >&2
  exit 1
fi
case $ver in
  *'1.6.1'*) ;;
  *)
    echo "gen-validate-probe: need capnp 1.6.1, have $ver" >&2
    exit 1
    ;;
esac
command -v "$cxx" >/dev/null || {
  echo "gen-validate-probe: no C++ compiler ($cxx)" >&2
  exit 1
}
pkg-config --exists capnp || {
  echo "gen-validate-probe: no capnp pkg-config" >&2
  exit 1
}

check=0
[[ "${1:-}" == "--check" ]] && check=1

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

capnp compile -o- "$schema" >"$work/request.bin"
# The installed capnp binary carries the libdir as its run path.
# This generator needs that same path, or the dynamic loader exits 127.
libdir=$(pkg-config --variable=libdir capnp)
if [[ -z $libdir || ! -d $libdir ]]; then
  echo "gen-validate-probe: capnp libdir is missing" >&2
  exit 1
fi
# shellcheck disable=SC2046
"$cxx" -std=c++17 -O2 -o "$work/gen" "$src" $(pkg-config --cflags --libs capnp) \
  -Wl,-rpath,"$libdir"
"$work/gen" "$work/request.bin" >"$work/validate-probe.bin"

if [[ $check -eq 1 ]]; then
  if cmp -s "$work/validate-probe.bin" "$fix"; then
    echo "ok   validate-probe.bin matches $ver"
  else
    echo "FAIL validate-probe.bin differs from $ver" >&2
    exit 1
  fi
  exit 0
fi

cp "$work/validate-probe.bin" "$fix"
echo "wrote $fix with $ver"
