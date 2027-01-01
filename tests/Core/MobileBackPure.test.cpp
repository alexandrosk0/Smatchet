// The order in which the phone's Back key closes things (Ui/MobileBackPure.h).
#include "doctest/doctest.h"

#include "Ui/MobileBackPure.h"

using smatchet::ui::BackLayer;
using smatchet::ui::BackState;
using smatchet::ui::DecideBack;

TEST_CASE("MobileBack: each open layer is what Back closes") {
    BackState s;
    CHECK(DecideBack(s) == BackLayer::Leave);

    s = BackState();
    s.popupOpen = true;
    CHECK(DecideBack(s) == BackLayer::Popup);

    s = BackState();
    s.textActive = true;
    CHECK(DecideBack(s) == BackLayer::TextField);

    s = BackState();
    s.drawerOpen = true;
    CHECK(DecideBack(s) == BackLayer::Drawer);

    s = BackState();
    s.detailsOpen = true;
    CHECK(DecideBack(s) == BackLayer::Details);

    s = BackState();
    s.homePage = false;
    CHECK(DecideBack(s) == BackLayer::Page);
}

TEST_CASE("MobileBack: with everything open, repeated Back closes one layer at a time and leaves last") {
    BackState s;
    s.popupOpen = s.textActive = s.drawerOpen = s.detailsOpen = true;
    CHECK(DecideBack(s) == BackLayer::Popup);
    s.popupOpen = false;
    CHECK(DecideBack(s) == BackLayer::TextField);
    s.textActive = false;
    CHECK(DecideBack(s) == BackLayer::Drawer);
    s.drawerOpen = false;
    CHECK(DecideBack(s) == BackLayer::Details);
    s.detailsOpen = false;
    CHECK(DecideBack(s) == BackLayer::Leave);
}

TEST_CASE("MobileBack: Details on screen closes before the page changes, whichever page is home") {
    BackState s;
    s.homePage = false; // the app opens on another page than the ticket list
    s.detailsOpen = true;
    CHECK(DecideBack(s) == BackLayer::Details);
    s.detailsOpen = false;
    CHECK(DecideBack(s) == BackLayer::Page);
}
