# Codemap

`updater` and `startup` call `install`, `release`, `signature`, `transport` and `record`; none of those calls back.
A port calls only `include/self_update/self_update.h`, or `include/self_update/transport.h` for a download of its own
(`self_update::transport`, which links nothing else of this project).

| Responsibility | Where |
| --- | --- |
| The interface: options, status, the calls in `main` | `include/self_update/self_update.h` |
| Check, once a day, download, size and hash, the worker thread | `src/updater.cpp` |
| The calls at a program's beginning and end | `src/startup.cpp`, `src/process_state.h` |
| The environment the program was started with, given to the next one | `keep_start`, `restore_environment` in `src/install.h` |
| How far an update came, and what a start does about it | `src/record.*` |
| The running copy, the working folder and its lock, probe, replace, watch, go back | `src/install.h`, `src/install_linux.cpp`, `src/install_macos.cpp`, `src/install_windows.cpp`, `src/install_android.cpp`; `src/install_posix.*` is what the first two share |
| GitHub's release JSON, notes as plain text | `src/release.*` |
| minisign signatures, the signed list, platform names | `src/signature.*` |
| One HTTPS GET | `include/self_update/transport.h`, `src/transport.cpp`, `src/transport_curl.cpp`, `src/transport_winhttp.cpp`, `src/transport_android.cpp` |
| The Android side: the system's installer, its HTTP client, the permission; calls into it | `android/`, `src/android_java.*` |
| Making keys, signing a release, build attestation | `tools/release_signing.py` |
| Waiting for GitHub's request limit before a check of a real update | `tools/github_limit.py` |
| A macOS ZIP keeps its signature when unpacked: only code in the code folders, codesign | `tools/mac_package.py` |
| A package of any platform was built with its updater switched on | `ReleaseBuild` in the interface leaves the words, `tools/updater_mark.py` looks for them |
| An AppImage exports no OpenSSL names that the system's libcurl would run into | `tools/linux_package.py` |
| A release on this computer to try updates with, test keys | `tools/local_release.py` |
| Whole updates against a local server | `tests/update_test.py`, `tests/app.cpp`, `tests/checkpoint.cpp` |
| Ed25519 and BLAKE2b (Monocypher 4.0.3, unchanged) | `third_party/monocypher` |
