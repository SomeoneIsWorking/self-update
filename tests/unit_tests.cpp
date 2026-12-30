#include "record.h"
#include "release.h"
#include "signature.h"
#include "self_update/transport.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void expect(bool holds, const char *what) {
  if (!holds) {
    std::cerr << "FAILED: " << what << "\n";
    ++failures;
  }
}

constexpr std::string_view kDownloads = "https://github.com/me/app/releases/download/";

std::string release(
    const std::string &extra, const std::string &tag = "v1.2.3",
    const std::string &url = "https://github.com/me/app/releases/download/v1.2.3/App.AppImage") {
  return "{" + extra + "\"tag_name\": \"" + tag +
         "\", \"body\": \"**Bold.**\\n\\n## Fixed\\n\\n- A [link](https://x.y) and `code`\\n\\n| "
         "System | File |\\n| --- | --- |\\n\", "
         "\"assets\": [{\"name\": \"App.AppImage\", \"size\": 12, \"digest\": \"sha256:" +
         std::string(64, 'A') + "\", \"browser_download_url\": \"" + url + "\"}]}";
}

void test_release() {
  std::string error;
  const auto good = self_update::read_release(release(""), kDownloads, error);
  expect(good && good->version == "1.2.3", "a release is read");
  expect(good && good->notes == "Bold.\n- A link and code\n", "its notes are plain");
  const self_update::ReleaseFile *file = good ? good->find("App.AppImage") : nullptr;
  expect(file != nullptr && file->size == 12 && file->sha256 == std::string(64, 'a'),
         "its file is read");
  expect(good && !good->find("App.AppImage.zsync"), "only the exact name is found");
  expect(!self_update::read_release(release("\"draft\": true, "), kDownloads, error),
         "a draft does not count");
  expect(!self_update::read_release(release("\"prerelease\": true, "), kDownloads, error),
         "a pre-release does not count");
  expect(!self_update::read_release(release("", "newest"), kDownloads, error),
         "a tag that is no version is refused");
  expect(!self_update::read_release(release("", "v1.2.3", "https://evil.example/App.AppImage"),
                                    kDownloads, error),
         "a file from elsewhere is refused");
  expect(!self_update::read_release("<html>", kDownloads, error), "a page is no release");
}

void test_newest_file() {
  using self_update::newest_file;
  expect(newest_file("https://api.github.com", "me/app", "self-update.json") ==
             "https://github.com/me/app/releases/latest/download/self-update.json",
         "the newest list is on the download site, not the API");
  std::string error;
  const auto version = [&error](const std::string &text) {
    return self_update::listed_version(
        R"({"format": 1, "product": "App", "version": ")" + text + "\"}", "App", error);
  };
  expect(version("1.2.3") == "1.2.3", "a list names its version");
  expect(!version("newest"), "a list without a real version says nothing");
}

void test_next_step() {
  using self_update::Next;
  using self_update::next_step;
  self_update::Record record;
  record.from = "1.0.0";
  record.to = "1.1.0";
  expect(next_step({}, "1.0.0") == Next::Clean, "nothing under way");
  expect(next_step(record, "1.0.0") == Next::Clean, "cut off before anything was replaced");
  expect(next_step(record, "1.1.0") == Next::Watch, "the first start");
  record.starts = 1;
  expect(next_step(record, "1.1.0") == Next::GoBack, "the second start without a sign");
  record.replacing = true;
  expect(next_step(record, "1.0.0") == Next::Restore, "cut off between two files");
  expect(next_step(record, "2.0.0") == Next::Clean, "another version was put there by hand");
}

void test_addresses() {
  const auto refused = [](const char *url) {
    const self_update::Answer answer = self_update::get({.url = url,
                                                         .body =
                                                             [](std::string_view) {
                                                               return true;
                                                             },
                                                         .stopped =
                                                             [] {
                                                               return false;
                                                             }});
    return answer.status == 0 && !answer.error.empty();
  };
  expect(refused("http://example.com/"), "plain http is refused");
  expect(refused("file:///etc/passwd"), "a file is no address");
}

} // namespace

int main() {
  test_release();
  test_newest_file();
  test_next_step();
  test_addresses();
  std::cout << (failures == 0 ? "unit tests passed\n" : "unit tests failed\n");
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
