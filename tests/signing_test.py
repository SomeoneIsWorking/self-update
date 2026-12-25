"""How packages are vouched for before they are signed, with a real key and real repositories.

GitHub is a small `gh` on PATH that knows the digests it is told: the attested ones and the
release's. Needs `minisign`, as signing does.
"""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

TOOL = Path(__file__).resolve().parents[1] / "tools/release_signing.py"
GH = """#!{python}
import hashlib, json, pathlib, sys
told = json.loads(pathlib.Path({told!r}).read_text())
if sys.argv[1] == "attestation":
    digest = hashlib.sha256(pathlib.Path(sys.argv[3]).read_bytes()).hexdigest()
    sys.exit(digest not in told["attested"])
if sys.argv[1] == "api":
    print(told["tag"])
else:
    print(json.dumps({{"assets": told["assets"]}}))
"""


MARK = b"self-update: a release package"
PROGRAM = b"\xcf\xfa\xed\xfe program " + MARK
MAC_APP = {
    "App.app/Contents/Info.plist": b"<plist/>",
    "App.app/Contents/MacOS/App": PROGRAM,
    "App.app/Contents/MacOS/Helper.app/Contents/Info.plist": b"<plist/>",
    "App.app/Contents/Frameworks/libown.1.dylib": b"\xca\xfe\xba\xbe library",
    "App.app/Contents/Frameworks/Own.framework/Resources/Info.plist": b"<plist/>",
    "App.app/Contents/Resources/readme.txt": b"read me",
}


def mac_package(file: Path, added: dict[str, bytes]) -> None:
    with zipfile.ZipFile(file, "w") as archive:
        for name, content in (MAC_APP | added).items():
            archive.writestr(name, content)
        link = zipfile.ZipInfo("App.app/Contents/Frameworks/libown.dylib")
        link.external_attr = 0o120755 << 16
        archive.writestr(link, "libown.1.dylib")


def windows_package(file: Path, program: bytes = b"MZ " + MARK) -> str:
    """The script that makes a Windows package with this program."""
    made = (
        f"zipfile.ZipFile({str(file)!r}, 'w').writestr('App.exe', {program + file.name.encode()!r})"
    )
    return f"import zipfile; {made}"


def appimage(file: Path, source: str, *options: str) -> None:
    """An AppImage whose one library is built from this C source."""
    folder = file.with_suffix(".files")
    (folder / "usr/lib").mkdir(parents=True)
    (folder / "AppRun").write_text("#!/bin/sh\n")
    code = file.with_suffix(".c")
    code.write_text(source)
    library = str(folder / "usr/lib/libown.so")
    subprocess.run(["cc", "-shared", "-fPIC", *options, "-o", library, str(code)], check=True)
    files = file.with_suffix(".squashfs")
    subprocess.run(["mksquashfs", str(folder), str(files), "-quiet", "-no-progress"], check=True)
    # The least a runtime can be: a 64-bit ELF header, with no sections behind it.
    head = b"\x7fELF\x02\x01\x01".ljust(0x28, b"\0") + (64).to_bytes(8, "little")
    file.write_bytes(head.ljust(64, b"\0") + files.read_bytes())


SSH = """#!{python}
import os, subprocess, sys
host, command = sys.argv[-2:]
home = {far!r}
if host != "builder":
    sys.exit(255)
sys.exit(subprocess.run(command, shell=True, cwd=home, env=dict(os.environ, HOME=home)).returncode)
"""


class Bench:
    def __init__(self, folder: Path) -> None:
        self.folder = folder
        self.failures = 0
        self.told: dict = {"attested": [], "assets": [], "tag": ""}
        (folder / "bin").mkdir()
        program = folder / "bin/gh"
        program.write_text(GH.format(python=sys.executable, told=str(folder / "told")))
        program.chmod(0o755)
        program = folder / "bin/ssh"
        program.write_text(SSH.format(python=sys.executable, far=str(folder / "far")))
        program.chmod(0o755)
        self.environment = dict(
            os.environ,
            HOME=str(folder),
            XDG_STATE_HOME=str(folder / "state"),
            PATH=f"{folder / 'bin'}:{os.environ['PATH']}",
            GIT_CONFIG_GLOBAL=str(folder / "gitconfig"),
            GIT_CONFIG_NOSYSTEM="1",
        )
        (folder / "gitconfig").write_text(
            '[user]\nname = Test\nemail = test@example.invalid\n[protocol "file"]\nallow = always\n'
        )
        self.engine = self.repository("engine")
        self.module = self.repository("module")
        self.tree = self.repository("app")
        self.git(self.tree, "submodule", "add", "-q", str(self.module), "module")
        (self.tree / ".gitignore").write_text("/out/\n/engine\n/plain\n")
        (self.tree / "engine").symlink_to(self.engine)
        self.plain = self.repository("app/plain")
        self.commit = self.save(self.tree)
        self.out = self.tree / "out"
        self.out.mkdir()
        self.expect("a key is made", self.tool("make-key", "working"), "")

    def git(self, tree: Path, *arguments: str) -> str:
        command = ["git", "-C", str(tree), *arguments]
        return subprocess.run(
            command, env=self.environment, check=True, capture_output=True, text=True
        ).stdout.strip()

    def save(self, tree: Path) -> str:
        self.git(tree, "add", "-A")
        self.git(tree, "commit", "-q", "--allow-empty", "-m", "work")
        return self.git(tree, "rev-parse", "HEAD")

    def repository(self, name: str) -> Path:
        tree = self.folder / name
        tree.mkdir()
        self.git(tree, "init", "-q")
        self.git(tree, "remote", "add", "origin", f"https://github.com/me/{name}.git")
        (tree / "source").write_text(name)
        self.save(tree)
        return tree

    def tool(self, *arguments: str) -> tuple[int, str]:
        self.told["tag"] = self.told["tag"] or self.commit
        (self.folder / "told").write_text(json.dumps(self.told))
        command = [sys.executable, str(TOOL), *arguments]
        done = subprocess.run(
            command, env=self.environment, capture_output=True, text=True, check=False
        )
        return done.returncode, done.stdout + done.stderr

    def build(self, name: str, script: str | None = None) -> tuple[int, str]:
        output = str(self.out / name)
        script = script or windows_package(self.out / name)
        built = ["--output", output, "--", sys.executable, "-c", script]
        return self.tool("build", "--tree", str(self.tree), *built)

    def sign(self, *packages: str, commit: str = "", version: str = "1.0.0") -> tuple[int, str]:
        about = ["--repository", "me/app", "--product", "App", "--version", version]
        about += ["--commit", commit or self.commit, "--workflow", "release.yml"]
        return self.tool("sign", str(self.out), *about, *packages)

    def listed(self, name: str = "self-update.json") -> dict[str, str]:
        packages = json.loads((self.out / name).read_text())["packages"]
        return {package["name"]: package["vouched"] for package in packages}

    def upload(self) -> None:
        """GitHub holds what lies in the folder now."""
        self.told["assets"] = [
            {
                "name": file.name,
                "size": file.stat().st_size,
                "digest": "sha256:" + hashlib.sha256(file.read_bytes()).hexdigest(),
            }
            for file in self.out.iterdir()
        ]

    def compare(self) -> tuple[int, str]:
        return self.tool("compare", str(self.out), "--repository", "me/app", "--version", "1.0.0")

    def expect(self, name: str, answer: tuple[int, str], refusal: str, also: bool = True) -> None:
        """Refused with these words, or done when there are none."""
        status, said = answer
        holds = also and (status == 0 if not refusal else status != 0 and refusal in said)
        print(f"{'ok  ' if holds else 'FAIL'} {name}")
        if not holds:
            self.failures += 1
            print(f"     exit {status}: {said}")


def builds(bench: Bench) -> None:
    (bench.tree / "source").write_text("changed")
    bench.expect("a changed file", bench.build("A"), "is not clean")
    bench.git(bench.tree, "checkout", "-q", "source")
    (bench.tree / "new").write_text("new")
    bench.expect("a file git does not know", bench.build("A"), "is not clean")
    (bench.tree / "new").unlink()
    (bench.tree / "module/source").write_text("changed")
    bench.expect("a changed submodule", bench.build("A"), "is not clean")
    bench.git(bench.tree / "module", "checkout", "-q", "source")
    (bench.engine / "source").write_text("changed")
    bench.expect("a changed checkout behind a link", bench.build("A"), "engine is not clean")
    bench.git(bench.engine, "checkout", "-q", "source")
    (bench.plain / "source").write_text("changed")
    bench.expect("a changed checkout at an ignored place", bench.build("A"), "plain is not clean")
    bench.git(bench.plain, "checkout", "-q", "source")
    dirty = f"open({str(bench.tree / 'source')!r}, 'a').write('x')"
    bench.expect("a build that changes its sources", bench.build("A", dirty), "is not clean")
    bench.git(bench.tree, "checkout", "-q", "source")
    bench.expect("a build that fails", bench.build("A", "raise SystemExit(3)"), "failed")
    bench.expect("a build that makes nothing", bench.build("A", "pass"), "did not make")
    (bench.out / "A").write_text("from elsewhere")
    bench.expect("an output that was there before", bench.build("A"), "is there already")
    (bench.out / "A").unlink()
    answer = bench.build("App-windows.zip")
    others = [bench.git(tree, "rev-parse", "HEAD") for tree in (bench.engine, bench.plain)]
    bench.expect("a clean build", answer, "", all(commit in answer[1] for commit in others))


def signs(bench: Bench) -> None:
    local = ["--built-here", "windows-x86_64=App-windows.zip"]
    bench.expect("no tag", bench.sign(*local), "refs/tags/v1.0.0")
    bench.git(bench.tree, "tag", "v1.0.0")
    answer = bench.sign(*local)
    bench.expect(
        "a file built here", answer, "", bench.listed() == {"App-windows.zip": "built here"}
    )

    whole_path = f"windows-x86_64={(bench.out / 'App-windows.zip').resolve()}"
    bench.expect("a file given by its path", bench.sign("--built-here", whole_path), "name alone")

    hosted = bench.out / "App-macos.zip"
    mac_package(hosted, {})
    mac = "macos-arm64=App-macos.zip"
    bench.expect("a hosted file called local", bench.sign("--built-here", mac), "no record of it")
    bench.expect("a hosted file without attestation", bench.sign(mac), "is not what release.yml")
    bench.expect("a local file called hosted", bench.sign(local[1]), "is not what release.yml")
    bench.told["attested"] = [hashlib.sha256(hosted.read_bytes()).hexdigest()]
    answer = bench.sign(mac, *local)
    both = {"App-macos.zip": "attested", "App-windows.zip": "built here"}
    bench.expect("a mixed release", answer, "", bench.listed() == both)

    whole = hosted.read_bytes()
    for name, added in (
        ("a text file beside a Mac program", {"App.app/Contents/MacOS/notes.txt": b"text"}),
        ("a text file among a Mac app's libraries", {"App.app/Contents/Frameworks/a": b"text"}),
        (
            "a text file in a Mac app's inner app",
            {"App.app/Contents/MacOS/H.app/Contents/MacOS/a": b""},
        ),
    ):
        mac_package(hosted, added)
        bench.told["attested"].append(hashlib.sha256(hosted.read_bytes()).hexdigest())
        bench.expect(name, bench.sign(mac), f"among its code: {next(iter(added))}")
    for name, program in (
        ("a Mac app whose updater is switched off", PROGRAM.replace(MARK, b"a developer build")),
        ("a Mac app with the words in no program", b"text " + MARK),
    ):
        with zipfile.ZipFile(hosted, "w") as archive:
            archive.writestr("App.app/Contents/MacOS/App", PROGRAM[:4] + b" program")
            place = "MacOS/Other" if program.startswith(PROGRAM[:4]) else "Resources/text"
            archive.writestr(f"App.app/Contents/{place}", program)
        bench.told["attested"].append(hashlib.sha256(hosted.read_bytes()).hexdigest())
        bench.expect(name, bench.sign(mac), "cannot update itself")
    hosted.write_bytes(b"no archive")
    bench.told["attested"].append(hashlib.sha256(hosted.read_bytes()).hexdigest())
    bench.expect("a Mac package that is no ZIP", bench.sign(mac), "is no macOS package")
    hosted.write_bytes(whole)

    file = bench.out / "App-windows.zip"
    built = file.read_bytes()
    file.write_bytes(built + b"x")
    bench.expect("a file changed after its build", bench.sign(*local), "no record of it")
    file.write_text("downloaded")
    bench.expect("a downloaded file of the same name", bench.sign(*local), "no record of it")
    file.write_bytes(built)
    copy = bench.out / "Other.zip"
    copy.write_bytes(built)
    renamed = bench.sign("--built-here", "windows-x86_64=Other.zip")
    bench.expect("a built file under another name", renamed, "not what its build record describes")
    copy.unlink()

    off = windows_package(bench.out / "Off.zip", b"MZ a developer build")
    bench.expect("a build with its updater off", bench.build("Off.zip", off), "")
    said = bench.sign("--built-here", "windows-x86_64=Off.zip")
    bench.expect("a Windows package whose updater is switched off", said, "cannot update itself")
    (bench.out / "Off.zip").unlink()

    later = bench.save(bench.tree)
    bench.expect("another commit", bench.sign(*local, commit=later), "was built from")
    bench.git(bench.tree, "tag", "v1.1.0")
    bench.expect("another version's tag", bench.sign(*local, version="1.1.0"), "the tag v1.1.0")


def fetches(bench: Bench) -> None:
    """The other computer is a home folder of its own, behind a program named ssh."""
    far = bench.folder / "far"
    kept = far / ".local/state/port-signing/builds"
    kept.mkdir(parents=True)
    made = far / "made/Far app.zip"
    made.parent.mkdir()
    here = bench.folder / "state"
    bench.environment["XDG_STATE_HOME"] = str(far / ".local/state")
    script = windows_package(made)
    output = ["--output", str(made), "--", sys.executable, "-c", script]
    commit = bench.git(bench.tree, "rev-parse", "HEAD")
    bench.expect("a build elsewhere", bench.tool("build", "--tree", str(bench.tree), *output), "")
    bench.environment["XDG_STATE_HOME"] = str(here)

    fetch = ("fetch", "builder", "made/Far app.zip", str(bench.out))
    package = ("--built-here", "windows-x86_64=Far app.zip")
    file = bench.out / made.name
    file.write_bytes(made.read_bytes())
    said = bench.sign(*package, commit=commit, version="1.1.0")
    bench.expect("a copy without its record", said, "no record of it")
    bench.expect("a file that is here already", bench.tool(*fetch), "is there already")
    file.unlink()
    bench.expect(
        "a computer that is away", bench.tool("fetch", "gone", *fetch[2:]), "gone does not"
    )
    bench.expect("a file fetched with its record", bench.tool(*fetch), "")
    said = bench.sign(*package, commit=commit, version="1.1.0")
    bench.expect("a fetched file without a checkout", said, "--checkout says where")
    checkout = ("--checkout", str(bench.tree))
    said = bench.sign(*package, *checkout, commit=commit, version="1.1.0")
    named = "was built on builder" in said[1] and "builder" not in (
        bench.out / "self-update.json"
    ).read_text(encoding="utf-8")
    bench.expect("a fetched file, its computer said here alone", said, "", named)
    said = bench.sign(*package, *checkout, commit=commit)
    bench.expect("a fetched file under another version", said, "the tag v1.0.0")
    other = ("--checkout", str(bench.engine))
    bench.git(bench.engine, "fetch", "-q", str(bench.tree), "tag", "v1.1.0")
    said = bench.sign(*package, *other, commit=commit, version="1.1.0")
    bench.expect("a tag of another repository", said, "was built from https://github.com/me/engine")
    file.unlink()
    made.write_text("exchanged")
    bench.expect("a file changed on that computer", bench.tool(*fetch), "builder does not answer")


def receives(bench: Bench) -> None:
    """A Mac that sends its package: its records and its SSH key are not on this computer."""
    commit = bench.git(bench.tree, "rev-parse", "HEAD")
    here = bench.environment["XDG_STATE_HOME"]
    for name in ("mac", "stranger"):
        key = ["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(bench.folder / name)]
        subprocess.run(key, check=True)
    file = bench.out / "Sent-macos.zip"
    source = bench.folder / "sent.zip"
    mac_package(source, {})
    bench.environment["XDG_STATE_HOME"] = str(bench.folder / "mac-state")
    script = f"import shutil; shutil.copyfile({str(source)!r}, {str(file)!r})"
    bench.expect("a build on the Mac", bench.build(file.name, script), "")
    word = ("state", str(file), "--ssh-key", str(bench.folder / "mac"))
    bench.expect("the Mac's word on it", bench.tool(*word), "")
    mac_package(source, {"App.app/Contents/Resources/more": b""})
    unknown = bench.tool("state", str(source), *word[2:])
    bench.expect("its word on a file it did not build", unknown, "no record of it")
    bench.environment["XDG_STATE_HOME"] = here

    take = ("receive", "mac", str(file))
    bench.expect("a computer nobody named", bench.tool(*take), "holds the public SSH key of mac")
    keys = bench.folder / ".config/port-signing"
    (keys / "mac.builder").write_bytes((bench.folder / "stranger.pub").read_bytes())
    bench.expect("another key than the Mac's", bench.tool(*take), "is not signed by mac")
    (keys / "mac.builder").write_bytes((bench.folder / "mac.pub").read_bytes())
    statement = file.with_name(file.name + ".built.json")
    said = statement.read_bytes()
    statement.write_bytes(said.replace(commit.encode(), b"0" * 40))
    bench.expect("a statement changed on its way", bench.tool(*take), "is not signed by mac")
    statement.write_bytes(said)
    elsewhere = ["ssh-keygen", "-q", "-Y", "sign", "-n", "file", "-f", str(bench.folder / "mac")]
    signature = statement.with_name(statement.name + ".sig")
    good = signature.read_bytes()
    signature.unlink()
    subprocess.run([*elsewhere, str(statement)], check=True, capture_output=True)
    bench.expect("its signature for something else", bench.tool(*take), "is not signed by mac")
    signature.write_bytes(good)
    built = file.read_bytes()
    file.write_bytes(built + b"x")
    bench.expect("a package changed on its way", bench.tool(*take), "is not the file that mac")
    file.write_bytes(built)
    package = ("--built-here", f"macos-arm64={file.name}", "--checkout", str(bench.tree))
    early = bench.sign(*package, commit=commit, version="1.1.0")
    bench.expect("a package not received yet", early, "no record of it")
    bench.expect("the Mac's package", bench.tool(*take), "")
    answer = bench.sign(*package, commit=commit, version="1.1.0")
    bench.expect("the Mac's package signed", answer, "", "was built on mac" in answer[1])
    for each in (file, statement, signature):
        each.unlink()


def compares(bench: Bench) -> None:
    file = bench.out / "App-windows.zip"
    hosted = bench.out / "App-macos.zip"
    content = hosted.read_bytes()
    hosted.unlink()
    bench.expect("Linux alone", bench.sign("--built-here", "windows-x86_64=App-windows.zip"), "")
    bench.upload()
    bench.expect("the uploaded files", bench.compare(), "")
    first = (bench.out / "self-update.json").read_bytes()
    hosted.write_bytes(content)
    answer = bench.sign("--apart", "macos-arm64=App-macos.zip")
    same = (bench.out / "self-update.json").read_bytes() == first
    own = same and bench.listed("self-update.macos-arm64.json") == {"App-macos.zip": "attested"}
    bench.expect("a Mac file that comes later", answer, "", own)
    bench.expect("before it is uploaded", bench.compare(), "is not the file that was signed")
    bench.upload()
    bench.expect("after it is uploaded", bench.compare(), "")
    bench.told["tag"] = "0" * 40
    bench.expect("a tag moved on GitHub", bench.compare(), "on GitHub names")
    bench.told["tag"] = bench.commit
    built = file.read_bytes()
    file.write_bytes(built + b"x")
    bench.upload()
    file.write_bytes(built)
    bench.expect("a file exchanged on GitHub", bench.compare(), "App-windows.zip on GitHub is not")


def linux_packages(bench: Bench) -> None:
    package = bench.out / "App.AppImage"
    words = f'const char *mark = "{MARK.decode()}";\n'
    makes = words + "int SSL_new(void) { return 1; }"
    own = bench.folder / "own.map"
    own.write_text("OWN_1 { global: SSL_new; };\n")
    for name, source, options, refusal in (
        ("uses OpenSSL", words + "int SSL_new(void); int f(void) { return SSL_new(); }", (), ""),
        ("has its updater switched off", "int f(void) { return 1; }", (), "cannot update itself"),
        ("exports OpenSSL's names", makes, (), "usr/lib/libown.so exports 1 of OpenSSL's names"),
        ("hides them", makes, ("-fvisibility=hidden",), ""),
        ("gives them its own version", makes, (f"-Wl,--version-script={own}",), ""),
    ):
        made = bench.folder / name.replace(" ", "-").replace("'", "")
        made.mkdir()
        appimage(made / "App.AppImage", source, *options)
        package.write_bytes((made / "App.AppImage").read_bytes())
        bench.told["attested"].append(hashlib.sha256(package.read_bytes()).hexdigest())
        answer = bench.sign("linux-x86_64=App.AppImage")
        bench.expect(f"an AppImage whose library {name}", answer, refusal)
    package.write_bytes(b"no program")
    bench.told["attested"].append(hashlib.sha256(package.read_bytes()).hexdigest())
    answer = bench.sign("linux-x86_64=App.AppImage")
    bench.expect("a Linux package that is no AppImage", answer, "is no AppImage")
    left = [file.name for file in bench.out.iterdir() if file.name.startswith(".")]
    bench.expect("nothing unpacked stays behind", (0, str(left)), "", not left)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="self-update-signing-") as folder:
        bench = Bench(Path(folder).resolve())
        builds(bench)
        signs(bench)
        fetches(bench)
        receives(bench)
        compares(bench)
        if sys.platform == "linux":
            linux_packages(bench)
    print("all passed" if bench.failures == 0 else f"{bench.failures} failed")
    return bench.failures != 0


if __name__ == "__main__":
    sys.exit(main())
