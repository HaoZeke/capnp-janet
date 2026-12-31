#!/usr/bin/env bash
# Print test/canonical_oracle.inc from test/canonical_cases.txt.
# capnp on PATH must be 1.6.1, with the matching pkg-config.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
cxx=${CXX:-g++}

command -v capnp >/dev/null || {
  echo "gen-canonical-oracle: no capnp CLI on PATH" >&2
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
  echo "gen-canonical-oracle: no capnp.pc beside $capnp_bin" >&2
  exit 1
fi
export PKG_CONFIG_PATH="$pc_dir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
ver=$(capnp --version)
pcver=$(pkg-config --modversion capnp)
if [[ ${ver##* } != "$pcver" ]]; then
  echo "gen-canonical-oracle: capnp CLI ($ver) and pkg-config ($pcver) disagree" >&2
  exit 1
fi
case $ver in
  *'1.6.1'*) ;;
  *)
    echo "gen-canonical-oracle: need capnp 1.6.1, have $ver" >&2
    exit 1
    ;;
esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

libdir=$(pkg-config --variable=libdir capnp)
# shellcheck disable=SC2046
"$cxx" -std=c++14 -O2 $(pkg-config --cflags capnp) -o "$work/probe" \
  "$here/scripts/canonical-probe.cc" $(pkg-config --libs capnp) \
  -Wl,-rpath,"$libdir"
grep -v '^#' "$here/test/canonical_cases.txt" | grep . | "$work/probe" >"$work/out"
python3 "$here/scripts/gen-canonical-oracle.py" \
  "$here/test/canonical_cases.txt" "$work/out" "$pcver"
