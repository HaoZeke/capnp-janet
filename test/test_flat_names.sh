#!/usr/bin/env bash
# These rows sit outside flat-names.bin.
# Near and Far place field v before chains of 63 and 64 structs.
# Top places field v after a chain of 70 structs.
# Deep flattens 2 chains of S65.
# GenClash flattens Wrap(Box) and Box.
# 2 union arms that flatten Box share the name v.
# Node names the cycle when G(Leaf) flattens back to Node.
# Foo inserts the discriminator name before the flattened field tag.
# 3 prefixes of 90 characters keep the leaf name v.
# Cap'n Proto 1.6.1 is the byte oracle.
set -euo pipefail
helper=${1:-}
if [[ -z $helper || ! -x $helper ]]; then
  echo "SKIP: no flat names helper" >&2
  exit 77
fi
if ! command -v capnp >/dev/null 2>&1; then
  echo "SKIP: no capnp CLI" >&2
  exit 77
fi
CAPNP_INC=$(pkg-config --variable=includedir capnp 2>/dev/null || true)
if [[ ! -f ${CAPNP_INC:-}/capnp/compat/json.capnp ]]; then
  CAPNP_INC="$(dirname "$(command -v capnp)")/../include"
fi
if [[ ! -f $CAPNP_INC/capnp/compat/json.capnp ]]; then
  echo "SKIP: no json.capnp" >&2
  exit 77
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

compile() {
  local src=$1
  capnp compile -I"$CAPNP_INC" -o- "$src" >"$work/req.bin"
}

reject() {
  local src=$1 typ=$2 json=$3 needle=$4
  compile "$src"
  "$helper" "$work/req.bin" "$typ" "$json" "$work/lib.bin" >"$work/got.txt"
  local rc
  rc=$(awk '/^rc /{print $2}' "$work/got.txt")
  if [[ $rc != 2 ]]; then
    echo "flat-names $typ rc $rc" >&2
    cat "$work/got.txt" >&2
    exit 1
  fi
  if [[ ! -f $work/lib.bin || $(wc -c <"$work/lib.bin") -ne 0 ]]; then
    echo "flat-names $typ wrote bytes" >&2
    exit 1
  fi
  if ! grep -F "$needle" "$work/got.txt" >/dev/null; then
    echo "flat-names $typ missing error" >&2
    cat "$work/got.txt" >&2
    exit 1
  fi
}

match() {
  local src=$1 typ=$2 json=$3
  compile "$src"
  "$helper" "$work/req.bin" "$typ" "$json" "$work/lib.bin" >"$work/got.txt"
  local rc
  rc=$(awk '/^rc /{print $2}' "$work/got.txt")
  if [[ $rc != 0 ]]; then
    echo "flat-names $typ rc $rc" >&2
    cat "$work/got.txt" >&2
    exit 1
  fi
  printf '%s' "$json" | capnp convert -I"$CAPNP_INC" --no-standard-import \
    json:binary "$src" "$typ" >"$work/ora.bin"
  cmp "$work/lib.bin" "$work/ora.bin"
}

{
  echo '@0xe4a8c0ffee260031;'
  echo 'using Json = import "/capnp/compat/json.capnp";'
  echo 'struct S0 { v @0 :Int32; }'
  i=1
  while [[ $i -le 70 ]]; do
    echo "struct S${i} { prev @0 :S$((i - 1)) \$Json.flatten(); }"
    i=$((i + 1))
  done
  echo 'struct Near { v @0 :Int32; body @1 :S63 $Json.flatten(); }'
  echo 'struct Far { v @0 :Int32; body @1 :S64 $Json.flatten(); }'
  echo 'struct Top { a @0 :S70 $Json.flatten(); v @1 :Int32; }'
  echo 'struct Deep { a @0 :S65 $Json.flatten(); b @1 :S65 $Json.flatten(); }'
} >"$work/depth.capnp"
reject "$work/depth.capnp" Near '{"v":1}' \
  "flattened members have the same name and are not mutually exclusive"
reject "$work/depth.capnp" Far '{"v":1}' \
  "flattened members have the same name and are not mutually exclusive"
reject "$work/depth.capnp" Top '{"v":1}' "inserted row already exists in table"
reject "$work/depth.capnp" Deep '{"v":1}' \
  "flattened members have the same name and are not mutually exclusive"
match "$work/depth.capnp" S70 '{"v":1}'

cat >"$work/brand.capnp" <<'EOF'
@0xe4a8c0ffee260032;
using Json = import "/capnp/compat/json.capnp";
struct Box { v @0 :Int32; }
struct Wrap(T) { inner @0 :T $Json.flatten(); }
struct GenClash {
  a @0 :Wrap(Box) $Json.flatten();
  b @1 :Box $Json.flatten();
}
EOF
reject "$work/brand.capnp" GenClash '{"v":1}' \
  "flattened members have the same name and are not mutually exclusive"

cat >"$work/unionok.capnp" <<'EOF'
@0xe4a8c0ffee260033;
using Json = import "/capnp/compat/json.capnp";
struct Box { v @0 :Int32; }
struct UOk $Json.discriminator("tag") {
  union {
    a @0 :Box $Json.flatten();
    b @1 :Box $Json.flatten();
  }
}
EOF
match "$work/unionok.capnp" UOk '{"tag":"a","v":1}'

cat >"$work/flat-repeat.capnp" <<'EOF'
@0xe4a8c0ffee260041;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Node { g @0 :G(Leaf) $Json.flatten(); }
struct G(T) { n @0 :Node $Json.flatten(); }
struct Bar { tag @0 :Int32; }
struct Foo $Json.discriminator(name = "tag") {
  union {
    a @0 :Bar $Json.flatten();
    b @1 :Int32;
  }
}
EOF
(
  cd "$work"
  capnp compile -I"$CAPNP_INC" -o- flat-repeat.capnp >req.bin
)
"$helper" "$work/req.bin" Node '{"v":1}' "$work/lib.bin" >"$work/got.txt"
rc=$(awk '/^rc /{print $2}' "$work/got.txt")
if [[ $rc != 2 ]]; then
  echo "flat-names Node rc $rc" >&2
  cat "$work/got.txt" >&2
  exit 1
fi
if ! grep -F "cyclic JSON flattening detected" "$work/got.txt" >/dev/null; then
  echo "flat-names Node missing cycle" >&2
  cat "$work/got.txt" >&2
  exit 1
fi
if ! grep -F "flat-repeat.capnp:Node" "$work/got.txt" >/dev/null; then
  echo "flat-names Node missing name" >&2
  cat "$work/got.txt" >&2
  exit 1
fi
if [[ $(wc -c <"$work/lib.bin") -ne 0 ]]; then
  echo "flat-names Node wrote bytes" >&2
  exit 1
fi
"$helper" "$work/req.bin" Foo '{"tag":"a"}' "$work/lib.bin" >"$work/got.txt"
rc=$(awk '/^rc /{print $2}' "$work/got.txt")
if [[ $rc != 2 ]]; then
  echo "flat-names Foo rc $rc" >&2
  cat "$work/got.txt" >&2
  exit 1
fi
if ! grep -F "flattened members have the same name and are not mutually exclusive" \
  "$work/got.txt" >/dev/null; then
  echo "flat-names Foo missing clash" >&2
  cat "$work/got.txt" >&2
  exit 1
fi

WORK="$work" python3 - <<'PY'
import os
work = os.environ["WORK"]
a = "a" * 90
b = "b" * 90
c = "c" * 90
name = c + b + a + "v"
text = (
    "@0xe4a8c0ffee260044;\n"
    'using Json = import "/capnp/compat/json.capnp";\n'
    "struct Leaf { v @0 :Int32; }\n"
    'struct A { leaf @0 :Leaf $Json.flatten(prefix = "%s"); }\n' % a
    + 'struct B { a @0 :A $Json.flatten(prefix = "%s"); }\n' % b
    + 'struct C { b @0 :B $Json.flatten(prefix = "%s"); }\n' % c
)
open(os.path.join(work, "prefix.capnp"), "w").write(text)
open(os.path.join(work, "prefix.json"), "w").write('{"%s":1}' % name)
PY
compile "$work/prefix.capnp"
"$helper" "$work/req.bin" C "$(cat "$work/prefix.json")" "$work/lib.bin" >"$work/got.txt"
rc=$(awk '/^rc /{print $2}' "$work/got.txt")
if [[ $rc != 0 ]]; then
  echo "flat-names prefix rc $rc" >&2
  cat "$work/got.txt" >&2
  exit 1
fi
printf '%s' "$(cat "$work/prefix.json")" | capnp convert -I"$CAPNP_INC" \
  --no-standard-import json:binary "$work/prefix.capnp" C >"$work/ora.bin"
cmp "$work/lib.bin" "$work/ora.bin"
"$helper" "$work/req.bin" C "$(cat "$work/prefix.json")" "$work/short.json" short \
  >"$work/got.txt"
cmp "$work/short.json" "$work/prefix.json"
