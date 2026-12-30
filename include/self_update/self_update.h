// self_update.h — a program that finds a newer release of itself on GitHub and installs it.
//
//   int main(int argc, char **argv) {
//     if (const auto code = self_update::startup(argc, argv, version)) {
//       return *code;
//     }
//     self_update::Updater updater{options};
//     updater.check_quietly();
//     ... each frame: draw updater.status(); the player's press calls updater.update();
//     ... at Step::Ready: updater.restart_when_closed(), then close as usual;
//     ... once the first pictures are on the screen: self_update::confirm_started();
//     return self_update::finish(code);
//   }
//
// Nothing here draws, asks, restarts or replaces anything without the program's call.
// docs/plans/0001 says how an update is done and what happens when it is cut off.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace self_update {

// Whether a program is one of the project's release packages. Its words stay in the program, where
// tools/updater_mark.py finds them before a package is signed.
class ReleaseBuild {
public:
  constexpr ReleaseBuild() = default;
  // Assigned from true and false.
  constexpr ReleaseBuild(bool yes) // NOLINT(google-explicit-constructor)
      : yes_{yes}, words_{yes ? "self-update: a release package, which may replace itself"
                              : "self-update: a developer build, which is never replaced"} {
  }
  constexpr explicit operator bool() const {
    return yes_;
  }
  [[nodiscard]] constexpr const char *words() const {
    return words_;
  }

private:
  bool yes_ = false;
  const char *words_ = "self-update: a developer build, which is never replaced";
};

struct Options {
  // The name signed lists give this program, which no other port may use.
  std::string product;
  // "Owner/repository" on GitHub.
  std::string repository;
  // This build's version, MAJOR.MINOR.PATCH.
  std::string version;
  // The exact name of this platform's package in a release: an AppImage, a .zip on Windows and
  // macOS, an APK.
  std::string asset;
  // The public keys, as minisign prints them, of which one must have signed a release: the working
  // key and the spare.
  std::vector<std::string> keys;
  // The program's file name inside a .zip package (on macOS the one in Contents/MacOS).
  std::string program;
  // An existing folder of the player's data, where the day of the last check is kept.
  std::filesystem::path state_dir;
  // This build is one of the project's release packages. Any other build never checks by itself
  // and is never replaced.
  ReleaseBuild release_build;
  // Where releases are read from. Plain http is taken for this computer's own address only.
  std::string api = "https://api.github.com";
};

enum class Step : std::uint8_t {
  Idle, // no answer yet, or the quiet check could not get one
  Checking,
  Current,     // this is the newest version
  Available,   // `newest` is out
  Downloading, // `fraction` of it has arrived
  Preparing,   // checked, unpacked and started once
  Ready,       // replaces this version once the program closes
  Failed,      // `error` says why; `newest` is set when a version was found before
};

struct Status {
  Step step = Step::Idle;
  std::string newest; // "1.2.3"
  std::string notes;  // the release's notes as short plain text, lines ending in '\n'
  double fraction = 0.0;
  std::string error;
  // Whether update() can install `newest` over this copy, and why not otherwise.
  bool installable = false;
  std::string not_installable;
  // The version that did not start and was replaced by this one again; empty otherwise.
  std::string returned_from;
};

#ifdef __ANDROID__
// Before startup(), with the JNIEnv of this thread and the app's Activity. False when the app was
// built without android/java.
bool attach_android(void *jni_env, void *activity);
#endif

// The first call in main, before anything is opened or written. Finishes or undoes an update that
// was cut off, and answers the parts of one that run as a process of their own. A value is the exit
// code to return at once; nothing means the program goes on.
std::optional<int> startup(int argc, char **argv, std::string_view version);

// The program shows its first pictures: this version works, and the one before it is removed. Cheap
// to call again.
void confirm_started();

// The last call in main, after everything is saved and closed. Replaces this version and starts the
// new one when Updater::restart_when_closed() was called; otherwise returns `code`.
int finish(int code);

// Instead of finish(), for a program that has to begin afresh: starts this same version again, with
// the words and the environment it was started with. Returns `code` when that failed and, outside
// Linux, when the new process is up; Android has no such start.
int start_again(int code);

// Whether a launcher that brings new versions itself started this program (RecompLauncher, Quiver).
bool started_by_launcher();

// One per program. Every call returns at once; the work is done on a thread of its own.
class Updater {
public:
  explicit Updater(Options options);
  ~Updater();
  Updater(const Updater &) = delete;
  Updater &operator=(const Updater &) = delete;
  Updater(Updater &&) = delete;
  Updater &operator=(Updater &&) = delete;

  // At most one question to GitHub a day; an answer from earlier today is used again. A failure is
  // only logged. Nothing for a developer build or one a launcher started.
  void check_quietly();
  // Asks GitHub now, and says when that fails.
  void check_now();
  // Downloads and prepares `newest`, up to Step::Ready.
  void update();
  // At Step::Ready: finish() replaces this version and starts the new one. On Android the system
  // asks the player at once and closes the app itself; a no comes back as Step::Failed.
  void restart_when_closed();

  [[nodiscard]] Status status() const;

private:
  struct Shared;
  std::shared_ptr<Shared> shared_;
};

} // namespace self_update
