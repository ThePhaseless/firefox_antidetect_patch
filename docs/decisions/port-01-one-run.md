# port-01: one run

**Rule.** Moving to a new Mozilla tag is two commands, run with `--source <source repository>` (or `FIREFOX_SOURCE`), the source repository holding both tags:
- `python tools/engine.py drift --to <tag>` lists the Mozilla files we patch that Mozilla changed between the two tags; *Question:* which Mozilla files that we patch did `drift --to <tag>` list (count and last line of the output)?
- `python tools/engine.py port --to <tag>` applies the series on the old tag, then replays each folder on the new one with a three-way merge, and lists every conflict in one run. It makes the branch `port/<tag>` (`--head` names another, `--force` rebuilds it); a conflicted folder still gets its commit, with conflict markers. At the end it checks the backports against the tag ([backport-01](backport-01-upstream-code-as-is.md)) and the births ([port-03](port-03-births-ledger.md)). *Question:* did one `port --to <tag>` run list every conflict, and did its final backport and births checks run (last lines of the output)?

Then: resolve the markers on that branch and export. `port` has already written `mozilla_tag` and `source_branch` in `UPSTREAM.json`. *Question:* are all conflict markers on `port/<tag>` resolved and exported with `export`, and did `port` write `mozilla_tag` and `source_branch` in `UPSTREAM.json`?

**Why.** Stopping at the first conflict makes a port a loop of one-hour rounds. One run gives the whole size of the job and the files to read before any code is written.

**Files.** `tools/engine.py` (`drift`, `port`), `UPSTREAM.json`, [NEXT.md](../NEXT.md).

**Don't.**
- Port by hand file by file, or stop at the first conflict. *Question:* was the port made with one `port --to <tag>` run that listed all conflicts (command and output)?
- Skip the final checks: a hook lost in a merge, or a new network birth, is found there. *Question:* did the final checks of `port` run, and what did they print for hooks lost and new network births?
- Hand-edit the exported files on the port branch ([series-01](series-01-export-is-the-only-writer.md)). *Question:* does `verify` say the exported files are identical to the export (last line)?
