"""While the series knows of an open defect no release is made (tools/open-defects.json, tools/open_defects.py).

    python -m pytest -q tools/tests/test_open_defects.py
"""
import json
import re
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402
import open_defects  # noqa: E402

OPEN = {"id": "F1", "area": "network", "since": "2026-12-24"}
ACCEPTED = {"by": "the owner", "date": "2026-12-24", "release": 79, "reason": "already in a published release, outside the goals of 79"}


LATE = {**ACCEPTED, "release": 80, "reason": "already in a published release, outside the goals of 80"}
# A row an accepted field may be on: an id of the closed list, so that what makes a row of these tests red is only what the test says.
LEFT = {**OPEN, "id": min(open_defects.ACCEPTED_FOR_79)}


def run(tmp_path, rows, kind, registry=({"test": "gtest:A.B"},), text=None, release=79):
    listed, known = tmp_path / "open-defects.json", tmp_path / "regressions.json"
    if rows is not None:
        listed.write_text(json.dumps(rows) if text is None else text, encoding="utf-8")
    known.write_text(json.dumps(list(registry)), encoding="utf-8")
    number = ["--release", str(release)] if kind == "release" and release is not None else []
    return open_defects.main(["--file", str(listed), "--regressions", str(known), "--kind", kind, *number])


def test_an_empty_list_passes_a_release(tmp_path):
    assert run(tmp_path, [], "release") == 0


def test_an_open_row_stops_a_release_and_is_printed_by_a_candidate(tmp_path, capsys):
    assert run(tmp_path, [OPEN], "release") == 1
    assert run(tmp_path, [OPEN], "candidate") == 0
    assert run(tmp_path, [OPEN], "red-on-old") == 0
    assert capsys.readouterr().out.count("F1 (network)") == 3


@pytest.mark.parametrize("field", [{"closed_by": "gtest:A.B"}, {"closed_by": "wrapper:tests/test_x_e2e.py::test_y"}, {"accepted": ACCEPTED}])
def test_a_closed_or_accepted_row_passes_a_release(tmp_path, field):
    assert run(tmp_path, [{**LEFT, **field}], "release") == 0


def test_an_accepted_row_is_printed_every_time(tmp_path, capsys):
    run(tmp_path, [{**LEFT, "accepted": ACCEPTED}], "release")
    assert "accepted by the owner on 2026-12-24" in capsys.readouterr().out


def test_a_row_accepted_for_another_release_is_open(tmp_path, capsys):
    rows = [{**LEFT, "accepted": ACCEPTED}]
    assert run(tmp_path, rows, "release", release=80) == 1
    assert f"{LEFT['id']} (network), accepted for firefox-79 only" in capsys.readouterr().out
    assert run(tmp_path, rows, "release", release=79) == 0
    assert run(tmp_path, rows, "candidate") == 0


def test_a_release_without_its_number_is_red(tmp_path):
    with pytest.raises(SystemExit) as stop:
        run(tmp_path, [], "release", release=None)
    assert stop.value.code == 2


def test_no_defect_can_be_accepted_from_firefox_80_on(tmp_path, capsys):
    assert run(tmp_path, [{**LEFT, "accepted": LATE}], "release", release=80) == 1
    assert "no defect can be accepted from firefox-80 on: close it with its test" in capsys.readouterr().out


@pytest.mark.parametrize("kind", open_defects.KINDS)
def test_no_new_defect_can_be_left_in_firefox_79(tmp_path, capsys, kind):
    assert run(tmp_path, [{**OPEN, "id": "F9999", "accepted": ACCEPTED}], kind) == 1
    assert "the defects firefox-79 leaves in are a closed list: close F9999 with its test" in capsys.readouterr().out


def test_the_closed_list_is_the_accepted_rows_of_the_file():
    """An id stays in the list only while its row is accepted: the change that closes the row takes the id out."""
    rows = json.loads((TOOLS / "open-defects.json").read_text(encoding="utf-8"))
    assert open_defects.ACCEPTED_FOR_79 == {row["id"] for row in rows if "accepted" in row}


@pytest.mark.parametrize("row", [
    {**OPEN, "closed_by": "gtest:A.Other"},
    {**OPEN, "closed_by": "tests/test_x_e2e.py"},
    {**LEFT, "closed_by": "gtest:A.B", "accepted": ACCEPTED},
    {**LEFT, "accepted": {"by": "the owner"}},
    {**LEFT, "accepted": {"by": "the owner", "date": "2026-12-24"}},
    {**LEFT, "accepted": {**ACCEPTED, "reason": "a sentence of its own"}},
    {**LEFT, "accepted": {**ACCEPTED, "release": 80}},
    {**LEFT, "accepted": LATE},
    {**LEFT, "accepted": {"by": "somebody", "date": "2026-12-24"}},
    {**OPEN, "since": "24/12"},
    {**OPEN, "closed": True},
    {**OPEN, "what": "a sentence"},
    {**OPEN, "area": "other"},
    {**OPEN, "id": "a sentence"},
    {key: value for key, value in OPEN.items() if key != "since"},
    {key: value for key, value in OPEN.items() if key != "area"},
])
@pytest.mark.parametrize("kind", open_defects.KINDS)
def test_a_wrong_row_is_red_for_every_kind(tmp_path, row, kind):
    assert run(tmp_path, [row], kind) == 1


@pytest.mark.parametrize("kind", open_defects.KINDS)
def test_a_missing_or_broken_file_is_red(tmp_path, kind):
    assert run(tmp_path, None, kind) == 1
    assert run(tmp_path, [], kind, text="[") == 1
    assert run(tmp_path, {}, kind) == 1


def test_a_kind_that_is_empty_is_red(tmp_path):
    with pytest.raises(SystemExit) as stop:
        run(tmp_path, [], "")
    assert stop.value.code == 2


def test_the_file_of_the_series_has_the_right_shape():
    registry = {row["test"] for row in json.loads((TOOLS / "regressions.json").read_text(encoding="utf-8"))}
    rows = json.loads((TOOLS / "open-defects.json").read_text(encoding="utf-8"))
    assert open_defects.problems(rows, registry) == []


def test_a_row_of_main_that_is_gone_is_found():
    main_rows = [OPEN, {**OPEN, "id": "F2"}]
    assert open_defects.gone([OPEN], main_rows) == ["F2"]
    assert open_defects.gone([{**OPEN, "accepted": ACCEPTED}, {**OPEN, "id": "F2", "closed_by": "gtest:A.B"}], main_rows) == []


def test_no_row_of_main_is_gone():
    """Main is read from git, as the budgets are; a main without the file is the first entry, a main that does not resolve is red."""
    assert engine.compare_ref_resolves(engine.compare_ref()), "origin/main does not resolve: fetch it"
    text = engine.main_budget_text("open-defects.json")
    rows = json.loads((TOOLS / "open-defects.json").read_text(encoding="utf-8"))
    assert open_defects.gone(rows, json.loads(text) if text is not None else []) == []


def test_a_row_is_closed_only_with_a_registry_row_of_the_same_change():
    closed = {**OPEN, "closed_by": "gtest:A.B"}
    assert open_defects.unproven([closed], [OPEN], {"gtest:A.B"}) == ["F1"]
    assert open_defects.unproven([closed], [{**OPEN, "accepted": ACCEPTED}], {"gtest:A.B"}) == ["F1"]
    assert open_defects.unproven([closed], [], {"gtest:A.B"}) == ["F1"]
    assert open_defects.unproven([closed], [OPEN], {"gtest:A.C"}) == []
    assert open_defects.unproven([closed], [closed], {"gtest:A.B"}) == []
    assert open_defects.unproven([OPEN], [OPEN], {"gtest:A.B"}) == []


def test_no_row_is_closed_without_its_registry_row():
    assert engine.compare_ref_resolves(engine.compare_ref()), "origin/main does not resolve: fetch it"
    listed, registry = engine.main_budget_text("open-defects.json"), engine.main_budget_text("regressions.json")
    rows = json.loads((TOOLS / "open-defects.json").read_text(encoding="utf-8"))
    assert open_defects.unproven(rows, json.loads(listed) if listed else [], {row["test"] for row in json.loads(registry)}) == []


STEP = """name: The known defects of the series, from main
shell: bash
env:
  SERIES_MAIN: {series_main}
  KIND: {kind}{number_env}
run: |
  set -e
  python3 .series/platform/ci/src/scripts/ci/git_network.py git -C .series fetch --no-tags --depth=1 origin "$SERIES_MAIN"
  from="$SERIES_MAIN"
  if [ "$KIND" != release ] && ! git -C .series cat-file -e "$SERIES_MAIN:tools/open-defects.json" 2>/dev/null; then from=HEAD; fi
  mkdir -p .main-list/tools .main-list/docs/decisions
  for f in tools/open_defects.py tools/failure.py tools/open-defects.json tools/regressions.json docs/decisions/ci-14-the-regression-registry-and-the-known-defects.md; do git -C .series show "$from:$f" > ".main-list/$f"; done
  python3 .main-list/tools/open_defects.py --file .main-list/tools/open-defects.json --regressions .main-list/tools/regressions.json --kind "$KIND"{number_option}"""

# How a step that has the number of the release hands it over. A step that has none passes no --release, and the judge is red on kind release.
NUMBER_OPTION = ' ${RELEASE_TAG:+--release "${RELEASE_TAG#firefox-}"}'

STEPS = [
    ("checks.yml", "open-defects", "${{ needs.core-ref.outputs.series_main }}", "${{ inputs.kind }}", None),
    ("release.yml", "plan", "${{ steps.pins.outputs.series_main }}", "${{ inputs.kind || 'candidate' }}", "${{ inputs.release_tag }}"),
    ("publish.yml", "publish", "${{ inputs.series_main }}", "release", "${{ inputs.tag }}"),
]


def workflow_text(name):
    return (ROOT / ".github" / "workflows" / name).read_text(encoding="utf-8")


def step_without_comments(step):
    """The step as its keys and commands, at column 0: what a comment or a blank line adds is dropped."""
    lines = [line for line in step.splitlines() if line.strip() and not line.lstrip().startswith("#")]
    return "\n".join([lines[0].strip()] + [line[8:] for line in lines[1:]])


@pytest.mark.parametrize("workflow,job,series_main,kind,number", STEPS)
def test_the_jobs_that_must_run_the_check_run_it_with_no_way_around_it(workflow, job, series_main, kind, number):
    """The step is compared whole: an `if`, a `continue-on-error`, a pipe or a `; true` anywhere in it is a difference. The job itself has no condition either."""
    body = re.search(r"^  %s:\n(.*?)(?=^  [\w-]+:\n|\Z)" % job, workflow_text(workflow), re.S | re.M).group(1)
    assert not re.search(r"^    (if|continue-on-error):", body, re.M), f"{workflow}: the job {job} has no condition"
    steps = [step for step in re.split(r"^      - ", body, flags=re.M) if "open_defects.py" in step]
    assert len(steps) == 1, f"{workflow}: the job {job} runs tools/open_defects.py in one step"
    number_env, number_option = ("\n  RELEASE_TAG: " + number, NUMBER_OPTION) if number else ("", "")
    assert step_without_comments(steps[0]) == STEP.format(series_main=series_main, kind=kind, number_env=number_env, number_option=number_option)


PROMOTE_CHECK = 'python3 tools/open_defects.py --file tools/open-defects.json --regressions tools/regressions.json --kind release --release "${TAG#firefox-}"'


def test_promote_asks_about_the_number_of_the_tag_it_publishes():
    """Both checks of promote.yml, the one before the approval and the one before the tag, count a row accepted for another release as open."""
    text = workflow_text("promote.yml")
    calls = [line[line.index("python3 "):] for line in text.splitlines() if "open_defects.py" in line and not line.lstrip().startswith("#")]
    assert calls == [PROMOTE_CHECK] * 2
    verify = re.search(r"^  verify:\n(.*?)(?=^  [\w-]+:\n)", text, re.S | re.M).group(1)
    assert "          TAG: ${{ steps.main.outputs.tag }}\n        run: " + PROMOTE_CHECK + "\n" in verify
    assert "      TAG: ${{ needs.verify.outputs.tag }}\n" in text[text.index("\n  promote:\n"):]


def test_whatever_makes_a_release_asks_about_the_open_defects_before_it_does():
    """promote.yml is the publisher; publish.yml stays in the file but its job cannot run (the plan refuses kind=release)."""
    make = re.compile(r"^[^#\n]*(\bgh release create\b|uses: softprops/action-gh-release@)", re.M)
    makers = sorted(path.name for path in (ROOT / ".github" / "workflows").glob("*.yml") if make.search(workflow_text(path.name)))
    assert makers == ["promote.yml", "publish.yml"]
    for name in makers:
        text = workflow_text(name)
        assert text.rindex("open_defects.py", 0, make.search(text).start()) >= 0
    text = workflow_text("promote.yml")
    job = text[text.index("\n  promote:\n"):]
    assert job.index("open_defects.py") < job.index("gh release create")


def test_a_release_hands_its_kind_to_the_checks():
    call = re.search(r"^  checks:\n(.*?)(?=^  [\w-]+:\n)", workflow_text("release.yml"), re.S | re.M).group(1)
    assert "      kind: ${{ needs.plan.outputs.kind }}\n" in call
