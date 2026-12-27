"""The commit "main" stands for in every comparison: origin/main, or the commit SERIES_COMPARE_BASE names.

A branch born before main's newest commits (one that was never merged, a red-on-old branch) lacks the rows main added since. Compared with
origin/main it is told that main's rows are gone; compared with the commit it was born from it is clean. These tests build a small series in
which main has a row of tools/hook-budget-raises.json that the branch lacks, and show:

  * engine.compare_ref is the one place that names the ref the budget readers use, and the budget readers read it;
  * a base that does not resolve, or that is not an ancestor of HEAD, is refused with the rule hook-03, by `check`;
  * under GitHub Actions no base is accepted, whatever it names.

    python -m pytest -q tools/tests/test_export_compare_base.py
"""
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402
from test_export_writes_the_series import FOLDER, git, world  # noqa: E402,F401  (fixtures)

ENV = "SERIES_COMPARE_BASE"        # the variable engine.compare_ref reads
MAINS_ROW = {"file": "a/A.cpp", "from": 4, "to": 6, "folder": FOLDER, "reason": "a wanted growth", "decided_by": "the pm",
             "date": "2026-11-01", "test": "tools/tests/test_x.py::test_x"}


@pytest.fixture(autouse=True)
def no_base_in_the_environment(monkeypatch):
    """The variable is the subject here: no value of the shell that runs these tests is in them."""
    monkeypatch.delenv(ENV, raising=False)
    monkeypatch.delenv("GITHUB_ACTIONS", raising=False)       # a base is refused under Actions: the tests that set one are not run as CI


@pytest.fixture
def born_before_main(world):
    """(series, source, head, base, newer): the checkout is at `base`; origin/main is `newer`, a commit after it that adds a row to the
    register of raises. The branch lacks that row."""
    series, source, head = world
    base = git(series, "rev-parse", "HEAD")
    (series / "tools" / "hook-budget-raises.json").write_text(json.dumps([MAINS_ROW], indent=1) + "\n", encoding="utf-8")
    git(series, "add", "tools/hook-budget-raises.json")
    git(series, "commit", "-qm", "main moved on")
    newer = git(series, "rev-parse", "HEAD")
    git(series, "update-ref", "refs/remotes/origin/main", newer)
    git(series, "reset", "-q", "--hard", base)
    return series, source, head, base, newer


def test_compare_ref_is_origin_main_unless_the_variable_names_a_commit(monkeypatch):
    assert engine.compare_ref() == "origin/main"
    head = git(engine.ROOT, "rev-parse", "HEAD")                   # a commit that is an ancestor of HEAD
    monkeypatch.setenv(ENV, head)
    assert engine.compare_ref() == head


def test_the_budget_readers_read_the_compare_ref(born_before_main, monkeypatch):
    series, source, head, base, newer = born_before_main
    with engine.rebased(series):
        assert engine.load_main_raises() == [MAINS_ROW]
        monkeypatch.setenv(ENV, base)
        assert engine.load_main_raises() == []
        assert json.loads(engine.main_budget_text("hook-budget.json")) == {}


def check_with(series, value, **env):
    """`python tools/engine.py check` of the toy series with SERIES_COMPARE_BASE=`value`."""
    return subprocess.run([sys.executable, str(series / "tools" / "engine.py"), "check"], cwd=series, capture_output=True, text=True,
                          env={**os.environ, ENV: value, **env})


def test_check_without_a_base_reports_main_s_newer_row_as_gone_and_with_the_branch_s_base_does_not(born_before_main):
    series, source, head, base, newer = born_before_main
    bare = subprocess.run([sys.executable, str(series / "tools" / "engine.py"), "check"], cwd=series, capture_output=True, text=True,
                          env={k: v for k, v in os.environ.items() if k not in (ENV, "GITHUB_ACTIONS")})
    out = bare.stdout + bare.stderr
    assert "main's row of a/A.cpp (4 to 6) is gone or changed" in out, out
    assert "Rule: docs/decisions/hook-03-budgets-and-debt-only-go-down.md" in out, out
    based = check_with(series, base)
    assert "main's row" not in based.stdout + based.stderr, based.stdout + based.stderr


def test_check_with_a_base_that_is_not_an_ancestor_is_refused(born_before_main):
    series, source, head, base, newer = born_before_main
    done = check_with(series, newer)          # main's own commit is after the branch
    out = done.stdout + done.stderr
    assert done.returncode != 0 and "it is not an ancestor of HEAD" in out, out
    assert "FAIL environment variable %s=" % ENV in out and "Rule: docs/decisions/hook-03" in out and "\nnext: " in out, out


def test_check_with_a_base_that_does_not_resolve_is_refused(born_before_main):
    series, source, head, base, newer = born_before_main
    done = check_with(series, "0" * 40)
    out = done.stdout + done.stderr
    assert done.returncode != 0 and "it does not resolve to a commit in this repository" in out, out
    assert "Rule: docs/decisions/hook-03" in out and "\nnext: " in out, out


def test_under_github_actions_the_variable_is_refused_even_for_a_valid_ancestor(born_before_main):
    series, source, head, base, newer = born_before_main
    done = check_with(series, base, GITHUB_ACTIONS="true")
    out = done.stdout + done.stderr
    assert done.returncode != 0 and "a workflow must not be able to move main" in out, out
    assert "Rule: docs/decisions/hook-03" in out and "\nnext: " in out, out


def test_a_valid_ancestor_outside_actions_still_works(born_before_main, monkeypatch):
    series, source, head, base, newer = born_before_main
    done = check_with(series, base)
    out = done.stdout + done.stderr         # the toy is not exported yet, so other failures stand; none of them is about the base
    assert not any(text in out for text in ("FAIL environment variable", "not an ancestor", "does not resolve", "main's row")), out
    monkeypatch.setenv(ENV, base)
    with engine.rebased(series):
        assert engine.compare_ref() == base
