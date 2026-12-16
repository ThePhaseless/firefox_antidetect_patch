"""A test that says again, over the whole series, what check's churn rule (C18) says declares it, next to itself (series-01).

The export gate lets such a test through as a `TODO after export` line when check's own C18 was tolerated for the hunks the export made (a new hunk
with no row in tools/churn.json yet). It finds those tests by `@pytest.mark.restates_churn` on the `def` (tools/export_gate.py restating_churn), so no
list in the gate can be forgotten. This file finds, in the syntax tree of every test of tools/tests, the tests that run that rule over the real series
and are red until the mark is there.

A test runs the churn rule over the real series when the test, the module-level helpers it calls and the fixtures it takes (by name, followed
transitively) hold both:
  * an entry into the rule: a call of `churn_violations`, a call of `run_series_check`, `engine.check(...)` or `engine.contract_problems(...)` with
    `against_main` true (what the pull request's `check` runs; the default of `engine.check()` leaves C18 out), or a command line of `engine.py check`;
  * the real root: `engine.ROOT`, `ROOT`, `REPO` or `TOOLS.parent`, which is where a test names the series it reads or copies;
and none of the stubs that put another series or another judge in its place: `monkeypatch.setattr` of `ROOT`, `churn_violations`,
`contract_problems`, `run_series_check`, or a call of `engine.rebased`.

Not asked for the mark: a test whose reached nodes assert that the check is red, `assert <expr>.returncode != 0` (that exact shape and no other). Its own
assertions name the failure it expects, so a C18 red on top of the one it expects changes nothing: measured, with one churn row removed the hand-edit
test that asserts `returncode != 0` stays green. A mark on it would let a red test through the export gate.

What it cannot see: a root that reaches the test by another name, or a command line built far from the test (`run("check")` of another helper). Those
tests are not asked for the mark; none goes red on C18 today (the whole of tools/tests was run with a churn row removed: two tests were red, both marked).

    python -m pytest -q tools/tests/test_restating_tests_are_declared.py
"""
import ast
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parent
sys.path.insert(0, str(TOOLS))
import export_gate  # noqa: E402
from failure import fail  # noqa: E402

RULE = "series-01-export-is-the-only-writer"
MARK = "restates_churn"
ROOTS = {"engine.ROOT", "ROOT", "REPO", "TOOLS.parent"}
ENTRY_CALLS = {"churn_violations", "run_series_check"}
STUBBED = {"ROOT", "churn_violations", "contract_problems", "run_series_check"}


def _called(node: ast.AST) -> str:
    """The name a call goes by: `f` of `f(...)` and `g` of `x.g(...)`."""
    func = node.func
    return func.id if isinstance(func, ast.Name) else func.attr if isinstance(func, ast.Attribute) else ""


def _names(node: ast.AST) -> set:
    return {n.id for n in ast.walk(node) if isinstance(n, ast.Name)} | {a.arg for n in ast.walk(node) if isinstance(n, ast.arguments) for a in n.args + n.kwonlyargs}


def _reach(module: ast.Module, test: ast.FunctionDef) -> list:
    """The test and every module-level function it names (a helper it calls, a fixture it takes), followed transitively."""
    functions = {n.name: n for n in module.body if isinstance(n, ast.FunctionDef)}
    seen, todo = {}, [test]
    while todo:
        node = todo.pop()
        if node.name in seen:
            continue
        seen[node.name] = node
        todo += [functions[name] for name in _names(node) if name in functions and name != node.name]
    return list(seen.values())


def _is_entry(node: ast.AST) -> bool:
    if isinstance(node, ast.Call):
        name = _called(node)
        if name in ENTRY_CALLS:
            return True
        if name in ("check", "contract_problems") and isinstance(node.func, ast.Attribute) and ast.unparse(node.func.value) == "engine":
            keyword = {k.arg: k.value for k in node.keywords}.get("against_main")
            positional = node.args[2] if name == "check" and len(node.args) > 2 else None
            return any(isinstance(v, ast.Constant) and v.value is True for v in (keyword, positional))
    if isinstance(node, (ast.List, ast.Tuple)):
        parts = [ast.unparse(e) for e in node.elts]
        return "'check'" in parts and any("engine.py" in p for p in parts)
    return False


def _is_stub(node: ast.AST) -> bool:
    if isinstance(node, ast.Call):
        if _called(node) == "rebased":
            return True
        if _called(node) == "setattr":
            return any(isinstance(a, ast.Constant) and a.value in STUBBED for a in node.args)
    return False


def _expects_red(node: ast.AST) -> bool:
    """`assert <expr>.returncode != 0`: the test expects check to fail, so a C18 failure is no reason for it to be red."""
    if not (isinstance(node, ast.Assert) and isinstance(node.test, ast.Compare)):
        return False
    compare = node.test
    return (isinstance(compare.left, ast.Attribute) and compare.left.attr == "returncode" and len(compare.ops) == 1 and isinstance(compare.ops[0], ast.NotEq)
            and len(compare.comparators) == 1 and isinstance(compare.comparators[0], ast.Constant) and compare.comparators[0].value == 0
            and not isinstance(compare.comparators[0].value, bool))


def restating_tests(module: ast.Module) -> list:
    """The test functions of `module` that run the churn rule over the real series: [(name, marked)]."""
    out = []
    for test in module.body:
        if not (isinstance(test, ast.FunctionDef) and test.name.startswith("test")):
            continue
        nodes = [n for f in _reach(module, test) for n in ast.walk(f)]
        real = any(isinstance(n, (ast.Name, ast.Attribute)) and ast.unparse(n) in ROOTS for n in nodes)
        if real and any(_is_entry(n) for n in nodes) and not any(_is_stub(n) or _expects_red(n) for n in nodes):
            out.append((test.name, any(ast.unparse(d).split("(")[0] == "pytest.mark." + MARK for d in test.decorator_list)))
    return out


def undeclared(tests: Path) -> list:
    """Every test of `tests` that restates the churn rule and has no mark: its id."""
    found = []
    for path in sorted(tests.glob("test_*.py")):
        module = ast.parse(path.read_text(encoding="utf-8"))
        found += ["tools/tests/%s::%s" % (path.name, name) for name, marked in restating_tests(module) if not marked]
    return found


def test_every_test_that_runs_the_churn_rule_over_the_real_series_declares_it():
    missing = undeclared(TOOLS / "tests")
    assert not missing, "\n".join(str(fail(
        test, "it runs check's churn rule (C18) over the real series and has no `@pytest.mark.restates_churn`, so an export with a new hunk and "
        "no churn row in tools/churn.json is refused for it, although check's own C18 is let through",
        "put `@pytest.mark.restates_churn` on the line above `def %s`" % test.split("::")[1], RULE)) for test in missing)


def test_the_gate_reads_the_declaration_of_every_test_this_file_finds():
    found = {test for test in export_gate.restating_churn(REPO)}
    marked = set()
    for path in sorted((TOOLS / "tests").glob("test_*.py")):
        marked |= {"tools/tests/%s::%s" % (path.name, name) for name, declared in restating_tests(ast.parse(path.read_text(encoding="utf-8"))) if declared}
    assert marked <= found, sorted(marked - found)


SOURCE = '''
import subprocess
import sys
from pathlib import Path

import pytest

import engine
REPO = Path(__file__).resolve().parents[2]


def check(root):
    return subprocess.run([sys.executable, "tools/engine.py", "check"], cwd=root)


@pytest.fixture
def series(tmp_path):
    return REPO


{decorator}
def test_the_series_passes_check(series):
    assert check(series).returncode == 0


def test_check_of_the_series_is_expected_red(series):
    done = check(series)
    assert done.returncode != 0, done.stdout


def test_the_churn_of_the_root():
    assert engine.check(None, None, True) == 0 or [v for v in hc.churn_violations(engine.ROOT)] == []


def test_a_toy_series(tmp_path):
    assert check(tmp_path).returncode == 0


def test_a_stubbed_judge(monkeypatch):
    monkeypatch.setattr(hc, "churn_violations", lambda root: [])
    assert hc.churn_violations(engine.ROOT) == []


def test_check_with_the_default_leaves_c18_out():
    assert engine.check() == 0 and REPO
'''


@pytest.mark.parametrize("decorator, expected", [("", [("test_the_series_passes_check", False), ("test_the_churn_of_the_root", False)]),
                                                 ("@pytest.mark.restates_churn", [("test_the_series_passes_check", True), ("test_the_churn_of_the_root", False)])])
def test_the_finder_sees_a_test_that_reruns_check_by_a_helper_and_a_fixture_and_skips_a_toy_a_stub_and_the_default(decorator, expected):
    found = restating_tests(ast.parse(SOURCE.replace("{decorator}", decorator)))
    assert found == expected
    assert "test_check_of_the_series_is_expected_red" not in [name for name, _ in found]
