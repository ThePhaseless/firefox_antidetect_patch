# ci-02: derived, never written

**Rule.** A reference to something that changes (a release of the engine, a build run, a version of the core or the wrapper, a commit of another repository) is resolved at run time from its source of truth: the latest published release (`scripts/ci/published_release.py`), the seal of that release (build, series commit), the version the wrapper pins (the core), a branch head. A workflow input may name one explicitly, and then it wins. *Question:* which source of truth resolves each changing reference at run time (script and file:line), and does an explicit workflow input win?

**Enforced by.** The rule test `test_no_workflow_or_script_writes_a_reference_that_changes` in `platform/ci/src/scripts/ci/test_ab_package.py`, over every workflow and CI script: no literal `firefox-<N>` tag, no run id (a number of 8 or more digits in a ref, an input or an environment value), no version `\d+\.\d+\.\d+` of the core or the wrapper, outside input descriptions and comments.

**Why.** A written reference goes stale: a tag typed as the baseline stays after a newer release is published, and the artifacts of a run expire. The latest published release and its seal are current at every run.

**Files.** `platform/ci/src/scripts/ci/published_release.py`, the workflows under `platform/ci/src/.github/workflows/` (copied to `.github/workflows/` by `export`), `platform/ci/src/scripts/ci/node_bootstrap.sh` (the address of a release file from its tag and name), `platform/ci/src/scripts/ci/test_ab_package.py`.

**Don't.**
- Write a release tag, a run id, an asset id or a core or wrapper version as a value in a workflow or a CI script. *Question:* does `test_no_workflow_or_script_writes_a_reference_that_changes` pass, with no tag, run id, asset id or version written in a workflow or CI script?
- Keep a run's artifacts as a baseline: they expire; a published release does not. *Question:* does every baseline come from a published release, never from a run's artifacts (step and file:line)?
- Widen the rule test's exceptions to let a written reference through: resolve it. *Question:* is the exception list of that rule test unchanged against `origin/main` (`git diff` output)?
