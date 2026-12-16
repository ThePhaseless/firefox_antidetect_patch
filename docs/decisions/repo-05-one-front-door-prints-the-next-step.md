# repo-05: one front door, and it prints the next step

**Rule.** `python tools/engine.py` with no argument (and `--help`) shows the state of the working tree against the series and the next command to run. Every command that stops prints `next: <the exact command>`. *Question:* does `python tools/engine.py` with no argument and `--help` print the tree's state and the next command, and does every stop print `next: <the exact command>`?
- A step that a person did by hand because no command did it becomes a command: after a port, `port` writes `mozilla_tag` and `source_branch` in `UPSTREAM.json`; nobody edits them. *Question:* which command now does the step that was done by hand, and does `port` write `mozilla_tag` and `source_branch` in `UPSTREAM.json`?
- No document step says "edit this file" for a file a command can write. *Question:* does `test_front_door.py` find no step in `docs/` that says to edit a file a command can write?

**Enforced by.** `tools/tests/test_front_door.py`: for each command, every stop path prints a `next:` line whose command exists; the bare command prints the state and the next command; no step in `docs/` is a hand edit of a file a command writes. `port` writes `UPSTREAM.json` (there is no hand edit to test for).

**Why.** An agent starts from `engine.py --help`, not from the entry documents. A step that only a document describes is skipped and leaves the series half moved; a step a command prints is done.

**Files.** `tools/engine.py` (the bare command, `port`, every stop), `tools/tests/test_front_door.py`, [UPDATE.md](../UPDATE.md).

**Don't.**
- Stop with a message that has no `next:` line. *Question:* does every stop path of every command print a `next:` line (`tools/tests/test_front_door.py` last line)?
- Write a doc step that edits by hand a file a command can write: add the command. *Question:* which command replaces each doc step that edits by hand a file a command can write?
- Point `next:` at a command that does not exist. *Question:* does each `next:` command exist in `tools/engine.py` (the test that checks it)?
