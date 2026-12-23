#include "install_posix.h"
#include "install.h"
#include "record.h"

#include "lucent/log.h"
#include "lucent/text.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

namespace self_update {
namespace {

namespace fs = std::filesystem;
using lucent::text::utf8;

constexpr const char *kLock = "lock";
constexpr std::chrono::seconds kProbeTime{30};
constexpr std::chrono::milliseconds kPoll{20};

} // namespace

std::vector<std::string> &arguments() {
  static std::vector<std::string> kept;
  return kept;
}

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

std::string flush(const fs::path &path) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  const bool done = fd >= 0 && fsync(fd) == 0;
  const int why = errno;
  if (fd >= 0) {
    close(fd);
  }
  return done ? std::string{} : "cannot write " + utf8(path) + ": " + std::strerror(why);
}

std::string ask_version(const fs::path &program, char *const *argv, char *const *env,
                        const fs::path &answer, const std::string &version) {
  std::error_code ec;
  fs::remove(answer, ec);
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
  pid_t child = 0;
  const int refused = posix_spawn(&child, program.c_str(), nullptr, &attributes, argv, env);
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

} // namespace self_update
