- 2026-12-22 · code-review · [debt] · P3 — `AppController::ResolveDisplayValue` has no callers

  Details: grid cells now ask the tracker of the pane that draws them (`ResolveDrawingPaneDisplayValue` in
  `Source/Core/src/TicketFieldEditor_Modal.cpp`), so the focused-pane version in
  `Source/Core/src/AppController_CatalogAndFieldEdit.cpp` is dead code. It stayed because its declaration is in
  `AppController.h`, which the plan-lock `att-w3-s7b-comments` held.

  Concrete next action: once that lock is released, delete the declaration and the definition.
  Status: open
  Last-reviewed: 2026-12-22
