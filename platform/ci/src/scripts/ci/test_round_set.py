#!/usr/bin/env python3
"""The set of a round of the series' checks (scripts/ci/round_set.py, decision ci-05): the pair of tools/round-set.json, or the wrapper's main and the core it pins.

A release that renames a pref changes engine and core together (decision prefs-01), and the wrapper's main pins the new core only at the wrapper's release, after the
series merge: the rounds of series.yml (`wrapper_ref: main`, no core_ref) read the old core and were red, and `gate` is a required check of main. The series has an
optional file, tools/round-set.json, with the wrapper commit and the core commit those rounds read. Held here in two parts:

  1. the script: a round that gave neither a wrapper_ref (empty or main) nor a core_ref reads the file's pair; a candidate that gave its own never reads the file; a
     missing file is the rounds as they were; a present file that is not exactly the two keys with a full lower-case sha each is a refusal, never main;
  2. the job `core-ref` of checks.yml: its step `round` runs the script, in bash with pipefail, before the step that reads the wrapper, and the wrapper step and the
     core step read the step's outputs and not the inputs; the checkout of the series brings the script and the file.

    python3 scripts/ci/test_round_set.py
"""
from __future__ import annotations

import contextlib
import io
import json
import re
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
ROOT = HERE.parents[1]

import round_set  # noqa: E402

W, C = "a" * 40, "b" * 40
PAIR = json.dumps({"wrapper_ref": W, "core_ref": C})
OTHER = "d" * 40


def run(argv, text=None):
    """(exit code, stdout, stderr) of the script with the file holding `text` (None: no file)."""
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "round-set.json"
        if text is not None:
            path.write_text(text, encoding="utf-8")
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = round_set.main(list(argv) + ["--file", str(path)])
    return code, out.getvalue(), err.getvalue()


def refused(text, *needles):
    code, out, err = run([], text)
    return code == 1 and out == "" and err.startswith("FAIL ") and "Fix:" in err and all(n in err for n in needles)


def _steps():
    import yaml
    doc = yaml.safe_load((ROOT / ".github" / "workflows" / "checks.yml").read_text(encoding="utf-8"))
    return doc["jobs"]["core-ref"]["steps"]


def cases() -> list:
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    # ------------------------------------------------------------------------------------------------ the script
    add("round_set: a series round (wrapper main, no core_ref) with the file reads the file's pair, as two lines wrapper_ref= and core_ref=",
        run(["--wrapper-ref", "main"], PAIR) == (0, "wrapper_ref=%s\ncore_ref=%s\n" % (W, C), ""))
    add("round_set: an empty wrapper_ref is a series round too, and reads the file's pair",
        run([], PAIR) == (0, "wrapper_ref=%s\ncore_ref=%s\n" % (W, C), ""))
    add("round_set: with no file it prints the rounds as they were, main and no core_ref (the core the wrapper pins)",
        run(["--wrapper-ref", "main"], None) == (0, "wrapper_ref=main\ncore_ref=\n", ""))
    add("round_set: a candidate that gave its wrapper_ref and core_ref never reads the file, which is there",
        run(["--wrapper-ref", OTHER, "--core-ref", OTHER], PAIR) == (0, "wrapper_ref=%s\ncore_ref=%s\n" % (OTHER, OTHER), ""))
    add("round_set: a caller that gave only a wrapper_ref is not a series round, the file is not read",
        run(["--wrapper-ref", OTHER], PAIR) == (0, "wrapper_ref=%s\ncore_ref=\n" % OTHER, ""))
    add("round_set: a caller that gave only a core_ref is not a series round, the file is not read",
        run(["--wrapper-ref", "main", "--core-ref", OTHER], PAIR) == (0, "wrapper_ref=main\ncore_ref=%s\n" % OTHER, ""))
    add("round_set: a candidate with its own pair is not refused for a broken file it never reads",
        run(["--wrapper-ref", OTHER, "--core-ref", OTHER], "not json")[0] == 0)
    add("round_set: a file that is not JSON is refused with a FAIL line (where, saw, expected, Fix) and nothing printed, never a fall back to main",
        refused("{not json", "tools/round-set.json", "not JSON"))
    add("round_set: a file that is not an object is refused", refused("[1, 2]", "list", "exactly the keys"))
    add("round_set: a file without core_ref is refused", refused(json.dumps({"wrapper_ref": W}), "exactly the keys"))
    add("round_set: a file with a third key is refused", refused(json.dumps({"wrapper_ref": W, "core_ref": C, "note": "x"}), "exactly the keys"))
    add("round_set: a short sha is refused (it is ambiguous and moves)", refused(json.dumps({"wrapper_ref": W, "core_ref": "b" * 7}), "core_ref", "40-hex"))
    add("round_set: an upper-case sha is refused", refused(json.dumps({"wrapper_ref": "A" * 40, "core_ref": C}), "wrapper_ref", "40-hex"))
    add("round_set: a branch name is refused", refused(json.dumps({"wrapper_ref": "r77/final-candidate", "core_ref": C}), "wrapper_ref", "40-hex"))

    # ------------------------------------------------------------------------------------------------ the job core-ref of checks.yml
    steps = _steps()
    names = [s.get("name") for s in steps]
    at = {s.get("id"): i for i, s in enumerate(steps) if s.get("id")}
    step = steps[at["round"]] if "round" in at else {}
    run_text = str(step.get("run", ""))
    add("checks.yml: the job core-ref has a step `round` that runs round_set.py with the wrapper_ref and core_ref inputs of the caller and the series' tools/round-set.json",
        'platform/ci/src/scripts/ci/round_set.py --wrapper-ref "$WRAPPER_REF" --core-ref "$CORE_REF" --file .series/tools/round-set.json' in run_text
        and step.get("env") == {"WRAPPER_REF": "${{ inputs.wrapper_ref }}", "CORE_REF": "${{ inputs.core_ref }}"})
    add("checks.yml: the step `round` runs under bash with pipefail and writes its two lines to $GITHUB_OUTPUT, so a refusal fails the step and not only the `tee`",
        step.get("shell") == "bash" and '| tee -a "$GITHUB_OUTPUT"' in run_text)
    add("checks.yml: the step `round` comes after the series checkout and before the step that reads the wrapper and the step that derives the core",
        "round" in at and (steps[0].get("with") or {}).get("path") == ".series" and 0 < at["round"] < at.get("wrapper", -1) < at.get("core", -1))
    add("checks.yml: the wrapper step reads the wrapper_ref of the step `round`, and the core step reads its core_ref, and neither reads the inputs",
        (steps[at["wrapper"]].get("env") or {}).get("WRAPPER_REF") == "${{ steps.round.outputs.wrapper_ref }}"
        and (steps[at["core"]].get("env") or {}).get("CORE_REF") == "${{ steps.round.outputs.core_ref }}"
        and "inputs.wrapper_ref" not in str(steps[at["wrapper"]]) and "inputs.core_ref" not in str(steps[at["core"]]))
    sparse = str((steps[0].get("with") or {}).get("sparse-checkout", ""))
    add("checks.yml: the checkout of the series in the job core-ref brings round_set.py and tools/round-set.json",
        "platform/ci/src/scripts/ci/round_set.py" in sparse.split() and "tools/round-set.json" in sparse.split())
    add("checks.yml: no 40-hex sha is written in the job core-ref (the pair is the file's, never the workflow's)",
        "The set of this round" in names and not re.search(r"\b[0-9a-f]{40}\b", json.dumps([{k: v for k, v in s.items() if k != "uses"} for s in steps])))
    return out


def main() -> int:
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


def test_round_set():
    bad = [name for name, ok in cases() if not ok]
    assert not bad, bad


if __name__ == "__main__":
    sys.exit(main())
