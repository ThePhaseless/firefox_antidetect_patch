# repo-08: no unread file, no outside reference

**Rule.** Every file in the repository is read by a workflow, a script, a test or the build, or is a human entry file (`README`, `AGENTS`, `docs/`, `.gitattributes`, `.gitignore`). *Question:* which workflow, script, test or build step reads each new file, or which human entry file is it (file:line)?
- No code, docstring or message points outside the repository. *Question:* does the test find no code, docstring or message that points outside the repository (`file:line` list, empty)?
- Every code a message prints (`C*`, `G*`, `T*`) is explained in the repository: in the `RULES` table of `tools/hook_contract.py` and its explanation table. *Question:* does each printed `C*`, `G*` or `T*` code have an entry in the `RULES` table and its explanation table in `tools/hook_contract.py`?

**Enforced by.** A test that lists the unread files and the outside references, one line per site as `file:line`, and fails on any; a second check that every printed code has an entry in the `RULES` table and its explanation table.

**Why.** A file that nothing reads is a copy that drifts without anyone noticing. A pointer outside the repository, or a printed code with no explanation inside it, leaves the reader who follows it at a dead end.

**Files.** `tools/hook_contract.py`, `tools/hooks_list.py`, the test that lists unread files and outside references, `.github/workflows/`.

**Don't.**
- Keep a file "for later" that no workflow, script, test or build reads: wire it into a check or delete it. *Question:* for each file added, which check reads it, and is none left unread?
- Write a path outside the repository in code or a docstring: put the explanation here. *Question:* does a search of code and docstrings find no path outside the repository (command, count)?
- Print a code without an entry that explains it. *Question:* does each code a message prints have an entry that explains it (file:line)?
