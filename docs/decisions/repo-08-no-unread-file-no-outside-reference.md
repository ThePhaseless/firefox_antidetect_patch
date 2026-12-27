# repo-08: no unread file, no outside reference

**Rule.** Every file in the repository is read by a workflow, a script, a test or the build, or is a human entry file (`README`, `AGENTS`, `docs/`, `.gitattributes`, `.gitignore`). *Question:* which workflow, script, test or build step reads each new file, or which human entry file is it (file:line)?
- No code, docstring or message points outside the repository. *Question:* does the test find no code, docstring or message that points outside the repository (`file:line` list, empty)?
- Every code a message prints (`C*`, `G*`, `T*`) is explained in the repository: in the `RULES` table of `tools/hook_contract.py` and its explanation table. *Question:* does each printed `C*`, `G*` or `T*` code have an entry in the `RULES` table and its explanation table in `tools/hook_contract.py`?

- A `FEATURE.md` is written and names only what exists: a symbol or a file of ours between backticks, a `.md`, a test of a gtest suite of ours, a test or a file of the wrapper. A line that says the document is not written (TODO, TBD, "to be written", "not done", the stub of the export) is red. *Question:* does `check` pass on each touched `FEATURE.md`, and does `hooks_list.py wrapper-refs` pass on a checkout of the wrapper (both last lines)?
- No code of ours that nothing runs: a function, a method, an IPDL message or a member named `*Stealth*` that only tests use (a seam for tests ends in `ForTests` or `ForTesting`), and a boolean of ours that is never written with its other value. It costs every port and does nothing. *Question:* does `check` name no unused function and no stuck flag, and which caller outside the tests uses each new one (file:line)?

**Enforced by.** A test that lists the unread files and the outside references, one line per site as `file:line`, and fails on any; a second check that every printed code has an entry in the `RULES` table and its explanation table. `check` runs `tools/feature_names.py` (tests `tools/tests/test_feature_names.py`: red on a missing name, an unwritten line, a missing document or gtest) and `tools/dead_code.py` (`tools/tests/test_dead_code.py`: red on an unused function and a stuck flag). The job `wrapper-refs` of `release.yml` runs `hooks_list.py wrapper-refs`, which also reads the bare test names of each `FEATURE.md` (`tools/tests/test_hooks_list.py`).

**Why.** A file that nothing reads is a copy that drifts without anyone noticing. A pointer outside the repository, or a printed code with no explanation inside it, leaves the reader who follows it at a dead end.

**Files.** `tools/hook_contract.py`, `tools/hooks_list.py`, `tools/feature_names.py`, `tools/dead_code.py`, the test that lists unread files and outside references, `.github/workflows/`.

**Don't.**
- Keep a file "for later" that no workflow, script, test or build reads: wire it into a check or delete it. *Question:* for each file added, which check reads it, and is none left unread?
- Write a path outside the repository in code or a docstring: put the explanation here. *Question:* does a search of code and docstrings find no path outside the repository (command, count)?
- Print a code without an entry that explains it. *Question:* does each code a message prints have an entry that explains it (file:line)?
