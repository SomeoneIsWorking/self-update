---
id: 1
title: One updater for the ports
status: in-progress
created: 2026-12-23
---

# One updater for the ports

Asked for on 2026-12-23: a port that finds a newer version can also install it, and every port
looks for one. One shared module does it, with Benefactor as its first user, then the other ports.

## What the player gets

- A quiet check at start on a thread of its own, at most once a day, with a setting to turn it off
  and a "Check now" row. A failed quiet check says nothing; "Check now" says why.
- "Version X is out" with its notes in short, and one action. It downloads with progress, checks,
  installs and restarts into the new version. Nothing happens without the player's press, and a
  port does not offer it while a level runs.
- Saves, settings and game files are never touched. The previous version stays until the new one
  has started once; a new version that does not start goes back by itself.

## The pieces

| Piece | What it owns |
| --- | --- |
| `startup()` | The first call in `main`. Finishes, undoes or supervises an update; otherwise returns at once |
| `Updater` | Check, download, verify, prepare; one `Status` value the port draws |
| `relaunch()` | The last call in `main`, once the port has saved and closed |
| `confirm_started()` | The port's first pictures are on the screen: the previous version may go |
| Release reader | GitHub's release JSON to version, notes and files |
| Signature | The signed list of packages, and the two keys it may be signed with |
| Transport | libcurl loaded at run time (Linux, macOS), WinHTTP (Windows) |
| Installation | Which kind of copy this is, whether it may be replaced, and how |

It is built on Lucent (log, JSON, SHA-256, ZIP, version compare, worker thread).

## Which copies are replaced

Only a build made as a release (`Options::release_build`) that nothing else manages:

| Copy | How it is recognised | What happens |
| --- | --- | --- |
| Started by RecompLauncher or Quiver | `RECOMPLAUNCHER=1`; both set it, and RecompLauncher's documentation asks for no updater then | no check |
| Installed by Quiver, started by hand | `.quiver-version` in the folder | the version is named, not installed |
| Flatpak, Snap, distribution package | `/.flatpak-info`, `SNAP`, a folder that cannot be written | the same |
| Linux without an AppImage | no `APPIMAGE`, or this program is not inside that image's mount | the same |
| macOS started in quarantine | a path under `AppTranslocation` | the same, and it says to move the app first |
| Developer build | `release_build` is false | no quiet check |

`APPIMAGE` alone is not enough: a game started from another AppImage inherits that one's value.

## An update, step by step

All work happens in a hidden folder beside the copy (`.<name>.update`), on the same disk, so the last
step is a rename. Everything is held under a lock, so two running copies cannot update at once.

1. **Check.** The newest release's version must be higher than this one. Drafts and pre-releases never count.
   The signed list is read first, from the release's download address: GitHub does not count that against
   the API's 60 requests an hour for one network (measured on 2026-12-24: 14 downloads, the count unchanged).
   A list with a right signature that names nothing newer ends the check. Otherwise the API is asked, for the
   notes, or because there is no such list. When it refuses, the newer version is told without its notes.
2. **Download** over HTTPS only, redirects included, the asset chosen by its exact name.
3. **Verify.** The signed list first, then size and SHA-256 against it; GitHub's own digest, which only the API
   gives, has to agree.
4. **Unpack** (Windows, macOS): no path outside the folder, and a link only when it stays inside (Lucent's ZIP reader).
   Versions from before 2026-12-25 unpack a link as a text file and then refuse the package.
5. **Probe.** The new program is started once with a request to name its version. One that does not
   start on this system, or is not the version the release says, is thrown away. Nothing has been
   replaced yet.
6. **Replace**, when the port has closed.
   - *Linux:* the running AppImage gets a second name (a hard link, or a copy where the disk has
     none), then the new file is renamed over the old name. The name always holds a whole program.
     Path, name and mode stay.
   - *Windows:* a running `.exe` cannot be replaced, so the new program, already unpacked, waits for
     the old one to end and moves each file over the old one, the `.exe` last. Copies of the old
     files are made before. Files the package does not hold are not touched.
   - *macOS:* the two `.app` folders are exchanged in one step (`renamex_np`, `RENAME_SWAP`).
7. **First start, watched.** The program that replaced the files starts the new version and waits.
   If it ends without `confirm_started()`, the previous version is put back and started, and the
   player is told. Either is started with the words and the environment the program was first given; what it set
   for itself is left out. macOS's `open` takes each byte of a value for a letter, so values past ASCII go through
   it packed in one variable (`plain_environment`), which `startup()` takes apart. On Linux the process keeps its number, so Steam and other launchers still see the game.
8. **Later starts.** Power may go at any point. `startup()` compares the running version with the
   folder's record: the old version cleans up, the new one counts its unconfirmed starts and goes
   back at the second.

## Known limits

- A Windows port with several program files has a moment, while they are moved, in which a power
  cut leaves files of both versions. The next start puts the old ones back, unless the mix cannot
  start at all. Benefactor is one file and has no such moment.
- A file an older package had and the new one lacks stays in a Windows folder.
- A file of the player's with the same name as one in a Windows package is replaced with it.
- A copy that was put back is not offered the same version by itself again; "Check now" offers it.

## Android and the web

The APK goes to the system's installer through a `PackageInstaller` session, after the signer, the
package name and a higher version code are checked; the system asks the player. Android itself
refuses another signer and keeps the data. The Java part and its permission are in a source folder
only the GitHub build adds, so a Google Play build does not contain them. A web build does nothing.

Android restarts the app itself and refuses an older version, so there is no going back there: the
previous version cannot return by itself.

## The signature

Decided on 2026-12-23: every release with an updater is signed, from the first one.

GitHub's digest comes from the same place as the file. It finds a damaged download, not a stolen
account. So a release also holds `self-update.json`, which names the product, the version and each
package's platform, exact name, size and SHA-256, and `self-update.json.minisig`, its signature in
minisign's format (Ed25519), checked with Monocypher. No list, no signature, a wrong one, or an
entry for another port, version or system: no update.

- One key set for all ports. A port carries two public keys, the working one and the spare, and takes
  a signature by either. When one is lost, a release signed with the other brings a new pair.
- The working private key is on the user's PC, the spare one on the user's Mac, both in
  `~/.config/port-signing`, readable by that user only. Neither is ever copied to another computer,
  a repository, a GitHub secret or a message. `tools/release_signing.py` makes and uses them.
- The order of a release: the workflow uploads to the draft; the packages are downloaded and tried;
  `release_signing.py sign` signs those same files; the draft is published.
- Before it signs, the tool asks GitHub's build attestation whether each file came out of the port's
  own release workflow, run on exactly the commit the local tag names.

### Packages built on the signing computer

Decided on 2026-12-24, for the ports whose Linux and Windows packages are built on the user's PC. The key
guards against a stolen GitHub account, and a file that is built and signed here never passed through
GitHub, so an attestation would add nothing. The signed list says for each package how it was vouched
for, `attested` or `built here`; the caller chooses, and one way never stands in for the other.

1. `release_signing.py build --tree REPOSITORY --output FILE -- COMMAND` runs the packaging command. It
   refuses when the file exists already, or when the tree, a submodule or a checkout git does not
   pin (where a link leads, or at an ignored place, as the PS1 ports' `external/psxport`) holds a change or an unknown file, before the build or
   after it. Then it keeps `~/.local/state/port-signing/builds/SHA256.json`: name, size, SHA-256, tree,
   commit, the linked checkouts with theirs, and the command.
2. The version is tagged on that commit. The tag may be made after the build.
3. `sign --built-here PLATFORM=FILE` signs a file only when a record has its SHA-256, size and name, the
   record's commit is the tag's, and the tree's origin is the repository. A downloaded file has no record.
4. Upload to the draft, `self-update.json` and its signature with the packages.
5. `compare` refuses when GitHub's size or digest of a signed file differs, or its tag names another commit.
   Then the draft is published.

The record lies on the same computer as the key. It finds mistakes: a dirty tree, an old file, a
hosted one. It does not protect against someone who controls this computer.

### A package that joins a public release

`sign --apart` writes `self-update.PLATFORM.json`, a list for that package alone. A copy reads its own
platform's list when there is one, else `self-update.json`. That first list is never replaced, so there
is no moment in which the others see a wrong one. The new list and signature are uploaded first and the
package last: until then that platform's copies are told that the version has no package for them.
`compare` runs again at the end.

What this protects against, and what not:

| Case | Result |
| --- | --- |
| A stolen GitHub login or token replaces a package or publishes a release | refused by every copy: no signature |
| A package on the draft is exchanged before it is signed | refused by the tool: no attestation for it |
| A release is built from another commit than the tag here | refused by the tool |
| A file from GitHub is passed off as built here, or built from changed sources | refused by the tool: no record, or none is made |
| A signed package is offered as another port, or an old one as new | refused: product, version and platform are signed |
| A build step or a pinned dependency is bad inside the right workflow and commit | not found: it is attested and signed |
| The PC with the key is taken over | not protected |

`sign` also refuses a package that is honest but would not work: one whose updater is switched off, a macOS ZIP that loses its signature when
unpacked, and an AppImage that exports OpenSSL's names. The second refuses Zelda3D: Revamped 0.11.1
(`libazahar_core.so`, 828 names) and takes 0.12.1, whose library gives them a version of their own.

## Tests

`tests/signing_test.py`: both ways to vouch for a package, and each reason to refuse one, with real
repositories and a stand-in for `gh`.

`tests/update_test.py`: a local release server serves made-up releases, signed with keys of the test's
own, to a small program that uses the module: a good update, a broken download, a wrong hash, a
wrong size, a wrong key, the spare key, an altered list, another port's list, an older version, a disk
without room, a new version that does not start or ends early, no write access, and a kill after each step
followed by a normal start. On Linux with real AppImages, on Windows under Wine, on macOS by the
hand-started workflow `macos.yml`. Plain HTTP is accepted only for this computer's own address, for these tests.

## Order

1. Linux and Windows.
2. Benefactor's release with them.
3. macOS, Android.
4. The other ports, one by one.
