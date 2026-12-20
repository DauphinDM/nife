#!/usr/bin/env python3
"""Print the CHANGELOG.md section for a release tag or version."""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CHANGELOG = ROOT / "CHANGELOG.md"
HEADING = re.compile(r"^##\s+\[([^\]]+)\]")


def extract(text: str, version: str) -> str:
    lines = text.splitlines()
    body: list[str] = []
    capturing = False
    for line in lines:
        match = HEADING.match(line)
        if match:
            if capturing:
                break
            if match.group(1) == version:
                capturing = True
            continue
        if capturing:
            body.append(line)
    result = "\n".join(body).strip()
    if not result:
        raise SystemExit(f"CHANGELOG.md has no non-empty section for version {version}")
    return result + "\n"


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(f"usage: {argv[0]} <tag-or-version>", file=sys.stderr)
        return 2
    version = argv[1][1:] if argv[1].startswith("v") else argv[1]
    print(extract(CHANGELOG.read_text(encoding="utf-8"), version), end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
