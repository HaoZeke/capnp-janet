#!/usr/bin/env bash
# Decode examples/note.capnp through the dynamic text and JSON codecs.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
BIN="$BUILD/dyn_note"
if [[ ! -x "$BIN" ]]; then
  echo "SKIP: dyn_note is not built" >&2
  exit 77
fi
if ! command -v capnp >/dev/null 2>&1; then
  echo "SKIP: no capnp CLI" >&2
  exit 77
fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
capnp compile -o- "$ROOT/examples/note.capnp" >"$TMP/request.bin"
"$BIN" "$TMP/request.bin"
