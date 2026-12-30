// install.h — the copy of the program that runs, and how it is replaced on this platform.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace self_update {

// This running copy.
struct Copy {
  // The file a player starts: the AppImage, or the .exe.
  std::filesystem::path program;
  // The hidden folder beside it in which an update is made ready.
  std::filesystem::path work;
  // Why this copy cannot be replaced; empty when it can.
  std::string fixed;
};

// Looks at the process and the disk, not at whether this is a release build.
Copy this_copy();

// The words a process of ours is told its part with.
inline constexpr const char *kRole = "SELF_UPDATE_ROLE";
inline constexpr const char *kRoleProbe = "probe";
inline constexpr const char *kRoleWatch = "watch";     // Linux: starts the new version and waits
inline constexpr const char *kRoleReplace = "replace"; // Windows: moves the files, then watches
inline constexpr const char *kAnswer = "SELF_UPDATE_ANSWER";
inline constexpr const char *kProgram = "SELF_UPDATE_PROGRAM";
inline constexpr const char *kReturned = "SELF_UPDATE_RETURNED";

// Held by whoever works in the folder; released with the object or the process.
class Lock {
public:
  // Nothing when another process holds it or the folder is not there.
  static std::optional<Lock> take(const std::filesystem::path &work);
  ~Lock();
  Lock(Lock &&other) noexcept;
  Lock &operator=(Lock &&other) noexcept;
  Lock(const Lock &) = delete;
  Lock &operator=(const Lock &) = delete;

private:
  explicit Lock(std::intptr_t handle) : handle_{handle} {
  }
  [[maybe_unused]] std::intptr_t handle_;
};

// An empty working folder, whatever an earlier update left in it removed. Why not, else empty.
std::string make_work(const std::filesystem::path &work);
void remove_work(const std::filesystem::path &work);

struct Package {
  std::filesystem::path file; // inside the working folder, checked
  std::string from;
  std::string to;
  std::string program; // its name inside a .zip
};

// Everything that can fail before this version closes: unpacks, starts the new program once to
// name its version, keeps the old files. Replaces nothing. Why not, else empty.
std::string prepare(const Copy &copy, const Package &package);

// Replaces the files and starts the new version; the lock is let go first. Returns only when that
// failed (or, on Windows, when this process has to end), with the exit code.
int replace_and_start(const Copy &copy, Lock lock, int code);

#ifdef __ANDROID__
// Gives the prepared package to the system, which asks the player. Why not, else empty.
std::string hand_over(const Copy &copy);
// Why the system did not install it, told once; empty until it says so.
std::string handed_back();
#endif

// Starts this version once more; on Linux it returns only when that failed.
void start_same();

// The parts of an update that are a process of their own.
std::optional<int> play_role(std::string_view role, std::string_view version);

// Carries out next_step() for this start.
std::optional<int> settle(const Copy &copy, std::string_view version);

// How this process was started: its words and its environment, kept for the next one. After
// startup() took its own variables out, and before the program sets any.
void keep_start(int argc, char **argv);
// The environment is again what it was then. A variable the program set for itself can name its
// own path, which is another version's, or gone, for the next one.
void restore_environment();

// Where the tests cut an update off: the process named by SELF_UPDATE_DIE_AT ends here at once.
#ifdef SELF_UPDATE_CHECKPOINTS
void checkpoint(std::string_view name);
#else
inline void checkpoint(std::string_view /*name*/) {
}
#endif

std::string environment(const char *name);
void set_environment(const char *name, const std::string &value); // empty: removed

} // namespace self_update
