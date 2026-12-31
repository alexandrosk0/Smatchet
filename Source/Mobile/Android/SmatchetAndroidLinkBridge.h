#pragma once

// JNI bridge that hands a link to Android: SmatchetActivity.openExternalUrl starts the browser (or mail app) with an
// Intent. Core has no opener on Android (ExternalUrlOpen.cpp), so the host installs Open as
// ExternalUrlOpen's system launcher. Core has already run the link policy (http, https and mailto only) and encoded
// the URL; the Activity checks the scheme again before it builds the Intent.
//
// Open may be called from the render thread or from a worker (a Lua or MCP command), also while Shutdown runs: one
// mutex covers the global ref and every call through it.

#include <jni.h>

#include <mutex>
#include <string>

namespace smatchet {
namespace mobile {

class SmatchetAndroidLinkBridge {
  public:
    // Caches a global ref to the activity and resolves openExternalUrl. `vm` = activity->vm, `activity` =
    // activity->clazz. Returns false and logs when a lookup fails; Open then returns false.
    bool Init(JavaVM* vm, jobject activity);

    // Drops the global ref. Idempotent. A later Open returns false.
    void Shutdown();

    // Asks Android to open `checkedUrl`. False when the bridge is not ready, the scheme is not one the Activity
    // opens, or no app can take the link. Any thread; a thread this call attached to the JVM is detached again.
    bool Open(const std::string& checkedUrl);

  private:
    std::mutex mutex_;
    JavaVM* vm_ = nullptr;
    jobject activity_ = nullptr; // global ref
    jmethodID openExternalUrl_ = nullptr;
};

} // namespace mobile
} // namespace smatchet
