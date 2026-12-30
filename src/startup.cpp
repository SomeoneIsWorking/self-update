// The calls a program makes at its beginning and end.
#include "install.h"
#include "process_state.h"
#include "record.h"
#include "self_update/self_update.h"

#include <mutex>
#include <system_error>
#include <utility>

namespace self_update {

ProcessState &process_state() {
  static ProcessState state;
  return state;
}

std::optional<int> startup(int argc, char **argv, std::string_view version) {
  ProcessState &state = process_state();
  state.version = version;
  // Taken out of the environment: a program started by this one is no part of an update.
  const std::string role = environment(kRole);
  set_environment(kRole, {});
  state.returned_from = environment(kReturned);
  set_environment(kReturned, {});
  keep_start(argc, argv);
  if (!role.empty()) {
    return play_role(role, version);
  }
  const Copy copy = this_copy();
  std::error_code ec;
  if (copy.work.empty() || !std::filesystem::is_directory(copy.work, ec)) {
    return std::nullopt;
  }
  return settle(copy, version);
}

void confirm_started() {
  ProcessState &state = process_state();
  if (std::exchange(state.confirmed, true)) {
    return;
  }
  const Copy copy = this_copy();
  if (copy.work.empty()) {
    return;
  }
  const std::optional<Record> record = read_record(copy.work);
  if (record && record->to == state.version) {
    // The record first: with it gone, nothing puts the old version back.
    remove_record(copy.work);
    remove_work(copy.work);
  }
}

int finish(int code) {
  ProcessState &state = process_state();
  std::optional<Lock> lock;
  {
    const std::scoped_lock guard{state.mutex};
    lock = std::exchange(state.ready, std::nullopt);
  }
  if (!lock) {
    return code;
  }
  const Copy copy = this_copy();
  if (!state.restart) {
    lock.reset();
    remove_work(copy.work);
    return code;
  }
  restore_environment();
  return replace_and_start(copy, std::move(*lock), code);
}

int start_again(int code) {
  restore_environment();
  start_same();
  return code;
}

bool started_by_launcher() {
  return environment("RECOMPLAUNCHER") == "1";
}

} // namespace self_update
