// The system's libcurl, loaded when the first request is made. Linked in, the program would not
// start where it is missing (Benefactor's issue 0064); without it a check says that it cannot run.
#include "self_update/transport.h"

#include <dlfcn.h>

#include <array>
#include <cstddef>

namespace self_update::transport {
namespace {

// The few names of curl/curl.h used here. libcurl keeps their values and the calls' signatures for
// as long as the library is called libcurl.so.4.
struct CurlHandle;
enum Option : int {
  kFollowLocation = 52,
  kMaxRedirects = 68,
  kNoProgress = 43,
  kNoSignal = 99,
  kConnectTimeout = 78,
  kLowSpeedLimit = 19,
  kLowSpeedTime = 20,
  kProtocols = 181,
  kRedirectProtocols = 182,
  kWriteData = 10001,
  kUrl = 10002,
  kUserAgent = 10018,
  kProgressData = 10057,
  kWriteFunction = 20011,
  kProgressFunction = 20219,
  kResumeFrom = 30116,
};
constexpr int kResponseCode = 0x200002;
constexpr long kHttpsOnly = 2;
constexpr long kHttpToo = 3;

// Given up when nothing answers for this long, or less than this many bytes a second arrive for it.
constexpr long kConnectSeconds = 10;
constexpr long kStallSeconds = 20;
constexpr long kStallBytes = 200;
constexpr long kRedirects = 5;

struct Curl {
  CurlHandle *(*easy_init)() = nullptr;
  int (*easy_setopt)(CurlHandle *, int, ...) = nullptr;
  int (*easy_perform)(CurlHandle *) = nullptr;
  int (*easy_getinfo)(CurlHandle *, int, ...) = nullptr;
  void (*easy_cleanup)(CurlHandle *) = nullptr;
  const char *(*easy_strerror)(int) = nullptr;
  bool loaded = false;
};

template <typename Function> bool find(void *library, const char *name, Function &function) {
  function = reinterpret_cast<Function>(dlsym(library, name));
  return function != nullptr;
}

// The library stays loaded: a thread may still be in it when the program ends.
Curl load() {
#ifdef __APPLE__
  constexpr std::array kNames = {"/usr/lib/libcurl.4.dylib"};
#else
  // Debian and Ubuntu keep a second build of it under the other name.
  constexpr std::array kNames = {"libcurl.so.4", "libcurl-gnutls.so.4"};
#endif
  Curl curl;
  for (const char *name : kNames) {
    void *library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    curl.loaded = library != nullptr && find(library, "curl_easy_init", curl.easy_init) &&
                  find(library, "curl_easy_setopt", curl.easy_setopt) &&
                  find(library, "curl_easy_perform", curl.easy_perform) &&
                  find(library, "curl_easy_getinfo", curl.easy_getinfo) &&
                  find(library, "curl_easy_cleanup", curl.easy_cleanup) &&
                  find(library, "curl_easy_strerror", curl.easy_strerror);
    if (curl.loaded) {
      break;
    }
  }
  return curl;
}

struct Transfer {
  const Curl &curl;
  CurlHandle *handle;
  const Request &request;
};

std::size_t take(char *data, std::size_t size, std::size_t count, void *user) {
  const Transfer &transfer = *static_cast<Transfer *>(user);
  long status = 0;
  transfer.curl.easy_getinfo(transfer.handle, kResponseCode, &status);
  const std::size_t bytes = size * count;
  if (status != body_status(transfer.request)) {
    return bytes;
  }
  return transfer.request.body({data, bytes}) ? bytes : 0;
}

int progress(void *user, std::int64_t /*total*/, std::int64_t /*now*/, std::int64_t /*up_total*/,
             std::int64_t /*up_now*/) {
  return static_cast<Transfer *>(user)->request.stopped() ? 1 : 0;
}

} // namespace

Answer perform(const Request &request, bool plain) {
  static const Curl curl = load();
  if (!curl.loaded) {
    return {.status = 0, .error = "this system has no libcurl"};
  }
  CurlHandle *handle = curl.easy_init();
  if (handle == nullptr) {
    return {.status = 0, .error = "could not start an HTTP request"};
  }
  Transfer transfer{curl, handle, request};
  const long protocols = plain ? kHttpToo : kHttpsOnly;
  curl.easy_setopt(handle, kUrl, request.url.c_str());
  curl.easy_setopt(handle, kProtocols, protocols);
  curl.easy_setopt(handle, kRedirectProtocols, protocols);
  curl.easy_setopt(handle, kFollowLocation, 1L);
  curl.easy_setopt(handle, kMaxRedirects, kRedirects);
  if (request.from != 0) {
    curl.easy_setopt(handle, kResumeFrom, static_cast<std::int64_t>(request.from));
  }
  curl.easy_setopt(handle, kConnectTimeout, kConnectSeconds);
  curl.easy_setopt(handle, kLowSpeedLimit, kStallBytes);
  curl.easy_setopt(handle, kLowSpeedTime, kStallSeconds);
  curl.easy_setopt(handle, kNoSignal, 1L); // the program's other threads share the process
  curl.easy_setopt(handle, kUserAgent, "self-update");
  curl.easy_setopt(handle, kWriteFunction, take);
  curl.easy_setopt(handle, kWriteData, &transfer);
  curl.easy_setopt(handle, kNoProgress, 0L);
  curl.easy_setopt(handle, kProgressFunction, progress);
  curl.easy_setopt(handle, kProgressData, &transfer);
  const int result = curl.easy_perform(handle);
  long status = 0;
  curl.easy_getinfo(handle, kResponseCode, &status);
  curl.easy_cleanup(handle);
  return {.status = static_cast<int>(status),
          .error = result == 0 ? std::string{} : std::string{curl.easy_strerror(result)}};
}

} // namespace self_update::transport
