#!/usr/bin/env bash
# The flow limit of this vat against RpcSystem::setFlowLimit of the
# capnp-C++ peer, on the same frames and limits.
# Usage: test_rpc_flow_peer.sh <flow_peer> <test_rpc_flow> [--write <header>]
# With --write the C++ output becomes test/rpc_flow_expected.h, which
# test_rpc_flow checks without the C++ peer.
set -euo pipefail
PEER=$1
OURS=$2
WRITE=""
if [[ "${3:-}" == --write ]]; then
  WRITE=$4
fi
CASES=(
  "quiet 0" "quiet 15" "quiet 16" "quiet 32" "quiet 33" "quiet 50"
  "quiet 51" "quiet 69" "quiet 70" "quiet max"
  "yourself 0" "yourself 15" "yourself 16" "yourself 32" "yourself 33"
  "yourself 50" "yourself 51" "yourself 69" "yourself 70" "yourself max"
  "finish 0" "finish 14" "finish 15" "finish 16" "finish 30" "finish 31"
  "finish max"
  "mixed 0" "mixed 14" "mixed 15" "mixed 16" "mixed max"
  "plain 0" "plain 1" "plain max"
)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
fail=0
if [[ -n "$WRITE" ]]; then
  {
    echo "/* Written by test/test_rpc_flow_peer.sh --write from interop/flow_peer,"
    echo " * capnp-C++ 1.6.1 RpcSystem::setFlowLimit. */"
    echo "static const flow_case_t flow_cases[] = {"
  } >"$WORK/expected.h"
fi
for c in "${CASES[@]}"; do
  read -r script limit <<<"$c"
  "$OURS" frames "$script" "$WORK/$script.bin"
  want=$("$PEER" "$limit" "$WORK/$script.bin")
  got=$("$OURS" run "$limit" "$WORK/$script.bin")
  if [[ "$got" != "$want" ]]; then
    echo "FAIL $script at limit $limit" >&2
    echo " capnp-C++: $(tr '\n' ';' <<<"$want")" >&2
    echo " this vat:  $(tr '\n' ';' <<<"$got")" >&2
    fail=1
  fi
  if [[ -n "$WRITE" ]]; then
    climit=$limit
    [[ "$limit" == max ]] && climit=SIZE_MAX
    printf '    {"%s", %s,\n     "%s"},\n' "$script" "$climit" \
      "$(sed 's/$/\\n/' <<<"$want" | tr -d '\n')" >>"$WORK/expected.h"
  fi
done
if [[ -n "$WRITE" ]]; then
  echo "};" >>"$WORK/expected.h"
  cp "$WORK/expected.h" "$WRITE"
fi
[[ $fail == 0 ]] && echo "ok rpc flow limit against capnp-C++ (${#CASES[@]} cases)"
exit $fail
