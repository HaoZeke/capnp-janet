#!/usr/bin/env bash
# capnp-eval against stdout, stderr and exit status recorded from capnp 1.6.1.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
if [[ ! -x "$BUILD/capnp-eval" ]]; then
  echo "SKIP: capnp-eval not built" >&2
  exit 77
fi
if ! command -v capnp >/dev/null 2>&1 || ! command -v python3 >/dev/null 2>&1; then
  echo "SKIP: needs capnp and python3" >&2
  exit 77
fi
python3 "$ROOT/test/cli_161.py" "$BUILD"
