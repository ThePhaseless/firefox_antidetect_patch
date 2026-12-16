# repo-07: one fact, one place

**Rule.** Each fact is written once; every other place derives it or cites it, never restates it. *Question:* which single place holds each fact this change touches, and does every other place derive it or cite it (file:line)?
- Hook rules: only the `RULES` table in `tools/hook_contract.py`. `docs/STRUCTURE.md` and [hook-02](hook-02-shape-and-contract.md) carry sections generated from it. *Question:* are the hook rules written only in the `RULES` table of `tools/hook_contract.py`, with generated sections elsewhere (`docs --check` last line)?
- The Mozilla tag: only `UPSTREAM.json`. *Question:* does the Mozilla tag appear only in `UPSTREAM.json` (grep for the tag, count)?
- The gtest suites: only `tools/gtest-suites.json` ([repo-06](repo-06-what-a-tool-can-write-a-tool-writes.md)). *Question:* are the gtest suites listed only in `tools/gtest-suites.json` (grep)?
- The inventory: only the `inventory` of each folder's `MANIFEST.json`, one record per Mozilla file the folder holds lines of; a `tools/inventory.json` is a second copy and `check` refuses it. *Question:* is the inventory only in the `inventory` of each folder's `MANIFEST.json`, with no `tools/inventory.json`?
- Ceilings: one budget file per kind of ceiling; a one-off realignment file does not stay. *Question:* is there one budget file per kind of ceiling, and no one-off realignment file (list `tools/*budget*.json`)?
- The lines a hook adds or removes: only the folder's `hooks.patch`; an inventory record has no `evidence` field. *Question:* are the lines a hook adds or removes held only in the folder's `hooks.patch`, with no `evidence` field in an inventory record (grep)?

**Enforced by.** `python tools/engine.py docs --check` fails when a generated section differs from the generator's output (`docs --write` rewrites it). A test fails when the Mozilla tag appears in a file other than `UPSTREAM.json`, when two budget files carry the same kind of ceiling, or when an inventory record (in a `MANIFEST.json`) has an `evidence` field.

**Why.** A fact written in several places (a suite list, a budget, the tag, a hook rule) ends as copies that differ, and a reader cannot tell which copy is true.

**Files.** `tools/hook_contract.py` (`RULES`), `tools/engine.py` (`docs`), `docs/STRUCTURE.md`, `docs/decisions/hook-02-shape-and-contract.md`, `UPSTREAM.json`, `tools/*budget*.json`.

**Don't.**
- Edit a generated section by hand: change `RULES` and run `docs --write`. *Question:* does `python tools/engine.py docs --check` pass, so that no generated section was edited by hand (last line)?
- Copy the tag, a rule or a suite list into a document, script or workflow: read the one place. *Question:* does any document, script or workflow restate the tag, a rule or a suite list instead of reading the one place (grep)?
- Add a budget file for a ceiling that already has one. *Question:* does each kind of ceiling still have exactly one budget file (list)?
