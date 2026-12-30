#!/usr/bin/env bash
# Struct-list field calls give the transcript of the two-call form.
# CAPNP_JANET_BASE_MODULE, when set, names another capnp.so whose
# two-call transcript must match as well.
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
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

run() {
  local module=$1 mode=$2 dir asan=""
  dir=$(cd "$(dirname "$module")" && pwd)
  if command -v ldd >/dev/null 2>&1; then
    asan=$(ldd "$module" 2>/dev/null | awk '$1 ~ /^libasan/ {print $3; exit}') || true
  fi
  if [[ -n "$asan" ]]; then
    JANET_PATH="$dir" LD_LIBRARY_PATH="$dir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
      LD_PRELOAD="$asan${LD_PRELOAD:+:$LD_PRELOAD}" \
      janet "$ROOT/test/list_field.janet" "$mode"
  else
    JANET_PATH="$dir" LD_LIBRARY_PATH="$dir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
      janet "$ROOT/test/list_field.janet" "$mode"
  fi
}

run "$MODULE" old >"$TMP/old"
run "$MODULE" new >"$TMP/new"
[[ -s "$TMP/old" ]] || { echo "FAIL: empty transcript" >&2; exit 1; }
if ! cmp -s "$TMP/old" "$TMP/new"; then
  echo "FAIL: new calls differ from the two-call form" >&2
  diff "$TMP/old" "$TMP/new" | head -20 >&2
  exit 1
fi
if [[ -n "${CAPNP_JANET_BASE_MODULE:-}" ]]; then
  run "$CAPNP_JANET_BASE_MODULE" old >"$TMP/base"
  if ! cmp -s "$TMP/base" "$TMP/new"; then
    echo "FAIL: new calls differ from the base module" >&2
    diff "$TMP/base" "$TMP/new" | head -20 >&2
    exit 1
  fi
  echo "base module matches: $CAPNP_JANET_BASE_MODULE"
fi
echo "ok: $(wc -l <"$TMP/new") transcript lines"
