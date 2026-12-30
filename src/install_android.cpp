// Android: the APK is handed to the system's installer, which asks the player, closes the app and
// replaces it or leaves it as it was. Nothing is watched and nothing can go back: Android installs
// no older version over a newer one.
#include "android_java.h"
#include "install.h"
#include "record.h"

#include "lucent/log.h"

#include <cstdlib>
#include <system_error>
#include <utility>

namespace self_update {
namespace {

namespace fs = std::filesystem;

constexpr const char *kPackage = "package";
constexpr const char *kNoJava = "the app has no installer";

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

// Android starts the app itself.
void keep_start(int /*argc*/, char ** /*argv*/) {
}

void restore_environment() {
}

Copy this_copy() {
  const android::Classes &java = android::classes();
  if (java.installer == nullptr || java.cache.empty()) {
    return {.program = {}, .work = {}, .fixed = kNoJava};
  }
  const fs::path work = fs::path{java.cache} / "self-update";
  return {.program = work / kPackage, .work = work, .fixed = {}};
}

// One process per app, so nobody else ever works in the folder.
std::optional<Lock> Lock::take(const fs::path & /*work*/) {
  return Lock{0};
}

Lock::~Lock() = default;
Lock::Lock(Lock &&other) noexcept = default;
Lock &Lock::operator=(Lock &&other) noexcept = default;

// Asked before the download: the player may have to allow this app to install others first.
std::string make_work(const fs::path &work) {
  const android::Java java;
  if (java.env() == nullptr) {
    return kNoJava;
  }
  if (std::string refused =
          java.call(android::classes().installer, "allowed",
                    "(Landroid/app/Activity;)Ljava/lang/String;", android::classes().activity);
      !refused.empty()) {
    return refused;
  }
  std::error_code ec;
  fs::create_directories(work, ec);
  return ec ? "cannot make " + work.string() + ": " + ec.message() : std::string{};
}

void remove_work(const fs::path &work) {
  std::error_code ec;
  fs::remove_all(work, ec);
  if (ec) {
    lucent::warn("update", "cannot remove {}: {}", work.string(), ec.message());
  }
}

std::string prepare(const Copy & /*copy*/, const Package &package) {
  const android::Java java;
  return java.call(
      android::classes().installer, "check",
      "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
      android::classes().activity, java.text(package.file.string()), java.text(package.to));
}

// The app goes on until the player says yes.
int replace_and_start(const Copy & /*copy*/, Lock /*lock*/, int code) {
  return code;
}

void start_same() {
}

std::string hand_over(const Copy &copy) {
  const android::Java java;
  return java.call(android::classes().installer, "install",
                   "(Landroid/app/Activity;Ljava/lang/String;)Ljava/lang/String;",
                   android::classes().activity, java.text(copy.program.string()));
}

std::string handed_back() {
  const android::Java java;
  return java.call(android::classes().installer, "takeFailure", "()Ljava/lang/String;");
}

std::optional<int> play_role(std::string_view /*role*/, std::string_view /*version*/) {
  return EXIT_FAILURE;
}

// Whichever version starts, no update is under way any more.
std::optional<int> settle(const Copy &copy, std::string_view /*version*/) {
  remove_work(copy.work);
  return std::nullopt;
}

} // namespace self_update
