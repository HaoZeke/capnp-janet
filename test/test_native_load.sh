#!/usr/bin/env bash
# (native path) with one argument, plainly and under valgrind.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
MODULE="${CAPNP_JANET_MODULE:-$BUILD/capnp.so}"
skip=77
[[ "${CAPNP_JANET_NEED_MODULE:-}" == 1 ]] && skip=1
if ! command -v janet >/dev/null 2>&1 || [[ ! -f "$MODULE" ]]; then
  echo "SKIP: janet module not built" >&2
  exit "$skip"
fi
ASAN_RUNTIME=""
if command -v ldd >/dev/null 2>&1; then
  ASAN_RUNTIME=$(ldd "$MODULE" 2>/dev/null | awk '$1 ~ /^libasan/ {print $3; exit}') || true
fi
MODULE="$(cd "$(dirname "$MODULE")" && pwd)/$(basename "$MODULE")"
SCRIPT="$ROOT/test/native_load.janet"
# Freed blocks are filled, so a read of the collected table fails here
# rather than only under valgrind.
if [[ -n "$ASAN_RUNTIME" ]]; then
  LD_PRELOAD="$ASAN_RUNTIME${LD_PRELOAD:+:$LD_PRELOAD}" \
    timeout 60 janet "$SCRIPT" "$MODULE"
else
  MALLOC_PERTURB_=165 timeout 60 janet "$SCRIPT" "$MODULE"
  if command -v valgrind >/dev/null 2>&1; then
    echo "valgrind native load"
    timeout 300 valgrind --error-exitcode=42 --quiet --leak-check=full \
      janet "$SCRIPT" "$MODULE"
  fi
fi
