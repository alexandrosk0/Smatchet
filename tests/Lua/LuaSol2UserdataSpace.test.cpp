// The sol2 helper that measures the memory a userdata needs. The build patches it to count on integers
// (CMakeLists.txt, #3481); these are the sizes the original gives. The sanitizer build of this rig shows that it no
// longer does arithmetic on a null pointer.
#include <cstddef>
#include <limits> // sol.hpp uses numeric_limits before it includes this

#include <doctest/doctest.h>
#include <sol/sol.hpp>

namespace {

struct alignas(1) Bytes3 {
    char data[3];
};
struct alignas(8) Aligned8 {
    char data[8];
};
struct alignas(16) Aligned16 {
    char data[32];
};

/** The space from an aligned start, and from address 1: sol2 allocates the larger of the two. */
template <typename... Args> std::size_t FromAligned() { return sol::detail::aligned_space_for<Args...>(nullptr); }
template <typename... Args> std::size_t FromMisaligned() {
    return sol::detail::aligned_space_for<Args...>(reinterpret_cast<void*>(0x1));
}

} // namespace

TEST_CASE("sol2 userdata space: one type") {
    CHECK(FromAligned<Bytes3>() == 3);
    CHECK(FromMisaligned<Bytes3>() == 3);
    CHECK(FromAligned<Aligned8>() == 8);
    CHECK(FromMisaligned<Aligned8>() == 7 + 8);
    CHECK(FromAligned<Aligned16>() == 32);
    CHECK(FromMisaligned<Aligned16>() == 15 + 32);
}

TEST_CASE("sol2 userdata space: padding between the parts of one block") {
    CHECK(FromAligned<Aligned8, Aligned16>() == 8 + 8 + 32);
    CHECK(FromMisaligned<Aligned8, Aligned16>() == 7 + 8 + 32);
    CHECK(FromAligned<Bytes3, Aligned8, Bytes3, Aligned16>() == 3 + 5 + 8 + 3 + 13 + 32);
    CHECK(FromMisaligned<Bytes3, Aligned8, Bytes3, Aligned16>() == 3 + 4 + 8 + 3 + 13 + 32);
}
