"""The mirror ledger: the regions of Mozilla's code that a file of ours copies on purpose, pinned at the tag.

    python tools/mirrors.py --source <repo> [--head <ref>] [--tag <tag>]    each mirrored region against the tag and the head
    python tools/mirrors.py --source <repo> [--tag <tag>] --accept          rewrite sha and lines_at_tag of every row from the tag

Some of our logic is a copy of Mozilla's: the glue of nsWindow::DealWithPopups that Windows runs and our file runs on Linux, so a menu closes the
same way on both. A copy has no hook, so nothing tells a port that Mozilla changed the original. tools/mirror-ledger.json (by hand) holds one row
per region: our file (`file`, or `files` when two files hold the copy) and its marker STEALTH-MIRROR(<id>), the Mozilla file, the function (its definition
text), the `from` anchor (the first line of the region; null: the line of the definition) and the `to` anchor (the region stops before the line where it
starts; null: through the closing brace of the function), `lines_at_tag` and `sha`. Two optional fields move the end: `through` (the definition text of a
later function: the region goes through its closing brace, for a copy of two neighbouring functions) and `to_close` (true: the region stops on the line
before the closing brace of the block that the `from` line opens, `to` null).

THE DATA ROW: a copy of a data file of Mozilla's (the prefs of all.js), which has no function. `mozilla` is {file, data, linux, prefs}: `data` is
a list of regions {from, to}, each delimited by two anchors of text (comments are part of the text; never a line number) that stand once in the
file, the region going from the line of `from` to the line before the line of `to`; `prefs` lists the name prefixes of the prefs that are copied;
`linux` is the region of the platform whose extra names our copy sets to "" (no family, as on a system where the pref does not exist). `ours` also
has `regenerate`, the command that writes the copy. `sha` is of the text of the `data` regions at the tag and `lines_at_tag` is "N-M,N-M". The copy
is also compared pref by pref with the tag: the value of a name is the last one the `data` regions give it, and a name that only the `linux` region
sets is "". Every name that differs, is missing or is new is named.

A marker with no row is pinned by nothing, so `engine.py check` reads every STEALTH-MIRROR(<id>) of the series (the files under src/ and the lines the
hooks.patch files add) and is red on an id that the ledger does not have (`unledgered`).

THE REGION. The function is found by its definition text at the start of a line followed by its parameters and `{`, and its body by brace matching
(comments, strings and preprocessor lines do not count). `from` must match once in the body and `to` once; an anchor is text read with comments
blanked, whitespace between words is free. The region is the whole lines from the line of `from` to the line before the line of `to`, blank lines at
its end dropped. `sha` is the first 12 hex digits of the sha256 of the region with comments blanked and whitespace collapsed: a change of the logic
changes it, a reflow or a comment does not.

THE VERDICTS (each a FAIL with where, what, fix and rule):
  the sha differs                  Mozilla changed the logic we copy: reread, update our copy, then --accept
  the function or an anchor gone   the region cannot be found at the tag; choose the new anchors by hand
  our marker missing               our file in the head has no STEALTH-MIRROR(<id>)
  line numbers in the comment      the comment of our marker cites line numbers: the ledger holds them (lines_at_tag); name the function and the version

--accept rewrites sha and lines_at_tag from the tag. It does not say the copy is right: the diff of the ledger is the review.
"""
from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import os
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import prebuild  # noqa: E402
from births import blank_comments  # noqa: E402
from failure import fail  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
LEDGER_FILE = "tools/mirror-ledger.json"
RULE = "mirror-01-copied-mozilla-glue"
MARKER = "STEALTH-MIRROR(%s)"
JS = {"js", "mjs", "jsm", "jsx"}
USED = re.compile(r"STEALTH-MIRROR\(([a-z][a-z0-9-]*)\)")
ID = re.compile(r"[a-z][a-z0-9]*(?:-[a-z0-9]+)*")
SHA = re.compile(r"[0-9a-f]{12}")
RANGE = re.compile(r"\d+-\d+(?:,\d+-\d+)*")
#: One pref of a data file; the value is its source text.
PREF = re.compile(r'^\s*pref\(\s*"([^"]+)"\s*,\s*(.*?)\s*\)\s*;\s*(?://.*)?$', re.M)
# A citation of line numbers: `file.cpp:12`, `line 12`, `lines 12`, or a range `12-40` (a date 2026-08-09 is not one).
CITED = re.compile(r"\.[A-Za-z]{1,4}:\d+|\blines? \d+|(?<![\d-])\d{1,6}-\d{1,6}(?![\d-])")
COMMENT_LINE = re.compile(r"^\s*(?://|/\*|\*|#)")
#: What stands between the parameter list of a definition and its body: qualifiers, then for a constructor the list `: mA(x), mB(y)`
#: (one `:`, never `::`; it ends with `)`).
AFTER_PARAMS = re.compile(r"\s*(?:const\b\s*|noexcept\b\s*|override\b\s*|final\b\s*)*(?::(?!:)[^;{}]*\)\s*)?\{")


class NotFound:
    """What find_region returns when the region cannot be found at the tag: `what` says which part is gone, ambiguous or broken."""

    def __init__(self, what: str):
        self.what = what


def gone(what: str) -> NotFound:
    return NotFound(what)


def flex(text: str) -> str:
    """The regular expression of an anchor text: its words in order, any whitespace between them."""
    return r"\s+".join(re.escape(w) for w in text.split())


def collapse(text: str) -> str:
    return re.sub(r"\s+", " ", text).strip()


def sha_of(region: str) -> str:
    return hashlib.sha256(collapse(region).encode("utf-8")).hexdigest()[:12]


def _close_of(code: str, open_idx: int, open_ch: str, close_ch: str):
    depth = 0
    for i in range(open_idx, len(code)):
        c = code[i]
        if c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return None


def _balanced(text: str) -> bool:
    """True when no `)` of `text` closes a parenthesis opened before it: `: bar(b)) {` ends a condition, it is no initializer list."""
    depth = 0
    for c in text:
        depth += {"(": 1, ")": -1}.get(c, 0)
        if depth < 0:
            return False
    return depth == 0


def _body_of(clean: str, code: str, func: str, start: int):
    """-> (offset of the definition, (first offset of the body, offset of its closing brace) or None when unbalanced); None when `func` has no
    definition at or after `start`."""
    for m in re.compile(r"^[ \t]*" + flex(func), re.M).finditer(clean, start):
        close_paren = _close_of(code, m.end() - 1, "(", ")")
        after = AFTER_PARAMS.match(code, close_paren + 1) if close_paren is not None else None
        if after and _balanced(after.group()):
            end = _close_of(code, after.end() - 1, "{", "}")
            return m.start(), None if end is None else (after.end(), end)
    return None


def _body_end(clean: str, code: str, func: str, start: int):
    found = _body_of(clean, code, func, start)
    return found[1][1] if found and found[1] else None


def unledgered(root: Path, folders: list, rows: list | None = None) -> list:
    """The FAILs for every STEALTH-MIRROR(<id>) of the series (src/ files and the lines a hooks.patch adds) whose id has no row in the ledger."""
    if rows is None:        # a series with no ledger file has no row: red only where a marker asks for one
        rows = load_ledger(root, strict=False) if (Path(root) / LEDGER_FILE).is_file() else []
    ids = {r["id"] for r in rows}
    out = []
    for folder in folders:
        texts = []
        patch = Path(root) / folder / "hooks.patch"
        if patch.is_file():
            added = [(n, line[1:]) for n, line in enumerate(patch.read_bytes().decode("utf-8", "replace").split("\n"), 1)
                     if line.startswith("+") and not line.startswith("+++")]
            texts.append(("%s/hooks.patch" % folder, added))
        src = Path(root) / folder / "src"
        for p in sorted(src.rglob("*")) if src.is_dir() else []:
            if p.is_file() and "__pycache__" not in p.parts:
                lines = p.read_bytes().decode("utf-8", "replace").split("\n")
                texts.append((p.relative_to(root).as_posix(), list(enumerate(lines, 1))))
        for name, lines in texts:
            for n, line in lines:
                for found in USED.findall(line):
                    if found not in ids:
                        out.append(fail("%s:%d" % (name, n), "it marks a copy of Mozilla's code with STEALTH-MIRROR(%s), and %s has no row %s: nothing tells a port that the original changed" % (found, LEDGER_FILE, found),
                                        "add the row {id: %s, folder, ours, mozilla} to %s and run `python tools/mirrors.py --accept`, or take the marker out if it is not a copy" % (found, LEDGER_FILE), RULE))
    return out


def find_region(path: str, text: str, moz: dict):
    """-> (first line, last line, region text) of a mozilla row in `text`; a NotFound when the function or an anchor is gone or not unique."""
    js = path.rsplit(".", 1)[-1].lower() in JS
    clean = blank_comments(text, js=js)
    code = prebuild.blank_for(path, text)       # the same offsets, strings and preprocessor lines blanked too
    func = moz["function"]
    found_body = _body_of(clean, code, func, 0)
    if found_body is None:
        return gone("the definition `%s` is not in the file" % func)
    head_at, body = found_body
    if body is None:
        return gone("the braces of `%s` do not balance" % func)
    lo, hi = body
    end_of_region = hi
    if moz.get("through"):
        later = _body_end(clean, code, moz["through"], hi)
        if later is None:
            return gone("the `through` definition `%s` is not in the file after `%s`" % (moz["through"], func))
        end_of_region = later
    starts = prebuild.line_starts(text)

    def line_of(offset: int) -> int:
        return bisect.bisect_right(starts, offset)

    if moz["from"]:
        found = list(re.compile(flex(moz["from"])).finditer(clean, lo, hi))
        if not found:
            return gone("the `from` anchor `%s` is not in `%s`" % (moz["from"], func))
        if len(found) > 1:
            return gone("the `from` anchor `%s` is %d times in `%s`; it must be once" % (moz["from"], len(found), func))
        begin = found[0].start()
    else:
        begin = head_at                           # no `from`: the region starts at the definition of the function
    first = line_of(begin)
    if moz.get("to"):
        stops = list(re.compile(flex(moz["to"])).finditer(clean, lo, hi))
        if not stops:
            return gone("the `to` anchor `%s` is not in `%s`" % (moz["to"], func))
        if len(stops) > 1:
            return gone("the `to` anchor `%s` is %d times in `%s`; it must be once" % (moz["to"], len(stops), func))
        if stops[0].start() <= begin:
            return gone("the `to` anchor `%s` comes before the `from` anchor `%s`" % (moz["to"], moz["from"]))
        last = line_of(stops[0].start()) - 1      # the region stops before the line of `to`
    elif moz.get("to_close"):
        opening = clean.find("{", begin, hi)
        closing = _close_of(code, opening, "{", "}") if opening >= 0 else None
        if closing is None:
            return gone("the `from` anchor `%s` opens no block" % moz["from"])
        last = line_of(closing) - 1               # the block of `from`, without its closing brace
    else:
        last = line_of(end_of_region)             # no `to`: through the closing brace of the function (or of `through`)
    lines = clean.split("\n")
    while last >= first and not lines[last - 1].strip():
        last -= 1
    if last < first:
        return gone("the region from `%s` to `%s` is empty" % (moz["from"] or "the definition", moz.get("to") or "the end of the function"))
    return first, last, "\n".join(lines[first - 1:last])


def find_data(text: str, moz: dict):
    """-> ([(first line, last line, region text) of each `data` region], text of the `linux` region); a NotFound when an anchor is gone or not unique."""
    starts, lines = prebuild.line_starts(text), text.split("\n")

    def line_of(anchor: str):
        found = list(re.compile(flex(anchor)).finditer(text))
        if len(found) != 1:
            return gone("the anchor `%s` is %s; it must be once" % (anchor, "%d times in the file" % len(found) if found else "not in the file"))
        return bisect.bisect_right(starts, found[0].start())

    out = []
    for region in moz["data"] + [moz["linux"]]:
        first, stop = line_of(region["from"]), line_of(region["to"])
        for found in (first, stop):
            if isinstance(found, NotFound):
                return found
        last = stop - 1
        while last >= first and not lines[last - 1].strip():
            last -= 1
        if last < first:
            return gone("the region from `%s` to `%s` is empty" % (region["from"], region["to"]))
        out.append((first, last, "\n".join(lines[first - 1:last])))
    return out[:-1], out[-1][2]


def prefs_of(text: str, prefixes: list) -> dict:
    """name -> value of the prefs of `text` whose name starts with one of `prefixes`, the last line winning."""
    return {name: value for name, value in PREF.findall(text) if name.startswith(tuple(prefixes))}


def pref_diff(mine: str, regions: list, linux: str, prefixes: list) -> list:
    """What our copy says otherwise than the tag: one text per kind (different, missing, new), with the names."""
    want = prefs_of("\n".join(r[2] for r in regions), prefixes)
    for name in prefs_of(linux, prefixes):
        want.setdefault(name, '""')
    have = prefs_of(mine, prefixes)
    kinds = (("different", ["%s is %s, the tag has %s" % (n, have[n], want[n]) for n in want if n in have and have[n] != want[n]]),
             ("missing", [n for n in want if n not in have]),
             ("new", [n for n in have if n not in want]))
    return ["%s: %s" % (kind, "; ".join(sorted(names))) for kind, names in kinds if names]


def check_data(tag, head, r: dict, tag_name: str) -> list:
    """The FAILs of one data row."""
    moz, ours = r["mozilla"], r["ours"]
    where_ours, again = ", ".join(ours_files(ours)), "regenerate our copy with `%s`, export, then run `python tools/mirrors.py --accept`" % ours["regenerate"]
    row = "%s (row %s of %s)" % (moz["file"], r["id"], LEDGER_FILE)
    source = tag.read(moz["file"])
    if source is None:
        return [fail(row, "the file is not in %s" % tag_name, "find where Mozilla moved the data, fix `mozilla.file` of the row, %s" % again, RULE)]
    found = find_data(source, moz)
    if isinstance(found, NotFound):
        return [fail(row, "%s, so the region our copy in %s mirrors cannot be found in %s" % (found.what, where_ours, tag_name),
                     "read the file at the tag (git show %s:%s), choose anchors of the region that stand once in it, %s" % (tag_name, moz["file"], again), RULE)]
    regions, linux = found
    out = []
    now = sha_of("\n".join(region[2] for region in regions))
    if now != r["sha"]:
        out.append(fail(row, "the data we copy changed at %s (sha %s in the ledger, %s now)" % (tag_name, r["sha"], now),
                        "read the regions at the tag, %s" % again, RULE))
    for path in ours_files(ours):
        mine = head.read(path)
        if mine is None or ours["marker"] not in mine:
            out.append(fail(path, "%s is missing from our file in the head (%s)" % (ours["marker"], "no such file" if mine is None else "the marker is not in it"),
                            "write the marker in a comment of the copy, or take the row out of %s if the copy is gone" % LEDGER_FILE, RULE))
            continue
        cited = cited_lines(mine, ours["marker"])
        if cited:
            out.append(fail(path, "the comment of %s cites line numbers (%s): they drift at every port" % (ours["marker"], ", ".join(cited)),
                            "take the numbers out of the comment; lines_at_tag of the row in %s holds them" % LEDGER_FILE, RULE))
        for what in pref_diff(mine, regions, linux, moz["prefs"]):
            out.append(fail(path, "our copy and %s at %s: %s" % (moz["file"], tag_name, what), again, RULE))
    return out


def cited_lines(text: str, marker: str) -> list:
    """The line citations in the comments of the marker: each comment from the marker's line through the comment lines that follow it."""
    found, at = [], text.find(marker)
    while at >= 0:
        lines = text[at + len(marker):].split("\n")
        seen = [lines[0]]
        for line in lines[1:]:
            if not COMMENT_LINE.match(line):
                break
            seen.append(line)
        found += [m.group(0) for line in seen for m in CITED.finditer(line)]
        at = text.find(marker, at + len(marker))
    return found


def load_ledger(series: Path | None = None, strict: bool = True) -> list:
    """The rows of tools/mirror-ledger.json of the series. `strict` (every use but --accept) also wants sha and lines_at_tag in their shape."""
    root = Path(series) if series else ROOT
    p = root / LEDGER_FILE
    try:
        rows = json.loads(p.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise SystemExit(str(fail(LEDGER_FILE, "cannot read the mirror ledger (%s)" % e,
                                  "keep the file as a JSON list of rows {id, folder, ours, mozilla, lines_at_tag, sha}; see the docstring of tools/mirrors.py", RULE)))
    problems = row_problems(rows, root, strict)
    if problems:
        raise SystemExit(str(fail(LEDGER_FILE, "; ".join(problems), "write each row with the fields of the docstring of tools/mirrors.py", RULE)))
    return rows


def ours_files(ours: dict) -> list:
    """The files of ours that hold the copy: `files` (a list), or `file`."""
    return list(ours["files"]) if ours.get("files") else [ours["file"]]


def row_problems(rows, root: Path, strict: bool = True) -> list:
    if not isinstance(rows, list):
        return ["the file is not a list of rows"]
    out, seen = [], set()
    for r in rows:
        name = r.get("id", "?") if isinstance(r, dict) else "?"
        if not isinstance(r, dict) or not ID.fullmatch(str(r.get("id", ""))):
            out.append("row %r has no kebab-case id" % (name,))
            continue
        if r["id"] in seen:
            out.append("id %s is twice" % r["id"])
        seen.add(r["id"])
        ours, moz = r.get("ours"), r.get("mozilla")
        if not isinstance(ours, dict) or not (ours.get("file") or ours.get("files")) or ours.get("marker") != MARKER % r["id"]:
            out.append("row %s: ours needs a file (or files, when two files hold the copy) and the marker %s" % (r["id"], MARKER % r["id"]))
        if isinstance(moz, dict) and "data" in moz:
            regions = (moz["data"] if isinstance(moz["data"], list) else []) + [moz.get("linux")]
            if (not moz.get("file") or len(regions) < 2 or not all(isinstance(g, dict) and g.get("from") and g.get("to") for g in regions)
                    or not moz.get("prefs") or not (isinstance(ours, dict) and ours.get("regenerate"))):
                out.append("row %s: a data row needs mozilla.file, data (regions {from, to}), linux {from, to}, prefs, and ours.regenerate" % r["id"])
        elif not isinstance(moz, dict) or not all(moz.get(k) for k in ("file", "function")) or "from" not in moz or "to" not in moz:
            out.append("row %s: mozilla needs file, function, from and to (null: the definition of the function, and its closing brace)" % r["id"])
        if not isinstance(r.get("folder"), str) or not (root / r["folder"]).is_dir():
            out.append("row %s: folder %r is not a folder of the series" % (r["id"], r.get("folder")))
        if strict and (not SHA.fullmatch(str(r.get("sha", ""))) or not RANGE.fullmatch(str(r.get("lines_at_tag", "")))):
            out.append("row %s: sha is 12 hex digits and lines_at_tag is N-M; --accept writes both" % r["id"])
    return out


def check(tag, head, rows: list, tag_name: str = "the tag") -> list:
    """The FAILs (Failure texts) of the rows against a tag tree and a head tree."""
    out = []
    for r in rows:
        moz, ours = r["mozilla"], r["ours"]
        if "data" in moz:
            out += check_data(tag, head, r, tag_name)
            continue
        where_ours = ", ".join(ours_files(ours))
        source = tag.read(moz["file"])
        if source is None:
            out.append(fail("%s (row %s of %s)" % (moz["file"], r["id"], LEDGER_FILE), "the file is not in %s" % tag_name,
                            "find where Mozilla moved the function `%s`, fix `mozilla.file` of the row, then run `python tools/mirrors.py --accept`" % moz["function"], RULE))
            continue
        found = find_region(moz["file"], source, moz)
        if isinstance(found, NotFound):
            e = found
            out.append(fail("%s (row %s of %s)" % (moz["file"], r["id"], LEDGER_FILE), "%s, so the region our copy in %s mirrors cannot be found in %s" % (e.what, where_ours, tag_name),
                            "read the function at the tag (git show %s:%s), find the lines our copy mirrors, set `from` and `to` of the row to anchors of them that are unique in the function, "
                            "update our copy, then run `python tools/mirrors.py --accept`" % (tag_name, moz["file"]), RULE))
            continue
        first, last, region = found
        here = "%s:%d-%d" % (moz["file"], first, last)
        if sha_of(region) != r["sha"]:
            out.append(fail(here, "the region `%s` of %s changed at %s (sha %s in the ledger, %s now): Mozilla changed the logic that %s copies" % (r["id"], moz["function"], tag_name, r["sha"], sha_of(region), where_ours),
                            "read the region at the tag (git show %s:%s, lines %d-%d), update our copy in %s under its %s comment, then run "
                            "`python tools/mirrors.py --accept` and commit the ledger" % (tag_name, moz["file"], first, last, where_ours, ours["marker"]), RULE))
        for path in ours_files(ours):
            mine = head.read(path)
            if mine is None or ours["marker"] not in mine:
                out.append(fail(path, "%s is missing from our file in the head (%s)" % (ours["marker"], "no such file" if mine is None else "the marker is not in it"),
                                "write the marker in a comment on our copy of the region, naming the function and the version, or take the row out of %s if the copy is gone" % LEDGER_FILE, RULE))
                continue
            cited = cited_lines(mine, ours["marker"])
            if cited:
                out.append(fail(path, "the comment of %s cites line numbers (%s): they drift at every port" % (ours["marker"], ", ".join(cited)),
                                "take the numbers out of the comment, keep the function and the version; lines_at_tag of the row in %s holds them" % LEDGER_FILE, RULE))
    return out


def accept(tag, rows: list) -> list:
    """The rows with sha and lines_at_tag from the tag. A region that cannot be found stops with its NotFound text."""
    out = []
    for r in rows:
        source = tag.read(r["mozilla"]["file"])
        if source is None:
            raise SystemExit(str(fail("%s (row %s of %s)" % (r["mozilla"]["file"], r["id"], LEDGER_FILE), "the file is not in the tag",
                                      "fix `mozilla.file` of the row", RULE)))
        data = "data" in r["mozilla"]
        found = find_data(source, r["mozilla"]) if data else find_region(r["mozilla"]["file"], source, r["mozilla"])
        if isinstance(found, NotFound):
            raise SystemExit(str(fail("%s (row %s of %s)" % (r["mozilla"]["file"], r["id"], LEDGER_FILE), found.what,
                                      "set `from` and `to` of the row to anchors that are unique in the function", RULE)))
        regions = found[0] if data else [found]
        out.append({**r, "lines_at_tag": ",".join("%d-%d" % g[:2] for g in regions), "sha": sha_of("\n".join(g[2] for g in regions))})
    return out


def write_ledger(series: Path, rows: list) -> None:
    (Path(series) / LEDGER_FILE).write_bytes((json.dumps(rows, indent=1, ensure_ascii=False) + "\n").encode("utf-8"))


def main(argv=None) -> int:
    up = json.loads((ROOT / "UPSTREAM.json").read_text(encoding="utf-8"))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--source", help="the Firefox repository (read only); or the environment variable FIREFOX_SOURCE")
    ap.add_argument("--head", default=up["source_branch"], help="the source branch whose files hold our copies")
    ap.add_argument("--tag", default=up["mozilla_tag"], help="the Mozilla tag the regions are pinned at (default: UPSTREAM.json)")
    ap.add_argument("--accept", action="store_true", help="rewrite sha and lines_at_tag of every row from the tag")
    ap.add_argument("--series", type=Path, default=ROOT, help="the series repository whose ledger to read")
    a = ap.parse_args(argv)
    source = a.source or os.environ.get("FIREFOX_SOURCE")
    if not source:
        raise SystemExit(str(fail("python tools/mirrors.py", "the source repository is not given",
                                  "pass --source <path of the Firefox repository> or set FIREFOX_SOURCE", RULE)))
    return 0 if run_git(source, a.tag, a.head, a.series, a.accept) == 0 else 1


def run_git(source, tag: str, head: str, series: Path | None = None, accept_rows: bool = False) -> int:
    """The ledger against two refs of a repository; prints the FAILs and a last line; 0 clean, 1 red. `accept_rows`: write the ledger from the tag."""
    root = Path(series) if series else ROOT
    tag_tree, head_tree = prebuild.GitTree(source, tag), prebuild.GitTree(source, head)
    try:
        if accept_rows:
            rows = load_ledger(root, strict=False)
            new = accept(tag_tree, rows)
            write_ledger(root, new)
            for r, n in zip(rows, new):
                if (r.get("sha"), r.get("lines_at_tag")) != (n["sha"], n["lines_at_tag"]):
                    print("%s: lines %s -> %s, sha %s -> %s" % (n["id"], r.get("lines_at_tag"), n["lines_at_tag"], r.get("sha"), n["sha"]))
            print("mirrors: %d rows written from %s; read the diff of %s" % (len(new), tag, LEDGER_FILE))
            return 0
        rows = load_ledger(root)
        problems = check(tag_tree, head_tree, rows, tag)
        for p in problems:
            print(p)
        print("mirrors: %d regions of %s, %d FAIL" % (len(rows), tag, len(problems)))
        return 1 if problems else 0
    finally:
        tag_tree.close()
        head_tree.close()


if __name__ == "__main__":
    sys.exit(main())
