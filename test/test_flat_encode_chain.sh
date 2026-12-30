#!/usr/bin/env bash
# 2600 flattened structs.
# gather_json_fields used to call itself once per struct.
# AddressSanitizer overflowed that stack.
# The heap walk encodes {"v":1} at reader limit 2608.
# Cap'n Proto 1.6.1 writes the same bytes.
set -euo pipefail
helper=${1:-}
if [[ -z $helper || ! -x $helper ]]; then
  echo "SKIP: no flat encode helper" >&2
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
{
  echo '@0xe4a8c0ffee260001;'
  echo 'using Json = import "/capnp/compat/json.capnp";'
  echo 'struct S0 { v @0 :Int32; }'
  i=1
  while [[ $i -lt 2600 ]]; do
    echo "struct S${i} { prev @0 :S$((i - 1)) \$Json.flatten(); }"
    i=$((i + 1))
  done
  echo 'struct Hold { prev @0 :S2599 $Json.flatten(); }'
} >"$work/chain.capnp"
capnp compile -I"$CAPNP_INC" -o- "$work/chain.capnp" >"$work/chain.req"
"$helper" "$work/chain.req" "$work/lib.bin" 2608
# capnp convert of 2600 flattened structs overflows an 8 MiB stack under qemu-user.
# Raise a soft limit below 64 MiB to 64 MiB when the hard limit allows it.
# qemu-user ignores that limit for its guest and reads QEMU_STACK_SIZE instead.
stack_kib=65536
soft=$(ulimit -S -s)
hard=$(ulimit -H -s)
if [[ $soft != unlimited && $soft -lt $stack_kib ]] &&
  [[ $hard == unlimited || $hard -ge $stack_kib ]]; then
  ulimit -S -s "$stack_kib"
fi
export QEMU_STACK_SIZE=${QEMU_STACK_SIZE:-$((stack_kib * 1024))}
printf '%s' '{"v":1}' | capnp convert -I"$CAPNP_INC" --no-standard-import \
  json:binary "$work/chain.capnp" Hold >"$work/ora.bin"
cmp "$work/lib.bin" "$work/ora.bin"
