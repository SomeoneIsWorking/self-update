"""What this computer built, written down by the step that built it.

`build` runs a packaging command itself: before it, no output exists and every checkout is clean;
after it, the outputs exist and the checkouts are still clean at the same commits. Only then is a
record of each output kept, under its SHA-256. A file from anywhere else has none.

`fetch` brings such a file here from another of the maintainer's computers, over ssh, together with
the record its build left there. The record then says which computer that was.

A computer that this one cannot reach sends its file instead. `state` signs the file's record there
with that computer's SSH key, and `receive` takes it here only with a signature by the one key that
KEYS/COMPUTER.builder names (a public key as ssh writes it).

The records lie on the same computer as the signing key. They find mistakes; they are no protection
against someone who controls this computer, or the one a file was fetched from.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shlex
import subprocess
import tempfile
from dataclasses import asdict, dataclass, replace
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
    origin: str = ""
    """The repository the tree came from; records from before 2026-12-24 do not say."""
    machine: str = ""
    """What ssh calls the computer that built it, when `fetch` brought it from another."""


def records() -> Path:
    state = os.environ.get("XDG_STATE_HOME") or "~/.local/state"
    return Path(state).expanduser() / "port-signing/builds"


NAMESPACE = "port-build"
"""What ssh-keygen signs a statement for, so that no other signature of that key passes as one."""
STATEMENT = ".built.json"
REMOTE_RECORDS = ".local/state/port-signing/builds"
"""`records` on the computer `fetch` asks, seen from its home folder."""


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


def origin_of(tree: Path) -> str:
    return git(tree, "remote", "get-url", "origin").strip().removesuffix(".git")


def keep(record: Record) -> None:
    records().mkdir(parents=True, exist_ok=True)
    text = json.dumps(asdict(record), indent=2) + "\n"
    (records() / f"{record.sha256}.json").write_text(text, encoding="utf-8")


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
            Record(
                name=output.name,
                size=size,
                sha256=digest(output),
                tree=str(tree),
                commit=before[str(tree)],
                linked=linked,
                command=command,
                origin=origin_of(tree),
            )
        )
    for record in made:
        keep(record)
    return made


def ask(machine: str, *command: str, into: Path | None = None) -> str:
    """What a command says on another of the maintainer's computers, or its output as a file."""
    words = ["ssh", "-o", "BatchMode=yes", "--", machine, shlex.join(command)]
    with into.open("xb") if into else tempfile.TemporaryFile() as stream:
        done = subprocess.run(words, stdin=subprocess.DEVNULL, stdout=stream, check=False)
        if done.returncode != 0:
            raise Refused(f"{machine} does not answer {shlex.join(command)}")
        if into:
            return ""
        stream.seek(0)
        return stream.read().decode()


def fetch(machine: str, output: str, folder: Path) -> Record:
    """A file that `build` made on that computer, with the record kept there."""
    name = Path(output).name
    file = folder / name
    if file.exists():
        raise Refused(f"{file} is there already")
    sha256 = ask(machine, "sha256sum", "--", output).split()[0].lstrip("\\")
    if re.fullmatch(r"[0-9a-f]{64}", sha256) is None:
        raise Refused(f"{machine} names no SHA-256 of {output}")
    text = ask(machine, "cat", "--", f"{REMOTE_RECORDS}/{sha256}.json")
    record = replace(Record(**json.loads(text)), machine=machine)
    ask(machine, "cat", "--", output, into=file)
    if (record.name, record.size, record.sha256) != (name, file.stat().st_size, digest(file)):
        file.unlink()
        raise Refused(f"{name} did not arrive as {machine} recorded it")
    keep(record)
    return record


def state(file: Path, key: Path) -> Path:
    """This computer's signed word on a file it built, to send along with the file."""
    kept = records() / f"{digest(file)}.json"
    if not kept.is_file():
        raise Refused(f"{file.name} is not a file this computer built: there is no record of it")
    statement = file.with_name(file.name + STATEMENT)
    signature = statement.with_name(statement.name + ".sig")
    signature.unlink(missing_ok=True)  # ssh-keygen would ask
    statement.write_bytes(kept.read_bytes())
    command = ["ssh-keygen", "-Y", "sign", "-n", NAMESPACE, "-f", str(key), str(statement)]
    if subprocess.run(command, stdin=subprocess.DEVNULL, check=False).returncode != 0:
        raise Refused(f"{statement.name} got no signature from {key}")
    return statement


def receive(machine: str, file: Path, builder: Path) -> Record:
    """Keep the record that came with `file`, when that computer's key signed it."""
    if not builder.is_file():
        raise Refused(f"{builder} is missing: it holds the public SSH key of {machine}")
    statement = file.with_name(file.name + STATEMENT)
    signature = statement.with_name(statement.name + ".sig")
    for sent in (file, statement, signature):
        if not sent.is_file():
            raise Refused(f"{sent} is missing")
    said = statement.read_bytes()
    with tempfile.NamedTemporaryFile("w", suffix=".signers", encoding="utf-8") as signers:
        kind, key = builder.read_text(encoding="utf-8").split()[:2]
        signers.write(f'{machine} namespaces="{NAMESPACE}" {kind} {key}\n')
        signers.flush()
        command = ["ssh-keygen", "-Y", "verify", "-f", signers.name, "-I", machine]
        command += ["-n", NAMESPACE, "-s", str(signature)]
        if subprocess.run(command, input=said, check=False).returncode != 0:
            raise Refused(f"{statement.name} is not signed by {machine}")
    record = replace(Record(**json.loads(said)), machine=machine)
    if (record.name, record.size, record.sha256) != (file.name, file.stat().st_size, digest(file)):
        raise Refused(f"{file.name} is not the file that {machine} built")
    keep(record)
    return record


def built_here(
    file: Path, repository: str, commit: str, version: str, checkout: Path | None = None
) -> Record:
    """The record of this very file, built from the commit that the version's tag names.

    The tag is read in `checkout`, or else in the tree the file was built in."""
    sha256 = digest(file)
    kept = records() / f"{sha256}.json"
    if not kept.is_file():
        raise Refused(f"{file.name} is not a file this computer built: there is no record of it")
    record = Record(**json.loads(kept.read_text(encoding="utf-8")))
    if (record.name, record.size, record.sha256) != (file.name, file.stat().st_size, sha256):
        raise Refused(f"{file.name} is not what its build record describes")
    if record.commit != commit:
        raise Refused(f"{file.name} was built from {record.commit}, not from {commit}")
    if record.machine and not record.origin:
        raise Refused(f"{file.name} was built on {record.machine} by a tool that is too old")
    if record.machine and checkout is None:
        raise Refused(
            f"{file.name} was built on {record.machine}: --checkout says where its tag is"
        )
    tree = checkout or Path(record.tree)
    tagged = git(tree, "rev-parse", f"refs/tags/v{version}^{{commit}}").strip()
    if tagged != commit:
        raise Refused(f"the tag v{version} names {tagged}, not {commit}")
    for origin in filter(None, (record.origin, origin_of(tree))):
        if not origin.endswith((f"/{repository}", f":{repository}")):
            raise Refused(f"{file.name} was built from {origin}, not from {repository}")
    return record
