# test-01: in tests no seconds, only outcomes

**Rule.** A Python test of the series states no seconds: no sleep with a number, no threshold on an elapsed time, no number of seconds handed to a wait. A behaviour that has a time (a start, a pace, a timeout) is proved without a clock, on the event the product promises. *Question:* does `test_the_series_has_no_seconds_in_its_tests_but_the_listed_cases` pass, and does a test I wrote or changed hold none of the three kinds?
- The kinds, read from the syntax tree and never from a comment: `sleep` (`time.sleep`, `asyncio.sleep`, `wait_for_timeout` with a nonzero number, literal, constant expression or a name that is one), `elapsed` (a comparison of an elapsed time, a clock minus a clock or a name made from it, with a nonzero number) and `timeout` (a nonzero number as `timeout=` / `deadline=` of a call, as the first number of `.wait()` / `.join()` / `.result()` / `wait_for()`, or as `clock() + number`). A zero, `None`, a function's own default and a decorator (`@pytest.mark.timeout`) are not cases. *Question:* is each form I used for a wait an outcome (an event, a state polled under the harness's limit), none of the three kinds?
- A case is the file, the enclosing function and the kind, never a line. The cases that exist today are the rows of `tools/no-seconds-exceptions.json`, each with its `why`; the list only shrinks: a row `main` does not have is red, a row whose case is gone is red ("remove the row"). *Question:* is every row of the list on `origin/main`, and does each still have its case?

**Enforced by.** `tools/tests/test_no_seconds_in_tests.py`, run by `python -m pytest -q tools/tests` in the job `rules` of `checks.yml`, so on every pull request and every `latitude/*` candidate ([ci-07](ci-07-every-check-runs-before-the-merge.md)). It reads `tools/no-seconds-exceptions.json` from the branch and from `origin/main` (the compare ref the budgets use, fetched once at depth 1 when it is not there; the test stops with a failure if it still is not). While `main` has no copy of the list, the rows are accepted.

**Why.** A threshold on time depends on the load of the runner, not on the product, so the test turns red or green for a reason the product did not give. An outcome on the event the product promises says the same on every runner.

**Files.** `tools/tests/test_no_seconds_in_tests.py`, `tools/no-seconds-exceptions.json`.

**Don't.**
- Add a row to the list to silence a new case: change the test to wait on the outcome. *Question:* does the diff add no row to `tools/no-seconds-exceptions.json`?
- Move a sleep or a threshold out of the scan (into a helper outside the scanned files, a string run as a script, a name the scan cannot trace) to make it green. *Question:* does the diff keep every wait of the changed tests an outcome, with no time hidden behind a helper?
