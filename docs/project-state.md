# Project state

Current focus: S006.

| ID | Outcome | State | Evidence / gap | Goals |
| --- | --- | --- | --- | --- |
| S001 | Linux: an AppImage replaces itself, keeps path, mode and process number, and goes back when the new version does not work | partial | `tests/update_test.py` with a program that acts as its own AppImage; a real AppImage is not updated yet | G001, G002 |
| S002 | Windows: a program's folder is replaced and goes back when the new version does not work | partial | the same tests with the Windows build under Wine; not run on Windows itself | G001, G002 |
| S003 | macOS: an app replaces itself and goes back when the new version does not work | partial | `tests/update_test.py` on macOS 15 (`.github/workflows/macos.yml`), with links in the app; earlier on macOS 26.7.3 (arm64), also in /Applications and with the mark of a downloaded app; Benefactor's own app updated itself there (`tools.update_check macos` in that repo) | G001, G002 |
| S004 | Android: the APK goes to the system's installer; a Play build has none of it | partial | on an Android 17 phone Benefactor's test app replaced itself with the next version, its files unchanged; a refusal leaves the old one running with a way to try again; not from a public release yet | G001 |
| S005 | Only packages signed for this program, version and system are installed | verified | `tests/update_test.py`: wrong key, altered list, altered file, another port, older version, spare key | G003 |
| S006 | A port uses it: Benefactor | missing | | G004 |
| S007 | A program starts itself again without an update, with its first words and environment (`start_again`) | partial | `begun_afresh` in `tests/update_test.py` on Linux; not run on Windows and macOS yet; Android has no such start | G004 |

## Comparison baseline

Before this, a port could only say that a newer version exists; the player downloaded and unpacked it by hand.
