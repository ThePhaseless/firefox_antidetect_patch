# platform/ci

Category: build
Prefs: none read directly
Test: scripts/ci/test_ci.py (the release plan, the judges and the floors of their cases), run by checks.yml

## What it does

Builds, checks, gates and publishes the engine on GitHub and on the Ubicloud runners. It holds no hook: every file is ours.

- `release.yml` builds both legs (Windows and Linux) and drafts the release; `publish.yml` writes the seal and the draft of a gated build; `republish.yml` gates and publishes an existing build without rebuilding; `release-closed.yml` checks that a release left no row in the series.
- `checks.yml` is every check that guards main, called by the series' rounds and by `release.yml`.
- `gate.yml` is the gate of a build (drive, hidden desktop, WebGL, host, the wrapper's suites); `gate-only.yml`, `published-gate.yml` and `verify-assets.yml` run it, or a part of it, on a build that exists.
- `cargo-tests.yml`, `xpcshell.yml`, `official-suite.yml`, `package-ab.yml` and `hook-tests-judge.yml` are suites of their own; the judge is red when a test a `HOOKS.json` names did not run and pass.
- `py-deps.yml` and `linux-deps.yml` read the Python and Ubuntu packages once per run.
- `scripts/release_plan.py`, `release_gates.py`, `validate_release.py`, `make_seal.py` decide what a run is, gate a staged tree, validate a release and write its seal; `linux_sanitize.py`, `runtime_imports.py`, `stock_parity.py`, `library_parity.py`, `toolchain_parity.py` and `check_*.py` judge the binary and the tree.
- `scripts/ci/` holds the steps of the legs and the tests of all of the above.

## Rules its tests hold

- A Python file of `scripts/` or `build/stealth*` does not define a name twice, and a script of `scripts/` that no workflow, script or build file names fails (`scripts/ci/test_release_checks.py`).
- The names of the release assets agree with the version the tree builds (`scripts/check_release_naming.py`).

## Shape

chosen: hooks=0 files=0 removed=0 conflicts=0; our jobs added to the task graph of Mozilla in taskcluster/: hooks=1 files=1 removed=0 conflicts=0; why that graph runs on Taskcluster workers and our builds and gates run on GitHub and Ubicloud runners.

The other shape would need at least one hunk in .taskcluster.yml at the root, which decides when the graph of Mozilla is made and names no GitHub event: it answers hg pushes, cron and actions.
A task described there is scheduled by the Taskcluster service of Mozilla: no GitHub workflow reads it, so the workflows of this folder would still be needed to start every job.
