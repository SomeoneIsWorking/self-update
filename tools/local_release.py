#!/usr/bin/env python3
"""A release on this computer, to update a program from before a real one exists.

    local_release.py key FOLDER working     # makes a test key and prints the public one
    local_release.py serve FOLDER --key working --repository OWNER/REPO --product NAME \\
        --version 1.2.3 --notes NOTES.md linux-x86_64=App.AppImage ...

`serve` prints the address to give the program as Options::api, then answers like GitHub until it is
ended. The keys are for tests alone; a real release is signed with release_signing.py.
"""

from __future__ import annotations

import argparse
import hashlib
import http.server
import json
import os
import subprocess
import sys
import threading
from pathlib import Path

MINISIGN = os.environ.get("MINISIGN") or "minisign"
LIST_NAME = "self-update.json"


class Server:
    """GitHub's addresses: the newest release from its API, and the files of a release."""

    def __init__(
        self, repository: str = "me/app", notes: str = "**New.**\n\n- One thing\n"
    ) -> None:
        self.repository = repository
        self.notes = notes
        self.version = "1.1.0"
        self.files: dict[str, bytes] = {}
        self.digests: dict[str, str] = {}
        self.sizes: dict[str, int] = {}
        self.status = 200
        self.broken = ""
        """The beginning of the names whose download breaks off."""
        self.asked = 0
        """How often the API was asked. `status` is what it answers; files do not go through it."""
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self) -> None:
                if self.path == f"/repos/{outer.repository}/releases/latest":
                    outer.asked += 1
                    self.answer(outer.status, outer.release().encode())
                    return
                name = self.path.rsplit("/", 1)[-1]
                content = outer.files.get(name)
                if content is None:
                    self.answer(404, b"")
                    return
                breaks = outer.broken != "" and name.startswith(outer.broken)
                self.answer(200, content, broken=breaks)

            def answer(self, status: int, content: bytes, broken: bool = False) -> None:
                self.send_response(status)
                self.send_header("Content-Length", str(len(content)))
                self.end_headers()
                self.wfile.write(content[: len(content) // 2] if broken else content)

            def log_message(self, *_: object) -> None:
                pass

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.address = f"http://127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def release(self) -> str:
        base = f"{self.address}/{self.repository}/releases/download/v{self.version}/"
        return json.dumps(
            {
                "tag_name": f"v{self.version}",
                "body": self.notes,
                "draft": False,
                "prerelease": False,
                "assets": [
                    {
                        "name": name,
                        "size": self.sizes.get(name, len(content)),
                        "digest": "sha256:"
                        + self.digests.get(name, hashlib.sha256(content).hexdigest()),
                        "browser_download_url": base + name,
                    }
                    for name, content in self.files.items()
                ],
            }
        )

    def publish(
        self,
        key: Key,
        product: str,
        version: str,
        packages: dict[str, tuple[str, bytes]],
        listed_version: str | None = None,
        apart: str = "",
    ) -> None:
        """A signed release of these packages, each a platform's file name and content.

        Packages with `apart` (a platform) join the release under that platform's own list.
        """
        listed = {
            "format": 1,
            "product": product,
            "version": listed_version or version,
            "packages": [
                {
                    "platform": platform,
                    "name": name,
                    "size": len(content),
                    "sha256": hashlib.sha256(content).hexdigest(),
                }
                for platform, (name, content) in packages.items()
            ],
        }
        text = json.dumps(listed).encode()
        self.version = version
        name = f"self-update.{apart}.json" if apart else LIST_NAME
        self.files = (self.files if apart else {}) | dict(packages.values())
        self.files |= {name: text, f"{name}.minisig": key.sign(text)}


class Key:
    """A key pair for tests, made when the folder has none of this name."""

    def __init__(self, folder: Path, name: str) -> None:
        self.folder = folder
        self.secret = folder / f"{name}.key"
        public = folder / f"{name}.pub"
        if not self.secret.exists():
            folder.mkdir(parents=True, exist_ok=True)
            command = [MINISIGN, "-G", "-E", "-W", "-p", str(public), "-s", str(self.secret)]
            subprocess.run(command, check=True, capture_output=True)
        self.public = public.read_text().splitlines()[1]

    def sign(self, content: bytes) -> bytes:
        file = self.folder / "to-sign"
        file.write_bytes(content)
        command = [MINISIGN, "-S", "-s", str(self.secret), "-x", f"{file}.minisig", "-m", str(file)]
        subprocess.run(command, check=True, capture_output=True, input=b"")
        return Path(f"{file}.minisig").read_bytes()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    steps = parser.add_subparsers(dest="step", required=True)
    making = steps.add_parser("key")
    making.add_argument("folder", type=Path)
    making.add_argument("name")
    serving = steps.add_parser("serve")
    serving.add_argument("folder", type=Path)
    serving.add_argument("packages", nargs="+", metavar="PLATFORM=FILE")
    for option in ("--key", "--repository", "--product", "--version"):
        serving.add_argument(option, required=True)
    serving.add_argument("--notes", type=Path, required=True)
    options = parser.parse_args()
    if options.step == "key":
        print(Key(options.folder, options.name).public)
        return 0
    packages = {}
    for package in options.packages:
        platform, _, name = package.partition("=")
        packages[platform] = (Path(name).name, Path(name).read_bytes())
    server = Server(options.repository, options.notes.read_text(encoding="utf-8"))
    key = Key(options.folder, options.key)
    server.publish(key, options.product, options.version, packages)
    print(server.address, flush=True)
    threading.Event().wait()
    return 0


if __name__ == "__main__":
    sys.exit(main())
