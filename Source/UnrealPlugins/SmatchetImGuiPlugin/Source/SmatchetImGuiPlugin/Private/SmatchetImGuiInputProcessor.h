#pragma once

#include "Containers/Array.h"
#include "Engine/EngineBaseTypes.h"
#include "Framework/Application/IInputProcessor.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtr.h"

#include <atomic>
#include <cstdint>

#include "SmatchetImGuiHostC.h"

class UGameViewportClient;

// Written on the game thread from FSmatchetImGuiInputProcessor::Tick and read on the render thread from
// SmatchetImGuiPluginModule's OnBackBufferReadyToPresent hook. Holds the ISlateViewport pointer identity
// (as uintptr_t) currently under the OS pointer, or 0 when not over a game viewport.
extern std::atomic<std::uintptr_t> GSmatchetPointerOverSlateViewportId;

class FSmatchetImGuiInputProcessor : public IInputProcessor {
  public:
    explicit FSmatchetImGuiInputProcessor(SmatchetImGuiHostHandle InHost);

    /** Call before UnregisterInputPreProcessor so editor tooltips are not left disabled. */
    void EnsureTooltipsRestored();

    /** Call before UnregisterInputPreProcessor: removes the Windows message tracker (pen contacts and typed text). */
    void DetachPlatformHooks();

    virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override;
    virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override;
    virtual bool HandleKeyUpEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override;
    virtual bool HandleAnalogInputEvent(FSlateApplication& SlateApp,
                                        const FAnalogInputEvent& InAnalogInputEvent) override;
    virtual bool HandleMouseMoveEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
    virtual bool HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
    virtual bool HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
    virtual bool HandleMouseButtonDoubleClickEvent(FSlateApplication& SlateApp,
                                                   const FPointerEvent& MouseEvent) override;
    virtual bool HandleMouseWheelOrGestureEvent(FSlateApplication& SlateApp, const FPointerEvent& InWheelEvent,
                                                const FPointerEvent* InGestureEvent) override;

  private:
    void SyncSlateTooltipPolicy(FSlateApplication& SlateApp);
    void RestoreViewportMouseSnapshotIfActive();

    struct FSmatchetSavedViewportMouse {
        TWeakObjectPtr<UGameViewportClient> WeakClient;
        EMouseCaptureMode CaptureMode = EMouseCaptureMode::NoCapture;
        EMouseLockMode LockMode = EMouseLockMode::DoNotLock;
        bool bSceneHadMouseCapture = false;
        /** Slate lock-to-viewport; approximated from lock mode (no public query on FSceneViewport). */
        bool bWantsSlateLockToViewport = false;
    };

    int32 ToImGuiMouseButton(const FPointerEvent& MouseEvent) const;
    int32 ToImGuiKey(const FKeyEvent& InKeyEvent) const;
    void ComputeModifierState(const FInputEvent& InputEvent, bool& OutCtrl, bool& OutShift, bool& OutAlt,
                              bool& OutSuperKey) const;
    void PushModifierState(const FInputEvent& InputEvent) const;
    /** Tag the following pointer calls as touch or mouse so ImGui applies its touchscreen handling. */
    void PushPointerSource(const FPointerEvent& PointerEvent);
    /** Send a client-local pointer position to ImGui and remember it (the wheel handler compares). */
    void ForwardPointerPosition(const FVector2f& ClientPos);
    /** Second and later fingers are ignored (no multi-touch); the event is still consumed. */
    static bool IsSecondaryTouch(const FPointerEvent& PointerEvent);
    /** True when WM_CHAR delivers the typed text, so the key events must not type it a second time. */
    static bool TextComesFromWindowMessages();
    /** True when Ctrl/Alt/Cmd are held — ImGui handles shortcuts; do not inject InputQueueCharacters. */
    bool HasTextInputBlockingModifier(const FKeyEvent& InKeyEvent) const;

    SmatchetImGuiHostHandle Host = nullptr;
    bool bSlateTooltipSuppressionActive = false;
    bool bAllowTooltipsBeforeSmatchet = true;
    bool bLoggedFirstTouch = false;
    FVector2f LastForwardedPointerPos = FVector2f::ZeroVector;
    bool bHasForwardedPointerPos = false;
    bool bPointerIsTouch = false;

    /** True while Tick is applying NoCapture / DoNotLock / unlock to game viewports for the overlay. */
    bool bOverlayViewportStompActive = false;
    TArray<FSmatchetSavedViewportMouse> SavedViewportMouseModes;
};
