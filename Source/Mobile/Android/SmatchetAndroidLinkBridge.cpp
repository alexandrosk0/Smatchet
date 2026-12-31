#include "SmatchetAndroidLinkBridge.h"

#include "SmatchetAndroidPlatform.h"

namespace smatchet {
namespace mobile {

namespace {

// The calling thread's JNIEnv for the length of one call. A worker thread is not attached to the JVM; one this scope
// attached is detached again when it ends, since such a thread may exit soon after and must not exit attached.
class ScopedJniEnv {
  public:
    explicit ScopedJniEnv(JavaVM* vm) : vm_(vm) {
        if (vm_ == nullptr) {
            return;
        }
        void* raw = nullptr;
        const jint state = vm_->GetEnv(&raw, JNI_VERSION_1_6);
        if (state == JNI_OK) {
            env_ = static_cast<JNIEnv*>(raw);
        } else if (state == JNI_EDETACHED && vm_->AttachCurrentThread(&env_, nullptr) == JNI_OK) {
            attachedHere_ = true;
        } else {
            env_ = nullptr;
            SLOGE("LinkBridge: no JNI environment for this thread (%d)", static_cast<int>(state));
        }
    }
    ~ScopedJniEnv() {
        if (attachedHere_) {
            vm_->DetachCurrentThread();
        }
    }
    ScopedJniEnv(const ScopedJniEnv&) = delete;
    ScopedJniEnv& operator=(const ScopedJniEnv&) = delete;

    JNIEnv* get() const { return env_; }

  private:
    JavaVM* vm_ = nullptr;
    JNIEnv* env_ = nullptr;
    bool attachedHere_ = false;
};

// Clears a pending Java exception so the next JNI call on this thread is legal. True when there was one.
bool ClearPendingException(JNIEnv* env) {
    if (!env->ExceptionCheck()) {
        return false;
    }
    env->ExceptionClear();
    return true;
}

} // namespace

bool SmatchetAndroidLinkBridge::Init(JavaVM* vm, jobject activity) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (activity_ != nullptr) {
        return true;
    }
    const ScopedJniEnv scope(vm);
    JNIEnv* const env = scope.get();
    if (env == nullptr || activity == nullptr) {
        return false;
    }
    const jobject global = env->NewGlobalRef(activity);
    if (global == nullptr) {
        ClearPendingException(env);
        SLOGE("LinkBridge::Init: NewGlobalRef failed");
        return false;
    }
    const jclass clazz = env->GetObjectClass(global);
    const jmethodID method = clazz != nullptr ? env->GetMethodID(clazz, "openExternalUrl", "([B)Z") : nullptr;
    if (clazz != nullptr) {
        env->DeleteLocalRef(clazz);
    }
    if (ClearPendingException(env) || method == nullptr) {
        env->DeleteGlobalRef(global);
        SLOGE("LinkBridge::Init: SmatchetActivity.openExternalUrl not found; links will not open");
        return false;
    }
    vm_ = vm;
    activity_ = global;
    openExternalUrl_ = method;
    return true;
}

void SmatchetAndroidLinkBridge::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (activity_ != nullptr) {
        const ScopedJniEnv scope(vm_);
        if (scope.get() != nullptr) {
            scope.get()->DeleteGlobalRef(activity_);
        }
    }
    activity_ = nullptr;
    openExternalUrl_ = nullptr;
    vm_ = nullptr;
}

bool SmatchetAndroidLinkBridge::Open(const std::string& checkedUrl) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (activity_ == nullptr || openExternalUrl_ == nullptr || checkedUrl.empty()) {
        return false;
    }
    const ScopedJniEnv scope(vm_);
    JNIEnv* const env = scope.get();
    if (env == nullptr) {
        return false;
    }
    // Passed as bytes and decoded as UTF-8 in Java: NewStringUTF wants JNI's modified UTF-8, which the URL is not.
    const jsize length = static_cast<jsize>(checkedUrl.size());
    const jbyteArray bytes = env->NewByteArray(length);
    if (bytes == nullptr) {
        ClearPendingException(env);
        SLOGE("LinkBridge::Open: could not allocate the URL");
        return false;
    }
    env->SetByteArrayRegion(bytes, 0, length, reinterpret_cast<const jbyte*>(checkedUrl.data()));
    const jboolean opened = env->CallBooleanMethod(activity_, openExternalUrl_, bytes);
    const bool threw = ClearPendingException(env);
    env->DeleteLocalRef(bytes);
    if (threw) {
        SLOGE("LinkBridge::Open: openExternalUrl threw"); // the URL is not logged here: Core logs it truncated
        return false;
    }
    return opened == JNI_TRUE;
}

} // namespace mobile
} // namespace smatchet
