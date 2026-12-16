"""The mirror ledger: the regions of Mozilla's code that a file of ours copies on purpose, pinned at the tag.

    python tools/mirrors.py --source <repo> [--head <ref>] [--tag <tag>]    each mirrored region against the tag and the head
    python tools/mirrors.py --source <repo> [--tag <tag>] --accept          rewrite sha and lines_at_tag of every row from the tag

Some of our logic is a copy of Mozilla's: the glue of nsWindow::DealWithPopups that Windows runs and our file runs on Linux, so a menu closes the
same way on both. A copy has no hook, so nothing tells a port that Mozilla changed the original. tools/mirror-ledger.json (by hand) holds one row
per region: our file (`file`, or `files` when two files hold the copy) and its marker STEALTH-MIRROR(<id>), the Mozilla file, the function (its definition
text), the `from` anchor (the first line of the region; null: the line of the definition) and the `to` anchor (the region stops before the line where it
starts; null: through the closing brace of the function), `lines_at_tag` and `sha`.

THE REGION. The function is found by its definition text at the start of a line followed by its parameters and `{`, and its body by brace matching
(comments, strings and preprocessor lines do not count). `from` must match once in the body and `to` once; an anchor is text read with comments
blanked, whitespace between words is free. The region is the whole lines from the line of `from` to the line before the line of `to`, blank lines at
its end dropped. `sha` is the first 12 hex digits of the sha256 of the region with comments blanked and whitespace collapsed: a change of the logic
changes it, a reflow or a comment does not.

THE VERDICTS (each a FAIL with where, what, fix and rule):
  the sha differs                  Mozilla changed the logic we copy: reread, update our copy, then --accept
  the function or an anchor gone   the region cannot be found at the tag; choose the new anchors by hand
  our marker missing               our file in the head has no STEALTH-MIRROR(<id>)
  the cited range differs          the comment of our marker names lines of the tag (`7711-7733`); the tag has the region elsewhere: update the comment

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
ID = re.compile(r"[a-z][a-z0-9]*(?:-[a-z0-9]+)*")
SHA = re.compile(r"[0-9a-f]{12}")
RANGE = re.compile(r"(\d+)-(\d+)")
CITED = re.compile(r"\b(\d{1,6})-(\d{1,6})\b")
COMMENT_LINE = re.compile(r"^\s*(?://|/\*|\*|#)")
AFTER_PARAMS = re.compile(r"\s*(?:const\b\s*|noexcept\b\s*|override\b\s*|final\b\s*)*\{")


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


def find_region(path: str, text: str, moz: dict):
    """-> (first line, last line, region text) of a mozilla row in `text`; a NotFound when the function or an anchor is gone or not unique."""
    js = path.rsplit(".", 1)[-1].lower() in JS
    clean = blank_comments(text, js=js)
    code = prebuild.blank_for(path, text)       # the same offsets, strings and preprocessor lines blanked too
    func = moz["function"]
    body = None
    for m in re.finditer(r"^[ \t]*" + flex(func), clean, re.M):
        close_paren = _close_of(code, m.end() - 1, "(", ")")
        after = AFTER_PARAMS.match(code, close_paren + 1) if close_paren is not None else None
        if after:
            end = _close_of(code, after.end() - 1, "{", "}")
            if end is None:
                return gone("the braces of `%s` do not balance" % func)
            body = (after.end(), end)
            head_at = m.start()
            break
    if body is None:
        return gone("the definition `%s` is not in the file" % func)
    lo, hi = body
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
    else:
        last = line_of(hi)                        # no `to`: through the closing brace of the function
    lines = clean.split("\n")
    while last >= first and not lines[last - 1].strip():
        last -= 1
    if last < first:
        return gone("the region from `%s` to `%s` is empty" % (moz["from"] or "the definition", moz.get("to") or "the end of the function"))
    return first, last, "\n".join(lines[first - 1:last])


def cited_range(text: str, marker: str):
    """The `N-M` that the comment of the marker names: the first one after the marker in its line and the comment lines that follow."""
    at = text.find(marker)
    if at < 0:
        return None
    lines = text[at + len(marker):].split("\n")
    seen = lines[0]
    for line in lines[1:]:
        if not COMMENT_LINE.match(line):
            break
        seen += "\n" + line
    found = CITED.search(seen)
    return "%s-%s" % found.groups() if found else ""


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
        if not isinstance(moz, dict) or not all(moz.get(k) for k in ("file", "function")) or "from" not in moz or "to" not in moz:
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
                            "update our copy and the range its comment cites, then run `python tools/mirrors.py --accept`" % (tag_name, moz["file"]), RULE))
            continue
        first, last, region = found
        here = "%s:%d-%d" % (moz["file"], first, last)
        if sha_of(region) != r["sha"]:
            out.append(fail(here, "the region `%s` of %s changed at %s (sha %s in the ledger, %s now): Mozilla changed the logic that %s copies" % (r["id"], moz["function"], tag_name, r["sha"], sha_of(region), where_ours),
                            "read the region at the tag (git show %s:%s, lines %d-%d), update our copy in %s and the range its %s comment cites, then run "
                            "`python tools/mirrors.py --accept` and commit the ledger" % (tag_name, moz["file"], first, last, where_ours, ours["marker"]), RULE))
        for path in ours_files(ours):
            mine = head.read(path)
            if mine is None or ours["marker"] not in mine:
                out.append(fail(path, "%s is missing from our file in the head (%s)" % (ours["marker"], "no such file" if mine is None else "the marker is not in it"),
                                "write the marker in a comment on our copy of the region, with the lines of the tag it mirrors (%d-%d), or take the row out of %s if the copy is gone" % (first, last, LEDGER_FILE), RULE))
                continue
            cited = cited_range(mine, ours["marker"])
            if cited != "%d-%d" % (first, last):
                out.append(fail(path, "the comment of %s cites %s, and the region is lines %d-%d of %s at %s" % (ours["marker"], ("lines " + cited) if cited else "no line range", first, last, moz["file"], tag_name),
                                "write %d-%d in the comment of %s (after rereading the region there), then run `python tools/mirrors.py --accept`" % (first, last, ours["marker"]), RULE))
    return out


def accept(tag, rows: list) -> list:
    """The rows with sha and lines_at_tag from the tag. A region that cannot be found stops with its NotFound text."""
    out = []
    for r in rows:
        source = tag.read(r["mozilla"]["file"])
        if source is None:
            raise SystemExit(str(fail("%s (row %s of %s)" % (r["mozilla"]["file"], r["id"], LEDGER_FILE), "the file is not in the tag",
                                      "fix `mozilla.file` of the row", RULE)))
        found = find_region(r["mozilla"]["file"], source, r["mozilla"])
        if isinstance(found, NotFound):
            raise SystemExit(str(fail("%s (row %s of %s)" % (r["mozilla"]["file"], r["id"], LEDGER_FILE), found.what,
                                      "set `from` and `to` of the row to anchors that are unique in the function", RULE)))
        first, last, region = found
        out.append({**r, "lines_at_tag": "%d-%d" % (first, last), "sha": sha_of(region)})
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
