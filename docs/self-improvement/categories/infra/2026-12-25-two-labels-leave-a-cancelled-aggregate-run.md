- 2026-12-25 · coordinator · [infra] · P3 — Two labels added at once can leave a PR blocked by a cancelled `All checks green` run
  Details: each `labeled` event starts an `All checks green` run, and its concurrency group cancels one of the two.
  GitHub counts the check of the newest check suite, also when that is the cancelled one. #3342 was green but `blocked`
  for 100 minutes that way (reported by the coordinator). On #3347 the cancelled run was the older one, so it did no harm.
  Workaround: re-run the cancelled run.
  #2870 has since replaced the mechanism; whether two labels can still leave a cancelled run has not been checked.
  Concrete next action: the next time a PR gets two labels at once, look at its `All checks green` runs and archive this
  entry if the PR does not stay blocked.
  Status: open
  Last-reviewed: 2026-12-25
