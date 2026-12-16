# mirror-01: copied Mozilla glue

**Rule.** Mozilla's glue that our code has to run on every host (the Windows rollup logic of `nsWindow::DealWithPopups`, which Linux and macOS must run as Windows does) lives only in `Stealth*` files of ours, never as an edit of the Mozilla file. Each copied region is cited by its function and two anchors in `tools/mirror-ledger.json`, carries a `STEALTH-MIRROR(<id>)` comment in our file that names the lines of the tag it copies, and is hashed at the tag by prebuild check 14: a port is red until the copy is reread. *Question:* which regions does `tools/mirror-ledger.json` list, and does each one have its `STEALTH-MIRROR(<id>)` comment in a `Stealth*` file with the lines of the tag it copies (`python tools/mirrors.py --source <repo>`, last line)?

A row of the ledger holds: `id`; `folder`; `ours` (`file`, or `files` when two files hold the copy, and the `marker`); `mozilla` (`file`, `function` as its definition text, `from` and `to`, two anchors that are unique inside the function; `null` for `from` is the definition line, `null` for `to` is the closing brace of the function); `lines_at_tag` and `sha` (the first 12 hex digits of the sha256 of the region with comments blanked and whitespace collapsed). A FAIL is one of: the sha differs (Mozilla changed the logic we copy), the function or an anchor is gone or not unique, our marker is missing from the head, the comment of the marker cites other lines than the region has at the tag. *Question:* for each FAIL of check 14, which of the four is it, and what did the reread of the region at the tag change in our copy?

**Why.** The glue decides what a press, a wheel turn or a rollup does to an open popup. It has to run on every host, so we hold our copy; Mozilla changes the original between releases (a new message type, a new condition), and nothing in the build says our copy has fallen behind. A copy with no pin is a value that silently stops being Windows'.

**Enforced by.**
- `tools/prebuild.py` check 14 (`tools/mirrors.py`): reads the tag and the head from git objects, no checkout; red on the four FAILs above, each with where, what, fix and this rule. It runs on every pull request and candidate with the other checks ([ci-07](ci-07-every-check-runs-before-the-merge.md)).
- `python tools/engine.py port` runs it at the end, on the branch it has just made, next to the births ([port-03](port-03-births-ledger.md)).
- `python tools/mirrors.py --accept` writes `sha` and `lines_at_tag` from the tag. The diff of the ledger is the review: it is run after our copy is reread and its comment updated, never before.
- Tests: `tools/tests/test_mirrors.py` (green on the pinned tag; red on one changed token; green on a reflow; sha green and range red when the function moves; red on a missing anchor, function or marker; a changed region with the sha accepted is green).

**Files.** `tools/mirror-ledger.json` (by hand; `sha` and `lines_at_tag` by `--accept`), `tools/mirrors.py`, `tools/prebuild.py` (check 14), `tools/engine.py` (`port`, `mirrors`), `tools/tests/test_mirrors.py`, the `Stealth*` files that carry the markers, [UPDATE.md](../UPDATE.md).

**Don't.**
- Copy Mozilla logic into a Mozilla file or a hook: the logic lives in our file ([hook-01](hook-01-own-code-first.md)). *Question:* does every `STEALTH-MIRROR` marker stand in a `Stealth*` file of ours (grep)?
- Run `--accept` to turn a red green without rereading the region and updating our copy. *Question:* for each row whose sha changed in the diff of the ledger, what changed in the region and in our copy?
- Choose an anchor that appears twice in the function, or one inside text Mozilla rewrites often: the anchors say what the copy mirrors, and a moved anchor is red. *Question:* is each `from` and `to` unique in its function (check 14 is green)?
- Cite lines by hand without the check: the comment names the range check 14 computes. *Question:* does the range in each marker comment equal `lines_at_tag` of its row?
- Add a mirror for a value a page reads that Mozilla computes from the host: that value is declared or computed by code of ours, never copied ([product-01](product-01-no-value-from-the-host.md)). *Question:* does each mirrored region decide behaviour, and read no value from the host?
