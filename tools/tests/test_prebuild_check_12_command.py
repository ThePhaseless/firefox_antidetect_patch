"""prebuild check 12, proved through the command: `python tools/engine.py prebuild` run on a git tree whose head adds a read of a listed GL
parameter from the host is red with the rule line of check 12, and the same tree with the declared value in place of the read is green.

The test runs the tool of the tree under test as a subprocess with the default checks; it imports no function of the tool.

    python -m pytest tools/tests/test_prebuild_check_12_command.py -q
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FILE = "dom/canvas/WebGLMasks.h"
READ = "void WebGLMasks::Init() {\n  GLuint m = 0;\n  gl->GetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m);\n}\n"
DECLARED = "void WebGLMasks::Init() {\n  GLuint m = 0;\n  m = 0xffffffff;\n}\n"


def git(repo, *args):
    env = {**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.invalid",
           "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.invalid"}
    r = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True, env=env)
    assert r.returncode == 0, r.stderr
    return r.stdout


def fixture(tmp_path, head_text):
    """A git repository with a branch `tag` (the Mozilla tag) and a branch `work` that adds a dom/canvas file holding `head_text`."""
    repo = tmp_path / "source"
    repo.mkdir(parents=True)
    git(repo, "init", "-q", "-b", "tag")
    (repo / "dom" / "canvas").mkdir(parents=True)
    (repo / "dom" / "Other.cpp").write_text("int o;\n", encoding="utf-8")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "tag")
    git(repo, "checkout", "-q", "-b", "work")
    (repo / FILE).write_text(head_text, encoding="utf-8")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "work")
    return repo


def default_checks():
    """The checks prebuild runs when none is named, read from the text of its `--checks` option (the tool is not imported)."""
    text = (ROOT / "tools" / "prebuild.py").read_text(encoding="utf-8")
    m = re.search(r'add_argument\("--checks", default="([0-9,]+)"', text)
    assert m, "tools/prebuild.py has no `--checks` option with a default list"
    return m.group(1).split(",")


#: The default checks that read the series' own rows against the tag, which a fixture's tag cannot satisfy: check 14's mirror ledger names
#: Mozilla files the fixture does not have. Every other default check runs.
ROWS_AGAINST_THE_TAG = {"14", "19"}


def prebuild(repo):
    """The command of the series root on the fixture (tag `tag`, base `tag`, head `work`), with every default check of the tool under test but
    ROWS_AGAINST_THE_TAG. The list is the tool's own, so a tool that has no check 12 runs the checks it has and lets the read pass; one that has it
    is red. That 12 is one of the defaults is asserted apart (test_check_12_is_a_default_check)."""
    checks = [c for c in default_checks() if c not in ROWS_AGAINST_THE_TAG]
    env = {k: v for k, v in os.environ.items() if k != "FIREFOX_SOURCE"}
    return subprocess.run([sys.executable, "tools/engine.py", "prebuild", "--source", str(repo), "--head", "work", "--base", "tag",
                           "--tag", "tag", "--checks", ",".join(checks)], cwd=ROOT, env=env, capture_output=True, text=True, timeout=300)


def test_check_12_is_a_default_check():
    assert "12" in default_checks(), default_checks()


def test_prebuild_is_red_with_the_rule_of_check_12_on_a_tree_with_a_host_gl_read(tmp_path):
    green = prebuild(fixture(tmp_path / "green", DECLARED))
    assert green.returncode == 0, green.stdout + green.stderr
    red = prebuild(fixture(tmp_path / "red", READ))
    out = red.stdout + red.stderr
    assert red.returncode != 0, out
    assert ("FAIL %s:3: `gl->GetUIntegerv(LOCAL_GL_STENCIL_WRITEMASK, &m);` calls GetUIntegerv with LOCAL_GL_STENCIL_WRITEMASK: read of the host"
            % FILE) in out, out
    assert "Rule: docs/decisions/product-01-no-value-from-the-host.md" in out, out
    assert "prebuild 12 no host GL read of a declared value: 1 FAIL" in out, out
