- 2026-12-21 · attachments-s7b · [debt] · P3 — The orphan sweep cannot see files a kept comment draft names

Details:
Attachments S7b (`docs/plans/active/input-ux-w3-attachments-drop-paste.md`, item 30 and § Open questions 5) keeps the comment composer's staged files in the draft store under surface `"comments_attachments"`, beside the text, so a comment closed with files attached shows them again on the next open. The draft store (`Source/Core/include/DraftStore.h`) has `Put`, `Get`, `Erase`, `EraseIfText` and `EraseSurface`, and no call that lists a surface. So the staging store's sweep and its space eviction cannot count the staged ids a kept comment draft names as referenced:
- the startup sweep removes such a file once it is older than the 7-day grace, and
- space eviction (contract 14) can remove one from an earlier session sooner, when a new file needs room.

The comment then opens with a failed chip, "The file is no longer available", that can only be removed, so nothing is uploaded wrongly. But a file the user attached is gone without a word until they reopen the comment.

Concrete next action:
Add `bool ListSurface(const std::string& surface, std::vector<std::pair<std::string, DraftEntry>>& out)` to the draft store, and have the staging store's referenced-ids provider (`AppController::Impl::CollectStagedReferences`, `Source/Core/src/AppController_LocalCacheDb.cpp`) add the `stagedId` of every entry in `"comments_attachments"` drafts. Cover it with a unit test that keeps a draft naming a staged id, runs the sweep past the grace, and finds the file still there.

Status: open
Last-reviewed: 2026-12-21
