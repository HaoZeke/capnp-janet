#!/usr/bin/env bash
# Bulk list and borrowed text/data views.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
MODULE="${CAPNP_JANET_MODULE:-$BUILD/capnp.so}"
skip=77
[[ "${CAPNP_JANET_NEED_MODULE:-}" == 1 ]] && skip=1
if ! command -v janet >/dev/null 2>&1 || [[ ! -f "$MODULE" ]]; then
  echo "SKIP: janet list-bytes tools not built" >&2
  exit "$skip"
fi
export JANET_PATH="$(cd "$(dirname "$MODULE")" && pwd)"
export LD_LIBRARY_PATH="$(cd "$(dirname "$MODULE")" && pwd)${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
janet "$ROOT/test/list_bytes.janet"
