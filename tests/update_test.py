"""Whole updates against a local release server, with real minisign signatures.

    python3 tests/update_test.py build            # Linux, or on a Mac macOS
    python3 tests/update_test.py build-windows    # the Windows programs, under Wine

Needs `minisign` (on PATH, or named by MINISIGN).
"""

from __future__ import annotations

import argparse
import hashlib
import os
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import traceback
import zipfile
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from local_release import Key, Server

QUIET = 6
"""Looks in a row that find no process: one that hands over to the next leaves a gap."""
CUTS = ("probed", "kept", "closed", "replaced", "watching")
"""Where a process of an update can be ended; `moved one` exists on Windows only."""
MAC = sys.platform == "darwin"
TEXT = "Spiel ü = é"
"""A variable the program was started with."""
GIVEN = f"{{{TEXT}}} {{}} [--level] [a b]"
"""How the first version was started, and the next one has to be: nothing the first set for itself."""
INNER = Path("Contents/MacOS/app")
"""Where a macOS app holds its program."""


def make_app(program: Path, app: Path) -> None:
    """An .app around this program, sealed as a build seals it."""
    (app / INNER).parent.mkdir(parents=True)
    shutil.copy2(program, app / INNER)
    about = {"CFBundleExecutable": INNER.name, "CFBundleIdentifier": "me.app.selfupdate"}
    about |= {"CFBundlePackageType": "APPL", "LSUIElement": True}
    (app / "Contents/Info.plist").write_bytes(plistlib.dumps(about))
    # Links as an app has them: a library's second name, and one that leads through another.
    library = app / "Contents/Frameworks/libown.1.dylib"
    library.parent.mkdir()
    shutil.copy2(program, library)
    subprocess.run(["codesign", "--force", "--sign", "-", str(library)], check=True)
    library.with_name("libown.dylib").symlink_to(library.name)
    text = app / "Contents/Resources/data/1/text.txt"
    text.parent.mkdir(parents=True)
    text.write_text("text")
    (app / "Contents/Resources/data/current").symlink_to("1")
    (app / "Contents/Resources/text.txt").symlink_to("data/current/text.txt")
    subprocess.run(["codesign", "--force", "--sign", "-", str(app)], check=True)


class Bench:
    def __init__(self, build: Path, folder: Path, windows: bool) -> None:
        self.build = build
        self.windows = windows
        self.folder = folder
        self.keys = folder / "keys"
        self.working = Key(self.keys, "working")
        self.spare = Key(self.keys, "spare")
        self.stranger = Key(self.keys, "stranger")
        self.server = Server()
        self.asset, self.platform = "App.AppImage", "linux-x86_64"
        if windows:
            self.asset, self.platform = "App-windows.zip", "windows-x86_64"
        elif MAC:
            self.asset, self.platform = "App-macos.zip", "macos-arm64"
        self.failures: list[str] = []
        self.said: list[str] = []
        self.number = 0

    # One test's files -------------------------------------------------------------------------

    def fresh(self) -> None:
        self.number += 1
        self.here = self.folder / f"test{self.number}"
        self.install = self.here / "Spiele ż"
        self.install.mkdir(parents=True)
        for name in ("state", "mounts"):
            (self.here / name).mkdir()
        self.log = self.here / "log"
        if self.windows:
            self.program = self.install / "My App.exe"
            (self.install / "data.txt").write_text("old data")
            (self.install / "save.txt").write_text("the player's")
        elif MAC:
            app = self.install / "My App.app"
            shutil.copytree(self.built("app_old").parents[2], app, symlinks=True)
            self.program = app / INNER
        else:
            self.program = self.install / "My App.AppImage"
        if not MAC:
            shutil.copyfile(self.built("app_old"), self.program)
            self.program.chmod(0o750)
        self.server.status, self.server.broken = 200, ""
        self.server.digests, self.server.sizes = {}, {}
        self.publish("app_new")

    def built(self, name: str) -> Path:
        if MAC:
            app = self.folder / f"{name}.app"
            if not app.exists():
                make_app(self.build / name, app)
            return app / INNER
        return self.build / (f"{name}.exe" if self.windows else name)

    def publish(self, app: str, version: str = "1.1.0", **changes: object) -> None:
        """A signed release with this program. `changes` are what an attacker or a fault alters."""
        content = self.built(app).read_bytes()
        if self.windows:
            package = self.here / "package.zip"
            with zipfile.ZipFile(package, "w", zipfile.ZIP_DEFLATED) as archive:
                archive.writestr("data.txt", "new data")
                archive.writestr("sub/more.txt", "new file")
                archive.writestr("app.exe", content)
            content = package.read_bytes()
        elif MAC:
            package = self.here / "package.zip"
            app = self.built(app).parents[2]
            with zipfile.ZipFile(package, "w", zipfile.ZIP_DEFLATED) as archive:
                for file in sorted(app.rglob("*")):
                    name = Path("App.app") / file.relative_to(app)
                    if file.is_symlink():
                        link = zipfile.ZipInfo(str(name))
                        link.external_attr = (stat.S_IFLNK | 0o755) << 16
                        archive.writestr(link, str(file.readlink()))
                    elif file.is_file():
                        archive.write(file, name)
            content = package.read_bytes()
        key = changes.get("key", self.working)
        assert isinstance(key, Key)
        self.server.publish(
            key,
            str(changes.get("product", "App")),
            version,
            {self.platform: (self.asset, content)},
            str(changes.get("listed_version", version)),
            str(changes.get("apart", "")),
        )

    def run(self, do: str = "update", wait: float = 40, **words: str) -> list[str]:
        """Starts the program and gives the log's lines once every process of it has ended."""
        self.log.write_text("")
        environment = dict(os.environ)
        for name in ("APPIMAGE", "APPDIR", "RECOMPLAUNCHER", "SNAP"):
            environment.pop(name, None)
        environment |= {
            "APP_LOG": self.path(self.log),
            "APP_MOUNTS": str(self.here / "mounts"),
            "APP_STATE": self.path(self.here / "state"),
            "APP_API": self.server.address,
            "APP_ASSET": self.asset,
            "APP_KEY": self.working.public,
            "APP_SPARE": self.spare.public,
            "APP_DO": do,
            "APP_TEXT": TEXT,
            **words,
        }
        command = [str(self.program), "--level", "a b"]
        if self.windows:
            command.insert(0, "wine")
        with (self.here / "output").open("ab") as output:
            self.process = subprocess.Popen(command, env=environment, stdout=output, stderr=output)
            try:
                self.code = self.process.wait(timeout=wait)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.code = self.process.wait()
        # On Windows and macOS the new version is no child of the one that was started.
        deadline = time.monotonic() + wait
        quiet = 0 if self.windows or MAC else QUIET
        while quiet < QUIET and time.monotonic() < deadline:
            quiet = 0 if self.running() else quiet + 1
            time.sleep(0.1)
        code = "cp1252" if self.windows else "utf-8"
        return self.log.read_text(encoding=code, errors="replace").splitlines()

    def path(self, path: Path) -> str:
        return "Z:" + str(path).replace("/", "\\") if self.windows else str(path)

    def running(self) -> bool:
        if MAC:
            command = ["ps", "-axo", "command="]
            return str(self.here) in subprocess.check_output(command, text=True)
        marker = str(self.here).encode()
        for process in Path("/proc").glob("[0-9]*"):
            try:
                ours = marker in (process / "environ").read_bytes()
                server = b"wineserver" in (process / "cmdline").read_bytes()
                if ours and not server and process.name != str(os.getpid()):
                    return True
            except OSError:
                continue
        return False

    # What is looked at ------------------------------------------------------------------------

    def expect(self, name: str, holds: bool, lines: list[str]) -> None:
        self.said.append(f"{'ok  ' if holds else 'FAIL'} {name}")
        if not holds:
            self.failures.append(name)
            self.said += ["     " + line for line in [*lines, f"exit code {self.code}"]]
            self.said.append((self.here / "output").read_text(errors="replace")[-1500:])

    def holds(self, app: str) -> bool:
        """The installed files are all of this version, and the player's own are untouched."""
        same = self.program.read_bytes() == self.built(app).read_bytes()
        if self.windows:
            new = app != "app_old"
            same = same and (self.install / "data.txt").read_text() == (
                "new data" if new else "old data"
            )
            same = same and (self.install / "sub/more.txt").exists() == new
            same = same and (self.install / "save.txt").read_text() == "the player's"
        elif MAC:
            check = ["codesign", "--verify", "--strict", str(self.program.parents[2])]
            same = same and subprocess.run(check, check=False).returncode == 0
        else:
            same = same and self.program.stat().st_mode & 0o777 == 0o750
        return same

    def clean(self) -> bool:
        return not any(name.name.startswith(".") for name in self.install.iterdir())


def has(lines: list[str], *wanted: str) -> bool:
    """These lines in this order; a wanted line is the beginning of a real one."""
    rest = iter(lines)
    return all(any(line.startswith(want) for line in rest) for want in wanted)


def good_updates(bench: Bench) -> None:
    bench.fresh()
    lines = bench.run()
    works = has(
        lines,
        f"1.0.0 started {GIVEN}",
        "1.0.0 available 1.1.0",
        "1.0.0 ready",
        f"1.1.0 started {GIVEN}",
        "1.1.0 works",
        "1.1.0 current",
    )
    bench.expect("a good update", works and bench.holds("app_new"), lines)
    if not bench.windows and not MAC:
        first = lines[0].split(" pid ")[1].split()[1]
        parent = next(line for line in lines if line.startswith("1.1.0 started"))
        kept = parent.split(" pid ")[1].split()[0] == first
        bench.expect("the process number stays", kept, lines)
    lines = bench.run("nothing")
    bench.expect("the next start is plain", len(lines) == 2 and bench.clean(), lines)

    bench.fresh()
    bench.publish("app_new", key=bench.spare)
    lines = bench.run()
    bench.expect("signed with the spare key", bench.holds("app_new"), lines)


def begun_afresh(bench: Bench) -> None:
    bench.fresh()
    lines = bench.run("nothing", APP_AGAIN=bench.path(bench.here / "again"))
    started = f"1.0.0 started {GIVEN}"
    works = has(lines, started, "1.0.0 works", started, "1.0.0 works") and len(lines) == 4
    bench.expect("the same version again", works and bench.clean(), lines)


def joined_later(bench: Bench) -> None:
    """A package that joins a public release brings a list of its own; the first one stays."""

    def others_only() -> None:
        bench.fresh()
        bench.server.publish(bench.working, "App", "1.1.0", {"other-x": ("Other.zip", b"other")})

    others_only()
    lines = bench.run()
    held = has(lines, "1.0.0 failed: version 1.1.0 has no package for this system")
    bench.expect("a release this system's package has not joined yet", held, lines)
    others_only()
    before = bench.server.files["self-update.json"]
    bench.publish("app_new", apart=bench.platform)
    lines = bench.run()
    kept = bench.server.files["self-update.json"] == before
    bench.expect("a package that joined later", kept and bench.holds("app_new"), lines)
    others_only()
    bench.publish("app_new", apart=bench.platform, key=bench.stranger)
    lines = bench.run()
    held = has(lines, "1.0.0 failed: the release is not signed with this project's key")
    bench.expect("one that joined with a stranger's key", held and bench.holds("app_old"), lines)


def refused(bench: Bench) -> None:
    def case(name: str, why: str, **words: str) -> None:
        lines = bench.run(**words)
        # Nothing replaced, nothing left behind, and the reason said.
        held = has(lines, f"1.0.0 failed: {why}") and bench.holds("app_old") and bench.clean()
        bench.expect(name, held and not has(lines, "1.0.0 ready"), lines)

    server = bench.server
    bench.fresh()
    server.broken = "App"
    case("a download that breaks off", "the download ")
    bench.fresh()
    good = server.files[bench.asset]
    server.files[bench.asset] = good[:-1] + bytes([good[-1] ^ 1])
    server.digests[bench.asset] = hashlib.sha256(good).hexdigest()
    case("an altered file GitHub calls right", "the download is damaged")
    bench.fresh()
    server.files[bench.asset] = good + b"more"
    case("an altered file with its own digest", "the package on GitHub is not the one")
    bench.fresh()
    server.digests[bench.asset] = "0" * 64
    case("a digest that is not the signed one", "the package on GitHub is not the one")
    bench.fresh()
    good = server.files[bench.asset]
    server.files[bench.asset] = good + b"more"
    server.sizes[bench.asset] = len(good)
    server.digests[bench.asset] = hashlib.sha256(good).hexdigest()
    case("a download longer than signed", "the download ")
    bench.fresh()
    bench.publish("app_new", key=bench.stranger)
    case("a stranger's key", "the release is not signed with this project's key")
    bench.fresh()
    text = server.files["self-update.json"]
    server.files["self-update.json"] = text.replace(b'"format": 1', b'"format":  1')
    case("an altered list", "the release's signature is wrong")
    bench.fresh()
    del server.files["self-update.json.minisig"]
    case("no signature", "version 1.1.0 is not signed")
    bench.fresh()
    bench.publish("app_new", product="Other")
    case("another port's signed list", "the release's signed list is for another program")
    bench.fresh()
    bench.publish("app_new", listed_version="1.0.5")
    case("an older signed list", "the release's signed list is for another version")
    bench.fresh()
    bench.publish("app_liar")
    case("a program that is another version", "the package holds version 1.2.0")
    bench.fresh()
    bench.publish("app_mute")
    case("a program that does not start", "the new version does not start here")
    bench.fresh()
    server.status = 403
    case("GitHub's hourly limit", "GitHub's hourly limit")
    bench.fresh()
    del server.files[bench.asset]
    case("no package for this system", "version 1.1.0 has no package for this system")


def left_alone(bench: Bench) -> None:
    bench.fresh()
    bench.publish("app_new", version="0.9.0")
    lines = bench.run()
    bench.expect("an older release", has(lines, "1.0.0 current") and bench.holds("app_old"), lines)
    bench.fresh()
    lines = bench.run(APP_DEVELOPER="1")
    said = has(lines, "1.0.0 available 1.1.0: this is a developer build")
    bench.expect("a developer build", said and bench.holds("app_old"), lines)
    asked = bench.server.asked
    lines = bench.run("quiet", RECOMPLAUNCHER="1")
    bench.expect("started by a launcher", bench.server.asked == asked, lines)
    lines = bench.run(RECOMPLAUNCHER="1")
    said = has(lines, "1.0.0 available 1.1.0: the launcher brings new versions")
    bench.expect("asked under a launcher", said and bench.holds("app_old"), lines)
    (bench.install / ".quiver-version").write_text("1.0.0")
    lines = bench.run()
    said = has(lines, "1.0.0 available 1.1.0: Quiver brings new versions")
    bench.expect("a copy Quiver installed", said and bench.holds("app_old"), lines)

    bench.fresh()
    bench.install.chmod(0o550)
    lines = bench.run()
    bench.install.chmod(0o750)
    said = has(lines, "1.0.0 available 1.1.0: its folder cannot be written")
    bench.expect("a folder that cannot be written", said and bench.holds("app_old"), lines)

    bench.fresh()
    asked = bench.server.asked
    lines = bench.run("quiet") + bench.run("quiet")
    once = lines.count("1.0.0 available 1.1.0") == 2 and bench.server.asked == asked + 1
    bench.expect("one question a day", once, lines)
    bench.fresh()
    bench.server.status, bench.server.files = 500, {}
    lines = bench.run("quiet")
    bench.expect("a quiet check says no error", has(lines, "1.0.0 quiet"), lines)


def without_the_api(bench: Bench) -> None:
    """The signed list alone answers whether something newer is out."""
    server = bench.server
    bench.fresh()
    bench.publish("app_old", version="1.0.0")
    server.asked, server.status = 0, 403
    lines = bench.run()
    held = has(lines, "1.0.0 current") and server.asked == 0
    bench.expect("nothing newer costs no API request", held, lines)
    bench.fresh()
    server.status = 403
    lines = bench.run("quiet")
    bench.expect("a newer one is told at the API's limit", "1.0.0 available 1.1.0" in lines, lines)
    server.status, server.asked = 200, 0
    lines = bench.run("quiet")
    held = "1.0.0 available 1.1.0" in lines and server.asked == 1
    bench.expect("   and asked for again at the next start", held, lines)
    for name, changes in (
        ("a list by a stranger", {"key": bench.stranger}),
        ("another port's list", {"product": "Other"}),
    ):
        bench.fresh()
        bench.publish("app_new", listed_version="1.0.0", **changes)
        lines = bench.run("quiet")
        bench.expect(f"{name} does not say 'current'", "1.0.0 available 1.1.0" in lines, lines)


def going_back(bench: Bench) -> None:
    bench.fresh()
    bench.publish("app_ends")
    lines = bench.run()
    back = has(lines, "1.1.0 started", f"1.0.0 started {GIVEN}", "1.0.0 returned from 1.1.0")
    bench.expect("a version that ends at once goes back", back and bench.holds("app_old"), lines)
    lines = bench.run("quiet")
    bench.expect("and is not offered by itself", has(lines, "1.0.0 quiet") and bench.clean(), lines)


def cut_off(bench: Bench) -> None:
    for cut in (*CUTS, *(("moved one",) if bench.windows else ())):
        bench.fresh()
        first = bench.run(SELF_UPDATE_DIE_AT=cut)
        second = bench.run("nothing")
        third = bench.run("nothing")
        whole = bench.holds("app_old") or bench.holds("app_new")
        started = has(third, "1.0.0 works") or has(third, "1.1.0 works")
        lines = first + ["--"] + second + ["--"] + third
        bench.expect(f"cut off at '{cut}'", whole and started and bench.clean(), lines)
        # And the update still works afterwards.
        lines = bench.run()
        bench.expect("   then updated", bench.holds("app_new"), lines)

    # Power goes in the new version's first start: its watcher is gone as well.
    bench.fresh()
    first = bench.run(SELF_UPDATE_DIE_AT="watching")
    second = bench.run("nothing", APP_DIE_BEFORE_CONFIRM="1.1.0")
    third = bench.run("nothing", APP_DIE_BEFORE_CONFIRM="1.1.0")
    lines = first + ["--"] + second + ["--"] + third
    back = has(third, "1.0.0 started") and bench.holds("app_old")
    bench.expect("two starts without a sign go back", back, lines)


def no_room(bench: Bench) -> None:
    """A disk that is nearly full: a small one of its own, in a namespace this test may make."""
    bench.fresh()
    size = bench.program.stat().st_size + 2 * 1024 * 1024
    script = f'mount -t tmpfs -o size={size} none "$1" && cp -p "$2" "$1/" && shift 2 && exec "$@"'
    copy = bench.here / "copy"
    shutil.copy2(bench.program, copy)
    disk = bench.install
    environment = dict(os.environ) | {
        "APP_LOG": str(bench.log),
        "APP_MOUNTS": str(bench.here / "mounts"),
        "APP_STATE": str(bench.here / "state"),
        "APP_API": bench.server.address,
        "APP_ASSET": bench.asset,
        "APP_KEY": bench.working.public,
        "APP_DO": "update",
    }
    command = ["unshare", "-rm", "sh", "-c", script, "sh", str(disk), str(copy), str(disk / "copy")]
    bench.log.write_text("")
    bench.code = subprocess.run(command, env=environment, check=False).returncode
    lines = bench.log.read_text().splitlines()
    bench.expect("a disk without room", has(lines, "1.0.0 failed: there is not enough room"), lines)


def in_its_folder(part: Callable[[Bench], None], build: Path, folder: Path, windows: bool) -> int:
    """How many expectations of this part failed; its lines are printed together."""
    folder.mkdir()
    bench = Bench(build, folder, windows)
    try:
        part(bench)
    except Exception:  # noqa: BLE001 - the other parts still have their say
        traceback.print_exc()
        bench.failures.append(part.__name__)
    print("\n".join([f"{part.__name__}:", *bench.said]), flush=True)
    return len(bench.failures)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("--only", action="append", metavar="PART", help="again for each time given")
    options = parser.parse_args()
    build = options.build.resolve()
    windows = (build / "app_old.exe").is_file()
    started = time.monotonic()
    # Beside the build, so on a real disk and gone with it.
    with tempfile.TemporaryDirectory(prefix="update-test-", dir=build) as name:
        folder = Path(name)
        if windows:
            home = folder / "home"
            home.mkdir()
            # A new Wine installation links to the folders in HOME; it gets its own.
            os.environ |= {"WINEPREFIX": str(folder / "wine"), "HOME": str(home)}
            os.environ |= {"WINEDEBUG": "-all", "LANG": "en_US.UTF-8"}
            os.environ |= {"WINEDLLOVERRIDES": "winemenubuilder.exe=d;mscoree=d;mshtml=d"}
            for display in ("DISPLAY", "WAYLAND_DISPLAY"):
                os.environ.pop(display, None)
            subprocess.run(["wine", "wineboot", "--init"], check=True, capture_output=True)
        parts = [good_updates, begun_afresh, joined_later, refused, left_alone, without_the_api]
        parts += [going_back, cut_off]
        if not windows and not MAC:
            parts.append(no_room)
        if options.only:
            parts = [part for name in options.only for part in parts if part.__name__ == name]
        try:
            with ThreadPoolExecutor(max_workers=3) as pool:
                started_parts = [
                    pool.submit(in_its_folder, part, build, folder / f"{number}", windows)
                    for number, part in enumerate(parts)
                ]
                failed = sum(part.result() for part in started_parts)
        finally:
            if windows:
                for step in ("-k", "-w"):
                    subprocess.run(["wineserver", step], check=False)
    print(f"{failed} failed" if failed else "all passed", f"in {time.monotonic() - started:.0f} s")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
