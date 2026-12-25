#!/usr/bin/env python3
"""Refuse an AppImage that would crash at the updater's first secure request.

    linux_package.py App.AppImage

The updater loads the system's libcurl, which brings the system's OpenSSL. A program or library in
the package that exports OpenSSL's names without a version (a static OpenSSL or LibreSSL inside it)
takes their place, and the two halves do not fit: "free(): invalid pointer". Plain http, which local
tests use, never gets there. Hidden symbols, or ones with a version of their own, stay out of the way.

release_signing.py asks for this. It needs unsquashfs (squashfs-tools) and readelf (binutils).
"""

from __future__ import annotations

import re
import shutil
import struct
import subprocess
import sys
import tempfile
from collections.abc import Iterator
from contextlib import contextmanager
from pathlib import Path

ELF = b"\x7fELF"
OPENSSL = re.compile(r"(SSL|CRYPTO|EVP|OPENSSL)_\w+")
"""The beginnings every OpenSSL, LibreSSL and BoringSSL has among its names. A version follows an @."""


def file_system_at(package: Path) -> int:
    """Where an AppImage's files begin: right behind the ELF program at its start."""
    with package.open("rb") as file:
        head = file.read(64)
    if len(head) < 64 or head[:6] != ELF + b"\x02\x01":
        raise ValueError("it does not start with a 64-bit program")
    (sections,) = struct.unpack_from("<Q", head, 0x28)
    size, count = struct.unpack_from("<HH", head, 0x3A)
    return sections + size * count


@contextmanager
def unpacked(package: Path) -> Iterator[Path]:
    """The folder of an AppImage's files, gone afterwards. ValueError when it is none."""
    begin = file_system_at(package)
    # Beside the package: unpacked, a port can be too large for a /tmp in memory.
    with tempfile.TemporaryDirectory(prefix=".linux-package-", dir=package.parent) as folder:
        files = Path(folder) / "files"
        command = ["unsquashfs", "-quiet", "-no-progress", "-no-xattrs", "-offset", str(begin)]
        command += ["-dest", str(files), str(package)]
        done = subprocess.run(command, check=False, capture_output=True, text=True)
        if done.returncode != 0:
            raise ValueError(done.stderr.strip())
        yield files


def exported(binary: Path) -> list[str]:
    """OpenSSL's names that this program or library offers to every other one, without a version."""
    command = ["readelf", "--dyn-syms", "--wide", str(binary)]
    table = subprocess.run(command, check=True, capture_output=True, text=True).stdout
    found = []
    for line in table.splitlines():
        # Num: Value Size Type Bind Vis Ndx Name
        parts = line.split()
        if len(parts) < 8 or not parts[0].rstrip(":").isdigit():
            continue
        bind, visibility, section, name = parts[4], parts[5], parts[6], parts[-1]
        offered = bind != "LOCAL" and visibility in ("DEFAULT", "PROTECTED") and section != "UND"
        if offered and OPENSSL.fullmatch(name):
            found.append(name)
    return found


def check(package: Path) -> str:
    """Why this package must not be released; empty when it may."""
    for tool in ("unsquashfs", "readelf"):
        if shutil.which(tool) is None:
            return f"{package.name} cannot be looked into: {tool} is not installed"
    try:
        with unpacked(package) as files:
            return clash(package, files)
    except ValueError as problem:
        return f"{package.name} is no AppImage: {problem}"


def clash(package: Path, files: Path) -> str:
    for file in sorted(files.rglob("*")):
        if file.is_symlink() or not file.is_file():
            continue
        with file.open("rb") as opened:
            if opened.read(4) != ELF:
                continue
        if names := exported(file):
            return (
                f"{package.name}: {file.relative_to(files)} exports {len(names)} of OpenSSL's "
                f"names without a version ({names[0]}); the updater would crash with them"
            )
    return ""


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    package = Path(sys.argv[1])
    if refusal := check(package):
        raise SystemExit(f"linux package: {refusal}")
    print(f"linux package: {package.name} leaves the system's OpenSSL alone")
    return 0


if __name__ == "__main__":
    sys.exit(main())
