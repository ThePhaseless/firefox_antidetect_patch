"""package-ab reads two trees of the series and main's copy of one file, so its checkout of the series is one commit deep and the rest is fetched by name (rule ci-14).

What the job reads of `engine-series`, all in package-ab.yml and platform/ci/src/scripts/ci/ab_package.py:
  * the files of the checkout itself (the working tree at the pushed commit): `pytest tools/tests`, `published_release.py`;
  * the commit FROM (the published release's series commit) and the commit TO (the candidate's): `git diff --name-only FROM TO` and `git show FROM:<path>`
    (`explain`, ab_package.py), `git rev-parse --verify TO^{commit}` and `git show TO:<path>` (`load_rows_at`, `--rows-at`): two trees, never the history
    between them; the step "The A/B of the manifests" fetches by sha a commit the checkout lacks;
  * `origin/main:<file>` (`declared_by_branch`, and tools/tests through engine.compare_ref): one commit of main, as the `rules` job of checks.yml fetches it.
Nothing reads a tag, another branch or the history. A checkout with fetch-depth 0 took 10 min 38 s in the run 48882421045 (job 150369918065) and the job (15 minutes)
was cancelled; the other checkouts of the series take one or two seconds.

    python -m pytest -q tools/tests/test_package_ab_checkout_fetches_only_what_it_reads.py
"""
import re
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]
RULE = "ci-14 (package-ab fetches what it reads: two commits by sha and main, not the history of every branch and tag)"
# main of the series is the commit this run pinned (SERIES_MAIN, the output series_main of the job `mains`), never the branch name: the branch moves during a run
FETCH_MAIN = re.compile(r'git fetch\b(?=[^\n]*--depth[ =]1)(?=[^\n]*\borigin\b)[^\n]*"\+\$\{?SERIES_MAIN\}?:refs/remotes/origin/main"')


def steps():
    doc = yaml.safe_load((ROOT / ".github" / "workflows" / "package-ab.yml").read_text(encoding="utf-8"))
    return doc["jobs"]["package-ab"]["steps"]


def series_checkout_index(all_steps):
    found = [i for i, s in enumerate(all_steps) if str(s.get("uses", "")).startswith("actions/checkout@") and s["with"].get("path") == "engine-series"]
    assert len(found) == 1, "FAIL package-ab.yml / package-ab: expected one checkout of the series into engine-series, found %d. Rule: %s" % (len(found), RULE)
    return found[0]


def test_the_series_checkout_is_one_commit_deep_without_tags():
    all_steps = steps()
    with_ = all_steps[series_checkout_index(all_steps)]["with"]
    assert with_.get("fetch-depth") == 1, ("FAIL package-ab.yml / package-ab: the checkout of engine-series has fetch-depth %r; the job reads two trees by sha, main's copy of one file "
                                          "and the working tree, never the history (fetch-depth 0 took 10 min 38 s in run 48882421045). Fix: fetch-depth: 1. Rule: %s"
                                          % (with_.get("fetch-depth"), RULE))
    assert not with_.get("fetch-tags"), "no tags: nothing in the job reads one"


def test_main_is_fetched_one_commit_deep_before_the_series_tests_read_it():
    all_steps = steps()
    at = series_checkout_index(all_steps)
    fetch = [i for i, s in enumerate(all_steps) if i > at and FETCH_MAIN.search(str(s.get("run", "")))]
    assert fetch, ("FAIL package-ab.yml / package-ab: no step fetches main one commit deep into refs/remotes/origin/main after the checkout; tools/tests (engine.compare_ref) "
                   "and the 'declared by this branch' list of ab_package.py read origin/main. Fix: `git fetch --no-tags --depth=1 origin \"+$SERIES_MAIN:refs/remotes/origin/main\"` "
                   "in engine-series, with SERIES_MAIN: ${{ needs.mains.outputs.series_main }}. Rule: %s" % RULE)
    first = fetch[0]
    assert all_steps[first].get("working-directory") == "engine-series" and all_steps[first].get("shell") == "bash"
    doc = yaml.safe_load((ROOT / ".github" / "workflows" / "package-ab.yml").read_text(encoding="utf-8"))["jobs"]["package-ab"]
    pinned = (doc.get("env") or {}).get("SERIES_MAIN") or all_steps[first].get("env", {}).get("SERIES_MAIN")
    assert pinned == "${{ needs.mains.outputs.series_main }}", "the fetch reads the series' main this run pinned, not the branch name (got %r)" % pinned
    for i in range(at + 1, first):
        assert "pytest" not in str(all_steps[i].get("run", "")), "step %r runs the series' tests before main is fetched. Rule: %s" % (all_steps[i].get("name"), RULE)


def test_a_commit_the_checkout_lacks_is_fetched_one_commit_deep():
    comparison = next(s for s in steps() if s.get("name") == "The A/B of the manifests, per leg")
    fetches = [l.strip() for l in comparison["run"].splitlines() if "git -C engine-series" in l and " fetch " in l]
    assert fetches, "the step that compares the manifests fetches FROM and TO by sha when the checkout lacks them"
    for line in fetches:
        assert "--depth=1" in line and "--no-tags" in line, ("FAIL package-ab.yml / The A/B of the manifests: `%s` fetches a commit with its history (the checkout is shallow, so the whole "
                                                            "history of the commit comes with it); the job reads its tree only. Fix: git fetch --no-tags --depth=1 origin \"$C\". Rule: %s" % (line, RULE))
