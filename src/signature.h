// signature.h — the signed list of a release's packages: minisign's format, checked with
// Monocypher. The keys are the project's own and never on GitHub.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace self_update {

// Release files beside the packages. A package that joined the release later has a list of its own,
// self-update.PLATFORM.json, so that the first list never changes while others read it.
inline constexpr std::string_view kListName = "self-update.json";
inline constexpr std::string_view kSignatureSuffix = ".minisig";

// Whether `signature` (a .minisig file) signs `text` with one of `keys`, each a public key as
// minisign prints it. Why not, else empty.
std::string check_signature(std::string_view text, std::string_view signature,
                            const std::vector<std::string> &keys);

// The version a signed list of this product is for.
std::optional<std::string> listed_version(std::string_view list, std::string_view product,
                                          std::string &error);

struct Wanted {
  std::string_view product;
  std::string_view version;
  std::string_view platform;
  std::string_view asset;
};

struct Listed {
  std::uint64_t size = 0;
  std::string sha256;
};

// The entry of a signed list for exactly this product, version, platform and package.
std::optional<Listed> find_package(std::string_view list, const Wanted &wanted, std::string &error);

// The platform this program is built for, as lists name it: "linux-x86_64".
std::string_view this_platform();

} // namespace self_update
