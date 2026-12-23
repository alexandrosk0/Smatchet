# Historical review, Batch 33 — work in progress

Temporary checkpoint for the Batch 33 sweep; removed before the batch PR opens. Baseline: develop `bd670e901`.

- `pr-lines.csv` — one row per PR merged into develop: lines added, lines still alive at the baseline (`git blame`), split by
  kind, and a first-cut CodeRabbit class (`full` = reviewed the merged code, `partial` = code was pushed after its last review,
  `none` = no review found). The class is a heuristic over CodeRabbit's reviews and comments, not hand-checked.
- `*.py` — the scripts that built it. They read and write `build/hist33/`.
