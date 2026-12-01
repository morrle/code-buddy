#!/usr/bin/env python3
"""Extract release notes for a specific version/tag from CHANGELOG.md.

Usage:
    python3 scripts/extract_changelog.py v0.5.1
    python3 scripts/extract_changelog.py 0.5.1 --file CHANGELOG.md --include-heading
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SECTION_HEADER_RE = re.compile(r"^## \[([^\]]+)\](?:\s+-\s+(.*))?\s*$")
LINK_DEF_RE = re.compile(r"^\[[^\]]+\]:\s+https?://")


def normalize_version(raw: str) -> str:
    ver = raw.strip()
    if ver.lower().startswith("v") and len(ver) > 1 and ver[1].isdigit():
        ver = ver[1:]
    return ver


def extract_section(changelog_text: str, version_or_tag: str, include_heading: bool = False) -> str | None:
    """Return the markdown body for a matching CHANGELOG.md version section."""
    target = normalize_version(version_or_tag)
    lines = changelog_text.splitlines()

    start_idx: int | None = None
    heading_line = ""
    for idx, line in enumerate(lines):
        m = SECTION_HEADER_RE.match(line)
        if not m:
            continue
        sec_ver = normalize_version(m.group(1))
        if sec_ver.lower() == target.lower():
            start_idx = idx
            heading_line = line
            break

    if start_idx is None:
        return None

    body_lines: list[str] = []
    for line in lines[start_idx + 1 :]:
        if SECTION_HEADER_RE.match(line) or LINK_DEF_RE.match(line):
            break
        body_lines.append(line)

    # Trim leading and trailing blank lines
    while body_lines and not body_lines[0].strip():
        body_lines.pop(0)
    while body_lines and not body_lines[-1].strip():
        body_lines.pop()

    if not body_lines:
        return None

    if include_heading:
        return f"{heading_line}\n\n" + "\n".join(body_lines) + "\n"
    return "\n".join(body_lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Extract release notes for a version or tag from CHANGELOG.md."
    )
    parser.add_argument("version", help="Version or git tag (e.g. 0.5.2 or v0.5.2)")
    parser.add_argument(
        "--file",
        default="CHANGELOG.md",
        help="Path to changelog file (default: CHANGELOG.md)",
    )
    parser.add_argument(
        "--include-heading",
        action="store_true",
        help="Include the `## [version] - date` heading in the output",
    )
    args = parser.parse_args()

    changelog_path = Path(args.file)
    if not changelog_path.is_file():
        print(f"error: changelog file not found: {changelog_path}", file=sys.stderr)
        return 1

    text = changelog_path.read_text(encoding="utf-8")
    notes = extract_section(text, args.version, include_heading=args.include_heading)
    if notes is None:
        print(
            f"error: no non-empty changelog entry found for '{args.version}' in {changelog_path}",
            file=sys.stderr,
        )
        return 1

    sys.stdout.write(notes)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
