#!/usr/bin/env bash
# These rows sit outside flat-names.bin.
# Near and Far place field v before chains of 63 and 64 structs.
# Top places field v after a chain of 70 structs.
# Deep flattens 2 chains of S65.
# GenClash flattens Wrap(Box) and Box.
# 2 union arms that flatten Box share the name v.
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
