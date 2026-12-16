# hook-03: budgets and debt only go down

**Rule.** Three files only shrink, each compared with `origin/main`, never with the branch:
- `tools/hook-budget.json`: our lines per Mozilla file and folder, key `<file>|<folder>`. A budget above main's fails; while main's budget is still per file, the keys of a file are compared as a sum with main's ceiling of the file, so splitting a file by folder never loosens one. *Question:* does every key of `tools/hook-budget.json` hold at most main's value (`git diff origin/main`), summed per file while main's is per file?
- `tools/removed-budget.json`: Mozilla lines removed or rewritten per file and folder, same keys; a missing key counts 0. A value above main's fails, by the same sum while main's is per file. *Question:* does every value of `tools/removed-budget.json` stay at or below main's, a missing key counting 0?
- `tools/hook-debt.json`: each place that breaks the contract today. `check` refuses a violation not in the list, an entry that no longer occurs, and an entry main's list does not have. *Question:* does `check` find no violation outside `tools/hook-debt.json`, no entry that no longer occurs and no entry main's list lacks?

A (file, folder) new to the series gets at most 5 hook lines and 5 removed lines. After logic moves into our files, `python tools/engine.py shrink-budget` lowers the budgets. `python tools/engine.py hook-debt` removes the entries that no longer occur and adds none (`--summary` counts them; `--init` rewrites the list from every violation of now, and the comparison with main still refuses the entries main does not have). *Question:* how many hook lines and removed lines does each new (file, folder) have (at most 5 and 5), and was `shrink-budget` run after logic moved?

A budget rises above main's only when the branch adds a row to `tools/hook-budget-raises.json`: a register that only grows, one row per key (the file, while main's budget is per file) and branch, with `file`, `from` (main's budget), `to`, `folder`, `reason`, `decided_by`, `date` and `test`. A row that raises nothing, or one for a file main does not patch, fails. The removed budget goes above main's the same way: a row with `budget: "removed"`, `from` main's removed budget (0 when it has none), one row per file and budget. *Question:* which row of `tools/hook-budget-raises.json` covers each budget above main's, with `from`, `to`, `reason`, `decided_by`, `date` and `test`?

**Why.** A hook line is a place that can conflict at each tag, so the total only buys more risk when it grows. Fixing the ceiling per file forces the next change to move logic into our files instead of adding lines. Comparing with main stops a branch from raising its own limit.

**Files.** `tools/hook-budget.json`, `tools/removed-budget.json`, `tools/hook-debt.json`, `tools/hook-budget-raises.json`, `tools/engine.py` (`check`, `shrink-budget`, `hook-debt`), `tools/hook_contract.py`; table in [STRUCTURE.md](../STRUCTURE.md).

**Don't.**
- Raise a budget by editing it; move the logic, or declare the raise with its row. *Question:* does `git diff origin/main` of the budget files show every raise with its row in `tools/hook-budget-raises.json`?
- Add an entry to the debt list by hand. *Question:* does `git diff origin/main` of `tools/hook-debt.json` add no entry?
- Remove a Mozilla line to make room: keep it and put the hook beside it ([hook-02](hook-02-shape-and-contract.md)). *Question:* does the diff remove no Mozilla line for room, with the hook placed beside the untouched line (`removed-budget.json` unchanged)?
