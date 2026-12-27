"""Every leg of the job `wrapper-e2e` of gate.yml has a `timeout:` that covers the longest the leg was measured to need, with a declared margin.

The row of a leg with no `timeout:` of its own gets the job's default, 25 minutes (`timeout-minutes: ${{ matrix.timeout || 25 }}`). In the candidate 16
(run 50727996117) three legs were cancelled by that default: wrapper.unit.all.linux at 96% of its tests, wrapper.e2e.suite.windows.4 at 96% and
wrapper.e2e.doh on Windows at 58%, and the candidate never judged them. Their time had grown past the default and nobody had measured it: the number
was chosen by eye. The rule is a formula from a measurement:

    timeout = ceil(longest x factor / round_up_to_minutes) x round_up_to_minutes     (in minutes, never more than the 360 of GitHub)

`tools/gate-leg-durations.json` holds the longest of each leg that took 15 minutes or more (job started_at to completed_at of the runs it names; a leg
cancelled by its own timeout has no end, so its longest is that cancelled time as a lower bound, or the estimate its `basis` writes), the factor (1.3) and
the rounding (5 minutes). A leg measured longer is raised there and in gate.yml in one change. A leg that is not in the table has no rule here: the table
lists the legs measured near the default, not every leg.

    python -m pytest tools/tests/test_every_gate_leg_has_the_time_it_was_measured_to_need.py
"""
import json
import math
import re
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]
GATE = ROOT / ".github" / "workflows" / "gate.yml"
TABLE = ROOT / "tools" / "gate-leg-durations.json"
JOB = "wrapper-e2e"


def load_table() -> dict:
    return json.loads(TABLE.read_text(encoding="utf-8"))


def default_minutes(job: dict) -> int:
    """The default of the job's `timeout-minutes: ${{ matrix.timeout || N }}`, N; a job that does not read the leg's budget has none."""
    m = re.fullmatch(r"\$\{\{\s*matrix\.timeout\s*\|\|\s*(\d+)\s*\}\}", str(job.get("timeout-minutes", "")).strip())
    return int(m.group(1)) if m else 0


def required_minutes(longest_s: int, factor: float, step: int) -> int:
    return int(math.ceil(longest_s * factor / 60.0 / step)) * step


def problems(gate: dict, table: dict) -> list:
    """One line per leg of the table that has less time than its measurement asks for, per leg of the table that has no row, and per job that does not read the leg's budget."""
    job = gate["jobs"][JOB]
    default = default_minutes(job)
    if not default:
        return ["the job %s does not read its budget from the leg (`timeout-minutes: ${{ matrix.timeout || N }}`)" % JOB]
    rows = {"%s/%s" % (r["suite"], r["leg"]): r for r in job["strategy"]["matrix"]["include"]}
    out = []
    for key, entry in sorted(table["legs"].items()):
        row = rows.get(key)
        if row is None:
            out.append("%s: the table measures a leg that gate.yml no longer has" % key)
            continue
        have = int(row.get("timeout", default))
        want = required_minutes(entry["longest_s"], table["factor"], table["round_up_to_minutes"])
        if want > table["github_limit_minutes"]:
            out.append("%s: %d minutes asked, GitHub gives %d at most: split the leg" % (key, want, table["github_limit_minutes"]))
        elif have < want:
            out.append("%s: has %d minutes (%s), the longest measured %d s x %s asks %d" % (
                key, have, "its own" if "timeout" in row else "the default", entry["longest_s"], table["factor"], want))
    return out


def test_every_gate_leg_has_the_time_it_was_measured_to_need():
    gate = yaml.safe_load(GATE.read_text(encoding="utf-8"))
    assert problems(gate, load_table()) == []


def test_a_leg_without_a_timeout_of_its_own_that_was_measured_beyond_the_default_is_red():
    table = load_table()
    gate = yaml.safe_load(GATE.read_text(encoding="utf-8"))
    job = gate["jobs"][JOB]
    default = default_minutes(job)
    beyond = [k for k, e in table["legs"].items() if required_minutes(e["longest_s"], table["factor"], table["round_up_to_minutes"]) > default]
    assert "wrapper.unit.all.linux/linux-x86_64" in beyond and "wrapper.e2e.doh/win-x86_64" in beyond and "wrapper.unit.all.windows/win-x86_64" in beyond
    old = {"jobs": {JOB: {"timeout-minutes": "${{ matrix.timeout || 25 }}", "strategy": {"matrix": {"include": [
        {"suite": k.split("/")[0], "leg": k.split("/")[1]} for k in table["legs"]]}}}}}
    found = problems(old, table)
    assert len(found) == len(beyond) and all("the default" in line for line in found), found


def test_a_row_with_the_time_of_its_formula_is_green_and_one_minute_less_is_red():
    table = {"factor": 1.3, "round_up_to_minutes": 5, "github_limit_minutes": 360,
             "legs": {"s/l": {"longest_s": 1580}}}   # 26.3 minutes x 1.3 = 34.2: 35
    base = {"jobs": {JOB: {"timeout-minutes": "${{ matrix.timeout || 25 }}", "strategy": {"matrix": {"include": []}}}}}

    def with_row(row):
        gate = json.loads(json.dumps(base))
        gate["jobs"][JOB]["strategy"]["matrix"]["include"].append(row)
        return problems(gate, table)

    assert required_minutes(1580, 1.3, 5) == 35
    assert with_row({"suite": "s", "leg": "l", "timeout": 35}) == []
    assert len(with_row({"suite": "s", "leg": "l", "timeout": 34})) == 1
    assert len(with_row({"suite": "s", "leg": "l"})) == 1


def test_the_job_must_read_its_budget_from_the_leg_and_a_leg_of_the_table_must_still_exist():
    table = {"factor": 1.3, "round_up_to_minutes": 5, "github_limit_minutes": 360, "legs": {"s/l": {"longest_s": 600}}}
    fixed = {"jobs": {JOB: {"timeout-minutes": 25, "strategy": {"matrix": {"include": []}}}}}
    assert len(problems(fixed, table)) == 1
    gone = {"jobs": {JOB: {"timeout-minutes": "${{ matrix.timeout || 25 }}", "strategy": {"matrix": {"include": []}}}}}
    assert problems(gone, table) == ["s/l: the table measures a leg that gate.yml no longer has"]


def test_the_table_says_where_each_longest_came_from():
    table = load_table()
    assert table["factor"] >= 1.0 and table["round_up_to_minutes"] > 0 and table["runs_read"]
    for key, entry in table["legs"].items():
        assert entry["longest_s"] > 0 and entry["run"] in table["runs_read"] and entry["job"], key
        if entry["kind"] == "estimated":
            assert entry["estimated_longest_s"] == entry["longest_s"] and len(entry["basis"]) > 80, key
        else:
            assert entry["kind"] in ("finished", "cancelled-by-its-timeout (at least)"), key
