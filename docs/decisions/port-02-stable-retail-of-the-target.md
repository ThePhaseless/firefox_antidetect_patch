# port-02: the stable retail of the target

**Rule.** The series moves only to an official stable release tag (`FIREFOX_<version>_RELEASE`, e.g. `FIREFOX_160_0_1_RELEASE`), never to a beta or a release candidate. The engine of Firefox N is exactly retail Firefox N. Every value that was pinned to the old retail (a window frame, a table, a default) is measured again on the retail of the new version, and nothing is carried over without that measure. *Question:* which stable tag `FIREFOX_<version>_RELEASE` is the target, and for each value pinned to the old retail which new measure on the new retail (REA run, build, sha256) replaced it?

**Why.** The aim is to be a retail Firefox ([product-03](product-03-windows-retail-is-the-reference.md)); a beta differs from the stable release in code and in values, and a value measured on version N-1 can be wrong on N without any conflict showing.

**Files.** `UPSTREAM.json` (`mozilla_tag`), `tools/engine.py` (`--to` is described as "a stable release, never a beta"), [NEXT.md](../NEXT.md); how to move: [port-01](port-01-one-run.md).

**Don't.**
- Port to a beta tag, or to a commit of Mozilla's repository that is not a release tag. *Question:* is the target a release tag of Mozilla's repository, and not a beta, a candidate or another commit (`git describe` output)?
- Keep a measured value across versions because the hunk around it merged clean. *Question:* for each measured value that survived a clean merge, which measure on the new retail confirms it (file:line, run)?
