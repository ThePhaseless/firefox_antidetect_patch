"""Rule T34: every test file is in a suite of a round (a test that no round runs is deleted).

A round is a run of CI before a merge or a release: series.yml and release.yml both call checks.yml, the export gate runs before an export, gate.yml
calls xpcshell.yml on the packaged binary. This file derives, from the files that run the tests, the set of test files a round runs, and is red on a test
file of the series outside that set. The sources of the set (all read as code: the `run:` steps of the workflows, never a comment):

  * `pytest <dir>` in a `run:` step (checks.yml `rules`, package-ab.yml `package-ab`: `pytest tools/tests`), every test_*.py under the directory;
  * a test file named in a `run:` step (checks.yml `tree`: `python3 scripts/test_make_seal.py`, the FILES of its pytest step, ...);
  * `for f in <glob>` over a glob in a `run:` step (checks.yml `tree`: `juggler/tests/*.test.mjs`), the files of the glob in every `<folder>/src`;
  * a `py_junit.py list` step: the pytest files of ours that scripts/ci/py_junit.py lists (the files the series adds, with something to collect);
  * scripts/ci/test_ci.py, when a step runs it: the modules whose `.cases()` it calls;
  * tools/export_gate.py: its CI_SCRIPT_MODULES, its `*.test.mjs` glob and its `test_stealth_*.py` glob of the engine tree;
  * a step `xpcshell_run.py run --list <file>` (xpcshell.yml): the files of that list.

A file in none of them is red unless tools/unrun-tests.json lists it with a why. That list only shrinks: a row main lacks is red, and so is a row whose
file is gone or runs now. gtests are not here: tools/gtest-suites.json lists every suite and `engine.py check` is red on a missing one (gtest_list.problems,
tools/engine.py).

    python -m pytest -q tools/tests/test_every_test_file_is_in_a_suite.py
"""
import ast
import fnmatch
import json
import os
import re
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "platform" / "ci" / "src" / "scripts" / "ci"))
import engine  # noqa: E402

_keep, sys.dont_write_bytecode = sys.dont_write_bytecode, True  # importing a script of the series leaves no __pycache__ in its src (series-01)
try:
    import py_junit  # noqa: E402
finally:
    sys.dont_write_bytecode = _keep

LIST = "tools/unrun-tests.json"
WORKFLOW_DIRS = (".github/workflows", "platform/ci/src/.github/workflows")
RULE = 'rule T34 "every test file is in a suite of a round" (.claude/rules/test.md)'
PY_TEST = ("test_*.py", "*_test.py")
NODE_TEST = ("*.test.js", "*.test.mjs", "*.test.cjs", "test_*.js", "test_*.mjs", "test_*.cjs")
PRUNE = {".git", "node_modules", "__pycache__", ".pytest_cache"}
TEST_NAME = re.compile(r"[\w./-]+\.(?:py|js|mjs|cjs)\b")
FOR_GLOB = re.compile(r"\bfor\s+\w+\s+in\s+([^\s;]*\*[^\s;]*)")
XPCSHELL_LIST = re.compile(r"xpcshell_run\.py\s+run\b.*?--list\s+(\S+)", re.S)
PY_JUNIT_LIST = "py_junit.py list"
FIX = ("put it in a suite a round runs (a test_*.py under tools/tests, a *.test.mjs under juggler/tests, an xpcshell test in xpcshell_tests.json, "
       "or a step of checks.yml that runs it), or delete it; while it is not deleted yet, a row with its why in tools/unrun-tests.json")


def is_test_file(rel):
    name = rel.rsplit("/", 1)[-1]
    return any(fnmatch.fnmatchcase(name, p) for p in PY_TEST + NODE_TEST) and not name.endswith(".sys.mjs")


def files_of(root):
    """Every file of the series, as posix paths: git's list of a checkout, the walk of a folder that is not one."""
    root = Path(root)
    if (root / ".git").exists():
        done = subprocess.run(["git", "-C", str(root), "ls-files", "-z"], capture_output=True, check=True)
        return sorted(p for p in done.stdout.decode("utf-8").split("\0") if p and (root / p).is_file())
    found = []
    for base, dirs, names in os.walk(root):
        dirs[:] = [d for d in dirs if d not in PRUNE]
        found += [(Path(base) / n).relative_to(root).as_posix() for n in names]
    return sorted(found)


def src_folders(root):
    """The `src` folders of the series, two or three deep (fingerprint/js-surface/branding is three deep)."""
    return sorted(set(Path(root).glob("*/*/src")) | set(Path(root).glob("*/*/*/src")))


def at_tree(root, rel):
    """The series files a path of the tree or of the series names: `<root>/<rel>`, or `<folder>/src/<rel>` of each folder."""
    root = Path(root)
    found = [root / rel] if (root / rel).is_file() else []
    found += [src / rel for src in src_folders(root) if (src / rel).is_file()]
    return [p.relative_to(root).as_posix() for p in found]


def runs_of(root):
    """Every `run:` step of the workflows, as (workflow:job, line, text): the text without its comment lines, the continued lines joined."""
    out = []
    for folder in WORKFLOW_DIRS:
        for path in sorted((Path(root) / folder).glob("*.yml")):
            text = path.read_text(encoding="utf-8")
            lines = text.splitlines()
            jobs = (yaml.safe_load(text) or {}).get("jobs") or {}
            for job, body in jobs.items():
                for step in (body or {}).get("steps") or []:
                    run = step.get("run") if isinstance(step, dict) else None
                    if not isinstance(run, str):
                        continue
                    body_lines = [x for x in run.replace("\\\n", " ").splitlines() if not x.strip().startswith("#")]
                    first = next((x.strip() for x in run.splitlines() if x.strip() and not x.strip().startswith("#")), "")
                    at = next((i + 1 for i, x in enumerate(lines) if first and x.strip().endswith(first)), 0)
                    out.append(("%s/%s:%s" % (folder, path.name, job), at, "\n".join(body_lines)))
    return out


def python_in(root, rel_dir):
    return [p for p in files_of(root) if p.startswith(rel_dir.rstrip("/") + "/") and any(fnmatch.fnmatchcase(p.rsplit("/", 1)[-1], t) for t in PY_TEST)]


def cases_called(root, test_ci):
    """The modules a test_ci.py runs: `import test_x` and a call `test_x.cases()`, or `test_x.cases` handed to `safe(<name>, test_x.cases)`, which
    calls it and turns a raise into one errored case (test_ci.py's own guard, so that one module that stops does not take the others down)."""
    try:
        tree = ast.parse((Path(root) / test_ci).read_text(encoding="utf-8"))
    except (OSError, SyntaxError):
        return []
    imported = {a.name for n in ast.walk(tree) if isinstance(n, ast.Import) for a in n.names if a.name.startswith("test_")}
    called = {n.func.value.id for n in ast.walk(tree) if isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute) and n.func.attr == "cases"
              and isinstance(n.func.value, ast.Name)}
    called |= {a.value.id for n in ast.walk(tree) if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.func.id == "safe"
               for a in n.args if isinstance(a, ast.Attribute) and a.attr == "cases" and isinstance(a.value, ast.Name)}
    return sorted(imported & called)


def export_gate_sets(root):
    """What tools/export_gate.py runs: (CI_SCRIPT_MODULES, the glob of the engine tree's node tests, the glob of its python tests)."""
    path = Path(root) / "tools" / "export_gate.py"
    if not path.is_file():
        return [], None, None
    text = path.read_text(encoding="utf-8")
    modules = []
    for node in ast.walk(ast.parse(text)):
        if isinstance(node, ast.Assign) and any(getattr(t, "id", "") == "CI_SCRIPT_MODULES" for t in node.targets):
            modules = list(ast.literal_eval(node.value))
    node_glob = re.search(r'tree\s*/\s*"juggler"\s*/\s*"tests"\s*/\s*"(\*\.test\.mjs)"', text)
    py_glob = re.search(r'tree\s*/\s*"modules"\s*/\s*"libpref"\s*/\s*"test"\s*/\s*"(test_stealth_\*\.py)"', text)
    return modules, ("juggler/tests/" + node_glob.group(1)) if node_glob else None, ("modules/libpref/test/" + py_glob.group(1)) if py_glob else None


def run_set(root, runs=None):
    """-> {series path: how a round runs it} for every test file a round runs. `runs`: the steps to read instead of the workflows' (a test of the rule)."""
    root = Path(root)
    ran = {}
    runs = runs_of(root) if runs is None else runs
    every = files_of(root)
    for where, at, text in runs:
        label = "%s (line %d)" % (where, at)
        for line in text.splitlines():
            if "pytest" in line:
                for token in line.split():
                    if not token.startswith("-") and (root / token).is_dir():
                        for path in python_in(root, token):
                            ran.setdefault(path, "pytest %s in %s" % (token, label))
        for name in TEST_NAME.findall(text):
            if is_test_file(name):
                for path in at_tree(root, name):
                    ran.setdefault(path, "named by %s" % label)
        for pattern in FOR_GLOB.findall(text):
            for src in src_folders(root):
                for path in sorted(src.glob(pattern)):
                    if path.is_file():
                        ran.setdefault(path.relative_to(root).as_posix(), "the glob %s of %s" % (pattern, label))
        if PY_JUNIT_LIST in text:
            for src in src_folders(root):
                for path in sorted(src.rglob("test_*.py")):
                    rel = path.relative_to(src).as_posix()
                    if not rel.startswith(py_junit.SKIPPED) and py_junit.HAS_TESTS.search(path.read_text(encoding="utf-8", errors="replace")):
                        ran.setdefault(path.relative_to(root).as_posix(), "the list of py_junit.py in %s" % label)
        listed = XPCSHELL_LIST.search(text)
        if listed:
            list_rel = listed.group(1).strip("\"'")
            list_rel = list_rel[len("engine-series/"):] if list_rel.startswith("engine-series/") else list_rel
            for list_path in at_tree(root, list_rel):
                for rel in json.loads((root / list_path).read_text(encoding="utf-8")).get("files", []):
                    for path in at_tree(root, rel):
                        ran.setdefault(path, "the list %s of %s" % (list_path, label))
    for path in list(ran):
        if path.endswith("/test_ci.py"):
            for name in cases_called(root, path):
                for found in [p for p in every if p.rsplit("/", 1)[-1] == name + ".py" and p.rsplit("/", 1)[0] == path.rsplit("/", 1)[0]]:
                    ran.setdefault(found, "its cases() are called by %s" % path)
    modules, node_glob, py_glob = export_gate_sets(root)
    for name in modules:
        for path in at_tree(root, "scripts/ci/%s.py" % name):
            ran.setdefault(path, "CI_SCRIPT_MODULES of tools/export_gate.py")
    for pattern in (node_glob, py_glob):
        for src in src_folders(root) if pattern else []:
            for path in sorted(src.glob(pattern)):
                ran.setdefault(path.relative_to(root).as_posix(), "the %s glob of tools/export_gate.py" % pattern)
    return ran


def unrun(root, runs=None):
    """The test files of the series that no round runs, sorted."""
    ran = run_set(root, runs)
    return [p for p in files_of(root) if is_test_file(p) and p not in ran]


def row_problems(rows, found, ran, on_main):
    """The reds of the list: its shape, a row whose file is gone or is run now, and a row main does not have (`on_main` None: main has no list yet)."""
    out = []
    if not isinstance(rows, list):
        return ["%s: the list is not a JSON list of {file, why} rows. FIX: write it as a list. RULE: %s" % (LIST, RULE)]
    seen = set()
    for i, row in enumerate(rows):
        name = row.get("file") if isinstance(row, dict) else None
        where = "%s row %d (%s)" % (LIST, i, name)
        if not isinstance(row, dict) or set(row) != {"file", "why"} or not isinstance(name, str) or not isinstance(row["why"], str) or not row["why"].strip():
            out.append("%s: a row is not {file, why} with a file and a why that is not empty. FIX: say why the file is not deleted yet. RULE: %s" % (where, RULE))
            continue
        if name in seen:
            out.append("%s: the file is listed twice. FIX: remove one row. RULE: %s" % (where, RULE))
        seen.add(name)
        if name in ran:
            out.append("%s: the file is run by a round now (%s). FIX: remove the row, the list burns down. RULE: %s" % (where, ran[name], RULE))
        elif name not in found:
            out.append("%s: the file is not a test file of the series any more. FIX: remove the row, the list burns down. RULE: %s" % (where, RULE))
        if on_main is not None and name not in {r.get("file") for r in on_main if isinstance(r, dict)}:
            out.append("%s: main's list does not have this row. FIX: the list only shrinks: run the test in a round or delete the file, do not add a row. "
                       "RULE: %s" % (where, RULE))
    return out


def problems(root, rows, on_main, runs=None):
    """The reds of the whole check: the test files outside every round and not in the list, then the reds of the list."""
    listed = {r.get("file") for r in rows if isinstance(r, dict)} if isinstance(rows, list) else set()
    ran = run_set(root, runs)
    found = [p for p in files_of(root) if is_test_file(p)]
    out = ["%s: no round runs this test file. FIX: %s. RULE: %s" % (p, FIX, RULE) for p in found if p not in ran and p not in listed]
    return out + row_problems(rows, set(found), ran, on_main)


def committed_rows():
    path = ROOT / LIST
    return json.loads(path.read_text(encoding="utf-8")) if path.is_file() else []


def main_rows():
    """The list as main has it (never the branch's); None while main has none."""
    engine.ensure_main_ref()
    text = engine.main_budget_text("unrun-tests.json")
    return json.loads(text) if text is not None else None


# ---- the series as it is -----------------------------------------------------------------------------------------------------------------------

def test_every_test_file_of_the_series_is_in_a_suite_of_a_round():
    found = problems(ROOT, committed_rows(), main_rows())
    assert not found, "\n" + "\n".join(found)


def test_the_set_is_not_empty_and_has_each_kind_of_round():
    ran = run_set(ROOT)
    how = " | ".join(ran.values())
    for part in ("pytest tools/tests", "the glob juggler/tests/*.test.mjs", "py_junit.py", "named by", "xpcshell_tests.json", "cases() are called"):
        assert part in how, "no test file is run by `%s`: the derivation of the set reads nothing there" % part
    modules, node_glob, py_glob = export_gate_sets(ROOT)
    assert modules and node_glob and py_glob, "tools/export_gate.py: its CI_SCRIPT_MODULES or one of its globs is not read: %s" % ((modules, node_glob, py_glob),)


@pytest.mark.parametrize("dropped, victim", [
    (r"pytest[^\n]*\btools/tests\b(?!/)", "tools/tests/test_export_gate.py"),
    (r"scripts/ci/test_ci\.py", "platform/ci/src/scripts/ci/test_latitude_node.py"),
    (r"xpcshell_run\.py run", "platform/launch-counter/src/browser/components/tests/unit/test_stealth_launch_counter.js"),
    (r"py_junit\.py list", "platform/ci/src/scripts/test_gen_bundle_font_manifest.py"),
])
def test_the_real_series_goes_red_when_the_step_that_runs_a_test_is_taken_away(dropped, victim):
    """The real files and the real workflows, the steps that match `dropped` left out: a real test file is in no round any more, and the check is red on it."""
    runs = runs_of(ROOT)
    left = [r for r in runs if not re.search(dropped, r[2])]
    assert len(left) < len(runs), "no step of the workflows matches %s" % dropped
    assert victim in files_of(ROOT) and victim in run_set(ROOT, runs)
    assert victim not in run_set(ROOT, left)
    found = problems(ROOT, [], [], left)
    assert any(f.startswith(victim + ": no round runs this test file. FIX: ") for f in found), found


# ---- each rule on a small series: red on the violation, green on the legitimate case -------------------------------------------------------------

def make(tmp_path, files, runs=(), extra_workflows=None):
    """A series in tmp_path: `files` maps a path to its text; `runs` are the `run:` texts of one job `j` of checks.yml."""
    for rel, text in files.items():
        (tmp_path / rel).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / rel).write_text(text, encoding="utf-8")
    workflows = {"checks.yml": {"jobs": {"j": {"steps": [{"run": r} for r in runs]}}}}
    workflows.update(extra_workflows or {})
    (tmp_path / ".github" / "workflows").mkdir(parents=True, exist_ok=True)
    for name, doc in workflows.items():
        (tmp_path / ".github" / "workflows" / name).write_text(yaml.safe_dump(doc), encoding="utf-8")
    return tmp_path


PYTEST = "python -m pytest -q tools/tests"
T = "def test_x():\n    pass\n"


def test_a_python_test_under_the_dir_pytest_runs_is_green_and_one_elsewhere_is_red(tmp_path):
    root = make(tmp_path, {"tools/tests/test_a.py": T, "tools/other/test_b.py": T}, [PYTEST])
    assert unrun(root) == ["tools/other/test_b.py"]


def test_a_test_named_only_in_a_comment_is_not_run(tmp_path):
    root = make(tmp_path, {"tools/tests/test_a.py": T, "tools/other/test_b.py": T}, [PYTEST + "\n# python tools/other/test_b.py\n"])
    assert unrun(root) == ["tools/other/test_b.py"]


def test_a_test_a_step_runs_by_name_is_green(tmp_path):
    root = make(tmp_path, {"tools/other/test_b.py": T, "tools/other/test_c.py": T}, ["python tools/other/test_b.py"])
    assert unrun(root) == ["tools/other/test_c.py"]


def test_a_test_of_a_folder_is_named_by_its_path_in_the_tree(tmp_path):
    root = make(tmp_path, {"platform/ci/src/scripts/test_a.py": T, "platform/ci/src/scripts/test_b.py": T}, ["python3 scripts/test_a.py"])
    assert unrun(root) == ["platform/ci/src/scripts/test_b.py"]


def test_the_py_junit_list_takes_a_file_with_something_to_collect_and_not_a_plain_script_or_scripts_ci(tmp_path):
    files = {"g/f/src/modules/test_a.py": T, "g/f/src/modules/test_plain.py": "assert True\n", "g/f/src/scripts/ci/test_c.py": T}
    assert unrun(make(tmp_path / "a", files, ["python3 scripts/ci/py_junit.py list --series .series --tree ."])) == [
        "g/f/src/modules/test_plain.py", "g/f/src/scripts/ci/test_c.py"]
    assert unrun(make(tmp_path / "b", files, [])) == sorted(files)


def test_a_node_test_in_the_glob_of_a_for_loop_is_green_and_one_outside_it_is_red(tmp_path):
    files = {"a/b/src/juggler/tests/x.test.mjs": "", "a/b/src/juggler/tests/_helper.mjs": "", "a/b/src/juggler/other/y.test.mjs": ""}
    root = make(tmp_path, files, ['for f in juggler/tests/*.test.mjs; do\n  node --test "$f"\ndone'])
    assert unrun(root) == ["a/b/src/juggler/other/y.test.mjs"]


def test_an_xpcshell_test_is_run_when_the_list_of_the_step_names_it(tmp_path):
    files = {"a/b/src/x/tests/unit/test_in.js": "", "a/b/src/x/tests/unit/test_out.js": "",
             "platform/ci/src/scripts/ci/xpcshell_tests.json": json.dumps({"files": ["x/tests/unit/test_in.js"]})}
    step = "python engine-ci/scripts/ci/xpcshell_run.py run --series s --list engine-series/platform/ci/src/scripts/ci/xpcshell_tests.json --lock l"
    assert unrun(make(tmp_path, files, [step])) == ["a/b/src/x/tests/unit/test_out.js"]


def test_the_modules_test_ci_calls_are_run_and_one_it_does_not_call_is_red(tmp_path):
    files = {"platform/ci/src/scripts/ci/test_ci.py": "import test_in\nimport test_unused\ntest_in.cases()\n",
             "platform/ci/src/scripts/ci/test_in.py": "", "platform/ci/src/scripts/ci/test_unused.py": "",
             "platform/ci/src/scripts/ci/test_never_imported.py": ""}
    root = make(tmp_path, files, ["python3 scripts/ci/test_ci.py"])
    assert unrun(root) == ["platform/ci/src/scripts/ci/test_never_imported.py", "platform/ci/src/scripts/ci/test_unused.py"]


def test_a_module_test_ci_hands_to_its_guard_is_run_and_one_only_named_is_red(tmp_path):
    source = "\n".join(["import test_in", "import test_named", "import test_other",
                         "parts = {'test_in': safe('test_in', test_in.cases)}", "x = test_named.cases", "other(test_other.cases)", ""])
    files = {"platform/ci/src/scripts/ci/test_ci.py": source,
             "platform/ci/src/scripts/ci/test_in.py": "", "platform/ci/src/scripts/ci/test_named.py": "", "platform/ci/src/scripts/ci/test_other.py": ""}
    root = make(tmp_path, files, ["python3 scripts/ci/test_ci.py"])
    assert unrun(root) == ["platform/ci/src/scripts/ci/test_named.py", "platform/ci/src/scripts/ci/test_other.py"]


def test_the_export_gate_runs_its_modules_and_globs(tmp_path):
    gate = ('CI_SCRIPT_MODULES = ("test_one",)\nnode = tree / "juggler" / "tests" / "*.test.mjs"\n'
            'py = tree / "modules" / "libpref" / "test" / "test_stealth_*.py"\n')
    files = {"tools/export_gate.py": gate, "platform/ci/src/scripts/ci/test_one.py": "", "platform/ci/src/scripts/ci/test_two.py": "",
             "a/b/src/juggler/tests/n.test.mjs": "", "a/b/src/modules/libpref/test/test_stealth_p.py": "", "a/b/src/modules/libpref/test/test_other.py": ""}
    assert unrun(make(tmp_path, files)) == ["a/b/src/modules/libpref/test/test_other.py", "platform/ci/src/scripts/ci/test_two.py"]


def test_a_planted_test_file_no_round_runs_is_red_with_the_four_parts(tmp_path):
    # the planted violation: a test file no round runs, next to one a round runs
    root = make(tmp_path, {"tools/tests/test_a.py": T, "automation/x/src/lib/test_new.py": T}, [PYTEST])
    found = problems(root, [], [])
    assert len(found) == 1 and found[0].startswith("automation/x/src/lib/test_new.py: no round runs this test file. FIX: ") and "T34" in found[0], found


# ---- the list: rows with a why, only shrinking -------------------------------------------------------------------------------------------------

def row(name, why="the test is old"):
    return {"file": name, "why": why}


def test_a_file_in_the_list_is_green_and_the_same_file_without_its_row_is_red(tmp_path):
    root = make(tmp_path, {"tools/tests/test_a.py": T, "tools/other/test_b.py": T}, [PYTEST])
    assert problems(root, [row("tools/other/test_b.py")], [row("tools/other/test_b.py")]) == []
    assert len(problems(root, [], [])) == 1


def test_a_row_main_does_not_have_is_red_and_a_row_main_has_is_green(tmp_path):
    root = make(tmp_path, {"tools/tests/test_a.py": T, "tools/other/test_b.py": T, "tools/other/test_c.py": T}, [PYTEST])
    rows = [row("tools/other/test_b.py"), row("tools/other/test_c.py")]
    found = problems(root, rows, [row("tools/other/test_b.py")])
    assert len(found) == 1 and "tools/other/test_c.py" in found[0] and "main's list does not have this row" in found[0], found
    assert problems(root, rows, rows) == []
    assert problems(root, rows, None) == []          # main has no list yet: this change creates it


def test_a_row_for_a_file_that_is_run_or_gone_is_red(tmp_path):
    root = make(tmp_path, {"tools/tests/test_a.py": T}, [PYTEST])
    found = problems(root, [row("tools/tests/test_a.py"), row("tools/gone/test_z.py")], None)
    assert len(found) == 2 and "run by a round now" in found[0] and "not a test file of the series any more" in found[1], found


def test_a_row_without_a_why_or_with_other_fields_is_red(tmp_path):
    root = make(tmp_path, {"tools/other/test_b.py": T}, [])
    for bad in ({"file": "tools/other/test_b.py", "why": " "}, {"file": "tools/other/test_b.py"}, {"file": "tools/other/test_b.py", "why": "x", "more": 1}):
        found = problems(root, [bad], None)
        assert any("not {file, why}" in f for f in found), (bad, found)


def test_the_message_says_where_what_the_fix_and_the_rule(tmp_path):
    root = make(tmp_path, {"tools/other/test_b.py": T}, [])
    (found,) = problems(root, [], None)
    assert found.startswith("tools/other/test_b.py: ") and "no round runs" in found and "FIX: " in found and "RULE: rule T34 " in found
    assert "every test file is in a suite of a round" in found and ".claude/rules/test.md" in found
