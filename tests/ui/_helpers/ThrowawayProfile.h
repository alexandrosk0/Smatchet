#ifndef SMATCHET_TESTS_UI_HELPERS_THROWAWAY_PROFILE_H
#define SMATCHET_TESTS_UI_HELPERS_THROWAWAY_PROFILE_H

#include <cstdlib>

namespace BucketE {

/// True in the temporary profile the UI-test drivers set up. A test that writes to the profile's files checks it, so it
/// never touches a user's own.
inline bool InThrowawayProfile() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* profile = std::getenv("SMATCHET_USER_DATA");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return profile != nullptr && profile[0] != '\0';
}

} // namespace BucketE

#endif // SMATCHET_TESTS_UI_HELPERS_THROWAWAY_PROFILE_H
