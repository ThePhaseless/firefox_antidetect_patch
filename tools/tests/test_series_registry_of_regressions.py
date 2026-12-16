"""The series has a registry of regression tests, tools/regressions.json (rule ci-14).

Every repository of the set has its own: the wrapper's and the core's are ci/regressions.json, the series' is tools/regressions.json, a JSON array with one row per
regression test that lives in the series (tools/tests). The checker is the core's (scripts/ci_regressions.py of the core's main, read by the rounds from there: the
judge is never the branch being judged): `check` on a pull request holds that the registry only grows against main's, and `candidate` holds that the candidate ran
every row on each system. Here: the file exists and is an array, so that both read a registry and not a missing file.

    python -m pytest -q tools/tests/test_series_registry_of_regressions.py
"""
import json
from pathlib import Path

REGISTRY = Path(__file__).resolve().parents[1] / "regressions.json"


def test_the_series_has_a_registry_of_regressions_and_it_is_a_json_array():
    assert REGISTRY.is_file(), "tools/regressions.json is missing: the rounds read the series' registry of regression tests there (ci-14)"
    rows = json.loads(REGISTRY.read_text(encoding="utf-8"))
    assert isinstance(rows, list), "tools/regressions.json is not a JSON array of rows"
    assert all(isinstance(row, dict) for row in rows), "every row is an object"
