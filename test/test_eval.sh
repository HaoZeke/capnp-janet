#!/usr/bin/env bash
# capnp-eval matches `capnp eval` on consts and field defaults across text,
# JSON, and binary formats.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
BIN="$BUILD/capnp-eval"
if [[ ! -x "$BIN" ]]; then
  echo "SKIP: capnp-eval not built" >&2
  exit 77
fi
INC="$(dirname "$(dirname "$(command -v capnp)")")/include"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
check() {
  local schema="$1" expr="$2"
  shift 2
  capnp eval -I"$INC" "$@" "$schema" "$expr" >"$TMP/ref.txt"
  "$BIN" eval -I"$INC" "$@" "$schema" "$expr" >"$TMP/ours.txt"
  cmp "$TMP/ref.txt" "$TMP/ours.txt"
}
check "$ROOT/schema/codegen-features.capnp" answer
check "$ROOT/schema/codegen-features.capnp" greeting
check "$ROOT/schema/defaults.capnp" Point.x
check "$ROOT/schema/defaults.capnp" Wrap.origin
check "$ROOT/schema/defaults.capnp" Wrap.origin.x
check "$ROOT/schema/defaults.capnp" Wrap.labels
check "$ROOT/schema/defaults.capnp" 'Wrap.labels[0]'
DEEP="$ROOT/schema/evaldeep.capnp"
check "$DEEP" 'sample.items[1].name'
check "$DEEP" 'sample.nested[1][0].n'
check "$DEEP" 'sample.nested[0][0].name'
check "$DEEP" 'sample.scores[2]'
check "$DEEP" 'sample.meta.rev'
check "$DEEP" 'sample.meta.note'
check "$DEEP" 'sample.tag'
check "$DEEP" 'sample.meta'
check "$DEEP" 'sample.items'
check "$DEEP" 'sample'
check "$DEEP" 'sample' --short
check "$DEEP" 'sample' -ojson
check "$DEEP" 'sample' -ojson --short
check "$DEEP" 'sample' -b
check "$DEEP" 'sample' -p
check "$DEEP" 'sample' --flat
check "$DEEP" 'sample' -ocanonical
PARITY="$ROOT/schema/parity.capnp"
check "$PARITY" kColor
check "$PARITY" kBig
check "$PARITY" kPoint
check "$PARITY" Parity.vEnum
check "$PARITY" Parity.vStruct
check "$PARITY" Parity.vData
check "$PARITY" 'Parity.lI32[1]'
# Each path starts at its own constant whatever the file declares after it.
CONSTS="$ROOT/schema/eval-consts.capnp"
for expr in first first.a first.inner first.inner.v first.inner.tags \
  'first.inner.tags[1]' 'first.list[1].v' 'first.list[1].tags[0]' \
  second.a second.inner.v 'second.list[0].v' big name \
  Holder.third Holder.third.a Holder.third.inner.v 'Holder.third.list[0].v' \
  Holder.count Holder.Deep.fourth.a Holder.Deep.fourth.inner.tags \
  Holder.Deep.level last.a 'last.list[1].v' tail; do
  check "$CONSTS" "$expr"
done
check "$CONSTS" first.inner -ojson --short
check "$CONSTS" Holder.Deep.fourth -obinary
# A top-level name wins over a nested constant with the same short name,
# and two constants of one type each keep their own value.
cat >"$TMP/shadow.capnp" <<'EOF'
@0xd1c3a2b4e5f6071a;
struct S { a @0 :Int32; }
struct H { const c :S = (a = 9); const k :Int32 = 8; }
const c :S = (a = 1);
const d :S = (a = 2);
const k :Int32 = 7;
EOF
for expr in c c.a d.a k H.c H.c.a H.k; do
  check "$TMP/shadow.capnp" "$expr"
done
# A struct const keeps the size it was built at. Canonical output stays trimmed.
CLEAN="$ROOT/schema/eval-clean.capnp"
check "$CLEAN" empty -obinary
check "$CLEAN" empty --flat
check "$CLEAN" empty -opacked
check "$CLEAN" empty -ocanonical
check "$CLEAN" defs -obinary
check "$CLEAN" uset -opacked
# A bare Float32 constant is printed as a double. A field stays Float32 text.
check "$CLEAN" f32pi
check "$ROOT/schema/eval-f32.capnp" fp
# Eval JSON ignores Json annotations. Convert of the same bytes still applies them.
ANN="$ROOT/schema/eval-ann.capnp"
check "$ANN" n0 -ojson --short
check "$ANN" d0 -ojson --short
check "$ANN" d1 -ojson --short
capnp eval -I"$INC" -obinary "$ANN" n0 >"$TMP/n0.bin"
capnp convert -I"$INC" binary:json --short "$ANN" Named <"$TMP/n0.bin" >"$TMP/ref.txt"
"$BIN" convert -I"$INC" binary:json --short "$ANN" Named <"$TMP/n0.bin" >"$TMP/ours.txt"
cmp "$TMP/ref.txt" "$TMP/ours.txt"

# A legal path that used to overflow the fixed 4096-byte compile command
# and leave the shell quote open.
LONG="$TMP/long"
part=$(python3 -c 'print("d"*255)')
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
  LONG="$LONG/$part"
done
mkdir -p "$LONG"
tail=$(python3 -c 'print("e"*180)')
cp "$ROOT/schema/codegen-features.capnp" "$LONG/$tail.capnp"
SCHEMA_LONG="$LONG/$tail.capnp"
test "${#SCHEMA_LONG}" -gt 4000
check "$SCHEMA_LONG" answer

# `capnp eval` knows --no-standard-import but rejects -q and --quiet.
# `convert` and `decode` accept --quiet; `encode` rejects it.
check "$ROOT/schema/codegen-features.capnp" answer --no-standard-import
NODE="$ROOT/test/fixtures/node.capnp"
printf '(v = 7)' | capnp encode "$NODE" Node >"$TMP/node.bin"
status() {
  if "$@" <"$TMP/node.bin" >/dev/null 2>&1; then echo ok; else echo error; fi
}
for args in "eval -q" "eval --quiet" "encode --quiet" "decode -q" \
  "convert -q binary:text" "decode --quiet" "convert --quiet binary:text"; do
  # shellcheck disable=SC2086
  set -- $args
  case $1 in
    eval) tail=("$ROOT/schema/codegen-features.capnp" answer) ;;
    *) tail=("$NODE" Node) ;;
  esac
  ref=$(status capnp "$@" "${tail[@]}")
  ours=$(status "$BIN" "$@" "${tail[@]}")
  if [[ $ref != "$ours" ]]; then
    echo "capnp $args: capnp $ref, capnp-eval $ours" >&2
    exit 1
  fi
done
# Usage errors exit with status 1, as kj's MainBuilder does.
for args in "--bogus" "convert $NODE" "convert bogus:text $NODE Node" "frob" \
  "decode $NODE" "encode $NODE Node extra"; do
  # shellcheck disable=SC2086
  set -- $args
  ref=0
  ours=0
  capnp "$@" </dev/null >/dev/null 2>&1 || ref=$?
  "$BIN" "$@" </dev/null >/dev/null 2>&1 || ours=$?
  if [[ $ref -ne $ours ]]; then
    echo "capnp $args: status $ref, capnp-eval $ours" >&2
    exit 1
  fi
done
echo "ok eval"
