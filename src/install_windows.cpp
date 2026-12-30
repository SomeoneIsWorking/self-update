// Windows: the files of a program's folder replaced by the new program itself.
//
// A running .exe cannot be overwritten, so the new version, unpacked inside the working folder,
// waits for this one to end, moves the files over the old ones, starts the program from its usual
// place and watches that first start.
#include "install.h"
#include "record.h"
#include "windows_text.h"

#include "lucent/log.h"
#include "lucent/zip.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace self_update {
namespace {

namespace fs = std::filesystem;
using lucent::text::utf8;

constexpr const char *kNew = "new";
constexpr const char *kIncoming = "incoming";
constexpr const char *kPrevious = "previous";
constexpr const char *kAside = "aside";
constexpr const char *kLock = "lock";
constexpr const char *kAnswerFile = "answer";
constexpr const char *kParent = "SELF_UPDATE_PARENT";
constexpr const char *kReadyEvent = "SELF_UPDATE_READY";
constexpr DWORD kProbeMilliseconds = 30000;
constexpr DWORD kCloseMilliseconds = 60000;
// A virus scanner may hold a new file for a moment.
constexpr int kMoveTries = 50;
constexpr DWORD kMoveWait = 200;

class Handle {
public:
  explicit Handle(HANDLE handle) : handle_{handle} {
  }
  ~Handle() {
    if (valid()) {
      CloseHandle(handle_);
    }
  }
  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;
  Handle(Handle &&other) noexcept : handle_{std::exchange(other.handle_, nullptr)} {
  }
  Handle &operator=(Handle &&other) noexcept {
    std::swap(handle_, other.handle_);
    return *this;
  }
  [[nodiscard]] HANDLE get() const {
    return handle_;
  }
  [[nodiscard]] bool valid() const {
    return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
  }

private:
  HANDLE handle_;
};

using Environment = std::map<std::wstring, std::wstring>;

Environment present_environment() {
  Environment found;
  wchar_t *const block = GetEnvironmentStringsW();
  if (block == nullptr) {
    return found;
  }
  for (const wchar_t *entry = block; *entry != L'\0'; entry += std::wcslen(entry) + 1) {
    const std::wstring_view text{entry};
    // The names that begin with = are the drives' folders.
    if (const std::size_t equals = text.find(L'=', 1);
        text.front() != L'=' && equals != text.npos) {
      found.emplace(text.substr(0, equals), text.substr(equals + 1));
    }
  }
  FreeEnvironmentStringsW(block);
  return found;
}

Environment &first_environment() {
  static Environment kept;
  return kept;
}

std::string last_error() {
  return std::error_code{static_cast<int>(GetLastError()), std::system_category()}.message();
}

fs::path from_utf8(const std::string &text) {
  return fs::path{wide(text)};
}

// Starts `program` with the words this process was started with.
Handle start(const fs::path &program, DWORD *id = nullptr) {
  std::wstring command{GetCommandLineW()};
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  if (CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                     &startup, &process) == FALSE) {
    lucent::error("update", "cannot start {}: {}", utf8(program), last_error());
    return Handle{nullptr};
  }
  CloseHandle(process.hThread);
  if (id != nullptr) {
    *id = process.dwProcessId;
  }
  return Handle{process.hProcess};
}

bool move_over(const fs::path &from, const fs::path &to) {
  for (int tries = 0; tries < kMoveTries; ++tries) {
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
        FALSE) {
      return true;
    }
    if (GetFileAttributesW(from.c_str()) == INVALID_FILE_ATTRIBUTES) {
      return false;
    }
    Sleep(kMoveWait);
  }
  return false;
}

// The old files over the new ones; a file the old version did not have goes. A file in use is moved
// out of the way first, which Windows allows. False when one could not be put back.
bool put_back(const Copy &copy, const Record &record) {
  const fs::path folder = copy.program.parent_path();
  const fs::path aside = copy.work / kAside;
  std::error_code ec;
  fs::create_directory(aside, ec);
  bool whole = true;
  int number = 0;
  for (const std::string &file : record.files) {
    const fs::path placed = folder / from_utf8(file);
    const fs::path previous = copy.work / kPrevious / from_utf8(file);
    const bool had = fs::exists(previous, ec);
    const fs::path away =
        aside / (std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(number++));
    if (!had) {
      // Not replaced yet, or new with this version.
      if (!fs::exists(copy.work / kIncoming / from_utf8(file), ec)) {
        MoveFileExW(placed.c_str(), away.c_str(), 0);
      }
      continue;
    }
    MoveFileExW(placed.c_str(), away.c_str(), 0);
    whole = move_over(previous, placed) && whole;
  }
  return whole;
}

// Puts the previous version back and starts it.
int go_back(const Copy &copy, const Record &record) {
  if (!put_back(copy, record)) {
    lucent::error("update", "cannot put {} back: {}", record.from, last_error());
    return EXIT_FAILURE;
  }
  lucent::warn("update", "{} did not start; {} is back", record.to, record.from);
  remove_record(copy.work);
  set_environment(kReturned, record.to);
  return start(copy.program).valid() ? EXIT_SUCCESS : EXIT_FAILURE;
}

fs::path module_path() {
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length < path.size()) {
      path.resize(length);
      return fs::path{path};
    }
    path.resize(path.size() * 2);
  }
}

Copy copy_of(const fs::path &program) {
  return {.program = program,
          .work = program.parent_path() / (L"." + program.stem().wstring() + L".update"),
          .fixed = {}};
}

std::string probe(const fs::path &program, const fs::path &answer, const std::string &version) {
  std::error_code ec;
  fs::remove(answer, ec);
  set_environment(kRole, kRoleProbe);
  set_environment(kAnswer, utf8(answer));
  // A missing DLL would open an error box and wait for the player.
  const UINT mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  const Handle process = start(program);
  SetErrorMode(mode);
  set_environment(kRole, {});
  set_environment(kAnswer, {});
  if (!process.valid()) {
    return "the new version does not start here";
  }
  if (WaitForSingleObject(process.get(), kProbeMilliseconds) != WAIT_OBJECT_0) {
    TerminateProcess(process.get(), EXIT_FAILURE);
    return "the new version does not answer here";
  }
  const std::optional<std::string> said = read_small(answer);
  if (!said) {
    return "the new version does not start here";
  }
  return *said == version ? std::string{}
                          : "the package holds version " + *said + ", not " + version;
}

// Moves the prepared files into place, the program last. False leaves a mix behind.
bool move_files(const Copy &copy, const Record &record) {
  const fs::path folder = copy.program.parent_path();
  return std::ranges::all_of(record.files, [&](const std::string &file) {
    const fs::path to = folder / from_utf8(file);
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (move_over(copy.work / kIncoming / from_utf8(file), to)) {
      checkpoint("moved one");
      return true;
    }
    lucent::error("update", "cannot replace {}: {}", utf8(to), last_error());
    return false;
  });
}

int replace(const Copy &copy) {
  const Handle parent{
      OpenProcess(SYNCHRONIZE, FALSE, std::strtoul(environment(kParent).c_str(), nullptr, 10))};
  const Handle ready{OpenEventW(EVENT_MODIFY_STATE, FALSE, wide(environment(kReadyEvent)).c_str())};
  set_environment(kParent, {});
  set_environment(kReadyEvent, {});
  std::optional<Record> record = read_record(copy.work);
  if (!parent.valid() || !ready.valid() || !record) {
    return EXIT_FAILURE;
  }
  SetEvent(ready.get());
  if (WaitForSingleObject(parent.get(), kCloseMilliseconds) != WAIT_OBJECT_0) {
    lucent::error("update", "{} did not close; nothing is replaced", record->from);
    return EXIT_FAILURE;
  }
  std::optional<Lock> lock = Lock::take(copy.work);
  record->replacing = true;
  if (!lock || !write_record(copy.work, *record).empty()) {
    start(copy.program);
    return EXIT_FAILURE;
  }
  if (!move_files(copy, *record)) {
    lock.reset();
    return go_back(copy, *record);
  }
  checkpoint("replaced");
  record->replacing = false;
  write_record(copy.work, *record);
  checkpoint("watching");
  const Handle game = start(copy.program);
  if (game.valid()) {
    // Until it is confirmed or ends.
    while (WaitForSingleObject(game.get(), kMoveWait) != WAIT_OBJECT_0) {
      if (!read_record(copy.work)) {
        return EXIT_SUCCESS;
      }
    }
  }
  if (!read_record(copy.work)) {
    return EXIT_SUCCESS;
  }
  lock.reset();
  return go_back(copy, *record);
}

} // namespace

std::string environment(const char *name) {
  const std::wstring key = wide(name);
  const DWORD size = GetEnvironmentVariableW(key.c_str(), nullptr, 0);
  if (size == 0) {
    return {};
  }
  std::wstring value(size, L'\0');
  value.resize(GetEnvironmentVariableW(key.c_str(), value.data(), size));
  return narrow(value);
}

void set_environment(const char *name, const std::string &value) {
  SetEnvironmentVariableW(wide(name).c_str(), value.empty() ? nullptr : wide(value).c_str());
}

// The command line is Windows' own to keep.
void keep_start(int /*argc*/, char ** /*argv*/) {
  first_environment() = present_environment();
}

void restore_environment() {
  for (const auto &[name, value] : present_environment()) {
    if (!first_environment().contains(name)) {
      SetEnvironmentVariableW(name.c_str(), nullptr);
    }
  }
  for (const auto &[name, value] : first_environment()) {
    SetEnvironmentVariableW(name.c_str(), value.c_str());
  }
}

Copy this_copy() {
  Copy copy = copy_of(module_path());
  const fs::path folder = copy.program.parent_path();
  std::error_code ec;
  if (fs::exists(folder / ".quiver-version", ec)) {
    copy.fixed = "Quiver brings new versions";
    return copy;
  }
  // The only sure answer is to try: rights, read-only disks and system folders all differ.
  const fs::path test = folder / (copy.work.filename().wstring() + L"-test");
  const Handle file{CreateFileW(test.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr)};
  if (!file.valid()) {
    copy.fixed = "its folder cannot be written";
  }
  return copy;
}

std::optional<Lock> Lock::take(const fs::path &work) {
  const HANDLE file = CreateFileW((work / kLock).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  return file == INVALID_HANDLE_VALUE
             ? std::nullopt
             : std::optional<Lock>{Lock{reinterpret_cast<std::intptr_t>(file)}};
}

Lock::~Lock() {
  if (handle_ != -1) {
    CloseHandle(reinterpret_cast<HANDLE>(handle_));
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
  const DWORD kind = GetFileAttributesW(work.c_str());
  if (ec || kind == INVALID_FILE_ATTRIBUTES || (kind & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
      (kind & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return "cannot make " + utf8(work) + (ec ? ": " + ec.message() : std::string{});
  }
  SetFileAttributesW(work.c_str(), kind | FILE_ATTRIBUTE_HIDDEN);
  return {};
}

// What is still in use stays, and goes at the next start.
void remove_work(const fs::path &work) {
  std::error_code ec;
  std::vector<fs::path> entries;
  for (const fs::directory_entry &entry : fs::directory_iterator{work, ec}) {
    entries.push_back(entry.path());
  }
  for (const fs::path &entry : entries) {
    fs::remove_all(entry, ec);
  }
  fs::remove(work, ec);
}

std::string prepare(const Copy &copy, const Package &package) {
  const fs::path unpacked = copy.work / kNew;
  const fs::path folder = copy.program.parent_path();
  std::error_code ec;
  for (const char *part : {kNew, kIncoming, kPrevious}) {
    fs::remove_all(copy.work / part, ec);
  }
  std::vector<fs::path> files;
  std::string error;
  if (!lucent::zip::extract_archive(package.file, unpacked, files, error)) {
    return "the package cannot be unpacked: " + error;
  }
  const auto is_program = [&package](const fs::path &file) {
    return utf8(file.filename()) == package.program;
  };
  fs::path program;
  if (!lucent::zip::find_unique_file(files, is_program, program, error)) {
    return "the package holds no " + package.program;
  }
  if (std::string refused = probe(program, copy.work / kAnswerFile, package.to); !refused.empty()) {
    return refused;
  }
  const fs::path root = program.parent_path();
  Record record{.from = package.from,
                .to = package.to,
                .program = utf8(program.lexically_relative(unpacked)),
                .files = {}};
  // The program goes last, under the name the player gave it.
  std::ranges::partition(files, [&program](const fs::path &file) {
    return file != program;
  });
  for (const fs::path &file : files) {
    const fs::path inside =
        file == program ? copy.program.filename() : file.lexically_relative(root);
    if (inside.empty() || *inside.begin() == "..") {
      continue; // beside the program's folder in the package, so no part of it
    }
    for (const char *part : {kIncoming, kPrevious}) {
      fs::create_directories((copy.work / part / inside).parent_path(), ec);
    }
    if (!CopyFileW(file.c_str(), (copy.work / kIncoming / inside).c_str(), FALSE)) {
      return "cannot prepare the new version: " + last_error();
    }
    if (fs::exists(folder / inside, ec) &&
        !CopyFileW((folder / inside).c_str(), (copy.work / kPrevious / inside).c_str(), FALSE)) {
      return "cannot keep the present version: " + last_error();
    }
    const std::u8string name = inside.generic_u8string();
    record.files.emplace_back(name.begin(), name.end());
  }
  fs::remove(package.file, ec);
  checkpoint("kept");
  return write_record(copy.work, record);
}

int replace_and_start(const Copy &copy, Lock lock, int code) {
  const std::optional<Record> record = read_record(copy.work);
  if (!record) {
    return code;
  }
  checkpoint("closed");
  const std::string name = "self-update-" + std::to_string(GetCurrentProcessId());
  const Handle ready{CreateEventW(nullptr, TRUE, FALSE, wide(name).c_str())};
  set_environment(kRole, kRoleReplace);
  set_environment(kProgram, utf8(copy.program));
  set_environment(kParent, std::to_string(GetCurrentProcessId()));
  set_environment(kReadyEvent, name);
  {
    const Lock released = std::move(lock);
  }
  DWORD id = 0;
  const Handle process = start(copy.work / kNew / from_utf8(record->program), &id);
  const std::array<HANDLE, 2> either{ready.get(), process.get()};
  if (process.valid() &&
      WaitForMultipleObjects(2, either.data(), FALSE, kProbeMilliseconds) == WAIT_OBJECT_0) {
    // The new version's window may come to the front as this one's did.
    AllowSetForegroundWindow(id);
    return code;
  }
  lucent::error("update", "the new version did not take over; nothing is replaced");
  if (process.valid()) {
    TerminateProcess(process.get(), EXIT_FAILURE);
  }
  for (const char *word : {kRole, kProgram, kParent, kReadyEvent}) {
    set_environment(word, {});
  }
  set_environment(kReturned, record->to);
  remove_work(copy.work);
  start(copy.program);
  return code;
}

void start_same() {
  DWORD id = 0;
  if (start(module_path(), &id).valid()) {
    AllowSetForegroundWindow(id);
  }
}

std::optional<int> play_role(std::string_view role, std::string_view version) {
  if (role == kRoleProbe) {
    const fs::path answer = from_utf8(environment(kAnswer));
    return write_whole(answer, version).empty() ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (role == kRoleReplace) {
    const fs::path program = from_utf8(environment(kProgram));
    set_environment(kProgram, {});
    return replace(copy_of(program));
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
    return std::nullopt;
  case Next::GoBack:
    lock.reset();
    return go_back(copy, record);
  case Next::Restore:
    // The libraries this process loaded may be of both versions, so it starts again.
    if (!put_back(copy, record)) {
      return std::nullopt;
    }
    remove_record(copy.work);
    lock.reset();
    return start(copy.program).valid() ? std::optional<int>{EXIT_SUCCESS} : std::nullopt;
  case Next::Clean:
    lock.reset();
    remove_work(copy.work);
    return std::nullopt;
  }
  return std::nullopt;
}

} // namespace self_update
