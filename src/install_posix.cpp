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

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

extern char **environ;

namespace self_update {
namespace {

namespace fs = std::filesystem;
using lucent::text::utf8;

constexpr const char *kLock = "lock";
constexpr std::chrono::seconds kProbeTime{30};
constexpr std::chrono::milliseconds kPoll{20};
constexpr const char *kPacked = "SELF_UPDATE_PACKED";
constexpr std::string_view kDigits = "0123456789abcdef";
constexpr unsigned kDigitBits = 4;
constexpr unsigned kDigitMask = 15;

std::vector<std::string> &first_environment() {
  static std::vector<std::string> kept;
  return kept;
}

std::vector<std::string> present_environment() {
  std::vector<std::string> found;
  for (char **entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    found.emplace_back(*entry);
  }
  return found;
}

void put(const std::string &entry) {
  if (const std::size_t equals = entry.find('='); equals != 0 && equals != std::string::npos) {
    setenv(entry.substr(0, equals).c_str(), entry.c_str() + equals + 1, 1);
  }
}

// Entries as hexadecimal digits, a zero byte behind each.
std::string pack(const std::vector<std::string> &entries) {
  std::string packed;
  for (const std::string &entry : entries) {
    for (std::size_t i = 0; i <= entry.size(); ++i) {
      const auto byte = static_cast<unsigned char>(entry.c_str()[i]);
      packed += kDigits[byte >> kDigitBits];
      packed += kDigits[byte & kDigitMask];
    }
  }
  return packed;
}

void unpack_environment() {
  const std::string packed = environment(kPacked);
  set_environment(kPacked, {});
  std::string entry;
  for (std::size_t i = 0; i + 1 < packed.size(); i += 2) {
    const std::size_t high = kDigits.find(packed[i]);
    const std::size_t low = kDigits.find(packed[i + 1]);
    if (high == std::string_view::npos || low == std::string_view::npos) {
      return;
    }
    if (const auto byte = static_cast<char>((high << kDigitBits) | low); byte != '\0') {
      entry += byte;
    } else {
      put(std::exchange(entry, {}));
    }
  }
}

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

void keep_start(int argc, char **argv) {
  arguments().assign(argv, argv + argc);
  unpack_environment();
  first_environment() = present_environment();
}

void restore_environment() {
  const std::vector<std::string> &first = first_environment();
  for (const std::string &entry : present_environment()) {
    const std::string name = entry.substr(0, entry.find('='));
    if (std::ranges::none_of(first, [&name](const std::string &kept) {
          return kept.starts_with(name + "=");
        })) {
      unsetenv(name.c_str());
    }
  }
  std::ranges::for_each(first, put);
}

std::vector<std::string> plain_environment() {
  std::vector<std::string> entries = present_environment();
  const auto others = std::ranges::stable_partition(entries, [](const std::string &entry) {
    return std::ranges::all_of(entry, [](char letter) {
      return static_cast<signed char>(letter) >= 0;
    });
  });
  const std::vector<std::string> packed(others.begin(), others.end());
  entries.erase(others.begin(), others.end());
  if (!packed.empty()) {
    entries.push_back(std::string{kPacked} + "=" + pack(packed));
  }
  return entries;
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
