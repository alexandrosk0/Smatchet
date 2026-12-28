#include "Ui/SpentTypedKeyPure.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::ui::SpentTypedKey;

namespace {

std::string Left(SpentTypedKey& spent, std::string queued, bool keyDown) {
    const int left = spent.TakeFrom(&queued[0], static_cast<int>(queued.size()), keyDown);
    queued.resize(static_cast<std::string::size_type>(left));
    return queued;
}

} // namespace

TEST_CASE("SpentTypedKey: a shortcut's own character is dropped, other text is kept") {
    SpentTypedKey spent;
    CHECK(Left(spent, "/", /*keyDown=*/true) == "/"); // no shortcut ran: text is text

    spent.Arm(47);
    CHECK(Left(spent, "/lo", true) == "lo"); // a slow frame can hold the next letters too
    CHECK(Left(spent, "g", true) == "g");
    CHECK(Left(spent, "", false).empty());
    CHECK_FALSE(spent.Armed());
    CHECK(Left(spent, "/", true) == "/");
}

TEST_CASE("SpentTypedKey: the repeats of a held key are dropped until it is released") {
    SpentTypedKey spent;
    spent.Arm(47);
    CHECK(Left(spent, "k", true).empty());
    CHECK(Left(spent, "", true).empty());
    CHECK(Left(spent, "kk", true).empty());
    CHECK(spent.Armed());
    CHECK(Left(spent, "k", false).empty()); // the last repeat and the release in one frame
    CHECK_FALSE(spent.Armed());
}

TEST_CASE("SpentTypedKey: a character that comes a frame after its key is still dropped") {
    SpentTypedKey spent;
    spent.Arm(47);
    CHECK(Left(spent, "", true).empty());
    CHECK(Left(spent, "/", false).empty());
    CHECK_FALSE(spent.Armed());
}

TEST_CASE("SpentTypedKey: a key released without a character does not eat a later one") {
    SpentTypedKey spent;
    spent.Arm(47);
    CHECK(Left(spent, "", false).empty());
    CHECK(Left(spent, "a", true) == "a");
}

TEST_CASE("SpentTypedKey: a second shortcut starts over with its own character") {
    SpentTypedKey spent;
    spent.Arm(47);
    CHECK(Left(spent, "/", true).empty());
    spent.Arm(48);
    CHECK(Left(spent, "?/", true) == "/");
}
