"""The default preferences that differ between the Windows build and the Linux build, each with the reason it is allowed to.

    python tools/prefs_os.py --windows <dump.json> --linux <dump.json> [--declared tools/prefs-os.json]

The dumps are those of `xpcshell_run.py prefs` (the `default` branch of the packaged binary). Red when a name differs and no group
of tools/prefs-os.json names it, when a named preference no longer differs, and when the file is not well formed. Names only: a
value may move with a Firefox release, a new difference or a gone one may not pass unread.
"""
import argparse
import json
import sys
from pathlib import Path

DECLARED = Path(__file__).resolve().parent / "prefs-os.json"
#: A dump below this is a failed dump, not a build with few preferences.
MINIMUM_PREFS = 1000


def declared_problems(groups) -> list:
    """What is wrong with the file itself: a list of {why, names}, each name in one group, sorted."""
    if not isinstance(groups, list) or not groups:
        return ["the file is not a list of groups"]
    out, seen = [], set()
    for at, group in enumerate(groups):
        why = group.get("why") if isinstance(group, dict) else None
        names = group.get("names") if isinstance(group, dict) else None
        if not isinstance(why, str) or not why.strip():
            out.append("group %d has no why" % at)
        if not isinstance(names, list) or not names or not all(isinstance(n, str) and n for n in names):
            out.append("group %d has no names" % at)
            continue
        if names != sorted(names):
            out.append("group %d: the names are not sorted" % at)
        for name in names:
            if name in seen:
                out.append("%s is named twice" % name)
            seen.add(name)
    return out


def differing(windows: dict, linux: dict) -> set:
    """The names whose default differs: another value or type, or a preference only one build has."""
    return {n for n in set(windows) | set(linux) if windows.get(n) != linux.get(n)}


def problems(windows: dict, linux: dict, groups) -> list:
    bad = declared_problems(groups)
    if bad:
        return bad
    for system, prefs in (("windows", windows), ("linux", linux)):
        if len(prefs) < MINIMUM_PREFS:
            return ["the %s dump holds %d preferences, fewer than %d: it is not a whole dump" % (system, len(prefs), MINIMUM_PREFS)]
    named = {n for group in groups for n in group["names"]}
    differ = differing(windows, linux)
    out = ["%s differs between Windows and Linux and has no row: say why in tools/prefs-os.json, or make the two builds agree"
           % n for n in sorted(differ - named)]
    out += ["%s has a row and no longer differs: remove it from tools/prefs-os.json" % n for n in sorted(named - differ)]
    return out


def _default(path: str) -> dict:
    return json.loads(Path(path).read_text(encoding="utf-8"))["default"]


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--windows", required=True)
    parser.add_argument("--linux", required=True)
    parser.add_argument("--declared", default=str(DECLARED))
    args = parser.parse_args(argv)
    windows, linux = _default(args.windows), _default(args.linux)
    found = problems(windows, linux, json.loads(Path(args.declared).read_text(encoding="utf-8")))
    for line in found:
        print(line)
    print("prefs-os: %d names differ, %d problems" % (len(differing(windows, linux)), len(found)))
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
