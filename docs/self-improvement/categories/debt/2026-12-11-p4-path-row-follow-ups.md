# P4 path rows: review leftovers (debt)

**Priority:** P3 · **Filed:** 2026-12-11 · **Source:** code review of the p4/p4vc path-row change (INPUT_UX_AUDIT #82/#128)

The Perforce executable rows in Preferences now have Browse, an existence check and a worker-run `p4 -V`. The review's Mediums were fixed (latch cleared on a failed launch or a throwing check; no probe for the unset default; only a file named `p4` is run). Left over:

- **Browse side effects.** The Win32 open-file handler saves the picked folder as `cfg.LastImportDirectory`, so the next attachment picker opens in the Perforce folder; the dialog also opens with no initial folder instead of the current executable's folder.
- **Verdict vs field.** The verdict line describes the saved value; while the field holds an unsaved edit or a parse error it can disagree. Hide it when the field text differs from the saved value.
- **`gen` is dead.** No new check starts while one is in flight, so the generation check never discards a result. Drop it, or let a value change start a new check and keep `gen` to discard the stale one.
- **Probe timeout.** A file named `p4` that hangs still holds "Checking..." (and app exit) for `P4ProcessTimeoutMs` (120 s). A short probe timeout needs a `timeoutMs` parameter on `P4RunCommand` (keeping the single spawn site).
- **Localization.** "Browse..." and "Checking..." have no catalog entries (neighbouring row labels have none either).
