#!/usr/bin/env bash
# The text and JSON encoders copy each output byte a bounded number of times.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
if [[ ! -x "$BUILD/test_encode_linear" ]]; then
  echo "SKIP: test_encode_linear not built" >&2
  exit 77
fi
if ! command -v capnp >/dev/null 2>&1; then
  echo "SKIP: no capnp CLI" >&2
  exit 77
fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
capnp compile -o- "$ROOT/test/fixtures/eval-depth/deep.capnp" >"$TMP/req.bin"
"$BUILD/test_encode_linear" "$TMP/req.bin"
