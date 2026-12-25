#!/usr/bin/env python3
"""Refuse a package whose program was built with its updater switched off.

    updater_mark.py App.AppImage | App-windows.zip | App-macos.zip | App.apk

Such a package installs and plays like any other, but never offers a new version, so its players
stay on it. `Options::release_build` decides it when the program is built, and leaves its words in
the program. They are looked for in every program and library of the package. A self-update from
before these words (2026-12-25) leaves none, and is refused as well.

release_signing.py asks for this. An AppImage needs unsquashfs (squashfs-tools).
"""

from __future__ import annotations

import argparse
import shutil
import sys
import zipfile
from collections.abc import Iterator
from pathlib import Path
from typing import IO

from linux_package import unpacked
from mac_package import MACH_O

ON = b"self-update: a release package"
"""How the words of include/self_update/self_update.h's ReleaseBuild begin."""
CODE = (b"\x7fELF", b"MZ", *MACH_O)
PIECE = 1 << 20


def holds(file: IO[bytes]) -> bool:
    """Whether this is a program or a library with the words in it."""
    piece = file.read(PIECE)
    if not piece.startswith(CODE):
        return False
    before = b""
    while piece:
        if ON in before + piece:
            return True
        before = piece[-len(ON) :]
        piece = file.read(PIECE)
    return False


def found(package: Path) -> Iterator[bool]:
    if zipfile.is_zipfile(package):
        with zipfile.ZipFile(package) as archive:
            for entry in archive.infolist():
                with archive.open(entry) as file:
                    yield holds(file)
        return
    with unpacked(package) as files:
        for path in files.rglob("*"):
            if path.is_file() and not path.is_symlink():
                with path.open("rb") as file:
                    yield holds(file)


def check(package: Path) -> str:
    """Why this package must not be released; empty when it may."""
    if not zipfile.is_zipfile(package) and shutil.which("unsquashfs") is None:
        return f"{package.name} cannot be looked into: unsquashfs is not installed"
    try:
        if any(found(package)):
            return ""
    except (ValueError, zipfile.BadZipFile) as problem:
        return f"{package.name} is no package: {problem}"
    return (
        f"{package.name} cannot update itself: its updater is switched off (Options::release_build),"
        " or its self-update is older than 2026-12-25"
    )


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("package", type=Path)
    package = parser.parse_args().package
    if refusal := check(package):
        raise SystemExit(f"updater mark: {refusal}")
    print(f"updater mark: {package.name} can update itself")
    return 0


if __name__ == "__main__":
    sys.exit(main())
