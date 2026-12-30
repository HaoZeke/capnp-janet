#!/usr/bin/env bash
# TCP, then a Unix socket. Each client prints 42.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
if [[ "$BUILD" != /* ]]; then
  BUILD="$ROOT/$BUILD"
fi
MODULE="${CAPNP_JANET_MODULE:-$BUILD/capnp.so}"
if ! command -v janet >/dev/null 2>&1 || [[ ! -f "$MODULE" ]]; then
  echo "SKIP: janet and capnp.so are required" >&2
  exit 77
fi
MODDIR=$(cd "$(dirname "$MODULE")" && pwd)
ASAN_RUNTIME=""
if command -v ldd >/dev/null 2>&1; then
  ASAN_RUNTIME=$(ldd "$MODULE" 2>/dev/null | awk '$1 ~ /^libasan/ {print $3; exit}') || true
fi
run_janet() {
  if [[ -n "$ASAN_RUNTIME" ]]; then
    LD_PRELOAD="$ASAN_RUNTIME${LD_PRELOAD:+:$LD_PRELOAD}" \
      LD_LIBRARY_PATH="$MODDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
      JANET_PATH="$MODDIR" janet "$@"
  else
    LD_LIBRARY_PATH="$MODDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
      JANET_PATH="$MODDIR" janet "$@"
  fi
}

wait_line() {
  local file=$1
  local i
  for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    if [[ -s "$file" ]]; then
      head -1 "$file"
      return 0
    fi
    sleep 0.05
  done
  return 1
}

portfile=$(mktemp)
run_janet "$ROOT/examples/rpc_socket.janet" tcp serve >"$portfile" &
hpid=$!
trap 'kill "$hpid" 2>/dev/null || true; rm -f "$portfile"' EXIT
port=$(wait_line "$portfile")
run_janet "$ROOT/examples/rpc_socket.janet" tcp call "$port"
wait "$hpid"
trap - EXIT
rm -f "$portfile"

sockdir=$(mktemp -d)
ready=$(mktemp)
run_janet "$ROOT/examples/rpc_socket.janet" unix serve "$sockdir/adder.sock" >"$ready" &
hpid=$!
trap 'kill "$hpid" 2>/dev/null || true; rm -rf "$sockdir"; rm -f "$ready"' EXIT
wait_line "$ready" >/dev/null
run_janet "$ROOT/examples/rpc_socket.janet" unix call "$sockdir/adder.sock"
wait "$hpid"
trap - EXIT
rm -rf "$sockdir"
rm -f "$ready"
