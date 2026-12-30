#!/usr/bin/env bash
# Borrowed text and data views beside the copying getters.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
MODULE="${CAPNP_JANET_MODULE:-$BUILD/capnp.so}"
skip=77
[[ "${CAPNP_JANET_NEED_MODULE:-}" == 1 ]] && skip=1
if ! command -v janet >/dev/null 2>&1; then
  echo "SKIP: no janet" >&2
  exit $skip
fi
if [[ ! -f "$MODULE" ]]; then
  echo "SKIP: need capnp.so" >&2
  exit $skip
fi
ASAN_RUNTIME=""
if command -v ldd >/dev/null 2>&1; then
  ASAN_RUNTIME=$(ldd "$MODULE" 2>/dev/null | awk '$1 ~ /^libasan/ {print $3; exit}') || true
fi
MODDIR=$(cd "$(dirname "$MODULE")" && pwd)
export JANET_PATH="$MODDIR"
export LD_LIBRARY_PATH="$MODDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
if [[ -n "$ASAN_RUNTIME" ]]; then
  LD_PRELOAD="$ASAN_RUNTIME${LD_PRELOAD:+:$LD_PRELOAD}" janet "$ROOT/test/bytes_view.janet"
else
  janet "$ROOT/test/bytes_view.janet"
fi
