// Android: which touch events the touch router gets and which stay with ImGui's backend. The device side (reading
// the AInputEvent, calling the router) is in android_main.cpp and needs a device.

#include "../../Source/Mobile/Android/TouchRoutePure.h"

#include <doctest/doctest.h>

namespace {

using namespace smatchet::mobile::touchroute;

Event Ev(Action action, bool finger, int changedId = -1, bool trackedPresent = true) {
    Event e;
    e.action = action;
    e.finger = finger;
    e.changedPointerId = changedId;
    e.trackedPresent = trackedPresent;
    return e;
}

} // namespace

TEST_CASE("AndroidTouchRoute: one finger goes to the router from its press to its release") {
    State s;
    CHECK(Decide(s, Ev(Action::Down, true, 7), true) == Route::RouterDown);
    CHECK(s.pointerId == 7);
    CHECK(Decide(s, Ev(Action::Move, true), true) == Route::RouterMove);
    CHECK(Decide(s, Ev(Action::Up, true, 7), true) == Route::RouterUp);
    CHECK_FALSE(s.routing);
    // The next thing, a mouse hover, is the backend's again.
    CHECK(Decide(s, Ev(Action::Other, false), true) == Route::Backend);
}

TEST_CASE("AndroidTouchRoute: a mouse or a stylus is never routed") {
    State s;
    CHECK(Decide(s, Ev(Action::Down, false, 0), true) == Route::Backend);
    CHECK(Decide(s, Ev(Action::Move, false), true) == Route::Backend);
    CHECK(Decide(s, Ev(Action::Up, false, 0), true) == Route::Backend);
}

TEST_CASE("AndroidTouchRoute: with touch gestures Off a finger stays with the backend for the whole gesture") {
    State s;
    CHECK(Decide(s, Ev(Action::Down, true, 0), false) == Route::Backend);
    // Switched on under the finger: this gesture still belongs to the backend, which saw its press.
    CHECK(Decide(s, Ev(Action::Move, true), true) == Route::Backend);
    CHECK(Decide(s, Ev(Action::PointerDown, true, 1), true) == Route::Backend);
    CHECK(Decide(s, Ev(Action::Up, true, 0), true) == Route::Backend);
}

TEST_CASE("AndroidTouchRoute: a gesture the router has keeps going when gestures are switched Off under the finger") {
    State s;
    CHECK(Decide(s, Ev(Action::Down, true, 0), true) == Route::RouterDown);
    CHECK(Decide(s, Ev(Action::Move, true), false) == Route::RouterMove);
    CHECK(Decide(s, Ev(Action::Up, true, 0), false) == Route::RouterUp);
}

TEST_CASE("AndroidTouchRoute: a second finger neither moves the pointer nor reaches the backend") {
    State s;
    CHECK(Decide(s, Ev(Action::Down, true, 3), true) == Route::RouterDown);
    CHECK(Decide(s, Ev(Action::PointerDown, true, 4), true) == Route::Drop);
    CHECK(Decide(s, Ev(Action::Move, true), true) == Route::RouterMove); // the first finger's position
    CHECK(Decide(s, Ev(Action::PointerUp, true, 4), true) == Route::Drop);
    CHECK(s.routing);
    CHECK(Decide(s, Ev(Action::Up, true, 3), true) == Route::RouterUp);
}

TEST_CASE("AndroidTouchRoute: when the first finger lifts first, the rest of the gesture is dropped") {
    State s;
    CHECK(Decide(s, Ev(Action::Down, true, 3), true) == Route::RouterDown);
    CHECK(Decide(s, Ev(Action::PointerDown, true, 4), true) == Route::Drop);
    CHECK(Decide(s, Ev(Action::PointerUp, true, 3), true) == Route::RouterUp);
    CHECK_FALSE(s.routing);
    CHECK(Decide(s, Ev(Action::Move, true, -1, /*trackedPresent=*/false), true) == Route::Drop);
    CHECK(Decide(s, Ev(Action::PointerDown, true, 5), true) == Route::Drop);
    CHECK(Decide(s, Ev(Action::Up, true, 4), true) == Route::Drop); // no click for the second finger
    // A new touch starts clean.
    CHECK(Decide(s, Ev(Action::Down, true, 0), true) == Route::RouterDown);
}

TEST_CASE("AndroidTouchRoute: a touch the system takes away cancels the gesture, and clicks nothing") {
    State s;
    CHECK(Decide(s, Ev(Action::Down, true, 0), true) == Route::RouterDown);
    CHECK(Decide(s, Ev(Action::Cancel, true), true) == Route::RouterCancel);
    CHECK_FALSE(s.routing);
    // A cancel of a gesture the backend has goes to the backend; one after the routed finger lifted is dropped.
    CHECK(Decide(s, Ev(Action::Down, false, 0), true) == Route::Backend);
    CHECK(Decide(s, Ev(Action::Cancel, false), true) == Route::Backend);
    CHECK(Decide(s, Ev(Action::Down, true, 0), true) == Route::RouterDown);
    CHECK(Decide(s, Ev(Action::PointerDown, true, 1), true) == Route::Drop);
    CHECK(Decide(s, Ev(Action::PointerUp, true, 0), true) == Route::RouterUp);
    CHECK(Decide(s, Ev(Action::Cancel, true), true) == Route::Drop);
}

TEST_CASE("AndroidTouchRoute: a move that does not carry the routed finger is dropped, not sent as its position") {
    State s;
    CHECK(Decide(s, Ev(Action::Down, true, 9), true) == Route::RouterDown);
    CHECK(Decide(s, Ev(Action::Move, true, -1, /*trackedPresent=*/false), true) == Route::Drop);
    CHECK(s.routing);
}

TEST_CASE("AndroidTouchRoute: the frame moves up just enough to keep the caret above the keyboard") {
    // A 2000 px surface and a 800 px keyboard: the top 1200 px stay in view.
    CHECK(KeyboardPan(true, 1000.0f, 2000.0f, 800.0f, 20.0f) == doctest::Approx(0.0f));   // clear of it already
    CHECK(KeyboardPan(true, 1500.0f, 2000.0f, 800.0f, 20.0f) == doctest::Approx(320.0f)); // the line and the margin
    CHECK(KeyboardPan(true, 1990.0f, 2000.0f, 800.0f, 20.0f) == doctest::Approx(800.0f)); // never above its height
    CHECK(KeyboardPan(false, 1500.0f, 2000.0f, 800.0f, 20.0f) == doctest::Approx(0.0f));  // nobody is typing
    CHECK(KeyboardPan(true, 1500.0f, 2000.0f, 0.0f, 20.0f) == doctest::Approx(0.0f));     // the keyboard is down
}

TEST_CASE("AndroidTouchRoute: the keyboard rises for a field, not for a tap on something else") {
    // A field just took the caret.
    CHECK(RaiseKeyboard(true, false, false, true));
    // Dismissed keyboard, field still focused, the user taps the field again.
    CHECK(RaiseKeyboard(true, true, true, true));
    // A tap on a button: WantTextInput is still true for one frame, but no field holds the caret.
    CHECK_FALSE(RaiseKeyboard(true, true, true, false));
    // Steady state never re-raises, and nothing rises when no field wants text.
    CHECK_FALSE(RaiseKeyboard(true, true, false, true));
    CHECK_FALSE(RaiseKeyboard(false, true, true, true));
}

TEST_CASE("AndroidTouchRoute: the keyboard pan is held while any pointer is down") {
    using smatchet::mobile::touchroute::KeyboardPanMayChange;
    CHECK(KeyboardPanMayChange(/*fingerRouted=*/false, /*pointerButtonDown=*/false));
    CHECK_FALSE(KeyboardPanMayChange(true, false)); // a finger the router has
    CHECK_FALSE(KeyboardPanMayChange(false, true)); // a mouse, a stylus, a finger with touch gestures Off
    CHECK_FALSE(KeyboardPanMayChange(true, true));
}
