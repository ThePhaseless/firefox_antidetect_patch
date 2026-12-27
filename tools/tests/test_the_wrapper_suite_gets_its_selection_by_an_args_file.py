"""The wrapper legs of gate.yml give pytest the selection of their row in a file, never on the command line.

The selection is every test file of the row (`scripts/ci_verdict.py args`, the wrapper's), and it grows with the tests. A process of Windows takes at most 32767
characters: the wrapper's own unit suite passed that and did not start (playwright#799), and a gate leg that runs the same row builds the same command.

    python -m pytest -q tools/tests/test_the_wrapper_suite_gets_its_selection_by_an_args_file.py
"""
import re
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]


def step_that_selects():
    doc = yaml.safe_load((ROOT / ".github" / "workflows" / "gate.yml").read_text(encoding="utf-8"))
    found = [s["run"] for s in doc["jobs"]["wrapper-e2e"]["steps"] if "args --required ci/required-suites.json" in str(s.get("run", ""))]
    assert len(found) == 1, "expected one step of wrapper-e2e that writes the selection, found %d" % len(found)
    return found[0]


def test_every_pytest_of_the_row_reads_the_selection_from_its_file():
    run = step_that_selects()
    written = re.findall(r"--with-marker > (\S+)", run)
    assert len(written) == 1, "the step writes the selection into one file: %r" % written
    calls = [line.strip() for line in run.splitlines() if re.match(r"\s*PYTEST(_PART)?=\(", line)]
    assert len(calls) == 2, "the suite is run by PYTEST and by PYTEST_PART: %r" % calls
    for call in calls:
        assert " -m pytest @%s " % written[0] in call, "pytest reads the selection from %s, not from its command line: %s" % (written[0], call)


def test_the_list_of_files_is_not_expanded_into_an_argument_list():
    run = step_that_selects()
    assert not re.search(r"mapfile[^\n]*args\.txt|\$\(\s*cat[^\n)]*args\.txt|\$\{SELECT", run), "the selection is expanded onto a command line again"
