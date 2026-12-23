// Linux: an AppImage replaced by renaming the new one over it.
//
// The old program becomes the watcher: it starts again from its second name inside the working
// folder, under the same process number, and runs the new version as its child.
#include "install.h"
#include "record.h"

#include "lucent/log.h"
#include "lucent/text.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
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
constexpr const char *kPrevious = "previous";
constexpr const char *kLock = "lock";
constexpr const char *kAnswerFile = "answer";
constexpr std::chrono::seconds kProbeTime{30};
constexpr std::chrono::milliseconds kPoll{20};
constexpr int kSignalCode = 128;

std::vector<std::string> &arguments() {
  static std::vector<std::string> kept;
  return kept;
}

std::vector<char *> argv_for(const fs::path &program, std::vector<std::string> &words) {
  words = arguments();
  if (words.empty()) {
    words.emplace_back();
  }
  words.front() = program.string();
  std::vector<char *> argv;
  argv.reserve(words.size() + 1);
  for (std::string &word : words) {
    argv.push_back(word.data());
  }
  argv.push_back(nullptr);
  return argv;
}

bool inside(const fs::path &path, const fs::path &folder) {
  const std::string prefix = (folder / "").string();
  return path.string().starts_with(prefix);
}

// Undoes what this AppImage's own start put into the environment: its mount goes with it.
void leave_mount() {
  const std::string mount = environment("APPDIR");
  if (!mount.empty()) {
    std::vector<std::pair<std::string, std::string>> changed;
    for (char **entry = environ; *entry != nullptr; ++entry) {
      const std::string_view text{*entry};
      const std::size_t equals = text.find('=');
      if (equals == std::string_view::npos || text.find(mount, equals) == std::string_view::npos) {
        continue;
      }
      std::string kept;
      std::string_view rest = text.substr(equals + 1);
      while (!rest.empty()) {
        const std::size_t end = rest.find(':');
        const std::string_view part = rest.substr(0, end);
        if (part != mount && !part.starts_with(mount + "/")) {
          kept += (kept.empty() ? "" : ":") + std::string{part};
        }
        rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
      }
      changed.emplace_back(text.substr(0, equals), kept);
    }
    for (const auto &[name, value] : changed) {
      set_environment(name.c_str(), value);
    }
  }
  for (const char *name : {"APPDIR", "APPIMAGE", "ARGV0", "OWD"}) {
    set_environment(name, {});
  }
}

// Every open file but the first three closes in the program that is started next, the old
// AppImage's mount among them.
void close_rest_on_exec() {
#ifdef SYS_close_range
  constexpr unsigned kFirst = 3;
  constexpr unsigned kCloseOnExec = 1U << 2U;
  if (syscall(SYS_close_range, kFirst, ~0U, kCloseOnExec) == 0) {
    return;
  }
#endif
  std::error_code ec;
  for (const fs::directory_entry &entry : fs::directory_iterator{"/proc/self/fd", ec}) {
    const int fd = static_cast<int>(std::strtol(entry.path().filename().c_str(), nullptr, 10));
    if (fd > 2) {
      fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
  }
}

// Returns only when `program` cannot be started.
void become(const fs::path &program) {
  leave_mount();
  close_rest_on_exec();
  std::vector<std::string> words;
  const std::vector<char *> argv = argv_for(program, words);
  execv(program.c_str(), argv.data());
  lucent::error("update", "cannot start {}: {}", utf8(program), std::strerror(errno));
}

std::string flush(const fs::path &path) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  const bool done = fd >= 0 && fsync(fd) == 0;
  const int why = errno;
  if (fd >= 0) {
    close(fd);
  }
  return done ? std::string{} : "cannot write " + utf8(path) + ": " + std::strerror(why);
}

std::string keep_previous(const fs::path &program, const fs::path &previous) {
  std::error_code ec;
  fs::create_hard_link(program, previous, ec);
  if (!ec) {
    return {};
  }
  // exFAT and some network disks have no second names.
  fs::copy_file(program, previous, ec);
  return ec ? "cannot keep the present version: " + ec.message() : flush(previous);
}

// The new program names its version, which shows that it starts on this system.
std::string probe(const fs::path &program, const fs::path &answer, const std::string &version) {
  std::error_code ec;
  fs::remove(answer, ec);
  std::vector<std::string> words{"SELF_UPDATE_ROLE=probe", "SELF_UPDATE_ANSWER=" + answer.string()};
  std::vector<char *> env;
  env.reserve(words.size());
  for (std::string &word : words) {
    env.push_back(word.data());
  }
  const std::string mount = environment("APPDIR");
  for (char **entry = environ; *entry != nullptr; ++entry) {
    const std::string_view text{*entry};
    const bool ours = !mount.empty() && text.find(mount) != std::string_view::npos;
    if (!ours && !text.starts_with("APPIMAGE=") && !text.starts_with("OWD=") &&
        !text.starts_with("ARGV0=")) {
      env.push_back(*entry);
    }
  }
  env.push_back(nullptr);
  std::string name = program.string();
  const std::array<char *, 2> argv{name.data(), nullptr};
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
  pid_t child = 0;
  const int refused =
      posix_spawn(&child, name.c_str(), nullptr, &attributes, argv.data(), env.data());
  posix_spawnattr_destroy(&attributes);
  if (refused != 0) {
    return "the new version does not start here: " + std::string{std::strerror(refused)};
  }
  const auto deadline = std::chrono::steady_clock::now() + kProbeTime;
  int status = 0;
  while (waitpid(child, &status, WNOHANG) == 0) {
    if (std::chrono::steady_clock::now() > deadline) {
      kill(-child, SIGKILL);
      waitpid(child, &status, 0);
      return "the new version does not answer here";
    }
    std::this_thread::sleep_for(kPoll);
  }
  const std::optional<std::string> said = read_small(answer);
  if (!said) {
    return "the new version does not start here";
  }
  return *said == version ? std::string{}
                          : "the package holds version " + *said + ", not " + version;
}

// Puts the previous version back under the name and starts it. Returns only when that failed.
void go_back(const Copy &copy, const Record &record) {
  std::error_code ec;
  fs::rename(copy.work / kPrevious, copy.program, ec);
  if (ec) {
    lucent::error("update", "cannot put {} back: {}", record.from, ec.message());
    return;
  }
  lucent::warn("update", "{} did not start; {} is back", record.to, record.from);
  remove_record(copy.work);
  remove_work(copy.work);
  set_environment(kReturned, record.to);
  become(copy.program);
}

volatile std::sig_atomic_t passed_signal = 0;
volatile std::sig_atomic_t watched_child = 0;

extern "C" void pass_on(int signal) {
  passed_signal = signal;
  if (watched_child > 0) {
    kill(static_cast<pid_t>(watched_child), signal);
  }
}

int watch(const Copy &copy) {
  std::optional<Lock> lock = Lock::take(copy.work);
  const std::optional<Record> record = read_record(copy.work);
  if (!record) {
    return EXIT_FAILURE;
  }
  constexpr std::array kPassed{SIGTERM, SIGINT, SIGHUP};
  for (const int signal : kPassed) {
    std::signal(signal, pass_on);
  }
  checkpoint("watching");
  const pid_t watcher = getpid();
  const pid_t child = fork();
  if (child == 0) {
    for (const int signal : kPassed) {
      std::signal(signal, SIG_DFL);
    }
    // A launcher that ends the watcher outright ends the game with it.
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (getppid() == watcher) {
      become(copy.program);
    }
    _exit(EXIT_FAILURE);
  }
  int status = 0;
  if (child > 0) {
    watched_child = child;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    watched_child = 0;
  }
  const bool confirmed = !fs::exists(copy.work / "record.json");
  if (!confirmed && passed_signal == 0) {
    lock.reset();
    go_back(copy, *record);
    return EXIT_FAILURE;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : kSignalCode + WTERMSIG(status);
}

} // namespace

std::string environment(const char *name) {
  const char *value = std::getenv(name);
  return value != nullptr ? value : "";
}

void set_environment(const char *name, const std::string &value) {
  if (value.empty()) {
    unsetenv(name);
  } else {
    setenv(name, value.c_str(), 1);
  }
}

void keep_arguments(int argc, char **argv) {
  arguments().assign(argv, argv + argc);
}

Copy this_copy() {
  std::error_code ec;
  if (fs::exists("/.flatpak-info", ec)) {
    return {.program = {}, .work = {}, .fixed = "Flatpak brings new versions"};
  }
  if (!environment("SNAP").empty()) {
    return {.program = {}, .work = {}, .fixed = "Snap brings new versions"};
  }
  const std::string image = environment("APPIMAGE");
  const fs::path mount = fs::canonical(environment("APPDIR"), ec);
  const fs::path self = fs::read_symlink("/proc/self/exe", ec);
  // A program started from another AppImage inherits these two, but does not lie in that mount.
  if (image.empty() || mount.empty() || !inside(self, mount)) {
    return {.program = {}, .work = {}, .fixed = "only the AppImage can replace itself"};
  }
  const fs::path program = fs::canonical(image, ec);
  if (ec || !fs::is_regular_file(program, ec)) {
    return {.program = {}, .work = {}, .fixed = "the AppImage is not where it was started"};
  }
  Copy copy{.program = program,
            .work = program.parent_path() / ("." + program.filename().string() + ".update"),
            .fixed = {}};
  if (fs::exists(program.parent_path() / ".quiver-version", ec)) {
    copy.fixed = "Quiver brings new versions";
  } else if (access(program.parent_path().c_str(), W_OK) != 0) {
    copy.fixed = "its folder cannot be written";
  }
  return copy;
}

std::optional<Lock> Lock::take(const fs::path &work) {
  const int fd =
      open((work / kLock).c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR);
  if (fd < 0) {
    return std::nullopt;
  }
  if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
    close(fd);
    return std::nullopt;
  }
  return Lock{fd};
}

Lock::~Lock() {
  if (handle_ >= 0) {
    close(static_cast<int>(handle_));
  }
}

Lock::Lock(Lock &&other) noexcept : handle_{std::exchange(other.handle_, -1)} {
}

Lock &Lock::operator=(Lock &&other) noexcept {
  std::swap(handle_, other.handle_);
  return *this;
}

std::string make_work(const fs::path &work) {
  std::error_code ec;
  fs::create_directory(work, ec);
  // A link here would send everything written below somewhere else.
  if (ec || fs::symlink_status(work, ec).type() != fs::file_type::directory) {
    return "cannot make " + utf8(work) + (ec ? ": " + ec.message() : std::string{});
  }
  return {};
}

void remove_work(const fs::path &work) {
  std::error_code ec;
  fs::remove_all(work, ec);
  if (ec) {
    lucent::warn("update", "cannot remove {}: {}", utf8(work), ec.message());
  }
}

std::string prepare(const Copy &copy, const Package &package) {
  const fs::path fresh = copy.work / kNew;
  std::error_code ec;
  fs::rename(package.file, fresh, ec);
  const fs::perms mode = ec ? fs::perms::none : fs::status(copy.program, ec).permissions();
  if (!ec) {
    fs::permissions(fresh, mode | fs::perms::owner_exec, ec);
  }
  if (ec) {
    return "cannot prepare the new version: " + ec.message();
  }
  if (std::string refused = flush(fresh); !refused.empty()) {
    return refused;
  }
  if (std::string refused = probe(fresh, copy.work / kAnswerFile, package.to); !refused.empty()) {
    return refused;
  }
  checkpoint("probed");
  if (std::string refused = keep_previous(copy.program, copy.work / kPrevious); !refused.empty()) {
    return refused;
  }
  checkpoint("kept");
  return write_record(copy.work,
                      {.from = package.from, .to = package.to, .program = {}, .files = {}});
}

int replace_and_start(const Copy &copy, Lock lock, int code) {
  checkpoint("closed");
  std::error_code ec;
  fs::rename(copy.work / kNew, copy.program, ec);
  if (ec) {
    lucent::error("update", "cannot replace {}: {}", utf8(copy.program), ec.message());
    return code;
  }
  flush(copy.program.parent_path());
  checkpoint("replaced");
  {
    const Lock released = std::move(lock);
  }
  set_environment(kRole, kRoleWatch);
  set_environment(kProgram, copy.program.string());
  become(copy.work / kPrevious);
  // The previous version cannot watch; the new one counts its own starts.
  set_environment(kRole, {});
  become(copy.program);
  return code;
}

std::optional<int> play_role(std::string_view role, std::string_view version) {
  if (role == kRoleProbe) {
    return write_whole(environment(kAnswer), version).empty() ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (role == kRoleWatch) {
    const fs::path program = environment(kProgram);
    set_environment(kProgram, {});
    return watch({.program = program,
                  .work = program.parent_path() / ("." + program.filename().string() + ".update"),
                  .fixed = {}});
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
    go_back(copy, record);
    break;
  case Next::Restore: // one rename is never half done
  case Next::Clean:
    lock.reset();
    remove_work(copy.work);
    break;
  }
  return std::nullopt;
}

} // namespace self_update
