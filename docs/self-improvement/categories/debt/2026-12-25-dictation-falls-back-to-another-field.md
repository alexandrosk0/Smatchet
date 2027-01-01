- 2026-12-25 · code-review · [debt] · P3 — dictated text can still go to a field out of sight

Details:
Text dictated with the caret in a field the router does not know no longer goes to another field (#3319). With no active
item (id 0) it still goes to the first registered buffer, which can be the Assistant's message box while the panel is
open behind another dock tab. The notice that the unclaimed-text callback shows does not come up then, and
a finished sentence is sent after the usual countdown when auto-send is on.

Concrete next action:
Have `SmatchetLocalizedImGui::InsertDictatedText` leave out a message box that is not on screen, so that its text takes
the unclaimed-text path. The headless driver and the scenarios rely on the fallback for id 0.

Same area: a long-text editor that goes off screen while dictated text still waits for it (the value is loading, or
"Discard changes?" is up) keeps its claim, so text dictated then joins the waiting text unseen.

Same area: when the caret leaves a field in the one frame between the transcription and the field's next draw, and the
field was edited before, ImGui writes its own older copy of the text back and the dictated text is lost. Marking the item
edited at the reload (a review suggestion on PR #3356) makes that the rule, not the exception. A fix has to give ImGui's
copy the new text as well.

Status: open
Last-reviewed: 2026-12-25
