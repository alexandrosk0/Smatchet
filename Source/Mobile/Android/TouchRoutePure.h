#pragma once

// Android: which touch events go to the touch router (Ui/TouchInputRouter.h) and which stay with ImGui's Android
// backend. Pure, so the rule is tested off the device (tests/Core/AndroidTouchRoutePure.test.cpp); android_main.cpp
// reads the AInputEvent and acts on the answer.
//
// The router takes one finger: the first one down, from its ACTION_DOWN to its release. While it has that finger, every
// other pointer of the same gesture is dropped (a second finger must not move the pointer the router holds back), and
// so is the rest of the gesture once the first finger has lifted. A mouse, a stylus and keys are never routed: the
// backend handles them as before. So is a finger while touch gestures are Off.
namespace smatchet {
namespace mobile {
namespace touchroute {

enum class Action { Down, Up, Move, Cancel, PointerDown, PointerUp, Other };

struct Event {
    Action action = Action::Other;
    bool finger = false;         // the tool of the pointer that changed (for Move: of the first pointer)
    int changedPointerId = -1;   // the pointer that went down or up; for Move and Cancel, unused
    bool trackedPresent = false; // the routed pointer id is among the event's pointers
};

enum class Route {
    Backend,      // hand the event to ImGui_ImplAndroid_HandleInputEvent
    RouterDown,   // OnRawMove(position of the changed pointer), then OnRawButton(0, true)
    RouterMove,   // OnRawMove(position of the routed pointer)
    RouterUp,     // OnRawMove(position of the routed pointer), then OnRawButton(0, false)
    RouterCancel, // CancelGesture()
    Drop,         // consumed; nothing is told to the router or the backend
};

struct State {
    bool routing = false;  // the router has a finger down
    bool dropRest = false; // the routed finger is gone; the gesture's other fingers are still down
    int pointerId = -1;
};

// `gesturesEnabled`: a router is installed and its touch gestures are not Off. Read only when a gesture starts, so a
// setting changed under a finger takes effect with the next touch.
inline Route Decide(State& s, const Event& e, bool gesturesEnabled) {
    switch (e.action) {
    case Action::Down:
        // A new gesture. One that was never ended (the system skipped its release) is cancelled by the caller
        // through the router's own "release never arrived" handling in OnRawButton.
        s = State();
        if (!e.finger || !gesturesEnabled) {
            return Route::Backend;
        }
        s.routing = true;
        s.pointerId = e.changedPointerId;
        return Route::RouterDown;
    case Action::PointerDown:
        return (s.routing || s.dropRest) ? Route::Drop : Route::Backend;
    case Action::Move:
        if (s.routing) {
            return e.trackedPresent ? Route::RouterMove : Route::Drop;
        }
        return s.dropRest ? Route::Drop : Route::Backend;
    case Action::PointerUp:
        if (s.routing && e.changedPointerId == s.pointerId) {
            s.routing = false;
            s.dropRest = true;
            return Route::RouterUp;
        }
        return (s.routing || s.dropRest) ? Route::Drop : Route::Backend;
    case Action::Up: {
        const bool wasRouting = s.routing;
        const bool wasDropping = s.dropRest;
        s = State();
        if (wasRouting) {
            return Route::RouterUp;
        }
        return wasDropping ? Route::Drop : Route::Backend;
    }
    case Action::Cancel: {
        const bool wasRouting = s.routing;
        const bool wasDropping = s.dropRest;
        s = State();
        if (wasRouting) {
            return Route::RouterCancel;
        }
        return wasDropping ? Route::Drop : Route::Backend;
    }
    case Action::Other:
        break;
    }
    return Route::Backend; // hover, scroll, mouse buttons
}

// Whether the soft keyboard is raised this frame. `want` and `lastWant` are ImGui's WantTextInput now and a frame
// ago, `tapEdge` a fresh press, `textFieldActive` whether a text field holds the caret right now. A field taking
// the caret raises it; so does a tap while a field holds the caret (the keyboard was dismissed, the field kept
// focus). A tap on anything else does not, though `want` is still true for one more frame.
inline bool RaiseKeyboard(bool want, bool lastWant, bool tapEdge, bool textFieldActive) {
    return want && (!lastWant || (tapEdge && textFieldActive));
}

// How far up, in pixels, the whole frame is drawn while the soft keyboard is up, so that the line being typed
// stays above it. The keyboard covers the bottom `keyboardHeight` pixels of a surface `displayHeight` high and
// resizes nothing; the layout stays as it is (a layout that shrank would drop the field being typed in when it
// fell outside), and the picture and the touch points move instead. `caretBottom` is the bottom of the caret's
// line in layout coordinates, `margin` the space kept between it and the keyboard. 0 when no text field has the
// caret, when the keyboard is down or when the line is clear of it already; never more than the keyboard's
// height, so the frame's bottom edge never rises above the keyboard's top.
inline float KeyboardPan(bool textFieldActive, float caretBottom, float displayHeight, float keyboardHeight,
                         float margin) {
    if (!textFieldActive || keyboardHeight <= 0.0f) {
        return 0.0f;
    }
    const float over = caretBottom + margin - (displayHeight - keyboardHeight);
    if (over <= 0.0f) {
        return 0.0f;
    }
    return over < keyboardHeight ? over : keyboardHeight;
}

// Whether the pan may change this frame. It is held while any pointer is down (a routed finger, or the
// backend's mouse button for a mouse, a stylus or a finger with touch gestures Off): a press that ends the text
// field, or a keyboard that opens or closes under the pointer, would otherwise move the release away from the
// press and lose the click.
inline bool KeyboardPanMayChange(bool fingerRouted, bool pointerButtonDown) {
    return !fingerRouted && !pointerButtonDown;
}

} // namespace touchroute
} // namespace mobile
} // namespace smatchet
