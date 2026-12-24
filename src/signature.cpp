#include "signature.h"

#include "lucent/json.h"
#include "lucent/text.h"
#include "lucent/version.h"

#include "monocypher-ed25519.h"
#include "monocypher.h"

#include <algorithm>
#include <array>
#include <span>

namespace self_update {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kAlgorithm = 2;
constexpr std::size_t kKeyId = 8;
constexpr std::size_t kHead = kAlgorithm + kKeyId;
constexpr std::size_t kPublicKey = 32;
constexpr std::size_t kSignature = 64;
constexpr std::size_t kHash = 64;
constexpr std::size_t kSha256Digits = 64;
constexpr std::string_view kTrusted = "trusted comment: ";
constexpr std::int64_t kListFormat = 1;

// Standard base64 with its padding; nothing for anything else.
std::optional<Bytes> from_base64(std::string_view text) {
  constexpr std::string_view kDigits =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (text.empty() || text.size() % 4 != 0) {
    return std::nullopt;
  }
  const std::size_t padding = text.ends_with("==") ? 2 : (text.ends_with('=') ? 1 : 0);
  text.remove_suffix(padding);
  Bytes bytes;
  std::uint32_t bits = 0;
  unsigned held = 0;
  for (const char c : text) {
    const std::size_t digit = kDigits.find(c);
    if (digit == std::string_view::npos) {
      return std::nullopt;
    }
    bits = (bits << 6U) | static_cast<std::uint32_t>(digit);
    held += 6;
    if (held >= 8) {
      held -= 8;
      bytes.push_back(static_cast<std::uint8_t>((bits >> held) & 0xFFU));
    }
  }
  return bytes;
}

std::string_view take_line(std::string_view &text) {
  const std::size_t end = text.find('\n');
  std::string_view line = text.substr(0, end);
  text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
  if (line.ends_with('\r')) {
    line.remove_suffix(1);
  }
  return line;
}

bool signs(std::span<const std::uint8_t> signature, std::span<const std::uint8_t> key,
           std::span<const std::uint8_t> message) {
  return crypto_ed25519_check(signature.data(), key.data(), message.data(), message.size()) == 0;
}

std::string text_of(const lucent::json::Value &object, std::string_view key) {
  const lucent::json::Value *value = object.find(key);
  const std::string *text = value != nullptr ? value->string() : nullptr;
  return text != nullptr ? *text : std::string{};
}

std::int64_t number_of(const lucent::json::Value &object, std::string_view key) {
  const lucent::json::Value *value = object.find(key);
  return value != nullptr ? value->integer().value_or(0) : 0;
}

// The list, when it is one for this product.
std::optional<lucent::json::Value> read_list(std::string_view list, std::string_view product,
                                             std::string &error) {
  std::optional<lucent::json::Value> document = lucent::json::parse(list, error);
  if (!document || number_of(*document, "format") != kListFormat) {
    error = "the release's signed list cannot be read";
    return std::nullopt;
  }
  if (text_of(*document, "product") != product) {
    error = "the release's signed list is for another program";
    return std::nullopt;
  }
  return document;
}

} // namespace

std::string check_signature(std::string_view text, std::string_view signature,
                            const std::vector<std::string> &keys) {
  take_line(signature); // the untrusted comment
  const std::optional<Bytes> signed_part = from_base64(take_line(signature));
  std::string_view comment = take_line(signature);
  const std::optional<Bytes> comment_part = from_base64(take_line(signature));
  // "ED": the signature is over the file's BLAKE2b hash, minisign's only form today.
  if (!signed_part || signed_part->size() != kHead + kSignature || (*signed_part)[0] != 'E' ||
      (*signed_part)[1] != 'D' || !comment.starts_with(kTrusted) || !comment_part ||
      comment_part->size() != kSignature) {
    return "the release's signature cannot be read";
  }
  comment.remove_prefix(kTrusted.size());
  const std::span<const std::uint8_t> parts{*signed_part};
  const std::span<const std::uint8_t> id = parts.subspan(kAlgorithm, kKeyId);
  const std::span<const std::uint8_t> sealed = parts.subspan(kHead);

  std::array<std::uint8_t, kHash> hash{};
  crypto_blake2b(hash.data(), hash.size(), reinterpret_cast<const std::uint8_t *>(text.data()),
                 text.size());
  Bytes commented{sealed.begin(), sealed.end()};
  commented.insert(commented.end(), comment.begin(), comment.end());

  for (const std::string &printed : keys) {
    const std::optional<Bytes> key = from_base64(printed);
    if (!key || key->size() != kHead + kPublicKey ||
        !std::ranges::equal(std::span{*key}.subspan(kAlgorithm, kKeyId), id)) {
      continue;
    }
    const std::span<const std::uint8_t> point = std::span{*key}.subspan(kHead);
    if (signs(sealed, point, hash) && signs(*comment_part, point, commented)) {
      return {};
    }
    return "the release's signature is wrong";
  }
  return "the release is not signed with this project's key";
}

std::optional<std::string> listed_version(std::string_view list, std::string_view product,
                                          std::string &error) {
  const std::optional<lucent::json::Value> document = read_list(list, product, error);
  if (!document) {
    return std::nullopt;
  }
  std::string version = text_of(*document, "version");
  if (!lucent::version::parse(version)) {
    error = "the release's signed list names no version";
    return std::nullopt;
  }
  return version;
}

std::optional<Listed> find_package(std::string_view list, const Wanted &wanted,
                                   std::string &error) {
  const std::optional<lucent::json::Value> document = read_list(list, wanted.product, error);
  if (!document) {
    return std::nullopt;
  }
  if (text_of(*document, "version") != wanted.version) {
    error = "the release's signed list is for another version";
    return std::nullopt;
  }
  const lucent::json::Value *packages = document->find("packages");
  if (packages != nullptr && packages->array() != nullptr) {
    for (const lucent::json::Value &package : *packages->array()) {
      if (text_of(package, "platform") != wanted.platform ||
          text_of(package, "name") != wanted.asset) {
        continue;
      }
      const std::int64_t size = number_of(package, "size");
      std::string sha256 = text_of(package, "sha256");
      if (size > 0 && sha256.size() == kSha256Digits) {
        return Listed{.size = static_cast<std::uint64_t>(size), .sha256 = std::move(sha256)};
      }
    }
  }
  error = "the release's signed list has no package for this system";
  return std::nullopt;
}

std::string_view this_platform() {
#if defined(__ANDROID__)
#define SELF_UPDATE_SYSTEM "android-"
#elif defined(__linux__)
#define SELF_UPDATE_SYSTEM "linux-"
#elif defined(_WIN32)
#define SELF_UPDATE_SYSTEM "windows-"
#elif defined(__APPLE__)
#define SELF_UPDATE_SYSTEM "macos-"
#else
#define SELF_UPDATE_SYSTEM "other-"
#endif
#if defined(__x86_64__) || defined(_M_X64)
  return SELF_UPDATE_SYSTEM "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
  return SELF_UPDATE_SYSTEM "arm64";
#else
  return SELF_UPDATE_SYSTEM "other";
#endif
}

} // namespace self_update
