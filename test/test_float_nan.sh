#!/usr/bin/env bash
# NaN payloads read from message data return Janet's canonical NaN.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
MODULE="${CAPNP_JANET_MODULE:-$BUILD/capnp.so}"
skip=77
[[ "${CAPNP_JANET_NEED_MODULE:-}" == 1 ]] && skip=1
if ! command -v janet >/dev/null 2>&1 || [[ ! -f "$MODULE" ]]; then
  echo "SKIP: janet float-nan tools not built" >&2
  exit "$skip"
fi
ASAN_RUNTIME=""
if command -v ldd >/dev/null 2>&1; then
  ASAN_RUNTIME=$(ldd "$MODULE" 2>/dev/null | awk '$1 ~ /^libasan/ {print $3; exit}') || true
fi
MODDIR=$(cd "$(dirname "$MODULE")" && pwd)
export JANET_PATH="$MODDIR"
export LD_LIBRARY_PATH="$MODDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export CAPNP_JANET_BUILD="$BUILD"
if [[ -n "$ASAN_RUNTIME" ]]; then
  LD_PRELOAD="$ASAN_RUNTIME${LD_PRELOAD:+:$LD_PRELOAD}" janet "$ROOT/test/float_nan.janet"
else
  janet "$ROOT/test/float_nan.janet"
fi
