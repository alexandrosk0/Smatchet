#pragma once

#include <functional>

namespace smatchet {
namespace tracker {

/// Sleeps `delayMs` in short slices. False as soon as `shouldStop` returns true, which is also checked before the
/// first slice. Worker threads only.
bool WaitUnlessStopped(long delayMs, const std::function<bool()>& shouldStop);

} // namespace tracker
} // namespace smatchet
