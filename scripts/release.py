#!/usr/bin/env python3
"""Centralized version & release manager for code-buddy.

Single source of truth: repository root `VERSION`.
Changelogs (`CHANGELOG.md` & `CHANGELOG_zh.md`) record published releases only.

Subcommands:
    check [--tag vX.Y.Z]       Verify VERSION, cli/Cargo.toml, cli/Cargo.lock (and changelogs for tags).
    sync                       Synchronize cli/Cargo.toml & cli/Cargo.lock from root VERSION.
    bump <X.Y.Z> [--date ...]  Update VERSION, sync CLI manifests, and insert a new release section in changelogs.
    tag [X.Y.Z] [--dry-run]    Create an annotated git tag `vX.Y.Z` containing release notes from changelogs.
"""

from __future__ import annotations

import argparse
import datetime as dt
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from extract_changelog import extract_section, normalize_version

REPO_ROOT = Path(__file__).resolve().parent.parent
VERSION_FILE = REPO_ROOT / "VERSION"
CARGO_TOML = REPO_ROOT / "cli" / "Cargo.toml"
CARGO_LOCK = REPO_ROOT / "cli" / "Cargo.lock"
CHANGELOG_MD = REPO_ROOT / "CHANGELOG.md"
CHANGELOG_ZH_MD = REPO_ROOT / "CHANGELOG_zh.md"

SEMVER_RE = re.compile(
    r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)"
    r"(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?"
    r"(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?$"
)
FIRST_SECTION_RE = re.compile(r"^## \[([^\]]+)\]", re.MULTILINE)
FIRST_LINK_DEF_RE = re.compile(
    r"^\[([^\]]+)\]:\s+(https://github\.com/[^/]+/[^/]+)/(?:compare/[^\s]+?\.\.\.([^\s]+)|releases/tag/([^\s]+))\s*$",
    re.MULTILINE,
)


def validate_semver(version: str) -> str:
    ver = version.strip()
    if ver.startswith("v") and len(ver) > 1 and ver[1].isdigit():
        raise ValueError(f"Version must not include leading 'v' (use '{ver[1:]}' instead of '{ver}')")
    if not SEMVER_RE.match(ver):
        raise ValueError(f"Invalid SemVer '{ver}' (expected MAJOR.MINOR.PATCH, e.g. 0.5.2)")
    return ver


def read_root_version() -> str:
    if not VERSION_FILE.is_file():
        raise FileNotFoundError(f"Missing root VERSION file: {VERSION_FILE}")
    raw = VERSION_FILE.read_text(encoding="utf-8").strip()
    return validate_semver(raw)


def read_cargo_toml_version() -> str:
    text = CARGO_TOML.read_text(encoding="utf-8")
    m = re.search(r'(?ms)^\[package\]\s.*?^version\s*=\s*"([^"]+)"', text)
    if not m:
        raise RuntimeError(f"Could not locate [package] version in {CARGO_TOML}")
    return m.group(1)


def write_cargo_toml_version(new_version: str) -> None:
    text = CARGO_TOML.read_text(encoding="utf-8")
    pattern = re.compile(r'(?ms)(^\[package\]\s.*?^version\s*=\s*")([^"]+)(")')
    updated, count = pattern.subn(rf"\g<1>{new_version}\g<3>", text, count=1)
    if count != 1:
        raise RuntimeError(f"Failed to update [package] version in {CARGO_TOML}")
    CARGO_TOML.write_text(updated, encoding="utf-8")


def read_cargo_lock_version() -> str:
    text = CARGO_LOCK.read_text(encoding="utf-8")
    m = re.search(r'(?ms)^name\s*=\s*"code-buddy"\r?\nversion\s*=\s*"([^"]+)"', text)
    if not m:
        raise RuntimeError(f"Could not locate code-buddy package version in {CARGO_LOCK}")
    return m.group(1)


def write_cargo_lock_version(new_version: str) -> None:
    text = CARGO_LOCK.read_text(encoding="utf-8")
    pattern = re.compile(r'(?ms)(^name\s*=\s*"code-buddy"\r?\nversion\s*=\s*")([^"]+)(")')
    updated, count = pattern.subn(rf"\g<1>{new_version}\g<3>", text, count=1)
    if count != 1:
        raise RuntimeError(f"Failed to update code-buddy version in {CARGO_LOCK}")
    CARGO_LOCK.write_text(updated, encoding="utf-8")


def collect_commits_since_last_tag() -> tuple[str | None, list[str]]:
    """Return (latest_tag, commit_subjects_since_tag) for drafting release notes."""
    tag_proc = subprocess.run(
        ["git", "describe", "--tags", "--abbrev=0"],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
    )
    latest_tag = tag_proc.stdout.strip() if tag_proc.returncode == 0 else None
    rev_range = f"{latest_tag}..HEAD" if latest_tag else "HEAD"
    log_proc = subprocess.run(
        ["git", "log", "--no-merges", "--pretty=format:%s", rev_range],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
    )
    subjects = [line.strip() for line in log_proc.stdout.splitlines() if line.strip()]
    return latest_tag, subjects


def insert_release_section(
    path: Path,
    new_version: str,
    release_date: str,
    prev_tag_hint: str | None,
    commit_subjects: list[str],
    zh: bool = False,
) -> None:
    text = path.read_text(encoding="utf-8")
    if re.search(rf"^## \[{re.escape(new_version)}\](?:\s|$)", text, re.MULTILINE):
        raise RuntimeError(f"{path.name} already contains a section for [{new_version}]")

    heading = f"## [{new_version}] - {release_date}"
    if commit_subjects:
        draft_heading = "### 变更（请根据下方提交记录整理润色）" if zh else "### Changed (draft from git log — please edit)"
        bullets = "\n".join(f"- {subj}" for subj in commit_subjects)
    else:
        draft_heading = "### 变更" if zh else "### Changed"
        bullets = "- 请补充本版本变更说明。" if zh else "- Describe changes in this release."

    new_section = f"{heading}\n\n{draft_heading}\n{bullets}\n\n"

    m_sec = FIRST_SECTION_RE.search(text)
    if m_sec:
        updated = text[: m_sec.start()] + new_section + text[m_sec.start() :]
    else:
        updated = text.rstrip() + "\n\n" + new_section

    # Prepend new compare reference link before existing release link definitions
    m_link = FIRST_LINK_DEF_RE.search(updated)
    if m_link:
        repo_url = m_link.group(2)
        prev_tag = prev_tag_hint or m_link.group(3) or m_link.group(4)
        new_tag = f"v{new_version}"
        new_link = f"[{new_version}]: {repo_url}/compare/{prev_tag}...{new_tag}\n"
        updated = updated[: m_link.start()] + new_link + updated[m_link.start() :]

    path.write_text(updated, encoding="utf-8")


def build_release_notes(ver: str) -> str:
    zh_notes = (
        extract_section(CHANGELOG_ZH_MD.read_text(encoding="utf-8"), ver)
        if CHANGELOG_ZH_MD.is_file()
        else None
    )
    en_notes = extract_section(CHANGELOG_MD.read_text(encoding="utf-8"), ver)
    parts: list[str] = []
    if zh_notes:
        parts.append("## 更新说明（简体中文）\n\n" + zh_notes.strip())
    if en_notes:
        parts.append("## Release Notes (English)\n\n" + en_notes.strip())
    return "\n\n---\n\n".join(parts) + "\n"


def cmd_check(tag: str | None) -> int:
    errors: list[str] = []
    try:
        root_ver = read_root_version()
    except Exception as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1

    cargo_ver = read_cargo_toml_version()
    lock_ver = read_cargo_lock_version()

    if cargo_ver != root_ver:
        errors.append(
            f"cli/Cargo.toml version ({cargo_ver}) != VERSION ({root_ver}); "
            "run `python3 scripts/release.py sync`"
        )
    if lock_ver != root_ver:
        errors.append(
            f"cli/Cargo.lock code-buddy version ({lock_ver}) != VERSION ({root_ver}); "
            "run `python3 scripts/release.py sync`"
        )

    if tag:
        expected_tag = f"v{root_ver}"
        if tag != expected_tag:
            errors.append(f"Git tag ({tag}) != expected tag ({expected_tag}) from VERSION")
        for cl_path in (CHANGELOG_MD, CHANGELOG_ZH_MD):
            if not cl_path.is_file():
                errors.append(f"Missing {cl_path.name}")
            else:
                notes = extract_section(cl_path.read_text(encoding="utf-8"), tag)
                if notes is None:
                    errors.append(
                        f"{cl_path.name} has no non-empty `## [{root_ver}]` section for tag {tag}"
                    )

    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1

    print(f"OK: VERSION={root_ver}, cli/Cargo.toml={cargo_ver}, cli/Cargo.lock={lock_ver}")
    if tag:
        print(f"OK: tag={tag} matches VERSION and has release notes in CHANGELOG.md & CHANGELOG_zh.md")
    return 0


def cmd_sync() -> int:
    root_ver = read_root_version()
    write_cargo_toml_version(root_ver)
    write_cargo_lock_version(root_ver)
    print(f"Synced cli/Cargo.toml and cli/Cargo.lock to {root_ver}")
    return 0


def cmd_bump(new_version_raw: str, release_date: str) -> int:
    new_ver = validate_semver(new_version_raw)
    latest_tag, subjects = collect_commits_since_last_tag()

    VERSION_FILE.write_text(f"{new_ver}\n", encoding="utf-8")
    write_cargo_toml_version(new_ver)
    write_cargo_lock_version(new_ver)
    insert_release_section(CHANGELOG_MD, new_ver, release_date, latest_tag, subjects, zh=False)
    if CHANGELOG_ZH_MD.is_file():
        insert_release_section(CHANGELOG_ZH_MD, new_ver, release_date, latest_tag, subjects, zh=True)

    print(f"Bumped project version to {new_ver} ({release_date}):")
    print(f"  - Updated VERSION -> {new_ver}")
    print(f"  - Updated cli/Cargo.toml & cli/Cargo.lock -> {new_ver}")
    print(f"  - Inserted [{new_ver}] release section in CHANGELOG.md & CHANGELOG_zh.md")
    print("")
    print("Next steps:")
    print("  1. Review and polish CHANGELOG.md, CHANGELOG_zh.md, and `git diff`")
    print(f"  2. Commit: git commit -am \"chore(release): prepare v{new_ver}\"")
    print("  3. Create annotated tag with changelog notes: python3 scripts/release.py tag")
    print(f"  4. Push commit & tag: git push origin main && git push origin v{new_ver}")
    return 0


def cmd_tag(version_arg: str | None, dry_run: bool, force: bool) -> int:
    ver = validate_semver(normalize_version(version_arg)) if version_arg else read_root_version()
    tag_name = f"v{ver}"

    if cmd_check(tag_name) != 0:
        return 1

    notes = build_release_notes(ver)
    tag_message = f"Release {tag_name}\n\n{notes}"

    if dry_run:
        print(f"--- [dry-run] Annotated tag: {tag_name} ---")
        print(tag_message, end="")
        print("--- [dry-run] end ---")
        return 0

    with tempfile.NamedTemporaryFile("w", encoding="utf-8", suffix=".md", delete=False) as tmp:
        tmp.write(tag_message)
        tmp_path = Path(tmp.name)

    try:
        cmd = ["git", "tag", "-a", "--cleanup=verbatim", tag_name, "-F", str(tmp_path)]
        if force:
            cmd.insert(2, "-f")
        subprocess.run(cmd, cwd=REPO_ROOT, check=True)
    finally:
        tmp_path.unlink(missing_ok=True)

    print(f"Created annotated tag {tag_name} with release notes from CHANGELOG_zh.md & CHANGELOG.md.")
    print(f"Push with: git push origin main && git push origin {tag_name}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Manage code-buddy centralized version, release changelogs, and annotated release tags."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_check = sub.add_parser("check", help="Check version consistency across VERSION and Cargo manifests")
    p_check.add_argument("--tag", help="Also verify git tag name and changelog entries (e.g. v0.5.2)")

    sub.add_parser("sync", help="Sync cli/Cargo.toml and cli/Cargo.lock from root VERSION")

    p_bump = sub.add_parser("bump", help="Bump version across VERSION, CLI manifests, and insert changelog section")
    p_bump.add_argument("version", help="New SemVer version without leading 'v' (e.g. 0.5.2)")
    p_bump.add_argument(
        "--date",
        default=dt.date.today().isoformat(),
        help="Release date in YYYY-MM-DD format (default: today)",
    )

    p_tag = sub.add_parser(
        "tag",
        help="Create an annotated git tag v<VERSION> populated with release notes from changelogs",
    )
    p_tag.add_argument("version", nargs="?", help="Version to tag (defaults to root VERSION)")
    p_tag.add_argument("--dry-run", action="store_true", help="Print tag message without creating tag")
    p_tag.add_argument("--force", action="store_true", help="Replace existing tag if present")

    args = parser.parse_args()

    try:
        if args.command == "check":
            return cmd_check(args.tag)
        if args.command == "sync":
            return cmd_sync()
        if args.command == "bump":
            return cmd_bump(args.version, args.date)
        if args.command == "tag":
            return cmd_tag(args.version, args.dry_run, args.force)
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
