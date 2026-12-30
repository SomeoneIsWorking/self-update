// Android's own HTTP client, through Transport.java.
#include "android_java.h"
#include "self_update/transport.h"

#include <vector>

namespace self_update::transport {
namespace {

const Request &request_of(jlong request) {
  return *reinterpret_cast<const Request *>(request);
}

jboolean body(JNIEnv *env, jclass /*owner*/, jlong request, jbyteArray data, jint length) {
  std::vector<char> part(static_cast<std::size_t>(length));
  env->GetByteArrayRegion(data, 0, length, reinterpret_cast<jbyte *>(part.data()));
  return request_of(request).body({part.data(), part.size()}) ? JNI_TRUE : JNI_FALSE;
}

jboolean stopped(JNIEnv * /*env*/, jclass /*owner*/, jlong request) {
  return request_of(request).stopped() ? JNI_TRUE : JNI_FALSE;
}

} // namespace

Answer perform(const Request &request, bool plain) {
  const android::Java java;
  JNIEnv *env = java.env();
  jclass owner = android::classes().transport;
  if (env == nullptr || owner == nullptr) {
    return {.status = 0, .error = "the app has no way to ask"};
  }
  // Named by hand: a library's functions are found by name only when nothing strips them.
  const JNINativeMethod natives[] = {
      {"body", "(J[BI)Z", reinterpret_cast<void *>(body)},
      {"stopped", "(J)Z", reinterpret_cast<void *>(stopped)},
  };
  env->RegisterNatives(owner, natives, std::size(natives));
  const jmethodID get = env->GetStaticMethodID(
      owner, "get", "(Ljava/lang/String;ZJJ)Lio/github/someoneisworking/selfupdate/Transport;");
  jobject answer =
      env->CallStaticObjectMethod(owner, get, java.text(request.url), plain ? JNI_TRUE : JNI_FALSE,
                                  static_cast<jlong>(request.from), reinterpret_cast<jlong>(&request));
  if (env->ExceptionCheck() == JNI_TRUE || answer == nullptr) {
    env->ExceptionClear();
    return {.status = 0, .error = "Android could not ask"};
  }
  return {.status = env->GetIntField(answer, env->GetFieldID(owner, "status", "I")),
          .error = java.text(
              env->GetObjectField(answer, env->GetFieldID(owner, "error", "Ljava/lang/String;")))};
}

} // namespace self_update::transport
