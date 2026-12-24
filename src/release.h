// release.h — GitHub's answer about the newest release.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace self_update {

struct ReleaseFile {
  std::string name;
  std::string url;
  std::uint64_t size = 0;
  // GitHub's own digest; empty when it gives none.
  std::string sha256;
};

struct Release {
  std::string version; // "1.2.3", without the tag's "v"
  std::string notes;
  std::vector<ReleaseFile> files;

  // Null when the release has no file of that name.
  [[nodiscard]] const ReleaseFile *find(std::string_view name) const;
};

// The release JSON. A draft, a pre-release, a tag that is not a version, and a file whose address
// is not `downloads`/tag/name are errors.
std::optional<Release> read_release(std::string_view json, std::string_view downloads,
                                    std::string &error);

// Where a repository's packages are downloaded from, for the service at `api`.
std::string downloads_of(std::string_view api, std::string_view repository);

// The address of a file of the newest release, whichever that is. GitHub does not count it against
// the 60 requests an hour that its API answers one network.
std::string newest_file(std::string_view api, std::string_view repository, std::string_view name);

// The start of Markdown release notes as plain lines, for a menu.
std::string plain_notes(std::string_view markdown);

} // namespace self_update
