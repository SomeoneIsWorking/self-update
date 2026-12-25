---
id: 0002
title: Mac apps that cannot update themselves
status: resolved
symptom: macOS refuses the new version's own signature; the new version does not start, nor the old one put back; a published app never looks for a new version
state_items: []
tags: [macos, signing]
created: 2026-12-25
updated: 2026-12-25
---

# Mac apps that cannot update themselves

Found by zelda3d-revamped's Mac update test (2026-12-25, a Mac), passed on by the coordinator.

1. A package with a symbolic link in its app was refused, because Lucent unpacked a link as a text file. Fixed in
   Lucent 5981606 (its issue 0008).
2. `install_macos.cpp:open_app` handed the program's present environment to `/usr/bin/open`, which takes each byte of a
   value for a letter. A variable the app had set for itself, with its own path in it, then kept the new version from
   starting, and the old one after it was put back. The first half concerned Linux and Windows as well. `startup()` now
   keeps the environment it was given and `finish()` restores it before the next version starts; on macOS values past
   ASCII go through `open` packed in one variable.
3. zelda3d-revamped's published Mac packages were built with the updater switched off, and nothing refused them.
   `Options::release_build` now leaves its words in the program, and `release_signing.py sign` refuses a package of any
   platform without them (`tools/updater_mark.py`).

Shown by `tests/update_test.py`, whose Mac app now holds links and whose program sets a variable for itself: it fails on
macOS before the fix and passes after it (`.github/workflows/macos.yml`), and passes on Linux and under Wine.

The fix works from the version that holds it: an update is unpacked and started by the version a player already has.

## The published Mac packages, looked at on 2026-12-25

| Project | With an updater | State |
| --- | --- | --- |
| zelda3d-revamped | v0.12.1, v0.13.0, v0.14.0 | switched off in all three: players download once by hand |
| lf2-port | v0.7.0, v0.7.1 | on |
| benefactor | v0.9.0, v0.10.1 | on |
| xmen2 | v0.5.12 to v0.5.23 (seven of the eleven looked at) | on |
| psxport's titles | none in a Mac package | Tekken 3's signed list has Linux and Windows only |
| sparks-of-hope-revamped | no Mac package | |

Older versions than these hold no updater at all. Only zelda3d-revamped's packages held a link.
