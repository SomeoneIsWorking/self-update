// process_state.h — what the calls in main and the Updater know of each other.
#pragma once

#include "install.h"

#include <mutex>
#include <optional>
#include <string>

namespace self_update {

struct ProcessState {
  std::string version;
  // The version whose start failed and that this one replaced again.
  std::string returned_from;
  bool confirmed = false;

  std::mutex mutex;
  // A prepared update's lock on the working folder.
  std::optional<Lock> ready;
  bool restart = false;
};

ProcessState &process_state();

} // namespace self_update
