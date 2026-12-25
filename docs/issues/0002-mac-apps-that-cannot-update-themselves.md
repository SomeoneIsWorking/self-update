---
id: 0002
title: Mac apps that cannot update themselves
status: investigating
symptom: macOS refuses the new version's own signature; the new version does not start, nor the old one put back; a published app never looks for a new version
state_items: []
tags: [macos, signing]
created: 2026-12-25
updated: 2026-12-25
---

# Mac apps that cannot update themselves

Found by zelda3d-revamped's Mac update test (2026-12-25, a Mac), passed on by the coordinator.

1. A package with a symbolic link in its app is refused, because Lucent unpacks a link as a text file (Lucent issue 0008).
2. `open_app` hands the app's environment to `/usr/bin/open`, which garbles letters past ASCII. A variable the app set for
   itself, with its own path in it, then keeps the new version from starting, and the old one after it is put back.
3. zelda3d-revamped's published Mac packages were built with the updater switched off, and nothing refused them. The
   signing tool should refuse such a package on every platform where it can tell. The published Mac packages of the other
   projects need the same check, and players of an affected version have to download once by hand.
