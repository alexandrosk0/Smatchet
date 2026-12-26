- 2026-12-06 · input-ux-audit · [debt] · P3 — Input UX audit findings that no plan or debt entry owned

Details:
A re-check of every finding in `docs/audits/INPUT_UX_AUDIT.md` against `origin/develop` on 2026-12-06 (§ 9 there) found these not done, or only partly done, with no plan or debt entry covering the rest (or the part named here). Each bullet says what is still missing and where. Findings owned elsewhere are listed in § 9 with their owner, not here.

**Preferences**

- **#75 longer term** (the finding is done; this is its optional follow-up): the Assistant page still has its own Save/Discard row (`RenderAssistantSaveDiscard`, SmatchetPreferencesUi_Assistant.cpp); move it onto the shared staged path.

Everything else that was listed here is done (§ 9 there). #102 has its own note, `2026-12-24-assistant-box-height-not-wired.md`.

Concrete next action:
Move the Assistant page onto the staged path the other Preferences pages use, with a bucket-E case beside `AiPrefs/*`; then archive this entry.

Status: open
Last-reviewed: 2026-12-25
