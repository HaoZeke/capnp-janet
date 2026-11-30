#!/usr/bin/env bash
# Build libcapnp_janet.so at 40876e91 and at this tree, then compare
# them with abidiff. Functions listed in abi-additions.suppr may be added.
# Only types defined in the installed public headers are compared.
# capnp_dyn is incomplete in those headers. The library allocates it and
# callers only hold a pointer, and no installed header reads its fields
# or its size, so its layout is not part of the ABI.
# Exit 77 when the tool or the base commit is absent.
set -euo pipefail

BASE=40876e91a615b8bb9cbec6a91228a5af96f1ba11
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

if ! command -v abidiff >/dev/null 2>&1; then
  echo "SKIP: no abidiff" >&2
  exit 77
fi
if ! command -v meson >/dev/null 2>&1 || ! command -v git >/dev/null 2>&1; then
  echo "SKIP: need meson and git" >&2
  exit 77
fi
if ! git -C "$ROOT" cat-file -e "${BASE}^{commit}" 2>/dev/null; then
  echo "SKIP: base commit not in this checkout" >&2
  exit 77
fi

WORK=$(mktemp -d)
cleanup() {
  git -C "$ROOT" worktree remove --force "$WORK/src" >/dev/null 2>&1 || true
  rm -rf "$WORK"
}
trap cleanup EXIT

git -C "$ROOT" worktree add --detach "$WORK/src" "$BASE" >/dev/null

build_one() {
  local src="$1"
  local build="$2"
  local prefix="$3"
  if ! meson setup "$build" "$src" --buildtype=debug --default-library=shared \
      --prefix="$prefix" \
      >"$build.log" 2>&1; then
    cat "$build.log" >&2
    exit 1
  fi
  if ! meson compile -C "$build" capnp_janet >"$build.build" 2>&1; then
    cat "$build.build" >&2
    exit 1
  fi
  # devel is the install tag of the public headers. The library itself
  # stays in the build tree, where abidiff reads its debug info.
  if ! meson install -C "$build" --no-rebuild --tags devel -q \
      >"$build.install" 2>&1; then
    cat "$build.install" >&2
    exit 1
  fi
}

build_one "$WORK/src" "$WORK/old" "$WORK/old-prefix"
build_one "$ROOT" "$WORK/new" "$WORK/new-prefix"

oldso=$(find "$WORK/old" -name 'libcapnp_janet.so' -print -quit)
newso=$(find "$WORK/new" -name 'libcapnp_janet.so' -print -quit)
oldinc="$WORK/old-prefix/include"
newinc="$WORK/new-prefix/include"
if [[ -z "${oldso}" || -z "${newso}" ]]; then
  echo "shared library was not produced" >&2
  exit 1
fi
if [[ ! -f "$oldinc/capnp-janet/capnp_dyn.h" \
   || ! -f "$newinc/capnp-janet/capnp_builder.h" ]]; then
  echo "installed public headers were not produced" >&2
  exit 1
fi

# abidiff already treats /usr/include as public. The compiler that
# built these libraries may keep size_t and the fixed-width typedefs
# in its own include directory or a sysroot, and those names appear in
# the installed signatures.
cc_bin=${CC:-cc}
gccinc=$("$cc_bin" -print-file-name=include 2>/dev/null || true)
sysroot=$("$cc_bin" -print-sysroot 2>/dev/null || true)

args=(
  abidiff --fail-no-debug-info
  --headers-dir1 "$oldinc" --headers-dir2 "$newinc"
  --drop-private-types
  --suppressions "$ROOT/scripts/abi-additions.suppr"
)
if [[ -n "$gccinc" && -d "$gccinc" ]]; then
  args+=(--headers-dir1 "$gccinc" --headers-dir2 "$gccinc")
fi
if [[ -n "$sysroot" && -d "$sysroot/usr/include" ]]; then
  args+=(--headers-dir1 "$sysroot/usr/include" --headers-dir2 "$sysroot/usr/include")
fi
args+=("$oldso" "$newso")

set +e
"${args[@]}"
rc=$?
set -e
if [[ "$rc" -ne 0 ]]; then
  echo "abidiff exit ${rc}" >&2
  exit 1
fi
echo "abidiff: no ABI change"
