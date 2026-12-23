"""What this computer built, written down by the step that built it.

`build` runs a packaging command itself: before it, no output exists and every checkout is clean;
after it, the outputs exist and the checkouts are still clean at the same commits. Only then is a
record of each output kept, under its SHA-256. A file from anywhere else has none.

The records lie on the same computer as the signing key. They find mistakes; they are no protection
against someone who controls this computer.
"""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
from dataclasses import asdict, dataclass
from pathlib import Path


class Refused(Exception):
    pass


@dataclass(frozen=True)
class Record:
    name: str
    size: int
    sha256: str
    tree: str
    commit: str
    linked: dict[str, str]
    """Other checkouts in the tree or linked from it, which git does not pin: path to commit."""
    command: list[str]


def records() -> Path:
    state = os.environ.get("XDG_STATE_HOME") or "~/.local/state"
    return Path(state).expanduser() / "port-signing/builds"


def digest(file: Path) -> str:
    with file.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def git(tree: Path, *arguments: str) -> str:
    command = ["git", "-C", str(tree), *arguments]
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise Refused(f"git {arguments[0]} in {tree}: {result.stderr.strip()}")
    return result.stdout


def clean_commit(tree: Path) -> str:
    """The commit of a checkout that holds nothing else, its submodules included."""
    status = ["status", "--porcelain", "--untracked-files=all", "--ignore-submodules=none"]
    changed = git(tree, *status).splitlines()
    if changed:
        raise Refused(f"{tree} is not clean: {', '.join(line[3:] for line in changed[:5])}")
    return git(tree, "rev-parse", "HEAD").strip()


def linked_checkouts(tree: Path) -> list[Path]:
    """Checkouts git says nothing of: at an ignored place in the tree, or where a link leads."""
    ignored = ["ls-files", "-z", "--others", "--ignored", "--exclude-standard", "--directory"]
    names = (git(tree, "ls-files", "-z") + git(tree, *ignored)).split("\0")
    found = set()
    for name in names:
        place = tree / name.rstrip("/")
        if not name or not place.is_dir():
            continue
        if place.is_symlink():
            target = place.resolve()
            if target.is_relative_to(tree):
                continue
        elif (place / ".git").exists() and name.endswith("/"):
            target = place
        else:
            continue
        try:
            found.add(Path(git(target, "rev-parse", "--show-toplevel").strip()))
        except Refused:
            continue  # a folder of files that is no checkout
    return sorted(found)


def sources(tree: Path) -> dict[str, str]:
    """Every checkout the build reads, with its commit: the tree first, then what it links to."""
    commits: dict[str, str] = {}
    waiting = [tree]
    while waiting:
        checkout = waiting.pop(0)
        if str(checkout) not in commits:
            commits[str(checkout)] = clean_commit(checkout)
            waiting += linked_checkouts(checkout)
    return commits


def build(tree: Path, outputs: list[Path], command: list[str]) -> list[Record]:
    tree = Path(git(tree, "rev-parse", "--show-toplevel").strip())
    for output in outputs:
        if output.exists():
            raise Refused(f"{output} is there already; a build is recorded only when it makes it")
    before = sources(tree)
    if subprocess.run(command, check=False).returncode != 0:
        raise Refused(f"{command[0]} failed; nothing is recorded")
    if sources(tree) != before:
        raise Refused("a checkout moved to another commit during the build; nothing is recorded")
    made = []
    for output in outputs:
        if output.is_symlink() or not output.is_file():
            raise Refused(f"the build did not make {output}; nothing is recorded")
        linked = {path: commit for path, commit in before.items() if path != str(tree)}
        size = output.stat().st_size
        made.append(
            Record(output.name, size, digest(output), str(tree), before[str(tree)], linked, command)
        )
    records().mkdir(parents=True, exist_ok=True)
    for record in made:
        text = json.dumps(asdict(record), indent=2) + "\n"
        (records() / f"{record.sha256}.json").write_text(text, encoding="utf-8")
    return made


def built_here(file: Path, repository: str, commit: str, version: str) -> Record:
    """The record of this very file, built from the commit that the version's tag names."""
    sha256 = digest(file)
    kept = records() / f"{sha256}.json"
    if not kept.is_file():
        raise Refused(f"{file.name} is not a file this computer built: there is no record of it")
    record = Record(**json.loads(kept.read_text(encoding="utf-8")))
    if (record.name, record.size, record.sha256) != (file.name, file.stat().st_size, sha256):
        raise Refused(f"{file.name} is not what its build record describes")
    if record.commit != commit:
        raise Refused(f"{file.name} was built from {record.commit}, not from {commit}")
    tree = Path(record.tree)
    tagged = git(tree, "rev-parse", f"refs/tags/v{version}^{{commit}}").strip()
    if tagged != commit:
        raise Refused(f"the tag v{version} names {tagged}, not {commit}")
    origin = git(tree, "remote", "get-url", "origin").strip().removesuffix(".git")
    if not origin.endswith((f"/{repository}", f":{repository}")):
        raise Refused(f"{file.name} was built from {origin}, not from {repository}")
    return record
