#!/usr/bin/env python3
"""The set of a round of the series' checks: the wrapper and the core the core's checks read (decision ci-05).

A round of series.yml (a pull request, a push to main) calls checks.yml with `wrapper_ref: main` and no core_ref, so the core under its checks is the one the
wrapper's main pins. A release that renames a pref changes engine and core together (decision prefs-01), and the wrapper's main pins the new core only at the
wrapper's release, after the series merge: with no other way every round of that release is red, and `gate` is a required check of main. The series therefore
keeps an optional file, `tools/round-set.json`: the wrapper commit and the core commit the rounds of that release read, both full 40-hex shas,

    {"wrapper_ref": "<40 lower-case hex>", "core_ref": "<40 lower-case hex>"}

    round_set.py --wrapper-ref <input> --core-ref <input> --file <tools/round-set.json>

It prints exactly two lines, which a workflow appends to $GITHUB_OUTPUT:

    wrapper_ref=<what the round reads as the wrapper>
    core_ref=<what the round reads as the core, empty: the core the wrapper pins>

The file is read ONLY when the caller gave neither (wrapper_ref empty or `main`, core_ref empty): a candidate (release.yml, which hands over its own wrapper_ref and
core_ref) is never changed by it. A missing file is the rounds as they were (main, derived). A file that is present and is not exactly the two keys with a full
lower-case sha each is a refusal, never a fall back to main: a half-written file does not turn a red round into a green one by reading something else. The
resolver (release_plan.py --resolve-core-ref) still checks that the core builds the version the wrapper pins, so a stale pair is red naming both versions.
The file goes in the clean-up after the publication (skill `release`, step 12). Exit codes: 0 green, 1 a refusal (FAIL: where, saw, expected, Fix).
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

FULL_SHA = re.compile(r"[0-9a-f]{40}")
KEYS = ("wrapper_ref", "core_ref")


class Refusal(Exception):
    """The file does not hold: where, what was seen, what was expected, and the next thing to do (the form of main_pins.py)."""

    def __init__(self, where: str, saw: str, expected: str, fix: str):
        super().__init__("FAIL %s: saw %s, expected %s. Fix: %s" % (where, saw, expected, fix))


def parse(text: str) -> dict:
    """{wrapper_ref, core_ref} of the file's text: a JSON object with exactly those two keys, each a full lower-case 40-hex sha; a Refusal otherwise."""
    where = "tools/round-set.json"
    try:
        doc = json.loads(text)
    except ValueError as error:
        raise Refusal(where, "not JSON (%s)" % error, "a JSON object with wrapper_ref and core_ref",
                      "write the pair of the release, or remove the file to read the wrapper's main") from None
    if not isinstance(doc, dict) or sorted(doc) != sorted(KEYS):
        raise Refusal(where, repr(sorted(doc)) if isinstance(doc, dict) else type(doc).__name__, "exactly the keys %s" % ", ".join(KEYS),
                      "write the two keys and nothing else, or remove the file")
    for key in KEYS:
        if not isinstance(doc[key], str) or not FULL_SHA.fullmatch(doc[key]):
            raise Refusal("%s of %s" % (key, where), repr(doc[key]), "a full 40-hex lower-case sha",
                          "a short sha, an upper-case one or a branch name moves or is ambiguous: give the commit as git prints it")
    return {key: doc[key] for key in KEYS}


def resolve(wrapper_ref: str, core_ref: str, text) -> dict:
    """What the round reads: the caller's own pair when it gave either of them; else the file's pair when the file exists (`text` is its content, None when it
    does not); else main and the core the wrapper pins."""
    wrapper_ref, core_ref = (wrapper_ref or "").strip(), (core_ref or "").strip()
    if wrapper_ref not in ("", "main") or core_ref:
        return {"wrapper_ref": wrapper_ref, "core_ref": core_ref}
    if text is None:
        return {"wrapper_ref": wrapper_ref, "core_ref": ""}
    return parse(text)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--wrapper-ref", default="")
    parser.add_argument("--core-ref", default="")
    parser.add_argument("--file", required=True, help="tools/round-set.json of the series checkout; a missing file is the rounds as they were")
    a = parser.parse_args(argv)
    path = Path(a.file)
    try:
        got = resolve(a.wrapper_ref, a.core_ref, path.read_text(encoding="utf-8") if path.is_file() else None)
    except Refusal as refusal:
        print(refusal, file=sys.stderr)
        return 1
    for key in KEYS:
        print("%s=%s" % (key, got[key]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
