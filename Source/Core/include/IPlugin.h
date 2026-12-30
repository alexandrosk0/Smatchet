#pragma once

#include "PluginCapabilities.h"

class AppController;
struct TrackerConfig;

/** Single plugin contract; same vtable shape for future DLL loading. */
class IPlugin {
  public:
    virtual ~IPlugin() = default;

    virtual const char* Id() const = 0;

    /** Before AppController::Initialize (e.g. register Lua log sinks). */
    virtual void OnEarlyInit(AppController&) {}

    /** After Initialize; start threads, etc. */
    virtual void OnStart(AppController&) {}

    /** Same frame as main UI (ImGui). */
    virtual void OnDraw(AppController&) {}

    /** UI thread. The first half of a stop while the app keeps running (RetiredPlugins): take no new work and give
     *  back what a replacement needs (a listen port), without waiting for work in flight. OnStop follows on another
     *  thread and does the waiting. Not called at exit, where OnStop alone does both. */
    virtual void BeginStop() {}

    /** Clean shutdown before ImGui teardown. */
    virtual void OnStop() {}

    /** Return true when the plugin must be stopped and restarted to reflect cfg changes.
     *  Called by PluginHost::SyncMcpPluginWithConfig (and any future config-sync paths).
     *  Default: never restart (stateless / config-independent plugins). */
    virtual bool NeedsRestart(const TrackerConfig&) const { return false; }

    /** Capability query (COM-style, RTTI-free, DLL-stable). Return static_cast<Cap*>(this)
     *  for each implemented Cap whose Cap::CapabilityId() == id, else nullptr. Must be pure:
     *  no allocation, no locks, same answer for the plugin's whole lifetime.
     *  Invariant: the void* must come from exactly Cap*. Write
     *  `return static_cast<IPluginPreferencesPage*>(this);`, never `return this;` — under
     *  multiple inheritance a void* taken from `this` points at the wrong subobject.
     *  Keep this the LAST virtual: slot order is part of the future DLL ABI. */
    virtual void* QueryCapability(PluginCapabilityId /*id*/) { return nullptr; }
};

/** Typed capability query: nullptr when the plugin lacks Cap. The pointer is borrowed and valid
 *  only for the call that obtained it (SyncMcpPluginWithConfig can remove a plugin mid-session),
 *  so never cache it. */
template <typename Cap> inline Cap* QueryPluginCapability(IPlugin& p) {
    return static_cast<Cap*>(p.QueryCapability(Cap::CapabilityId()));
}
