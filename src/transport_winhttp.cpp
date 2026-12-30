// WinHTTP, the system's own client: no library to pack, and the system's certificates.
#include "self_update/transport.h"

#include "lucent/url.h"
#include "windows_text.h"

#include <windows.h>

#include <winhttp.h>

#include <array>
#include <optional>

namespace self_update::transport {
namespace {

constexpr int kTimeoutMilliseconds = 10000;

class Handle {
public:
  explicit Handle(HINTERNET handle) : handle_{handle} {
  }
  ~Handle() {
    if (handle_ != nullptr) {
      WinHttpCloseHandle(handle_);
    }
  }
  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;
  Handle(Handle &&) = delete;
  Handle &operator=(Handle &&) = delete;
  [[nodiscard]] HINTERNET get() const {
    return handle_;
  }

private:
  HINTERNET handle_;
};

Answer failed(int status, const char *what) {
  return {.status = status, .error = what};
}

} // namespace

// WinHTTP follows redirects by itself and, by its default rule, never from https to http.
Answer perform(const Request &request, bool plain) {
  const std::optional<lucent::net::Url> url = lucent::net::parse_url(request.url);
  if (!url) {
    return failed(0, "the address cannot be read");
  }
  const Handle session{WinHttpOpen(L"self-update", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
  if (session.get() == nullptr) {
    return failed(0, "could not open an HTTP session");
  }
  WinHttpSetTimeouts(session.get(), kTimeoutMilliseconds, kTimeoutMilliseconds,
                     kTimeoutMilliseconds, kTimeoutMilliseconds);
  const Handle connection{WinHttpConnect(session.get(), wide(url->host).c_str(), url->port, 0)};
  if (connection.get() == nullptr) {
    return failed(0, "could not reach the release service");
  }
  const Handle call{WinHttpOpenRequest(connection.get(), L"GET", wide(url->target).c_str(), nullptr,
                                       WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       plain ? 0 : WINHTTP_FLAG_SECURE)};
  if (call.get() == nullptr) {
    return failed(0, "could not build the request");
  }
  const std::wstring range =
      request.from == 0 ? std::wstring{} : L"Range: bytes=" + std::to_wstring(request.from) + L"-";
  if (!range.empty() && WinHttpAddRequestHeaders(call.get(), range.c_str(), static_cast<DWORD>(-1),
                                                 WINHTTP_ADDREQ_FLAG_ADD) == FALSE) {
    return failed(0, "could not build the request");
  }
  if (WinHttpSendRequest(call.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0,
                         0, 0) == FALSE ||
      WinHttpReceiveResponse(call.get(), nullptr) == FALSE) {
    return failed(0, "could not reach the network");
  }
  DWORD status = 0;
  DWORD size = sizeof status;
  if (WinHttpQueryHeaders(call.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                          WINHTTP_NO_HEADER_INDEX) == FALSE) {
    return failed(0, "the release service did not answer");
  }
  const int answered = static_cast<int>(status);
  if (answered != body_status(request)) {
    return {.status = answered, .error = {}};
  }
  std::array<char, 65536> buffer{};
  for (;;) {
    if (request.stopped()) {
      return failed(answered, "stopped");
    }
    DWORD received = 0;
    if (WinHttpReadData(call.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &received) ==
        FALSE) {
      return failed(answered, "the connection was lost");
    }
    if (received == 0) {
      return {.status = answered, .error = {}};
    }
    if (!request.body({buffer.data(), received})) {
      return failed(answered, "stopped");
    }
  }
}

} // namespace self_update::transport
