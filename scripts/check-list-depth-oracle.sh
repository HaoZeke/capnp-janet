#!/usr/bin/env bash
# Fail when the list-depth oracle disagrees with Cap'n Proto 1.4.0.
# Exit 77 when that compiler is not the one on PATH.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
if ! command -v capnp >/dev/null 2>&1; then
  echo "SKIP: no capnp" >&2
  exit 77
fi
ver=$(capnp --version || true)
case $ver in
*'1.4.0'*) ;;
*)
  echo "SKIP: capnp is $ver" >&2
  exit 77
  ;;
esac

raw=$(mktemp)
rows=$(mktemp)
inc=$(mktemp)
brows=$(mktemp)
binc=$(mktemp)
sweeps=$(mktemp)
sinc=$(mktemp)
nests=$(mktemp)
ninc=$(mktemp)
copies=$(mktemp)
cinc=$(mktemp)
caps=$(mktemp)
kinc=$(mktemp)
zeros=$(mktemp)
zinc=$(mktemp)
drows=$(mktemp)
dinc=$(mktemp)
trap 'rm -f "$raw" "$rows" "$inc" "$brows" "$binc" "$sweeps" "$sinc" "$nests" "$ninc" "$copies" "$cinc" "$caps" "$kinc" "$zeros" "$zinc" "$drows" "$dinc"' EXIT

"$here/scripts/gen-list-depth.sh" >"$raw"

awk '/^row / { printf "  {\"%s\", %s, %s, %s, %s},\n", $2, $3, $4, $5, $6 }' \
  "$raw" >"$rows"
awk '/^  \{/ { print }' "$here/test/list_depth_oracle.inc" >"$inc"
if ! cmp -s "$rows" "$inc"; then
  echo "list depth oracle disagrees with capnp 1.4.0" >&2
  diff -u "$inc" "$rows" >&2 || true
  exit 1
fi

awk '/^brow / {
  printf "  {%s, %s, %s, %s, %s, %sull, %s, %s},\n", $2, $3, $4, $5, $6, $7, $8, $9
}' "$raw" >"$brows"
awk '/^  \{[0-9]/ { print }' "$here/test/list_depth_bit_oracle.inc" >"$binc"
if ! cmp -s "$brows" "$binc"; then
  echo "bit struct oracle disagrees with capnp 1.4.0" >&2
  diff -u "$binc" "$brows" >&2 | head -80 || true
  exit 1
fi

awk '/^srow / {
  printf "  {%s, %s, %s, %s, %sull, %sull},\n", $2, $3, $4, $5, $6, $7
}' "$raw" >"$sweeps"
awk '/^  \{[0-9]/ { print }' "$here/test/list_depth_sweep_oracle.inc" >"$sinc"
if ! cmp -s "$sweeps" "$sinc"; then
  echo "struct sweep oracle disagrees with capnp 1.4.0" >&2
  diff -u "$sinc" "$sweeps" >&2 || true
  exit 1
fi

awk '/^nrow / {
  printf "  {\"%s\", %s, %s, %s, %s},\n", $2, $3, $4, $5, $6
}' "$raw" >"$nests"
awk '/^  \{/ { print }' "$here/test/list_depth_nest_oracle.inc" >"$ninc"
if ! cmp -s "$nests" "$ninc"; then
  echo "nesting oracle disagrees with capnp 1.4.0" >&2
  diff -u "$ninc" "$nests" >&2 || true
  exit 1
fi

awk '/^crow / {
  w1 = (NF >= 8 ? $8 : "0")
  printf "  {%s, %s, %sull, %s, %s, 0x%sull, 0x%sull},\n", $2, $3, $4, $5, $6, $7, w1
}' "$raw" >"$copies"
awk '/^  \{[0-9]/ { print }' "$here/test/list_depth_copy_oracle.inc" >"$cinc"
if ! cmp -s "$copies" "$cinc"; then
  echo "struct copy oracle disagrees with capnp 1.4.0" >&2
  diff -u "$cinc" "$copies" >&2 || true
  exit 1
fi

awk '/^krow / { printf "  {%s, %s, %s},\n", $2, $3, $4 }' "$raw" >"$caps"
awk '/^  \{[0-9]/ { print }' "$here/test/list_depth_cap_oracle.inc" >"$kinc"
if ! cmp -s "$caps" "$kinc"; then
  echo "capability nesting oracle disagrees with capnp 1.4.0" >&2
  diff -u "$kinc" "$caps" >&2 || true
  exit 1
fi

awk '/^zrow / {
  n = $4 + 0
  w0 = (n > 0 ? $5 : "0")
  w1 = (n > 1 ? $6 : "0")
  w2 = (n > 2 ? $7 : "0")
  w3 = (n > 3 ? $8 : "0")
  printf "  {%s, %s, %s, 0x%sull, 0x%sull, 0x%sull, 0x%sull},\n", $2, $3, $4, w0, w1, w2, w3
}' "$raw" >"$zeros"
awk '/^  \{[0-9]/ { print }' "$here/test/list_depth_zero_oracle.inc" >"$zinc"
if ! cmp -s "$zeros" "$zinc"; then
  echo "list root zero-tail oracle disagrees with capnp 1.4.0" >&2
  diff -u "$zinc" "$zeros" >&2 || true
  exit 1
fi

awk '/^drow / { printf "  {%s, %s, %s, %s},\n", $2, $3, $4, $5 }' "$raw" >"$drows"
awk '/^  \{[0-9]/ { print }' "$here/test/list_depth_data_oracle.inc" >"$dinc"
if ! cmp -s "$drows" "$dinc"; then
  echo "composite List(Data) oracle disagrees with capnp 1.4.0" >&2
  diff -u "$dinc" "$drows" >&2 || true
  exit 1
fi
