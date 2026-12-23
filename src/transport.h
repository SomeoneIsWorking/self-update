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
  // Takes the body as it arrives; false ends the request. Only called for a 200 answer.
  std::function<bool(std::string_view)> body;
  // Asked several times a second; true ends the request.
  std::function<bool()> stopped;
};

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
