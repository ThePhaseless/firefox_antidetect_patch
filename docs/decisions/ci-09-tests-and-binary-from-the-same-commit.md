# ci-09: tests and binary come from the same commit

**Rule.** A test of the engine's behaviour runs against a binary built from the same series commit as the test. A run that takes a binary it did not build (a published release, another run's build) takes the tests from that binary's series commit (the seal's `series_commit`), never from the branch head. A test changed after a release is tested against the next build, not against that release. *Question:* does `test_tests_and_binary_come_from_the_same_commit` pass, and which step of each job that takes another binary checks out the tests at the seal's `series_commit` (file:line)?

**Enforced by.** The test `test_tests_and_binary_come_from_the_same_commit` in `platform/ci/src/scripts/ci/test_ab_package.py`, over every workflow: every job that downloads a binary of another run or of a release checks out the tests at that binary's series commit (`scripts/ci/binary_series.py`), or proves the two commits equal; a job that runs no test of the engine on it (a comparator of two binaries, a publisher, the wrapper's suites) is declared with its reason.

**Why.** A test newer than the binary fails on what changed between the two commits (a console message, for one), so the red is on the test and says nothing about the engine.

**Files.** `platform/ci/src/scripts/ci/binary_series.py`, `platform/ci/src/.github/workflows/gate.yml` (job `gate`), `platform/ci/src/.github/workflows/xpcshell.yml` (job `xpcshell`), `platform/ci/src/scripts/ci/test_ab_package.py`.

**Don't.**
- Run the tests of the branch head on a published release or on another run's build. *Question:* does any job run the branch head's tests on a published release or on another run's build (the checkout `ref` of each such job)?
- Skip or loosen a test that is red only because it is newer than the binary: take the binary's tests. *Question:* is every test that is red only because it is newer than the binary run at the binary's commit, with no skip and no loosened assertion (`git diff`)?
- Add a job that takes another binary without declaring how it meets this rule. *Question:* does every job that takes another binary declare in the test how it meets this rule (file:line)?
