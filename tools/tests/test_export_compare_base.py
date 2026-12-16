"""`export --compare-base <rev>`: the export, its gate, and the check and tests the gate runs compare "main" with that commit.

A branch born before main's newest commits (one that was never merged, a red-on-old branch) lacks the rows main added since. Compared
with origin/main it is told that main's rows are gone. Compared with the commit it was born from it is clean. These tests build a small
series in which main has a row of tools/hook-budget-raises.json that the branch lacks, and show:

  * without the option the gate reports main's newer row as gone (the reproduction);
  * with the branch's base the gate is green: the check and the tests of the scratch tree read the base through SERIES_COMPARE_BASE;
  * a base that does not resolve, or that is not an ancestor of HEAD, is refused with the rule hook-03;
  * the export prints, once and early, which base it compares with;
  * engine.compare_ref is the one place that names the ref the budget readers use.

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
import export_gate  # noqa: E402
from test_export_gate_tests_what_it_writes import FOLDER, OURS, TAG, git, no_engine_tree, temp_dir_of_the_test, world  # noqa: E402,F401  (fixtures)

ENV = "SERIES_COMPARE_BASE"        # the variable the gate sets and engine.compare_ref reads
MAINS_ROW = {"file": "a/A.cpp", "from": 4, "to": 6, "folder": FOLDER, "reason": "a wanted growth", "decided_by": "the pm",
             "date": "2026-11-01", "test": "tools/tests/test_x.py::test_x"}


@pytest.fixture(autouse=True)
def no_base_in_the_environment(monkeypatch):
    """The variable is the subject here: no value of the shell that runs these tests is in them."""
    monkeypatch.delenv(ENV, raising=False)
    monkeypatch.delenv("ENGINE_NODE_GATE_TREE", raising=False)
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


def gate(world_parts, compare_base):
    series, source, head = world_parts
    with engine.rebased(series):
        export_gate.gate(source, head, lambda scratch: engine.export_into(scratch, source, TAG, head, {OURS: FOLDER}), series, **({"compare_base": compare_base} if compare_base else {}))


def cli(series, *args):
    """`python tools/engine.py export ...` of the toy series, as the command line runs it."""
    return subprocess.run([sys.executable, str(series / "tools" / "engine.py"), "export", *args], cwd=series, capture_output=True, text=True,
                          env={k: v for k, v in os.environ.items() if k not in (ENV, "ENGINE_NODE_GATE_TREE")})


def test_without_the_option_main_s_newer_row_is_reported_gone(born_before_main):
    series, source, head, base, newer = born_before_main
    with pytest.raises(SystemExit) as stopped:
        gate((series, source, head), None)
    message = str(stopped.value)
    assert "main's row of a/A.cpp (4 to 6) is gone or changed" in message, message
    assert "Rule: docs/decisions/hook-03-budgets-and-debt-only-go-down.md" in message, message


def test_with_the_branch_s_base_the_gate_is_clean_and_the_checkout_takes_the_export(born_before_main):
    series, source, head, base, newer = born_before_main
    with engine.rebased(series):
        chosen = engine.choose_compare_base(base)
    assert chosen == base
    gate((series, source, head), chosen)
    assert (series / "SERIES").read_text(encoding="utf-8") == FOLDER + "\n"
    assert json.loads((series / "tools" / "hook-budget-raises.json").read_text(encoding="utf-8")) == [], "the branch's own register is not touched"


def test_the_gate_hands_the_base_to_its_check_and_its_tests_in_the_environment(monkeypatch, tmp_path):
    seen = []
    monkeypatch.setattr(export_gate.subprocess, "run", lambda command, **kw: seen.append(kw["env"].get(ENV, "<none>"))
                        or subprocess.CompletedProcess(command, 0, "ok\n", ""))
    export_gate.run_series_check(tmp_path, None, "abc123")
    export_gate.run_series_tests(tmp_path, compare_base="abc123")
    export_gate.run_series_check(tmp_path)
    assert seen == ["abc123", "abc123", "<none>"]


def test_a_base_in_the_shell_does_not_reach_a_gate_that_was_given_none(monkeypatch, tmp_path):
    monkeypatch.setenv(ENV, "from-the-shell")
    assert ENV not in export_gate.compare_env(None)
    assert export_gate.compare_env("abc")[ENV] == "abc"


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


def test_a_base_that_does_not_resolve_is_refused(born_before_main):
    series, source, head, base, newer = born_before_main
    done = cli(series, "--source", str(source), "--compare-base", "0" * 40)
    out = done.stdout + done.stderr
    assert done.returncode != 0 and "FAIL python tools/engine.py export --compare-base " in out, out
    assert "it does not resolve to a commit in this repository" in out and "Rule: docs/decisions/hook-03" in out, out
    assert "\nnext: " in out


def test_a_base_that_is_not_an_ancestor_of_head_is_refused_and_the_message_says_so(born_before_main):
    series, source, head, base, newer = born_before_main
    # `newer` is main's commit: it is after the branch, so it is not in HEAD's history; an unrelated root commit is not either
    unrelated = git(series, "commit-tree", "HEAD^{tree}", "-m", "unrelated")
    for rev in (newer, unrelated):
        done = cli(series, "--source", str(source), "--compare-base", rev)
        out = done.stdout + done.stderr
        assert done.returncode != 0 and "it is not an ancestor of HEAD" in out, out
        assert "Rule: docs/decisions/hook-03" in out and "\nnext: " in out, out
        assert "export: compared with" not in out


def test_the_export_prints_which_base_it_compares_with_once_and_early(born_before_main):
    series, source, head, base, newer = born_before_main
    done = cli(series, "--source", str(source), "--compare-base", base[:20])       # the gate then stops at the missing engine tree: after the line
    assert done.stdout.count("export: compared with") == 1, done.stdout + done.stderr
    assert "export: compared with --compare-base %s\n" % base[:12] in done.stdout, done.stdout
    assert "ENGINE_NODE_GATE_TREE" in done.stderr, done.stderr


def test_the_export_without_the_option_prints_that_it_compares_with_origin_main(born_before_main):
    series, source, head, base, newer = born_before_main
    done = cli(series, "--source", str(source))
    assert "export: compared with origin/main (%s)\n" % newer[:12] in done.stdout, done.stdout + done.stderr
    assert done.stdout.count("export: compared with") == 1


def check_with(series, value, **env):
    """`python tools/engine.py check` of the toy series with SERIES_COMPARE_BASE=`value`."""
    return subprocess.run([sys.executable, str(series / "tools" / "engine.py"), "check"], cwd=series, capture_output=True, text=True,
                          env={**os.environ, ENV: value, **env})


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
    # the option is a way to set it: refused the same
    done = subprocess.run([sys.executable, str(series / "tools" / "engine.py"), "export", "--source", str(source), "--compare-base", base],
                          cwd=series, capture_output=True, text=True, env={**os.environ, "GITHUB_ACTIONS": "true"})
    assert done.returncode != 0 and "a workflow must not be able to move main" in done.stdout + done.stderr


def test_a_valid_ancestor_outside_actions_still_works(born_before_main, monkeypatch):
    series, source, head, base, newer = born_before_main
    done = check_with(series, base)
    out = done.stdout + done.stderr         # the toy is not exported yet, so other failures stand; none of them is about the base
    assert not any(text in out for text in ("FAIL environment variable", "not an ancestor", "does not resolve", "main's row")), out
    monkeypatch.setenv(ENV, base)
    with engine.rebased(series):
        assert engine.compare_ref() == base
