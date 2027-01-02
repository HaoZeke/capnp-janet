#!/usr/bin/env bash
# The method table marks `-> stream` methods with `:streaming true`.
# The expected set comes from capnpc-c++, which gives exactly those
# methods a StreamingRequest client call.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
PLUGIN="$BUILD/capnpc-janet"
if [[ ! -x "$PLUGIN" ]]; then
  echo "SKIP: no $PLUGIN" >&2
  exit 77
fi
for tool in capnp capnpc-c++; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "SKIP: no $tool" >&2
    exit 77
  fi
done
CAPNP_INC=$(pkg-config --variable=includedir capnp 2>/dev/null || true)
if [[ ! -f "$CAPNP_INC/capnp/stream.capnp" ]]; then
  CAPNP_INC="$(dirname "$(command -v capnp)")/../include"
fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cd "$TMP"
# Method names are unique across interfaces, so a name settles which
# declaration it came from.
cat > streams.capnp <<'EOF'
@0xd1c3a2b4e5f6071d;
using Stream = import "/capnp/stream.capnp";
interface Sink {
  write @0 (data :Data) -> stream;
  done @1 () -> (n :UInt32);
}
interface Sub extends(Sink) {
  push @0 (v :UInt32) -> stream;
  spelled @1 (v :UInt32) -> Stream.StreamResult;
  empty @2 () -> ();
  pair @3 () -> (a :UInt32, b :UInt32);
}
EOF
capnp compile "-I$CAPNP_INC" -oc++ "-o$PLUGIN" streams.capnp

want=$(grep -oE 'StreamingRequest<[^>]*> [A-Za-z0-9_]+Request\(' streams.capnp.h |
  sed -E 's/.*> ([A-Za-z0-9_]+)Request\(/\1/' | sort -u)
if [[ -z "$want" ]]; then
  echo "FAIL: capnpc-c++ marked no streaming method" >&2
  exit 1
fi

fail=0
for iface in Sink Sub; do
  entries=$(awk -v t="(def $iface-methods" '
    index($0, t) == 1 { on = 1; next }
    on && /^ *\{$/ { next }
    on && /^ *:[A-Za-z0-9_-]+ \{/ { print; if (/\}\)$/) exit; next }
    on { exit }' streams.janet)
  if [[ -z "$entries" ]]; then
    echo "FAIL: no $iface-methods table" >&2
    exit 1
  fi
  while read -r line; do
    name=${line%% *}
    name=${name#:}
    if grep -qx "$name" <<<"$want"; then
      expect=1
    else
      expect=0
    fi
    if [[ "$line" == *":streaming true"* ]]; then
      got=1
    else
      got=0
    fi
    echo "$iface $name capnpc-c++ $expect capnpc-janet $got"
    if [[ $expect != "$got" ]]; then
      fail=1
    fi
  done <<<"$entries"
done
if [[ $fail != 0 ]]; then
  echo "FAIL: :streaming differs from capnpc-c++" >&2
  exit 1
fi
echo "ok: :streaming matches capnpc-c++"
