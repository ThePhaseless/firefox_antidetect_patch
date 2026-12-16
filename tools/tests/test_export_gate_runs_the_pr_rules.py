"""The export gate runs three rules that only the pull request round ran: births, the cargo floors, and the names of the commits.

The export builds a branch, and the first push of it found, in the round of the pull request, what no gate had run: a birth point of a request the ledger
does not know (tools/births.py --tree), a floor of the cargo job that is not the count of tests of its source (scripts/ci/test_gate_legs.py `cargo:`),
a hand commit named `export:` or an export commit named by hand (export_commit_names.py over origin/main..HEAD). Now the gate runs them, with the
same scripts and arguments, before anything is written:

  * births and the cargo floors read the source head's whole tree (the tree of the node tests); the export names rule reads the commits the branch has;
  * a rule that is red stops the gate before the scratch copy, the write and the checkout: the checkout is byte for byte as it was, and the message names
    the rule and what is red;
  * a script or an input of a rule that is missing is red, never a pass; there is no switch (the gate reads no variable but the tree and Node);
  * all three green lets the export through.

The tree is a small fake one (the real scripts of births and of the names, a fake `cargo_cases` of the same shape as the real one: a floor against the
count of #[test] in a source); the real tree is the gate's own, and the real cases pass on it by their own test in the CI scripts.

    python -m pytest -q tools/tests/test_export_gate_runs_the_pr_rules.py
"""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import engine  # noqa: E402
import export_gate  # noqa: E402
from test_export_gate_tests_what_it_writes import FOLDER, OURS, TAG, git, snapshot, world, worktrees  # noqa: E402,F401  (fixtures)

# A site the ledger of the fixture series (no entry) does not know: a channel made in a function of netwerk.
NEW_SITE = "nsresult Fake::Open() {\n  nsCOMPtr<nsIChannel> c;\n  NS_NewChannel(getter_AddRefs(c), uri, principal, 0, 0);\n  return NS_OK;\n}\n"
# The shape of test_gate_legs.cargo_cases: cases (name, ok), one of them about the floor of a module, which is the count of #[test] in its source.
FAKE_CASES = '''from pathlib import Path

import cargo_oracles

ROOT = Path(__file__).resolve().parents[2]


def cargo_cases(gate):
    seen = (ROOT / "gfx" / "tests.rs").read_text(encoding="utf-8").count("#[test]")
    return [("cargo: the floor of m:: is the number of #[test] in gfx/tests.rs (%d)" % cargo_oracles.OURS["m::"], seen == cargo_oracles.OURS["m::"]),
            ("cargo: the verdict reads the log after the tests", True)]
'''
NO_FLOOR_CASES = FAKE_CASES.replace('"cargo: the floor of m:: is', '"cargo: something else is')


def tree_of(path: Path, tests: int = 2, floor: int = 2, site: bool = False, cases: str = FAKE_CASES) -> Path:
    """A small tree the rules read: the scripts and the workflow of the round, a source with `tests` #[test], a floor of `floor`, and a site if asked."""
    (path / "scripts" / "ci").mkdir(parents=True)
    (path / ".github" / "workflows").mkdir(parents=True)
    (path / "gfx").mkdir()
    (path / "scripts" / "ci" / "test_gate_legs.py").write_text(cases, encoding="utf-8")
    (path / "scripts" / "ci" / "cargo_oracles.py").write_text("OURS = {'m::': %d}\n" % floor, encoding="utf-8")
    (path / ".github" / "workflows" / "gate.yml").write_text("jobs: {}\n", encoding="utf-8")
    (path / "gfx" / "tests.rs").write_text("#[test]\nfn t() {}\n" * tests, encoding="utf-8")
    if site:
        (path / "netwerk" / "base").mkdir(parents=True)
        (path / "netwerk" / "base" / "Fake.cpp").write_text(NEW_SITE, encoding="utf-8")
    git(path, "init", "-q")                      # births reads the tree with `git grep`, as it does the real one (a worktree)
    git(path, "add", "-A")
    git(path, "commit", "-qm", "tree")
    return path


@pytest.fixture
def the_tree(tmp_path, monkeypatch):
    """The gate's own tree, replaced: the node tests and the tree's python tests are green, and the tree is the one of the test (`state['tree']`)."""
    state = {"tree": tree_of(tmp_path / "tree")}
    monkeypatch.setattr(export_gate, "gate_tree", lambda: state["tree"])
    monkeypatch.setattr(export_gate, "node_binary", lambda: "node")
    monkeypatch.setattr(export_gate, "prepare_tree", lambda source, head, tree=None: state["tree"])
    monkeypatch.setattr(export_gate, "run_node_tests", lambda tree, node: [])
    monkeypatch.setattr(export_gate, "run_tree_python_tests", lambda tree: [])
    return state


@pytest.fixture
def nothing_written(monkeypatch):
    """The scratch copy and the write are never reached on a red: they say so if they are."""
    monkeypatch.setattr(export_gate, "scratch_series", lambda root: pytest.fail("the scratch copy was made: a rule that is red must stop the gate before it"))
    return lambda scratch: pytest.fail("the export wrote")


def stop(world, write):
    series, source, head = world
    with engine.rebased(series), pytest.raises(SystemExit) as stopped:
        export_gate.gate(source, head, write, series)
    return str(stopped.value)


def left_as_it_was(series: Path, before: dict, status: str) -> None:
    assert snapshot(series) == before, "the checkout is byte for byte as it was"
    assert git(series, "status", "--porcelain", "--ignored").replace("__pycache__/", "") == status.replace("__pycache__/", "")
    assert len(worktrees(series)) == 1, "no scratch tree was registered"


def commit(series: Path, subject: str, text: str = "\n") -> None:
    """A commit on the branch, after origin/main: it touches SERIES, a path the export writes and nobody edits (a pure one)."""
    (series / "SERIES").write_text(text, encoding="utf-8")
    git(series, "add", "SERIES")                 # only this: the fixture leaves a test of tools uncommitted, which the scratch copy must carry
    git(series, "commit", "-qm", subject)


# ------------------------------------------------------------------------------------------------------------------------- births
def test_a_birth_point_the_ledger_does_not_know_stops_the_gate_before_anything_is_written(world, the_tree, nothing_written, tmp_path):
    series, _, _ = world
    the_tree["tree"] = tree_of(tmp_path / "with-a-site", site=True)
    before, status = snapshot(series), git(series, "status", "--porcelain", "--ignored")
    message = stop(world, nothing_written)
    assert "FAIL tools/births.py --tree" in message and "NEW 1" in message and "Fake::Open" in message, message
    assert "Rule: docs/decisions/port-03-births-ledger.md" in message and "\nnext: " in message, message
    left_as_it_was(series, before, status)


def test_births_green_on_a_tree_with_no_site_lets_the_births_rule_through(world, the_tree):
    series, source, head = world
    assert export_gate.run_births(the_tree["tree"], series) == []


def test_a_missing_births_script_or_ledger_is_red_not_a_pass(world, the_tree):
    series, _, _ = world
    (series / "tools" / "births.py").unlink()
    found = export_gate.run_births(the_tree["tree"], series)
    assert len(found) == 1 and "births.py" in found[0] and "cannot run" in found[0], found
    (series / "tools" / "births.py").write_text("print('x')\n", encoding="utf-8")
    (series / "tools" / "birth-ledger.json").unlink()
    found = export_gate.run_births(the_tree["tree"], series)
    assert len(found) == 1 and "birth-ledger.json" in found[0] and "cannot run" in found[0], found


def test_the_open_items_exit_of_births_is_red_as_it_is_in_the_round(world, the_tree):
    series, _, _ = world
    (series / "tools" / "births.py").write_text("import sys\nprint('a\\nb: OPEN 1')\nsys.exit(2)\n", encoding="utf-8")
    found = export_gate.run_births(the_tree["tree"], series)
    assert len(found) == 1 and "(exit 2)" in found[0], found


# ------------------------------------------------------------------------------------------------------------------ the cargo floors
def test_a_floor_that_is_not_the_count_of_tests_stops_the_gate_before_anything_is_written(world, the_tree, nothing_written, tmp_path):
    series, _, _ = world
    the_tree["tree"] = tree_of(tmp_path / "three-tests", tests=3, floor=2)
    before, status = snapshot(series), git(series, "status", "--porcelain", "--ignored")
    message = stop(world, nothing_written)
    assert "FAIL scripts/ci/test_gate_legs.py (cargo cases of" in message and "cargo: the floor of m:: is the number of #[test] in gfx/tests.rs (2)" in message, message
    assert "cargo: the verdict reads the log" not in message, "only the case that is red is named"
    assert "Rule: docs/decisions/series-01-export-is-the-only-writer.md" in message and "\nnext: " in message, message
    left_as_it_was(series, before, status)


def test_the_floor_equal_to_the_count_is_green(world, the_tree):
    assert export_gate.run_cargo_floors(the_tree["tree"]) == []


def test_a_tree_without_the_cargo_cases_or_with_none_about_the_floors_is_red_not_a_pass(tmp_path):
    tree = tree_of(tmp_path / "t")
    (tree / "scripts" / "ci" / "test_gate_legs.py").unlink()
    found = export_gate.run_cargo_floors(tree)
    assert len(found) == 1 and "scripts/ci/test_gate_legs.py is not in the tree" in found[0] and "cannot run" in found[0], found
    gate_yml = tree / ".github" / "workflows" / "gate.yml"
    (tree / "scripts" / "ci" / "test_gate_legs.py").write_text(FAKE_CASES, encoding="utf-8")
    gate_yml.unlink()
    found = export_gate.run_cargo_floors(tree)
    assert len(found) == 1 and ".github/workflows/gate.yml is not in the tree" in found[0], found
    other = tree_of(tmp_path / "u", cases=NO_FLOOR_CASES)
    found = export_gate.run_cargo_floors(other)
    assert len(found) == 1 and "no case of the floors ran" in found[0], found


# ----------------------------------------------------------------------------------------------------------------- the commit names
def test_a_hand_named_commit_of_exported_paths_stops_the_gate_before_anything_is_written(world, the_tree, nothing_written):
    series, _, _ = world
    commit(series, "fix the series by hand")
    before, status = snapshot(series), git(series, "status", "--porcelain", "--ignored")
    message = stop(world, nothing_written)
    assert "FAIL export_commit_names.py --repo" in message and "--range origin/main..HEAD" in message and "SERIES" in message, message
    assert "starts with `export: `" in message and "\nnext: " in message, message
    left_as_it_was(series, before, status)


def test_an_export_named_commit_that_touches_a_hand_file_stops_the_gate(world, the_tree, nothing_written):
    series, _, _ = world
    (series / "docs" / "note.md").write_text("by hand\n", encoding="utf-8")
    git(series, "add", "-A")
    git(series, "commit", "-qm", "export: but it touches a hand file")
    message = stop(world, nothing_written)
    assert "docs/note.md" in message and "export_commit_names.py" in message, message


def test_a_missing_export_names_script_is_red_not_a_pass(world, the_tree, nothing_written):
    series, _, _ = world
    script = series.joinpath(*export_gate.EXPORT_NAMES_SCRIPT)
    script.unlink()
    before = snapshot(series)
    message = stop(world, nothing_written)
    assert "export_commit_names.py" in message and "cannot run" in message and "\nnext: " in message, message
    assert snapshot(series) == before


def test_the_gate_says_that_the_commit_of_the_export_is_named_export(world, the_tree, capsys):
    series, source, head = world
    with engine.rebased(series):
        export_gate.gate(source, head, lambda scratch: engine.export_into(scratch, source, TAG, head, {OURS: FOLDER}), series)
    out = capsys.readouterr().out
    assert "must be named `export: <what>`" in out, out


# ------------------------------------------------------------------------------------------------------------------------- all green
def test_all_three_rules_green_let_the_export_through(world, the_tree):
    series, source, head = world
    commit(series, "export: a commit named as the rule wants")
    with engine.rebased(series):
        export_gate.gate(source, head, lambda scratch: engine.export_into(scratch, source, TAG, head, {OURS: FOLDER}), series)
    assert (series / FOLDER / "src" / OURS).read_bytes() == b"// ours\n"
    assert (series / "SERIES").read_text(encoding="utf-8") == FOLDER + "\n"


def test_the_rules_run_before_the_scratch_copy_and_the_gate_has_no_switch(monkeypatch):
    order = []
    monkeypatch.setattr(export_gate, "run_engine_tree_tests", lambda source, head, root=None: order.append("tree") or [])
    monkeypatch.setattr(export_gate, "run_export_name_rule", lambda root: order.append("names") or [])
    monkeypatch.setattr(export_gate, "scratch_series", lambda root: order.append("scratch") or (_ for _ in ()).throw(SystemExit("stop")))
    with pytest.raises(SystemExit):
        export_gate.gate(Path("src"), "head", lambda scratch: None, Path("."))
    assert order == ["tree", "names", "scratch"]
    text = Path(export_gate.__file__).read_text(encoding="utf-8")
    assert "environ" not in text[text.index("def run_births("):text.index("def run_engine_tree_tests(")], "no rule reads a variable that could skip it"
    assert "environ" not in text[text.index("def gate("):]
