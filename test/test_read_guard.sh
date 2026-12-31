#!/usr/bin/env bash
# The stdin readers of capnp-eval, capnpc-janet and dump-request stop with
# an error once their buffer cannot double within size_t. read_guard_shim
# feeds endless input and grants every large realloc without memory, so
# each reader reaches that size in under 64 doublings.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
SHIM="$BUILD/libread_guard_shim.so"
if [[ ! -f "$SHIM" ]]; then
  echo "SKIP: read_guard_shim not built" >&2
  exit 77
fi
for bin in capnp-eval capnpc-janet dump-request; do
  if ldd "$BUILD/$bin" 2>/dev/null | grep -q 'lib[at]san'; then
    echo "SKIP: the shim replaces realloc and free, which the sanitizer owns" >&2
    exit 77
  fi
done
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fails=0

# run NAME WANT_STDERR CMD...: CMD must exit 1 without a shim report.
run() {
  local name=$1 want=$2 rc=0
  shift 2
  (cd "$TMP" && LD_PRELOAD="$SHIM" timeout 60 "$@" </dev/null \
    >"$TMP/out" 2>"$TMP/err") || rc=$?
  if [[ $rc -ne 1 ]] || grep -q 'read_guard:' "$TMP/err" ||
    { [[ -n $want ]] && ! grep -qF -- "$want" "$TMP/err"; }; then
    echo "FAIL $name: exit $rc" >&2
    cat "$TMP/err" >&2
    fails=$((fails + 1))
  else
    echo "ok $name"
  fi
}

run dump-request "" "$BUILD/dump-request"
if [[ -e "$TMP/request.bin" ]]; then
  echo "FAIL dump-request: wrote request.bin" >&2
  fails=$((fails + 1))
fi
run capnpc-janet "capnpc-janet: empty stdin" "$BUILD/capnpc-janet"
if command -v capnp >/dev/null; then
  run capnp-eval "" "$BUILD/capnp-eval" convert binary:text \
    "$ROOT/test/fixtures/node.capnp" Node
else
  echo "note: capnp missing, capnp-eval convert not checked" >&2
fi
exit $((fails > 0))
