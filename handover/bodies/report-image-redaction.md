## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

The screenshot of a bug report shows blocks in place of text and leaves images out. A report carries it only when the captured frame was redacted and the file was written for that report.

- **Changed behaviour:** every font of the captured frame draws blocks, for any script and with a font from the host too. The app's own icons and the colours stay.
- **Changed behaviour:** pictures (avatars, thumbnails, field icons) are left out of the captured frame.
- **Changed behaviour:** when the screenshot cannot be taken or redacted, the report is not sent. The dialog says so and offers to try again or to submit without one. Both upload routes check it again.
- **Widths:** words of a document are measured again under the block font, so the blocks do not have the widths of the words. The second redacted frame is captured, because windows that fit their text take their new size only then.
- **Docs:** `PRIVACY.md`, the relay's readme and the dialog (English and French) describe this.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the report's screenshot.

## Test plan

- [x] `SmatchetCommandsTests` built whole on Linux on this head: all 589 cases pass.
- [x] `Source/Standalone/main.cpp` and `StandaloneAppBootstrap.cpp` compile on Linux; the changed sources parse with a Windows cross-compiler.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] Not built locally: MSVC and the DX12 host.
- [ ] Manual residue: none. The captured picture was *not checked by a human*; the tests read the drawn glyphs and draw commands.

VERDICT_LINE
INDEPENDENT_LINE
security-review: a separate security-review agent; no way to send an unredacted picture found, its Medium and Lows in this change are fixed in this head
test-first: characterization fccc9a2 — text and images on the captured frame

## Decisions taken (autonomous mode)

- A failed screenshot stops the report instead of sending it without one: the user decides again.

## Plan revision

None.

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
