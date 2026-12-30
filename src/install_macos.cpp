// macOS: an .app exchanged with the new one in one step.
//
// The old app, now inside the working folder, stays as the watcher: it waits for the old process to
// end, opens the new version the way Finder does and waits for it.
#include "install.h"
#include "install_posix.h"
#include "record.h"

#include "lucent/log.h"
#include "lucent/text.h"
#include "lucent/zip.h"

#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <thread>
#include <utility>

extern char **environ;

namespace self_update {
namespace {

namespace fs = std::filesystem;
using lucent::text::utf8;

constexpr const char *kNew = "new";
constexpr const char *kAnswerFile = "answer";
constexpr const char *kParent = "SELF_UPDATE_PARENT";
constexpr const char *kQuarantine = "com.apple.quarantine";
constexpr std::chrono::seconds kCloseTime{60};
constexpr std::chrono::milliseconds kPoll{50};

fs::path executable() {
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  if (_NSGetExecutablePath(path.data(), &size) != 0) {
    return {};
  }
  std::error_code ec;
  const fs::path real = fs::canonical(path.c_str(), ec);
  return ec ? fs::path{} : real;
}

// X.app for X.app/Contents/MacOS/program; empty for a program that lies in no app.
fs::path app_of(const fs::path &program) {
  const fs::path folder = program.parent_path();
  const fs::path app = folder.parent_path().parent_path();
  const bool inside = folder.filename() == "MacOS" &&
                      folder.parent_path().filename() == "Contents" && app.extension() == ".app";
  return inside ? app : fs::path{};
}

Copy copy_of(const fs::path &app) {
  return {.program = app,
          .work = app.parent_path() / ("." + app.filename().string() + ".update"),
          .fixed = {}};
}

// Both names always exist, so an update that is cut off leaves one whole app or the other.
std::string exchange(const fs::path &one, const fs::path &other) {
  return renamex_np(one.c_str(), other.c_str(), RENAME_SWAP) == 0 ? std::string{}
                                                                  : std::strerror(errno);
}

// Some disks (exFAT, network ones) cannot exchange two names.
std::string try_exchange(const fs::path &work) {
  const fs::path one = work / "one";
  const fs::path other = work / "other";
  std::error_code ec;
  fs::create_directory(one, ec);
  fs::create_directory(other, ec);
  std::string refused = exchange(one, other);
  fs::remove(one, ec);
  fs::remove(other, ec);
  return refused.empty() ? refused : "this disk cannot exchange two apps: " + refused;
}

std::vector<char *> pointers(std::vector<std::string> &words) {
  std::vector<char *> list;
  list.reserve(words.size() + 1);
  for (std::string &word : words) {
    list.push_back(word.data());
  }
  list.push_back(nullptr);
  return list;
}

// Starts `words`; nothing of this process stays open in it.
std::optional<pid_t> start(std::vector<std::string> words, bool own_session, char *const *env) {
  const std::vector<char *> argv = pointers(words);
  posix_spawnattr_t attributes = nullptr;
  posix_spawnattr_init(&attributes);
  const int flags = POSIX_SPAWN_CLOEXEC_DEFAULT | (own_session ? POSIX_SPAWN_SETSID : 0);
  posix_spawnattr_setflags(&attributes, static_cast<short>(flags));
  posix_spawn_file_actions_t files = nullptr;
  posix_spawn_file_actions_init(&files);
  for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
    if (fcntl(fd, F_GETFD) >= 0) {
      posix_spawn_file_actions_addinherit_np(&files, fd);
    }
  }
  pid_t child = 0;
  const int refused = posix_spawn(&child, argv[0], &files, &attributes, argv.data(), env);
  posix_spawn_file_actions_destroy(&files);
  posix_spawnattr_destroy(&attributes);
  if (refused != 0) {
    lucent::error("update", "cannot start {}: {}", words.front(), std::strerror(refused));
    return std::nullopt;
  }
  return child;
}

bool ended_well(pid_t child) {
  int status = 0;
  while (waitpid(child, &status, 0) < 0) {
    if (errno != EINTR) {
      return false;
    }
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == EXIT_SUCCESS;
}

// As Finder opens it, so that the Dock and the system's permissions know it as this app, with the
// words this process was started with.
std::optional<pid_t> open_app(const fs::path &app, bool until_it_ends) {
  std::vector<std::string> words{"/usr/bin/open", "-n"};
  if (until_it_ends) {
    words.emplace_back("-W");
  }
  words.push_back(app.string());
  const std::vector<std::string> &given = arguments();
  if (given.size() > 1) {
    words.emplace_back("--args");
    words.insert(words.end(), given.begin() + 1, given.end());
  }
  std::vector<std::string> entries = plain_environment();
  return start(std::move(words), false, pointers(entries).data());
}

// Where the version that is not in place lies.
fs::path other_app(const Copy &copy, const Record &record) {
  return copy.work / kNew / app_of(record.program);
}

// Puts the previous version back and starts it.
int go_back(const Copy &copy, const Record &record) {
  if (const std::string refused = exchange(other_app(copy, record), copy.program);
      !refused.empty()) {
    lucent::error("update", "cannot put {} back: {}", record.from, refused);
    return EXIT_FAILURE;
  }
  lucent::warn("update", "{} did not start; {} is back", record.to, record.from);
  remove_record(copy.work);
  remove_work(copy.work);
  set_environment(kReturned, record.to);
  const std::optional<pid_t> opened = open_app(copy.program, false);
  return opened && ended_well(*opened) ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Whether a program inside this app runs. `open` can lose sight of one that it started.
bool runs(const fs::path &app) {
  constexpr std::size_t kSpare = 64; // processes that start between the two calls
  const int count = proc_listallpids(nullptr, 0);
  if (count <= 0) {
    return false;
  }
  std::vector<pid_t> all(static_cast<std::size_t>(count) + kSpare);
  const int listed = proc_listallpids(all.data(), static_cast<int>(all.size() * sizeof(pid_t)));
  all.resize(static_cast<std::size_t>(std::max(listed, 0)));
  const std::string inside = (app / "").string();
  return std::ranges::any_of(all, [&inside](pid_t process) {
    std::array<char, PROC_PIDPATHINFO_MAXSIZE> path{};
    return proc_pidpath(process, path.data(), path.size()) > 0 &&
           std::string_view{path.data()}.starts_with(inside);
  });
}

int watch(const Copy &copy) {
  const auto parent = static_cast<pid_t>(std::strtol(environment(kParent).c_str(), nullptr, 10));
  set_environment(kParent, {});
  std::optional<Lock> lock = Lock::take(copy.work);
  const std::optional<Record> record = read_record(copy.work);
  if (!record) {
    return EXIT_FAILURE;
  }
  // The old version still closes its window and its files.
  const auto deadline = std::chrono::steady_clock::now() + kCloseTime;
  while (getppid() == parent && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  checkpoint("watching");
  if (const std::optional<pid_t> game = open_app(copy.program, true)) {
    ended_well(*game);
  }
  while (read_record(copy.work) && runs(copy.program)) {
    std::this_thread::sleep_for(kPoll);
  }
  if (!read_record(copy.work)) {
    return EXIT_SUCCESS;
  }
  lock.reset();
  return go_back(copy, *record);
}

// The modes a .zip does not carry, no quarantine mark, and all of it on the disk.
std::string finish_files(const std::vector<fs::path> &files, const fs::path &programs) {
  for (const fs::path &file : files) {
    std::error_code ec;
    if (file.parent_path() == programs) {
      fs::permissions(file, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                      fs::perm_options::add, ec);
    }
    if (ec) {
      return "cannot prepare the new version: " + ec.message();
    }
    // Written by this program, checked against the project's signature: nothing for Gatekeeper to
    // ask the player again.
    removexattr(file.c_str(), kQuarantine, XATTR_NOFOLLOW);
    if (std::string refused = flush(file); !refused.empty()) {
      return refused;
    }
  }
  return {};
}

} // namespace

Copy this_copy() {
  const fs::path app = app_of(executable());
  if (app.empty()) {
    return {.program = {}, .work = {}, .fixed = "only the app can replace itself"};
  }
  Copy copy = copy_of(app);
  std::error_code ec;
  if (app.string().find("/AppTranslocation/") != std::string::npos) {
    // macOS runs a downloaded app from a read-only copy until Finder has moved it once.
    copy.fixed = "move the app to another folder in Finder first (and back if you like)";
  } else if (fs::exists(app.parent_path() / ".quiver-version", ec)) {
    copy.fixed = "Quiver brings new versions";
  } else if (access(app.parent_path().c_str(), W_OK) != 0 || access(app.c_str(), W_OK) != 0) {
    copy.fixed = "its folder cannot be written";
  }
  return copy;
}

std::string prepare(const Copy &copy, const Package &package) {
  if (std::string refused = try_exchange(copy.work); !refused.empty()) {
    return refused;
  }
  const fs::path unpacked = copy.work / kNew;
  std::error_code ec;
  fs::remove_all(unpacked, ec);
  std::vector<fs::path> files;
  std::string error;
  if (!lucent::zip::extract_archive(package.file, unpacked, files, error)) {
    return "the package cannot be unpacked: " + error;
  }
  const auto is_program = [&package](const fs::path &file) {
    return utf8(file.filename()) == package.program && !app_of(file).empty();
  };
  fs::path program;
  if (!lucent::zip::find_unique_file(files, is_program, program, error)) {
    return "the package holds no app with " + package.program;
  }
  if (std::string refused = finish_files(files, program.parent_path()); !refused.empty()) {
    return refused;
  }
  const fs::path app = app_of(program);
  // The seal over the whole app: macOS calls a broken one damaged.
  const std::optional<pid_t> check =
      start({"/usr/bin/codesign", "--verify", "--strict", app.string()}, false, environ);
  if (!check || !ended_well(*check)) {
    return "macOS refuses the new version's own signature";
  }
  std::string name = program.string();
  const std::array<char *, 2> argv{name.data(), nullptr};
  set_environment(kRole, kRoleProbe);
  set_environment(kAnswer, (copy.work / kAnswerFile).string());
  std::string refused =
      ask_version(program, argv.data(), environ, copy.work / kAnswerFile, package.to);
  set_environment(kRole, {});
  set_environment(kAnswer, {});
  if (!refused.empty()) {
    return refused;
  }
  checkpoint("probed");
  fs::remove(package.file, ec);
  checkpoint("kept");
  return write_record(copy.work, {.from = package.from,
                                  .to = package.to,
                                  .program = utf8(program.lexically_relative(unpacked)),
                                  .files = {}});
}

int replace_and_start(const Copy &copy, Lock lock, int code) {
  const std::optional<Record> record = read_record(copy.work);
  if (!record) {
    return code;
  }
  const fs::path watcher = other_app(copy, *record) / executable().lexically_relative(copy.program);
  checkpoint("closed");
  if (const std::string refused = exchange(other_app(copy, *record), copy.program);
      !refused.empty()) {
    lucent::error("update", "cannot replace {}: {}", utf8(copy.program), refused);
    return code;
  }
  flush(copy.program.parent_path());
  checkpoint("replaced");
  {
    const Lock released = std::move(lock);
  }
  set_environment(kRole, kRoleWatch);
  set_environment(kProgram, copy.program.string());
  set_environment(kParent, std::to_string(getpid()));
  std::vector<std::string> words = arguments();
  if (words.empty()) {
    words.emplace_back();
  }
  words.front() = watcher.string();
  const bool watched = start(std::move(words), true, environ).has_value();
  for (const char *word : {kRole, kProgram, kParent}) {
    set_environment(word, {});
  }
  if (!watched) {
    // The new version counts its own starts.
    open_app(copy.program, false);
  }
  return code;
}

void start_same() {
  if (const Copy copy = this_copy(); !copy.program.empty()) {
    open_app(copy.program, false);
    return;
  }
  std::vector<std::string> words = arguments();
  if (words.empty()) {
    words.emplace_back();
  }
  words.front() = executable().string();
  start(std::move(words), true, environ);
}

std::optional<int> play_role(std::string_view role, std::string_view version) {
  if (role == kRoleProbe) {
    return write_whole(environment(kAnswer), version).empty() ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (role == kRoleWatch) {
    const fs::path app = environment(kProgram);
    set_environment(kProgram, {});
    return watch(copy_of(app));
  }
  return EXIT_FAILURE;
}

std::optional<int> settle(const Copy &copy, std::string_view version) {
  std::optional<Lock> lock = Lock::take(copy.work);
  if (!lock) {
    // Another copy prepares an update, or watches this start.
    return std::nullopt;
  }
  const std::optional<Record> found = read_record(copy.work);
  Record record = found.value_or(Record{});
  switch (next_step(found, version)) {
  case Next::Watch:
    ++record.starts;
    write_record(copy.work, record);
    break;
  case Next::GoBack:
    lock.reset();
    return go_back(copy, record);
  case Next::Restore: // one exchange is never half done
  case Next::Clean:
    lock.reset();
    remove_work(copy.work);
    break;
  }
  return std::nullopt;
}

} // namespace self_update
