#!/usr/bin/env python3
"""Wait until GitHub answers this network again, before a check of a real update.

    github_limit.py

GitHub's API takes 60 requests an hour from one network that gives no account, and every program
and agent on it draws on them. An updater asks that way, so without this a check of the public
release can fail though nothing is wrong. Asking for the limit is not counted.
"""

from __future__ import annotations

import json
import sys
import time
import urllib.request
from collections.abc import Callable

ADDRESS = "https://api.github.com/rate_limit"
ENOUGH = 10
"""Requests left for one check: the program asks a few times, and others ask meanwhile."""


def asked() -> dict[str, int]:
    with urllib.request.urlopen(ADDRESS, timeout=30) as answer:
        return json.load(answer)["resources"]["core"]


def wait_for_github(
    limit: Callable[[], dict[str, int]] = asked, sleep: Callable[[float], None] = time.sleep
) -> None:
    while (left := limit())["remaining"] < ENOUGH:
        seconds = max(5, int(left["reset"] - time.time()) + 5)
        print(f"github limit: this network is answered again in {seconds} s", flush=True)
        sleep(seconds)


def main() -> int:
    if len(sys.argv) != 1:
        raise SystemExit(__doc__)
    wait_for_github()
    return 0


if __name__ == "__main__":
    sys.exit(main())
