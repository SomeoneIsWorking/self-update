// android_java.h — the module's Java classes, called from any thread.
#pragma once

#include <jni.h>

#include <string>

namespace self_update::android {

// This thread's JNI environment, attached for as long as the object lives when it was not yet.
// References made through it go with it.
class Java {
public:
  Java();
  ~Java();
  Java(const Java &) = delete;
  Java &operator=(const Java &) = delete;
  Java(Java &&) = delete;
  Java &operator=(Java &&) = delete;

  // Null before attach_android().
  [[nodiscard]] JNIEnv *env() const {
    return env_;
  }
  [[nodiscard]] jstring text(const std::string &value) const;
  // Empty for null.
  [[nodiscard]] std::string text(jobject value) const;
  // The result of a static method that gives a String. A Java exception's words when it threw.
  std::string call(jclass owner, const char *method, const char *signature, ...) const;

private:
  JNIEnv *env_ = nullptr;
  bool attached_ = false;
};

struct Classes {
  jobject activity = nullptr;
  jclass installer = nullptr;
  jclass transport = nullptr;
  std::string cache; // the app's own folder for files it can lose
};

// Null members before attach_android().
const Classes &classes();

} // namespace self_update::android
