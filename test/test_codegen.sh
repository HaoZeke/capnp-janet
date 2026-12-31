#!/usr/bin/env bash
# Smoke-test capnpc-janet against schema/addressbook.capnp.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${POLICYD_BUILD_DIR:-${CAPNP_JANET_BUILD:-$ROOT/build}}"
PLUGIN="$BUILD/capnpc-janet"
if [[ ! -x "$PLUGIN" ]]; then
  echo "SKIP: no $PLUGIN" >&2
  exit 77
fi
if ! command -v capnp >/dev/null 2>&1; then
  echo "SKIP: no capnp CLI" >&2
  exit 77
fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
# `capnp compile` searches only /usr/include and /usr/local/include for
# `/capnp/c++.capnp`, which adder.capnp imports.
CAPNP_INC=$(pkg-config --variable=includedir capnp 2>/dev/null || true)
if [[ ! -f "$CAPNP_INC/capnp/c++.capnp" ]]; then
  CAPNP_INC="$(dirname "$(command -v capnp)")/../include"
fi
cp "$ROOT/schema/addressbook.capnp" "$TMP/"
cd "$TMP"
capnp compile "-o$PLUGIN" addressbook.capnp
test -f addressbook.janet
grep -q 'Person-data-words' addressbook.janet
grep -q 'Person-get-name' addressbook.janet
grep -q 'AddressBook-get-people' addressbook.janet
grep -q 'Person-PhoneNumber-data-words' addressbook.janet
grep -q 'Person-PhoneNumber-Type' addressbook.janet
# Nested names must not keep Cap'n dots (invalid Janet symbols).
if grep -q 'Person\.Phone' addressbook.janet; then
  echo "FAIL: dotted identifiers in generated Janet" >&2
  exit 1
fi

# UInt64/Int64 must emit get-u64 (not get-u32).
cp "$ROOT/schema/u64probe.capnp" "$TMP/"
capnp compile "-o$PLUGIN" u64probe.capnp
test -f u64probe.janet
grep -q 'U64Probe-get-id' u64probe.janet
grep -q 'U64Probe-get-signed' u64probe.janet
grep -q 'capnp/get-u64' u64probe.janet
if grep -E 'get-id|get-signed' u64probe.janet | grep -q 'get-u32'; then
  echo "FAIL: u64 fields still emit get-u32" >&2
  exit 1
fi
# Interfaces carry the id, the ordinal and both struct shapes, so a
# caller need not spell them. A parameter struct sized wrong drops
# arguments past the end without complaint.
cp "$ROOT/schema/adder.capnp" "$TMP/"
capnp compile "-I$CAPNP_INC" "-o$PLUGIN" adder.capnp
test -f adder.janet
grep -q 'Adder-interface-id' adder.janet
grep -q '0xea01e10cbc414411' adder.janet
grep -q 'Adder-methods' adder.janet
# add(a :Int64, b :Int64) -> (sum :Int64): two data words in, one out.
grep -q ':add {:ordinal 0 :params-dwords 2 :params-pwords 0 :results-dwords 1' adder.janet

# Every scalar width uses its signed/float-aware reader and carries the schema
# default. The zeroed wire representation must decode to these values.
cp "$ROOT/schema/codegen-features.capnp" "$TMP/"
capnp compile "-o$PLUGIN" codegen-features.capnp
test -f codegen-features.janet
grep -Eq 'capnp/get-bool ptr [0-9]+ true' codegen-features.janet
grep -Eq 'capnp/get-i8 ptr [0-9]+ -7' codegen-features.janet
grep -Eq 'capnp/get-i16 ptr [0-9]+ -700' codegen-features.janet
grep -Eq 'capnp/get-i32 ptr [0-9]+ -70000' codegen-features.janet
grep -Eq 'capnp/get-i64 ptr [0-9]+ -700000' codegen-features.janet
grep -Eq 'capnp/get-u8 ptr [0-9]+ 250' codegen-features.janet
grep -Eq 'capnp/get-u16 ptr [0-9]+ 65000' codegen-features.janet
grep -Eq 'capnp/get-u32 ptr [0-9]+ 4000000000' codegen-features.janet
grep -Eq 'capnp/get-u64 ptr [0-9]+ 9007199254740991' codegen-features.janet
grep -Eq 'capnp/get-u64 ptr [0-9]+ \(int/u64 "18446744073709551615"\)' codegen-features.janet
grep -Eq 'capnp/get-i64 ptr [0-9]+ \(int/s64 "-9223372036854775808"\)' codegen-features.janet
grep -Eq 'capnp/get-f32 ptr [0-9]+ 1\.5' codegen-features.janet
grep -Eq 'capnp/get-f64 ptr [0-9]+ 2\.5' codegen-features.janet
grep -Eq 'capnp/get-u16 ptr [0-9]+ 1' codegen-features.janet
grep -q '(defn CodegenFeatures-which \[ptr\]' codegen-features.janet
grep -q '(def CodegenFeatures-none-tag 0)' codegen-features.janet
grep -q '(def CodegenFeatures-number-tag 1)' codegen-features.janet
grep -q '(def CodegenFeatures-detail-tag 2)' codegen-features.janet
grep -q '(defn CodegenFeatures-detail \[ptr\]' codegen-features.janet
grep -q '(defn CodegenFeatures-detail-get-label \[ptr\]' codegen-features.janet
grep -q '(defn CodegenFeatures-init-root \[builder\]' codegen-features.janet
grep -q 'capnp/init-root builder CodegenFeatures-data-words CodegenFeatures-pointer-words' codegen-features.janet
grep -Eq 'capnp/set-bool ptr [0-9]+ value true' codegen-features.janet
grep -Eq 'capnp/set-i8 ptr [0-9]+ value -7' codegen-features.janet
grep -Eq 'capnp/set-i16 ptr [0-9]+ value -700' codegen-features.janet
grep -Eq 'capnp/set-i32 ptr [0-9]+ value -70000' codegen-features.janet
grep -Eq 'capnp/set-i64 ptr [0-9]+ value -700000' codegen-features.janet
grep -Eq 'capnp/set-u8 ptr [0-9]+ value 250' codegen-features.janet
grep -Eq 'capnp/set-u16 ptr [0-9]+ value 65000' codegen-features.janet
grep -Eq 'capnp/set-u32 ptr [0-9]+ value 4000000000' codegen-features.janet
grep -Eq 'capnp/set-u64 ptr [0-9]+ value 9007199254740991' codegen-features.janet
grep -Eq 'capnp/set-u64 ptr [0-9]+ value \(int/u64 "18446744073709551615"\)' codegen-features.janet
grep -Eq 'capnp/set-i64 ptr [0-9]+ value \(int/s64 "-9223372036854775808"\)' codegen-features.janet
grep -Eq 'capnp/set-f32 ptr [0-9]+ value 1\.5' codegen-features.janet
grep -Eq 'capnp/set-f64 ptr [0-9]+ value 2\.5' codegen-features.janet
grep -q '(defn CodegenFeatures-set-none \[ptr\]' codegen-features.janet
grep -A2 -q 'capnp/set-u16 ptr CodegenFeatures-discriminant-byte CodegenFeatures-none-tag' < <(grep -A2 '(defn CodegenFeatures-set-none' codegen-features.janet)
grep -q '(defn CodegenFeatures-set-number \[ptr value\]' codegen-features.janet
grep -A2 -q 'capnp/set-u16 ptr CodegenFeatures-discriminant-byte CodegenFeatures-number-tag' < <(grep -A2 '(defn CodegenFeatures-set-number' codegen-features.janet)
grep -q '(defn CodegenFeatures-init-detail \[ptr\]' codegen-features.janet
grep -A2 -q 'capnp/set-u16 ptr CodegenFeatures-discriminant-byte CodegenFeatures-detail-tag' < <(grep -A2 '(defn CodegenFeatures-init-detail' codegen-features.janet)
grep -A3 -q 'capnp/clear-pointer ptr 0' < <(grep -A3 '(defn CodegenFeatures-init-detail' codegen-features.janet)
grep -q '(defn CodegenFeatures-detail-set-label \[ptr value\]' codegen-features.janet
grep -Eq 'capnp/set-text ptr [0-9]+ value' codegen-features.janet
grep -q '(defn CodegenFeatures-set-payload \[ptr value\]' codegen-features.janet
grep -Eq 'capnp/set-data ptr [0-9]+ value' codegen-features.janet
grep -q '(defn CodegenFeatures-init-child \[ptr\]' codegen-features.janet
grep -Eq 'capnp/init-struct ptr [0-9]+ [0-9]+ [0-9]+' codegen-features.janet
grep -q '(defn CodegenFeatures-init-children \[ptr count\]' codegen-features.janet
grep -Eq 'capnp/init-struct-list ptr [0-9]+ count [0-9]+ [0-9]+' codegen-features.janet
grep -Eq 'capnp/set-list-bool ptr [0-9]+ values' codegen-features.janet
grep -Eq 'capnp/set-list-i32 ptr [0-9]+ values' codegen-features.janet
grep -Eq 'capnp/set-list-f32 ptr [0-9]+ values' codegen-features.janet
grep -Eq 'capnp/set-list-text ptr [0-9]+ values' codegen-features.janet
grep -Eq 'capnp/set-list-void ptr [0-9]+ count' codegen-features.janet
grep -Eq 'capnp/set-list-u64 ptr [0-9]+ values' codegen-features.janet
grep -Eq 'capnp/set-list-u16 ptr [0-9]+ values' codegen-features.janet
grep -q '(defn CodegenFeatures-get-flags-at \[list index\]' codegen-features.janet
grep -q '(defn CodegenFeatures-get-scores-at \[list index\]' codegen-features.janet
grep -q '(defn CodegenFeatures-get-samples-at \[list index\]' codegen-features.janet
grep -q '(defn CodegenFeatures-get-names-at \[list index\]' codegen-features.janet
grep -q '(defn CodegenFeatures-get-big-values-at \[list index\]' codegen-features.janet
grep -q '(defn CodegenFeatures-get-tones-at \[list index\]' codegen-features.janet
grep -q '(def answer 42)' codegen-features.janet
grep -q '(def greeting "hello")' codegen-features.janet
grep -q '(defn CodegenFeatures-init-matrix \[ptr count\]' codegen-features.janet
grep -q 'capnp/init-ptr-list ptr' codegen-features.janet
grep -q '(defn CodegenFeatures-get-anything \[ptr\]' codegen-features.janet
grep -q 'capnp/getp ptr' codegen-features.janet

cp "$ROOT/schema/generic.capnp" "$TMP/"
capnp compile "-o$PLUGIN" generic.capnp
test -f generic.janet
grep -q '(def Box-generic true)' generic.janet
grep -Eq 'Box-parameters @\[ "T"\]' generic.janet
grep -Eq 'Pair-parameters @\[ "T" "U"\]' generic.janet
grep -q ':type :parameter' generic.janet
grep -q ':parameter "T"' generic.janet
grep -F -q ':brand @[' generic.janet
grep -q '(defn Holder-text-box-get-value \[ptr\]' generic.janet
grep -q 'capnp/get-text ptr 0' generic.janet
grep -q '(defn Holder-data-box-get-value \[ptr\]' generic.janet
grep -q 'capnp/get-data ptr 0' generic.janet
grep -q '(defn Holder-pair-get-left \[ptr\]' generic.janet
grep -q '(defn Holder-pair-get-right \[ptr\]' generic.janet
grep -F -q '(def Holder-annotations @[' generic.janet
grep -F -q ':value 7' generic.janet
grep -F -q '(def Holder-text-box-annotations @[' generic.janet
grep -F -q ':value 3' generic.janet

cp "$ROOT/schema/defaults.capnp" "$TMP/"
capnp compile "-o$PLUGIN" defaults.capnp
test -f defaults.janet
grep -q '(def Wrap-origin-default "' defaults.janet
grep -q '(def Wrap-labels-default "' defaults.janet
grep -q '(defn Wrap-get-origin \[ptr\]' defaults.janet
grep -q '(defn Wrap-get-labels \[ptr\]' defaults.janet
grep -q '(capnp/kind v) :null' defaults.janet
python3 - "$TMP/defaults.janet" "$TMP/origin.bin" "$TMP/labels.bin" <<'PY'
import re, pathlib, sys
text = pathlib.Path(sys.argv[1]).read_text()
def grab(name, dest):
    m = re.search(r'\(def %s "((?:\\x[0-9a-fA-F]{2})+)"' % name, text)
    if not m:
        raise SystemExit("missing " + name)
    raw = bytes(int(h, 16) for h in re.findall(r'\\x([0-9a-fA-F]{2})', m.group(1)))
    pathlib.Path(dest).write_bytes(raw)
grab("Wrap-origin-default", sys.argv[2])
grab("Wrap-labels-default", sys.argv[3])
PY
capnp decode "$ROOT/schema/defaults.capnp" Point <"$TMP/origin.bin" >"$TMP/origin.txt"
grep -q 'x = 4' "$TMP/origin.txt"
grep -q 'y = 5' "$TMP/origin.txt"

# Each output holds only its own file's nodes, as with capnpc-c++: not
# those of another requested file, nor of an import.
mkdir "$TMP/multi"
cat >"$TMP/multi/one.capnp" <<'EOF'
@0xa1b2c3d4e5f60001;
struct Alpha { x @0 :UInt32; }
EOF
cat >"$TMP/multi/two.capnp" <<'EOF'
@0xa1b2c3d4e5f60002;
using One = import "one.capnp";
struct Beta { a @0 :One.Alpha; }
EOF
(cd "$TMP/multi" && capnp compile "-o$PLUGIN" one.capnp two.capnp >/dev/null)
grep -q '(def Alpha-data-words' "$TMP/multi/one.janet"
grep -q '(def Beta-data-words' "$TMP/multi/two.janet"
if grep -q Beta "$TMP/multi/one.janet" || grep -q Alpha-data "$TMP/multi/two.janet"; then
  echo "FAIL: generated module holds another file's nodes" >&2
  exit 1
fi
(cd "$TMP/multi" && rm -f one.janet && capnp compile "-o$PLUGIN" two.capnp >/dev/null)
test ! -e "$TMP/multi/one.janet"
if grep -q Alpha-data "$TMP/multi/two.janet"; then
  echo "FAIL: generated module holds an imported file's nodes" >&2
  exit 1
fi

# A value nested past the request nesting limit fails the whole run, as
# in capnpc-c++. capnpc-c++ 1.6.1 reads each node from a SchemaLoader
# copy, where a struct list element costs no level. With a chain of N
# structs, capnpc-c++ 1.6.1 generates code up to the N below and fails
# 1 above it (capnp compile -ocapnpc-c++ on the same schemas).
mkdir "$TMP/deep"
deep_schema() {
  python3 - "$1" "$2" >"$TMP/deep/deep.capnp" <<'PY'
import sys
loc, n = sys.argv[1], int(sys.argv[2])
v = "(c = .k%d)" % (n - 1)
s = ["@0xd1c3a2b4e5f60802;", "struct N { c @0 :N; n @1 :Int32; }",
     "annotation an(*) :N;", "const k0 :N = (n = 1);"]
s += ["const k%d :N = (c = .k%d);" % (i, i - 1) for i in range(1, n)]
s.append({
    "const": "const x :N = %s;",
    "default": "struct H { d @0 :N = %s; }",
    "struct-annotation": "struct H $an(%s) { f @0 :Int32; }",
    "field-annotation": "struct H { f @0 :Int32 $an(%s); }",
    "enumerant-annotation": "enum E { a @0 $an(%s); }",
    "method-annotation": "interface I { m @0 () -> () $an(%s); }",
    "file-annotation": "$an(%s);",
}[loc] % v)
print("\n".join(s))
PY
}
for row in const:59 default:58 struct-annotation:58 field-annotation:57 \
           enumerant-annotation:57 method-annotation:57 file-annotation:58; do
  loc=${row%%:*} last=${row##*:}
  deep_schema "$loc" "$last"
  rm -f "$TMP/deep/deep.janet"
  (cd "$TMP/deep" && capnp compile "-o$PLUGIN" deep.capnp >/dev/null)
  if grep -Eq ':value nil|^\(def [^ ]+ nil\)|\(error ' "$TMP/deep/deep.janet"; then
    echo "FAIL: $loc at $last levels lost a value" >&2
    exit 1
  fi
  deep_schema "$loc" $((last + 1))
  rm -f "$TMP/deep/deep.janet"
  if (cd "$TMP/deep" && capnp compile "-o$PLUGIN" deep.capnp >/dev/null 2>&1); then
    echo "FAIL: $loc at $((last + 1)) levels did not fail" >&2
    exit 1
  fi
  test ! -e "$TMP/deep/deep.janet"
done
grep -q '(def H-d-default ' < <(deep_schema default 58 && cd "$TMP/deep" &&
  capnp compile "-o$PLUGIN" deep.capnp >/dev/null && cat deep.janet)

MODULE=${CAPNP_JANET_MODULE:-$BUILD/capnp.so}
if command -v janet >/dev/null 2>&1 && [[ -f "$MODULE" ]]; then
  cp "$MODULE" "$TMP/capnp.so"
  MODULE_DIR=$(cd "$(dirname "$MODULE")" && pwd)
  RUNTIME_ENV=(env "JANET_PATH=$TMP")
  case $(uname -s) in
    Darwin)
      RUNTIME_ENV+=("DYLD_LIBRARY_PATH=$MODULE_DIR${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}")
      ;;
    *)
      RUNTIME_ENV+=("LD_LIBRARY_PATH=$MODULE_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}")
      ;;
  esac
  ASAN_RUNTIME=
  if command -v ldd >/dev/null 2>&1; then
    ASAN_RUNTIME=$(ldd "$MODULE" 2>/dev/null | awk '$1 ~ /^libasan/ {print $3; exit}') || true
  fi
  if [[ -n "$ASAN_RUNTIME" ]]; then
    RUNTIME_ENV+=("LD_PRELOAD=$ASAN_RUNTIME${LD_PRELOAD:+:$LD_PRELOAD}")
  fi
  "${RUNTIME_ENV[@]}" janet "$ROOT/test/generated_builder_smoke.janet"
  "${RUNTIME_ENV[@]}" janet "$ROOT/test/generated_consts.janet"
  "${RUNTIME_ENV[@]}" janet "$ROOT/test/generated_annotations.janet"
  "${RUNTIME_ENV[@]}" janet "$ROOT/test/generated_iface.janet"
  cp "$ROOT/examples/note.capnp" "$ROOT/examples/item.capnp" "$TMP/"
  capnp compile "-o$PLUGIN" note.capnp item.capnp
  "${RUNTIME_ENV[@]}" janet "$ROOT/examples/arena.janet"
  "${RUNTIME_ENV[@]}" janet "$ROOT/examples/write_note.janet"
  "${RUNTIME_ENV[@]}" janet "$ROOT/examples/features.janet"
  (cd "$ROOT" && "${RUNTIME_ENV[@]}" janet "$ROOT/examples/read_addressbook.janet")
elif [[ "${CAPNP_JANET_NEED_MODULE:-}" == 1 ]]; then
  echo "FAIL: janet or $MODULE missing" >&2
  exit 1
fi

echo "ok codegen"
