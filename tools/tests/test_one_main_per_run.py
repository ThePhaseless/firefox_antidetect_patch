"""One run reads one main of each repository (docs/decisions/ci-05-a-candidates-references-are-one-consistent-set.md): no job of the series' CI reads the
`main` branch of the core, the wrapper or the series when the job starts; the first job of a run pins the three mains once and every job reads those commits.

The run that showed the defect: published-gate run 49747734753. Its jobs each read `main` of the core when they started (`ref: main`,
`git fetch ... refs/heads/main`, `git show origin/main:...`). The core's main moved during the run: gate-linux read 66 rows of the core's registry,
gate-win and the judge 89, so one run judged one core with two different registries.

The fix: the first job of a run pins the mains (`main_pins.py`; outputs `series_main`, `core_main`, `wrapper_main`, 40 hex; env `SERIES_MAIN`,
`CORE_MAIN`, `WRAPPER_MAIN`) and every job reads those commits: `ref: ${{ inputs.<x>_main }}` / `needs.<job>.outputs.<x>_main`,
`git show "$X_MAIN:<path>"`, or a fetch of the pin as `"+$X_MAIN:refs/remotes/origin/main"`.

WHAT IS SCANNED, line by line, comment-only lines (stripped line starts with `#`) left out:
  every `.github/workflows/*.yml` and every `platform/ci/src/.github/workflows/*.yml`, and
  every `platform/ci/src/scripts/**/*.py` and `*.sh` except `test_*.py`.
RED in a workflow
  W1  a key named `ref` or ending in `_ref` (a YAML key, or an env name ending in `_REF`) whose value is `main` (any quoting), or contains
      `|| 'main'` or `|| "main"`;
  W2  `refs/heads/main` on a line with `fetch`, `ls-remote` or `checkout`; or `fetch` with the bare branch as a refspec (`... origin main`);
  W3  `origin/main` anywhere, except as the destination of a fetch of a pin: `+$SERIES_MAIN:refs/remotes/origin/main` (also CORE_MAIN, WRAPPER_MAIN,
      with or without braces) or the same with a `${{ ... series_main | core_main | wrapper_main }}` expression as the source.
RED in a script
  S1  `origin/main` anywhere (code, docstring, help text);
  S2  `refs/heads/main` on a line with `ls-remote` or `fetch`, except in `platform/ci/src/scripts/ci/main_pins.py`, the script that pins the mains.

EXCEPTIONS (the list EXCEPTIONS below, a path, the exact stripped line and the reason): an exception is green only in its own file, and an exception
that matches no line is itself red (a stale one), so the list shrinks when the lines go.

NOT MATCHED, and not in the list, because they read nothing at job start: published-gate.yml compares the dispatch ref with `refs/heads/main` (a
comparison, no fetch); checks.yml has `DEFAULT_BRANCH: ${{ github.event.repository.default_branch || 'main' }}`, the name handed to the core's noreply judge
(`--default-ref`): it names the ref `origin/main`, which the job's step before the judge has set to the pinned series commit
(`git fetch --no-tags origin "+$SERIES_MAIN:refs/remotes/origin/main"`), so the name reads the pin and not the branch (the key is not a `ref`).

    python -m pytest -q tools/tests/test_one_main_per_run.py
"""
from __future__ import annotations

import re
import sys
from pathlib import Path
from typing import NamedTuple, Sequence

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from failure import fail  # noqa: E402

RULE = "ci-05-a-candidates-references-are-one-consistent-set"

# (path relative to the repo root, the exact stripped line text, the reason)
EXCEPTIONS: tuple[tuple[str, str, str], ...] = (
    (".github/workflows/series.yml", "wrapper_ref: main",
     "the name handed to checks.yml, whose job core-ref resolves it once to the pinned wrapper commit (wrapper_commit) that every job of checks.yml then reads"),
)

PINNING_SCRIPT = "platform/ci/src/scripts/ci/main_pins.py"
WORKFLOW_DIRS = (".github/workflows", "platform/ci/src/.github/workflows")
SCRIPTS_DIR = "platform/ci/src/scripts"

FIX = ('read the pinned commit: ref: ${{ inputs.<x>_main }} / needs.<job>.outputs.<x>_main, git show "$X_MAIN:<path>", '
       'or fetch it as "+$X_MAIN:refs/remotes/origin/main"')

_KEY = re.compile(r"^(?:-\s+)?([A-Za-z0-9_.-]+)\s*:\s*(.*)$")
_PIN_DEST = re.compile(r"\+(?:\$\{?(?:SERIES|CORE|WRAPPER)_MAIN\}?"
                       r"|\$\{\{[^}]*\b(?:series|core|wrapper)_main\s*\}\}):refs/remotes/origin/main")
_FETCH_BARE_MAIN = re.compile(r"\bfetch\b.*\borigin\s+main\b")


class Finding(NamedTuple):
    path: str
    line: int
    form: str
    text: str
    message: str

    def __str__(self) -> str:
        return self.message


def _finding(path: str, line: int, form: str, text: str, what: str) -> Finding:
    where = "%s:%d" % (path, line) if line else path
    shown = "%s (%s)" % (what, "line `%s`" % text if text else "no such line")
    return Finding(path, line, form, text, fail(where, "[%s] %s" % (form, shown), FIX if line else
                   "remove the entry from EXCEPTIONS in tools/tests/test_one_main_per_run.py", RULE))


def _value(raw: str) -> str:
    raw = re.sub(r"\s+#.*$", "", raw).strip()
    if len(raw) >= 2 and raw[0] == raw[-1] and raw[0] in "'\"":
        raw = raw[1:-1].strip()
    return raw


def _workflow_forms(text: str) -> list[tuple[str, str]]:
    """The (form, what) of one stripped workflow line."""
    out = []
    key = _KEY.match(text)
    if key:
        name, value = key.group(1).lower(), key.group(2)
        plain = _value(value)
        if (name == "ref" or name.endswith("_ref")) and (plain == "main" or "|| 'main'" in value or '|| "main"' in value):
            out.append(("W1", "the key %s reads the moving branch main when the job starts" % key.group(1)))
    if "refs/heads/main" in text and re.search(r"fetch|ls-remote|checkout", text):
        out.append(("W2", "the job reads refs/heads/main when it starts"))
    elif _FETCH_BARE_MAIN.search(text):
        out.append(("W2", "the job fetches the branch main by name when it starts"))
    if "origin/main" in _PIN_DEST.sub("", text):
        out.append(("W3", "the job reads origin/main, the branch as it is when the job starts"))
    return out


def _script_forms(rel: str, text: str) -> list[tuple[str, str]]:
    out = []
    if "origin/main" in text:
        out.append(("S1", "the script names origin/main, the branch as it is when the job starts"))
    if "refs/heads/main" in text and re.search(r"ls-remote|fetch", text) and rel != PINNING_SCRIPT:
        out.append(("S2", "the script reads refs/heads/main when it runs"))
    return out


def _lines(path: Path):
    for number, raw in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        text = raw.strip()
        if text and not text.startswith("#"):
            yield number, text


def findings(root: Path, exceptions: Sequence[tuple[str, str, str]] = EXCEPTIONS) -> list[Finding]:
    """Every place under `root` (laid out as the series is) that reads a moving main, and every exception that matches no line."""
    root = Path(root)
    files: list[tuple[str, Path, bool]] = []
    for folder in WORKFLOW_DIRS:
        files += [(p.relative_to(root).as_posix(), p, True) for p in sorted((root / folder).glob("*.yml"))]
    scripts = root / SCRIPTS_DIR
    if scripts.is_dir():
        files += [(p.relative_to(root).as_posix(), p, False) for p in sorted(scripts.rglob("*"))
                  if p.is_file() and p.suffix in (".py", ".sh") and not (p.suffix == ".py" and p.name.startswith("test_"))
                  and "__pycache__" not in p.parts]
    excused = {(path, text): reason for path, text, reason in exceptions}
    used: set[tuple[str, str]] = set()
    out: list[Finding] = []
    for rel, path, is_workflow in files:
        for number, text in _lines(path):
            forms = _workflow_forms(text) if is_workflow else _script_forms(rel, text)
            if not forms:
                continue
            if (rel, text) in excused:
                used.add((rel, text))
                continue
            out += [_finding(rel, number, form, text, what) for form, what in forms]
    for path, text, reason in exceptions:
        if (path, text) not in used:
            out.append(_finding(path, 0, "stale", text, "the exception `%s` (%s) matches no line of that file" % (text, reason)))
    return out


# ---------------------------------------------------------------------------------------------------------------------------------------------
# the real test

def test_no_job_reads_a_moving_main():
    found = findings(ROOT)
    assert not found, "%d place(s) read a main that moves during a run:\n%s" % (len(found), "\n".join(str(f) for f in found))


# ---------------------------------------------------------------------------------------------------------------------------------------------
# synthetic cases

def tree(tmp_path: Path, files: dict[str, str]) -> Path:
    for rel, text in files.items():
        target = tmp_path / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")
    return tmp_path


def forms_of(tmp_path: Path, files: dict[str, str], exceptions=()) -> list[str]:
    return [f.form for f in findings(tree(tmp_path, files), exceptions)]


WF = ".github/workflows/x.yml"
SRC_WF = "platform/ci/src/.github/workflows/x.yml"
SCRIPT = "platform/ci/src/scripts/ci/thing.py"
SHELL = "platform/ci/src/scripts/leg.sh"


@pytest.mark.parametrize("line", [
    "ref: main",
    "- ref: 'main'",
    'ref: "main"',
    "core_ref: main",
    "wrapper_ref: ${{ inputs.wrapper_ref || 'main' }}",
    'WRAPPER_REF: ${{ inputs.wrapper_ref || "main" }}',
])
@pytest.mark.parametrize("where", [WF, SRC_WF])
def test_a_ref_that_is_main_is_red_in_a_workflow_w1(tmp_path, where, line):
    assert forms_of(tmp_path, {where: "jobs:\n  j:\n    steps:\n      - uses: a/b@%s\n        with:\n          %s\n" % ("0" * 40, line)}) == ["W1"]


@pytest.mark.parametrize("line", [
    "git fetch --no-tags --depth=1 origin +refs/heads/main:refs/remotes/x",
    "git ls-remote https://github.com/oss-invisible/core refs/heads/main",
    "git checkout refs/heads/main",
    "git fetch --depth=1 origin main",
])
def test_a_fetch_of_the_branch_main_is_red_in_a_workflow_w2(tmp_path, line):
    assert forms_of(tmp_path, {WF: "run: |\n  %s\n" % line}) == ["W2"]


@pytest.mark.parametrize("line", [
    'git show origin/main:docs/decisions/x.md',
    "git diff origin/main...HEAD",
    'git fetch --no-tags --depth=1 origin "+$OTHER_MAIN:refs/remotes/origin/main"',
    'git fetch origin "+${{ inputs.other_main }}:refs/remotes/origin/main"',
])
def test_origin_main_is_red_in_a_workflow_w3(tmp_path, line):
    assert "W3" in forms_of(tmp_path, {WF: "run: |\n  %s\n" % line})


def test_a_fetch_of_the_main_branch_into_origin_main_is_red_twice_w2_and_w3(tmp_path):
    assert forms_of(tmp_path, {WF: "run: git fetch origin +refs/heads/main:refs/remotes/origin/main\n"}) == ["W2", "W3"]


@pytest.mark.parametrize("line", [
    "ref: ${{ inputs.core_main }}",
    "ref: ${{ needs.pins.outputs.wrapper_main }}",
    "core_ref: ${{ needs.core-ref.outputs.core_ref }}",
    "WRAPPER_REF: ${{ inputs.wrapper_main }}",
    'git show "$CORE_MAIN:docs/decisions/x.md"',
    'git fetch --no-tags --depth=1 origin "+$SERIES_MAIN:refs/remotes/origin/main"',
    'git fetch --no-tags --depth=1 origin "+${CORE_MAIN}:refs/remotes/origin/main"',
    'git fetch --no-tags --depth=1 origin "+$WRAPPER_MAIN:refs/remotes/origin/main"',
    'git fetch origin "+${{ needs.pins.outputs.series_main }}:refs/remotes/origin/main"',
    'git fetch origin "+${{ inputs.core_main }}:refs/remotes/origin/main"',
    "if: github.ref == 'refs/heads/main'",
    "DEFAULT_BRANCH: ${{ github.event.repository.default_branch || 'main' }}",
    "# ref: main",
    "# git fetch origin refs/heads/main and origin/main",
])
def test_the_pinned_forms_and_the_comments_are_green_in_a_workflow(tmp_path, line):
    assert forms_of(tmp_path, {WF: "jobs:\n  j:\n    env:\n      %s\n" % line}) == []


@pytest.mark.parametrize("line", [
    'run(["git", "show", "origin/main:x"])',
    "git diff origin/main",
    "help='the branch to compare with, origin/main by default'",
])
def test_origin_main_is_red_in_a_script_even_in_a_docstring_or_help_s1(tmp_path, line):
    assert forms_of(tmp_path, {SCRIPT: '"""A script.\n%s\n"""\n' % line}) == ["S1"]
    assert forms_of(tmp_path / "sh", {SHELL: "%s\n" % line}) == ["S1"]


@pytest.mark.parametrize("line", [
    'run(["git", "ls-remote", url, "refs/heads/main"])',
    'subprocess.run(["git", "fetch", "origin", "+refs/heads/main:refs/remotes/x"])',
])
def test_a_script_that_reads_refs_heads_main_is_red_s2(tmp_path, line):
    assert forms_of(tmp_path, {SCRIPT: line + "\n"}) == ["S2"]


def test_the_script_that_pins_the_mains_may_read_refs_heads_main_and_no_other_may(tmp_path):
    line = 'run(["git", "ls-remote", url, "refs/heads/main"])\n'
    assert forms_of(tmp_path, {PINNING_SCRIPT: line}) == []
    assert forms_of(tmp_path / "b", {PINNING_SCRIPT: line, SCRIPT: line}) == ["S2"]


def test_the_pinning_script_is_still_red_for_origin_main_s1(tmp_path):
    assert forms_of(tmp_path, {PINNING_SCRIPT: 'run(["git", "show", "origin/main:x"])\n'}) == ["S1"]


def test_a_test_file_and_a_comment_in_a_script_are_not_scanned(tmp_path):
    files = {"platform/ci/src/scripts/ci/test_thing.py": 'x = "origin/main"\n',
             SCRIPT: '# compare with origin/main\nx = 1\n', SHELL: "# git fetch refs/heads/main\n"}
    assert forms_of(tmp_path, files) == []


def test_a_script_outside_the_scripts_folder_and_a_file_that_is_not_a_script_are_not_scanned(tmp_path):
    files = {"tools/engine.py": 'x = "origin/main"\n', "platform/ci/src/scripts/ci/notes.md": "origin/main\n",
             "platform/ci/src/scripts/ci/data.json": '"origin/main"\n'}
    assert forms_of(tmp_path, files) == []


_EXC = ((WF, "ref: main", "a single job"),)


def test_an_exception_line_is_green_in_its_own_file(tmp_path):
    assert forms_of(tmp_path, {WF: "with:\n  ref: main\n"}, _EXC) == []


def test_an_exception_line_is_red_in_any_other_file(tmp_path):
    other = ".github/workflows/y.yml"
    assert forms_of(tmp_path, {WF: "with:\n  ref: main\n", other: "with:\n  ref: main\n"}, _EXC) == ["W1"]
    found = findings(tmp_path, _EXC)
    assert found[0].path == other and found[0].line == 2


def test_an_exception_needs_the_exact_line_text(tmp_path):
    assert forms_of(tmp_path, {WF: "with:\n  ref: main\n  other_ref: main\n"}, _EXC) == ["W1"]


def test_an_exception_that_matches_no_line_is_red_as_stale(tmp_path):
    assert forms_of(tmp_path, {WF: "with:\n  ref: ${{ inputs.core_main }}\n"}, _EXC) == ["stale"]
    assert forms_of(tmp_path / "b", {}, _EXC) == ["stale"]


def test_the_declared_exceptions_are_green_in_their_own_files_and_stale_on_an_empty_tree(tmp_path):
    files = {path: "with:\n  %s\n" % text for path, text, _ in EXCEPTIONS}
    assert findings(tree(tmp_path, files)) == []
    assert [f.form for f in findings(tmp_path / "empty")] == ["stale"] * len(EXCEPTIONS)


def test_the_declared_exceptions_are_exactly_the_three_the_decision_allows():
    assert sorted((p, t) for p, t, _ in EXCEPTIONS) == sorted([
        (".github/workflows/series.yml", "wrapper_ref: main")])
    assert all(reason.strip() for _, _, reason in EXCEPTIONS)


def test_a_finding_says_where_what_the_fix_and_the_rule(tmp_path):
    found = findings(tree(tmp_path, {WF: "a: 1\nb:\n  ref: main\n"}), ())
    assert len(found) == 1
    text = str(found[0])
    assert text.startswith("FAIL %s:3: " % WF) and "[W1]" in text and "`ref: main`" in text
    assert "Fix: read the pinned commit" in text and "docs/decisions/%s.md" % RULE in text
    assert (found[0].path, found[0].line, found[0].form, found[0].text) == (WF, 3, "W1", "ref: main")


def test_findings_lists_every_site_it_finds(tmp_path):
    files = {WF: "ref: main\nrun: git show origin/main:x\n", SRC_WF: "ref: main\n", SCRIPT: "x = 'origin/main'\n"}
    assert sorted((f.path, f.line, f.form) for f in findings(tree(tmp_path, files), ())) == sorted(
        [(WF, 1, "W1"), (WF, 2, "W3"), (SRC_WF, 1, "W1"), (SCRIPT, 1, "S1")])
