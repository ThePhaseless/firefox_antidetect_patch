"""tools/mozilla-defects.json: the series' list of known Mozilla defects, read by the CI scripts that find crashes (gtest_run.py, xpcshell_run.py).

A crash that comes from a defect of Mozilla's own Firefox is excused by name, exactly, by the core's matcher (scripts/ci_mozilla_defects.py of the core's main) against this
list, for the Firefox version of the engine (the mozilla_tag of UPSTREAM.json). The matcher is the core's and is not imported here: these cases hold the shape of the list,
the keys the matcher's `check` requires of a row, so that a malformed list is red before a run reads it. [] when no defect is known.

  * the file is a JSON array, written with LF and a closing newline;
  * every row has exactly the fields of the format, an id D<n> once, a signature with a process, a phase and a thread or frames, and a Firefox range;
  * a row's range contains the Firefox version of this series (a port re-justifies the row for its version or drops it);
  * the file is the series' own (a hand commit may touch it, the export never does).

    python -m pytest -q tools/tests/test_mozilla_defects_list.py
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import export_paths  # noqa: E402

LIST = ROOT / "tools" / "mozilla-defects.json"
ROW_KEYS = {"id", "bug", "firefox", "signature", "seen", "why"}
SIGNATURE_KEYS = {"process", "phase", "thread", "frames", "reason"}
PHASES = ("startup", "run", "exit")


def version_of_the_series():
    """(major, minor) of the Mozilla tag of UPSTREAM.json: FIREFOX_159_0_RELEASE is (159, 0)."""
    tag = json.loads((ROOT / "UPSTREAM.json").read_text(encoding="utf-8"))["mozilla_tag"]
    m = re.fullmatch(r"FIREFOX_(\d+)_(\d+)(?:_\d+)*_RELEASE", tag)
    assert m, "the mozilla_tag %r is not FIREFOX_<major>_<minor>[_<patch>]_RELEASE" % tag
    return int(m.group(1)), int(m.group(2))


def problems(rows, version):
    """The problems of a list for a Firefox version, by the keys and ranges the core's matcher requires; empty when well formed."""
    if not isinstance(rows, list):
        return ["the file is not a JSON array of rows ([] when no defect is known)"]
    out, ids = [], set()
    for i, row in enumerate(rows):
        where = "row #%d" % i
        if not isinstance(row, dict):
            out.append("%s is not an object" % where)
            continue
        if set(row) != ROW_KEYS:
            out.append("%s has the fields %s, the format has %s" % (where, sorted(row), sorted(ROW_KEYS)))
            continue
        if not re.fullmatch(r"D\d+", str(row["id"])) or row["id"] in ids:
            out.append("%s: the id %r is not D<n> or is not unique" % (where, row["id"]))
        ids.add(row["id"])
        sig = row["signature"]
        if not isinstance(sig, dict) or set(sig) - SIGNATURE_KEYS or not {"process", "phase"} <= set(sig) or not ({"thread", "frames"} & set(sig)):
            out.append("%s: the signature needs a process, a phase, and a thread or frames (and no other field than %s)" % (where, sorted(SIGNATURE_KEYS)))
        elif sig["phase"] not in PHASES:
            out.append("%s: the phase %r is not one of %s" % (where, sig["phase"], PHASES))
        rng = row["firefox"]
        lo = re.fullmatch(r"(\d+)\.(\d+)", str(rng.get("from"))) if isinstance(rng, dict) else None
        hi = re.fullmatch(r"(\d+)\.(\d+|\*)", str(rng.get("to"))) if isinstance(rng, dict) else None
        if not lo or not hi:
            out.append("%s: the firefox range is not {from: major.minor, to: major.minor or major.*}" % where)
        elif not (int(lo.group(1)), int(lo.group(2))) <= version <= (int(hi.group(1)), 10 ** 9 if hi.group(2) == "*" else int(hi.group(2))):
            out.append("%s: its range does not contain Firefox %d.%d of this series" % (where, version[0], version[1]))
        if not (row["bug"] == "" or re.fullmatch(r"https://bugzilla\.mozilla\.org/show_bug\.cgi\?id=\d+", str(row["bug"]))):
            out.append("%s: the bug is neither empty nor a Bugzilla URL" % where)
        if not re.fullmatch(r"[\w.-]+/[\w.-]+/actions/runs/\d+(/job/\d+)?", str(row["seen"])) or not str(row["why"]).strip():
            out.append("%s: `seen` is not a run, or `why` is empty" % where)
    return out


GOOD = {"id": "D31", "bug": "", "firefox": {"from": "159.0", "to": "159.*"},
        "signature": {"process": "backgroundtask", "phase": "exit", "thread": "FSBroker"},
        "seen": "oss-invisible/firefox_antidetect_patch/actions/runs/1", "why": "one line"}


def test_the_list_is_a_json_array_with_lf_and_a_closing_newline_and_its_rows_are_well_formed_for_the_series_version():
    raw = LIST.read_bytes()
    assert b"\r" not in raw and raw.endswith(b"\n")
    rows = json.loads(raw.decode("utf-8"))
    assert isinstance(rows, list)
    assert problems(rows, version_of_the_series()) == []


def test_the_shape_check_refuses_what_the_matchers_check_refuses():
    version = (159, 0)
    assert problems([GOOD], version) == [] and problems([], version) == []
    assert problems({}, version) != [] and problems([GOOD, GOOD], version) != []
    assert problems([dict(GOOD, id="31")], version) != [] and problems([{k: v for k, v in GOOD.items() if k != "why"}], version) != []
    assert problems([dict(GOOD, signature={"process": "gpu", "phase": "exit"})], version) != []
    assert problems([dict(GOOD, signature={"process": "gpu", "phase": "later", "thread": "T"})], version) != []
    assert problems([GOOD], (160, 0)) != [] and problems([dict(GOOD, firefox={"from": "159.0", "to": "159.2"})], (159, 3)) != []
    assert problems([dict(GOOD, bug="bugzilla")], version) != []


def test_the_list_is_the_series_own_file():
    assert export_paths.kind("tools/mozilla-defects.json") == export_paths.OWN
