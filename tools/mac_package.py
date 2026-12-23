#!/usr/bin/env python3
"""Refuse a macOS ZIP whose app would no longer carry its signature once it is unpacked.

    mac_package.py App-macos.zip

macOS takes everything in Contents/MacOS and Contents/Frameworks for code. codesign keeps the
signature of a file there that is no program in the file's extended attributes, and those are lost
when the ZIP is unpacked without ditto, as an update is. Such files belong in Contents/Resources.

release_signing.py asks for this on any computer. On a Mac, which is where a port runs it on its
finished ZIP, the app is also unpacked with plain `unzip` and shown to codesign.
"""

from __future__ import annotations

import re
import stat
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

MACH_O = frozenset(
    {b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf"}
)
"""How a 64-bit, a 32-bit and a universal program or library start."""


def in_a_code_folder(name: str) -> bool:
    """Whether macOS wants code here. A framework has a layout, and a signature, of its own."""
    inside = name.rpartition(".app/")[2]  # of the innermost app, when one lies in another
    return bool(re.match(r"Contents/(MacOS|Frameworks)/", inside)) and ".framework/" not in inside


def misplaced(package: Path) -> list[str]:
    """The files in the app's code folders that are neither programs nor libraries."""
    found = []
    with zipfile.ZipFile(package) as archive:
        if not any(".app/Contents/MacOS/" in name for name in archive.namelist()):
            raise ValueError(f"{package.name} holds no app")
        for entry in archive.infolist():
            linked = stat.S_ISLNK(entry.external_attr >> 16)
            if entry.is_dir() or linked or not in_a_code_folder(entry.filename):
                continue
            with archive.open(entry) as file:
                if file.read(4) not in MACH_O:
                    found.append(entry.filename)
    return found


def check(package: Path) -> str:
    """Why this package must not be released; empty when it may."""
    try:
        wrong = misplaced(package)
    except (ValueError, zipfile.BadZipFile) as problem:
        return f"{package.name} is no macOS package: {problem}"
    if wrong:
        return f"{package.name} holds files that are no programs among its code: {', '.join(wrong)}"
    return ""


def check_unpacked(package: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="mac-package-") as folder:
        subprocess.run(["unzip", "-q", str(package.resolve()), "-d", folder], check=True)
        apps = [
            app
            for app in sorted(Path(folder).rglob("*.app"))
            if not any(above.suffix == ".app" for above in app.relative_to(folder).parents)
        ]
        if not apps:
            raise SystemExit(f"mac package: {package.name} holds no app once it is unpacked")
        for app in apps:
            verify = ["codesign", "--verify", "--deep", "--strict", "--verbose=2", str(app)]
            if subprocess.run(verify, check=False).returncode != 0:
                raise SystemExit(f"mac package: {app.name} has no valid signature once unpacked")


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    package = Path(sys.argv[1])
    if refusal := check(package):
        raise SystemExit(f"mac package: {refusal}")
    if sys.platform != "darwin":
        print(f"mac package: {package.name} has only code among its code; codesign needs a Mac")
        return 0
    check_unpacked(package)
    print(f"mac package: {package.name} keeps its signature when it is unpacked")
    return 0


if __name__ == "__main__":
    sys.exit(main())
