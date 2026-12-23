// A system whose installer is not written yet: the updater says that a version is out, and nothing
// is ever replaced.
#include "install.h"

#include <cstdlib>

namespace self_update {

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

void keep_arguments(int /*argc*/, char ** /*argv*/) {
}

Copy this_copy() {
  return {.program = {}, .work = {}, .fixed = "on this system it is downloaded by hand"};
}

// Nothing below is reached: every caller asks this_copy() first.

std::optional<Lock> Lock::take(const std::filesystem::path & /*work*/) {
  return std::nullopt;
}

Lock::~Lock() = default;
Lock::Lock(Lock &&other) noexcept = default;
Lock &Lock::operator=(Lock &&other) noexcept = default;

std::string make_work(const std::filesystem::path & /*work*/) {
  return this_copy().fixed;
}

void remove_work(const std::filesystem::path & /*work*/) {
}

std::string prepare(const Copy & /*copy*/, const Package & /*package*/) {
  return this_copy().fixed;
}

int replace_and_start(const Copy & /*copy*/, Lock /*lock*/, int code) {
  return code;
}

std::optional<int> play_role(std::string_view /*role*/, std::string_view /*version*/) {
  return EXIT_FAILURE;
}

std::optional<int> settle(const Copy & /*copy*/, std::string_view /*version*/) {
  return std::nullopt;
}

} // namespace self_update
