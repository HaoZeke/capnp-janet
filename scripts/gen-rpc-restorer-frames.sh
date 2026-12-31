#!/usr/bin/env bash
# Regenerate the named-bootstrap fixtures with the capnp C++ compiler.
# Run with `--check` to assert the checked-in files still match.
# Same shape as scripts/gen-rpc-frames.sh.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
fix=$here/test/fixtures
src=$here/scripts/gen-rpc-restorer-frames.cc
cxx=${CXX:-g++}

command -v capnp >/dev/null || {
  echo "gen-rpc-restorer-frames: no capnp CLI on PATH" >&2
  exit 1
}
# Headers come from the same prefix as the capnp binary. A compiler
# and headers from 2 different releases fail this check in a way that
# depends on which pkg-config file is found first.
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
  echo "gen-rpc-restorer-frames: no capnp.pc beside $capnp_bin" >&2
  exit 1
fi
export PKG_CONFIG_PATH="$pc_dir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
pkg-config --exists capnp || {
  echo "gen-rpc-restorer-frames: no capnp pkg-config" >&2
  exit 1
}
pcver=$(pkg-config --modversion capnp)
cli_ver=$(capnp --version)
cli_ver=${cli_ver##* }
if [[ $cli_ver != "$pcver" ]]; then
  echo "gen-rpc-restorer-frames: capnp CLI ($cli_ver) and pkg-config ($pcver) disagree" >&2
  exit 1
fi
command -v "$cxx" >/dev/null || {
  echo "gen-rpc-restorer-frames: no C++ compiler ($cxx)" >&2
  exit 1
}

inc=$(pkg-config --variable=includedir capnp)
schema=$inc/capnp/rpc.capnp
if [[ ! -f $schema ]]; then
  echo "gen-rpc-restorer-frames: no schema at $schema" >&2
  exit 1
fi

check=0
[[ "${1:-}" == "--check" ]] && check=1

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# capnp compile writes next to the cwd, following the schema path.
(
  cd "$work"
  capnp compile -oc++ --src-prefix="$inc" -I"$inc" "$schema"
)
if [[ ! -f $work/capnp/rpc.capnp.c++ ]]; then
  echo "gen-rpc-restorer-frames: capnp compile wrote no rpc.capnp.c++" >&2
  exit 1
fi

# The installed capnp binary carries the libdir as its run path.
# This generator needs that same path, or the dynamic loader exits 127.
libdir=$(pkg-config --variable=libdir capnp)
if [[ -z $libdir || ! -d $libdir ]]; then
  echo "gen-rpc-restorer-frames: capnp libdir is missing" >&2
  exit 1
fi
# shellcheck disable=SC2046
"$cxx" -std=c++17 -O2 -I"$work/capnp" -o "$work/gen" "$src" \
  "$work/capnp/rpc.capnp.c++" $(pkg-config --cflags --libs capnp) \
  -Wl,-rpath,"$libdir"

out=$fix
if [[ $check -eq 1 ]]; then
  out=$work/out
  mkdir -p "$out"
fi

"$work/gen" bootstrap >"$out/rpc-bootstrap-named.bin"
"$work/gen" refused >"$out/rpc-named-export-refused.bin"
"$work/gen" unimplemented >"$out/rpc-restore-unimplemented.bin"
"$work/gen" disconnected >"$out/rpc-restore-disconnected.bin"
"$work/gen" overloaded >"$out/rpc-restore-overloaded.bin"
"$work/gen" hosted >"$out/rpc-restore-hosted.bin"
"$work/gen" unknown-far >"$out/rpc-restore-unknown-far.bin"
"$work/gen" unknown-double >"$out/rpc-restore-unknown-double.bin"

ver=$(capnp --version)
if [[ $check -eq 1 ]]; then
  rc=0
  for f in rpc-bootstrap-named.bin rpc-named-export-refused.bin \
      rpc-restore-unimplemented.bin rpc-restore-disconnected.bin \
      rpc-restore-overloaded.bin rpc-restore-hosted.bin \
      rpc-restore-unknown-far.bin rpc-restore-unknown-double.bin; do
    if cmp -s "$out/$f" "$fix/$f"; then
      echo "ok   $f matches $ver"
    else
      echo "FAIL $f differs from $ver" >&2
      rc=1
    fi
  done
  exit $rc
fi

echo "wrote goldens under $fix with $ver"
