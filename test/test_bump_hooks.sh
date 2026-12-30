#!/usr/bin/env bash
# The cog pre-bump hooks move every version the release commit carries,
# so the version-lockstep hook in prek.toml passes after `cog bump`.
# The towncrier steps need towncrier and touch no version string.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
if ! python3 -c 'import tomllib' 2>/dev/null; then
  echo "SKIP: needs python3 with tomllib" >&2
  exit 77
fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
for f in VERSION.txt towncrier.toml docs/source/conf.py README.md \
  docs/orgmode/index.org docs/orgmode/install.org docs/orgmode/citing.org \
  docs/source/llms.txt docs/source/llms-full.txt CITATION.cff codemeta.json \
  docs/source/_templates/components/meta-opengraph.html \
  docs/source/badge-endpoint.json docs/source/uses-badge-endpoint.json \
  docs/source/capnp-janet-badge.svg docs/source/capnp-janet-badge-light.svg \
  docs/source/capnp-janet-shield.svg docs/source/capnp-janet-shield-light.svg; do
  mkdir -p "$TMP/$(dirname "$f")"
  cp "$ROOT/$f" "$TMP/$f"
done
V=9.8.7
python3 - "$ROOT/cog.toml" "$V" <<'EOF' >"$TMP/hooks.sh"
import re, sys, tomllib
for hook in tomllib.load(open(sys.argv[1], "rb"))["pre_bump_hooks"]:
    # The hooks use only {{version}}, and cog fails on a {{ that starts no expression.
    for m in re.finditer(r"\{\{", hook):
        if not hook.startswith("{{version}}", m.start()):
            sys.exit(f"a hook may only use {{{{version}}}}, found {{{{ at {m.start()} in: {hook}")
    if hook.startswith(("towncrier ", "python3 scripts/release_notes.py")):
        continue
    print(hook.replace("{{version}}", sys.argv[2]))
EOF
(cd "$TMP" && bash -e hooks.sh)
fail=0
want() {
  if [[ "$2" != "$V" ]]; then
    echo "FAIL: $1 is '$2' after the bump hooks, want $V" >&2
    fail=1
  fi
}
want VERSION.txt "$(tr -d '[:space:]' <"$TMP/VERSION.txt")"
want towncrier.toml "$(sed -n 's/^version = "\(.*\)"/\1/p' "$TMP/towncrier.toml")"
want "docs/source/conf.py release" \
  "$(sed -n 's/^release[[:space:]]*=[[:space:]]*"\(.*\)"/\1/p' "$TMP/docs/source/conf.py" | head -1)"
want "README.md status" \
  "$(sed -n 's/^\*\*Status:\*\* `\([^`]*\)`.*/\1/p' "$TMP/README.md")"
want "docs/orgmode/index.org status" \
  "$(sed -n 's/.*Status: =\([^=]*\)=\..*/\1/p' "$TMP/docs/orgmode/index.org")"
want "docs/orgmode/install.org tag" \
  "$(sed -n 's/.*GIT_TAG[[:space:]]*v\([0-9.]*\).*/\1/p' "$TMP/docs/orgmode/install.org")"
want "docs/orgmode/install.org use tag" \
  "$(sed -n 's/.*use tag =v\([0-9.]*\)=.*/\1/p' "$TMP/docs/orgmode/install.org")"
want "docs/orgmode/citing.org" \
  "$(sed -n 's/.*version = {\([0-9.]*\)}.*/\1/p' "$TMP/docs/orgmode/citing.org")"
want "docs/source/llms.txt" \
  "$(sed -n 's/.*version = {\([0-9.]*\)}.*/\1/p' "$TMP/docs/source/llms.txt")"
want "docs/source/llms-full.txt" \
  "$(sed -n 's/.*version = {\([0-9.]*\)}.*/\1/p' "$TMP/docs/source/llms-full.txt")"
want "CITATION.cff" \
  "$(sed -n 's/^version:[[:space:]]*//p' "$TMP/CITATION.cff")"
want "codemeta.json" \
  "$(sed -n 's/.*"version": "\([0-9.]*\)".*/\1/p' "$TMP/codemeta.json")"
if ! grep -q '"version": "{{ release|e }}"' \
  "$TMP/docs/source/_templates/components/meta-opengraph.html"; then
  echo "FAIL: discovery metadata does not use the release variable" >&2
  fail=1
fi
want "docs/source/badge-endpoint.json" \
  "$(sed -n 's/.*"message": "capnp-janet v\([0-9.]*\)".*/\1/p' "$TMP/docs/source/badge-endpoint.json")"
for badge in docs/source/uses-badge-endpoint.json \
  docs/source/capnp-janet-badge.svg docs/source/capnp-janet-badge-light.svg \
  docs/source/capnp-janet-shield.svg docs/source/capnp-janet-shield-light.svg; do
  if grep -Eq '0\.[0-9]+\.[0-9]+' "$TMP/$badge"; then
    echo "FAIL: $badge carries a release version" >&2
    fail=1
  fi
done
released="$(sed -n 's/^date-released:[[:space:]]*"\(.*\)"/\1/p' "$TMP/CITATION.cff")"
today="$(date +%Y-%m-%d)"
if [[ "$released" != "$today" ]]; then
  echo "FAIL: CITATION.cff date-released is '$released', want $today" >&2
  fail=1
fi
exit "$fail"
