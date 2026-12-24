#include "release.h"

#include "lucent/json.h"
#include "lucent/text.h"
#include "lucent/version.h"

#include <algorithm>
#include <utility>

namespace self_update {
namespace {

constexpr std::string_view kGitHubApi = "https://api.github.com";
constexpr std::string_view kGitHub = "https://github.com";
constexpr std::string_view kDigestPrefix = "sha256:";
constexpr std::size_t kSha256Digits = 64;
constexpr std::size_t kNoteLines = 8;
constexpr std::size_t kNoteBytes = 700;

std::string text_of(const lucent::json::Value &object, std::string_view key) {
  const lucent::json::Value *value = object.find(key);
  const std::string *text = value != nullptr ? value->string() : nullptr;
  return text != nullptr ? *text : std::string{};
}

bool flag_of(const lucent::json::Value &object, std::string_view key) {
  const lucent::json::Value *value = object.find(key);
  const bool *flag = value != nullptr ? value->boolean() : nullptr;
  return flag != nullptr && *flag;
}

// The releases of a repository, on the site that belongs to the service at `api`.
std::string releases_of(std::string_view api, std::string_view repository) {
  const std::string_view site = api == kGitHubApi ? kGitHub : api;
  return std::string{site} + "/" + std::string{repository} + "/releases/";
}

std::string digest_of(const lucent::json::Value &package) {
  std::string digest = text_of(package, "digest");
  if (!digest.starts_with(kDigestPrefix)) {
    return {};
  }
  digest = lucent::text::ascii_lower(digest.substr(kDigestPrefix.size()));
  const bool whole = digest.size() == kSha256Digits &&
                     digest.find_first_not_of("0123456789abcdef") == std::string::npos;
  return whole ? digest : std::string{};
}

// Emphasis, code marks and link addresses dropped; a link keeps its words.
std::string plain_line(std::string_view line) {
  std::string plain;
  for (std::size_t at = 0; at < line.size(); ++at) {
    const char c = line[at];
    if (c == '*' || c == '`' || c == '[') {
      continue;
    }
    if (c == ']') {
      if (at + 1 < line.size() && line[at + 1] == '(') {
        const std::size_t end = line.find(')', at);
        at = end == std::string_view::npos ? line.size() : end;
      }
      continue;
    }
    plain += c;
  }
  return plain;
}

} // namespace

std::string downloads_of(std::string_view api, std::string_view repository) {
  return releases_of(api, repository) + "download/";
}

std::string newest_file(std::string_view api, std::string_view repository, std::string_view name) {
  return releases_of(api, repository) + "latest/download/" + std::string{name};
}

std::string plain_notes(std::string_view markdown) {
  std::string notes;
  std::size_t lines = 0;
  while (!markdown.empty() && lines < kNoteLines) {
    const std::size_t end = markdown.find('\n');
    std::string_view line = lucent::text::trim(markdown.substr(0, end));
    markdown.remove_prefix(end == std::string_view::npos ? markdown.size() : end + 1);
    const bool item = line.starts_with("- ") || line.starts_with("* ");
    if (item) {
      line.remove_prefix(2);
    }
    // Headings and rules only order a page, and tables and pictures need its width.
    if (line.empty() || line.starts_with('#') || line.starts_with("---") || line.starts_with('|') ||
        line.starts_with("![") || line.starts_with('<')) {
      continue;
    }
    const std::string plain = (item ? "- " : "") + plain_line(line) + '\n';
    if (notes.size() + plain.size() > kNoteBytes) {
      break;
    }
    notes += plain;
    ++lines;
  }
  return notes;
}

const ReleaseFile *Release::find(std::string_view name) const {
  const auto found = std::ranges::find(files, name, &ReleaseFile::name);
  return found != files.end() ? &*found : nullptr;
}

std::optional<Release> read_release(std::string_view json, std::string_view downloads,
                                    std::string &error) {
  const std::optional<lucent::json::Value> document = lucent::json::parse(json, error);
  if (!document) {
    error = "the release service sent something else than a release";
    return std::nullopt;
  }
  if (flag_of(*document, "draft") || flag_of(*document, "prerelease")) {
    error = "the newest release is not a finished one";
    return std::nullopt;
  }
  const std::string tag = text_of(*document, "tag_name");
  if (!lucent::version::parse(tag)) {
    error = "the newest release's tag is not a version";
    return std::nullopt;
  }
  Release release;
  release.version = tag.starts_with('v') ? tag.substr(1) : tag;
  release.notes = plain_notes(text_of(*document, "body"));
  const lucent::json::Value *packages = document->find("assets");
  if (packages == nullptr || packages->array() == nullptr) {
    return release;
  }
  for (const lucent::json::Value &package : *packages->array()) {
    ReleaseFile file{.name = text_of(package, "name"),
                     .url = text_of(package, "browser_download_url"),
                     .size = 0,
                     .sha256 = digest_of(package)};
    if (file.url != std::string{downloads} + tag + "/" + file.name) {
      error = "a package's address is not this project's";
      return std::nullopt;
    }
    const lucent::json::Value *size = package.find("size");
    const std::optional<std::int64_t> bytes = size != nullptr ? size->integer() : std::nullopt;
    file.size = bytes && *bytes > 0 ? static_cast<std::uint64_t>(*bytes) : 0;
    release.files.push_back(std::move(file));
  }
  return release;
}

} // namespace self_update
