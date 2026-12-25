#!/usr/bin/env python3
"""The project's own signature on a release's packages, which the updater asks for.

    release_signing.py make-key working        # once per computer that holds a key
    release_signing.py public working
    release_signing.py build --tree REPOSITORY --output App.AppImage -- COMMAND ...
    release_signing.py fetch COMPUTER PATH/App.AppImage FOLDER
    release_signing.py state App-macos.zip --ssh-key ~/.ssh/id_ed25519   # on a computer that builds
    release_signing.py receive COMPUTER FOLDER/App-macos.zip            # here, once it is sent
    release_signing.py sign FOLDER --repository OWNER/REPO --product NAME --version 1.2.3 \\
        --commit SHA [--workflow .github/workflows/release.yml linux-x86_64=App.AppImage ...] \\
        [--built-here linux-x86_64=App.AppImage ...]
    release_signing.py compare FOLDER --repository OWNER/REPO --version 1.2.3
    release_signing.py test-sign working FILE  # a signature to try a key with

Each package is vouched for in the way its caller names, and never in another when that one fails:

- PLATFORM=FILE: GitHub's build attestation says that this workflow built it from that commit.
- --built-here PLATFORM=FILE: `build` made this very file here, from clean checkouts at the commit
  the version's tag names (build_record.py). It is signed before it is uploaded. `fetch` brings a
  file that `build` made on another of the maintainer's computers, with its record, over ssh. One
  that cannot be reached from here sends the file with what `state` writes, and `receive` takes it
  when ~/.config/port-signing/COMPUTER.builder holds the public SSH key it was signed with. `sign`
  then reads the tag in the repository --checkout names. The signed list does not say which computer.

A macOS package whose signature would not survive unpacking is refused (mac_package.py), and so is an
AppImage that brings an OpenSSL of its own into the updater's way (linux_package.py). A package of any
platform whose updater is switched off is refused too (updater_mark.py).

`sign` writes self-update.json and its signature beside the packages. With --apart it writes a list
for each package's platform instead, for a package that joins a release already public: the list the
others read stays as it is. `compare` comes after the upload: GitHub has to hold the signed files.

Keys lie in ~/.config/port-signing, readable by this user only. They never go into a repository, a
GitHub secret, a message or another computer.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

from build_record import Refused, build, built_here, digest, fetch, receive, state
from linux_package import check as check_linux_package
from mac_package import check as check_mac_package
from updater_mark import check as check_updater_mark

KEYS = Path("~/.config/port-signing").expanduser()
LIST_NAME = "self-update.json"
ATTESTED, BUILT_HERE = "attested", "built here"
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


def attested(file: Path, repository: str, commit: str, version: str, workflow: str) -> None:
    """GitHub's attestation: this very file came out of this workflow, run on this commit."""
    command = ["gh", "attestation", "verify", str(file), "--repo", repository]
    command += ["--source-digest", commit, "--source-ref", f"refs/tags/v{version}"]
    command += ["--signer-workflow", f"{repository}/{workflow}", "--deny-self-hosted-runners"]
    if subprocess.run(command, check=False).returncode != 0:
        refuse(f"{file.name} is not what {workflow} built from {commit}; nothing is signed")


def describe(package: str, vouched: str, options: argparse.Namespace) -> dict[str, object]:
    platform, equals, name = package.partition("=")
    file = options.folder / name
    if not equals or re.fullmatch(r"[a-z0-9_-]+", platform) is None or not file.is_file():
        refuse(f"{package} is not PLATFORM=FILE with a file in {options.folder}")
    if name != Path(name).name:
        refuse(f"{package}: give the file's name alone, it is looked up in {options.folder}")
    if vouched == ATTESTED:
        attested(file, options.repository, options.commit, options.version, options.workflow)
    else:
        about = (options.repository, options.commit, options.version, options.checkout)
        record = built_here(file, *about)
        print(f"signing: {name} was built on {record.machine or 'this computer'}")
    checks = {"linux": [check_linux_package], "macos": [check_mac_package]}
    for check in [*checks.get(platform.partition("-")[0], []), check_updater_mark]:
        if refusal := check(file):
            refuse(f"{refusal}; nothing is signed")
    size, sha256 = file.stat().st_size, digest(file)
    return {
        "platform": platform,
        "name": name,
        "size": size,
        "sha256": sha256,
        "vouched": vouched,
    }


def sign(options: argparse.Namespace) -> None:
    if re.fullmatch(r"[0-9a-f]{40}", options.commit) is None:
        refuse("--commit is a full commit hash")
    if options.packages and not options.workflow:
        refuse("--workflow names what built the packages GitHub attests")
    described = [describe(package, ATTESTED, options) for package in options.packages]
    described += [describe(package, BUILT_HERE, options) for package in options.built_here]
    if not described:
        refuse("no package is named")
    if len({package["platform"] for package in described}) != len(described):
        refuse("a platform is named twice")
    lists = {LIST_NAME: described}
    if options.apart:
        lists = {f"self-update.{package['platform']}.json": [package] for package in described}
    for name, packages in lists.items():
        listed = {
            "format": FORMAT,
            "product": options.product,
            "version": options.version,
            "commit": options.commit,
            "packages": packages,
        }
        file = options.folder / name
        file.write_text(json.dumps(listed, indent=2) + "\n", encoding="utf-8")
        sign_file(options.key, file)
        print(f"signing: {name} and {name}.minisig go to the release, before the packages")


def ask_github(*arguments: str) -> str:
    result = subprocess.run(["gh", *arguments], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        refuse(f"gh {arguments[0]}: {result.stderr.strip()}")
    return result.stdout


def compare(options: argparse.Namespace) -> None:
    """GitHub holds the files that were signed here, under a tag that names their commit."""
    lists = sorted(options.folder.glob("self-update*.json"))
    if not lists:
        refuse(f"{options.folder} holds no signed list")
    tag = f"v{options.version}"
    view = ("release", "view", tag, "--repo", options.repository, "--json", "assets")
    held = {
        asset["name"]: (asset["size"], asset["digest"])
        for asset in json.loads(ask_github(*view))["assets"]
    }
    tagged = ask_github("api", f"repos/{options.repository}/commits/{tag}", "--jq", ".sha").strip()
    for file in lists:
        signature = file.with_name(file.name + ".minisig")
        minisign("-V", "-q", "-P", public(options.key), "-x", str(signature), "-m", str(file))
        listed = json.loads(file.read_text(encoding="utf-8"))
        if listed["version"] != options.version:
            refuse(f"{file.name} is for version {listed['version']}")
        if listed["commit"] != tagged:
            refuse(f"{tag} on GitHub names {tagged}, and {file.name} {listed['commit']}")
        wanted = {package["name"]: package for package in listed["packages"]}
        signed = {name: (package["size"], package["sha256"]) for name, package in wanted.items()}
        for own in (file, signature):
            signed[own.name] = (own.stat().st_size, digest(own))
        for name, (size, sha256) in signed.items():
            if held.get(name) != (size, f"sha256:{sha256}"):
                refuse(f"{name} on GitHub is not the file that was signed; do not publish")
        for name, package in wanted.items():
            print(f"signing: GitHub holds {name} as signed ({package['vouched']})")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    steps = parser.add_subparsers(dest="step", required=True)
    for step in ("make-key", "public"):
        steps.add_parser(step).add_argument("name")
    test = steps.add_parser("test-sign")
    test.add_argument("name")
    test.add_argument("file", type=Path)
    building = steps.add_parser("build")
    building.add_argument("--tree", type=Path, default=Path())
    building.add_argument("--output", type=Path, action="append", required=True)
    building.add_argument("command", nargs="+")
    fetching = steps.add_parser("fetch")
    fetching.add_argument("machine")
    fetching.add_argument("output")
    fetching.add_argument("folder", type=Path)
    stating = steps.add_parser("state")
    stating.add_argument("file", type=Path)
    stating.add_argument("--ssh-key", type=Path, required=True)
    receiving = steps.add_parser("receive")
    receiving.add_argument("machine")
    receiving.add_argument("file", type=Path)
    signing = steps.add_parser("sign")
    signing.add_argument("folder", type=Path)
    signing.add_argument("packages", nargs="*", metavar="PLATFORM=FILE")
    signing.add_argument("--built-here", action="append", default=[], metavar="PLATFORM=FILE")
    signing.add_argument("--checkout", type=Path, help="where the tag is, for a fetched file")
    signing.add_argument("--apart", action="store_true")
    signing.add_argument("--repository", required=True)
    signing.add_argument("--product", required=True)
    signing.add_argument("--version", required=True)
    signing.add_argument("--commit", required=True)
    signing.add_argument("--workflow")
    signing.add_argument("--key", default="working")
    comparing = steps.add_parser("compare")
    comparing.add_argument("folder", type=Path)
    comparing.add_argument("--repository", required=True)
    comparing.add_argument("--version", required=True)
    comparing.add_argument("--key", default="working")
    options = parser.parse_args()
    os.umask(0o077 if options.step == "make-key" else 0o022)
    try:
        take(options)
    except Refused as why:
        refuse(str(why))
    return 0


def take(options: argparse.Namespace) -> None:
    if options.step == "make-key":
        make_key(options.name)
    elif options.step == "public":
        print(public(options.name))
    elif options.step == "test-sign":
        print(sign_file(options.name, options.file))
    elif options.step == "build":
        for record in build(options.tree, options.output, options.command):
            print(f"signing: {record.name} was built here from {record.commit}")
            for path, commit in record.linked.items():
                print(f"signing:   with {path} at {commit}")
    elif options.step == "fetch":
        record = fetch(options.machine, options.output, options.folder)
        print(f"signing: {record.name} was built on {record.machine} from {record.commit}")
    elif options.step == "state":
        statement = state(options.file, options.ssh_key.expanduser())
        print(f"signing: {statement} and {statement.name}.sig go with {options.file.name}")
    elif options.step == "receive":
        builder = key_file(options.machine).with_suffix(".builder")
        record = receive(options.machine, options.file, builder)
        print(f"signing: {record.name} was built on {record.machine} from {record.commit}")
    elif options.step == "compare":
        compare(options)
    else:
        sign(options)


if __name__ == "__main__":
    sys.exit(main())
