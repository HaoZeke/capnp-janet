#!/usr/bin/env bash
# Compile schema/adder.capnp with capnpc-janet and print Adder.add's shape.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
if [[ "$BUILD" != /* ]]; then
  BUILD="$ROOT/$BUILD"
fi
MODULE="${CAPNP_JANET_MODULE:-$BUILD/capnp.so}"
PLUGIN="$BUILD/capnpc-janet"
if ! command -v janet >/dev/null 2>&1 || ! command -v capnp >/dev/null 2>&1 \
   || [[ ! -x "$PLUGIN" || ! -f "$MODULE" ]]; then
  echo "SKIP: janet, capnp, capnpc-janet, and capnp.so are required" >&2
  exit 77
fi
MODDIR=$(cd "$(dirname "$MODULE")" && pwd)
# capnp compile searches /usr/include for /capnp/c++.capnp. adder.capnp
# imports that file, and a pixi prefix keeps it next to the capnp binary.
capnp_inc=$(pkg-config --variable=includedir capnp 2>/dev/null || true)
if [[ ! -f "$capnp_inc/capnp/c++.capnp" ]]; then
  capnp_inc="$(dirname "$(command -v capnp)")/../include"
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cp "$ROOT/schema/adder.capnp" "$tmp/"
(
  cd "$tmp"
  capnp compile "-I$capnp_inc" "-o$PLUGIN" adder.capnp >/dev/null
)
LD_LIBRARY_PATH="$MODDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
  JANET_PATH="$tmp:$MODDIR" \
  janet "$ROOT/examples/rpc_generated.janet"
