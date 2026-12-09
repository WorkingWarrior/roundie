#!/usr/bin/env python3
"""Keep the debug artifacts of every firmware image installed on a board.

A crash record names the firmware that panicked by the first bytes of its
ELF SHA-256 (RS1 CRASH "firmware", esp_app_desc_t.app_elf_sha256). This tool
copies a build's ELF, map, application image, sdkconfig and project
description into ARCHIVE/<ELF SHA-256>/ with a manifest (version, git commit,
dirty tree), and finds the ELF again by a hash prefix. The archive lives
outside the repository: $ROUNDIE_BUILD_ARCHIVE, or
~/.local/share/roundie/builds. tools/roundie_ota.py upload archives the
image's build before sending it; tools/roundie_crash.py looks the firmware up
here.

  roundie_build_archive.py archive build-eabi
  roundie_build_archive.py find 5c5c5c5c5c5c5c5c
"""
import argparse
import datetime
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

# esp_image_header_t (24 B) + the first segment header (8 B), then
# esp_app_desc_t: version at +16, app_elf_sha256 at +144.
DESC = 32
VERSION = slice(DESC + 16, DESC + 48)
ELF_SHA = slice(DESC + 144, DESC + 176)
ARTIFACTS = ("sdkconfig", "project_description.json")


class ArchiveError(Exception):
    pass


def default_archive():
    configured = os.environ.get("ROUNDIE_BUILD_ARCHIVE")
    if configured:
        return Path(configured)
    return Path.home() / ".local" / "share" / "roundie" / "builds"


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 16), b""):
            digest.update(block)
    return digest.hexdigest()


def git_state(source):
    try:
        commit = subprocess.run(["git", "-C", str(source), "rev-parse", "HEAD"], check=True,
                                capture_output=True, text=True).stdout.strip()
        dirty = subprocess.run(["git", "-C", str(source), "status", "--porcelain", "--untracked-files=no"],
                               check=True, capture_output=True, text=True).stdout.strip() != ""
    except (OSError, subprocess.CalledProcessError):
        return None, None
    return commit, dirty


def archive(build, root=None):
    """Archive one build directory; returns the entry's directory."""
    build = Path(build)
    root = Path(root) if root is not None else default_archive()
    try:
        description = json.loads((build / "project_description.json").read_text())
        elf = build / description["app_elf"]
        image = build / description["app_bin"]
        header = image.read_bytes()[:ELF_SHA.stop]
    except (OSError, KeyError, ValueError) as error:
        raise ArchiveError(f"{build}: not an ESP-IDF build directory ({error})") from error
    elf_sha = sha256(elf)
    # The image must have been linked from this ELF, or the entry would
    # symbolize a crash against the wrong code.
    if len(header) < ELF_SHA.stop or header[ELF_SHA].hex() != elf_sha:
        raise ArchiveError(f"{image.name} does not embed the SHA-256 of {elf.name}: rebuild first")
    entry = root / elf_sha
    if (entry / elf.name).is_file() and sha256(entry / elf.name) == elf_sha:
        return entry
    staging = root / f".{elf_sha}.partial"
    shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir(parents=True)
    for source in [elf, image, elf.with_suffix(".map")] + [build / name for name in ARTIFACTS]:
        if source.is_file():
            shutil.copy2(source, staging / source.name)
    commit, dirty = git_state(description.get("project_path", build))
    manifest = {
        "format": 1,
        "elf_sha256": elf_sha,
        "image_sha256": sha256(image),
        "version": header[VERSION].split(b"\0", 1)[0].decode("ascii", errors="replace"),
        "elf": elf.name,
        "git_commit": commit,
        "git_dirty": dirty,
        "archived": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
    }
    (staging / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    shutil.rmtree(entry, ignore_errors=True)
    staging.rename(entry)
    return entry


def find(prefix, root=None):
    """The archived firmware ELF whose SHA-256 starts with prefix, or None."""
    prefix = prefix.lower()
    if len(prefix) < 8 or any(c not in "0123456789abcdef" for c in prefix):
        raise ArchiveError("the prefix needs at least 8 hexadecimal digits")
    root = Path(root) if root is not None else default_archive()
    if not root.is_dir():
        return None
    matches = [entry for entry in root.iterdir() if entry.is_dir() and entry.name.startswith(prefix)]
    if len(matches) > 1:
        raise ArchiveError(f"prefix {prefix} matches {len(matches)} archived builds")
    if not matches:
        return None
    manifest = json.loads((matches[0] / "manifest.json").read_text())
    elf = matches[0] / manifest["elf"]
    if sha256(elf) != manifest["elf_sha256"]:
        raise ArchiveError(f"{elf} does not match its manifest")
    return elf


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--archive", type=Path, help="archive directory (default: $ROUNDIE_BUILD_ARCHIVE or "
                        "~/.local/share/roundie/builds)")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("archive").add_argument("build", type=Path)
    commands.add_parser("find").add_argument("prefix")
    args = parser.parse_args(argv)
    try:
        if args.command == "archive":
            print(archive(args.build, args.archive))
        else:
            elf = find(args.prefix, args.archive)
            if elf is None:
                print(f"no archived build starts with {args.prefix}", file=sys.stderr)
                return 1
            print(elf)
    except ArchiveError as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
