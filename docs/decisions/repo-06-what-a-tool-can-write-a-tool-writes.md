# repo-06: what a tool can write, a tool writes

**Rule.** A derived fact is written by a tool and never by hand:
- the inventory counts (added, removed, hunks, inline_logic_lines) of each (file, folder) record, the record a new (file, folder) needs (counts, category of the file, feature of the folder, `hookable` where every line is a hook form; anchor and notes stay empty for a hand), and the budget entry of a new (file, folder): `export` writes them, the budget at the counted value (only a raise above main needs a row, [hook-03](hook-03-budgets-and-debt-only-go-down.md)); *Question:* does `export` write the counts, the record of a new (file, folder) and its budget at the counted value, with no hand-typed number in the diff?
- the `MANIFEST.json` sha256 of every file `export` writes; *Question:* are the `MANIFEST.json` sha256 values written by `export` for every file it writes (`verify` last line)?
- `layout.OWN_FILES`, derived from each folder's `src/` tree; *Question:* is `layout.OWN_FILES` derived from each folder's `src/` tree (file:line of the derivation)?
- the gtest suites in `tools/gtest-suites.json`, written by `python tools/engine.py gtest-list --write` and read by every consumer, with the tests a suite of both platforms builds on one platform only (`windows_only_tests`, `linux_only_tests`: the `NOT_ON_TESTS` of `gtest_run.py` is read from them, never written by hand); *Question:* does `tools/gtest-suites.json` equal the output of `python tools/engine.py gtest-list` (diff)?
- the ledger `tag`, derived from `UPSTREAM.json`. *Question:* is the ledger `tag` read from `UPSTREAM.json` (file:line)?

**Enforced by.** `export` writes the counts, the new file's budget and the MANIFEST hashes; `check` refuses a hand-written derived value that differs from what the tool computes, and the failure names the command that rewrites it ([repo-04](repo-04-every-failure-says-where-what-fix-rule.md)). `tools/gtest-suites.json` equals the output of `gtest-list`.

**Why.** Each hand-written derived value is a place that drifts, and a change that must touch it grows by one place for every such value.

**Files.** `tools/engine.py` (`export`, `check`, `gtest-list`), `tools/layout.py`, `<folder>/MANIFEST.json`, `tools/hook-budget.json`, `tools/gtest-suites.json`, `tools/birth-ledger.json`.

**Don't.**
- Type a count, a hash, a suite name or a tag that a command writes. *Question:* does the diff hold no count, hash, suite name or tag typed by hand that a command writes?
- Silence `check` by editing a derived value to match: run the command it names. *Question:* was each failing derived value rewritten by the command the failure names, not edited to match (`git diff`)?
- Keep a second list of the gtest suites beside `tools/gtest-suites.json`. *Question:* is `tools/gtest-suites.json` the only list of the gtest suites (grep)?
