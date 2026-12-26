#!/usr/bin/env bash
# Measure two text shapes on Cap'n Proto 1.4.0 and 1.6.1.
#
# Usage: scripts/repro-161-shapes.sh <1.4.0-prefix> <1.6.1-prefix>
#
# Shape groups: (v = <62 parentheses around 1>). The outer group plus
# those 62 parentheses put the leaf inside 63 groups.
# Shape parens: (v = <63 parentheses around 1>). Those 63 parentheses
# sit inside the outer group, so the leaf is inside 64 groups.
#
# capnp encode sets ReaderOptions.nestingLimit to the maximum. The
# text path still uses the compiler lexer, whose cap stays at 64.
set -euo pipefail

if [[ $# -ne 2 ]]; then
  echo "usage: $0 <1.4.0-prefix> <1.6.1-prefix>" >&2
  exit 2
fi

prefix140=$1
prefix161=$2
fail=0

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cat >"$work/shapes.capnp" <<'EOF'
@0xdbb9ad1f14bf0b36;

struct Box {
  v @0 :Box;
}

struct Scal {
  v @0 :Int64;
  xs @1 :List(Int64);
}
EOF

wrap() {
  local n=$1 leaf=$2 open=$3 close=$4
  local i s=""
  for ((i = 0; i < n; i++)); do s+="$open"; done
  s+="$leaf"
  for ((i = 0; i < n; i++)); do s+="$close"; done
  printf '%s' "$s"
}

encode() {
  local prefix=$1 mode=$2 typ=$3 text=$4
  local bin=$prefix/bin/capnp
  local out=$work/out.bin err=$work/err.txt
  local rc
  if [[ $mode == flat ]]; then
    printf '%s\n' "$text" | LD_LIBRARY_PATH="$prefix/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
      "$bin" encode --flat "$work/shapes.capnp" "$typ" >"$out" 2>"$err" && rc=0 || rc=$?
  else
    printf '%s\n' "$text" | LD_LIBRARY_PATH="$prefix/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
      "$bin" encode "$work/shapes.capnp" "$typ" >"$out" 2>"$err" && rc=0 || rc=$?
  fi
  printf '%s %s' "$rc" "$(wc -c <"$out" | tr -d ' ')"
}

expect() {
  local label=$1 got=$2 want=$3
  if [[ $got == "$want" ]]; then
    printf 'ok   %s %s\n' "$label" "$got"
  else
    printf 'FAIL %s got %s want %s\n' "$label" "$got" "$want" >&2
    fail=1
  fi
}

ver140=$(LD_LIBRARY_PATH="$prefix140/lib" "$prefix140/bin/capnp" --version)
ver161=$(LD_LIBRARY_PATH="$prefix161/lib" "$prefix161/bin/capnp" --version)
printf '140 %s\n' "$ver140"
printf '161 %s\n' "$ver161"
[[ $ver140 == *'1.4.0'* ]] || { echo "prefix is not 1.4.0: $ver140" >&2; exit 1; }
[[ $ver161 == *'1.6.1'* ]] || { echo "prefix is not 1.6.1: $ver161" >&2; exit 1; }

leaf63=$(wrap 62 1 '(' ')')
leaf63="(v = $leaf63)"
leaf64=$(wrap 63 1 '(' ')')
leaf64="(v = $leaf64)"
bare64=$(wrap 64 '' '(' ')')
bare65=$(wrap 65 '' '(' ')')

printf 'shape groups text: (v = <62 parentheses around 1>)\n'
printf 'shape parens text: (v = <63 parentheses around 1>)\n'

g140=$(encode "$prefix140" flat Scal "$leaf63")
g161=$(encode "$prefix161" flat Scal "$leaf63")
p140=$(encode "$prefix140" flat Scal "$leaf64")
p161=$(encode "$prefix161" flat Scal "$leaf64")
b140=$(encode "$prefix140" flat Box "$bare64")
b161=$(encode "$prefix161" flat Box "$bare64")
d140=$(encode "$prefix140" flat Box "$bare65")
d161=$(encode "$prefix161" flat Box "$bare65")
gf140=$(encode "$prefix140" framed Scal "$leaf63")
gf161=$(encode "$prefix161" framed Scal "$leaf63")

expect '1.4.0 leaf inside 63 groups flat' "$g140" '0 24'
expect '1.6.1 leaf inside 63 groups flat' "$g161" '0 24'
expect '1.4.0 leaf inside 63 groups framed' "$gf140" '0 32'
expect '1.6.1 leaf inside 63 groups framed' "$gf161" '0 32'
expect '1.4.0 63 parentheses flat' "$p140" '0 24'
expect '1.6.1 63 parentheses flat' "$p161" '1 0'
expect '1.4.0 64 bare groups flat' "$b140" '0 16'
expect '1.6.1 64 bare groups flat' "$b161" '0 16'
expect '1.4.0 65 bare groups flat' "$d140" '0 16'
expect '1.6.1 65 bare groups flat' "$d161" '1 0'

# The accepted leaf must be the same bytes from both compilers.
encode "$prefix140" flat Scal "$leaf63" >/dev/null
cp "$work/out.bin" "$work/a.bin"
encode "$prefix161" flat Scal "$leaf63" >/dev/null
if cmp -s "$work/a.bin" "$work/out.bin"; then
  echo 'ok   flat bytes match for the leaf inside 63 groups'
else
  echo 'FAIL flat bytes differ for the leaf inside 63 groups' >&2
  fail=1
fi

exit "$fail"
