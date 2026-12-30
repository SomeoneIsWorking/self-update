// The program the tests update. It writes what it does to APP_LOG, one line each.
//
// On Linux it is its own AppImage: started as a file it does what the AppImage runtime does, starts
// itself from a folder of its own with APPIMAGE and APPDIR set.
#include "self_update/self_update.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#ifdef __linux__
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using self_update::Step;

namespace {

constexpr std::chrono::milliseconds kPoll{10};
constexpr std::chrono::seconds kPatience{60};

std::string word(const char *name) {
  const char *value = std::getenv(name);
  return value != nullptr ? value : "";
}

void note(const std::string &line) {
  std::ofstream{word("APP_LOG"), std::ios::app} << APP_VERSION << " " << line << "\n";
}

// What a program may set for itself, with its own path in it.
void set_own_variable(const std::string &value) {
#ifdef _WIN32
  _putenv_s("APP_OWN", value.c_str());
#else
  setenv("APP_OWN", value.c_str(), 1);
#endif
}

#ifdef __linux__
void be_an_appimage(char **argv) {
  const fs::path self = fs::read_symlink("/proc/self/exe");
  if (!word("APPDIR").empty() && self.parent_path() == word("APPDIR")) {
    return;
  }
  std::string folder = word("APP_MOUNTS") + "/mountXXXXXX";
  if (mkdtemp(folder.data()) == nullptr) {
    std::_Exit(98);
  }
  const fs::path inner = fs::path{folder} / "app";
  fs::copy_file(self, inner);
  setenv("APPIMAGE", self.c_str(), 1);
  setenv("APPDIR", folder.c_str(), 1);
  execv(inner.c_str(), argv);
  std::_Exit(97);
}
#endif

self_update::Status wait(const self_update::Updater &updater) {
  const auto deadline = std::chrono::steady_clock::now() + kPatience;
  for (;;) {
    const self_update::Status status = updater.status();
    const bool busy = status.step == Step::Checking || status.step == Step::Downloading ||
                      status.step == Step::Preparing;
    if (!busy || std::chrono::steady_clock::now() > deadline) {
      return status;
    }
    std::this_thread::sleep_for(kPoll);
  }
}

int run() {
  self_update::Options options;
  options.product = "App";
  options.repository = "me/app";
  options.version = APP_VERSION;
  options.asset = word("APP_ASSET");
  options.keys = {word("APP_KEY"), word("APP_SPARE")};
#ifdef __APPLE__
  options.program = "app";
#else
  options.program = "app.exe";
#endif
  options.state_dir = word("APP_STATE");
  options.release_build = word("APP_DEVELOPER").empty();
  options.api = word("APP_API");
  self_update::Updater updater{options};
  if (!updater.status().returned_from.empty()) {
    note("returned from " + updater.status().returned_from);
    return EXIT_SUCCESS; // or it would press update for ever
  }
  const std::string wanted = word("APP_DO");
  if (wanted == "nothing") {
    return EXIT_SUCCESS;
  }
  if (wanted == "quiet") {
    updater.check_quietly();
  } else {
    updater.check_now();
  }
  self_update::Status status = wait(updater);
  if (status.step == Step::Available) {
    note("available " + status.newest + (status.installable ? "" : ": " + status.not_installable));
  } else if (status.step == Step::Failed) {
    note("failed: " + status.error);
  } else if (status.step == Step::Current) {
    note("current");
  } else {
    note("quiet");
  }
  if (wanted != "update" || status.step != Step::Available) {
    return EXIT_SUCCESS;
  }
  updater.update();
  status = wait(updater);
  if (status.step != Step::Ready) {
    note("failed: " + status.error);
    return EXIT_SUCCESS;
  }
  note("ready");
  updater.restart_when_closed();
  return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char **argv) {
#ifdef APP_MUTE
  return 1;
#endif
#ifdef __linux__
  be_an_appimage(argv);
#endif
  if (const std::optional<int> code = self_update::startup(argc, argv, APP_VERSION)) {
    return *code;
  }
  std::string words = " {" + word("APP_TEXT") + "} {" + word("APP_OWN") + "}";
  set_own_variable(argv[0]);
  for (int i = 1; i < argc; ++i) {
    words += std::string{" ["} + argv[i] + "]";
  }
#ifdef __linux__
  words += " pid " + std::to_string(getppid()) + " " + std::to_string(getpid());
#endif
  note("started" + words);
#ifdef APP_ENDS
  return 3;
#endif
  if (word("APP_DIE_BEFORE_CONFIRM") == APP_VERSION) {
    std::_Exit(99);
  }
  self_update::confirm_started();
  note("works");
  if (const std::string mark = word("APP_AGAIN"); !mark.empty() && !fs::exists(mark)) {
    std::ofstream{mark} << "\n";
    return self_update::start_again(EXIT_FAILURE);
  }
  return self_update::finish(run());
}
