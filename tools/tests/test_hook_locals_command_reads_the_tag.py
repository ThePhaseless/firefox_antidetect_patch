"""`engine.py hook-locals --source <repo>` reads the whole function of Mozilla's file at the tag, from the objects of the source (hook-02 point 3, C16).

`check` does not read the whole function: only `hook-locals --source` does, and the job `rebuilds` of checks.yml runs it on the tree the series makes
(tests/test_hook_locals.py has the rule's cases and the checks.yml step). Here the command runs as a process, as that job runs it, on a small
source repository whose tag has one Mozilla file with one function, and on a series that is the real tools with one folder:

  * a hook that passes a local of the function, outside an anchor, is a failure line of the judge and exit 1;
  * a hook that passes a parameter is green, and the `ok:` line names the tag it read;
  * the local is found from the whole function at the tag, not from the lines the hunk shows;
  * a tag the source does not have is red (a failure line, exit 1, a `next:` line, no `ok:` line): a rule that cannot run is not a pass.

    python -m pytest -q tools/tests/test_hook_locals_command_reads_the_tag.py
"""
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from test_export_writes_the_series import FOLDER, TAG, git, make_series  # noqa: E402
from test_hook_locals import hunk, patch  # noqa: E402

MOZILLA_FILE = "dom/base/Foo.cpp"
FUNCTION = "void Foo::Bar(int aX) {"
MOZILLA_SOURCE = FUNCTION + "\n  int local = aX + 1;\n  Use(local);\n}\n"
MARK = "  // STEALTH-HOOK(%s)" % FOLDER


def hooks_patch(argument: str) -> str:
    """A hook in the body of Foo::Bar, an `if` that passes `argument` (a hook of one statement is an anchor, which may pass a local); the hunk shows the
    whole function."""
    return patch(MOZILLA_FILE, hunk(1, 1, [" " + FUNCTION, "   int local = aX + 1;", "+  if (StealthSkip(%s)) {%s" % (argument, MARK), "+    return;", "+  }",
                                           "   Use(local);", " }"], FUNCTION))


RED_PATCH, GREEN_PATCH = hooks_patch("local"), hooks_patch("aX")


@pytest.fixture
def world(tmp_path):
    """(series, source): the source's tag has Foo.cpp; the series is the real tools with one folder, committed, origin/main its head."""
    source = tmp_path / "firefox"
    source.mkdir()
    git(source, "init", "-q")
    git(source, "config", "core.autocrlf", "false")
    (source / MOZILLA_FILE).parent.mkdir(parents=True)
    (source / MOZILLA_FILE).write_bytes(MOZILLA_SOURCE.encode())
    git(source, "add", ".")
    git(source, "commit", "-qm", "upstream")
    git(source, "tag", TAG)
    return make_series(tmp_path, [FOLDER]), source


def hook_locals(series: Path, source: Path, text: str):
    """The series with the folder in SERIES and `text` as its hooks.patch (what the export would have written), then the command as checks.yml runs it
    (the tag is the `mozilla_tag` of UPSTREAM.json): (the finished process, its failure lines)."""
    (series / "SERIES").write_text(FOLDER + "\n", encoding="utf-8", newline="\n")
    (series / FOLDER / "hooks.patch").write_text(text, encoding="utf-8", newline="\n")
    done = subprocess.run([sys.executable, "-B", "tools/engine.py", "hook-locals", "--source", str(source)], cwd=series, capture_output=True,
                          text=True, encoding="utf-8", errors="replace")
    return done, [line for line in done.stdout.splitlines() if line.startswith("FAIL ")]


def test_a_hook_that_passes_a_local_of_mozillas_function_is_red_with_the_message_of_the_judge(world):
    series, source = world
    done, found = hook_locals(series, source, RED_PATCH)
    assert done.returncode == 1 and len(found) == 1, done.stdout + done.stderr
    line = found[0]
    assert line.startswith("FAIL %s/hooks.patch, %s" % (FOLDER, MOZILLA_FILE)) and "C16" in line and "(at line 3: local)" in line, line
    assert line.endswith("Rule: docs/decisions/hook-02-shape-and-contract.md"), line
    assert done.stdout.rstrip().splitlines()[-1].startswith("next: "), done.stdout


def test_a_hook_that_passes_a_parameter_is_green_and_the_ok_line_names_the_tag(world):
    series, source = world
    done, found = hook_locals(series, source, GREEN_PATCH)
    assert done.returncode == 0 and found == [], done.stdout + done.stderr
    assert any(line.startswith("ok: ") and "(read from %s)" % TAG in line for line in done.stdout.splitlines()), done.stdout


def test_the_local_is_found_from_the_whole_function_at_the_tag_not_from_the_lines_the_hunk_shows(world):
    """The hunk shows only the hook and one line: the declaration of `local` is read from the tag's objects in the source."""
    series, source = world
    narrow = patch(MOZILLA_FILE, hunk(3, 3, ["+  if (StealthSkip(local)) {" + MARK, "+    return;", "+  }", "   Use(local);", " }"], FUNCTION))
    done, found = hook_locals(series, source, narrow)
    assert done.returncode == 1 and len(found) == 1 and "C16" in found[0], done.stdout + done.stderr


def test_a_tag_the_source_does_not_have_is_red_not_a_pass(world):
    """The tag is not a commit of the source: no function of Mozilla can be read, so every hook would pass. The command says so and is red."""
    series, source = world
    git(source, "tag", "-d", TAG)
    done, found = hook_locals(series, source, GREEN_PATCH)
    assert done.returncode == 1 and len(found) == 1, done.stdout + done.stderr
    assert TAG in found[0] and "is not in the source repository" in found[0], found[0]
    assert not any(line.startswith("ok: ") for line in done.stdout.splitlines()), done.stdout
    assert done.stdout.rstrip().splitlines()[-1].startswith("next: "), done.stdout
