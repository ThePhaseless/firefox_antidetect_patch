# hook-04: one test per hook

**Rule.** Every hook names in its `HOOKS.json` entry a test of behaviour with a negative control, and the name goes also on the `Test:` line of the folder's `FEATURE.md`. *Question:* which behaviour test with a negative control does each hook name in `HOOKS.json` and on the `Test:` line of `FEATURE.md`?
- A hook that depends on whether the engine is on: the same test reads the value with the engine off (stock Firefox) and on (the declared value); the two must differ, and the declared value is one no runner has. The test fails if the hook is removed or inverted. *Question:* does the test read the value with the engine off and on, with a declared value no runner has, and fail when the hook is removed or inverted (file:line, red run)?
- A hook with no condition (something removed from the build for everyone): the test proves the effect, and `HOOKS.json` proves the hook is there. *Question:* which test proves the effect of the unconditional hook, and which `HOOKS.json` entry proves the hook is there?
- A rebuilt hook keeps the behaviour tests it had, untouched. One test may be named by several hooks, if it would fail without each of them. *Question:* does the rebuilt hook keep its behaviour tests untouched (`git diff` of the test files), and would a test named by several hooks fail without each?
- A test that reads source text (counts markers, looks for a hook's line, asserts a Mozilla file is absent) is not a test of behaviour: `HOOKS.json` already proves the presence. Rewrite it to assert the only entry ("the only place in the tree that builds X is under our guard", which fails when Mozilla adds a second one), or delete it. *Question:* does any test read source text (counts markers, looks for a hook's line, asserts a Mozilla file absent), and is it rewritten to assert the only entry or deleted?

The grammar of `test` (`gtest:`, `node:`, `py:`, `wrapper:`, `cargo:`, `xpcshell:`) is in [STRUCTURE.md](../STRUCTURE.md); `check` fails when the named test does not exist. A hook with no test is debt T1, an anchor without `anchor` and `why` is T2, and a test that no round runs is T3. *Question:* does each `test` value use one of the listed prefixes and name an existing test (`check`), and are there no T1, T2 or T3 entries?

**Why.** A hook is one line, so removing it by mistake in a merge looks like nothing. Only a test that fails without it makes the loss visible. A test of the text of the source keeps passing when the behaviour is gone.

**Files.** `<folder>/HOOKS.json`, `<folder>/FEATURE.md`, `tools/hooks_list.py` (grammar), `tools/hook_tests_judge.py` (every named test exists in a run's results and passed), `tools/hook_contract.py` (T1-T3).

**Don't.**
- Name a test that passes with the hook removed. *Question:* does the named test fail when the hook is removed (the red run on the old code)?
- Name a test no round runs; it is debt T3. *Question:* which job of which round runs the named test, so that no T3 debt exists (run URL)?
- Write a test that only greps the source. *Question:* does any test of the change only grep source text, instead of reading a value or an effect?
