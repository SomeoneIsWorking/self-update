#!/usr/bin/env python3
"""The project's own signature on a release's packages, which the updater asks for.

    release_signing.py make-key working        # once per computer that holds a key
    release_signing.py public working
    release_signing.py sign FOLDER --repository OWNER/REPO --product NAME --version 1.2.3 \\
        --commit SHA --workflow .github/workflows/release.yml linux-x86_64=App.AppImage ...
    release_signing.py test-sign working FILE  # a signature to try a key with

`sign` first asks GitHub's build attestation whether each package in FOLDER was built from that
commit by that workflow, then writes self-update.json and its signature beside them. Keys lie in
~/.config/port-signing, readable by this user only. They never go into a repository, a GitHub
secret, a message or another computer.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

KEYS = Path("~/.config/port-signing").expanduser()
LIST_NAME = "self-update.json"
FORMAT = 1


def refuse(message: str) -> None:
    raise SystemExit(f"signing: {message}")


def minisign(*arguments: str) -> None:
    program = shutil.which("minisign")
    if program is None:
        refuse("minisign is not installed (dnf install minisign, brew install minisign)")
    subprocess.run([program, *arguments], check=True, stdin=subprocess.DEVNULL)


def classic() -> list[str]:
    """minisign 2 makes keys of another kind unless it is told; older versions know only these."""
    usage = subprocess.run(["minisign", "-h"], capture_output=True, text=True, check=False)
    return ["-E"] if "[-E]" in usage.stdout + usage.stderr else []


def key_file(name: str) -> Path:
    if re.fullmatch(r"[a-z][a-z0-9-]*", name) is None:
        refuse(f"{name} is no name for a key")
    return KEYS / f"{name}.key"


def make_key(name: str) -> None:
    secret = key_file(name)
    if secret.exists():
        refuse(f"{secret} exists; a key in use is never replaced")
    KEYS.mkdir(parents=True, exist_ok=True)
    KEYS.chmod(0o700)
    minisign("-G", *classic(), "-W", "-p", str(secret.with_suffix(".pub")), "-s", str(secret))
    secret.chmod(0o600)
    print(public(name))


def public(name: str) -> str:
    lines = key_file(name).with_suffix(".pub").read_text(encoding="utf-8").splitlines()
    return lines[1]


def sign_file(name: str, file: Path) -> Path:
    secret = key_file(name)
    if not secret.is_file():
        refuse(f"{secret} is not on this computer")
    if secret.stat().st_mode & 0o077:
        refuse(f"others can read {secret}")
    signature = file.with_name(file.name + ".minisig")
    minisign("-S", "-s", str(secret), "-x", str(signature), "-m", str(file))
    minisign("-V", "-P", public(name), "-x", str(signature), "-m", str(file))
    return signature


def built_by_us(file: Path, repository: str, commit: str, version: str, workflow: str) -> None:
    """GitHub's attestation: this very file came out of this workflow, run on this commit."""
    command = ["gh", "attestation", "verify", str(file), "--repo", repository]
    command += ["--source-digest", commit, "--source-ref", f"refs/tags/v{version}"]
    command += ["--signer-workflow", f"{repository}/{workflow}", "--deny-self-hosted-runners"]
    if subprocess.run(command, check=False).returncode != 0:
        refuse(f"{file.name} is not what {workflow} built from {commit}; nothing is signed")


def describe(folder: Path, packages: list[str]) -> list[dict[str, object]]:
    described = []
    for package in packages:
        platform, equals, name = package.partition("=")
        file = folder / name
        if not equals or not file.is_file():
            refuse(f"{package} is not PLATFORM=FILE with a file in {folder}")
        with file.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        described.append(
            {"platform": platform, "name": name, "size": file.stat().st_size, "sha256": digest}
        )
    return described


def sign(options: argparse.Namespace) -> None:
    if re.fullmatch(r"[0-9a-f]{40}", options.commit) is None:
        refuse("--commit is a full commit hash")
    described = describe(options.folder, options.packages)
    for package in described:
        file = options.folder / str(package["name"])
        built_by_us(file, options.repository, options.commit, options.version, options.workflow)
    listed = {
        "format": FORMAT,
        "product": options.product,
        "version": options.version,
        "packages": described,
    }
    file = options.folder / LIST_NAME
    file.write_text(json.dumps(listed, indent=2) + "\n", encoding="utf-8")
    signature = sign_file(options.key, file)
    print(f"signing: {file} and {signature.name} go to the release beside the packages")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    steps = parser.add_subparsers(dest="step", required=True)
    for step in ("make-key", "public"):
        steps.add_parser(step).add_argument("name")
    test = steps.add_parser("test-sign")
    test.add_argument("name")
    test.add_argument("file", type=Path)
    signing = steps.add_parser("sign")
    signing.add_argument("folder", type=Path)
    signing.add_argument("packages", nargs="+", metavar="PLATFORM=FILE")
    signing.add_argument("--repository", required=True)
    signing.add_argument("--product", required=True)
    signing.add_argument("--version", required=True)
    signing.add_argument("--commit", required=True)
    signing.add_argument("--workflow", required=True)
    signing.add_argument("--key", default="working")
    options = parser.parse_args()
    os.umask(0o077 if options.step == "make-key" else 0o022)
    if options.step == "make-key":
        make_key(options.name)
    elif options.step == "public":
        print(public(options.name))
    elif options.step == "test-sign":
        print(sign_file(options.name, options.file))
    else:
        sign(options)
    return 0


if __name__ == "__main__":
    sys.exit(main())
