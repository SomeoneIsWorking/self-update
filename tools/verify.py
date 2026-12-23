#!/usr/bin/env python3
"""self-update's verifier: format, Clang build, clang-tidy, unit tests, whole updates."""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAC = sys.platform == "darwin"
ELSEWHERE = (
    "android_java.cpp",
    "install_android.cpp",
    "transport_android.cpp",
    "install_windows.cpp",
    "transport_winhttp.cpp",
    "install_linux.cpp" if MAC else "install_macos.cpp",
)


def run(command: list[str]) -> None:
    print("verify:", " ".join(command), flush=True)
    subprocess.run(command, cwd=ROOT, check=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows", type=Path, help="a Windows build to update under Wine as well")
    options = parser.parse_args()
    files = [
        str(path.relative_to(ROOT))
        for folder in ("include/self_update", "src", "tests")
        for path in sorted((ROOT / folder).iterdir())
        if path.suffix in (".h", ".cpp")
    ]
    run(["clang-format", "--dry-run", "--Werror", *files])
    configure = [
        "cmake",
        "-S",
        ".",
        "-B",
        "build",
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
    ]
    run([*configure, "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"])
    run(["cmake", "--build", "build", "-j3"])
    here = [file for file in files if file.endswith(".cpp") and Path(file).name not in ELSEWHERE]
    run(["clang-tidy", "--quiet", "-p", "build", *here])
    run(["build/unit_tests"])
    run([sys.executable, "tests/signing_test.py"])
    run([sys.executable, "tests/update_test.py", "build"])
    if options.windows:
        run([sys.executable, "tests/update_test.py", str(options.windows.resolve())])
    print("verify: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
