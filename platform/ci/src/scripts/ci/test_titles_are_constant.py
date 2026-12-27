#!/usr/bin/env python3
"""No case title of any module of scripts/ci holds a temporary path of the run.

A judge names a case by its title, taken from main's run (retired-cases.json names the cases of a retirement that way). A title that embeds the output of its run, with a temporary path of
that run in it (`/tmp/tmpgcirgjtx/status`, `/tmp/tmp.xlM7VAHajT/lists`), differs on every run, so a list taken from one run cannot name the case in the next. The run's output goes in a title
only when the case fails (`"constant text" + ("" if ok else " (%s)" % detail)`, as in the titles of test_leg_scripts).

A temporary path of the run has a random component: a Python tempfile name, a mktemp name, a UUID (RUNNER_TEMP and many tools put one under _temp), or a directory under the Windows temp directory. A fixed path under /tmp with no random
component (`/tmp/linux-deps`) is not one: it is the same in every run. The check runs `test_ci.py --titles FILE`, which writes {module: [titles]} of every module, and reads the file; the
pure function `temporary_paths` is the judgement, and the cases below hold it to fake titles.

    python3 scripts/ci/test_titles_are_constant.py
"""
from __future__ import annotations

import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent

TEMPORARY_PATH = re.compile(
    r"\btmp[a-z0-9_]{8}\b"  # a Python tempfile name: tmp and 8 characters of [a-z0-9_], as a whole word (tmpgcirgjtx)
    r"|(?<![A-Za-z0-9])tmp\.[A-Za-z0-9]{10}(?![A-Za-z0-9])"  # a mktemp name: tmp. and 10 characters of [A-Za-z0-9] (tmp.xlM7VAHajT)
    r"|(?<![A-Za-z0-9])[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}(?![A-Za-z0-9])"  # a UUID (8-4-4-4-12 hex), as RUNNER_TEMP and many tools put under _temp, as a whole token
    r"|(?i:[\\/]Temp[\\/])"  # a Windows temp directory, with either slash, in any case (C:\Users\<user>\AppData\Local\Temp\run, \Temp\)
    r"|(?i:AppData[\\/]Local[\\/]Temp)"  # the Windows per-user temp directory, with either slash, in any case, even at the end of a path
)


def temporary_paths(titles: dict) -> list:
    """[(module, title)] of every title of `titles` ({module: [title, ...]}) that holds a temporary path of the run."""
    return [(module, title) for module, held in titles.items() for title in held if TEMPORARY_PATH.search(title)]


def cases() -> list:
    """[(title, ok)], the judgement on fake titles."""
    out = []
    found = temporary_paths({"m": ["status of /tmp/tmpgcirgjtx/status is read", "no path here", "tmpabc is short", "tmp_checkout_dir stays"]})
    out.append(("titles: a Python tempfile name (tmp and 8 characters) in a title is found, and a shorter or longer tmp word is not" + ("" if found == [("m", "status of /tmp/tmpgcirgjtx/status is read")] else ": %s" % found),
                found == [("m", "status of /tmp/tmpgcirgjtx/status is read")]))
    found = temporary_paths({"m": ["lists in /tmp/tmp.xlM7VAHajT/lists", "a name tmp.short is not one"]})
    out.append(("titles: a mktemp name (tmp. and 10 characters) in a title is found, and a shorter one is not" + ("" if found == [("m", "lists in /tmp/tmp.xlM7VAHajT/lists")] else ": %s" % found),
                found == [("m", "lists in /tmp/tmp.xlM7VAHajT/lists")]))
    found = temporary_paths({"m": ["in C:\\Users\\<user>\\AppData\\Local\\Temp\\run", "in C:/Users/<user>/appdata/local/temp", "in D:\\a\\_temp\\x", "under \\Temp\\ it", "under /TEMP/ it"]})
    want = ["in C:\\Users\\<user>\\AppData\\Local\\Temp\\run", "in C:/Users/<user>/appdata/local/temp", "under \\Temp\\ it", "under /TEMP/ it"]
    found = [title for _, title in found]
    out.append(("titles: a Windows temp directory in a title is found, with either slash and in any case, and a directory only named like it (_temp) is not" + ("" if found == want else ": %s" % found),
                found == want))
    found = temporary_paths({"m": ["it reads /tmp/linux-deps and nothing else", "an ordinary title (3 of 4)", "the exports in /tmp/exports/x"]})
    out.append(("titles: a fixed path under /tmp with no random component, and an ordinary title, are not found" + ("" if not found else ": %s" % found), not found))
    found = temporary_paths({"a": ["fine", "bad /tmp/tmpgcirgjtx/x"], "b": ["bad /tmp/tmp.xlM7VAHajT/y"]})
    out.append(("titles: the result names the module and the title of each one found, in the order of the modules" + ("" if len(found) == 2 else ": %s" % found),
                found == [("a", "bad /tmp/tmpgcirgjtx/x"), ("b", "bad /tmp/tmp.xlM7VAHajT/y")]))
    found = temporary_paths({})
    out.append(("titles: no module at all, and a module with no title, find nothing" + ("" if not found and not temporary_paths({"m": []}) else ": %s" % found),
                not found and not temporary_paths({"m": []})))
    found = temporary_paths({"m": ["in D:\\a\\_temp\\3f2b9c1e-8a4d-4f6e-9b1c-2d7e5a0f4c88\\x", "bare 3F2B9C1E-8A4D-4F6E-9B1C-2D7E5A0F4C88 here", "bare 3f2b9c1e-8a4d-4f6e-9b1c-2d7e5a0f4c88", "no uuid"]})
    want = ["in D:\\a\\_temp\\3f2b9c1e-8a4d-4f6e-9b1c-2d7e5a0f4c88\\x", "bare 3F2B9C1E-8A4D-4F6E-9B1C-2D7E5A0F4C88 here", "bare 3f2b9c1e-8a4d-4f6e-9b1c-2d7e5a0f4c88"]
    found = [title for _, title in found]
    out.append(("titles: a UUID (8-4-4-4-12 hex digits, in either case), alone or in a path, in a title is found" + ("" if found == want else ": %s" % found),
                found == want))
    found = temporary_paths({"m": ["sha 3b18e512dba79e4c8300dd08aeb37f8e728b8dad ok", "range 1234-5678 ok", "short 3f2b9c1e-8a4d-4f6e-9b1c-2d7e5a0f4c8 ok", "long 3f2b9c1e-8a4d-4f6e-9b1c-2d7e5a0f4c888 ok", "version 255.4-1ubuntu8.19 ok"]})
    out.append(("titles: a git sha, a number range, a UUID-shaped string with a group too short or too long, and a version are not found" + ("" if not found else ": %s" % found), not found))
    return out


def _the_case(start: str) -> None:
    found = [(name, ok) for name, ok in cases() if name.startswith(start)]
    assert len(found) == 1 and found[0][1], "the case %r: %r" % (start, found)


def test_the_detection_of_a_temporary_path_holds_on_fake_titles():
    """The detector the check below uses finds a tempfile name, a mktemp name and a Windows temp directory, and not a fixed path under /tmp."""
    for name, _ in cases():
        _the_case(name)


def test_no_case_title_of_any_module_holds_a_temporary_path_of_the_run():
    """Titles embedded the output of their run with random temporary paths in it (/tmp/tmpgcirgjtx/status, /tmp/tmp.xlM7VAHajT/lists), so a title differed on every run and a list taken from one run could not name the case in the next."""
    with tempfile.TemporaryDirectory() as tmp:
        target = Path(tmp) / "titles.json"
        subprocess.run([sys.executable, str(HERE / "test_ci.py"), "--titles", str(target)], cwd=str(HERE), capture_output=True, text=True)
        titles = json.loads(target.read_text(encoding="utf-8"))
    found = temporary_paths(titles)
    assert found == [], "%d title(s) hold a temporary path of the run: %s" % (len(found), "; ".join("%s: %s" % (m, t[:160]) for m, t in found[:10]) + (" ..." if len(found) > 10 else ""))


def main() -> int:
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
