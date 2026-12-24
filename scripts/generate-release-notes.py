#!/usr/bin/env python3
"""Generate bundled AnimeHub Desktop release notes JSON from docs/novedades and the git tags,
or the message of a tag.

Usage:
    python scripts/generate-release-notes.py --repo <dir> --output <path/releases.json>
                                             [--current-version X.Y.Z]
    python scripts/generate-release-notes.py --tag-message X.Y.Z

Each version has the notes of `docs/novedades/X.Y.Z.md`, or the message of its annotated
`vX.Y.Z` tag when it has no file; the tag gives its ISO date (YYYY-MM-DD). A version with a
file and no tag yet, the one being prepared, goes in without a date. Writes deterministic JSON
sorted strictly descending by SemVer. Only rewrites `--output` when bytes change so incremental
Ninja/CMake builds do not needlessly re-run rcc.

Without git (e.g. source tarball) the files are enough. Without either, an existing non-empty
`--output` file is preserved untouched; otherwise `{"releases": []}` is written cleanly with
exit code 0.

`--tag-message` prints the notes of a version with the link to all its changes at the end, as
GitHub's own notes have it. The app has a link of its own, so the JSON leaves that line out.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

SEMVER_RE = re.compile(r"^v?(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$")
DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")

CHANGES_RE = re.compile(r"\n*^\*\*Todos los cambios\*\*:[^\n]*\s*\Z", re.MULTILINE)
HOMEPAGE_RE = re.compile(r'HOMEPAGE_URL\s+"([^"]+)"')

RECORD_SEP = "\x1e"
FIELD_SEP = "\x1f"


def parse_semver(text: str) -> tuple[int, int, int] | None:
    match = SEMVER_RE.match(text.strip())
    if not match:
        return None
    ver = (int(match.group(1)), int(match.group(2)), int(match.group(3)))
    if ver == (0, 0, 0):
        return None
    return ver


def is_git_repo(git_bin: str, repo: Path) -> bool:
    try:
        proc = subprocess.run(
            [git_bin, "-C", str(repo), "rev-parse", "--git-dir"],
            capture_output=True,
            check=False,
        )
    except OSError:
        return False
    return proc.returncode == 0


def collect_releases(
    git_bin: str,
    repo: Path,
    max_version: tuple[int, int, int] | None,
) -> list[dict[str, str]] | None:
    fmt = "%(refname:short)%1f%(objecttype)%1f%(creatordate:short)%1f%(contents)%1e"
    try:
        proc = subprocess.run(
            [
                git_bin,
                "-C",
                str(repo),
                "-c",
                "i18n.logOutputEncoding=UTF-8",
                "tag",
                "-l",
                "v*",
                "--sort=-v:refname",
                f"--format={fmt}",
            ],
            capture_output=True,
            check=False,
        )
    except OSError:
        return None

    if proc.returncode != 0:
        return None

    text = proc.stdout.decode("utf-8", errors="replace")
    parsed_entries: list[tuple[tuple[int, int, int], dict[str, str]]] = []
    seen_versions: set[tuple[int, int, int]] = set()

    for record in text.split(RECORD_SEP):
        if not record.strip():
            continue
        parts = record.split(FIELD_SEP, 3)
        if len(parts) != 4:
            continue

        tag = parts[0].strip()
        obj_type = parts[1].strip()
        raw_date = parts[2].strip()
        raw_notes = parts[3]

        if obj_type != "tag" or not tag.startswith("v"):
            continue

        ver = parse_semver(tag)
        if ver is None or ver in seen_versions:
            continue
        if max_version is not None and ver > max_version:
            continue

        seen_versions.add(ver)
        date = raw_date if DATE_RE.match(raw_date) else ""
        notes = CHANGES_RE.sub("", raw_notes.replace("\r\n", "\n").replace("\r", "\n")).strip()
        canonical_version = f"{ver[0]}.{ver[1]}.{ver[2]}"
        parsed_entries.append(
            (
                ver,
                {
                    "version": canonical_version,
                    "tag": tag,
                    "date": date,
                    "notes": notes,
                },
            )
        )

    parsed_entries.sort(key=lambda item: item[0], reverse=True)
    return [entry for _, entry in parsed_entries]


def written_notes(
    repo: Path, max_version: tuple[int, int, int] | None
) -> dict[tuple[int, int, int], str]:
    notes = {}
    for path in (repo / "docs" / "novedades").glob("*.md"):
        ver = parse_semver(path.stem)
        if ver is None or (max_version is not None and ver > max_version):
            continue
        text = path.read_text(encoding="utf-8").strip()
        if text:
            notes[ver] = text
    return notes


def with_written_notes(
    releases: list[dict[str, str]], notes: dict[tuple[int, int, int], str]
) -> list[dict[str, str]]:
    by_version = {parse_semver(entry["version"]): entry for entry in releases}
    for ver, text in notes.items():
        version = f"{ver[0]}.{ver[1]}.{ver[2]}"
        entry = by_version.setdefault(
            ver, {"version": version, "tag": f"v{version}", "date": "", "notes": ""}
        )
        entry["notes"] = text
    return [by_version[ver] for ver in sorted(by_version, reverse=True)]


def write_if_changed(output: Path, content: bytes) -> bool:
    try:
        if output.is_file() and output.read_bytes() == content:
            return False
    except OSError:
        pass

    output.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = output.parent / f".{output.name}.{os.getpid()}.tmp"
    try:
        with tmp_path.open("wb") as fh:
            fh.write(content)
        os.replace(tmp_path, output)
    finally:
        if tmp_path.exists():
            try:
                tmp_path.unlink()
            except OSError:
                pass
    return True


def tag_message(repo: Path, version: tuple[int, int, int]) -> str:
    """The notes of a version and where GitHub shows what changed since the one before."""
    name = ".".join(map(str, version))
    notes = written_notes(repo, None).get(version)
    if not notes:
        raise SystemExit(f"generate-release-notes: no docs/novedades/{name}.md")
    git_bin = shutil.which("git")
    tags = collect_releases(git_bin, repo, version) if git_bin else None
    if tags is None:
        raise SystemExit("generate-release-notes: the tags could not be read")
    before = next((entry["tag"] for entry in tags if parse_semver(entry["tag"]) < version), None)
    homepage = HOMEPAGE_RE.search((repo / "CMakeLists.txt").read_text(encoding="utf-8"))[1]
    page = f"compare/{before}...v{name}" if before else f"releases/tag/v{name}"
    return f"{notes}\n\n**Todos los cambios**: {homepage}/{page}\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate bundled releases.json from docs/novedades and the git tags."
    )
    parser.add_argument(
        "--repo",
        type=Path,
        default=Path("."),
        help="Path to the git repository root.",
    )
    parser.add_argument(
        "--output",
        type=Path,
        help="Output path for generated releases.json.",
    )
    parser.add_argument(
        "--current-version",
        type=str,
        default=None,
        help="Optional X.Y.Z upper-bound version to include.",
    )
    parser.add_argument(
        "--tag-message",
        metavar="X.Y.Z",
        help="Print the message of that version's tag instead.",
    )
    args = parser.parse_args(argv)

    if args.tag_message:
        version = parse_semver(args.tag_message)
        if version is None:
            parser.error(f"'{args.tag_message}' is not a version")
        sys.stdout.buffer.write(tag_message(args.repo, version).encode("utf-8"))
        return 0
    if args.output is None:
        parser.error("--output or --tag-message is needed")

    max_version: tuple[int, int, int] | None = None
    if args.current_version:
        max_version = parse_semver(args.current_version)
        if max_version is None:
            print(
                f"generate-release-notes: ignoring invalid --current-version '{args.current_version}'",
                file=sys.stderr,
            )

    git_bin = shutil.which("git")
    releases: list[dict[str, str]] | None = None
    if git_bin and args.repo.exists() and is_git_repo(git_bin, args.repo):
        releases = collect_releases(git_bin, args.repo, max_version)

    written = written_notes(args.repo, max_version)
    if written:
        releases = with_written_notes(releases or [], written)

    if releases is None:
        if args.output.is_file():
            try:
                if args.output.stat().st_size > 0:
                    return 0
            except OSError:
                pass
        fallback = b'{"releases": []}\n'
        write_if_changed(args.output, fallback)
        return 0

    payload = {"releases": releases}
    encoded = (json.dumps(payload, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
    write_if_changed(args.output, encoded)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
