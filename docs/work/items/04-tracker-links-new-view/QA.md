# 04 · Open GitHub, Linear and Plane links in a new view — QA

Live accounts only; none exists yet, so no step was run. All steps are (durable).

- **1.** (durable) Paste one real link per tracker => its issue opens in a `Links: …` pane.
- **2.** (durable) Paste a GitHub pull request and a closed issue together => both show.
- **3.** (durable) Paste a link to a GitHub issue that was moved to another repository, with one that was not => the second opens, and the message says one could not be read.
- **4.** (durable) Paste a Linear link copied from the browser, with its title => it opens.
- **5.** (durable) Paste a Linear issue that has moved to another team, by its old link => note what comes back.
- **6.** (durable) Paste an archived Linear issue => it shows. A deleted one is reported as not returned.
- **7.** (durable) Paste two Plane links of different projects on a self-hosted server => both open, and a status edit works on the first one's project. On the other it is refused (`Spawned.md`).
