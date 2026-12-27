"""series-02: every folder of the series states its relation to Mozilla.

    python tools/folders.py          the check alone (`engine.py check` runs it too)

Every SERIES folder without a BACKPORT.json has exactly one FOLDER.json, written by hand, in one of these shapes:

    {"relation": "product", "on": "always"}                   ours for good: Mozilla would not make the change
                                                              ("on": what switches it on, tools/switched_on.py)
    {"relation": "defect", "upstream": "not-filed"}           a defect of Mozilla's that nobody has reported
    {"relation": "defect", "upstream": "https://bugzilla.mozilla.org/show_bug.cgi?id=<N>"}
    ... and, for a defect only, "fixed_in": "FIREFOX_<N>_<M>[_<P>]_RELEASE", the release that ships Mozilla's fix.

"closed_callers" (tools/closed.py): in the folder that holds a CLOSED.json, the symbols of ours that only the closed files call.

No other key and no other value: the file never points outside the repository (no local path, no other URL). "backport" is not
a value: it is derived from BACKPORT.json, and a backport folder has no FOLDER.json. A `fixed_in` at or before UPSTREAM.json's
`mozilla_tag` is red (Mozilla ships the fix); `engine.py port --to <tag>` stops for the same reason before it merges (`fixed_in_stops`).
A FOLDER.json anywhere but directly in a SERIES folder is red.

port-08 (`main_problems`, `check` against origin/main): only what is NEW against main is judged. A defect folder that is new (or whose
relation changed to defect) carries "cost": "memory", "cpu" or "broken": only a real cost that Mozilla has not fixed yet is a defect folder, and
any other defect of Mozilla's waits for the port. A BACKPORT.json that is new carries "purpose": "feature" and a "reason": a backport is
allowed only when it brings code for a feature of ours. "legacy-defect" (a backport of a defect of Mozilla's that main already had) is
accepted only on a BACKPORT.json that is on main; it is never accepted on a new one. "broken-defect" (the backport of a defect that
Mozilla has already fixed, for a product that does not work without it) is accepted, on a new BACKPORT.json or one already on main, only for
a bug of BROKEN_DEFECTS (bug -> the release that contains Mozilla's fix, today {2096698: "FIREFOX_163_0_RELEASE"}): the file carries "bug"
(an integer of the list), "cost": "broken", a non-empty "reason" and "fixed_in" equal to the release of the list, and it is red when
UPSTREAM.json's mozilla_tag (unreadable: red too) is at that release or after it, because the port brings the fix and the folder leaves.
Any other bug is red. A purpose that is none of the three is red, and a purpose without a "reason" is red. A folder already on main is not
asked for a cost, or for a purpose it does not have.

Every problem is the text of a `fail()` (repo-04): `FAIL <where>: <what>. Fix: <fix>. Rule: docs/decisions/series-02-...md`, whole, never cut.
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from failure import fail  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
FILE = "FOLDER.json"
BACKPORT = "BACKPORT.json"
RULE_ID = "series-02-every-folder-states-its-relation-to-mozilla"
PORT08_ID = "port-08-a-mozilla-defect-waits-for-the-port"
RULE = "docs/decisions/%s.md" % RULE_ID      # the path, for the callers that print it themselves (engine.py port)
RELATIONS = ("product", "defect")
KEYS = {"relation", "upstream", "fixed_in", "cost", "on", "closed_callers"}      # "on": tools/switched_on.py
SYMBOL = re.compile(r"\w*Stealth\w*")
COSTS = ("memory", "cpu", "broken")      # port-08: the real cost of a defect that Mozilla has not fixed yet
PURPOSE = "feature"                       # port-08: what a new backport is for
LEGACY = "legacy-defect"                  # port-08: a backport of a Mozilla defect that main already carried; never a new one
BROKEN = "broken-defect"                  # port-08: a backport of a defect Mozilla has fixed, for a bug of BROKEN_DEFECTS only
PURPOSES = (PURPOSE, LEGACY, BROKEN)
BROKEN_DEFECTS = {2096698: "FIREFOX_163_0_RELEASE"}      # port-08: the granted exceptions, bug -> the release that contains Mozilla's fix
MAIN = "origin/main"
NOT_FILED = "not-filed"
BUGZILLA = re.compile(r"https://bugzilla\.mozilla\.org/show_bug\.cgi\?id=[1-9][0-9]*")
TAG = re.compile(r"FIREFOX_([0-9]+)_([0-9]+)(?:_([0-9]+))?_RELEASE")
SHAPES = ('{"relation": "product"}, {"relation": "defect", "upstream": "not-filed"} or {"relation": "defect", "upstream": '
          '"https://bugzilla.mozilla.org/show_bug.cgi?id=<N>"}, and for a defect only "fixed_in": "FIREFOX_<N>_<M>_RELEASE" and '
          '"cost": "memory", "cpu" or "broken"')


def failed(where: str, what: str, fix: str):
    """One problem of series-02 as a Failure (where, what, fix, rule: tools/failure.py), which prints as FAIL where: what. Fix: fix. Rule: path."""
    return fail(where, what, fix, RULE_ID)


def failed08(where: str, what: str, fix: str):
    """One problem of port-08 as a Failure."""
    return fail(where, what, fix, PORT08_ID)


def release_version(tag) -> tuple | None:
    """FIREFOX_159_0_RELEASE -> (159, 0, 0); FIREFOX_160_0_1_RELEASE -> (160, 0, 1); anything else None. Tags compare by version,
    never by name (FIREFOX_99_0_RELEASE is before FIREFOX_159_0_RELEASE)."""
    m = TAG.fullmatch(tag) if isinstance(tag, str) else None
    return tuple(int(p or 0) for p in m.groups()) if m else None


def series_folders(root) -> list:
    return (Path(root) / "SERIES").read_text(encoding="utf-8").split()


def mozilla_tag(root) -> str | None:
    try:
        return json.loads((Path(root) / "UPSTREAM.json").read_text(encoding="utf-8")).get("mozilla_tag")
    except (OSError, ValueError, AttributeError):
        return None


def is_backport(root, folder: str) -> bool:
    return (Path(root) / folder / BACKPORT).is_file()


def load(root, folder: str):
    """(data, None) for a FOLDER.json that is a JSON object, (None, sentence) otherwise; (None, None) when the file is not there."""
    path = Path(root) / folder / FILE
    if not path.is_file():
        return None, None
    where = "%s/%s" % (folder, FILE)
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return None, failed(where, "it is not JSON (%s)" % exc, "write one of: " + SHAPES)
    if not isinstance(data, dict):
        return None, failed(where, "it is not a JSON object", "write one of: " + SHAPES)
    return data, None


def caller_shape_problems(where: str, names) -> list:
    """closed_callers (tools/closed.py): the symbols of ours that only the closed files call."""
    if isinstance(names, list) and names and all(isinstance(n, str) and SYMBOL.fullmatch(n) for n in names) and len(set(names)) == len(names):
        return []
    return [failed(where, "closed_callers is not a list of different names of symbols of ours",
                   "write the *Stealth* names the closed files call, each once, or delete the key")]


def shape_problems(folder: str, data: dict, tag: str | None) -> list:
    """What is wrong with the content of one FOLDER.json (a dict); `tag` is UPSTREAM.json's mozilla_tag."""
    where = "%s/%s" % (folder, FILE)
    found = []
    extra = sorted(set(data) - KEYS)
    if extra:
        found.append(failed(where, "the key(s) %s are not allowed (only relation, on, upstream, fixed_in, cost, closed_callers)" % ", ".join(map(repr, extra)),
                         "delete them: " + SHAPES))
    if "closed_callers" in data:
        found += caller_shape_problems(where, data["closed_callers"])
    relation = data.get("relation")
    if relation == "backport":
        found.append(failed(where, 'relation "backport" is written by hand',
                         "backport is derived from BACKPORT.json: a backport folder has a BACKPORT.json and no %s; a folder "
                         "that is not one is a product or a defect" % FILE))
        return found
    if relation not in RELATIONS:
        found.append(failed(where, "relation %r is not product or defect" % (relation,), "write one of: " + SHAPES))
        return found
    if relation == "product":
        for key in ("upstream", "fixed_in", "cost"):
            if key in data:
                found.append(failed(where, 'a product has no "%s"' % key,
                                 'delete "%s": only a defect names what Mozilla did about it (or make the relation defect)' % key))
        return found
    if "cost" in data and data["cost"] not in COSTS:
        found.append(failed08(where, "cost %r is not one of %s" % (data["cost"], ", ".join(COSTS)),
                              'write "cost" as "memory", "cpu" or "broken": only a real cost that Mozilla has not fixed yet makes a defect folder'))
    if "upstream" not in data:
        found.append(failed(where, 'a defect has no "upstream"',
                         'add "upstream": "not-filed", or the bug Mozilla has: "https://bugzilla.mozilla.org/show_bug.cgi?id=<N>"'))
    else:
        up = data["upstream"]
        if not (isinstance(up, str) and (up == NOT_FILED or BUGZILLA.fullmatch(up))):
            found.append(failed(where, "upstream %r is neither not-filed nor a Mozilla bug URL" % (up,),
                             'write "not-filed" or exactly https://bugzilla.mozilla.org/show_bug.cgi?id=<N>: the file never '
                             "points outside the repository (no local path, no other URL, no text)"))
    if "fixed_in" in data:
        fixed = data["fixed_in"]
        version = release_version(fixed)
        if version is None:
            found.append(failed(where, 'fixed_in %r is not a release tag' % (fixed,),
                             'write the tag that ships the fix, digits only: "FIREFOX_<N>_<M>_RELEASE" or "FIREFOX_<N>_<M>_<P>_RELEASE"'))
        elif fixed_in_stop(version, tag):
            found.append(failed(where, "fixed_in %s is at or before the series' tag %s: Mozilla ships the fix" % (fixed, tag),
                             "drop the folder (its change in the source branch, then export) or rebase it onto Mozilla's fix; "
                             "then delete or move fixed_in"))
    return found


def fixed_in_stop(version: tuple, tag) -> bool:
    """Is a fixed_in (as a version) at or before the release `tag`? An unreadable tag stops nothing: UPSTREAM.json is judged elsewhere."""
    current = release_version(tag)
    return current is not None and version <= current


def fixed_in_stops(root, new_tag: str) -> list:
    """[(folder, fixed_in)] of the folders whose FOLDER.json says Mozilla ships the fix at `new_tag` or before: a port to `new_tag` has to
    look at each (`engine.py port` stops on a non-empty list, before it merges). A file that is not readable is `problems`'."""
    found = []
    for folder in series_folders(root):
        data, _ = load(root, folder)
        version = release_version((data or {}).get("fixed_in"))
        if version is not None and data.get("relation") == "defect" and fixed_in_stop(version, new_tag):
            found.append((folder, data["fixed_in"]))
    return found


def stray_files(root, listed: set) -> list:
    """Every FOLDER.json of the repository that is not directly in a SERIES folder (the files under a folder's src/ are Mozilla-tree
    files of ours, not a record of the folder, and are not looked at)."""
    root = Path(root)
    strays = []
    for here, dirs, files in os.walk(root):
        rel = Path(here).relative_to(root).as_posix()
        dirs[:] = sorted(d for d in dirs if d != ".git" and not (d == "src" and rel in listed))
        if FILE in files and rel not in listed:
            strays.append("." if rel == "." else rel)
    return sorted(strays)


def problems(root=ROOT) -> list:
    """Every rule of series-02 that is broken now, as sentences (where / what / fix / rule)."""
    root = Path(root)
    if not (root / "SERIES").is_file():
        return []
    listed = series_folders(root)
    tag = mozilla_tag(root)
    found = []
    if release_version(tag) is None:
        found.append(failed("UPSTREAM.json", "mozilla_tag %r is not a release tag, so no fixed_in can be judged" % (tag,),
                         "set mozilla_tag to the stable release the series is on (FIREFOX_<N>_<M>_RELEASE)"))
    for folder in listed:
        data, bad = load(root, folder)
        where = "%s/%s" % (folder, FILE)
        if bad:
            found.append(bad)
        elif is_backport(root, folder):
            if data is not None:
                found.append(failed(where, "this folder has a %s: it is a backport, and its relation is derived from that file" % BACKPORT,
                                 "delete %s" % FILE))
        elif data is None:
            found.append(failed(where, "the folder does not state its relation to Mozilla",
                             "write it by hand, once: " + SHAPES))
        else:
            found += shape_problems(folder, data, tag)
    for stray in stray_files(root, set(listed)):
        found.append(failed("%s/%s" % (stray, FILE) if stray != "." else FILE,
                         "a %s outside a folder of SERIES" % FILE,
                         "delete it: the relation is stated by the folder that makes the change, directly in it"))
    return found


def main_tree(root, ref: str = MAIN):
    """(the set of file paths `ref` has, None), or (None, the sentence) when `ref` does not resolve: port-08 never judges without main."""
    done = subprocess.run(["git", "-C", str(root), "ls-tree", "-r", "--name-only", "-z", ref], capture_output=True)
    if done.returncode != 0:
        return None, failed08(ref + " in this repository", "it does not resolve, so what is new against main cannot be told",
                              "fetch it: git fetch --no-tags --depth=1 origin +refs/heads/main:refs/remotes/origin/main")
    return {p.decode("utf-8", "replace") for p in done.stdout.split(b"\0") if p}, None


def main_relation(root, path: str, ref: str = MAIN):
    """The `relation` of the FOLDER.json at `path` as `ref` has it (None if it is not a JSON object with one)."""
    done = subprocess.run(["git", "-C", str(root), "show", "%s:%s" % (ref, path)], capture_output=True)
    try:
        data = json.loads(done.stdout.decode("utf-8")) if done.returncode == 0 else None
    except ValueError:
        return None
    return data.get("relation") if isinstance(data, dict) else None


def backport_purpose_problems(root, path: str, is_new: bool, ref: str = MAIN) -> list:
    """port-08 for one BACKPORT.json. Any one that has a purpose: it is `feature`, `legacy-defect` or `broken-defect`, with a non-empty reason
    (`broken-defect`: broken_defect_problems, new or not). One that is new against `ref`: its purpose is `feature` or `broken-defect` ("legacy-defect"
    is accepted only on a file main already has). One main has without a purpose is not asked."""
    try:
        data = json.loads((Path(root) / path).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []        # a record that is not JSON is judged by the backport check; it has no purpose here
    data = data if isinstance(data, dict) else {}
    purpose, reason = data.get("purpose"), data.get("reason")
    named = 'add "purpose": "feature" and a non-empty "reason" naming the feature of ours that needs the code; if no feature needs it, take the backport folder out of the series'
    if "purpose" not in data:
        if not is_new:
            return []
        return [failed08(path, "it is new against %s and does not say what feature of ours the backport is for: a backport is allowed only when it brings "
                         "code for a feature of ours, and a defect of Mozilla's waits for the port" % ref, named)]
    if purpose not in PURPOSES:
        return [failed08(path, "purpose %r is neither %s nor %s nor %s" % (purpose, PURPOSE, LEGACY, BROKEN),
                         'write "purpose": "feature" (code a feature of ours needs); "legacy-defect" is only for a backport main already carried; '
                         '"broken-defect" is only for a bug of BROKEN_DEFECTS')]
    if purpose == BROKEN:
        return broken_defect_problems(root, path, data)
    if is_new and purpose == LEGACY:
        return [failed08(path, "it is new against %s and its purpose is %s: that purpose is accepted only on a BACKPORT.json already on main, because a defect "
                         "of Mozilla's waits for the port and gets no new backport" % (ref, LEGACY), named)]
    if not (isinstance(reason, str) and reason.strip()):
        return [failed08(path, "its purpose %s has no reason: a backport says what feature of ours needs it (or, for %s, the Mozilla defect it fixes)"
                         % (purpose, LEGACY), 'add a non-empty "reason" in one sentence')]
    return []


def broken_defect_problems(root, path: str, data: dict) -> list:
    """port-08 for a BACKPORT.json whose purpose is broken-defect, new or on main: its bug is in BROKEN_DEFECTS, it says cost broken, a reason and
    the fixed_in of the list, and the series' mozilla_tag is before that release."""
    bug = data.get("bug")
    granted = ", ".join(str(b) for b in BROKEN_DEFECTS)
    if isinstance(bug, bool) or not isinstance(bug, int) or bug not in BROKEN_DEFECTS:
        return [failed08(path, "bug %r is not in the list of granted exceptions (%s): a backport of a defect that Mozilla has fixed is refused "
                         "for any other bug, however broken the product is" % (bug, granted),
                         'take the backport folder out of the series and let the port to the release with Mozilla\'s fix bring it; only the '
                         'owner of the rule adds a bug to BROKEN_DEFECTS in tools/folders.py')]
    fixed = BROKEN_DEFECTS[bug]
    found = []
    if data.get("cost") != "broken":
        found.append(failed08(path, 'cost %r is not "broken": only a product that does not work without the fix is granted' % (data.get("cost"),),
                              'write "cost": "broken"'))
    reason = data.get("reason")
    if not (isinstance(reason, str) and reason.strip()):
        found.append(failed08(path, "its purpose %s has no reason: it says what stops working for the user" % BROKEN,
                              'add a non-empty "reason" in one sentence'))
    if data.get("fixed_in") != fixed:
        found.append(failed08(path, "fixed_in %r is not %s, the release that contains Mozilla's fix of bug %d" % (data.get("fixed_in"), fixed, bug),
                              'write "fixed_in": "%s"' % fixed))
    tag = mozilla_tag(root)
    current, leaves = release_version(tag), release_version(fixed)
    if current is None:
        found.append(failed08(path, "UPSTREAM.json's mozilla_tag %r is not a release tag, so it cannot be told whether %s still needs bug %d" % (tag, fixed, bug),
                              "set mozilla_tag to the stable release the series is on (FIREFOX_<N>_<M>_RELEASE)"))
    elif current >= leaves:
        found.append(failed08(path, "the series' tag %s is at or after %s, which contains Mozilla's fix of bug %d: the port brings it" % (tag, fixed, bug),
                              "take the backport folder out of the series (restore its files to the tag's, delete it from SERIES), then export"))
    return found


def main_problems(root=ROOT, ref: str = MAIN) -> list:
    """port-08, against `ref` (origin/main): what is NEW against main. A BACKPORT.json whose path is not on main needs
    "purpose": "feature" and a non-empty "reason" (see backport_purpose_problems). A FOLDER.json that is new, or whose relation changed to defect, with relation defect
    needs a "cost" (its value is judged by `shape_problems`). A folder already on main is not looked at."""
    root = Path(root)
    if not (root / "SERIES").is_file():
        return []
    on_main, bad = main_tree(root, ref)
    if bad:
        return [bad]
    found = []
    for folder in series_folders(root):
        path = "%s/%s" % (folder, BACKPORT)
        if (root / path).is_file():
            found += backport_purpose_problems(root, path, path not in on_main, ref)
        path = "%s/%s" % (folder, FILE)
        data, _ = load(root, folder)
        if data is None or data.get("relation") != "defect" or "cost" in data:
            continue
        if path not in on_main or main_relation(root, path, ref) != "defect":
            found.append(failed08(path, "it is a defect folder %s against %s and has no cost: only a real cost that Mozilla has not fixed yet "
                                  "(memory, cpu or broken) makes a defect folder, and any other defect of Mozilla's waits for the port"
                                  % ("new" if path not in on_main else "changed to defect", ref),
                                  'add "cost": "memory", "cpu" or "broken" for the cost it has now; if it has none, take the folder out of the '
                                  "series, or make it a product if the change is ours for good"))
    return found


def main(argv=None) -> int:
    found = problems(Path(argv[0]) if argv else ROOT)
    for p in found:
        print(p)
    if not found:
        print("ok: every folder states its relation to Mozilla")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
