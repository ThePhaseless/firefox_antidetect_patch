# port-09: the port to the next release runs dry before it is asked for

**Rule.** `tools/next-tag.json` pins the next Firefox release (tag and commit) and lists the folders of the series that `engine.py port` cannot merge onto it. Every pull request and every candidate runs that port dry: a folder that conflicts and is not listed is red, a listed one that merges is red too, and while the tag is the one of `main` the list only shrinks. The tag moves only by a commit that edits the file, so the verdict of a commit never changes on its own. *Question:* which folders does `port-dry` find for the pinned tag, is the list in `tools/next-tag.json` the same, and did the change add a folder to it?

**Moving the tag.** A new release of Mozilla is pinned by hand: `tag` and `commit` (`git ls-remote`), then `python tools/engine.py port-dry --source <dir> --write` writes `folders`. *Question:* is `commit` the one `git ls-remote` gives for the tag, and were `folders` written by `--write`?

**Why.** While the base stays the same release, every other check looks only at what is declared, and a patch that will not merge onto the next release is seen only at the port.

**Enforced by.**
- The command `port-dry` (`tools/port_dry.py`, `tools/engine.py`): a bare partial clone holding the two tags, one commit deep, and the content of the files the series patches; the same merge as `port`, without the stop for a fix the target already has and without `range-diff`. A tag that is not the recorded commit is red.
- The job `port-dry` of `checks.yml`, on every pull request and candidate.
- A pinned tag older than the base of the series, or than the one `main` pins, is red: the list is not emptied that way.
- Tests: `tools/tests/test_port_dry.py`; the steps of the workflow stay: `tools/tests/test_portability_steps.py`.

**What no check sees.** A comment of ours that names the original and does not say that our code redoes it ("see nsWindow::Show", "follows", "same as", "based on") claims no copy for `tools/copies.py` (mirror-01), so no ledger row pins it. At every port the person who ports reads by hand each comment of a file of ours under `src/` that names a `Class::Method` or a source file of Mozilla's and carries no `STEALTH-MIRROR`, against the new tag, and declares the copies found. *Question:* was that list read at this port, and which copies did it add?

**Files.** `tools/port_dry.py`, `tools/next-tag.json`, `tools/engine.py`, `platform/ci/src/.github/workflows/checks.yml` (exported to `.github/workflows/checks.yml`), [UPDATE.md](../UPDATE.md).

**Don't.**
- Add a folder to the list to make the job green: fix the hook, or say to the person who judges the diff why it cannot be fixed now. *Question:* did the change add a folder to `folders`?
- Make the job read the newest tag by itself: the same commit must give the same verdict. *Question:* does any step pick a tag that is not in `tools/next-tag.json`?
