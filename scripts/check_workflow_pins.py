#!/usr/bin/env python3
"""Fail if any GitHub Actions workflow uses a mutable ref instead of a 40-char commit SHA."""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
USES_RE = re.compile(r"^\s*-?\s*uses:\s*([^\s#]+)")
SHA_RE = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_./-]+@[0-9a-f]{40}$")


def main() -> int:
    workflows = sorted((ROOT / ".github" / "workflows").glob("*.yml"))
    if not workflows:
        print("No workflow files found under .github/workflows", file=sys.stderr)
        return 1
    unpinned: list[str] = []
    for wf in workflows:
        for lineno, line in enumerate(wf.read_text(encoding="utf-8").splitlines(), 1):
            match = USES_RE.match(line)
            if not match:
                continue
            ref = match.group(1)
            if ref.startswith("./"):
                continue
            if not SHA_RE.match(ref):
                unpinned.append(f"{wf.name}:{lineno}: {ref}")
    if unpinned:
        print("Unpinned GitHub Actions refs found:", file=sys.stderr)
        for item in unpinned:
            print(f"  {item}", file=sys.stderr)
        return 1
    print(f"All workflow actions pinned to 40-char SHAs across {len(workflows)} workflows.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
