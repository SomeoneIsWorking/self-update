#include "android_java.h"
#include "self_update/self_update.h"

#include "lucent/log.h"

#include <cstdarg>

namespace self_update {
namespace android {
namespace {

constexpr jint kVersion = JNI_VERSION_1_6;
constexpr jint kReferences = 16;

JavaVM *machine = nullptr;
Classes found;

std::string thrown(const Java &java) {
  JNIEnv *env = java.env();
  jthrowable exception = env->ExceptionOccurred();
  if (exception == nullptr) {
    return {};
  }
  env->ExceptionClear();
  const jmethodID words =
      env->GetMethodID(env->FindClass("java/lang/Object"), "toString", "()Ljava/lang/String;");
  const std::string said = java.text(env->CallObjectMethod(exception, words));
  env->ExceptionClear();
  return said.empty() ? "a Java exception" : said;
}

} // namespace

Java::Java() {
  if (machine == nullptr) {
    return;
  }
  if (machine->GetEnv(reinterpret_cast<void **>(&env_), kVersion) == JNI_EDETACHED) {
    attached_ = machine->AttachCurrentThread(&env_, nullptr) == JNI_OK;
  }
  if (env_ != nullptr && env_->PushLocalFrame(kReferences) != JNI_OK) {
    env_->ExceptionClear();
    env_ = nullptr;
  }
}

Java::~Java() {
  if (env_ != nullptr) {
    env_->PopLocalFrame(nullptr);
  }
  if (attached_) {
    machine->DetachCurrentThread();
  }
}

jstring Java::text(const std::string &value) const {
  return env_->NewStringUTF(value.c_str());
}

std::string Java::text(jobject value) const {
  if (value == nullptr) {
    return {};
  }
  auto *string = static_cast<jstring>(value);
  const char *characters = env_->GetStringUTFChars(string, nullptr);
  std::string copy = characters != nullptr ? characters : "";
  if (characters != nullptr) {
    env_->ReleaseStringUTFChars(string, characters);
  }
  return copy;
}

std::string Java::call(jclass owner, const char *method, const char *signature, ...) const {
  const jmethodID id = env_->GetStaticMethodID(owner, method, signature);
  jobject result = nullptr;
  if (id != nullptr) {
    va_list words;
    va_start(words, signature);
    result = env_->CallStaticObjectMethodV(owner, id, words);
    va_end(words);
  }
  const std::string error = thrown(*this);
  return error.empty() ? text(result) : error;
}

const Classes &classes() {
  return found;
}

} // namespace android

bool attach_android(void *jni_env, void *activity) {
  auto *env = static_cast<JNIEnv *>(jni_env);
  if (env == nullptr || activity == nullptr || env->GetJavaVM(&android::machine) != JNI_OK) {
    return false;
  }
  const android::Java java;
  // A thread made by native code finds only the system's classes, so the activity's own loader
  // finds these here, once.
  auto *object = static_cast<jobject>(activity);
  jclass kind = env->GetObjectClass(object);
  jobject loader =
      env->CallObjectMethod(kind, env->GetMethodID(env->GetObjectClass(kind), "getClassLoader",
                                                   "()Ljava/lang/ClassLoader;"));
  const jmethodID load = env->GetMethodID(env->FindClass("java/lang/ClassLoader"), "loadClass",
                                          "(Ljava/lang/String;)Ljava/lang/Class;");
  const auto find = [&](const char *name) -> jclass {
    jobject one = env->CallObjectMethod(
        loader, load, java.text("io.github.someoneisworking.selfupdate." + std::string{name}));
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionClear();
      lucent::error("update", "the app has no Java class {}", name);
      return nullptr;
    }
    return static_cast<jclass>(env->NewGlobalRef(one));
  };
  android::found.installer = find("Installer");
  android::found.transport = find("Transport");
  jobject cache =
      env->CallObjectMethod(object, env->GetMethodID(kind, "getCacheDir", "()Ljava/io/File;"));
  android::found.cache = java.text(
      env->CallObjectMethod(cache, env->GetMethodID(env->GetObjectClass(cache), "getAbsolutePath",
                                                    "()Ljava/lang/String;")));
  // The app's activity may be another one by now.
  if (android::found.activity != nullptr) {
    env->DeleteGlobalRef(android::found.activity);
  }
  android::found.activity = env->NewGlobalRef(object);
  return android::found.installer != nullptr && android::found.transport != nullptr;
}

} // namespace self_update
