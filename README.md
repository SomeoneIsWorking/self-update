# self-update

Lets a native program find a newer release of itself on GitHub, install it and start it, when the
player asks for it. For games and other single programs shipped as an AppImage (Linux) or a ZIP
(Windows, macOS). On Android the APK goes to the system's installer.

- A check on a thread of its own, at most once a day by itself.
- Every release is signed with a key that is not on GitHub (minisign's format). Without a right
  signature nothing is installed.
- The new version is started once before anything is replaced, and its first real start is watched.
  One that does not work is replaced by the old one again.
- An update can be cut off at any point; the next start puts things right.
- Nothing is drawn or asked: the program shows the status in its own menu.
- Copies that a launcher, Flatpak or Snap looks after are left alone.

How it works, step by step, and what it does not protect against:
[docs/plans/0001](docs/plans/0001-one-updater-for-the-ports.md).

## Use

CMake target `self_update::self_update` (C++20). It uses your `lucent::lucent` (and
`lucent::zip` on Windows and macOS) when they exist, else the [Lucent](https://github.com/SomeoneIsWorking/lucent)
checkout at `LUCENT_ROOT`. [`include/self_update/self_update.h`](include/self_update/self_update.h) is the whole
interface and begins with an example.

On Linux the system's libcurl is loaded when a check runs, so the program starts without it. A port that ships its
own `libssl.so.3` beside the module can stop a newer system's libcurl from loading; link OpenSSL statically instead.
Where the C++ library has no `std::format` (Ubuntu 22.04's), build Lucent with `LUCENT_FORMAT_BACKEND=fmt`.

That libcurl also brings the system's OpenSSL. When a program or library of the port exports OpenSSL's or LibreSSL's
names (a static copy inside it), the system's libraries call into that copy and the program crashes at the first
secure request, with "free(): invalid pointer" for example. Tests over plain http do not show it; a check that asks the
real GitHub does. Hide those symbols, or give the library's symbols a version of their own with a linker version script.
`sign` refuses an AppImage that exports them without a version, and `tools/linux_package.py FILE` looks at one before.

A check reads the signed list at `github.com/OWNER/REPO/releases/latest/download/` first. GitHub does not count that
against the 60 API requests an hour that all players behind one address share. The API is asked only when the list names
a newer version, for its notes, and again for the update itself.

## Signing a release

`tools/release_signing.py` makes a key (`make-key`) and signs the packages of a release (`sign`). The caller says for
each package how it is vouched for:

- `PLATFORM=FILE`: GitHub attests that the port's workflow built it (`actions/attest-build-provenance`).
- `--built-here PLATFORM=FILE`: `build` ran the packaging command on this computer and recorded the file.
  `fetch COMPUTER FILE FOLDER` brings one that `build` made on another of your computers, with its record, over ssh.
  A computer that cannot be reached from here (a Mac that only connects out) runs `state` on its file, which signs the
  record with its SSH key, and sends both; `receive` takes them when the one public key kept here for it fits.

In a macOS app only programs and libraries belong in `Contents/MacOS` and `Contents/Frameworks`. The signature of
anything else there is lost when the ZIP is unpacked, and the update then fails, so `sign` refuses such a package. The
build on a Mac runs `tools/mac_package.py ZIP` on the finished ZIP: it also unpacks it with plain `unzip` and has
`codesign` verify the app.

A package built with `Options::release_build` left false never updates itself, and nobody notices. The option leaves its
words in the program, and `sign` refuses a package of any platform without them. `tools/updater_mark.py FILE` looks at
one before.

Versions with a self-update from before 2026-12-25 cannot install a macOS ZIP that holds a symbolic link. Keep links out
of the app while players may still have one.

After the upload and before publishing, `compare` checks that GitHub holds the signed files.
[The plan](docs/plans/0001-one-updater-for-the-ports.md) has the steps for both, and for a package that comes later.

## Trying an update before a release

`tools/local_release.py` signs packages with a test key and serves them like GitHub. A port's own check builds two
versions with that key in `Options::keys`, starts the old one with `Options::api` set to the printed address, and
presses its update.

A check against the public release first runs `tools/github_limit.py`. It waits when this network has used up the
60 requests an hour that GitHub's API gives without an account.

## Tests

`python3 tools/verify.py` checks format, builds, runs clang-tidy, the unit tests, and whole updates against a
local release server, cut off at every step. With `--windows DIR` it also does the updates with a Windows
build, under Wine. It needs `minisign`. The workflow `macOS`, started by hand, does the updates on a Mac.

Built with AI assistance (Claude and other LLMs).
