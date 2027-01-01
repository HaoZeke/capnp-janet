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
# A top-level struct wins over a nested struct with the same short name,
# for eval paths and for the root type of convert.
cat >"$TMP/shadow-struct.capnp" <<'EOF'
@0xd1c3a2b4e5f6071c;
struct H { struct S { x @0 :Int32 = 5; } }
struct S { x @0 :Int32 = 7; y @1 :Text; }
EOF
for expr in S.x H.S.x; do
  check "$TMP/shadow-struct.capnp" "$expr"
done
for type in S H.S; do
  printf '(x = 3)' | capnp convert text:binary "$TMP/shadow-struct.capnp" "$type" >"$TMP/ref.bin"
  printf '(x = 3)' | "$BIN" convert text:binary "$TMP/shadow-struct.capnp" "$type" >"$TMP/ours.bin"
  cmp "$TMP/ref.bin" "$TMP/ours.bin"
done
printf '(x = 3, y = "t")' | capnp convert text:json "$TMP/shadow-struct.capnp" S >"$TMP/ref.txt"
printf '(x = 3, y = "t")' | "$BIN" convert text:json "$TMP/shadow-struct.capnp" S >"$TMP/ours.txt"
cmp "$TMP/ref.txt" "$TMP/ours.txt"
# Scoped names, imported types and nested-only names keep resolving.
cat >"$TMP/lib.capnp" <<'EOF'
@0xd1c3a2b4e5f60720;
struct Lib { v @0 :Int32 = 11; inner @1 :Inner; struct Inner { w @0 :Int32 = 12; } }
enum Color { red @0; green @1; }
EOF
cat >"$TMP/main.capnp" <<'EOF'
@0xd1c3a2b4e5f60721;
using L = import "lib.capnp";
struct M { l @0 :L.Lib; c @1 :L.Color = green; n @2 :Inner2; struct Inner2 { q @0 :Int32 = 15; } }
struct Nest { const only :Int32 = 16; struct Leaf { z @0 :Int32 = 17; } }
const m :M = (l = (v = 1, inner = (w = 2)), c = red, n = (q = 3));
EOF
for expr in m m.l.inner.w m.c M.c M.Inner2.q Nest.only Nest.Leaf.z; do
  check "$TMP/main.capnp" "$expr"
done
for type in M M.Inner2 Nest.Leaf; do
  printf '()' | capnp convert text:binary "$TMP/main.capnp" "$type" >"$TMP/ref.bin"
  printf '()' | "$BIN" convert text:binary "$TMP/main.capnp" "$type" >"$TMP/ours.bin"
  cmp "$TMP/ref.bin" "$TMP/ours.bin"
done
# capnp eval and convert reject a bare nested or imported name, and so does
# capnp-eval, with the same message after the program name.
rejects() {
  local ref ours
  ref=$(capnp "$@" <"$TMP/in.txt" 2>&1 >/dev/null | head -1) && true
  ours=$("$BIN" "$@" <"$TMP/in.txt" 2>&1 >/dev/null) && {
    echo "capnp-eval $*: expected a failure" >&2
    exit 1
  }
  [[ "${ref#*: }" == "${ours#capnp-eval: }" ]] || {
    echo "capnp-eval $*: '$ours' differs from '$ref'" >&2
    exit 1
  }
}
printf '()' >"$TMP/in.txt"
for expr in Inner2.q only Leaf.z Lib.v Inner.w; do
  rejects eval "$TMP/main.capnp" "$expr"
done
for type in Inner Leaf Leaf.X; do
  rejects convert text:json "$TMP/main.capnp" "$type"
done
# Eval paths go through `using` aliases: of an import, of a node in an
# import, of a local node, nested in a struct, and inside an imported file.
# The import is compiled again for nodes the main request leaves out.
mkdir -p "$TMP/alias/sub"
cat >"$TMP/alias/sub/deep.capnp" <<'EOF'
@0xd1c3a2b4e5f60740;
const deepConst :Int32 = 21;
EOF
cat >"$TMP/alias/lib.capnp" <<'EOF'
@0xd1c3a2b4e5f60741;
using D = import "sub/deep.capnp";
struct Lib { v @0 :Int32 = 11; struct In { const ic :Int32 = 4; } }
const libConst :Int32 = 5;
const libStruct :Lib = (v = 12);
using Inner = Lib.In;
EOF
cat >"$TMP/alias/sub/m.capnp" <<'EOF'
@0xd1c3a2b4e5f60742;
using L = import "../lib.capnp";
using LL = import "../lib.capnp".Lib;
using import "../lib.capnp".libConst;
using cc = c;
using N = H.S;
using hk = H.k;
using Dot = .H;
using chain = Dot.k;
# using Fake = H;
const s :Text = "using Str = H;";
struct H { const k :Int32 = 3; struct S { const q :Int32 = 8; } using Ins = S; }
struct T { nums @0 :List(Int32) = [1, 2, 3]; }
const c :T = ();
EOF
for expr in L.Lib.v L.libConst L.libStruct L.libStruct.v LL.v LL.In.ic \
  libConst cc 'cc.nums[1]' N.q hk Dot.k chain L.Inner.ic L.D.deepConst \
  H.Ins.q; do
  check "$TMP/alias/sub/m.capnp" "$expr"
done
check "$TMP/alias/sub/m.capnp" L.libStruct -ojson
check "$TMP/alias/sub/m.capnp" LL.In.ic -I"$TMP/alias"
for expr in L L.Lib LL N L.nope LL.nope cc.nope Fake Str; do
  rejects eval "$TMP/alias/sub/m.capnp" "$expr"
done
# A root type of encode, decode and convert is read the same way.
# Output, exit status and the last line of stderr match capnp.
same_run() {
  local ref ours
  ref=$(
    capnp "$@" <"$TMP/in.bin" 2>"$TMP/ref.err" | od -An -tx1
    echo "rc ${PIPESTATUS[0]}"
  ) || true
  ours=$(
    "$BIN" "$@" <"$TMP/in.bin" 2>"$TMP/ours.err" | od -An -tx1
    echo "rc ${PIPESTATUS[0]}"
  ) || true
  ref="$ref $(sed -E "/^Try 'capnp/d; s/^capnp [a-z]+: //" "$TMP/ref.err" |
    tail -1)"
  ours="$ours $(tail -1 "$TMP/ours.err" | sed 's/^capnp-eval: //')"
  [[ "$ref" == "$ours" ]] || {
    echo "capnp-eval $*: '$ours' differs from '$ref'" >&2
    exit 1
  }
}
M="$TMP/alias/sub/m.capnp"
for type in LL L.Lib L.Lib.In L.Inner .LL N H.Ins Dot Dot.S .Dot.Ins L \
  cc L.libConst H.k L.nope LL.nope Dot.nope .H.S.x 'cc.x' .nope; do
  printf '()' >"$TMP/in.bin"
  same_run encode "$M" "$type"
  printf '(v = 9)' | capnp encode "$M" LL >"$TMP/in.bin"
  same_run decode "$M" "$type"
  same_run convert binary:json "$M" "$type"
done
# The compiler only loads the nodes of an imported file that a path or
# root type names, so an error elsewhere in that file, or a failed import
# in it, leaves the other names resolving. Names the error removes fail
# as not defined.
B="$TMP/broken"
mkdir -p "$B/lib/sub" "$B/inc"
printf 'hello' >"$B/lib/blob.txt"
cat >"$B/inc/sys.capnp" <<'EOF'
@0xd1c3a2b4e5f607a0;
const sysConst :Int32 = 31;
const sysBad :Text = 5;
struct SysS { s @0 :Int32 = 32; }
EOF
cat >"$B/lib/sub/deep.capnp" <<'EOF'
@0xd1c3a2b4e5f607a1;
using Missing = import "nothere.capnp";
struct DS { d @0 :Int32 = 22; bad @1 :Nope; struct DI { const di :Int32 = 23; } }
struct DOk { e @0 :Int32 = 24; g :group { h @1 :Int32 = 25; }
  struct In { const k :Int32 = 26; using Bk = DOk; } }
const deepConst :Int32 = 21;
EOF
cat >"$B/lib/mid.capnp" <<'EOF'
@0xd1c3a2b4e5f607a2;
using D = import "sub/deep.capnp";
using Sy = import "/sys.capnp";
using Gone = import "missing.capnp";
using GoneX = import "missing.capnp".X;
using Wrong = D.nope;
const blob :Data = embed "blob.txt";
const blobMissing :Data = embed "none.txt";
struct MS {
  m @0 :Int32 = 41;
  using Up = D.DOk;
  struct Bad { x @0 :Nope; }
  struct MI { const mi :Int32 = 42; using Back = MS; }
}
using MSA = MS;
const midConst :Int32 = 43;
EOF
cat >"$B/lib/main.capnp" <<'EOF'
@0xd1c3a2b4e5f607a3;
using M = import "mid.capnp";
using MD = M.D;
using DOkA = import "sub/deep.capnp".DOk;
const top :Int32 = 1;
EOF
printf '()' >"$TMP/in.bin"
for expr in top M.midConst M.MSA.m M.MS.MI.mi M.MS.MI.Back.m M.MS.Up.e \
  M.MS.Up.In.Bk.e M.D.deepConst MD.DOk.In.k M.D.DS.DI.di M.Sy.sysConst \
  M.blob DOkA.In.k M.D.DS M.MS.Bad M.D.Missing M.Gone M.Gone.X M.GoneX \
  M.Wrong M.Wrong.x M.nope MD.nope; do
  same_run eval -I"$B/inc" "$B/lib/main.capnp" "$expr"
done
for type in M.MS DOkA M.MS.Up MD.DOk.In M.Sy.SysS M.MS.MI M.D.Missing \
  M.Gone M.nope; do
  same_run encode -I"$B/inc" "$B/lib/main.capnp" "$type"
done
# Aliases resolve past 4096 of them, with one name in 4200 scopes, and
# through a chain of 40 hops.
{
  echo '@0xd1c3a2b4e5f60800;'
  echo 'const c :Int32 = 123;'
  echo 'struct P { p @0 :Int32; }'
  echo 'using c0 = c;'
  awk 'BEGIN { for (i = 1; i <= 40; i++) printf "using c%d = c%d;\n", i, i - 1
    for (i = 0; i < 4200; i++) {
      printf "struct T%d { using x = c; }\n", i
      printf "using a%d = T%d.x;\nusing P%d = P;\n", i, i, i } }'
} >"$TMP/many.capnp"
printf '()' >"$TMP/in.bin"
for expr in c40 T4199.x a4199 T4199.y; do
  same_run eval "$TMP/many.capnp" "$expr"
done
same_run encode "$TMP/many.capnp" P4199
# The colons in a schema path do not add alias lookups. Each alias names
# the one before it 8 times, so S.A6.k spends every step of its path,
# here from a directory whose path holds 3000 colons. That took 33 s when
# each colon added a search, and takes 0.07 s now; the limit leaves room for
# an emulated CPU.
C="$TMP/colons"
for i in $(seq 12); do C="$C/$(printf ':%.0s' $(seq 250))"; done
mkdir -p "$C"
{
  echo '@0xd1c3a2b4e5f60820;'
  echo 'struct S { const k :UInt32 = 5; using A0 = S;'
  for i in 1 2 3 4 5 6; do
    p="A$((i - 1))"
    echo "using A$i = $p.$p.$p.$p.$p.$p.$p.$p;"
  done
  echo '}'
} >"$C/f.capnp"
check "$C/f.capnp" S.A5.k
rc=0
timeout 20 "$BIN" eval "$C/f.capnp" S.A6.k >/dev/null 2>&1 || rc=$?
if [[ $rc == 124 ]]; then
  echo "capnp-eval eval S.A6.k: no answer in 20 seconds" >&2
  exit 1
fi
# A file that fails to compile is compiled again in a temporary mirror of
# its imports. Paths keep the names they were given: `..` after a
# symlinked directory is taken by name, as capnp does for imports, schema
# arguments and -I, and errors name the files as given. Nothing outside
# the mirror changes: no name, inode, link count, size or time. The
# mirror is removed.
S="$TMP/links"
sch() {
  mkdir -p "$(dirname "$S/$1")"
  printf '@0x%s;\n%s\n' "$2" "$3" >"$S/$1"
}
lib() { sch "$1" "$2" "const v :UInt32 = $3; const bad :UInt32 = nope;"; }
# Exit status and the compiler errors match capnp, and stdout on success.
link_run() {
  local ref=0 ours=0
  capnp eval "$@" >"$TMP/ref.txt" 2>"$TMP/ref.err" || ref=$?
  "$BIN" eval "$@" >"$TMP/ours.txt" 2>"$TMP/ours.err" || ours=$?
  if [[ $ref != "$ours" ]] || { [[ $ref == 0 ]] &&
    ! cmp -s "$TMP/ref.txt" "$TMP/ours.txt"; } ||
    [[ "$(grep ': error: ' "$TMP/ref.err")" != \
      "$(grep ': error: ' "$TMP/ours.err")" ]]; then
    echo "capnp-eval eval $*: differs from capnp, exit $ours, capnp exit $ref" >&2
    cat "$TMP/ref.err" "$TMP/ours.err" >&2
    exit 1
  fi
}
lib real/x.capnp d1c3a2b4e5f60801 1
lib other/x.capnp d1c3a2b4e5f60802 2
lib real/y.capnp d1c3a2b4e5f60803 4
lib other/y.capnp d1c3a2b4e5f60804 5
lib pkg/sub/lib.capnp d1c3a2b4e5f60805 7
lib d2/peer.capnp d1c3a2b4e5f60806 88
lib col/q.capnp d1c3a2b4e5f60807 9
lib deep/x2.capnp d1c3a2b4e5f60808 20
lib mid/x2.capnp d1c3a2b4e5f60809 30
sch real/main.capnp d1c3a2b4e5f60810 'using X = import "sub_link/../x.capnp";'
sch real/m2.capnp d1c3a2b4e5f60811 'using X = import "x.capnp";'
sch other/m2.capnp d1c3a2b4e5f60812 'using X = import "x.capnp";'
sch real/inc.capnp d1c3a2b4e5f60813 'using Y = import "/y.capnp";'
sch pkg/main.capnp d1c3a2b4e5f60814 'using L = import "sub/lib.capnp";'
sch pkg/both.capnp d1c3a2b4e5f60815 'using A = import "sub/lib.capnp";
using B = import "../link_dir/sub/lib.capnp";'
sch d2/f.capnp d1c3a2b4e5f60816 'using P = import "peer.capnp";'
sch nest.capnp d1c3a2b4e5f60817 'using F = import "l1/l2/f.capnp";'
sch col/a.capnp d1c3a2b4e5f60818 'using Q = import "q.capnp";
using R = import "self/q.capnp";'
sch col/c.capnp d1c3a2b4e5f60819 'using R = import "back/q.capnp";
using Q = import "q.capnp";'
sch deep/w/m.capnp d1c3a2b4e5f6081a 'using X = import "../x2.capnp";'
mkdir -p "$S/other/sub" "$S/d1" "$S/deep/w/sub2" "$S/mt"
ln -s ../other/sub "$S/real/sub_link"
ln -s pkg "$S/link_dir"
ln -s ../d2 "$S/d1/l2"
ln -s d1 "$S/l1"
ln -s . "$S/col/self"
ln -s ../col "$S/col/back"
ln -s ../deep/w "$S/mid/l"
tree() {
  find "$S" -path "$S/mt" -prune -o -printf '%p %i %n %s %T@ %C@\n' | sort
}
tree >"$TMP/tree.txt"
(
  export TMPDIR="$S/mt"
  cd "$S/real"
  for expr in X.v X.bad; do link_run main.capnp "$expr"; done
  link_run -I sub_link/.. inc.capnp Y.v
  link_run -I "$S/real/sub_link/.." inc.capnp Y.bad
  cd "$S"
  link_run real/sub_link/../m2.capnp X.v
  link_run "$S/real/sub_link/../m2.capnp" X.bad
  for arg in link_dir/main.capnp "$S/link_dir/main.capnp"; do
    link_run "$arg" L.bad
  done
  for expr in F.P.v F.P.bad; do link_run nest.capnp "$expr"; done
  link_run col/a.capnp R.v
  link_run col/c.capnp Q.v
  link_run pkg/both.capnp B.v
  cd "$S/mid/l/sub2"
  for expr in X.v X.bad; do link_run ../m.capnp "$expr"; done
  # $PWD takes ".." by name before it is compared with the working
  # directory, so this one names real/, not other/, and is not used.
  cd "$S/other"
  export PWD="$S/real/sub_link/.."
  link_run m2.capnp X.v
)
tree | cmp "$TMP/tree.txt" -
[[ -z "$(ls -A "$S/mt")" ]]
# A struct with an unknown field type loads with the compiler error and
# exit status 1, after the output.
printf '(d = 3)' >"$TMP/in.bin"
for type in M.D.DS MD.DS; do
  same_run encode -I"$B/inc" "$B/lib/main.capnp" "$type"
done
# capnp 1.6.1 loads the types a brand binds with the type that uses them,
# and its JSON codec loads the annotations of the nodes it reaches with
# their types, so a compiler error in one of them exits 1.
G="$TMP/generic"
mkdir -p "$G"
cat >"$G/lib.capnp" <<'EOF'
@0xd1c3a2b4e5f607b0;
struct Box(T) { v @0 :T; }
struct Bad { z @0 :Nope; }
struct AnnT { z @0 :Nope; }
annotation onField(field) :AnnT;
annotation onStruct(struct) :AnnT;
annotation onEnumerant(enumerant) :AnnT;
enum Color { red @0 $onEnumerant(()); }
struct Gen { b @0 :Box(Bad); }
struct GenList { b @0 :Box(List(Box(Bad))); }
struct Ann { a @0 :Int32 $onField(()); }
struct AnnS $onStruct(()) { a @0 :Int32; }
struct AnnE { c @0 :Color; }
EOF
printf '@0xd1c3a2b4e5f607b1;\nusing L = import "lib.capnp";\n' >"$G/main.capnp"
# 1.6.1 prints a field whose type has an error as null in JSON, where
# capnp-eval leaves it out, so only the exit status and the error match.
same_exit() {
  local ref=0 ours=0
  capnp "$@" <"$TMP/in.bin" >/dev/null 2>"$TMP/ref.err" || ref=$?
  "$BIN" "$@" <"$TMP/in.bin" >/dev/null 2>"$TMP/ours.err" || ours=$?
  if [[ $ref != "$ours" ]] ||
    [[ "$(head -1 "$TMP/ref.err")" != "$(head -1 "$TMP/ours.err")" ]]; then
    echo "capnp-eval $*: exit $ours, capnp exit $ref" >&2
    cat "$TMP/ref.err" "$TMP/ours.err" >&2
    exit 1
  fi
}
for run in 'L.Gen (b = (v = ()))' 'L.GenList (b = (v = [(v = ())]))'; do
  printf '%s' "${run#* }" >"$TMP/in.bin"
  same_exit encode "$G/main.capnp" "${run%% *}"
  same_exit convert text:json "$G/main.capnp" "${run%% *}"
  printf '()' >"$TMP/in.bin"
  same_exit convert text:json "$G/main.capnp" "${run%% *}"
done
for type in L.Ann L.AnnS L.AnnE; do
  printf '()' >"$TMP/in.bin"
  same_run encode "$G/main.capnp" "$type"
  same_exit convert text:json "$G/main.capnp" "$type"
  printf '{}' >"$TMP/in.bin"
  same_exit convert json:binary "$G/main.capnp" "$type"
done
# A default that names a broken const of its own struct makes the
# compiler reject the whole struct. Through an import alias, the root type
# then fails even for a conversion that reads no schema. capnp-eval
# reports the type as not found, so only the exit status matches.
cat >"$G/cyc.capnp" <<'EOF'
@0xd1c3a2b4e5f607b2;
struct Cyc { const k :Int32 = "x"; v @0 :Int32 = k; }
EOF
printf '@0xd1c3a2b4e5f607b3;\nusing C = import "cyc.capnp".Cyc;\n' \
  >"$G/cmain.capnp"
printf '\0\0\0\0\1\0\0\0\0\0\0\0\0\0\0\0' >"$TMP/in.bin"
for spec in binary:packed binary:flat packed:canonical binary:text; do
  ref=0
  ours=0
  capnp convert "$spec" "$G/cmain.capnp" C <"$TMP/in.bin" >/dev/null \
    2>&1 || ref=$?
  "$BIN" convert "$spec" "$G/cmain.capnp" C <"$TMP/in.bin" >/dev/null \
    2>&1 || ours=$?
  if [[ $ref != "$ours" ]]; then
    echo "capnp-eval convert $spec C: exit $ours, capnp exit $ref" >&2
    exit 1
  fi
done
# A const with a type mismatch prints the compiler error and exits 1.
# capnp 1.6.1 then prints the type's default value, "", on stdout, while
# capnp-eval reports the const as not defined, so only the exit status
# and the first line of stderr are compared.
ref_rc=0
ours_rc=0
capnp eval -I"$B/inc" "$B/lib/main.capnp" M.Sy.sysBad >/dev/null \
  2>"$TMP/ref.err" || ref_rc=$?
"$BIN" eval -I"$B/inc" "$B/lib/main.capnp" M.Sy.sysBad >/dev/null \
  2>"$TMP/ours.err" || ours_rc=$?
if [[ $ref_rc != "$ours_rc" ]] ||
  [[ "$(head -1 "$TMP/ref.err")" != "$(head -1 "$TMP/ours.err")" ]]; then
  echo "capnp-eval eval M.Sy.sysBad: exit $ours_rc, capnp exit $ref_rc" >&2
  cat "$TMP/ref.err" "$TMP/ours.err" >&2
  exit 1
fi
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
# A compiled request that the schema loader rejects: capnp-eval prints the
# description 1.6.1 SchemaLoader gives for it, from load-161.tsv.
mkdir -p "$TMP/fakebin"
BADREQ="$ROOT/test/fixtures/calculator_add_2_3.bin"
printf '#!/bin/sh\ncat "%s"\n' "$BADREQ" >"$TMP/fakebin/capnp"
chmod +x "$TMP/fakebin/capnp"
want="capnp-eval: $(awk -F'\t' '$1 == "calculator_add_2_3.bin" { print $3 }' \
  "$ROOT/test/fixtures/load-161.tsv")"
test "$want" != "capnp-eval: "
for args in "eval $ROOT/schema/codegen-features.capnp answer" \
  "convert text:binary $NODE Node" "decode $NODE Node"; do
  # shellcheck disable=SC2086
  set -- $args
  if got=$(printf '()' | PATH="$TMP/fakebin:$PATH" "$BIN" "$@" 2>&1 >/dev/null); then
    echo "capnp-eval $args: loaded a rejected request" >&2
    exit 1
  fi
  if [[ $got != "$want" ]]; then
    echo "capnp-eval $args: '$got', expected '$want'" >&2
    exit 1
  fi
done
# A const, a field default and an annotation value nested 60 source levels.
# The values sit past the reader nesting limit of 64 in the request. 1.6.1
# loads the request and reads a loaded const or default with no nesting
# limit (recorded with `capnp eval --short deepval.capnp c`, `k.h` and `ka`).
v="(x = 1)"
want="(x = 1)"
for i in $(seq 1 60); do
  v="(n = $v)"
  want="(n = $want, x = 0)"
done
cat >"$TMP/deepval.capnp" <<SCH
@0xd1e2f3a4b5c6d7e8;
struct N { n @0 :N; x @1 :UInt8; }
const c :N = $v;
struct H { h @0 :N = $v; }
const k :H = ();
annotation a(struct) :N;
struct A \$a($v) { y @0 :UInt8; }
const ka :A = (y = 3);
SCH
for expr in c k.h ka; do
  if [[ $expr == ka ]]; then echo "(y = 3)"; else echo "$want"; fi >"$TMP/ref.txt"
  "$BIN" eval --short "$TMP/deepval.capnp" "$expr" >"$TMP/ours.txt"
  cmp "$TMP/ref.txt" "$TMP/ours.txt"
  check "$TMP/deepval.capnp" "$expr" --short
done
echo "ok eval"
