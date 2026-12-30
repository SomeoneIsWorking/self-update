// transport.h — one GET over the system's own HTTP client: libcurl, or WinHTTP on Windows.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace self_update {

struct Request {
  std::string url;
  // Takes the body as it arrives; false ends the request. Only called for a body_status() answer.
  std::function<bool(std::string_view)> body;
  // Asked several times a second; true ends the request.
  std::function<bool()> stopped;
  // The first byte wanted, to go on with a download that ended early. A server that cannot answers
  // 200 with the whole file, and the body is not taken then.
  std::uint64_t from = 0;
};

// The HTTP status whose body the request takes: 206 (partial content) when it goes on, else 200.
constexpr int body_status(const Request &request) {
  return request.from == 0 ? 200 : 206;
}

struct Answer {
  int status = 0; // the HTTP status, 0 when none arrived
  std::string error;
};

// Follows redirects. Only https, redirects included; plain http is refused by get() unless it goes
// to this computer itself.
Answer get(const Request &request);

// What a status other than 200 means to the player.
std::string status_meaning(int status);

namespace transport {
// The platform's client, for an address get() has let through. `plain` allows http.
Answer perform(const Request &request, bool plain);
} // namespace transport

} // namespace self_update
