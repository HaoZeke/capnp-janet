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

# The C++ compiler recurses once per level of a nested type. Its s390x
# frames are larger than its x86-64 frames, and the chain of 3000 below
# overflows an 8 MiB stack there. qemu-user ignores ulimit and takes the
# stack size of the program it runs from QEMU_STACK_SIZE.
capnp_bin=$(command -v capnp)
capnp() {
  (
    soft=$(ulimit -S -s)
    if [[ $soft != unlimited ]] && ((soft < 65536)); then
      ulimit -S -s 65536 2>/dev/null || true
    fi
    QEMU_STACK_SIZE=64M "$capnp_bin" "$@"
  )
}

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

cat >"$work/jsonvalue.capnp" <<'EOF'
@0xe4a8c0ffee260045;
using Json = import "/capnp/compat/json.capnp";
struct Hold { v @0 :Json.Value $Json.flatten(); }
EOF
reject "$work/jsonvalue.capnp" Hold '{}' \
  "type already has a different registered handler"
printf '%s' '{}' | capnp convert -I"$CAPNP_INC" --no-standard-import \
  json:binary "$work/jsonvalue.capnp" Hold >"$work/jv-ora.bin" 2>"$work/jv-ora.err" || true
if [[ -s $work/jv-ora.bin ]]; then
  echo "flat-names Json.Value wrote bytes" >&2
  exit 1
fi
if ! grep -F "type already has a different registered handler" "$work/jv-ora.err" >/dev/null; then
  echo "flat-names Json.Value oracle" >&2
  cat "$work/jv-ora.err" >&2
  exit 1
fi

# The annotated Json.Value handler is stored before its dependency runs.
# A later repeated name is inserted row already exists in table.
# An earlier field named array is flattened members.
# A cycle after the flattened Json.Value stays a cycle.
cat >"$work/jv-order.capnp" <<'EOF'
@0xe4a8c0ffee260074;
using Json = import "/capnp/compat/json.capnp";
struct Late {
  j @0 :Json.Value $Json.flatten();
  array @1 :Int32;
}
struct Early {
  array @0 :Int32;
  j @1 :Json.Value $Json.flatten();
}
struct Hold {
  j @0 :Json.Value $Json.flatten();
  n @1 :Hold $Json.flatten();
}
struct Inner {
  v @0 :Int32;
  v2 @1 :Int32 $Json.name("v");
}
struct Dep {
  n @0 :Inner;
  j @1 :Json.Value $Json.flatten();
}
EOF
ora_err() {
  local typ=$1 json=$2 needle=$3
  printf '%s' "$json" | capnp convert -I"$CAPNP_INC" --no-standard-import \
    json:binary "$work/jv-order.capnp" "$typ" >"$work/ora.bin" 2>"$work/ora.err" || true
  if [[ -s $work/ora.bin ]]; then
    echo "flat-names $typ oracle wrote bytes" >&2
    exit 1
  fi
  if ! grep -F "$needle" "$work/ora.err" >/dev/null; then
    echo "flat-names $typ oracle" >&2
    cat "$work/ora.err" >&2
    exit 1
  fi
}
reject "$work/jv-order.capnp" Late '{}' "inserted row already exists in table"
if grep -F "different registered handler" "$work/got.txt" >/dev/null; then
  echo "flat-names Late reported the handler" >&2
  exit 1
fi
ora_err Late '{}' "inserted row already exists in table"
reject "$work/jv-order.capnp" Early '{}' \
  "flattened members have the same name and are not mutually exclusive"
ora_err Early '{}' "flattened members have the same name and are not mutually exclusive"
reject "$work/jv-order.capnp" Hold '{}' "cyclic JSON flattening detected"
if grep -F "different registered handler" "$work/got.txt" >/dev/null; then
  echo "flat-names Hold reported the handler" >&2
  exit 1
fi
ora_err Hold '{}' "cyclic JSON flattening detected"
reject "$work/jv-order.capnp" Dep '{}' "inserted row already exists in table"
ora_err Dep '{}' "inserted row already exists in table"

ora_on() {
  local src=$1 typ=$2 json=$3 needle=$4
  printf '%s' "$json" | capnp convert -I"$CAPNP_INC" --no-standard-import \
    json:binary "$src" "$typ" >"$work/ora.bin" 2>"$work/ora.err" || true
  if [[ -s $work/ora.bin ]]; then
    echo "flat-names $typ oracle wrote bytes" >&2
    exit 1
  fi
  if ! grep -F "$needle" "$work/ora.err" >/dev/null; then
    echo "flat-names $typ oracle" >&2
    cat "$work/ora.err" >&2
    exit 1
  fi
}

# A dependency finishes its own dependencies before the next sibling.
# The nested name error stays inserted row.
# The nested cycle stays cyclic JSON flattening detected.
# A repeated enumerant name is inserted row.
cat >"$work/dep-order.capnp" <<'EOF'
@0xe4a8c0ffee2600c1;
using Json = import "/capnp/compat/json.capnp";
struct Inner {
  v @0 :Int32;
  v2 @1 :Int32 $Json.name("v");
}
struct A { n @0 :Inner; }
struct NestHold {
  a @0 :A;
  j @1 :Json.Value $Json.flatten();
}
struct C { n @0 :C $Json.flatten(); }
struct A2 { c @0 :C; }
struct NestCyc {
  a @0 :A2;
  j @1 :Json.Value $Json.flatten();
}
struct B {
  v @0 :Int32;
  v2 @1 :Int32 $Json.name("v");
}
struct NestLate {
  a @0 :A2;
  b @1 :B;
}
enum E {
  a @0;
  b @1 $Json.name("a");
}
struct EnumHold { e @0 :E; }
struct EnumList { es @0 :List(E); }
struct EnumBefore {
  e @0 :E;
  a @1 :A2;
}
struct EnumGroup {
  g :group { e @0 :E; }
}
enum F { red @0; blue @1 $Json.name("bleu"); }
struct EnumOk { e @0 :F; es @1 :List(F); }
EOF
reject "$work/dep-order.capnp" NestHold '{}' "inserted row already exists in table"
if grep -F "different registered handler" "$work/got.txt" >/dev/null; then
  echo "flat-names NestHold reported the handler" >&2
  exit 1
fi
ora_on "$work/dep-order.capnp" NestHold '{}' "inserted row already exists in table"
reject "$work/dep-order.capnp" NestCyc '{}' "cyclic JSON flattening detected"
if grep -F "different registered handler" "$work/got.txt" >/dev/null; then
  echo "flat-names NestCyc reported the handler" >&2
  exit 1
fi
ora_on "$work/dep-order.capnp" NestCyc '{}' "cyclic JSON flattening detected"
reject "$work/dep-order.capnp" NestLate '{}' "cyclic JSON flattening detected"
if grep -F "inserted row already exists in table" "$work/got.txt" >/dev/null; then
  echo "flat-names NestLate reported the later row" >&2
  exit 1
fi
ora_on "$work/dep-order.capnp" NestLate '{}' "cyclic JSON flattening detected"
reject "$work/dep-order.capnp" EnumHold '{}' "inserted row already exists in table"
ora_on "$work/dep-order.capnp" EnumHold '{}' "inserted row already exists in table"
reject "$work/dep-order.capnp" EnumList '{}' "inserted row already exists in table"
ora_on "$work/dep-order.capnp" EnumList '{}' "inserted row already exists in table"
reject "$work/dep-order.capnp" EnumBefore '{}' "inserted row already exists in table"
if grep -F "cyclic JSON flattening detected" "$work/got.txt" >/dev/null; then
  echo "flat-names EnumBefore reported the cycle" >&2
  exit 1
fi
ora_on "$work/dep-order.capnp" EnumBefore '{}' "inserted row already exists in table"
reject "$work/dep-order.capnp" EnumGroup '{}' "inserted row already exists in table"
ora_on "$work/dep-order.capnp" EnumGroup '{}' "inserted row already exists in table"
match "$work/dep-order.capnp" EnumOk '{"e":"bleu","es":["red","bleu"]}'

# A nested dependency runs even when the parent also queues that type later.
# The nested enumerant error stays inserted row.
# The later cycle stays unreached.
cat >"$work/dep-dup.capnp" <<'EOF'
@0xe4a8c0ffee2600e7;
using Json = import "/capnp/compat/json.capnp";
struct C { n @0 :C $Json.flatten(); }
enum Ebad { a @0; b @1 $Json.name("a"); }
struct Shared { e @0 :Ebad; }
struct Child { s @0 :Shared; }
struct Mid { ch @0 :Child; }
struct EChild { e @0 :Ebad; }
struct GChild { g :group { s @0 :Shared; } }
struct LChild { ss @0 :List(Shared); }
struct LLChild { ss @0 :List(List(Ebad)); }
struct Dup {
  c @0 :Child;
  cyc @1 :C;
  s @2 :Shared;
}
struct DupMid {
  c @0 :Mid;
  cyc @1 :C;
  s @2 :Shared;
}
struct DupEnum {
  c @0 :EChild;
  cyc @1 :C;
  e @2 :Ebad;
}
struct DupGroup {
  c @0 :GChild;
  cyc @1 :C;
  s @2 :Shared;
}
struct DupList {
  c @0 :LChild;
  cyc @1 :C;
  s @2 :Shared;
}
struct DupEnumList {
  c @0 :LLChild;
  cyc @1 :C;
  e @2 :Ebad;
}
EOF
for typ in Dup DupMid DupEnum DupGroup DupList DupEnumList; do
  reject "$work/dep-dup.capnp" "$typ" '{}' "inserted row already exists in table"
  if grep -F "cyclic JSON flattening detected" "$work/got.txt" >/dev/null; then
    echo "flat-names $typ reported the cycle" >&2
    exit 1
  fi
  ora_on "$work/dep-dup.capnp" "$typ" '{}' "inserted row already exists in table"
done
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

# Node records field v before it reads the cycle.
# Box(Text) records the parameter before it reads the cycle.
# DiscCycle records the repeated discriminator name before it reads the cycle.
# ClashThenList records the repeated flattened name before it reads the list.
cat >"$work/order.capnp" <<'EOF'
@0xe4a8c0ffee260070;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Node {
  a @0 :Leaf $Json.flatten();
  v @1 :Int32;
  n @2 :Node $Json.flatten();
}
struct Box(T) {
  v @0 :T $Json.flatten();
  n @1 :Box(T) $Json.flatten();
}
struct DiscCycle $Json.discriminator(name = "tag", valueName = "tag") {
  n @0 :DiscCycle $Json.flatten();
}
struct ClashThenList {
  a @0 :Leaf $Json.flatten();
  b @1 :Leaf $Json.flatten();
  xs @2 :List(Int32) $Json.flatten();
}
EOF
ora_same() {
  local src=$1 typ=$2 json=$3 needle=$4
  printf '%s' "$json" | capnp convert -I"$CAPNP_INC" --no-standard-import \
    json:binary "$src" "$typ" >"$work/ora.bin" 2>"$work/ora.err" || true
  if [[ -s $work/ora.bin ]]; then
    echo "flat-names $typ oracle wrote bytes" >&2
    exit 1
  fi
  if ! grep -F "$needle" "$work/ora.err" >/dev/null; then
    echo "flat-names $typ oracle" >&2
    cat "$work/ora.err" >&2
    exit 1
  fi
}
reject "$work/order.capnp" Node '{"v":1}' "inserted row already exists in table"
if grep -F "cyclic JSON flattening detected" "$work/got.txt" >/dev/null; then
  echo "flat-names Node reported a cycle" >&2
  exit 1
fi
ora_same "$work/order.capnp" Node '{"v":1}' "inserted row already exists in table"
reject "$work/order.capnp" 'Box(Text)' '{}' "only struct types can be flattened"
if ! grep -F "fieldName = v" "$work/got.txt" >/dev/null; then
  echo "flat-names Box(Text) missing field" >&2
  cat "$work/got.txt" >&2
  exit 1
fi
if grep -F "cyclic JSON flattening detected" "$work/got.txt" >/dev/null; then
  echo "flat-names Box(Text) reported a cycle" >&2
  exit 1
fi
ora_same "$work/order.capnp" 'Box(Text)' '{}' "only struct types can be flattened"
reject "$work/order.capnp" 'Box(List(Int32))' '{}' "only struct types can be flattened"
if grep -F "cyclic JSON flattening detected" "$work/got.txt" >/dev/null; then
  echo "flat-names Box(List(Int32)) reported a cycle" >&2
  exit 1
fi
ora_same "$work/order.capnp" 'Box(List(Int32))' '{}' "only struct types can be flattened"
reject "$work/order.capnp" DiscCycle '{}' "inserted row already exists in table"
if grep -F "cyclic JSON flattening detected" "$work/got.txt" >/dev/null; then
  echo "flat-names DiscCycle reported a cycle" >&2
  exit 1
fi
ora_same "$work/order.capnp" DiscCycle '{}' "inserted row already exists in table"
reject "$work/order.capnp" ClashThenList '{"v":1}' \
  "flattened members have the same name and are not mutually exclusive"
if grep -F "only struct types can be flattened" "$work/got.txt" >/dev/null; then
  echo "flat-names ClashThenList reported a list" >&2
  exit 1
fi
ora_same "$work/order.capnp" ClashThenList '{"v":1}' \
  "flattened members have the same name and are not mutually exclusive"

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

# A JSON name is the full text.
# 120 characters stay intact.
# An empty $Json.name is a name.
WORK="$work" python3 - <<'PY'
import os
work = os.environ["WORK"]
def write(name, body, js=None):
    open(os.path.join(work, name), "w").write(body)
    if js is not None:
        open(os.path.join(work, name + ".json"), "w").write(js)

n120 = "n" * 120
p120 = "p" * 120
f120 = "f" * 120
d120 = "d" * 120
e120 = "e" * 120
v120 = "v" * 120
left = "q" * 95 + "A"
right = "q" * 95 + "B"
arm = "A" * 200
write("jn.capnp", """@0xe4a8c0ffee260061;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32 $Json.name("%s"); }
struct H { body @0 :Leaf $Json.flatten(); }
""" % n120, '{"%s":1}' % n120)
write("pf.capnp", """@0xe4a8c0ffee260062;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct H { body @0 :Leaf $Json.flatten(prefix = "%s"); }
""" % p120, '{"%s":1}' % (p120 + "v"))
write("fn.capnp", """@0xe4a8c0ffee260063;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { %s @0 :Int32; }
struct H { body @0 :Leaf $Json.flatten(); }
""" % f120, '{"%s":1}' % f120)
write("split.capnp", """@0xe4a8c0ffee260064;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32 $Json.name("%s"); }
struct H {
  a @0 :Leaf $Json.flatten();
  b @1 :Int32 $Json.name("%s");
}
""" % (left, right), '{"%s":1,"%s":2}' % (left, right))
write("empty.capnp", """@0xe4a8c0ffee260065;
using Json = import "/capnp/compat/json.capnp";
struct One { v @0 :Int32 $Json.name(""); }
struct Two { a @0 :Int32 $Json.name(""); b @1 :Int32 $Json.name(""); }
struct Leaf { v @0 :Int32 $Json.name(""); }
struct Pref { body @0 :Leaf $Json.flatten(prefix = "p"); }
""", None)
write("disc.capnp", """@0xe4a8c0ffee260066;
using Json = import "/capnp/compat/json.capnp";
struct Foo $Json.discriminator(name = "%s") {
  v @0 :Int32;
  union { a @1 :Int32; b @2 :Int32; }
}
""" % d120, '{"%s":"a","v":1}' % d120)
write("enum.capnp", """@0xe4a8c0ffee260067;
using Json = import "/capnp/compat/json.capnp";
enum Color { red @0 $Json.name("%s"); }
struct Leaf { c @0 :Color; }
struct H { body @0 :Leaf $Json.flatten(); }
""" % e120, '{"c":"%s"}' % e120)
write("val.capnp", """@0xe4a8c0ffee260068;
using Json = import "/capnp/compat/json.capnp";
struct Foo $Json.discriminator(name = "tag", valueName = "%s") {
  union { a @0 :Int32; b @1 :Text; }
}
""" % v120, '{"tag":"a","%s":1}' % v120)
write("tag.capnp", """@0xe4a8c0ffee260069;
using Json = import "/capnp/compat/json.capnp";
struct Foo $Json.discriminator("tag") {
  union { a @0 :Int32 $Json.name("%s"); b @1 :Int32; }
}
""" % arm, '{"tag":"%s","%s":1}' % (arm, arm))
PY

short_match() {
  local src=$1 typ=$2 json=$3
  match "$src" "$typ" "$json"
  "$helper" "$work/req.bin" "$typ" "$json" "$work/short.json" short >"$work/got.txt"
  capnp convert -I"$CAPNP_INC" --no-standard-import --short binary:json \
    "$src" "$typ" <"$work/ora.bin" >"$work/want.json"
  WORK="$work" python3 - <<'PY'
import os
work = os.environ["WORK"]
want = open(os.path.join(work, "want.json"), "rb").read().rstrip(b"\n")
got = open(os.path.join(work, "short.json"), "rb").read().rstrip(b"\n")
if want != got:
    raise SystemExit(
        "short json mismatch\nwant %r\ngot  %r" % (want[:200], got[:200])
    )
PY
}

short_match "$work/jn.capnp" H "$(cat "$work/jn.capnp.json")"
short_match "$work/pf.capnp" H "$(cat "$work/pf.capnp.json")"
short_match "$work/fn.capnp" H "$(cat "$work/fn.capnp.json")"
short_match "$work/split.capnp" H "$(cat "$work/split.capnp.json")"
short_match "$work/empty.capnp" One '{"":1}'
short_match "$work/empty.capnp" Pref '{"p":1}'
reject "$work/empty.capnp" Two '{}' "inserted row already exists in table"
short_match "$work/disc.capnp" Foo "$(cat "$work/disc.capnp.json")"
short_match "$work/enum.capnp" H "$(cat "$work/enum.capnp.json")"
short_match "$work/val.capnp" Foo "$(cat "$work/val.capnp.json")"
short_match "$work/tag.capnp" Foo "$(cat "$work/tag.capnp.json")"

# p4 locks a $Json.name of 120 characters on enumerant red.
# An enumerant name of 96 characters is the row from the alternate heap patch.
e96=$(python3 -c 'print("e"*96)')
cat >"$work/enum96.capnp" <<EOF
@0xe4a8c0ffee260071;
using Json = import "/capnp/compat/json.capnp";
enum Color { ${e96} @0; blue @1; }
struct Hold { c @0 :Color; }
EOF
short_match "$work/enum96.capnp" Hold "{\"c\":\"${e96}\"}"

# A type parameter name of 96 characters stays the full text.
# Cap'n Proto 1.6.1 keeps that name. The flattened leaf is v.
p96=$(python3 -c 'print("P"*96)')
cat >"$work/param96.capnp" <<EOF
@0xe4a8c0ffee260072;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(${p96}) { inner @0 :${p96} \$Json.flatten(); }
struct Hold { w @0 :Wrap(Leaf) \$Json.flatten(); }
EOF
short_match "$work/param96.capnp" Hold '{"v":1}'

# 10 flattened Wrap structs used to leave the parameter as AnyPointer.
# 15 used to stop in the schema size walk. Cap'n Proto 1.6.1 writes the leaf.
cat >"$work/chain.capnp" <<'EOF'
@0xe4a8c0ffee260073;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T $Json.flatten(); }
EOF
nest() {
  local n=$1 typ=Leaf
  local i=0
  while [[ $i -lt $n ]]; do
    typ="Wrap(${typ})"
    i=$((i + 1))
  done
  printf '%s' "$typ"
}
short_match "$work/chain.capnp" "$(nest 10)" '{"v":1}'
short_match "$work/chain.capnp" "$(nest 15)" '{"v":1}'
short_match "$work/chain.capnp" "$(nest 48)" '{"v":1}'

# A flattened name on the other union arm is the flatten handler assert.
# The same name with no tag stays ignored. The flattened arm still decodes.
cat >"$work/arm.capnp" <<'EOF'
@0xe4a8c0ffee260075;
using Json = import "/capnp/compat/json.capnp";
struct Box { v @0 :Int32; }
struct U $Json.discriminator("tag") {
  union {
    a @0 :Box $Json.flatten();
    b @1 :Int32;
  }
}
EOF
reject "$work/arm.capnp" U '{"tag":"b","b":1,"v":9}' \
  "expected fields[variant.getIndex()].flattenHandler != nullptr"
printf '%s' '{"tag":"b","b":1,"v":9}' | capnp convert -I"$CAPNP_INC" \
  --no-standard-import json:binary "$work/arm.capnp" U >"$work/ora.bin" \
  2>"$work/ora.err" || true
if [[ -s $work/ora.bin ]]; then
  echo "flat-names arm oracle wrote bytes" >&2
  exit 1
fi
if ! grep -F "flattenHandler != nullptr" "$work/ora.err" >/dev/null; then
  echo "flat-names arm oracle" >&2
  cat "$work/ora.err" >&2
  exit 1
fi
reject "$work/arm.capnp" U '{"v":9,"tag":"b"}' \
  "expected fields[variant.getIndex()].flattenHandler != nullptr"
match "$work/arm.capnp" U '{"v":9}'
match "$work/arm.capnp" U '{"tag":"a","v":4}'
match "$work/arm.capnp" U '{"tag":"b","b":1}'

# The matched name keeps its prefix when the other arm is active.
# Cap'n Proto 1.6.1 writes v = 1 on that arm.
cat >"$work/upfx.capnp" <<'EOF'
@0xe4a8c0ffee260079;
using Json = import "/capnp/compat/json.capnp";
struct Box { v @0 :Int32; }
struct U $Json.discriminator("tag") {
  union {
    a @0 :Box $Json.flatten();
    b @1 :Box $Json.flatten(prefix = "p.");
  }
}
EOF
match "$work/upfx.capnp" U '{"tag":"b","v":1}'
match "$work/upfx.capnp" U '{"tag":"a","p.v":1}'
match "$work/upfx.capnp" U '{"v":1,"tag":"b"}'
match "$work/upfx.capnp" U '{"tag":"b","p.v":1}'
match "$work/upfx.capnp" U '{"tag":"a","v":1}'

cat >"$work/upfx2.capnp" <<'EOF'
@0xe4a8c0ffee26007a;
using Json = import "/capnp/compat/json.capnp";
struct Box { v @0 :Int32; w @1 :Int32; }
struct U $Json.discriminator("tag") {
  union {
    a @0 :Box $Json.flatten(prefix = "aa.");
    b @1 :Box $Json.flatten(prefix = "b.");
  }
}
EOF
match "$work/upfx2.capnp" U '{"tag":"b","aa.v":1}'
match "$work/upfx2.capnp" U '{"tag":"a","b.w":2}'
match "$work/upfx2.capnp" U '{"aa.v":1,"tag":"b"}'
match "$work/upfx2.capnp" U '{"tag":"b","b.v":3}'
match "$work/upfx2.capnp" U '{"tag":"a","aa.w":4}'

cat >"$work/upfxg.capnp" <<'EOF'
@0xe4a8c0ffee26007b;
using Json = import "/capnp/compat/json.capnp";
struct U $Json.discriminator("tag") {
  union {
    a :group $Json.flatten() {
      v @0 :Int32;
    }
    b :group $Json.flatten(prefix = "p.") {
      v @1 :Int32;
    }
  }
}
EOF
match "$work/upfxg.capnp" U '{"tag":"b","v":1}'
match "$work/upfxg.capnp" U '{"tag":"a","p.v":1}'
match "$work/upfxg.capnp" U '{"v":1,"tag":"b"}'
match "$work/upfxg.capnp" U '{"tag":"b","p.v":1}'

# 2 type names that share 159 characters and differ at the next byte.
# Cap'n Proto 1.6.1 keeps both names. The second type carries field x.
na=$(python3 -c 'print("N"*159+"A")')
nb=$(python3 -c 'print("N"*159+"B")')
cat >"$work/longtype.capnp" <<EOF
@0xe4a8c0ffee260076;
struct ${na} { v @0 :Int32; }
struct ${nb} { v @0 :Int32; x @1 :Int32; }
EOF

short_match "$work/longtype.capnp" "$nb" '{"v":1,"x":2}'
short_match "$work/longtype.capnp" "$na" '{"v":7}'

# A 640 byte buffer kept 639 bytes.
# A field name of 600 characters is the full fieldName, and the type name stays.
# A display name of 500 characters is the full cycle name.
f600=$(python3 -c 'print("f"*600)')
cat >"$work/longfield.capnp" <<EOF
@0xe4a8c0ffee260077;
using Json = import "/capnp/compat/json.capnp";
struct Hold { ${f600} @0 :Text \$Json.flatten(); }
EOF
reject "$work/longfield.capnp" Hold '{}' "only struct types can be flattened"
if ! grep -F "fieldName = ${f600};" "$work/got.txt" >/dev/null; then
  echo "flat-names long field name truncated" >&2
  exit 1
fi
printf '%s' '{}' | capnp convert -I"$CAPNP_INC" --no-standard-import \
  json:binary "$work/longfield.capnp" Hold >"$work/ora.bin" 2>"$work/ora.err" || true
if [[ -s $work/ora.bin ]]; then
  echo "flat-names long field oracle wrote bytes" >&2
  exit 1
fi
WORK="$work" python3 - <<'PY'
import os
work = os.environ["WORK"]
err = open(os.path.join(work, "ora.err"), "r", errors="replace").read()
key = "typeName = "
i = err.find(key)
if i < 0:
    raise SystemExit("flat-names long field oracle type")
rest = err[i + len(key):]
stop = rest.find(" stack:")
if stop < 0:
    stop = rest.find("\n")
name = rest[:stop].strip()
got = open(os.path.join(work, "got.txt"), "r", errors="replace").read()
if name not in got:
    raise SystemExit("flat-names long field dropped typeName")
PY

n500=$(python3 -c 'print("N"*500)')
cat >"$work/longcycle.capnp" <<EOF
@0xe4a8c0ffee260078;
using Json = import "/capnp/compat/json.capnp";
struct ${n500} { n @0 :${n500} \$Json.flatten(); }
EOF
reject "$work/longcycle.capnp" "$n500" '{}' "cyclic JSON flattening detected"
printf '%s' '{}' | capnp convert -I"$CAPNP_INC" --no-standard-import \
  json:binary "$work/longcycle.capnp" "$n500" >"$work/ora.bin" 2>"$work/ora.err" || true
if [[ -s $work/ora.bin ]]; then
  echo "flat-names long cycle oracle wrote bytes" >&2
  exit 1
fi
WORK="$work" python3 - <<'PY'
import os
work = os.environ["WORK"]
err = open(os.path.join(work, "ora.err"), "r", errors="replace").read()
key = "schema.getProto().getDisplayName() = "
i = err.find(key)
if i < 0:
    raise SystemExit("flat-names long cycle oracle name")
rest = err[i + len(key):]
stop = rest.find(" stack:")
if stop < 0:
    stop = rest.find("\n")
name = rest[:stop].strip()
got = open(os.path.join(work, "got.txt"), "r", errors="replace").read()
if name not in got:
    raise SystemExit("flat-names long cycle truncated")
if len(name) < 500:
    raise SystemExit("flat-names long cycle oracle short")
PY

ora_disc() {
  local src=$1 typ=$2 json=$3 needle=$4
  printf '%s' "$json" | capnp convert -I"$CAPNP_INC" --no-standard-import \
    json:binary "$src" "$typ" >"$work/ora.bin" 2>"$work/ora.err" || true
  if [[ -s $work/ora.bin ]]; then
    echo "flat-names $typ oracle wrote bytes" >&2
    exit 1
  fi
  if ! grep -F "$needle" "$work/ora.err" >/dev/null; then
    echo "flat-names $typ oracle" >&2
    cat "$work/ora.err" >&2
    exit 1
  fi
}


# unionTagValues rejects a repeated discriminant value.
# 2 flattened arms may still share a field name.
cat >"$work/disc-name.capnp" <<'EOF'
@0xe4a8c0ffee2600c2;
using Json = import "/capnp/compat/json.capnp";
struct Arm1 { x @0 :Int32; }
struct Arm2 { y @0 :Int32; }
struct UFlat $Json.discriminator(name = "tag") {
  union {
    a @0 :Arm1 $Json.flatten() $Json.name("same");
    b @1 :Arm2 $Json.flatten() $Json.name("same");
  }
}
struct UVal $Json.discriminator(name = "tag", valueName = "v") {
  union {
    a @0 :Int32 $Json.name("same");
    b @1 :Int32 $Json.name("same");
  }
}
struct UBoth $Json.discriminator(name = "tag") {
  union {
    a @0 :Arm1 $Json.flatten() $Json.name("same");
    b @1 :Arm1 $Json.flatten() $Json.name("same");
  }
}
struct UOk $Json.discriminator(name = "tag") {
  union {
    a @0 :Arm1 $Json.flatten();
    b @1 :Arm2 $Json.flatten();
  }
}
struct UShare $Json.discriminator(name = "tag") {
  union {
    a @0 :Arm1 $Json.flatten();
    b @1 :Arm1 $Json.flatten();
  }
}
struct UKeep $Json.discriminator(name = "tag", valueName = "v") {
  a @0 :Int32;
  union {
    b @1 :Int32;
    c @2 :Int32 $Json.name("a");
  }
}
EOF
reject "$work/disc-name.capnp" UFlat '{}' "inserted row already exists in table"
ora_disc "$work/disc-name.capnp" UFlat '{}' "inserted row already exists in table"
reject "$work/disc-name.capnp" UVal '{}' "inserted row already exists in table"
ora_disc "$work/disc-name.capnp" UVal '{}' "inserted row already exists in table"
reject "$work/disc-name.capnp" UBoth '{}' "inserted row already exists in table"
ora_disc "$work/disc-name.capnp" UBoth '{}' "inserted row already exists in table"
match "$work/disc-name.capnp" UOk '{"tag":"a","x":1}'
match "$work/disc-name.capnp" UShare '{"tag":"b","x":2}'
match "$work/disc-name.capnp" UKeep '{"a":1,"tag":"b","v":2}'

# A non-flattened union has no default tag name.
# The field name is that default only after flatten.
json_same() {
  local src=$1 typ=$2 json=$3
  compile "$src"
  "$helper" "$work/req.bin" "$typ" "$json" "$work/lib.json" short >"$work/got.txt"
  local rc
  rc=$(awk '/^rc /{print $2}' "$work/got.txt")
  if [[ $rc != 0 ]]; then
    echo "flat-names $typ short rc $rc" >&2
    cat "$work/got.txt" >&2
    exit 1
  fi
  printf '%s' "$json" | capnp convert -I"$CAPNP_INC" --no-standard-import \
    json:binary "$src" "$typ" >"$work/ora.bin"
  capnp convert -I"$CAPNP_INC" --no-standard-import \
    binary:json "$src" "$typ" <"$work/ora.bin" >"$work/ora.json"
  python3 - "$typ" "$work/ora.json" "$work/lib.json" <<'PY'
import json, sys
typ, ora, lib = sys.argv[1:]
a = json.dumps(json.load(open(ora)), separators=(",", ":"), ensure_ascii=False)
b = json.dumps(json.load(open(lib)), separators=(",", ":"), ensure_ascii=False)
if a != b:
    sys.stderr.write("flat-names %s json %s != %s\n" % (typ, b, a))
    raise SystemExit(1)
PY
}
cat >"$work/bare-union.capnp" <<'EOF'
@0xe4a8c0ffee2600e8;
using Json = import "/capnp/compat/json.capnp";
struct Bare {
  x @0 :Int32;
  u :union $Json.discriminator(valueName = "v") {
    a @1 :Int32;
    b @2 :Text;
  }
}
struct Named {
  x @0 :Int32;
  u :union $Json.discriminator(name = "tag", valueName = "v") {
    a @1 :Int32;
    b @2 :Text;
  }
}
struct FlatU {
  u :union $Json.flatten() $Json.discriminator() {
    a @0 :Int32;
    b @1 :Text;
  }
  z @2 :Int32;
}
EOF
json_same "$work/bare-union.capnp" Bare '{"x":1,"u":{"v":5}}'
json_same "$work/bare-union.capnp" Named '{"x":1,"u":{"tag":"a","v":4}}'
json_same "$work/bare-union.capnp" FlatU '{"u":"b","b":"q","z":1}'

# Flattened Wrap structs inside Hold.
# Cap'n Proto 1.6.1 writes 112, 144, 152, 416, and 520 bytes.
# The counts are 10, 14, 15, 48, and 61.
hold_typ() {
  local n=$1 typ=Leaf i=0
  while [[ $i -lt $n ]]; do
    typ="Wrap(${typ})"
    i=$((i + 1))
  done
  printf '%s' "$typ"
}
hold_bytes() {
  local n
  n=$(wc -c <"$work/ora.bin")
  n=${n//[[:space:]]/}
  if [[ $n -ne $1 ]]; then
    echo "flat-names hold bytes $n want $1" >&2
    exit 1
  fi
}
for spec in 10:112 14:144 15:152 48:416 61:520; do
  n=${spec%%:*}
  want=${spec##*:}
  typ=$(hold_typ "$n")
  cat >"$work/holdf.capnp" <<EOF
@0xe4a8c0ffee260079;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T \$Json.flatten(); }
struct Hold { w @0 :${typ} \$Json.flatten(); }
EOF
  match "$work/holdf.capnp" Hold '{"v":1}'
  hold_bytes "$want"
done

# Aliases pass the parenthesis cap of 61 Wrap structs.
# Cap'n Proto 1.6.1 capnp convert writes 1048, 1056, 1632, and 8032 bytes.
# The counts are 127, 128, 200, and 1000.
# The size walk of a flattened field type is bounded by the message size.
hold_alias() {
  local n=$1 i=1
  cat <<EOF
@0xe4a8c0ffee26007a;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T \$Json.flatten(); }
struct Hold { w @0 :W${n} \$Json.flatten(); }
using W0 = Leaf;
EOF
  while [[ $i -le $n ]]; do
    echo "using W${i} = Wrap(W$((i - 1)));"
    i=$((i + 1))
  done
}
for spec in 127:1048 128:1056 200:1632 1000:8032; do
  hold_alias "${spec%%:*}" >"$work/holda.capnp"
  match "$work/holda.capnp" Hold '{"v":1}'
  hold_bytes "${spec##*:}"
done

# The 1000 chain encodes back to the short text {"v":1}.
# Cap'n Proto 1.6.1 capnp convert --short binary:json writes that text.
# The helper reads the data message with no nesting limit, as capnp convert
# does, so only the schema walk is under test.
"$helper" "$work/req.bin" Hold '{"v":1}' "$work/short.json" deep >"$work/got.txt"
if [[ $(cat "$work/short.json") != '{"v":1}' ]]; then
  echo "flat-names hold 1000 short json" >&2
  cat "$work/got.txt" "$work/short.json" >&2
  exit 1
fi
# The same 1000 load and encode at a 256 KiB stack.
(
  ulimit -s 256
  "$helper" "$work/req.bin" Hold '{"v":1}' "$work/lib.bin" >"$work/got.txt"
)
cmp "$work/lib.bin" "$work/ora.bin"

# 60 aliases of 50 Wrap structs each form a chain of 3000.
# Cap'n Proto 1.6.1 capnp convert writes 24056 bytes.
# At 66 aliases its compiler overflows an 8 MiB stack.
{
  cat <<'EOF'
@0xe4a8c0ffee26007a;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T $Json.flatten(); }
struct Hold { w @0 :W60 $Json.flatten(); }
using W0 = Leaf;
EOF
  wopen=$(printf 'Wrap(%.0s' $(seq 1 50))
  wclose=$(printf ')%.0s' $(seq 1 50))
  for i in $(seq 1 60); do
    echo "using W${i} = ${wopen}W$((i - 1))${wclose};"
  done
} >"$work/holds.capnp"
match "$work/holds.capnp" Hold '{"v":1}'
hold_bytes 24056

# A binding type that points back at the Hold.w Type struct is a cycle.
# Cap'n Proto 1.6.1 capnpc-c++ reads that request and reports
# nestingLimit > 0. The size walk stops at its depth bound and writes 0 bytes.
hold_alias 6 >"$work/holdc.capnp"
compile "$work/holdc.capnp"
python3 - "$work/req.bin" <<'PY'
import struct
import sys

path = sys.argv[1]
data = bytearray(open(path, "rb").read())
assert struct.unpack_from("<I", data, 0)[0] == 0
base = 8


def word(i):
    return struct.unpack_from("<Q", data, base + 8 * i)[0]


def off(v):
    o = (v >> 2) & 0x3FFFFFFF
    return o - (1 << 30) if o & 0x20000000 else o


def sptr(i):
    v = word(i)
    assert v & 3 == 0
    return i + 1 + off(v), (v >> 32) & 0xFFFF, (v >> 48) & 0xFFFF


def comp(i):
    v = word(i)
    assert v & 3 == 1 and (v >> 32) & 7 == 7
    s = i + 1 + off(v)
    tag = word(s)
    n = (tag >> 2) & 0x3FFFFFFF
    dw, pw = (tag >> 32) & 0xFFFF, (tag >> 48) & 0xFFFF
    return [(s + 1 + k * (dw + pw), dw, pw) for k in range(n)]


def text(i):
    v = word(i)
    s = i + 1 + off(v)
    return bytes(data[base + 8 * s : base + 8 * s + (v >> 35) - 1]).decode()


def bind_loc(t):
    b = sptr(t[0] + t[1])
    sc = comp(b[0] + b[1])[0]
    bd = comp(sc[0] + sc[1])[0]
    return bd[0] + bd[1]


root = sptr(0)
nodes = comp(root[0] + root[1])
hold = [n for n in nodes if text(n[0] + n[1]).endswith(":Hold")][0]
field = comp(hold[0] + hold[1] + 3)[0]
t0 = sptr(field[0] + field[1] + 2)
loc = bind_loc(sptr(bind_loc(t0)))
rel = (t0[0] - (loc + 1)) & 0x3FFFFFFF
struct.pack_into("<Q", data, base + 8 * loc, (rel << 2) | (t0[1] << 32) | (t0[2] << 48))
open(path, "wb").write(data)
PY
"$helper" "$work/req.bin" Hold '{"v":1}' "$work/lib.bin" >"$work/got.txt"
if ! grep -Fx "rc 2" "$work/got.txt" >/dev/null ||
  ! grep -F "nestingLimit > 0" "$work/got.txt" >/dev/null ||
  [[ $(wc -c <"$work/lib.bin") -ne 0 ]]; then
  echo "flat-names hold cycle" >&2
  cat "$work/got.txt" >&2
  exit 1
fi

# Pair(P, P) repeated 14 times names 16384 flattened leaves.
# Cap'n Proto 1.6.1 capnp convert loads it and writes 256 bytes.
# Each step doubles the request, so the walk budget doubles with it.
{
  cat <<'EOF'
@0xe4a8c0ffee26008a;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Pair(T, U) {
  a @0 :T $Json.flatten(prefix = "a");
  b @1 :U $Json.flatten(prefix = "b");
}
struct Hold { w @0 :P14 $Json.flatten(); }
using P0 = Leaf;
EOF
  for i in $(seq 1 14); do
    echo "using P${i} = Pair(P$((i - 1)), P$((i - 1)));"
  done
} >"$work/holdp.capnp"
match "$work/holdp.capnp" Hold '{"aaaaaaaaaaaaaav":1}'
hold_bytes 256

# At 17 steps the request is 18880144 bytes and the type reads pass the
# 8 Mi word traversal limit of the request reader.
# Cap'n Proto 1.6.1 capnp convert compiles in process with no reader and
# writes 304 bytes. The library names the limit it reached.
{
  head -n 9 "$work/holdp.capnp" | sed 's/:P14 /:P17 /'
  for i in $(seq 1 17); do
    echo "using P${i} = Pair(P$((i - 1)), P$((i - 1)));"
  done
} >"$work/holdp17.capnp"
reject "$work/holdp17.capnp" Hold '{"aaaaaaaaaaaaaaaaav":1}' \
  "Exceeded message traversal limit.  See capnp::ReaderOptions.; fieldName = a"
rm -f "$work/req.bin"

# 15 flattened Wrap structs fail allocation 76.
# 61 flattened Wrap structs fail allocation 168.
# Each path returns 5 and leaves 0 live blocks.
edge_live() {
  local n=$1 at=$2 typ rc live hs
  typ=$(hold_typ "$n")
  cat >"$work/holdedge.capnp" <<EOF
@0xe4a8c0ffee260081;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T \$Json.flatten(); }
struct Hold { w @0 :${typ} \$Json.flatten(); }
EOF
  compile "$work/holdedge.capnp"
  set +e
  "$helper" alloc "$work/req.bin" Hold '{"v":1}' "$at" >"$work/edge.txt"
  hs=$?
  set -e
  if [[ $hs -eq 77 ]]; then
    return 0
  fi
  if [[ $hs -ne 0 ]]; then
    echo "flat-names edge brand $n helper $hs" >&2
    cat "$work/edge.txt" >&2
    exit 1
  fi
  rc=$(awk '/^rc /{print $2}' "$work/edge.txt")
  live=$(awk '/^live /{print $2}' "$work/edge.txt")
  if [[ $rc -ne 5 || $live -ne 0 ]]; then
    echo "flat-names edge brand $n rc $rc live $live" >&2
    cat "$work/edge.txt" >&2
    exit 1
  fi
}
edge_live 15 76
edge_live 61 168

# Pair carries 2 bindings. A failed copy of its brand returns an allocation
# error and leaves 0 live blocks. The first count that returns 0 ends the loop.
cat >"$work/pairbrand.capnp" <<'EOF'
@0xe4a8c0ffee260092;
struct Pair(T, U) { x @0 :T; y @1 :U; }
struct Root { w @0 :Int32; g @1 :Pair(Pair(Text, Data), Text); }
EOF
compile "$work/pairbrand.capnp"
at=0
while :; do
  prc=0
  "$helper" alloc "$work/req.bin" Root '{"w":3,"g":{"x":{"x":"x"}}}' "$at" \
    >"$work/pair.txt" 2>/dev/null || prc=$?
  if [[ $prc == 77 ]]; then
    break
  fi
  if [[ $prc != 0 ]] || ! grep -Fx "live 0" "$work/pair.txt" >/dev/null; then
    echo "flat-names pair brand allocation $at exit $prc" >&2
    cat "$work/pair.txt" >&2
    exit 1
  fi
  if grep -Fx "rc 0" "$work/pair.txt" >/dev/null; then
    break
  fi
  at=$((at + 1))
  if [[ $at -gt 2000 ]]; then
    echo "flat-names pair brand allocation did not finish" >&2
    exit 1
  fi
done

# A Hold field of 14 or 15 nested Wrap structs encodes.
# Cap'n Proto 1.6.1 capnp convert writes 144 and 152 bytes.
# capnpc-c++ reads the request at nestingLimit 64 and exits 1 at 15.
# capnp convert compiles in process with no reader, and the library follows
# it, as a SchemaLoader over the request read with no nesting limit does.
plain_json() {
  python3 -c 'import sys
n = int(sys.argv[1])
s = "{\"v\":1}"
for _ in range(n):
    s = "{\"inner\":" + s + "}"
sys.stdout.write("{\"w\":" + s + "}")' "$1"
}
cat >"$work/hold14.capnp" <<EOF
@0xe4a8c0ffee26007a;
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T; }
struct Hold { w @0 :$(hold_typ 14); }
EOF
match "$work/hold14.capnp" Hold "$(plain_json 14)"
hold_bytes 144
cat >"$work/hold15.capnp" <<EOF
@0xe4a8c0ffee26007b;
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T; }
struct Hold { w @0 :$(hold_typ 15); }
EOF
match "$work/hold15.capnp" Hold "$(plain_json 15)"
hold_bytes 152

# A sibling $Json.flatten does not change that 15 Wrap field.
# Cap'n Proto 1.6.1 capnp convert writes 40 bytes for the Leaf sibling.
# It reports that only struct types can be flattened for the Text sibling.
cat >"$work/holdmix.capnp" <<EOF
@0xe4a8c0ffee26007c;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T; }
struct Hold {
  w @0 :$(hold_typ 15);
  side @1 :Leaf \$Json.flatten();
}
EOF
match "$work/holdmix.capnp" Hold '{"v":1}'
hold_bytes 40
cat >"$work/holdtext.capnp" <<EOF
@0xe4a8c0ffee26007d;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T; }
struct Hold {
  w @0 :$(hold_typ 15);
  side @1 :Text \$Json.flatten();
}
EOF
reject "$work/holdtext.capnp" Hold '{"v":1}' \
  "only struct types can be flattened"

cxx=$(dirname "$capnp_bin")/capnpc-c++
if [[ ! -x $cxx ]]; then
  echo "flat-names no capnpc-c++" >&2
  exit 1
fi
mkdir -p "$work/cxx14" "$work/cxx15" "$work/cxxmix"
if ! capnp compile -I"$CAPNP_INC" -oc++:"$work/cxx14" "$work/hold14.capnp" \
  >"$work/cxx14.out" 2>"$work/cxx14.err"; then
  echo "flat-names capnpc-c++ 14" >&2
  cat "$work/cxx14.err" >&2
  exit 1
fi
if capnp compile -I"$CAPNP_INC" -oc++:"$work/cxx15" "$work/hold15.capnp" \
  >"$work/cxx15.out" 2>"$work/cxx15.err"; then
  echo "flat-names capnpc-c++ 15 accepted" >&2
  exit 1
fi
if ! grep -F "nestingLimit > 0" "$work/cxx15.err" >/dev/null; then
  echo "flat-names capnpc-c++ 15" >&2
  cat "$work/cxx15.err" >&2
  exit 1
fi
if capnp compile -I"$CAPNP_INC" -oc++:"$work/cxxmix" "$work/holdmix.capnp" \
  >"$work/cxxmix.out" 2>"$work/cxxmix.err"; then
  echo "flat-names capnpc-c++ mixed accepted" >&2
  exit 1
fi
if ! grep -F "nestingLimit > 0" "$work/cxxmix.err" >/dev/null; then
  echo "flat-names capnpc-c++ mixed" >&2
  cat "$work/cxxmix.err" >&2
  exit 1
fi

# Plain Wrap chains through aliases load at every length.
# Cap'n Proto 1.6.1 capnp convert writes 40 bytes for {"w":{"inner":{}}}
# at 64, 512, and 1000, and capnp convert --short writes that text back.
for n in 64 512 1000; do
  {
    echo '@0xe4a8c0ffee2600a2;'
    echo 'struct Leaf { v @0 :Int32; }'
    echo 'struct Wrap(T) { inner @0 :T; }'
    echo "struct Hold { w @0 :W${n}; }"
    echo 'using W0 = Leaf;'
    for i in $(seq 1 "$n"); do
      echo "using W${i} = Wrap(W$((i - 1)));"
    done
  } >"$work/holdw.capnp"
  match "$work/holdw.capnp" Hold '{"w":{"inner":{}}}'
  hold_bytes 40
  "$helper" "$work/req.bin" Hold '{"w":{"inner":{}}}' "$work/short.json" \
    short >"$work/got.txt"
  if [[ $(cat "$work/short.json") != '{"w":{"inner":{}}}' ]]; then
    echo "flat-names plain $n short json" >&2
    cat "$work/got.txt" "$work/short.json" >&2
    exit 1
  fi
done

# A superclass brand, a method brand, a const type and an annotation type
# use 1 plain chain of 512.
# Cap'n Proto 1.6.1 loads, encodes and evaluates every type below, and
# capnp eval -ojson of the const is the byte oracle.
plain_alias() {
  local n=$1 i=1
  cat <<EOF
@0xe4a8c0ffee260095;
struct Wrap(T) { v @0 :T; }
interface I(T) {}
using W0 = Text;
using J0 = Text;
EOF
  while [[ $i -le $n ]]; do
    echo "using W${i} = Wrap(W$((i - 1)));"
    echo "using J${i} = I(J$((i - 1)));"
    i=$((i + 1))
  done
  cat <<EOF
struct Root { f @0 :W${n}; g @1 :W${n}; }
interface Deep extends (J${n}) {
  m @0 W${n} -> W${n};
  n @1 (a :W${n}) -> (b :J${n});
}
const c :W${n} = (v = (v = (v = ())));
annotation ann(struct) :W${n};
struct Marked \$ann(v = (v = ())) { x @0 :Int32; }
EOF
}
plain_alias 512 >"$work/plaina.capnp"
match "$work/plaina.capnp" Root '{"f":{"v":{"v":{}}},"g":{}}'
match "$work/plaina.capnp" Marked '{"x":3}'
reject "$work/plaina.capnp" Deep '{}' "unknown type"
if grep -F "nestingLimit > 0" "$work/got.txt" >/dev/null; then
  echo "flat-names plain 512 interface reported nesting" >&2
  exit 1
fi
"$helper" evaljson "$work/req.bin" c "$work/lib.json" >"$work/got.txt"
capnp eval -I"$CAPNP_INC" -ojson "$work/plaina.capnp" c >"$work/ora.json"
printf '\n' >>"$work/lib.json"
if ! grep -Fx "rc 0" "$work/got.txt" >/dev/null ||
  ! cmp "$work/lib.json" "$work/ora.json"; then
  echo "flat-names plain 512 const" >&2
  cat "$work/got.txt" >&2
  exit 1
fi

# Brands of 1000 levels in a superclass, a method, a const, and an
# annotation type. SchemaLoader 1.6.1 over this request read with
# nestingLimit 1 << 30 loads all 9 nodes, and at 64 it reports
# nestingLimit > 0. The interfaces are unknown type to the JSON decoder.
{
  echo '@0xe4a8c0ffee2600a1;'
  echo 'struct Leaf { v @0 :Int32; }'
  echo 'struct Wrap(T) { inner @0 :T; }'
  echo 'interface A(T) {}'
  echo 'interface Sup extends (A1000) {}'
  echo 'interface M { m @0 W1000 -> W1000; }'
  echo 'const c :W1000 = ();'
  echo 'annotation an(struct) :W1000;'
  echo 'struct Hold $an() { w @0 :Int32; }'
  echo 'using W0 = Leaf;'
  echo 'using A0 = A(Text);'
  for i in $(seq 1 1000); do
    echo "using W${i} = Wrap(W$((i - 1)));"
    echo "using A${i} = A(A$((i - 1)));"
  done
} >"$work/brandmix.capnp"
match "$work/brandmix.capnp" Hold '{"w":1}'
for typ in Sup M; do
  reject "$work/brandmix.capnp" "$typ" '{}' "unknown type"
  if grep -F "nestingLimit > 0" "$work/got.txt" >/dev/null; then
    echo "flat-names brand 1000 $typ reported nesting" >&2
    exit 1
  fi
done

# 15 and 16 applications of A(Text) load.
# SchemaLoader 1.6.1 over the 16 request read with nestingLimit 1 << 30
# loads 3 nodes. The interface text is unknown type.
brand_apps() {
  local n=$1
  local t=Text
  local i=0
  while [[ $i -lt $n ]]; do
    t="A(${t})"
    i=$((i + 1))
  done
  printf '%s' "$t"
}
cat >"$work/brand15.capnp" <<EOF
@0xe4a8c0ffee26007e;
interface A(T) {}
interface BadIface extends ($(brand_apps 15)) {}
EOF
reject "$work/brand15.capnp" BadIface '{}' "unknown type"
if grep -F "nestingLimit > 0" "$work/got.txt" >/dev/null; then
  echo "flat-names brand 15 reported nesting" >&2
  exit 1
fi
cat >"$work/brand16.capnp" <<EOF
@0xe4a8c0ffee26007f;
interface A(T) {}
interface BadIface extends ($(brand_apps 16)) {}
EOF
reject "$work/brand16.capnp" BadIface '{}' "unknown type"
if grep -F "nestingLimit > 0" "$work/got.txt" >/dev/null; then
  echo "flat-names brand 16 reported nesting" >&2
  exit 1
fi

# Grow names Grow(Box(T)), so each step is a new brand and there is no last
# handler. Cap'n Proto 1.6.1 overflows its stack. The library writes 0 bytes.
cat >"$work/grow.capnp" <<'EOF'
@0xe4a8c0ffee260090;
using Json = import "/capnp/compat/json.capnp";
struct Box(T) { b @0 :T; }
struct Cup(T) { c @0 :T; }
struct Pair(T, U) { x @0 :T; y @1 :U; }
struct Grow(T) { v @0 :Int32; next @1 :Grow(Box(T)); }
struct Flat(T) {
  v @0 :Int32;
  next @1 :Flat(Box(T)) $Json.flatten(prefix = "n");
}
struct Fork(T) { a @0 :Fork(Box(T)); b @1 :Fork(Cup(T)); }
struct Twice(T) { a @0 :Twice(Pair(T, T)); }
struct Root { w @0 :Int32; g @1 :Grow(Text); }
struct RootFlat { w @0 :Int32; g @1 :Flat(Text); }
struct RootFork { w @0 :Int32; g @1 :Fork(Text); }
struct RootTwice { w @0 :Int32; g @1 :Twice(Text); }
const ex :Root = (w = 7);
EOF
for spec in Root:Grow RootFlat:Flat RootFork:Fork RootTwice:Twice; do
  reject "$work/grow.capnp" "${spec%%:*}" '{"w":7}' \
    "too many generic type bindings for JSON; typeName = ${work#/}/grow.capnp:${spec##*:}"
done

# 6 MiB of Data adds no pointer words, so the budget and the type depth stay
# where the request without it puts them.
# Against the same request without the Data, the base library adds 1 MiB
# of peak RSS on Root, and a budget that grew with every request word
# added 82 MiB.
# The bounds of 32 MiB more peak RSS and 20 s leave room for slow and
# instrumented runs.
capnp compile -I"$CAPNP_INC" -o- "$work/grow.capnp" >"$work/grow.bin"
{
  sed 's/^@0xe4a8c0ffee260090;$/@0xe4a8c0ffee260094;/' "$work/grow.capnp"
  printf 'const pad :Data = 0x"'
  head -c 6291456 /dev/zero | od -An -v -tx1 | tr -d ' \n'
  printf '";\n'
} >"$work/growpad.capnp"
for spec in Root:Grow RootFlat:Flat RootFork:Fork RootTwice:Twice; do
  reject "$work/growpad.capnp" "${spec%%:*}" '{"w":7}' \
    "too many generic type bindings for JSON; typeName = ${work#/}/growpad.capnp:${spec##*:}"
  python3 - "$helper" "$work/grow.bin" "$work/req.bin" "${spec%%:*}" \
    "$work/lib.bin" <<'PY'
import resource
import subprocess
import sys
import time

helper, plain, padded, typ, out = sys.argv[1:6]
# ru_maxrss counts bytes on macOS and KiB elsewhere.
unit = 1024 if sys.platform == "darwin" else 1


def run(req):
    t = time.monotonic()
    subprocess.run([helper, req, typ, '{"w":7}', out], check=True,
                   stdout=subprocess.DEVNULL)
    return (time.monotonic() - t,
            resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss // unit)


_, base = run(plain)
secs, peak = run(padded)
if secs > 20 or peak - base > 32 * 1024:
    sys.exit("flat-names growpad %s %.2f s %d KiB over %d KiB"
             % (typ, secs, peak - base, base))
PY
done

# JSON eval of that const uses the same budgeted walk.
# 20 nested Twice values would otherwise keep copying brands.
compile "$work/grow.capnp"
"$helper" evaljson "$work/req.bin" ex "$work/lib.bin" >"$work/got.txt"
rc=$(awk '/^rc /{print $2}' "$work/got.txt")
if [[ $rc != 2 ]]; then
  echo "flat-names eval rc $rc" >&2
  cat "$work/got.txt" >&2
  exit 1
fi
if [[ ! -f $work/lib.bin || $(wc -c <"$work/lib.bin") -ne 0 ]]; then
  echo "flat-names eval wrote bytes" >&2
  exit 1
fi
if ! grep -F "too many generic type bindings for JSON" "$work/got.txt" >/dev/null; then
  echo "flat-names eval missing error" >&2
  cat "$work/got.txt" >&2
  exit 1
fi

# 1 binary eval of that const follows the JSON eval on the same dyn object.
# The binary eval of that const returns an empty dyn error.
"$helper" evalkeep "$work/req.bin" ex "$work/lib.bin" >"$work/got.txt"
rc=$(awk '/^rc /{print $2}' "$work/got.txt")
src=$(awk '/^struct_rc /{print $2}' "$work/got.txt")
mrc=$(awk '/^miss_rc /{print $2}' "$work/got.txt")
if [[ $rc != 2 || $src != 0 || $mrc != 2 ]]; then
  echo "flat-names evalkeep rc $rc struct $src miss $mrc" >&2
  cat "$work/got.txt" >&2
  exit 1
fi
if [[ ! -f $work/lib.bin || $(wc -c <"$work/lib.bin") -eq 0 ]]; then
  echo "flat-names evalkeep wrote 0 bytes" >&2
  exit 1
fi
if [[ -n $(sed -n 's/^struct_err //p' "$work/got.txt") || -n $(sed -n 's/^miss_err //p' "$work/got.txt") ]]; then
  echo "flat-names evalkeep stale error" >&2
  cat "$work/got.txt" >&2
  exit 1
fi

# Fat repeats T 4096 times in 1 field type. The third brand would read more
# than 16000000 bindings, so the type read itself stops at the walk budget.
pair12=T
for _ in $(seq 1 12); do
  pair12="Pair(${pair12}, ${pair12})"
done
cat >"$work/fat.capnp" <<EOF
@0xe4a8c0ffee260093;
struct Pair(T, U) { x @0 :T; y @1 :U; }
struct Fat(T) { a @0 :Fat(${pair12}); }
struct Root { w @0 :Int32; g @1 :Fat(Text); }
EOF
reject "$work/fat.capnp" Root '{"w":7}' \
  "too many generic type bindings for JSON"

# 3 uses of 1 struct that flattens 40 Wrap structs form 1 finite chain of 120.
wrap40=T
for _ in $(seq 1 40); do
  wrap40="Wrap(${wrap40})"
done
cat >"$work/wrap120.capnp" <<EOF
@0xe4a8c0ffee260091;
using Json = import "/capnp/compat/json.capnp";
struct Leaf { v @0 :Int32; }
struct Wrap(T) { inner @0 :T \$Json.flatten(); }
struct Big(T) { x @0 :${wrap40} \$Json.flatten(); }
struct Root { r @0 :Big(Big(Big(Leaf))) \$Json.flatten(); }
EOF
match "$work/wrap120.capnp" Root '{"v":5}'
