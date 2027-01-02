#!/usr/bin/env bash
# Dynamic schema, text, JSON, and CLI conversion parity against the official
# capnp tool.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${CAPNP_JANET_BUILD:-$ROOT/build}"
BIN="$BUILD/test_dyn"
CLI="$BUILD/capnp-eval"
SCHEMA="$ROOT/schema/conform.capnp"
PARITY_SCHEMA="$ROOT/schema/parity.capnp"
if [[ ! -x "$BIN" || ! -x "$CLI" ]]; then
  echo "SKIP: dyn tools not built" >&2
  exit 77
fi
if ! command -v capnp >/dev/null 2>&1; then
  echo "SKIP: no capnp CLI" >&2
  exit 77
fi
INC="$(dirname "$(dirname "$(command -v capnp)")")/include"
TMP=$(mktemp -d)
if grep -q 'Wait!' "$ROOT/src/capnp_dyn.c"; then
  echo "encoder still has a scratch comment" >&2
  exit 1
fi
trap 'rm -rf "$TMP"' EXIT

# -o- is the compiler's schema parse: a CodeGeneratorRequest on stdout.
capnp compile -o- "$SCHEMA" >"$TMP/request.bin"
capnp compile -I"$INC" -o- "$PARITY_SCHEMA" >"$TMP/parity_req.bin"
test -s "$TMP/request.bin"
test -s "$TMP/parity_req.bin"

capnp encode "$SCHEMA" Conform >"$TMP/in.bin" <<'EOF'
( flag = false,
  tiny = 3,
  wide = 99,
  ratio = 2.5,
  title = "hi",
  blob = "abc",
  inner = (n = 8, label = "in"),
  buckets = [
    (name = "a", scores = [1, 2]),
    (name = "b", scores = [3])
  ],
  matrix = [["x", "yy"], ["z"]],
  note = "hey",
  meta = (rev = 9, comment = "c") )
EOF
"$BIN" read "$TMP/request.bin" "$TMP/in.bin"
"$BIN" edges "$TMP/request.bin" "$TMP/parity_req.bin"
"$BIN" canon "$TMP/in.bin" "$TMP/official.can"

"$BIN" text-encode "$TMP/request.bin" "$TMP/in.bin" "$TMP/our.txt"
printf '\n' >>"$TMP/our.txt"
capnp decode "$SCHEMA" Conform <"$TMP/in.bin" >"$TMP/official.txt"
cmp "$TMP/our.txt" "$TMP/official.txt"

"$BIN" text-decode "$TMP/request.bin" "$TMP/official.txt" "$TMP/decoded.bin"
"$BIN" canon "$TMP/decoded.bin" "$TMP/decoded.can"
cmp "$TMP/decoded.can" "$TMP/official.can"

"$BIN" json-encode "$TMP/request.bin" "$TMP/in.bin" "$TMP/our.json"
printf '\n' >>"$TMP/our.json"
capnp convert binary:json "$SCHEMA" Conform <"$TMP/in.bin" >"$TMP/official.json"
cmp "$TMP/our.json" "$TMP/official.json"

"$BIN" json-decode "$TMP/request.bin" "$TMP/official.json" "$TMP/from-json.bin"
"$BIN" canon "$TMP/from-json.bin" "$TMP/json-decoded.can"
cmp "$TMP/json-decoded.can" "$TMP/official.can"

# Differential check on Parity schema (every scalar/list type, unions, groups,
# defaults, generics, $Json annotations, non-finite floats, 64-bit ints, UTF-8).
cat >"$TMP/parity.txt" <<'EOF'
( vVoid = void,
  vBool = false,
  vI8 = -128,
  vI16 = -32768,
  vI32 = -2147483648,
  vI64 = -9223372036854775808,
  vU8 = 255,
  vU16 = 65535,
  vU32 = 4294967295,
  vU64 = 18446744073709551615,
  vF32 = inf,
  vF64 = -inf,
  vText = "café\t\n\r\"\\\x01",
  vData = "\x00\x7f\x80\xff",
  vEnum = green,
  vStruct = (x = -1, y = 2),
  lVoid = [void, void],
  lBool = [true, false, true, true, false, false, true, false, true],
  lI8 = [-128, 0, 127],
  lI16 = [-32768, 0, 32767],
  lI32 = [-2147483648, 0, 2147483647],
  lI64 = [-9223372036854775808, 0, 9223372036854775807],
  lU8 = [0, 128, 255],
  lU16 = [0, 32768, 65535],
  lU32 = [0, 3000000000, 4294967295],
  lU64 = [0, 9007199254740993, 18446744073709551615],
  lF32 = [0, 1.5, inf, -inf, nan],
  lF64 = [0, 1e306, inf, -inf, nan],
  lText = ["", "a\"b", "line\nnext"],
  lData = [0x"00 ff", "xyz"],
  lEnum = [red, green, blue],
  lStruct = [(x = 1, y = 2), (x = 3, y = 4)],
  lNested = [[(x = 5, y = 6)], []],
  renamed = "hello_json",
  b64Data = "fred",
  hexData = "plugh",
  flatGroup = (alpha = 11, beta = "twelve"),
  discUnion = (optB = (bNum = 99)),
  valUnion = (vNum = 1234),
  voidUnion = (none = void),
  extDisc = (flat = (subName = "sub", subCode = 42)),
  rawJson = (array = [(number = 12.5), (string = "raw"), (object = [(name = "k", value = (boolean = true))]), (null = void)]),
  boxedText = (value = "in_box"),
  paired = (left = "data_left", right = [10, 20, 30]),
  nestedBox = (value = (value = (x = 9, y = 8))),
  uCount = 12345678901234567890 )
EOF

capnp encode -I"$INC" "$PARITY_SCHEMA" Parity <"$TMP/parity.txt" >"$TMP/parity.bin"
"$CLI" encode -I"$INC" "$PARITY_SCHEMA" Parity <"$TMP/parity.txt" >"$TMP/our_parity.bin"
capnp convert binary:canonical <"$TMP/parity.bin" >"$TMP/parity.can"
"$CLI" convert binary:canonical <"$TMP/our_parity.bin" >"$TMP/our_parity.can"
cmp "$TMP/parity.can" "$TMP/our_parity.can"

for fmt in binary packed flat flat-packed canonical text json; do
  capnp convert -I"$INC" "binary:$fmt" "$PARITY_SCHEMA" Parity <"$TMP/parity.bin" >"$TMP/ref.$fmt"
  "$CLI" convert -I"$INC" "binary:$fmt" "$PARITY_SCHEMA" Parity <"$TMP/parity.bin" >"$TMP/our.$fmt"
  cmp "$TMP/ref.$fmt" "$TMP/our.$fmt"
done

for fmt in text json; do
  capnp convert --short -I"$INC" "binary:$fmt" "$PARITY_SCHEMA" Parity <"$TMP/parity.bin" >"$TMP/ref.short.$fmt"
  "$CLI" convert --short -I"$INC" "binary:$fmt" "$PARITY_SCHEMA" Parity <"$TMP/parity.bin" >"$TMP/our.short.$fmt"
  cmp "$TMP/ref.short.$fmt" "$TMP/our.short.$fmt"
done

for from in binary packed flat flat-packed canonical text json; do
  "$CLI" convert -I"$INC" "$from:canonical" "$PARITY_SCHEMA" Parity <"$TMP/ref.$from" >"$TMP/from_$from.can"
  cmp "$TMP/from_$from.can" "$TMP/parity.can"
done

# Generic root type on CLI
capnp convert --short -I"$INC" text:json "$PARITY_SCHEMA" 'Box(Text)' <<< '(value = "generic_root")' >"$TMP/ref_box.json"
"$CLI" convert --short -I"$INC" text:json "$PARITY_SCHEMA" 'Box(Text)' <<< '(value = "generic_root")' >"$TMP/our_box.json"
cmp "$TMP/ref_box.json" "$TMP/our_box.json"

# Also verify negative zero (-0.0) in initial text encode matches capnp encode
capnp encode -I"$INC" "$PARITY_SCHEMA" Parity <<< '(lF32 = [-0.0], lF64 = [-0.0])' >"$TMP/negz_ref.bin"
"$CLI" encode -I"$INC" "$PARITY_SCHEMA" Parity <<< '(lF32 = [-0.0], lF64 = [-0.0])' >"$TMP/negz_our.bin"
cmp "$TMP/negz_ref.bin" "$TMP/negz_our.bin"

# More than 64 list elements makes both length tables grow twice. A
# failed growth must not free a block the list still owns.
scores=$(seq -s ', ' 1 70)
capnp encode "$SCHEMA" Conform >"$TMP/grow.bin" <<EOF
( flag = false,
  tiny = 1,
  wide = 1,
  ratio = 1,
  title = "t",
  blob = "b",
  inner = (n = 1, label = "l"),
  buckets = [(name = "a", scores = [$scores])],
  matrix = [["x"]],
  note = "n",
  meta = (rev = 1, comment = "c") )
EOF
"$BIN" grow "$TMP/request.bin" "$TMP/grow.bin"

# A repeated text field keeps the last value, matching C++ 1.6.1.
capnp encode "$SCHEMA" Conform >"$TMP/duptxt-ref.bin" <<'EOF'
(tiny = 1, tiny = 2)
EOF
"$CLI" encode "$SCHEMA" Conform >"$TMP/duptxt-our.bin" <<'EOF'
(tiny = 1, tiny = 2)
EOF
cmp "$TMP/duptxt-ref.bin" "$TMP/duptxt-our.bin"
"$BIN" canon "$TMP/duptxt-ref.bin" "$TMP/duptxt-ref.can"
"$BIN" canon "$TMP/duptxt-our.bin" "$TMP/duptxt-our.can"
cmp "$TMP/duptxt-ref.can" "$TMP/duptxt-our.can"
capnp decode "$SCHEMA" Conform <"$TMP/duptxt-our.bin" | grep -q 'tiny = 2'
"$BIN" reject "$TMP/request.bin" Conform text '(nope = 1)' nope
# A repeated JSON name keeps the last value, matching capnp 1.6.1.
# Unknown names stay ignored, so a repeated unknown name is not an error.
printf '%s\n' '{"nope":1,"nope":2}' >"$TMP/dup-unk.json"
"$BIN" json-decode "$TMP/request.bin" "$TMP/dup-unk.json" "$TMP/dup-unk.bin"
printf '%s\n' '{"vI8":1,"vI8":2}' | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dup-ref.bin"
printf '%s\n' '{"vI8":1,"vI8":2}' | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dup-our.bin"
"$BIN" canon "$TMP/dup-ref.bin" "$TMP/dup-ref.can"
"$BIN" canon "$TMP/dup-our.bin" "$TMP/dup-our.can"
cmp "$TMP/dup-ref.can" "$TMP/dup-our.can"
capnp decode -I"$INC" "$PARITY_SCHEMA" Parity <"$TMP/dup-our.bin" | grep -q 'vI8 = 2'
printf '%s\n' '{"vText":"a","vText":"bb"}' | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupt-ref.bin"
printf '%s\n' '{"vText":"a","vText":"bb"}' | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupt-our.bin"
"$BIN" canon "$TMP/dupt-ref.bin" "$TMP/dupt-ref.can"
"$BIN" canon "$TMP/dupt-our.bin" "$TMP/dupt-our.can"
cmp "$TMP/dupt-ref.can" "$TMP/dupt-our.can"
# An empty list between two text values must survive a tail reclaim.
# Binary, canonical, text, and JSON match capnp 1.6.1, which accepts a
# zero-word list aimed at the segment end.
empty_list() {
  local json="$1" name="$2"
  printf '%s\n' "$json" | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/$name-ref.bin"
  printf '%s\n' "$json" | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/$name-our.bin"
  cmp "$TMP/$name-ref.bin" "$TMP/$name-our.bin"
  "$BIN" canon "$TMP/$name-ref.bin" "$TMP/$name-ref.can"
  "$BIN" canon "$TMP/$name-our.bin" "$TMP/$name-our.can"
  cmp "$TMP/$name-ref.can" "$TMP/$name-our.can"
  printf '%s\n' "$json" | capnp convert -I"$INC" json:json "$PARITY_SCHEMA" Parity >"$TMP/$name-ref.json"
  printf '%s\n' "$json" | "$CLI" convert -I"$INC" json:json "$PARITY_SCHEMA" Parity >"$TMP/$name-our.json"
  cmp "$TMP/$name-ref.json" "$TMP/$name-our.json"
  printf '%s\n' "$json" | capnp convert -I"$INC" json:text "$PARITY_SCHEMA" Parity >"$TMP/$name-ref.txt"
  printf '%s\n' "$json" | "$CLI" convert -I"$INC" json:text "$PARITY_SCHEMA" Parity >"$TMP/$name-our.txt"
  cmp "$TMP/$name-ref.txt" "$TMP/$name-our.txt"
  capnp decode -I"$INC" "$PARITY_SCHEMA" Parity <"$TMP/$name-our.bin" >/dev/null
}
empty_list '{"vText":"hello world!!!!!","lI32":[],"vText":"a"}' elist
grep -q '"lI32": \[\]' "$TMP/elist-our.json"
empty_list '{"vText":"hello world!!!!!","lText":[],"vText":"a"}' elist-text
empty_list '{"lI64":[1,2,3,4],"lI64":[]}' elist-i64
# JsonCodec decodes each \u unit alone, so surrogates, paired or lone,
# are stored as CESU-8. Bytes match C++ 1.6.1.
for v in '\uD83D\uDE00' '\uD83D' '\uDE00x' 'A\u00e9\uD83D\uDE00'; do
  printf '{"vText":"%s"}\n' "$v" | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/surr-ref.bin"
  printf '{"vText":"%s"}\n' "$v" | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/surr-our.bin"
  cmp "$TMP/surr-ref.bin" "$TMP/surr-our.bin"
done
printf '%s\n' '{"uNote":"first","uNote":"second"}' | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupu-ref.bin"
printf '%s\n' '{"uNote":"first","uNote":"second"}' | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupu-our.bin"
"$BIN" canon "$TMP/dupu-ref.bin" "$TMP/dupu-ref.can"
"$BIN" canon "$TMP/dupu-our.bin" "$TMP/dupu-our.can"
cmp "$TMP/dupu-ref.can" "$TMP/dupu-our.can"
# Switching arms selects the last one and leaves the previous arm
# reachable. Raw and canonical bytes match C++ 1.6.1.
printf '%s\n' '{"uNote":"first","uCount":9}' | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupa-ref.bin"
printf '%s\n' '{"uNote":"first","uCount":9}' | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupa-our.bin"
cmp "$TMP/dupa-ref.bin" "$TMP/dupa-our.bin"
"$BIN" canon "$TMP/dupa-ref.bin" "$TMP/dupa-ref.can"
"$BIN" canon "$TMP/dupa-our.bin" "$TMP/dupa-our.can"
cmp "$TMP/dupa-ref.can" "$TMP/dupa-our.can"
capnp decode -I"$INC" "$PARITY_SCHEMA" Parity <"$TMP/dupa-our.bin" | grep -q 'uCount = 9'
grep -a -q first "$TMP/dupa-our.bin"
capnp encode -I"$INC" "$PARITY_SCHEMA" Parity >"$TMP/dupat-ref.bin" <<'EOF'
(uNote = "first", uCount = 9)
EOF
"$CLI" encode -I"$INC" "$PARITY_SCHEMA" Parity >"$TMP/dupat-our.bin" <<'EOF'
(uNote = "first", uCount = 9)
EOF
cmp "$TMP/dupat-ref.bin" "$TMP/dupat-our.bin"
"$BIN" canon "$TMP/dupat-ref.bin" "$TMP/dupat-ref.can"
"$BIN" canon "$TMP/dupat-our.bin" "$TMP/dupat-our.can"
cmp "$TMP/dupat-ref.can" "$TMP/dupat-our.can"
printf '%s\n' '{"valUnion":"vTxt","v_payload":"a","v_payload":"zz"}' | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupv-ref.bin"
printf '%s\n' '{"valUnion":"vTxt","v_payload":"a","v_payload":"zz"}' | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupv-our.bin"
"$BIN" canon "$TMP/dupv-ref.bin" "$TMP/dupv-ref.can"
"$BIN" canon "$TMP/dupv-our.bin" "$TMP/dupv-our.can"
cmp "$TMP/dupv-ref.can" "$TMP/dupv-our.can"
"$BIN" reject "$TMP/request.bin" Conform text '(tiny = 1) junk' junk
"$BIN" reject "$TMP/request.bin" Conform json '{"tiny":"abc"}' 'bad value for field tiny: "abc"'
"$BIN" reject "$TMP/request.bin" Conform json '{"tiny":999}' 'bad value for field tiny: 999'
"$BIN" reject "$TMP/request.bin" Conform json '{"tiny":1.5}' 'bad value for field tiny: 1.5'
"$BIN" reject "$TMP/request.bin" Conform json '{"inner":1}' 'bad value for field inner: 1'
"$BIN" reject "$TMP/request.bin" Conform json '{"buckets":[{"scores":["no"]}]}' 'bad value for field scores: "no"'
printf '%s\n' '{"tiny":1,"nope":9}' >"$TMP/unk.json"
"$BIN" json-decode "$TMP/request.bin" "$TMP/unk.json" "$TMP/unk.bin"

cat >"$TMP/u.capnp" <<'EOF'
@0x9a8b7c6d5e4f3012;
using Json = import "/capnp/compat/json.capnp";
struct U $Json.discriminator(name = "kind", valueName = "payload") {
  union {
    a @0 :Void;
    b @1 :UInt32;
  }
  extra @2 :Text;
}
EOF
capnp compile -I"$INC" -o- "$TMP/u.capnp" >"$TMP/u_req.bin"
"$BIN" disc "$TMP/u_req.bin" ok
"$BIN" disc "$TMP/u_req.bin" oob
"$BIN" disc "$TMP/u_req.bin" huge

# A discriminator tag clears only the chosen arm. The previous arm
# stays reachable, matching Builder::clear.
cat >"$TMP/utag.capnp" <<'EOF'
@0x9a8b7c6d5e4f3013;
using Json = import "/capnp/compat/json.capnp";
struct UTag $Json.discriminator(name = "kind") {
  union {
    note @0 :Text;
    count @1 :UInt32;
  }
}
EOF
printf '%s\n' '{"note":"first","kind":"count"}' | capnp convert -I"$INC" json:binary "$TMP/utag.capnp" UTag >"$TMP/utag-ref.bin"
printf '%s\n' '{"note":"first","kind":"count"}' | "$CLI" convert -I"$INC" json:binary "$TMP/utag.capnp" UTag >"$TMP/utag-our.bin"
cmp "$TMP/utag-ref.bin" "$TMP/utag-our.bin"
"$BIN" canon "$TMP/utag-ref.bin" "$TMP/utag-ref.can"
"$BIN" canon "$TMP/utag-our.bin" "$TMP/utag-our.can"
cmp "$TMP/utag-ref.can" "$TMP/utag-our.can"
grep -a -q first "$TMP/utag-our.bin"
capnp decode -I"$INC" "$TMP/utag.capnp" UTag <"$TMP/utag-our.bin" | grep -q 'count = 0'

# A repeated struct that omits a defaulted field must not keep the
# previous field. The same reuse must not leak a shrunk tail text into
# a later struct.
printf '%s\n' '{"vStruct":{"x":1,"y":2},"vStruct":{"x":9}}' | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupst-ref.bin"
printf '%s\n' '{"vStruct":{"x":1,"y":2},"vStruct":{"x":9}}' | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupst-our.bin"
cmp "$TMP/dupst-ref.bin" "$TMP/dupst-our.bin"
"$BIN" canon "$TMP/dupst-ref.bin" "$TMP/dupst-ref.can"
"$BIN" canon "$TMP/dupst-our.bin" "$TMP/dupst-our.can"
cmp "$TMP/dupst-ref.can" "$TMP/dupst-our.can"
capnp encode -I"$INC" "$PARITY_SCHEMA" Parity >"$TMP/dupstt-ref.bin" <<'EOF'
(vStruct = (x = 1, y = 2), vStruct = (x = 9))
EOF
"$CLI" encode -I"$INC" "$PARITY_SCHEMA" Parity >"$TMP/dupstt-our.bin" <<'EOF'
(vStruct = (x = 1, y = 2), vStruct = (x = 9))
EOF
cmp "$TMP/dupstt-ref.bin" "$TMP/dupstt-our.bin"
printf '%s\n' '{"lStruct":[{"x":1,"y":2}],"lStruct":[{"x":5}]}' | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupls-ref.bin"
printf '%s\n' '{"lStruct":[{"x":1,"y":2}],"lStruct":[{"x":5}]}' | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupls-our.bin"
cmp "$TMP/dupls-ref.bin" "$TMP/dupls-our.bin"
capnp encode -I"$INC" "$PARITY_SCHEMA" Parity >"$TMP/duplst-ref.bin" <<'EOF'
(lStruct = [(x = 1, y = 2)], lStruct = [(x = 5)])
EOF
"$CLI" encode -I"$INC" "$PARITY_SCHEMA" Parity >"$TMP/duplst-our.bin" <<'EOF'
(lStruct = [(x = 1, y = 2)], lStruct = [(x = 5)])
EOF
cmp "$TMP/duplst-ref.bin" "$TMP/duplst-our.bin"
printf '%s\n' '{"uNote":"ABCD1234EFGH5678","uNote":"","vStruct":{}}' | capnp convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupsh-ref.bin"
printf '%s\n' '{"uNote":"ABCD1234EFGH5678","uNote":"","vStruct":{}}' | "$CLI" convert -I"$INC" json:binary "$PARITY_SCHEMA" Parity >"$TMP/dupsh-our.bin"
cmp "$TMP/dupsh-ref.bin" "$TMP/dupsh-our.bin"
capnp encode -I"$INC" "$PARITY_SCHEMA" Parity >"$TMP/dupsht-ref.bin" <<'EOF'
(uNote = "ABCD1234EFGH5678", uNote = "", vStruct = ())
EOF
"$CLI" encode -I"$INC" "$PARITY_SCHEMA" Parity >"$TMP/dupsht-our.bin" <<'EOF'
(uNote = "ABCD1234EFGH5678", uNote = "", vStruct = ())
EOF
cmp "$TMP/dupsht-ref.bin" "$TMP/dupsht-our.bin"

# JSON decodes a non-flattened group and a named union into a
# temporary and keeps only the active arm. Text stays in place.
cat >"$TMP/grp.capnp" <<'EOF'
@0x9a8b7c6d5e4f3099;
using Json = import "/capnp/compat/json.capnp";
struct Wrap {
  grp :group {
    union {
      guText @0 :Text;
      guNum @1 :UInt32;
    }
    plain @2 :UInt16;
  }
  discTag :union $Json.discriminator(name = "tag") {
    dText @3 :Text;
    dNum @4 :UInt32;
  }
}
EOF
printf '%s\n' '{"grp":{"guText":"first","guNum":9}}' | capnp convert -I"$INC" json:binary "$TMP/grp.capnp" Wrap >"$TMP/grp-ref.bin"
printf '%s\n' '{"grp":{"guText":"first","guNum":9}}' | "$CLI" convert -I"$INC" json:binary "$TMP/grp.capnp" Wrap >"$TMP/grp-our.bin"
cmp "$TMP/grp-ref.bin" "$TMP/grp-our.bin"
"$BIN" canon "$TMP/grp-ref.bin" "$TMP/grp-ref.can"
"$BIN" canon "$TMP/grp-our.bin" "$TMP/grp-our.can"
cmp "$TMP/grp-ref.can" "$TMP/grp-our.can"
printf '%s\n' '{"discTag":{"dText":"first","tag":"dNum"}}' | capnp convert -I"$INC" json:binary "$TMP/grp.capnp" Wrap >"$TMP/ntag-ref.bin"
printf '%s\n' '{"discTag":{"dText":"first","tag":"dNum"}}' | "$CLI" convert -I"$INC" json:binary "$TMP/grp.capnp" Wrap >"$TMP/ntag-our.bin"
cmp "$TMP/ntag-ref.bin" "$TMP/ntag-our.bin"
"$BIN" canon "$TMP/ntag-ref.bin" "$TMP/ntag-ref.can"
"$BIN" canon "$TMP/ntag-our.bin" "$TMP/ntag-our.can"
cmp "$TMP/ntag-ref.can" "$TMP/ntag-our.can"
printf '%s\n' '{"grp":{"plain":4,"guText":"keep","guNum":3}}' | capnp convert -I"$INC" json:binary "$TMP/grp.capnp" Wrap >"$TMP/gplain-ref.bin"
printf '%s\n' '{"grp":{"plain":4,"guText":"keep","guNum":3}}' | "$CLI" convert -I"$INC" json:binary "$TMP/grp.capnp" Wrap >"$TMP/gplain-our.bin"
cmp "$TMP/gplain-ref.bin" "$TMP/gplain-our.bin"
capnp encode -I"$INC" "$TMP/grp.capnp" Wrap >"$TMP/gtxt-ref.bin" <<'EOF'
(grp = (guText = "first", guNum = 9))
EOF
"$CLI" encode -I"$INC" "$TMP/grp.capnp" Wrap >"$TMP/gtxt-our.bin" <<'EOF'
(grp = (guText = "first", guNum = 9))
EOF
cmp "$TMP/gtxt-ref.bin" "$TMP/gtxt-our.bin"
# A group that holds a composite list must keep the element size
# capnp convert builds. A trimmed copy is shorter.
printf '%s\n' '{"call":{"op":"multiply","params":[{"literal":2},{"literal":3}]}}' | capnp convert -I"$INC" json:binary "$ROOT/schema/calculator.capnp" Expression >"$TMP/expr-ref.bin"
printf '%s\n' '{"call":{"op":"multiply","params":[{"literal":2},{"literal":3}]}}' | "$CLI" convert -I"$INC" json:binary "$ROOT/schema/calculator.capnp" Expression >"$TMP/expr-our.bin"
cmp "$TMP/expr-ref.bin" "$TMP/expr-our.bin"

# A second discriminator tag is an error. A single tag still matches,
# and a repeated ordinary field still keeps the last value.
set +e
printf '%s\n' '{"u_tag":"optA","aVal":"x","u_tag":"b_tag","bNum":9}' | capnp convert -I"$INC" json:binary "$ROOT/schema/parity.capnp" Parity >"$TMP/duptag-ref.bin" 2>"$TMP/duptag-ref.err"
ref=$?
printf '%s\n' '{"u_tag":"optA","aVal":"x","u_tag":"b_tag","bNum":9}' | "$CLI" convert -I"$INC" json:binary "$ROOT/schema/parity.capnp" Parity >"$TMP/duptag-our.bin" 2>"$TMP/duptag-our.err"
our=$?
set -e
test "$ref" -ne 0
test "$our" -ne 0
test ! -s "$TMP/duptag-ref.bin"
test ! -s "$TMP/duptag-our.bin"
printf '%s\n' '{"u_tag":"b_tag","bNum":9}' | capnp convert -I"$INC" json:binary "$ROOT/schema/parity.capnp" Parity >"$TMP/onetag-ref.bin"
printf '%s\n' '{"u_tag":"b_tag","bNum":9}' | "$CLI" convert -I"$INC" json:binary "$ROOT/schema/parity.capnp" Parity >"$TMP/onetag-our.bin"
cmp "$TMP/onetag-ref.bin" "$TMP/onetag-our.bin"

# One loader evaluates a 65536 word const 400 times. Each call reads
# 65536 words of the request, so a counter kept across calls would pass
# the 8 Mi word traversal limit at call 128. capnp has no such limit.
{
  echo '@0xe4a8c0ffee2600b4;'
  echo 'struct Big { x @0 :List(UInt64); n @1 :UInt32; }'
  printf 'const big :Big = (x = [%s7], n = 3);\n' "$(printf '7,%.0s' $(seq 65535))"
} >"$TMP/bigconst.capnp"
capnp compile -o- "$TMP/bigconst.capnp" >"$TMP/bigconst.bin"
"$BIN" repeat "$TMP/bigconst.bin" big 400

# The load of a 4500000 word const and one evaluation of it each read
# about 4500000 words, under the 8 Mi word limit apart but over it
# together. capnp evaluates it from the copy SchemaLoader made at load.
head -c 36000000 /dev/zero >"$TMP/blob4.bin"
{
  echo '@0xe4a8c0ffee2600b5;'
  echo 'struct Box { d @0 :Data; }'
  echo 'const box :Box = (d = embed "blob4.bin");'
} >"$TMP/blobconst.capnp"
capnp compile -o- "$TMP/blobconst.capnp" >"$TMP/blobconst.bin"
capnp eval -obinary "$TMP/blobconst.capnp" box >"$TMP/blobconst-ref.bin"
"$BIN" repeat "$TMP/blobconst.bin" box 2 "$TMP/blobconst-our.bin"
cmp "$TMP/blobconst-ref.bin" "$TMP/blobconst-our.bin"
rm -f "$TMP/blob4.bin" "$TMP/blobconst"*

# capnp-eval reads the request it compiled with the 1 Gi word limit of
# capnpc-c++, so a 9437184 word request loads, as it does in capnp.
head -c 75497472 /dev/zero >"$TMP/blob9.bin"
{
  echo '@0xe4a8c0ffee2600b6;'
  echo 'struct Root { n @0 :UInt32; }'
  echo 'const blob :Data = embed "blob9.bin";'
} >"$TMP/bigreq.capnp"
echo '(n = 7)' | capnp convert text:binary "$TMP/bigreq.capnp" Root >"$TMP/bigreq-ref.bin"
echo '(n = 7)' | "$CLI" convert text:binary "$TMP/bigreq.capnp" Root >"$TMP/bigreq-our.bin"
cmp "$TMP/bigreq-ref.bin" "$TMP/bigreq-our.bin"
rm -f "$TMP/blob9.bin" "$TMP/bigreq"*

# A failed allocation during a load gives CAPNP_ERR_ALLOC or the same
# result as the load without it, never a load that drops a rejection.
"$BIN" oom-load "$TMP/request.bin" "$TMP/parity_req.bin" \
  "$ROOT"/test/fixtures/schema-parity/*.bin "$ROOT"/test/fixtures/schema-crafted/*.bin

# The same holds for a JSON or text encode, including the read of a
# generic type name and the flattened fields of a JSON encode.
"$BIN" oom-call "$TMP/parity_req.bin" 'Box(Pair(Point, Text))' \
  '{"value":{"left":{"x":1},"right":"r"}}'
"$BIN" oom-call "$TMP/parity_req.bin" Parity \
  '{"vText":"t","lStruct":[{"x":1}],"lNested":[[{"y":2}]],"fg.alpha":3,"beta_key":"b","vEnum":"emerald"}'
"$BIN" oom-call "$TMP/request.bin" Conform \
  '{"title":"hi","buckets":[{"name":"a","scores":[1,2]}],"matrix":[["x"]]}'

# Annotation lists that are not composite are read as struct lists, as
# JsonCodec::handleByAnnotation in capnp 1.6.1 reads them. With these
# requests 1.6.1 encodes {"d":"AQI="}, {"d":[1,2]} and {"e":"aa"}, drops
# the unknown member "zz", and rejects the enumerant "zz".
CRAFTED="$ROOT/test/fixtures/schema-crafted"

# A member list that is a void list of 2^29 - 1 elements fails on the
# traversal limit before any member is read, as 1.6.1 fails in
# totalSize(). Reading each element takes seconds and fails the limit.
if command -v timeout >/dev/null; then
  timeout 2 "$BIN" json-trip "$CRAFTED/fields-void-huge.bin" S '{}' \
    "load-error:Exceeded message traversal limit.  See capnp::ReaderOptions."
fi

# A segment table that claims more words than the input holds is refused
# before any node is read. 1.6.1 refuses each one too, but it reads later
# segments lazily, so its error can name a pointer or the traversal limit
# first, or "Premature EOF".
for t in table first later; do
  "$BIN" json-trip "$ROOT/test/fixtures/schema-damage/truncated-$t.frame" S '{}' "load-error:"
done

# A field whose union tag is neither slot nor group has no type for
# 1.6.1 to validate, so a bad List element type under it still loads.
# Field::getType of that field reaches KJ_UNREACHABLE, which the JSON
# handler walk and the text codec both call.
UNREACHABLE='Supposedly-unreachable branch executed.'
"$BIN" json-trip "$CRAFTED/field-unknown-which-list-elem-eight-list.bin" S '{}' "error:$UNREACHABLE"
"$BIN" json-trip "$CRAFTED/field-unknown-which-offset.bin" S '{}' "error:$UNREACHABLE"
"$BIN" json-trip "$ROOT/test/fixtures/schema-damage/field-unknown-which.bin" All '{}' "error:$UNREACHABLE"
for h in damage025-19cd8958704e damage003-67a702b13c8b damage003-936d82383684 damage059-e15dbd7d22bc; do
  "$BIN" json-trip "$ROOT/test/fixtures/schema-damage/$h.bin" All '{}' "error:$UNREACHABLE"
done
# 1.6.1 reads the Text or Data default of a field on each get, so a
# default it cannot read fails each call that gets the field.
NONLIST='expected ref->kind() == WirePointer::LIST [0 == 1]; Schema mismatch: Message contains non-list pointer where'
NONBYTE="expected ref->listRef.elementSize() == ElementSize::BYTE [(can't stringify) == (can't stringify)]; Schema mismatch: Message contains list pointer of non-bytes where"
"$BIN" json-trip "$CRAFTED/text-default-struct.bin" S '{}' '{}'
"$BIN" json-trip "$CRAFTED/text-default-struct.bin" S '{"x":"a"}' "encode-error:$NONLIST text was expected."
"$BIN" json-trip "$CRAFTED/text-default-eight-list.bin" S '{"x":"a"}' "encode-error:$NONBYTE text was expected."
"$BIN" json-trip "$CRAFTED/data-default-struct.bin" S '{"x":[97]}' "encode-error:$NONLIST data was expected."
"$BIN" json-trip "$CRAFTED/data-default-eight-list.bin" S '{}' '{}'
"$BIN" json-trip "$ROOT/test/fixtures/schema-damage/text-default-damaged.bin" All '{"i32":5}' \
  '{"v": null, "b": false, "i8": 0, "i16": 0, "i32": 5, "i64": "0", "u8": 0, "u16": 0, "u32": 0, "u64": "0", "f32": 0, "f64": 0, "e": "red", "un": {"none": null}, "g": {"p": "0", "q": 0}, "dflt": 42, "df": 1.5, "db": true, "de": "blue"}'
"$BIN" json-trip "$ROOT/test/fixtures/schema-damage/text-default-damaged.bin" All '{"t":"x"}' "encode-error:$NONLIST text was expected."
"$BIN" json-trip "$CRAFTED/data-default-eight-list.bin" S '{"x":[97]}' "encode-error:$NONBYTE data was expected."
"$BIN" json-trip "$CRAFTED/field-ann-eight-base64.bin" S '{"d":"AQI="}' '{"d": "AQI="}'
"$BIN" json-trip "$CRAFTED/field-ann-ptr-name.bin" S '{"d":[1,2]}' '{"d": [1, 2]}'
"$BIN" json-trip "$CRAFTED/field-ann-ptr-name.bin" S '{"zz":[1,2]}' '{}'
"$BIN" json-trip "$CRAFTED/enumerant-ann-ptr-name.bin" S '{"e":"aa"}' '{"e": "aa"}'
"$BIN" json-trip "$CRAFTED/enumerant-ann-ptr-name.bin" S '{"e":"zz"}' error

# JsonCodec in capnp 1.6.1 reads the JSON annotations of every type a
# call reaches before it converts anything. A read that fails there fails
# the call with the reader error. These requests load in 1.6.1 too.
NEED_LIST="expected ref->kind() == WirePointer::LIST [0 == 1]; Schema mismatch: Message contains non-list pointer where list pointer was expected."
NEED_STRUCT="expected ref->kind() == WirePointer::STRUCT [1 == 0]; Schema mismatch: Message contains non-struct pointer where struct pointerwas expected."
NEED_TEXT="expected ref->kind() == WirePointer::LIST [0 == 1]; Schema mismatch: Message contains non-list pointer where text was expected."
BIT_LIST="Found bit list where struct list was expected; upgrading boolean lists to structs is no longer supported."
for c in field-anns-struct:NEED_LIST field-anns-bit:BIT_LIST \
  field-name-valtext:NEED_STRUCT field-name-ptr0struct:NEED_TEXT \
  field-flatten-ptr0text:NEED_STRUCT node-anns-struct:NEED_LIST \
  node-disc-optname-struct:NEED_TEXT enumerant-anns-struct:NEED_LIST \
  enumerant-name-valtext:NEED_STRUCT; do
  want=${c##*:}
  "$BIN" json-trip "$CRAFTED/json-${c%%:*}.bin" S '{"e":"aa"}' "error:${!want}"
done
# A $Json.name with a null value names the enumerant "", and a
# $Json.flatten value is read as FlattenOptions whatever its union member.
"$BIN" json-trip "$CRAFTED/json-enumerant-name-null.bin" S '{"e":"aa"}' error
"$BIN" json-trip "$CRAFTED/json-field-flatten-void.bin" S '{"p_n":3,"e":"aa"}' '{"p_n": 3, "e": "aa"}'

# JsonCodec in 1.6.1 checks the field of a $Json.discriminator, base64 or
# hex annotation when it reads the annotation, in annotation order.
B64_DATA="expected field.getType().isData(); only Data can be marked for base64 encoding"
HEX_DATA="expected field.getType().isData(); only Data can be marked for hex encoding"
"$BIN" json-trip "$CRAFTED/json-field-disc-data.bin" S '{"e":"aa"}' \
  "error:expected fieldProto.isGroup(); only unions can have discriminator"
"$BIN" json-trip "$CRAFTED/json-field-base64-struct.bin" S '{"e":"aa"}' "error:$B64_DATA"
"$BIN" json-trip "$CRAFTED/json-field-hex-struct.bin" S '{"e":"aa"}' "error:$HEX_DATA"
cat >"$TMP/jsonchk.capnp" <<'EOF'
@0xe4a8c0ffee2600b5;
using Json = import "/capnp/compat/json.capnp";
struct B64Text { t @0 :Text $Json.base64; }
struct HexList { l @0 :List(UInt8) $Json.hex; }
struct HexAny { a @0 :AnyPointer $Json.hex; }
struct B64Data { a @0 :Data $Json.base64; }
struct Inner { x @0 :UInt32; }
struct FlatThenB64 { p @0 :Inner $Json.flatten() $Json.base64; }
struct B64ThenFlat { p @0 :Text $Json.base64 $Json.flatten(); }
struct G(T) { a @0 :T $Json.base64; }
struct UseGData { g @0 :G(Data); }
struct UseGText { g @0 :G(Text); }
struct Nested { n @0 :B64Text; }
EOF
for c in B64Text:B64_DATA HexList:HEX_DATA HexAny:HEX_DATA B64Data: \
  FlatThenB64:B64_DATA B64ThenFlat:B64_DATA UseGData: UseGText:B64_DATA \
  Nested:B64_DATA; do
  want=${c##*:}
  got=$(printf '{}\n' | "$CLI" convert -I"$INC" json:binary "$TMP/jsonchk.capnp" "${c%%:*}" 2>&1 >/dev/null || true)
  if [ -n "$want" ]; then want="capnp-eval: ${!want}"; fi
  if [ "$got" != "$want" ]; then
    echo "jsonchk ${c%%:*}: got '$got', want '$want'" >&2
    exit 1
  fi
done

# Of 2 struct nodes with 1 id, 1.6.1 keeps the one with more fields,
# whichever comes first.
"$BIN" json-trip "$CRAFTED/dup-older.bin" S '{"f0":1,"f1":5}' '{"f0": 1, "f1": 5}'
"$BIN" json-trip "$CRAFTED/dup-newer.bin" S '{"f0":1,"f1":5}' '{"f0": 1, "f1": 5}'

# Members are checked for a duplicate name or code order in 1 pass.
# 1.6.1 loads these requests, which hold 8000 fields, 8000 enumerants
# and 4000 methods.
if command -v python3 >/dev/null; then
  for c in many-fields many-enumerants many-methods; do
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write $c "$TMP/$c.bin"
    "$BIN" json-trip "$TMP/$c.bin" S '{}' '{}'
  done
fi

# Each request holds 64000 or more structs or consts, and 1.6.1 loads
# each in under 4 seconds. The limit fails a load that scans the
# structs or nodes per lookup.
if command -v python3 >/dev/null && command -v timeout >/dev/null; then
  for c in many-groups many-consts many-structs many-after-orphan; do
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write $c "$TMP/$c.bin"
    timeout 60 "$BIN" json-trip "$TMP/$c.bin" S '{}' '{}'
  done
fi

# Annotation reads at load are free, as 1.6.1 reads them from its
# unchecked copy. With 300 aliased $Json.name annotations on each field,
# 1.6.1 loads 3964 fields and fails 3965 on the traversal limit.
if command -v python3 >/dev/null; then
  python3 "$ROOT/scripts/gen-schema-crafted.py" --write ann-alias-json-3964 "$TMP/aa1.bin"
  python3 "$ROOT/scripts/gen-schema-crafted.py" --write ann-alias-json-3965 "$TMP/aa2.bin"
  "$BIN" json-trip "$TMP/aa1.bin" S '{}' '{}'
  "$BIN" json-trip "$TMP/aa2.bin" S '{}' \
    "load-error:Exceeded message traversal limit.  See capnp::ReaderOptions."
fi

# 1.6.1 copies each node with every object it reaches, read or not, and
# spends the traversal limit on that copy. Each request's nodes share 1
# object of 65536 words: an annotation value of each pointer kind and
# list element size, an annotation list that is a bit list, or a display
# name. 1.6.1 loads 127 nodes and fails 128 on the traversal limit.
if command -v python3 >/dev/null; then
  for c in struct comp void bit byte two four eight ptr text far ann-bits file-name; do
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write alias-$c-127 "$TMP/alias.bin"
    "$BIN" load-time "$TMP/alias.bin" 1 >/dev/null
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write alias-$c-128 "$TMP/alias.bin"
    "$BIN" json-trip "$TMP/alias.bin" S0 '{}' \
      "load-error:Exceeded message traversal limit.  See capnp::ReaderOptions."
  done
fi

# The same alias structs, then a pad that leaves 1.6.1 no traversal limit
# past the last node: 20 enumerants with 8001-byte names, 200 slot fields,
# 2 methods with 1 151-byte name, or a struct type or group scope that
# names an enum with a 152-byte name. The last 2 tails are a group with a
# 152-byte name and the wrong scope, and an enum with that name where a
# struct placeholder stands. The loader reads each name, Type and Value
# once, so each loads or gives the 1.6.1 error, names included, and fails
# on the limit with 1 more pad word. 1.6.1 copies a node before its group
# scope check, so the group fails on the limit up to 8 pad words over too.
if command -v python3 >/dev/null; then
  n150=$(printf 'n%.0s' $(seq 150))
  kind="expected node.which() == expectedKind [2 == 1]; expected a different kind of node for this ID; id = 49153; (uint)expectedKind = 1; (uint)node.which() = 2; node.getDisplayName() = z:$n150"
  e19="e19$(printf 'n%.0s' $(seq 8000))"
  python3 "$ROOT/scripts/gen-schema-crafted.py" --write tail-enum "$TMP/tail.bin"
  "$BIN" json-trip "$TMP/tail.bin" T "{\"e\":\"$e19\"}" "{\"e\": \"$e19\"}"
  python3 "$ROOT/scripts/gen-schema-crafted.py" --write tail-slots "$TMP/tail.bin"
  "$BIN" load-time "$TMP/tail.bin" 1 >/dev/null
  python3 "$ROOT/scripts/gen-schema-crafted.py" --write tail-dup-method "$TMP/tail.bin"
  "$BIN" json-trip "$TMP/tail.bin" T '{}' "load-error:duplicate name; name = m$n150"
  for t in kind scope-kind; do
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write tail-$t "$TMP/tail.bin"
    "$BIN" json-trip "$TMP/tail.bin" T '{}' "load-error:$kind"
  done
  python3 "$ROOT/scripts/gen-schema-crafted.py" --write tail-group-scope "$TMP/tail.bin"
  "$BIN" json-trip "$TMP/tail.bin" T '{}' \
    "load-error:expected loader.isGroupScopeConsistent(node); group node does not belong to the struct that references it"
  python3 "$ROOT/scripts/gen-schema-crafted.py" --write tail-ph-kind "$TMP/tail.bin"
  "$BIN" json-trip "$TMP/tail.bin" T '{}' \
    "load-error:expected node.which() == replacement.which() [1 == 2]; kind of declaration changed"
  for t in enum slots dup-method kind scope-kind group-scope ph-kind group-scope-over8; do
    [ "$t" = group-scope-over8 ] && w=$t || w=$t-over
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write tail-$w "$TMP/tail.bin"
    "$BIN" json-trip "$TMP/tail.bin" T '{}' \
      "load-error:Exceeded message traversal limit.  See capnp::ReaderOptions."
  done
fi

# The id and name indexes take a seed per process. A hostile request
# built against an unseeded hash must load within 4 times the CPU time of
# a plain request of the same size, plus 20 ms for timer noise. CPU time
# leaves out the time other tests hold the core. 1.6.1 loads both in
# about the same time.
if command -v python3 >/dev/null; then
  for p in ids names; do
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write flood-$p \
      "$TMP/flood.bin"
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write plain-$p \
      "$TMP/plain.bin"
    plain=$("$BIN" load-time "$TMP/plain.bin" 3)
    flood=$("$BIN" load-time "$TMP/flood.bin" 3)
    if ((flood > 4 * plain + 20000000)); then
      echo "flood-$p took $flood ns against $plain ns for plain-$p" >&2
      exit 1
    fi
  done
fi

# The same limit holds for 2 more hostile requests. In the first, 25000
# structs share 1 id after 25000 groups that no struct scopes, and the
# plain request gives each struct its own id. In the second, 40000 group
# fields name missing groups under $Json.discriminator, and the plain
# request leaves the annotation out. 1.6.1 loads all 4.
if command -v python3 >/dev/null; then
  for p in pending-groups-dup:pending-groups-plain \
    many-disc-groups:many-groups-40000; do
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write ${p%%:*} \
      "$TMP/flood.bin"
    python3 "$ROOT/scripts/gen-schema-crafted.py" --write ${p##*:} \
      "$TMP/plain.bin"
    plain=$("$BIN" load-time "$TMP/plain.bin" 3)
    flood=$("$BIN" load-time "$TMP/flood.bin" 3)
    if ((flood > 4 * plain + 20000000)); then
      echo "${p%%:*} took $flood ns against $plain ns for ${p##*:}" >&2
      exit 1
    fi
  done
fi

# Each generic level below binds its parameter in 250 more lists.
# A binding past 65535 lists fails the JSON walk like a spent binding
# budget. 1.6.1 keeps a 16-bit list depth that wraps, and it cannot read
# the 9 million word request under its default traversal limit.
"$BIN" json-trip "$CRAFTED/generic-list-chain.bin" R '{}' '{}'
if command -v python3 >/dev/null; then
  python3 "$ROOT/scripts/gen-schema-crafted.py" --write generic-list-chain-wrap "$TMP/wrap.bin"
  "$BIN" json-trip "$TMP/wrap.bin" R '{}' \
    "error:too many generic type bindings for JSON; typeName = g:S262"
fi

# A value nested k source levels in an annotation, a field annotation, a
# field default and a const. 1.6.1 reads the request with the default
# ReaderOptions and loads it into SchemaLoader: the first k of each pair
# loads, and the second fails the nesting limit of 64. `capnp encode`
# compiles in-process with no limit, and capnp-eval encodes the deeper one
# with the same bytes.
nested() {
  local v="(x = 1)" i
  for ((i = 1; i < $1; i++)); do v="(n = $v)"; done
  printf '%s' "$v"
}
for p in ann:59 fieldann:58 default:59 const:60; do
  site=${p%%:*}
  for k in ${p##*:} $((${p##*:} + 1)); do
    v=$(nested "$k")
    {
      printf '@0xd4c4b1d9b1c0a2f0;\nstruct N {\n  n @0 :N;\n  x @1 :Int32;\n}\n'
      printf 'annotation deep(*) :N;\n'
      case $site in
        ann) printf 'struct T $deep(%s) {\n  f @0 :N;\n}\n' "$v" ;;
        fieldann) printf 'struct T {\n  f @0 :N $deep(%s);\n}\n' "$v" ;;
        default) printf 'struct T {\n  f @0 :N = %s;\n}\n' "$v" ;;
        const) printf 'struct T {\n  f @0 :N;\n}\nconst c :N = %s;\n' "$v" ;;
      esac
    } >"$TMP/nest.capnp"
    capnp compile -o- "$TMP/nest.capnp" >"$TMP/nest.bin"
    if ((k == ${p##*:})); then
      "$BIN" json-trip "$TMP/nest.bin" T '{"f":{"x":2}}' '{"f": {"x": 2}}'
    else
      "$BIN" json-trip "$TMP/nest.bin" T '{}' \
        "load-error:expected nestingLimit > 0 [0 > 0]; Message is too deeply-nested."
      echo '(f = (x = 2))' | capnp encode "$TMP/nest.capnp" T >"$TMP/nest.ref"
      echo '(f = (x = 2))' | "$CLI" encode "$TMP/nest.capnp" T >"$TMP/nest.out"
      cmp "$TMP/nest.ref" "$TMP/nest.out"
    fi
  done
done

echo "ok dyn"
