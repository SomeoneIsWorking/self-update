#include "install.h"
#include "process_state.h"
#include "record.h"
#include "release.h"
#include "self_update/self_update.h"
#include "signature.h"
#include "self_update/transport.h"

#include "lucent/content.h"
#include "lucent/json.h"
#include "lucent/log.h"
#include "lucent/text.h"
#include "lucent/version.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

namespace self_update {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kChannel = "update";
constexpr const char *kStateName = "self-update.json";
constexpr std::size_t kAnswerBytes = std::size_t{4} * 1024 * 1024;
constexpr std::size_t kListBytes = std::size_t{64} * 1024;
constexpr std::int64_t kDay = std::int64_t{24} * 60 * 60;
constexpr std::uintmax_t kSpareBytes = std::uintmax_t{16} * 1024 * 1024;
constexpr int kOk = 200;
// A program that closes waits this long for a request to end, and leaves it behind after that.
constexpr std::chrono::milliseconds kGoodbye{300};

std::int64_t now() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// What is known from one start of the program to the next.
struct Memory {
  std::int64_t checked = 0;
  std::string newest;
  std::string notes;
  // The version that was put back; not offered by itself again.
  std::string returned;
};

Memory remember(const fs::path &state_dir) {
  Memory memory;
  std::string error;
  const std::optional<std::string> text = read_small(state_dir / kStateName);
  const std::optional<lucent::json::Value> document =
      text ? lucent::json::parse(*text, error) : std::nullopt;
  if (!document) {
    return memory;
  }
  const auto string_in = [&document](std::string_view key) {
    const lucent::json::Value *value = document->find(key);
    const std::string *found = value != nullptr ? value->string() : nullptr;
    return found != nullptr ? *found : std::string{};
  };
  const lucent::json::Value *checked = document->find("checked");
  memory.checked = checked != nullptr ? checked->integer().value_or(0) : 0;
  memory.newest = string_in("newest");
  memory.notes = string_in("notes");
  memory.returned = string_in("returned");
  return memory;
}

void keep(const fs::path &state_dir, const Memory &memory) {
  using lucent::text::json_quote;
  const std::string refused = write_whole(
      state_dir / kStateName, "{\"checked\": " + std::to_string(memory.checked) +
                                  ", \"newest\": " + json_quote(memory.newest) +
                                  ", \"notes\": " + json_quote(memory.notes) +
                                  ", \"returned\": " + json_quote(memory.returned) + "}\n");
  if (!refused.empty()) {
    lucent::warn(kChannel, "{}", refused);
  }
}

} // namespace

// Outlives the Updater when a request is still open as the program ends.
struct Updater::Shared {
  explicit Shared(Options given) : options{std::move(given)} {
  }

  const Options options;
  std::atomic<bool> stop{false};

  mutable std::mutex mutex;
  std::condition_variable ended;
  bool working = false;
  Status status;
  Memory memory;

  // With the mutex held.
  void change(Step step) {
    status.step = step;
    status.error.clear();
    status.fraction = 0.0;
  }

  void set(Step step) {
    const std::scoped_lock lock{mutex};
    change(step);
  }

  void fail(const std::string &why) {
    if (stop) {
      return;
    }
    lucent::warn(kChannel, "{}", why);
    const std::scoped_lock lock{mutex};
    status.step = Step::Failed;
    status.error = why;
  }

  // Runs `work` on a thread of its own, one at a time. The status says so when this returns.
  template <typename Work>
  static void begin(const std::shared_ptr<Shared> &shared, Step step, Work work) {
    {
      const std::scoped_lock lock{shared->mutex};
      if (shared->working) {
        return;
      }
      shared->working = true;
      shared->change(step);
    }
    std::thread{[shared, work = std::move(work)] {
      work(*shared);
      const std::scoped_lock lock{shared->mutex};
      shared->working = false;
      shared->ended.notify_all();
    }}.detach();
  }

  // A small answer as text. Why there is none is in `error`.
  std::optional<std::string> fetch(const std::string &url, std::size_t limit,
                                   std::string &error) const {
    std::string body;
    const Answer answer = get({.url = url,
                               .body =
                                   [&body, limit](std::string_view part) {
                                     body += part;
                                     return body.size() <= limit;
                                   },
                               .stopped =
                                   [this] {
                                     return stop.load();
                                   }});
    if (body.size() > limit) {
      error = "the release service's answer is too long";
    } else if (!answer.error.empty()) {
      error = answer.error;
    } else if (answer.status != kOk) {
      error = status_meaning(answer.status);
    } else {
      return body;
    }
    return std::nullopt;
  }

  std::optional<Release> newest(std::string &error) const {
    const std::string url = options.api + "/repos/" + options.repository + "/releases/latest";
    const std::optional<std::string> json = fetch(url, kAnswerBytes, error);
    return json ? read_release(*json, downloads_of(options.api, options.repository), error)
                : std::nullopt;
  }

  // A list whose signature is right. Why there is none is in `error`.
  std::optional<std::string> signed_list(const std::string &url, const std::string &signature_url,
                                         std::string &error) const {
    std::optional<std::string> list = fetch(url, kListBytes, error);
    const std::optional<std::string> signature =
        list ? fetch(signature_url, kListBytes, error) : std::nullopt;
    if (!signature) {
      return std::nullopt;
    }
    error = check_signature(*list, *signature, options.keys);
    return error.empty() ? std::move(list) : std::nullopt;
  }

  // The newest version by its signed list alone, which costs none of the API's few requests.
  std::optional<std::string> newest_signed(std::string &error) const {
    const std::string url = newest_file(options.api, options.repository, kListName);
    const std::optional<std::string> list =
        signed_list(url, url + std::string{kSignatureSuffix}, error);
    return list ? listed_version(*list, options.product, error) : std::nullopt;
  }

  void check(bool quiet);
  void adopt(const std::string &version, const std::string &notes);
  void update();
  std::string download(const ReleaseFile &file, const Listed &listed, const fs::path &to);
};

void Updater::Shared::adopt(const std::string &version, const std::string &notes) {
  const bool newer = lucent::version::is_newer(version, options.version);
  status.step = newer ? Step::Available : Step::Current;
  status.newest = version;
  status.notes = newer ? notes : std::string{};
  status.error.clear();
}

void Updater::Shared::check(bool quiet) {
  std::string error;
  const std::optional<std::string> listed = newest_signed(error);
  if (!listed) {
    lucent::info(kChannel, "no signed list of the newest release: {}", error);
  }
  const bool newer = listed && lucent::version::is_newer(*listed, options.version);
  std::optional<Release> release;
  if (listed && !newer) {
    release = Release{.version = *listed, .notes = {}, .files = {}};
  } else {
    // Only the API has the notes.
    release = newest(error);
  }
  if (!release && newer && !stop) {
    // Told without them, and not kept: the next start asks again.
    lucent::info(kChannel, "version {} is out, without its notes: {}", *listed, error);
    const std::scoped_lock lock{mutex};
    adopt(*listed, {});
    if (quiet && memory.returned == *listed) {
      status.step = Step::Idle;
    }
    return;
  }
  if (!release) {
    if (!quiet) {
      fail(error);
      return;
    }
    if (!stop) {
      lucent::info(kChannel, "no answer about new versions: {}", error);
      set(Step::Idle);
    }
    return;
  }
  lucent::info(kChannel, "the newest version is {}; this is {}", release->version, options.version);
  const std::scoped_lock lock{mutex};
  adopt(release->version, release->notes);
  memory.checked = now();
  memory.newest = release->version;
  memory.notes = release->notes;
  if (!quiet) {
    memory.returned.clear();
  } else if (memory.returned == release->version) {
    status.step = Step::Idle;
  }
  keep(options.state_dir, memory);
}

std::string Updater::Shared::download(const ReleaseFile &file, const Listed &listed,
                                      const fs::path &to) {
  std::error_code ec;
  const fs::space_info room = fs::space(to.parent_path(), ec);
  if (!ec && room.available < listed.size + kSpareBytes) {
    return "there is not enough room on the disk";
  }
  std::ofstream out{to, std::ios::binary | std::ios::trunc};
  std::uint64_t arrived = 0;
  const Answer answer =
      get({.url = file.url,
           .body =
               [&](std::string_view part) {
                 arrived += part.size();
                 out.write(part.data(), static_cast<std::streamsize>(part.size()));
                 const std::scoped_lock lock{mutex};
                 status.fraction = static_cast<double>(arrived) / static_cast<double>(listed.size);
                 return out.good() && arrived <= listed.size;
               },
           .stopped =
               [this] {
                 return stop.load();
               }});
  out.close();
  if (!out) {
    return "the download cannot be written; is the disk full?";
  }
  if (arrived > listed.size) {
    return "the download is longer than the release says";
  }
  if (!answer.error.empty()) {
    return "the download broke off: " + answer.error;
  }
  if (answer.status != kOk) {
    return status_meaning(answer.status);
  }
  if (arrived != listed.size) {
    return "the download is shorter than the release says";
  }
  std::string error;
  const std::optional<lucent::content::Sha256> digest = lucent::content::sha256_file(to, error);
  if (!digest) {
    return error;
  }
  return lucent::content::sha256_hex(*digest) == listed.sha256
             ? std::string{}
             : "the download is damaged (its SHA-256 is wrong)";
}

void Updater::Shared::update() {
  const Copy copy = this_copy();
  std::string error;
  const std::optional<Release> release = newest(error);
  if (!release) {
    fail(error);
    return;
  }
  // Never an older one, whatever the check before this saw.
  if (!lucent::version::is_newer(release->version, options.version)) {
    const std::scoped_lock lock{mutex};
    adopt(release->version, {});
    return;
  }
  const ReleaseFile *file = release->find(options.asset);
  const std::string own_list = "self-update." + std::string{this_platform()} + ".json";
  const ReleaseFile *list = release->find(own_list);
  if (list == nullptr) {
    list = release->find(kListName);
  }
  const ReleaseFile *signature =
      list != nullptr ? release->find(list->name + std::string{kSignatureSuffix}) : nullptr;
  if (file == nullptr) {
    fail("version " + release->version + " has no package for this system");
    return;
  }
  if (list == nullptr || signature == nullptr) {
    fail("version " + release->version + " is not signed");
    return;
  }
  const std::optional<std::string> list_text = signed_list(list->url, signature->url, error);
  if (!list_text) {
    fail(error);
    return;
  }
  const std::optional<Listed> listed = find_package(*list_text,
                                                    {.product = options.product,
                                                     .version = release->version,
                                                     .platform = this_platform(),
                                                     .asset = options.asset},
                                                    error);
  if (!listed) {
    fail(error);
    return;
  }
  if (file->sha256 != listed->sha256 || file->size != listed->size) {
    fail("the package on GitHub is not the one that was signed");
    return;
  }

  if (const std::string refused = make_work(copy.work); !refused.empty()) {
    fail(refused);
    return;
  }
  std::optional<Lock> held = Lock::take(copy.work);
  if (!held) {
    fail("another running copy is being updated");
    return;
  }
  const fs::path package = copy.work / "package";
  std::string refused = download(*file, *listed, package);
  if (refused.empty()) {
    lucent::info(kChannel, "{} {} arrived and is the signed one", options.asset, release->version);
    set(Step::Preparing);
    refused = prepare(copy, {.file = package,
                             .from = options.version,
                             .to = release->version,
                             .program = options.program});
  }
  if (!refused.empty() || stop) {
    held.reset();
    remove_work(copy.work);
    fail(refused);
    return;
  }
  {
    ProcessState &process = process_state();
    const std::scoped_lock lock{process.mutex};
    process.ready = std::move(held);
  }
  set(Step::Ready);
}

Updater::Updater(Options options) : shared_{std::make_shared<Shared>(std::move(options))} {
  Shared &shared = *shared_;
  const Copy copy = this_copy();
  shared.memory = remember(shared.options.state_dir);
  lucent::info(kChannel, "{}", shared.options.release_build.words());
  Status &status = shared.status;
  if (!shared.options.release_build) {
    status.not_installable = "this is a developer build";
  } else if (started_by_launcher()) {
    status.not_installable = "the launcher brings new versions";
  } else if (shared.options.keys.empty()) {
    status.not_installable = "this build has no key to check a release with";
  } else {
    status.not_installable = copy.fixed;
  }
  status.installable = status.not_installable.empty();
  status.returned_from = process_state().returned_from;
  if (!status.returned_from.empty()) {
    shared.memory.returned = status.returned_from;
    keep(shared.options.state_dir, shared.memory);
  }
}

Updater::~Updater() {
  shared_->stop = true;
  std::unique_lock lock{shared_->mutex};
  shared_->ended.wait_for(lock, kGoodbye, [this] {
    return !shared_->working;
  });
}

void Updater::check_quietly() {
  Shared &shared = *shared_;
  if (!shared.options.release_build || started_by_launcher()) {
    return;
  }
  {
    const std::scoped_lock lock{shared.mutex};
    const std::int64_t age = now() - shared.memory.checked;
    if (age >= 0 && age < kDay && !shared.memory.newest.empty()) {
      if (shared.memory.newest != shared.memory.returned) {
        shared.adopt(shared.memory.newest, shared.memory.notes);
      }
      return;
    }
  }
  Shared::begin(shared_, Step::Checking, [](Shared &own) {
    own.check(true);
  });
}

void Updater::check_now() {
  if (status().step == Step::Ready) {
    return;
  }
  Shared::begin(shared_, Step::Checking, [](Shared &own) {
    own.check(false);
  });
}

void Updater::update() {
  const Status now = status();
  if (!now.installable || now.newest.empty() ||
      (now.step != Step::Available && now.step != Step::Failed)) {
    return;
  }
  Shared::begin(shared_, Step::Downloading, [](Shared &own) {
    own.update();
  });
}

void Updater::restart_when_closed() {
  if (status().step == Step::Ready) {
#ifdef __ANDROID__
    if (const std::string refused = hand_over(this_copy()); !refused.empty()) {
      shared_->fail(refused);
    }
    return;
#endif
    ProcessState &process = process_state();
    const std::scoped_lock lock{process.mutex};
    process.restart = true;
  }
}

Status Updater::status() const {
#ifdef __ANDROID__
  bool handed_over = false;
  {
    const std::scoped_lock lock{shared_->mutex};
    handed_over = shared_->status.step == Step::Ready;
  }
  if (const std::string refused = handed_over ? handed_back() : std::string{}; !refused.empty()) {
    shared_->fail(refused);
  }
#endif
  const std::scoped_lock lock{shared_->mutex};
  return shared_->status;
}

} // namespace self_update
