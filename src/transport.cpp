#include "self_update/transport.h"

#include "lucent/url.h"

#include <optional>

namespace self_update {

Answer get(const Request &request) {
  const std::optional<lucent::net::Url> url = lucent::net::parse_url(request.url);
  if (!url) {
    return {.status = 0, .error = "the address cannot be read"};
  }
  const bool plain = url->scheme == "http" && url->host == "127.0.0.1";
  if (url->scheme != "https" && !plain) {
    return {.status = 0, .error = "the address is not https"};
  }
  return transport::perform(request, plain);
}

std::string status_meaning(int status) {
  // GitHub's limit for one address without a login, which clears within the hour.
  if (status == 403 || status == 429) {
    return "GitHub's hourly limit for this network is used up, try again later";
  }
  return "GitHub answered HTTP " + std::to_string(status);
}

} // namespace self_update
