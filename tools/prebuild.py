"""Pre-build static checks of the engine tree: the questions a failed build answers an hour later,
answered in seconds from git objects, with no checkout and no compiler.

    python tools/prebuild.py --source <path> --head <branch> [--base <branch>] [--folder <f> ...] [--json out.json]

--source is the Firefox repository; it may be given by the environment variable FIREFOX_SOURCE instead, and has no default.

Reads the tree of --head (and the Mozilla tag of UPSTREAM.json, and --base when given) straight from the
objects of the source repository. A line per problem, the style of `engine.py check`:

    FAIL <where>: <what>; <how to fix>
    WARN <where>: cannot tell: <what>          (does not change the exit code)
    NOTE <where>: cannot tell: <what>          (checks 10 and 11: a case the text does not show; does not change the exit code)

Exit code 1 when any FAIL. "Ours" is every file of the head the tag does not have; "Mozilla's" is every file
the head changes. HOOKS.json (the series, --series, default this repository) is read for its hand fields:
`own_function` (names of ours to link-check besides Stealth*), `renamed` (a renamed Mozilla body besides
*_Mozilla), `exception` (a Mozilla line changed with pm approval), `calls_mozilla` (a direct call of a
renamed body that is allowed).

    1  HOOK LINK        a hook calls a function of ours: declared, included by the host, defined and built,
                        argument count, namespace
    2  RENAME           every `<Name>_Mozilla`: its declaration renamed, the original name defined by us with
                        the same parameters, no direct caller in a Mozilla file
    3  MOZILLA TOKENS   the Mozilla lines the series rewrites or removes, against the forms HOOKS.json records
    4  EQUIVALENCE      (--base) per file: identical | include-order | changed, token by token
    5  RESTORED         (--base) a Mozilla file the base changed and the head no longer does: byte-identical
                        to the tag, and nothing references what its old hunk introduced
    6  OUR FILES        every source of ours is compiled or shipped by a build file; no two share a basename; only one file of ours calls GetHBFace( (G68)
    7  GTEST SUITES     every gtest suite of ours is in tools/gtest-suites.json, the one list the candidate runs
    8  REMOVED LINES    (--base) rule G51: per Mozilla file, the lines the head removes or rewrites (`-` lines of the
                        diff against the tag) are not more than the base's, unless a HOOKS.json entry of the file
                        carries `"replaces": [...]` (one rewritten line standing for several hooks)
    9  BINDING HEADER   a `#include "mozilla/dom/<X>Binding.h"` in a file of ours or on a hook line where no .webidl file of the
                        tree generates `<X>Binding.h`; the fix names the header of the webidl that declares the interface
    10 CONST THIS       a hook line inside a const member function passes `this` (or `*this`) to a function of ours whose
                        matching parameter is a non-const pointer (or reference); a case the text does not show is a NOTE
    11 STACK REFCOUNTED a refcounted class (NS_INLINE_DECL_REFCOUNTING, NS_DECL_ISUPPORTS or a private or protected
                        destructor) built on the stack (`T x(...);`, `T x;`) in a file of ours or a test of ours
    12 HOST GL READ     a host GL getter (`GetUIntegerv`, `GetIntegerv`, `fGetIntegerv`, `GetIntAs<...>`, `GetBooleanv`, `GetFloatv`, any
                        receiver) called under dom/canvas or gfx/gl with a parameter listed in tools/host-reads.json (the values a page
                        reads that are declared or constant, never read from the host); a callee named Stealth... is not a host read
    13 HOST ENV READ    a read of the process environment (`std::env::var`, `std::env::var_os`, `.with_env(`, `from_env(`, `getenv(`,
                        `PR_GetEnv(`) in gfx/wgpu_bindings/src/*.rs or under dom/webgpu of the head, in a file of Mozilla's (a file of
                        ours, Stealth* or stealth_*, is where the engine decides what the read answers); a line that calls a
                        Stealth-named function or carries a STEALTH-HOOK marker is not a read; neither is a read of a `WGPU_*` variable
                        (`.with_env(`, `env::var_os("WGPU_..."`): the core takes that family out of the engine's environment at launch
    14 MIRRORS          a region of Mozilla's code that a file of ours copies on purpose (tools/mirror-ledger.json) changed at the tag (its sha), moved
                        (the lines our STEALTH-MIRROR comment cites), lost its function or an anchor, or our marker is gone from the head
    15 NICER CONFIG     a unit of ours (outside dom/media/webrtc/transport/third_party/) that includes a header of nICEr without
                        nr_stealth_nicer_config.h on an earlier line; and that header's #define USE_* lines are not the USE_* the `nicer`
                        target of nicer.gyp compiles the library with
    16 GTEST MAIN WAIT  a blocking wait (`.wait(`, `.Wait(`, `PR_Sleep(`, `sleep_for(`, `Sleep(`...) in a gtest source of ours, in a function or lambda
                        that neither starts with `MOZ_RELEASE_ASSERT(!NS_IsMainThread())` nor holds the call in an `if (... !NS_IsMainThread() ...)` block

The checks are textual (no preprocessor, no templates, no overload resolution): where the text does not
decide, the check says WARN and does not guess.

A closed directory (a folder of --series that holds CLOSED.json, tools/closed.py) has no files in the head of a run without its private source. When
--base is compared with the head (checks 4, 5 and 8), a path under its dest that the head lacks is skipped, and the run prints
`<dest> not verified: no closed source given` instead of reporting the directory as deleted.
"""
from __future__ import annotations

import argparse
import bisect
import difflib
import hashlib
import json
import os
import re
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import closed  # noqa: E402
import hook_contract as hc  # noqa: E402
from failure import fail  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
C_EXT = {"cpp", "cc", "cxx", "c", "h", "hpp", "mm", "m"}
C_SOURCE_EXT = {"cpp", "cc", "cxx", "c", "mm"}
JS_EXT = {"js", "mjs", "jsm", "jsx"}
RS_EXT = {"rs"}
IDL_EXT = {"idl", "webidl"}
HEADER_EXT = {"h", "hpp"}
KEYWORDS = {"return", "else", "new", "delete", "case", "throw", "co_return", "co_yield", "co_await", "goto",
            "sizeof", "and", "or", "not", "typeof", "do", "if", "while", "for", "switch", "using", "typedef"}
FAIL, WARN, NOTE = "FAIL", "WARN", "NOTE"

# The decision each check enforces (repo-04: a FAIL names its rule).
RULE_LINK = "hook-02-shape-and-contract"                    # checks 1 and 2 (and 9 to 11 below): a hook calls a function of ours that is declared, defined, built
RULE_ADD = "port-06-hooks-only-add"                         # checks 3 and 5: Mozilla's lines are not rewritten, a restored file is the tag's
RULE_OWN = "hook-01-own-code-first"                         # check 6: every source of ours is built or shipped, no two share a basename
RULE_GTEST = "ci-07-every-check-runs-before-the-merge"      # check 7: every gtest suite of ours is run by the default filter
RULE_REMOVED = "hook-03-budgets-and-debt-only-go-down"      # check 8: the Mozilla lines the head removes do not grow
RULE_BINDING = "hook-02-shape-and-contract"                 # check 9: an include of ours names a header that exists (the link of a hook)
RULE_CONST_THIS = "hook-02-shape-and-contract"              # check 10: the call a hook makes must compile from where the hook stands
RULE_STACK = "hook-02-shape-and-contract"                   # check 11: a class of Mozilla's is used the way its header allows
RULE_HOST = "product-01-no-value-from-the-host"             # checks 12 and 13: a value a page reads is not read from the host (the GL, the environment)
RULE_NICER = "hook-02-shape-and-contract"                   # check 15: our unit sees the structures of nICEr as the library is compiled (its USE_* definitions)
RULE_GTEST_WAIT = "test-01-no-seconds-in-tests"                 # check 16: a gtest of ours waits with the event loop, a blocking primitive only under a proof of the thread
RULE_GTEST_INIT = "test-01-no-seconds-in-tests"                 # check 17: a member initializer of a gtest class of ours reads only members declared before it
RULE_TOOL = "repo-04-every-failure-says-where-what-fix-rule"    # the tool itself: a bad call, a git error


@dataclass
class Finding:
    """One result of a check. A FAIL carries the `fail()` that says where, what, fix and rule (`Finding.failed`); a WARN or a NOTE is not a
    failure: the check could not tell, the exit code does not change, and it has no fix and no rule."""
    level: str
    check: int
    where: str
    what: str
    fix: str = ""
    failure: object = None

    @classmethod
    def failed(cls, check: int, failure) -> "Finding":
        return cls(FAIL, check, failure.where, failure.what, failure.fix, failure)

    def line(self) -> str:
        if self.level in (WARN, NOTE):
            return "%s %s: cannot tell: %s" % (self.level, self.where, self.what)
        if self.failure is None:
            raise TypeError(str(fail("tools/prebuild.py Finding", "a FAIL finding of check %d (%s) was built without a fail()" % (self.check, self.where),
                                     "build it with Finding.failed(check, fail(where, what, fix, rule))", RULE_TOOL)))
        return str(self.failure)

    def as_dict(self) -> dict:
        return {"level": self.level, "check": self.check, "where": self.where, "what": self.what, "fix": self.fix,
                "rule": self.failure.rule if self.failure is not None else ""}


def ext_of(path: str) -> str:
    base = path.rsplit("/", 1)[-1]
    return base.rsplit(".", 1)[-1].lower() if "." in base.lstrip(".") else ""


def base_of(path: str) -> str:
    return path.rsplit("/", 1)[-1]


def dir_of(path: str) -> str:
    return path.rsplit("/", 1)[0] if "/" in path else ""


# ============================================================================================ trees
class Tree:
    """A tree of files: read(path) is the text (LF), None when the file is not there."""
    name = "?"

    def read_bytes(self, path: str):
        raise NotImplementedError

    def read(self, path: str):
        b = self.read_bytes(path)
        if b is None:
            return None
        return b.decode("utf-8", "replace").replace("\r\n", "\n")

    def exists(self, path: str) -> bool:
        return self.read_bytes(path) is not None

    def listdir(self, path: str) -> list:
        raise NotImplementedError

    def all_paths(self) -> list:
        raise NotImplementedError

    def paths_with(self, pattern: str, exts) -> list:
        """The files of the tree with extension in `exts` whose text matches `pattern` (a regular expression that git's `-E` reads too)."""
        rx = re.compile(pattern)
        return [q for q in self.all_paths() if ext_of(q) in exts and rx.search(self.read(q) or "")]

    def contains_names(self, names) -> set:
        """The names of `names` that some source file of this tree contains as a whole word."""
        names = set(names)
        if not names:
            return set()
        rx = re.compile(r"\b(?:%s)\b" % "|".join(re.escape(n) for n in sorted(names, key=len, reverse=True)))
        found: set = set()
        for q in self.all_paths():
            if ext_of(q) in C_EXT | JS_EXT | RS_EXT | {"idl", "webidl", "ipdl", "ipdlh"} and found != names:
                found.update(rx.findall(self.read(q) or ""))
        return found


class GitTree(Tree):
    """A ref of a git repository, read from its objects through one `git cat-file --batch`."""

    def __init__(self, source, ref: str):
        self.source, self.ref, self.name = str(source), ref, ref
        self._proc = None
        self._cache: dict = {}

    def _batch(self):
        if self._proc is None or self._proc.poll() is not None:
            self._proc = subprocess.Popen(["git", "-C", self.source, "cat-file", "--batch"],
                                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        return self._proc

    def read_bytes(self, path: str):
        if path in self._cache:
            return self._cache[path]
        p = self._batch()
        p.stdin.write(("%s:%s\n" % (self.ref, path)).encode("utf-8"))
        p.stdin.flush()
        head = p.stdout.readline().decode("utf-8", "replace").split()
        if len(head) < 3 or head[1] != "blob":
            if len(head) >= 3 and head[1] in ("tree", "commit", "tag"):    # a directory: read and drop the listing
                p.stdout.read(int(head[2]) + 1)
            data = None
        else:
            data = p.stdout.read(int(head[2]))
            p.stdout.read(1)
        self._cache[path] = data
        return data

    def listdir(self, path: str) -> list:
        key = "ls:" + path
        if key not in self._cache:
            r = subprocess.run(["git", "-C", self.source, "ls-tree", "--name-only", "%s:%s" % (self.ref, path) if path else self.ref],
                               capture_output=True)
            self._cache[key] = r.stdout.decode("utf-8", "replace").splitlines() if r.returncode == 0 else []
        return [x for x in self._cache[key] if x]

    def all_paths(self) -> list:
        if "all" not in self._cache:
            self._cache["all"] = self.git("ls-tree", "-r", "--name-only", "-z", self.ref).decode("utf-8", "replace").split("\0")
        return self._cache["all"]

    def contains_names(self, names) -> set:
        """One `git grep -q` per name (it stops at the first file that has the name), a few at a time."""
        from concurrent.futures import ThreadPoolExecutor
        specs = ["*.%s" % e for e in sorted(C_EXT | JS_EXT | RS_EXT | {"idl", "webidl", "ipdl", "ipdlh"})]

        def has(n):
            r = subprocess.run(["git", "-C", self.source, "grep", "-q", "-w", "-F", "-e", n, self.ref, "--", *specs],
                               capture_output=True)
            return r.returncode == 0
        names = sorted(set(names))
        with ThreadPoolExecutor(max_workers=4) as pool:
            return {n for n, ok in zip(names, pool.map(has, names)) if ok}

    def paths_with(self, pattern: str, exts) -> list:
        r = subprocess.run(["git", "-C", self.source, "grep", "-l", "-E", "-e", pattern, self.ref, "--", *["*.%s" % e for e in sorted(exts)]],
                           capture_output=True)
        pre = self.ref + ":"
        return [x[len(pre):] if x.startswith(pre) else x for x in r.stdout.decode("utf-8", "replace").splitlines() if x]

    def close(self):
        if self._proc is not None:
            try:
                self._proc.stdin.close()
                self._proc.wait(timeout=5)
            except Exception:
                self._proc.kill()
            self._proc = None

    def git(self, *args) -> bytes:
        r = subprocess.run(["git", "-C", self.source, "-c", "core.quotepath=off", *args], capture_output=True)
        if r.returncode:
            raise SystemExit(str(fail("git %s in %s" % (" ".join(args), self.source), "git exited with %d: %s"
                                      % (r.returncode, r.stderr.decode("utf-8", "replace").strip()),
                                      "run the same git command by hand in that repository and read its error; --source must be the Firefox "
                                      "repository and --head, --base and the tag must be refs it has", RULE_TOOL)))
        return r.stdout


class MemTree(Tree):
    """A tree held in memory (tests)."""

    def __init__(self, files: dict, name="mem"):
        self.files = {k: (v.encode("utf-8") if isinstance(v, str) else v) for k, v in files.items()}
        self.name = name

    def read_bytes(self, path: str):
        return self.files.get(path)

    def all_paths(self) -> list:
        return sorted(self.files)

    def listdir(self, path: str) -> list:
        pre = path + "/" if path else ""
        return sorted({k[len(pre):].split("/")[0] for k in self.files if k.startswith(pre)})


def diff_trees(old: Tree, new: Tree):
    """-> (status, patch): status maps a path to A/M/D (no renames); patch is the -U0 diff of the modified
    files, in git's format."""
    if isinstance(old, GitTree) and isinstance(new, GitTree):
        raw = old.git("diff", "--no-renames", "--name-status", "-z", old.ref, new.ref).split(b"\0")
        status = {}
        for i in range(0, len(raw) - 1, 2):
            status[raw[i + 1].decode("utf-8", "replace")] = raw[i].decode()[:1]
        patch = old.git("diff", "--no-renames", "--diff-filter=M", "-U0", "--no-color", old.ref, new.ref)
        return status, patch.decode("utf-8", "replace")
    status, chunks = {}, []
    for path in sorted(set(old.files) | set(new.files)):
        a, b = old.files.get(path), new.files.get(path)
        if a == b:
            continue
        status[path] = "A" if a is None else ("D" if b is None else "M")
        if a is not None and b is not None:
            al = a.decode("utf-8", "replace").split("\n")
            bl = b.decode("utf-8", "replace").split("\n")
            body = list(difflib.unified_diff(al, bl, "a/" + path, "b/" + path, n=0, lineterm=""))
            chunks.append("diff --git a/%s b/%s\n%s\n" % (path, path, "\n".join(body)))
    return status, "".join(chunks)


# ============================================================================================ project
class Project:
    """The tag, the head, the base (or None) and what the checks share: the changed files, the hunks of
    each, the HOOKS.json entries of the series, the files read and scanned once."""

    def __init__(self, tag: Tree, head: Tree, base: Tree | None = None, series: Path | None = None,
                 scope: set | None = None, hooks_entries: list | None = None):
        self.tag, self.head, self.base = tag, head, base
        self.scope = scope                       # None: every file; else the files of the folders asked for
        self.series = Path(series) if series else None
        self._status = self._patch = None
        self._hunks: dict = {}
        self._scans: dict = {}
        self._hooks = hooks_entries
        self.stats: dict = {}
        self._backports = None
        self._closed = None
        self.closed_skipped: set = set()         # the dests of closed directories whose missing files a base-to-head check skipped

    # -- what changed between the tag and the head
    def _load(self):
        if self._status is None:
            self._status, patch = diff_trees(self.tag, self.head)
            self._patch = {f["file"]: f for f in hc.parse_patch(patch)}

    @property
    def status(self) -> dict:
        self._load()
        return self._status

    @property
    def own(self) -> list:
        return sorted(p for p, s in self.status.items() if s == "A")

    @property
    def mozilla(self) -> list:
        """The files of the tag the head changes (modified, not deleted)."""
        return sorted(p for p, s in self.status.items() if s == "M")

    @property
    def deleted(self) -> list:
        return sorted(p for p, s in self.status.items() if s == "D")

    def in_scope(self, path: str) -> bool:
        return self.scope is None or path in self.scope

    def closed_dests(self) -> list:
        """The dest of every CLOSED.json entry of the series (none without a series or a SERIES file)."""
        if self._closed is None:
            have = self.series is not None and (self.series / "SERIES").is_file()
            self._closed = [e["dest"] for e in closed.entries(self.series)] if have else []
        return self._closed

    def closed_skip(self, path: str) -> bool:
        """Is `path` a file of a closed directory that the head lacks? Then a comparison with the base must not read the absence as a deletion: the
        dest is noted (the report says it was not verified) and the path is skipped."""
        if self.head.read_bytes(path) is not None:
            return False
        for dest in self.closed_dests():
            if path.startswith(dest + "/"):
                self.closed_skipped.add(dest)
                return True
        return False

    def hunks(self, path: str) -> list:
        self._load()
        f = self._patch.get(path)
        return f["hunks"] if f else []

    def added_lines(self, path: str) -> list:
        """[(line number in the head, text)] of the lines the head adds to the Mozilla file."""
        out = []
        for h in self.hunks(path):
            n = h["new_start"]
            for tag, text in h["lines"]:
                if tag == "+":
                    out.append((n, text))
                    n += 1
        return out

    # -- reading
    def read(self, path: str):
        return self.head.read(path)

    def cscan(self, path: str):
        """The CppScan of a file of the head."""
        if path not in self._scans:
            text = self.head.read(path)
            self._scans[path] = None if text is None else CppScan(path, text)
        return self._scans[path]

    # -- HOOKS.json
    def hook_entries(self) -> list:
        if self._hooks is None:
            self._hooks = load_hooks(self.series) if self.series else []
        return self._hooks

    def own_function_names(self) -> set:
        return {n for e in self.hook_entries() for n in _as_list(e.get("own_function"))}

    def renamed_names(self) -> set:
        return {n for e in self.hook_entries() for n in _as_list(e.get("renamed"))}

    def backport_files(self) -> set:
        """The Mozilla files a backport folder of the series owns (upstream code, outside the hook contract)."""
        if self._backports is None:
            self._backports = set()
            if self.series and (self.series / "SERIES").is_file():
                for f in (self.series / "SERIES").read_text(encoding="utf-8").split():
                    if (self.series / f / "BACKPORT.json").is_file() and (self.series / f / "MANIFEST.json").is_file():
                        data = json.loads((self.series / f / "MANIFEST.json").read_text(encoding="utf-8"))
                        self._backports.update(data.get("modified", []))
                        self._backports.update(data.get("removed", []))
        return self._backports


def _as_list(v) -> list:
    return [] if not v else ([v] if isinstance(v, str) else list(v))


def load_hooks(series: Path) -> list:
    """Every entry of every HOOKS.json of the series, each with its `folder`."""
    out = []
    series = Path(series)
    for p in sorted(series.glob("*/**/HOOKS.json")) + sorted(series.glob("*/HOOKS.json")):
        try:
            data = json.loads(p.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        folder = p.parent.relative_to(series).as_posix()
        top_names = []
        if isinstance(data, dict):
            top_names = _as_list(data.get("own_function"))
            data = data.get("hooks", [])
        for e in data:
            e = dict(e)
            e["folder"] = folder
            if top_names and not e.get("own_function"):
                e["own_function"] = top_names
            out.append(e)
    seen, uniq = set(), []
    for e in out:
        k = (e["folder"], e.get("file"), hc.norm(e.get("line", "")), hc.norm(e.get("removed", "")))
        if k not in seen:
            seen.add(k)
            uniq.append(e)
    return uniq


def folder_scope(series: Path, folders: list) -> set:
    """The paths a folder owns: the Mozilla files it modifies and the files it adds, from its MANIFEST.json."""
    scope = set()
    for f in folders:
        m = Path(series) / f / "MANIFEST.json"
        if not m.is_file():
            raise SystemExit(str(fail("--folder %s" % f, "the folder has no %s" % m,
                                      "name a folder listed in SERIES of the --series repository (python tools/engine.py export writes its MANIFEST.json)",
                                      RULE_TOOL)))
        data = json.loads(m.read_text(encoding="utf-8"))
        scope.update(data.get("modified", []))
        scope.update(data.get("added", {}))
        scope.update(data.get("removed", []))
    return scope


# ============================================================================================ text
CLEAN_C = re.compile(
    r'''//[^\n]*|/\*.*?\*/|(?:u8|u|U|L)?R"([^()\\\s]{0,16})\(.*?\)\1"|"(?:\\.|[^"\\\n])*"'''
    r"""|'(?:\\[^\n]{1,8}?|[^'\\\n])'|^[ \t]*\#(?:\\\n|[^\n])*""", re.S | re.M)
CLEAN_JS = re.compile(r'''//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'|`(?:\\.|[^`\\])*`''', re.S)


def _blank_match(m) -> str:
    s = m.group(0)
    return " " * len(s) if "\n" not in s else re.sub(r"[^\n]", " ", s)


def blank(text: str, rx=CLEAN_C) -> str:
    """The text with comments, string and character literals and preprocessor lines turned to spaces,
    every offset and every newline where it was."""
    return rx.sub(_blank_match, text)


CLEAN_RS = re.compile(r'//[^\n]*|/\*.*?\*/|r(#*)".*?"\1|"(?:\\.|[^"\\])*"', re.S)


# A `/` opens a regular expression unless the token before it ends an operand (then it divides).
JS_REGEX = re.compile(r"/(?![*/])(?:\\[^\n]|\[(?:\\[^\n]|[^\]\\\n])*\]|[^/\\\[\n])+/[A-Za-z]*")
JS_TOKEN = re.compile(r"[\w$]+|\s+|.", re.S)
JS_REGEX_KEYWORDS = frozenset(("return typeof instanceof in of new delete void throw case do else yield await").split())


def blank_js(text: str) -> str:
    """The text with JS comments, strings, templates and regular expression literals turned to spaces,
    every offset and every newline where it was."""
    out, i, operand = [], 0, False          # operand: the last token ends a value, so a `/` divides
    while i < len(text):
        c = text[i]
        m = CLEAN_JS.match(text, i) if c in "/\"'`" else None
        if m:                               # a comment keeps `operand`; a string or template ends a value
            operand = operand if c == "/" else True
        elif c == "/" and not operand:
            m = JS_REGEX.match(text, i)
            operand = bool(m)
        if m:
            out.append(_blank_match(m))
            i = m.end()
            continue
        tok = JS_TOKEN.match(text, i).group(0)
        if not tok.isspace():
            word = tok[0].isalnum() or tok[0] in "_$"
            operand = tok not in JS_REGEX_KEYWORDS if word else tok in ")]}" or (tok in "+-" and text[i - 1:i] == tok)    # `)`, `++`
        out.append(tok)
        i += len(tok)
    return "".join(out)


def blank_for(path: str, text: str) -> str:
    e = ext_of(path)
    if e in JS_EXT:
        return blank_js(text)
    return blank(text, CLEAN_RS if e in RS_EXT else CLEAN_C)


def line_starts(text: str) -> list:
    out, p = [0], 0
    while True:
        p = text.find("\n", p)
        if p < 0:
            return out
        p += 1
        out.append(p)


def skip_template(s: str, i: int):
    """s[i] is '<' right after an identifier: the index after its matching '>' when what lies between looks
    like template arguments, else None."""
    d, j, n = 0, i, len(s)
    while j < n and j - i < 400:
        c = s[j]
        if c == "<":
            d += 1
        elif c == ">":
            d -= 1
            if d == 0:
                return j + 1
        elif not (c.isalnum() or c in "_:, *&.\n\t"):
            return None
        j += 1
    return None


def balanced(s: str, open_idx: int, limit: int = 30000):
    """s[open_idx] is '(': the index of its matching ')' or None."""
    d, n = 0, min(len(s), open_idx + limit)
    for j in range(open_idx, n):
        c = s[j]
        if c in "([{":
            d += 1
        elif c in ")]}":
            d -= 1
            if d == 0:
                return j if c == ")" else None
    return None


def split_args(s: str) -> list:
    """The top-level comma-separated parts of an argument or parameter list (empty list for none)."""
    parts, cur, d, i, n = [], [], 0, 0, len(s)
    while i < n:
        c = s[i]
        if c in "([{":
            d += 1
        elif c in ")]}":
            d -= 1
        elif c == "<" and i > 0 and (s[i - 1].isalnum() or s[i - 1] == "_") and d == 0:
            j = skip_template(s, i)
            if j:
                cur.append(s[i:j])
                i = j
                continue
        elif c == "," and d == 0:
            parts.append("".join(cur))
            cur = []
            i += 1
            continue
        cur.append(c)
        i += 1
    last = "".join(cur)
    if last.strip() or parts:
        parts.append(last)
    return [p.strip() for p in parts]


def param_range(params: str):
    """(min, max) number of arguments a parameter list takes; max None for a variadic one."""
    ps = split_args(params)
    if len(ps) == 1 and ps[0] in ("", "void"):
        return 0, 0
    lo = hi = 0
    for p in ps:
        if "..." in p:
            return lo, None
        hi += 1
        if not _has_default(p):
            lo = hi
    return lo, hi


def _has_default(p: str) -> bool:
    d = 0
    for i, c in enumerate(p):
        if c in "([{<":
            d += 1
        elif c in ")]}>":
            d -= 1
        elif c == "=" and d == 0 and p[i - 1:i + 1] not in ("==", "<=", ">=", "!=") and p[i + 1:i + 2] != "=":
            return True
    return False


# ============================================================================================ the C++ scan
@dataclass
class Frame:
    kind: str            # ns | class | extern
    names: list
    start: int
    end: int


@dataclass
class Decl:
    name: str
    kind: str                         # func | class | macro
    file: str
    line: int
    scope: list = field(default_factory=list)     # enclosing namespaces and classes, outermost first
    qual: list = field(default_factory=list)      # the qualifier written before the name (Foo:: of Foo::Bar)
    params: str = ""
    nmin: int = 0
    nmax: int | None = 0
    is_def: bool = False
    tail: str = ""                    # what follows the parameter list, up to ; or {


_ns_re = re.compile(r"(?:^|[\s;)}])(?:inline\s+)?namespace\s*(?:\[\[[^\]]*\]\]\s*)?([\w:]*)\s*$")
_extern_re = re.compile(r"(?:^|[\s;)}])extern\s*$")
_class_kw = re.compile(r"\b(class|struct|union)\s+")
_label_re = re.compile(r"^\s*(?:(?:public|private|protected)\s*:|case\b[^:]*:|default\s*:)\s*")


def _classify(stmt: str):
    s = re.sub(r"\s+", " ", stmt).strip()
    m = _ns_re.search(s)
    if m:
        return "ns", [x for x in m.group(1).split("::") if x] or [""]
    if _extern_re.search(s):
        return "extern", []
    if re.search(r"\benum\b", s):
        return "body", []
    ms = list(_class_kw.finditer(s))
    if ms:
        rest = s[ms[-1].end():]
        head = rest.split(":")[0]
        if "(" not in head.replace("::", "") and "=" not in head:
            n = re.match(r"(?:\w+(?:\([^)]*\))?\s+)*?(\w+)\s*(?:<[^{]*>\s*)?(?:final\s*)?(?::[^{;]*)?$", rest)
            return "class", [n.group(1) if n else ""]
    return "body", []


class CppScan:
    """The structure of a C/C++ file read from its text: the namespace and class blocks, the function bodies
    (skipped), `using namespace` lines, namespace aliases, includes and macros. Offsets are into `clean`."""

    def __init__(self, path: str, text: str):
        self.path, self.text = path, text
        self.clean = blank(text)
        self.lines = line_starts(text)
        self.includes = re.findall(r'^[ \t]*#[ \t]*include[ \t]*["<]([^">]+)[">]', text, re.M)
        self.macros = {m.group(1): m.group(3) for m in
                       re.finditer(r"^[ \t]*#[ \t]*define[ \t]+(\w+)(\(([^)]*)\))?", text, re.M)}
        self.frames: list = []
        self.bodies: list = []
        self._body_starts: list = []
        self._frames()
        self.usings = [(m.start(), [x for x in m.group(1).replace(" ", "").split("::") if x])
                       for m in re.finditer(r"\busing\s+namespace\s+([\w:\s]+?)\s*;", self.clean)]
        self.aliases = {m.group(1): [x for x in m.group(2).replace(" ", "").split("::") if x]
                        for m in re.finditer(r"\bnamespace\s+(\w+)\s*=\s*([\w:\s]+?)\s*;", self.clean)}
        self.using_decls = {m.group(2) for m in re.finditer(r"\busing\s+((?:\w+\s*::\s*)+)(\w+)\s*;", self.clean)}

    def _frames(self):
        c = self.clean
        stack, pos, depth, bstart = [], 0, 0, 0
        for m in re.finditer(r"[{};]", c):
            ch, i = m.group(), m.start()
            if depth:
                if ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
                    if depth == 0:
                        self.bodies.append((bstart, i))
                        pos = i + 1
                continue
            if ch == ";":
                pos = i + 1
            elif ch == "{":
                kind, names = _classify(c[pos:i])
                if kind == "body":
                    depth, bstart = 1, i
                else:
                    f = Frame(kind, names, i, len(c))
                    stack.append(f)
                    self.frames.append(f)
                    pos = i + 1
            else:
                if stack:
                    stack.pop().end = i
                pos = i + 1
        self._body_starts = [b[0] for b in self.bodies]

    def line_of(self, off: int) -> int:
        return bisect.bisect_right(self.lines, off)

    def offset_of(self, line: int) -> tuple:
        a = self.lines[line - 1] if 0 < line <= len(self.lines) else len(self.clean)
        b = self.lines[line] if line < len(self.lines) else len(self.clean)
        return a, b

    def body_at(self, off: int):
        k = bisect.bisect_right(self._body_starts, off) - 1
        if k >= 0 and self.bodies[k][0] < off < self.bodies[k][1]:
            return self.bodies[k]
        return None

    def scope_at(self, off: int) -> list:
        names = []
        for f in self.frames:
            if f.start < off < f.end:
                names += f.names
        return [n for n in names if n]

    def namespaces_at(self, off: int) -> list:
        names = []
        for f in self.frames:
            if f.kind == "ns" and f.start < off < f.end:
                names += f.names
        return [n for n in names if n]

    def stmt_start(self, off: int) -> int:
        c = self.clean
        return max(c.rfind(";", 0, off), c.rfind("{", 0, off), c.rfind("}", 0, off)) + 1

    def prefix_at(self, off: int) -> str:
        s = self.clean[self.stmt_start(off):off]
        return _label_re.sub("", s)

    def enclosing_qualifier(self, off: int) -> list:
        """The qualifier of the function whose body holds off (Foo of Foo::Bar), [] when there is none."""
        b = self.body_at(off)
        if not b:
            return []
        s = self.clean[self.stmt_start(b[0]):b[0]]
        m = re.search(r"((?:~?\w+\s*(?:<[^<>]*>\s*)?::\s*)+)~?\w+\s*\(", s)
        return [x for x in re.findall(r"\w+", m.group(1))] if m else []


def split_qual(q: str) -> list:
    """`gfx::Foo::` -> ['gfx', 'Foo'] (templates dropped); a leading :: gives '::' first."""
    q = re.sub(r"<[^<>]*>", "", q)
    parts = [x for x in re.split(r"\s*::\s*", q.strip()) if x]
    return (["::"] if q.strip().startswith("::") else []) + parts


def _decl_at(scan: CppScan, qual_text: str, name: str, name_off: int):
    """The Decl for `name(` found at name_off at container level (None: a variable initialiser or not one)."""
    c = scan.clean
    prefix = scan.prefix_at(name_off - len(qual_text) if qual_text else name_off)
    if "=" in re.sub(r"[=!<>]=|operator\s*\S+", "", prefix):
        return None
    po = c.find("(", name_off)
    pc = balanced(c, po)
    if pc is None:
        return None
    params = c[po + 1:pc]
    m = re.search(r"[;{]", c[pc:pc + 2000])
    tail = c[pc + 1:pc + m.start()] if m else c[pc + 1:pc + 200]
    is_def = bool(m and m.group() == "{") or bool(re.search(r"=\s*default\b", tail))
    lo, hi = param_range(params)
    qual = [x for x in split_qual(qual_text) if x != "::"]
    return Decl(name, "func", scan.path, scan.line_of(name_off), scan.scope_at(name_off), qual, params,
                lo, hi, is_def, re.sub(r"\s+", " ", tail).strip())


def find_decls(scan: CppScan, names, only_lines: set | None = None) -> list:
    """Every declaration or definition, at namespace or class level, of the functions `names`; the classes and
    macros of those names too. only_lines: keep the functions on those lines only."""
    out = []
    if not names:
        return out
    alt = "|".join(sorted((re.escape(n) for n in names), key=len, reverse=True))
    c = scan.clean
    rx = re.compile(r"(?<![\w.])((?:(?:::)?\w+(?:<[^<>;{}()]*>)?\s*::\s*)*)(%s)\s*\(" % alt)
    for m in rx.finditer(c):
        off = m.start(2)
        k = m.start() - 1
        while k >= 0 and c[k] in " \t\n":
            k -= 1
        if k >= 1 and c[k - 1:k + 1] == "->":
            continue
        if scan.body_at(off):
            continue
        d = _decl_at(scan, m.group(1), m.group(2), off)
        if d and (only_lines is None or d.line in only_lines):
            out.append(d)
    for m in re.finditer(r"\b(?:class|struct|union)\s+(?:\w+(?:\([^)]*\))?\s+)*?(%s)\b\s*(?:final\s*)?[:{;]" % alt, c):
        if only_lines is None or scan.line_of(m.start(1)) in only_lines:
            out.append(Decl(m.group(1), "class", scan.path, scan.line_of(m.start(1)), scan.scope_at(m.start(1))))
    for n, p in scan.macros.items():
        if n in names:
            out.append(Decl(n, "macro", scan.path, 0))
    return out


# ============================================================================================ declarations index
class DeclIndex:
    """The declarations of the functions a set of calls names, from the files of ours of the head."""

    def __init__(self, proj: Project, names: set):
        self.names = names
        self.by_name: dict = {}
        self.js_by_name: dict = {}
        if not names:
            return
        rx = re.compile(r"\b(?:%s)\b" % "|".join(re.escape(n) for n in names))
        for p in proj.own:
            e = ext_of(p)
            if e in C_EXT:
                text = proj.read(p)
                if text is None or not rx.search(text):
                    continue
                for d in find_decls(proj.cscan(p), names):
                    self.by_name.setdefault(d.name, []).append(d)
            elif e in JS_EXT:
                text = proj.read(p)
                if text is None or not rx.search(text):
                    continue
                for d in js_decls(p, text, names):
                    self.js_by_name.setdefault(d.name, []).append(d)

    def add(self, d: Decl):
        self.by_name.setdefault(d.name, []).append(d)

    def get(self, name: str) -> list:
        return self.by_name.get(name, [])


JS_DECL = [
    r"(?:export\s+)?(?:async\s+)?function\s*\*?\s*(%s)\s*\(([^)]*)\)",
    r"(?:export\s+)?(?:const|let|var)\s+(%s)\s*=\s*(?:async\s*)?\(([^)]*)\)\s*=>",
    r"(?:export\s+)?(?:const|let|var)\s+(%s)\s*=\s*(?:async\s+)?function\s*\*?\s*\w*\s*\(([^)]*)\)",
    r"(?<![\w.$])(%s)\s*:\s*(?:async\s+)?function\s*\*?\s*\w*\s*\(([^)]*)\)",
    r"^[ \t]+(?:static\s+)?(?:async\s+)?(%s)\s*\(([^)]*)\)\s*\{",
]


def js_decls(path: str, text: str, names) -> list:
    clean = blank_js(text)
    alt = "|".join(re.escape(n) for n in names)
    out = []
    for pat in JS_DECL:
        for m in re.finditer(pat % alt, clean, re.M):
            lo, hi = param_range(m.group(2))
            out.append(Decl(m.group(1), "func", path, clean.count("\n", 0, m.start()) + 1, [], [], m.group(2), lo, hi, True))
    for m in re.finditer(r"(?:export\s+)?class\s+(%s)\b" % alt, clean):
        out.append(Decl(m.group(1), "class", path, clean.count("\n", 0, m.start()) + 1))
    return out


# ============================================================================================ build files
class BuildIndex:
    """Which build file names a source: the moz.build and jar.mn of its directory and of every directory above,
    and the .mozbuild files of ours beside them. A text check: a quoted name, a name in parentheses of jar.mn."""

    def __init__(self, proj: Project):
        self.proj = proj
        self._text: dict = {}
        self._included: set | None = None

    def texts(self, d: str) -> str:
        if d not in self._text:
            parts = []
            for n in self.proj.head.listdir(d):
                if n in ("moz.build", "jar.mn") or n.endswith((".build", ".mozbuild", ".gyp", ".gypi")):
                    t = self.proj.read((d + "/" if d else "") + n)
                    if t:
                        parts.append(t)
            self._text[d] = "\n".join(parts)
        return self._text[d]

    def named_by(self, path: str):
        """The build file text that names the file, or None."""
        d, rel = dir_of(path), base_of(path)
        pat_tail = r"(?![\w.\-])"
        while True:
            t = self.texts(d)
            if t and re.search(r"(?<![\w.\-])" + re.escape(rel) + pat_tail, t):
                return (d + "/" if d else "") + "moz.build"
            if not d:
                return self._named_from_the_root(path)
            rel = base_of(d) + "/" + rel
            d = dir_of(d)

    def _named_from_the_root(self, path: str):
        """A build file of the series anywhere in the tree (a sibling directory, not a parent) that names the file by
        its path from the root of the source, quoted: "/third_party/..."."""
        quoted = re.compile(r"[\"']/" + re.escape(path) + r"[\"']")
        for p in sorted(set(self.proj.own) | set(self.proj.mozilla)):
            if base_of(p) == "moz.build" or p.endswith(".mozbuild"):
                if quoted.search(self.proj.read(p) or ""):
                    return p
        return None

    def included_by_source(self, path: str) -> bool:
        """A file that another file of ours, or a Mozilla file the head changes, #includes (the C++ include, or the
        preprocessor's `#include init/x.js`) is built or shipped with it."""
        if self._included is None:
            self._included = set()
            for p in list(self.proj.own) + list(self.proj.mozilla):
                if ext_of(p) in C_EXT | JS_EXT | {"cpp", "in", "inc", "css", "html", "xhtml", "yaml"} or base_of(p) == "all.js":
                    t = self.proj.read(p)
                    if t:
                        for inc in re.findall(r'^[ \t]*[#%][ \t]*include[ \t]+["<]?([^\s">]+)', t, re.M):
                            self._included.add(base_of(inc))
        return base_of(path) in self._included

    def compiled(self, path: str) -> bool:
        return self.named_by(path) is not None or self.included_by_source(path)


# ============================================================================================ includes
class IncludeGraph:
    """What a file reaches by #include, through the files whose text we hold: ours and the Mozilla files the
    head changes (a header of Mozilla's the head leaves alone cannot include ours)."""

    def __init__(self, proj: Project):
        self.proj = proj
        known = set(proj.own) | set(proj.mozilla)
        self.known = known
        self.by_base: dict = {}
        self._by_base_all = None
        for p in known:
            self.by_base.setdefault(base_of(p), []).append(p)

    def resolve(self, includer: str, inc: str) -> list:
        if inc in self.known:
            return [inc]
        rel = (dir_of(includer) + "/" if dir_of(includer) else "") + inc
        if rel in self.known:
            return [rel]
        return list(self.by_base.get(base_of(inc), []))

    def reaches(self, host: str, targets, cap: int = 30000):
        """True / False: can the host see one of the target files by #include? First through the files whose text we
        hold; then through every header of the head, an include resolved by its basename (every file of that name:
        an over-approximation, so False is certain and True is not)."""
        targets = set(targets)
        if targets & self.reach(host):
            return True
        if self._by_base_all is None:
            self._by_base_all = {}
            for q in self.proj.head.all_paths():
                if ext_of(q) in C_EXT or ext_of(q) in ("inc", "tbl"):
                    self._by_base_all.setdefault(base_of(q), []).append(q)
        seen, todo = {host}, [host]
        while todo and len(seen) < cap:
            p = todo.pop()
            text = self.proj.read(p)
            if text is None:
                continue
            for inc in re.findall(r'^\s*#\s*include\s*["<]([^">]+)[">]', text, re.M):
                for q in self.resolve(p, inc) + self._by_base_all.get(base_of(inc), []):
                    if q in targets:
                        return True
                    if q not in seen:
                        seen.add(q)
                        todo.append(q)
        return False

    def reach(self, path: str) -> set:
        seen, todo = {path}, [path]
        while todo:
            p = todo.pop()
            if ext_of(p) not in C_EXT:
                continue
            scan = self.proj.cscan(p)
            if not scan:
                continue
            for inc in scan.includes:
                for q in self.resolve(p, inc):
                    if q not in seen:
                        seen.add(q)
                        todo.append(q)
        return seen


# ============================================================================================ 1. hook links
def call_regex(extra: set) -> re.Pattern:
    more = "".join("|" + re.escape(n) for n in sorted(extra))
    return re.compile(r"(?<![\w$])(?P<q>(?:::)?(?:[A-Za-z_]\w*(?:<[^<>()]*>)?\s*::\s*)*)"
                      r"(?P<n>(?:nr_)?[Ss]tealth\w*" + more + r")\s*\(")


@dataclass
class Site:
    host: str
    line: int
    name: str
    qual: list
    member: bool
    kind: str            # call | decl | skip
    argc: int | None
    off: int


def collect_sites(proj: Project, host: str, rx) -> list:
    """The calls of ours the head adds to a Mozilla file, and (as kind decl) the declarations of ours it adds."""
    text = proj.read(host)
    if text is None:
        return []
    added = proj.added_lines(host)
    if not any(rx.search(t) for _, t in added):
        return []
    scan = proj.cscan(host)
    c = scan.clean
    out = []
    for ln, _ in added:
        a, b = scan.offset_of(ln)
        for m in rx.finditer(c, a, b):
            off, qs = m.start("n"), m.start()
            k = qs - 1
            while k >= 0 and c[k] in " \t\n":
                k -= 1
            member = k >= 0 and (c[k] == "." or (k >= 1 and c[k - 1:k + 1] == "->"))
            prefix = scan.prefix_at(qs)
            po = c.find("(", off)
            pc = balanced(c, po)
            argc = None if pc is None else len(split_args(c[po + 1:pc]))
            if scan.body_at(off) is None:
                kind = "skip" if "=" in re.sub(r"[=!<>]=", "", prefix) else "decl"
            else:
                p = prefix.strip()
                words = re.findall(r"\w+", p)
                vardecl = (bool(words) and not member and words[-1] not in KEYWORDS
                           and re.fullmatch(r"[\w:<>,\s*&]+", p) is not None)
                kind = "skip" if vardecl else "call"
            out.append(Site(host, ln, m.group("n"), split_qual(m.group("q")), member, kind, argc, off))
    return out


def _namespace_resolves(decl_scope: list, qual: list, scan: CppScan, off: int) -> bool:
    """Can `qual::name` written at off reach a declaration whose scope is decl_scope?"""
    absolute = qual[:1] == ["::"]
    q = [x for x in qual if x != "::"]
    if q and q[0] in scan.aliases:
        q = scan.aliases[q[0]] + q[1:]
    if absolute:
        return decl_scope == q
    enclosing = scan.namespaces_at(off) + scan.enclosing_qualifier(off)
    cands = [enclosing[:i] for i in range(len(enclosing), -1, -1)]
    for uo, u in scan.usings:
        if uo < off:
            cands.append(u)
            cands += [enclosing[:i] + u for i in range(len(enclosing), -1, -1)]
    return any(s + q == decl_scope for s in cands)


def check_hook_links(proj: Project) -> list:
    out = []
    extra = proj.own_function_names()
    rx = call_regex(extra)
    hosts = [p for p in proj.mozilla if proj.in_scope(p)]
    sites = []
    graph = IncludeGraph(proj)
    c_hosts = [p for p in hosts if ext_of(p) in C_EXT]
    js_hosts = [p for p in hosts if ext_of(p) in JS_EXT]
    for p in c_hosts:
        for s in collect_sites(proj, p, rx):
            sites.append(s)
    calls = [s for s in sites if s.kind == "call"]
    proj.stats[1] = "%d calls and %d declarations of ours in %d host files" % (
        len(calls), sum(1 for s in sites if s.kind == "decl"), len({s.host for s in sites}))
    # the declarations the head adds to Mozilla files count as declarations of ours
    names = {s.name for s in sites}
    idx = DeclIndex(proj, names)
    for p in c_hosts:
        lines = {ln for ln, _ in proj.added_lines(p)}
        if any(s.host == p and s.kind == "decl" for s in sites):
            scan = proj.cscan(p)
            for d in find_decls(scan, {s.name for s in sites if s.host == p and s.kind == "decl"}, only_lines=lines):
                idx.add(d)
    builds = BuildIndex(proj)
    seen = set()
    for s in calls:
        key = (s.host, s.name, s.line)
        if key in seen:
            continue
        seen.add(key)
        out += _link_one(proj, idx, graph, builds, s)
    out += _check_added_includes(proj, c_hosts, graph)
    out += _check_js_links(proj, js_hosts, extra)
    return out


def _link_one(proj, idx, graph, builds, s: Site) -> list:
    out = []
    where = "%s:%d" % (s.host, s.line)
    decls = idx.get(s.name)
    funcs = [d for d in decls if d.kind == "func"]
    classes = [d for d in decls if d.kind in ("class", "macro")]
    declarations = [d for d in funcs if not d.qual or not d.is_def or d.file == s.host]
    if not decls:
        out.append(Finding.failed(1, fail(where, "%s is called and no declaration of it exists in a header or source of ours" % s.name,
                           "declare it in a header of ours and include the header in the host file, or fix the name", RULE_LINK)))
        return out
    if classes and not funcs:
        return out                      # a class or macro of that name: constructor or expansion, not checked further
    if not declarations:
        out.append(Finding.failed(1, fail(where, "%s has a definition (%s) and no declaration: Mozilla's file cannot see it" % (s.name, os_path(funcs[0])),
                           "declare it in a header of ours and include the header in the host file", RULE_LINK)))
        return out
    # (b) the host reaches a declaration (a member call reaches its class through the object)
    if not s.member:
        files = sorted({d.file for d in declarations})
        if s.host not in files:
            if not graph.reaches(s.host, files):
                out.append(Finding.failed(1, fail(where, "%s is declared in %s and the host file does not include it (directly, or through a header it includes)"
                                   % (s.name, ", ".join(files)),
                                   'add `#include "%s"  // STEALTH-HOOK(<folder>)` to the host file' % base_of(files[0]), RULE_LINK)))
    # (c) a definition, built
    defs = [d for d in funcs if d.is_def]
    if not defs:
        out.append(Finding.failed(1, fail(where, "%s has a declaration but no body in a file of ours" % s.name,
                           "write the body in a .cpp of ours or inline in its header", RULE_LINK)))
    else:
        ok = False
        unbuilt = []
        for d in defs:
            if d.file == s.host or ext_of(d.file) in HEADER_EXT or d.file in proj.mozilla:
                ok = True
            elif ext_of(d.file) in C_SOURCE_EXT:
                if builds.compiled(d.file):
                    ok = True
                else:
                    unbuilt.append(d.file)
            else:
                ok = True
        if not ok:
            out.append(Finding.failed(1, fail(where, "%s is defined only in %s, which no moz.build names" % (s.name, ", ".join(sorted(set(unbuilt)))),
                               "add the file to SOURCES or UNIFIED_SOURCES of its directory's moz.build", RULE_LINK)))
    # (d) the argument count
    if s.argc is None:
        out.append(Finding(WARN, 1, where, "the arguments of %s do not close (unbalanced parentheses in the text)" % s.name))
    elif funcs:
        argc = 0 if s.argc == 1 and _empty_args(proj, s) else s.argc
        okc = any(d.nmin <= argc and (d.nmax is None or argc <= d.nmax) for d in funcs)
        if not okc:
            sig = "; ".join(sorted({"%s takes %s" % (os_path(d), _rng(d)) for d in funcs}))
            out.append(Finding.failed(1, fail(where, "%s is called with %d argument(s) and no declaration takes that many (%s)" % (s.name, argc, sig),
                               "fix the call or the declaration", RULE_LINK)))
    # (e) the namespace
    if not s.member and funcs:
        scan = proj.cscan(s.host)
        dscopes = [d.scope for d in declarations if not d.qual] or [d.scope for d in funcs]
        if not any(_namespace_resolves(sc, s.qual, scan, s.off) for sc in dscopes):
            adl = not s.qual and _args_may_adl(proj, s)
            where_decl = "::".join(dscopes[0]) or "the global namespace"
            if adl:
                out.append(Finding(WARN, 1, where, "%s lives in %s, which the call site neither names, encloses nor opens; argument-dependent lookup may still find it"
                                   % (s.name, where_decl)))
            else:
                out.append(Finding.failed(1, fail(where, "%s lives in %s, which the call site neither names, encloses nor opens with `using`" % (s.name, where_decl),
                                   "qualify the call (%s::%s) or open the namespace" % (where_decl, s.name), RULE_LINK)))
    return out


def os_path(d: Decl) -> str:
    return "%s:%d" % (d.file, d.line)


def _rng(d: Decl) -> str:
    if d.nmax is None:
        return "%d or more" % d.nmin
    return str(d.nmin) if d.nmin == d.nmax else "%d to %d" % (d.nmin, d.nmax)


def _args_text(proj: Project, s: Site) -> str:
    scan = proj.cscan(s.host)
    po = scan.clean.find("(", s.off)
    pc = balanced(scan.clean, po)
    return "" if pc is None else scan.clean[po + 1:pc]


def _empty_args(proj: Project, s: Site) -> bool:
    return not _args_text(proj, s).strip()


def _args_may_adl(proj: Project, s: Site) -> bool:
    """Argument-dependent lookup can find a function in the namespace of an argument's class: only when some
    argument names something (a variable, a call), not when they are all literals."""
    t = re.sub(r"\b(?:true|false|nullptr|NULL|sizeof|static_cast|reinterpret_cast|int|long|float|double|char|bool)\b", " ", _args_text(proj, s))
    t = re.sub(r"\b\d[\w.']*", " ", t)
    return re.search(r"[A-Za-z_]", t) is not None


def _check_added_includes(proj: Project, hosts: list, graph: IncludeGraph) -> list:
    """An include of ours the head adds to a Mozilla file must name a header that exists in the head."""
    out = []
    for p in hosts:
        for ln, t in proj.added_lines(p):
            m = re.match(r'^\s*#\s*include\s*"([^"]+)"', t)
            if not m:
                continue
            inc = m.group(1)
            if not re.match(r"(?:nr_)?[Ss]tealth|Test[Ss]tealth", base_of(inc)) and base_of(inc) not in graph.by_base:
                continue
            if not graph.resolve(p, inc) and not proj.head.exists(inc):
                out.append(Finding.failed(1, fail("%s:%d" % (p, ln), 'the added include "%s" names no file of ours in the head' % inc,
                                   "add the header or fix the include path", RULE_LINK)))
    return out


def _check_js_links(proj: Project, hosts: list, extra: set) -> list:
    out = []
    rx = re.compile(r"(?<![\w$.])(?P<n>(?:[Ss]tealth\w*%s))\s*\(" % "".join("|" + re.escape(n) for n in sorted(extra)))
    rxm = re.compile(r"(?<![\w$])(?:\w+\s*\.\s*)+(?P<n>[Ss]tealth\w*)\s*\(")
    own_js = [p for p in proj.own if ext_of(p) in JS_EXT]
    for p in hosts:
        text = proj.read(p)
        if text is None:
            continue
        clean = blank_js(text)
        ls = line_starts(text)
        for ln, raw in proj.added_lines(p):
            if not re.search(r"[Ss]tealth", raw):
                continue
            a = ls[ln - 1] if ln - 1 < len(ls) else len(clean)
            b = ls[ln] if ln < len(ls) else len(clean)
            for m in rx.finditer(clean, a, b):
                n = m.group("n")
                where = "%s:%d" % (p, ln)
                prefix = clean[max(0, clean.rfind("\n", 0, m.start()) + 1):m.start()]
                if re.search(r"\bfunction\s*\*?\s*$", prefix):
                    continue
                po = m.end() - 1
                pc = balanced(clean, po)
                argc = None if pc is None else len(split_args(clean[po + 1:pc]))
                decls = [d for q in own_js for d in js_decls(q, proj.read(q) or "", {n})]
                local = js_decls(p, text, {n})
                imported = re.search(r"(?<![\w$])%s\b(?!\s*\()" % re.escape(n), re.sub(r"\n", " ", clean[:a] + " " + clean[b:])) is not None
                if not decls and not local:
                    out.append(Finding.failed(1, fail(where, "%s is called and no module of ours declares it" % n, "declare and export it in a module of ours", RULE_LINK)))
                    continue
                if not local and not imported:
                    out.append(Finding.failed(1, fail(where, "%s is called and the host module neither imports nor declares it" % n,
                                       "import it (import { %s } or ChromeUtils.importESModule) in the host module" % n, RULE_LINK)))
                allds = decls + local
                if argc is not None and not any(d.kind == "class" or (d.nmin <= argc and (d.nmax is None or argc <= d.nmax)) for d in allds):
                    out.append(Finding.failed(1, fail(where, "%s is called with %d argument(s) and no declaration takes that many" % (n, argc),
                                       "fix the call or the declaration", RULE_LINK)))
            for m in rxm.finditer(clean, a, b):
                n = m.group("n")
                if not any(js_decls(q, proj.read(q) or "", {n}) for q in own_js):
                    out.append(Finding(WARN, 1, "%s:%d" % (p, ln), "%s is called as a member and no module of ours declares a function of that name" % n))
    return out


# ============================================================================================ 2. rename consistency
def _norm_params(params: str) -> tuple:
    """(full, types only) of a parameter list: whitespace squeezed, defaults dropped; the second without the names."""
    full, types = [], []
    for p in split_args(params):
        d = p
        k = _default_at(p)
        if k is not None:
            d = p[:k]
        d = re.sub(r"\s+", " ", d).strip()
        d = re.sub(r"\s*([*&,<>:])\s*", r"\1", d)
        full.append(d)
        m = re.match(r"^(.*?[\w>*&\]])\s*(?<![*&:])\b(\w+)$", d) if d else None
        t = d
        if m and m.group(2) not in ("int", "char", "long", "short", "bool", "float", "double", "void", "unsigned",
                                    "signed", "auto", "const", "size_t", "string") and m.group(1).strip() not in ("unsigned", "signed", "const", "struct", "class", "enum"):
            t = m.group(1).strip()
        types.append(t)
    if full == ["void"]:
        full, types = [], []
    return tuple(full), tuple(types)


def _default_at(p: str):
    d = 0
    for i, c in enumerate(p):
        if c in "([{<":
            d += 1
        elif c in ")]}>":
            d -= 1
        elif c == "=" and d == 0 and p[i - 1:i + 1] not in ("==", "<=", ">=", "!=") and p[i + 1:i + 2] != "=":
            return i
    return None


def _tail_flags(tail: str) -> set:
    return {w for w in re.findall(r"\bconst\b|\bnoexcept\b|\boverride\b|&&|&", tail) if w}


def _params_same(a: Decl, b: Decl) -> bool:
    fa, ta = _norm_params(a.params)
    fb, tb = _norm_params(b.params)
    if not (fa == fb or ta == tb):
        return False
    ka, kb = _tail_flags(a.tail), _tail_flags(b.tail)
    if a.is_def or b.is_def:
        ka.discard("override")
        kb.discard("override")
    return ka == kb


def check_rename(proj: Project) -> list:
    out = []
    renamed = proj.renamed_names()
    hosts = [p for p in proj.mozilla if proj.in_scope(p) and ext_of(p) in C_EXT]
    rx = re.compile(r"(?<![\w.])(?P<q>(?:(?:::)?\w+(?:<[^<>;{}()]*>)?\s*::\s*)*)(?P<n>\w+_Mozilla%s)\s*\(" %
                    "".join("|" + re.escape(n) for n in sorted(renamed)))
    defs, calls, decls = [], [], []
    allow = {(e.get("file"), hc.norm(e.get("line", ""))) for e in proj.hook_entries() if e.get("calls_mozilla")}
    for p in hosts:
        added = proj.added_lines(p)
        if not any(rx.search(t) for _, t in added):
            continue
        scan = proj.cscan(p)
        c = scan.clean
        lines = dict(added)
        for ln, _ in added:
            a, b = scan.offset_of(ln)
            for m in rx.finditer(c, a, b):
                off = m.start("n")
                k = m.start() - 1
                while k >= 0 and c[k] in " \t\n":
                    k -= 1
                if (k >= 0 and c[k] == ".") or (k >= 1 and c[k - 1:k + 1] == "->"):
                    calls.append((p, ln, m.group("n"), lines[ln]))
                    continue
                if scan.body_at(off):
                    calls.append((p, ln, m.group("n"), lines[ln]))
                    continue
                d = _decl_at(scan, m.group("q"), m.group("n"), off)
                if d is None:
                    continue
                (defs if d.is_def else decls).append(d)
    # direct callers in Mozilla files
    for p, ln, n, text in calls:
        if (p, hc.norm(text)) in allow:
            continue
        out.append(Finding.failed(2, fail("%s:%d" % (p, ln), "%s, the renamed body of a Mozilla function, is called from a Mozilla file" % n,
                           "call the original name (ours wraps it), or record the exception in HOOKS.json (`calls_mozilla`)", RULE_LINK)))
    own_index = DeclIndex(proj, {d.name[:-len("_Mozilla")] if d.name.endswith("_Mozilla") else d.name for d in defs + decls})
    headers = [q for q in proj.mozilla if ext_of(q) in HEADER_EXT]
    for d in defs:
        orig = d.name[:-len("_Mozilla")] if d.name.endswith("_Mozilla") else d.name
        where = "%s:%d" % (d.file, d.line)
        cls = d.qual[-1] if d.qual else None
        # (a) the declaration in the class header is renamed too
        if cls:
            found = False
            for hp in headers:
                scan = proj.cscan(hp)
                if scan and d.name in scan.clean:
                    for hd in find_decls(scan, {d.name}):
                        if hd.scope and hd.scope[-1] == cls:
                            found = True
            if not found:
                out.append(Finding.failed(2, fail(where, "%s::%s is defined and no changed Mozilla header declares %s in class %s" % (cls, d.name, d.name, cls),
                                   "rename the declaration in the class header too (and declare %s there once, for ours)" % orig, RULE_LINK)))
        # (b) ours defines the original name with the same parameters
        cands = [x for x in own_index.get(orig) if x.kind == "func" and (not cls or (x.qual and x.qual[-1] == cls) or (x.scope and x.scope[-1] == cls))
                 and x.file not in proj.mozilla]
        if not cands:
            out.append(Finding.failed(2, fail(where, "%s is renamed %s and no file of ours defines %s%s" % (orig, d.name, (cls + "::") if cls else "", orig),
                               "define %s in a file of ours with the parameters of the Mozilla body" % orig, RULE_LINK)))
        elif not any(_params_same(d, x) for x in cands):
            out.append(Finding.failed(2, fail(where, "%s(%s)%s differs from ours %s(%s)%s (%s)" % (
                d.name, re.sub(r"\s+", " ", d.params).strip(), (" " + d.tail) if d.tail else "", orig,
                re.sub(r"\s+", " ", cands[0].params).strip(), (" " + cands[0].tail) if cands[0].tail else "", os_path(cands[0])),
                "make the parameter list and the trailing const/noexcept of ours equal to Mozilla's", RULE_LINK)))
    return out


# ============================================================================================ 3. Mozilla tokens
def _exception_approved(entry: dict) -> bool:
    """The pm approved the exception of a HOOKS.json entry: the hand field `pm` of the contract (G35), or the pm named in the reason."""
    return entry.get("pm") == hc.PM_APPROVED or bool(re.search(r"\bpm\b", entry.get("exception", ""), re.I))


def _code_norm(line: str) -> str:
    code, mk, _ = hc.marker_split(line)
    return hc.norm(code if mk is not None else line)


def mozilla_line_changes(proj: Project) -> list:
    """Every Mozilla line the head rewrites or removes: dicts (file, old_line, text, allowed, why)."""
    proj._load()
    # the contract's own reading of the head's diff gives the form of each rewrite
    allowed: dict = {}
    for p in proj.mozilla:
        f = proj._patch.get(p)
        if not f:
            continue
        text = "diff --git a/%s b/%s\n--- a/%s\n+++ b/%s\n" % (p, p, p, p)
        for h in f["hunks"]:
            text += "@@ -%d,%d +%d,%d @@ %s\n" % (h["old_start"], h["old_len"], h["new_start"], h["new_len"], h["section"])
            text += "".join("%s%s\n" % (t, x) for t, x in h["lines"])
        try:
            hooks, _ = hc.analyse_patch("head", text)
        except Exception:                                    # the contract's parser failing is not a finding of ours
            continue
        for hk in hooks:
            if hk.kind == "rewrite" and hk.form in hc.REWRITE_FORMS and hk.removed:
                for r in hk.removed.split("\n"):
                    allowed[(p, hc.norm(r))] = hk.form
    recorded: dict = {}
    exceptions: dict = {}                                    # (file, line) -> the entry: an `excepted` entry is one, with its reason (G63)
    for e in proj.hook_entries():
        for r in (e.get("removed", "") or "").split("\n"):  # an entry may remove several lines; each is looked up alone
            key = (e.get("file"), hc.norm(r))
            if not key[1]:
                continue
            if e.get("kind") == "rewrite" and e.get("form") in hc.REWRITE_FORMS:
                recorded[key] = e["form"]
            if e.get("exception"):
                exceptions[key] = e
    out = []
    for p in proj.mozilla:
        for h in proj.hunks(p):
            rem = [x for t, x in h["lines"] if t == "-"]
            add = [x for t, x in h["lines"] if t == "+"]
            if not rem:
                continue
            rn, an = [_code_norm(x) for x in rem], [_code_norm(x) for x in add]
            sm = difflib.SequenceMatcher(None, rn, an, autojunk=False)
            kept = set()
            for tag, i1, i2, _, _ in sm.get_opcodes():
                if tag == "equal":
                    kept.update(range(i1, i2))
            for i, x in enumerate(rem):
                if i in kept:
                    continue
                key = (p, hc.norm(x))
                why = ""
                form = ""
                if key in allowed or key in recorded:
                    form, why = recorded.get(key) or allowed[key], "form"
                elif key in exceptions:
                    form, why = "exception", "exception"
                ex = exceptions.get(key) or {}
                out.append({"file": p, "old_line": h["old_start"] + i, "text": x.strip(), "allowed": why,
                            "form": form, "exception": ex.get("exception", ""), "approved": bool(ex) and _exception_approved(ex)})
    for p in proj.deleted:
        if not proj.in_scope(p):
            continue
        t = proj.tag.read(p) or ""
        n = t.count("\n") + (1 if t and not t.endswith("\n") else 0)
        ex = {(e.get("file")): e for e in proj.hook_entries() if e.get("exception") and e.get("kind") in ("file", "delete")}
        out.append({"file": p, "old_line": 1, "text": "<whole file deleted: %d lines>" % n, "allowed": "exception" if p in ex else "",
                    "form": "exception" if p in ex else "", "exception": ex[p]["exception"] if p in ex else "", "lines": n,
                    "approved": p in ex and _exception_approved(ex[p])})
    skipped = proj.backport_files()
    proj.stats[3] = "%d Mozilla files of backport folders left out" % len(skipped & set(proj.mozilla + proj.deleted)) if skipped else ""
    return [o for o in out if proj.in_scope(o["file"]) and o["file"] not in skipped]


def check_mozilla_tokens(proj: Project):
    """-> (findings, changes): the findings for the lines no form or exception covers, and every line changed."""
    changes = mozilla_line_changes(proj)
    out = []
    for c in changes:
        if c["allowed"] == "form":
            continue
        where = "%s:%d" % (c["file"], c["old_line"])
        if c["allowed"] == "exception":
            if not c["approved"]:
                out.append(Finding.failed(3, fail(where, "the exception on this line does not say the pm approved it (`%s`)" % c["exception"],
                                   "write the approval into the `exception` field of HOOKS.json", RULE_ADD)))
            continue
        out.append(Finding.failed(3, fail(where, "Mozilla line changed or removed: %s" % c["text"],
                           "keep Mozilla's line as it is and put the hook beside it (%s), or record an exception with the pm's approval"
                           % ", ".join(hc.REWRITE_FORMS), RULE_ADD)))
    return out, changes


# ============================================================================================ 4. equivalence
_C_FAMILY = {"cpp", "cc", "cxx", "c", "h", "hpp", "mm", "m", "js", "mjs", "jsm", "jsx", "ts", "java", "kt", "idl", "ipdl",
             "ipdlh", "webidl", "css", "glsl", "vert", "frag", "comp", "go", "swift", "rs"}
_HASH_FAMILY = {"py", "build", "mozbuild", "toml", "yaml", "yml", "sh", "cfg", "conf", "gitignore", "mozconfig", "in",
                "ini", "mk", "cmake", "configure", "gyp", "gypi", "list", "inc"}
_TOK_C = re.compile(r'''(?P<c>//[^\n]*|/\*.*?\*/)|(?P<s>(?:u8|u|U|L)?R"(?P<d>[^()\\\s]{0,16})\(.*?\)(?P=d)"|"(?:\\.|[^"\\\n])*"'''
                    r"""|'(?:\\[^\n]{1,8}?|[^'\\\n])'|`(?:\\.|[^`\\])*`)|(?P<w>[A-Za-z_$][\w$]*|\d[\w.]*)|(?P<o>\S)""", re.S)
_TOK_HASH = re.compile(r'''(?P<c>\#[^\n]*)|(?P<s>\'\'\'.*?\'\'\'|""".*?"""|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*')|(?P<w>[A-Za-z_$][\w$]*|\d[\w.]*)|(?P<o>\S)''', re.S)
_INC_C = re.compile(r"^[ \t]*#[ \t]*(?:include|import)\b[^\n]*$", re.M)
_INC_JS = re.compile(r"^[ \t]*import\b[^;]*?\bfrom\s*[\"'][^\"']+[\"'][ \t]*;?|^[ \t]*import[ \t]*[\"'][^\"']+[\"][ \t]*;?|^[^\n]*ChromeUtils\.(?:importESModule|import)\([^\n]*$", re.M)
_INC_RS = re.compile(r"^[ \t]*(?:pub(?:\([^)]*\))?[ \t]+)?(?:use[ \t][^;]*|mod[ \t]+\w+[ \t]*|extern[ \t]+crate[ \t]+[^;]*);", re.M)
_INC_PY = re.compile(r"^[ \t]*(?:import|from)[ \t]+[^\n]*$", re.M)


def family(path: str) -> str:
    e = ext_of(path)
    if base_of(path) == "moz.build":
        return "hash"
    if e in _C_FAMILY:
        return "c"
    if e in _HASH_FAMILY:
        return "hash"
    return "words"


def tokens(path: str, text: str, drop_includes: bool = False) -> list:
    fam, e = family(path), ext_of(path)
    if drop_includes:
        if e in ("js", "mjs", "jsm", "jsx", "ts"):
            text = _INC_JS.sub("", text)
        elif e == "rs":
            text = _INC_RS.sub("", text)
        elif e == "py":
            text = _INC_PY.sub("", text)
        elif fam == "c":
            text = _INC_C.sub("", text)
    if fam == "words":
        return text.split()
    rx = _TOK_C if fam == "c" else _TOK_HASH
    return [m.group(0) for m in rx.finditer(text) if m.lastgroup not in ("c", "d")]


def classify_pair(path: str, a: str | None, b: str | None) -> dict:
    """The class of one file's change between two trees."""
    if a is None:
        return {"file": path, "class": "added", "runs": 0, "tokens": len(tokens(path, b or ""))}
    if b is None:
        return {"file": path, "class": "removed", "runs": 0, "tokens": len(tokens(path, a))}
    if "\0" in a or "\0" in b:
        return {"file": path, "class": "changed", "runs": 1, "tokens": 0, "binary": True}
    ta, tb = tokens(path, a), tokens(path, b)
    if ta == tb:
        return {"file": path, "class": "identical", "runs": 0, "tokens": len(tb)}
    if tokens(path, a, True) == tokens(path, b, True):
        return {"file": path, "class": "include-order", "runs": 0, "tokens": len(tb)}
    i = 0
    while i < len(ta) and i < len(tb) and ta[i] == tb[i]:
        i += 1
    j = 0
    while j < len(ta) - i and j < len(tb) - i and ta[-1 - j] == tb[-1 - j]:
        j += 1
    sa, sb = ta[i:len(ta) - j], tb[i:len(tb) - j]
    if len(sa) * len(sb) > 4_000_000:
        runs = 1
    else:
        runs = sum(1 for t, *_ in difflib.SequenceMatcher(None, sa, sb, autojunk=False).get_opcodes() if t != "equal")
    return {"file": path, "class": "changed", "runs": max(runs, 1), "tokens": len(tb)}


def check_equivalence(proj: Project) -> list:
    """Per file that differs between base and head: its class. Needs proj.base."""
    status, _ = diff_trees(proj.base, proj.head)
    tag_has = lambda p: proj.tag.exists(p)       # noqa: E731
    rows = []
    for p in sorted(status):
        if not proj.in_scope(p) or proj.closed_skip(p):
            continue
        a, b = proj.base.read(p), proj.head.read(p)
        if (a is not None and b is not None) and (proj.base.read_bytes(p) is None or proj.head.read_bytes(p) is None):
            continue
        row = classify_pair(p, a, b)
        row["owner"] = "mozilla" if tag_has(p) else "ours"
        row["status"] = status[p]
        rows.append(row)
    return rows


# ============================================================================================ 5. restored files
_IDENT = re.compile(r"[A-Za-z_]\w{3,}")


OURS_NAME = re.compile(r"^(?:Stealth|stealth_|nr_stealth_)")


def check_restored(proj: Project) -> list:
    """A Mozilla file the base changed and the head leaves alone is the tag's, byte for byte; and nothing in the
    head uses a name only the old hunk of that file introduced."""
    out = []
    status, patch = diff_trees(proj.tag, proj.base)
    base_patch = {f["file"]: f for f in hc.parse_patch(patch)}
    restored = [p for p, s in sorted(status.items())
                if s in ("M", "D") and proj.in_scope(p) and proj.head.read_bytes(p) == proj.tag.read_bytes(p)]
    introduced: dict = {}
    for p in restored:
        have = set(_IDENT.findall(proj.tag.read(p) or ""))
        names = set()
        for h in (base_patch.get(p) or {"hunks": []})["hunks"]:
            for t, x in h["lines"]:
                if t == "+":
                    names.update(_IDENT.findall(blank_for(p, x)))
        for n in names - have:
            introduced.setdefault(n, []).append(p)
    proj.stats[5] = "%d restored files, %d names their old hunks introduced" % (len(restored), len(introduced))
    if not introduced:
        return out
    names = set(introduced)
    texts = {}
    for q in list(proj.own) + list(proj.mozilla):
        if q in restored or ext_of(q) not in C_EXT | JS_EXT | RS_EXT:
            continue
        t = proj.read(q)
        if t:
            texts[q] = blank_for(q, t)
    uses: dict = {}
    for q, t in texts.items():
        for n in set(_IDENT.findall(t)) & names:
            uses.setdefault(n, []).append(q)
    # Only names of ours: Stealth-named, or in no line of Mozilla's tag (a name the tag already contains, such as
    # nsPresContext or CanvasUtils, is Mozilla's whatever the old hunk of the restored file did with it).
    maybe = {n for n in uses if not OURS_NAME.match(n)}
    for n in proj.tag.contains_names(maybe):
        del uses[n]
    own = set(proj.own)
    idls = [blank_for(q, t) for q in list(proj.own) + list(proj.mozilla)
            if q not in restored and ext_of(q) in IDL_EXT and (t := proj.read(q))]
    # A script of ours that is not a test can also bring a name to life: a test only fakes what the product is meant to have.
    scripts = [t for q, t in texts.items() if q in own and ext_of(q) in JS_EXT and not {"test", "tests"} & set(q.split("/")[:-1])]
    for n, files in sorted(uses.items()):
        pat = re.compile(r"\b(?:class|struct|enum|union|namespace|using|typedef)\s+(?:\w+\s+)*%(n)s\b|#\s*define\s+%(n)s\b|"
                         r"(?:^|[\s*&>~:])%(n)s\s*\([^;{}]*\)\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?[;{]|"
                         r"[\w>*&]\s+%(n)s\s*(?:=[^=]|;|\[|\{)|\b(?:function|const|let|var|fn)\s+%(n)s\b" % {"n": re.escape(n)}, re.M)
        idl = re.compile(r"\b(?:interface|dictionary|enum|callback|namespace)\s+(?:(?:interface|mixin)\s+)?%(n)s\b(?=\s*[:{=])|"
                         r"\battribute\s+[^;()]*?\b%(n)s\s*;" % {"n": re.escape(n)})
        # A field of our own messages: an object key given a number, which only a literal that builds an object can do (a destructuring
        # cannot bind to a number, and `{name: x.name}` only passes on what somebody else wrote). It gives a name to scripts, never to C++.
        made = re.compile(r"[{,]\s*%(n)s\s*:\s*-?\d" % {"n": re.escape(n)})
        if any(idl.search(t) for t in idls) or all(ext_of(q) in JS_EXT for q in files) and any(made.search(t) for t in scripts):
            continue
        if any(pat.search(texts[q]) for q in files):
            continue                      # a file of the head defines it (a file of ours, or a line of ours in a Mozilla file: a
                                          # member or a local a hook declares; the tag has no such name): the old hunk's declaration
                                          # is no longer needed
        for q in files:
            out.append(Finding.failed(5, fail(q, "uses `%s`, which only the old hunk of %s introduced; that file is the tag's again and no file of ours defines `%s`"
                               % (n, ", ".join(introduced[n]), n),
                               "define it in a file of ours, or remove the use", RULE_ADD)))
    return out


# ============================================================================================ 6. our files

#: The files of media/ffvpx that are byte for byte FFmpeg's: one "sha256, path, path in FFmpeg" per line (rule G19).
FFMPEG_UNCHANGED_LIST = "media/ffvpx/stealth_ffmpeg_sources.sha256"


def unchanged_ffmpeg_files(tree: Tree) -> set:
    """The paths FFMPEG_UNCHANGED_LIST names whose bytes have, now, the sha256 it writes: the list alone is not trusted."""
    out = set()
    for line in (tree.read(FFMPEG_UNCHANGED_LIST) or "").splitlines():
        cells = line.split()
        if len(cells) != 3 or line.startswith("#"):
            continue
        data = tree.read_bytes(cells[1])
        if data is not None and hashlib.sha256(data).hexdigest() == cells[0]:
            out.add(cells[1])
    return out

def check_our_files(proj: Project, tree_path: str | None = None) -> list:
    out = []
    builds = BuildIndex(proj)
    own = [p for p in proj.own]
    for p in own:
        if not proj.in_scope(p):
            continue
        e = ext_of(p)
        parts = p.split("/")
        if parts[0] in ("scripts", ".github", "tools"):       # CI and repository tooling: run by scripts, not by the build
            continue
        in_tests = any(x in ("tests", "test", "gtest", "testing") for x in parts[:-1])
        if e in C_SOURCE_EXT:
            if not builds.compiled(p):
                out.append(Finding.failed(6, fail(p, "no moz.build names this source and nothing of ours #includes it", "add it to SOURCES or UNIFIED_SOURCES in the moz.build of its directory", RULE_OWN)))
        elif e == "rs":
            if base_of(p) in ("lib.rs", "main.rs", "build.rs") or builds.named_by(p):
                continue
            stem = base_of(p)[:-3]
            sibs = [(dir_of(p) + "/" + n) for n in proj.head.listdir(dir_of(p)) if n.endswith(".rs") and n != base_of(p)]
            parent_mod = (dir_of(p) + ".rs") if dir_of(p) else ""
            cands = sibs + ([parent_mod] if parent_mod else [])
            if not any(re.search(r"\bmod\s+%s\s*;" % re.escape(stem), blank_for(q, proj.read(q) or "")) for q in cands):
                out.append(Finding.failed(6, fail(p, "no `mod %s;` in a file next to it and no moz.build names it" % stem, "declare the module in lib.rs or mod.rs", RULE_OWN)))
        elif e in ("mjs", "js", "jsm", "jsx"):
            if in_tests or base_of(p).endswith((".test.mjs", ".test.js")):
                continue
            if not builds.compiled(p):
                out.append(Finding.failed(6, fail(p, "no moz.build or jar.mn ships this module and no file #includes it", "list it in EXTRA_JS_MODULES, FINAL_TARGET_FILES or the jar.mn of its directory", RULE_OWN)))
    # rule G19: no two files of ours share a basename
    by: dict = {}
    for p in own:
        if ext_of(p) in C_EXT | JS_EXT | RS_EXT and base_of(p) not in ("lib.rs", "mod.rs", "main.rs", "build.rs"):
            by.setdefault(base_of(p), []).append(p)
    ffmpeg = unchanged_ffmpeg_files(proj.head)
    for b, ps in sorted(by.items()):
        if len(ps) > 1 and any(proj.in_scope(p) for p in ps) and not all(p in ffmpeg for p in ps):
            ps = sorted(ps, key=lambda p: p not in ffmpeg)     # the file the message keeps is FFmpeg's, when there is one
            out.append(Finding.failed(6, fail(ps[0], "rule G19: %d files of ours are named %s (%s)" % (len(ps), b, ", ".join(ps[1:])), "keep %s and rename each of the others (%s): `git mv` the file, under the same src/ directory, to a basename that no other file of ours has "
                 "(its directory's name in front of it), then change the moz.build, jar.mn, `mod` or #include line that names it" % (ps[0], ", ".join(ps[1:])), RULE_OWN)))
    # rule G68 (hook_contract.GETHBFACE_ALLOWED_FILE): a file of ours calls GetHBFace( only in the file that defines StealthHBFace
    for p in own:
        if proj.in_scope(p) and ext_of(p) in C_EXT:
            lines = hc.gethbface_lines(p, blank_for(p, proj.read(p) or ""))
            if lines:
                out.append(Finding.failed(6, fail(p, "rule G68: calls GetHBFace( at line %s; only %s calls it" % (", ".join(map(str, lines)), hc.GETHBFACE_ALLOWED_FILE),
                     "call StealthGetHBFace(<font entry>) instead: its result is held by a named local for as long as the face is used and cannot be turned into a raw hb_face_t* "
                     "from a temporary", RULE_OWN)))
    # the in-tree checker overlaps the build-list part
    if tree_path:
        script = Path(tree_path) / "build" / "stealth_check_build_files.py"
        if script.is_file():
            r = subprocess.run([sys.executable, str(script)], capture_output=True, text=True, cwd=str(tree_path))
            for ln in (r.stdout + r.stderr).splitlines():
                if ln.strip() and r.returncode:
                    out.append(Finding.failed(6, fail("build/stealth_check_build_files.py", ln.strip(),
                                                  "run `python build/stealth_check_build_files.py <the file the line names>` in the Firefox tree and correct that moz.build or *.mozbuild: sort the "
                                                  "list mozbuild wants sorted, name only files that exist, list every Stealth source in a build file, and add chromium-config to the "
                                                  "directory of a source that includes an IPDL header", RULE_OWN)))
    return out


# ============================================================================================ 7. gtest suites
GTEST_RE = re.compile(r"\bTEST(?:_[FP])?\s*\(\s*(\w+)\s*,\s*(\w+)\s*\)")


def check_gtest_suites(proj: Project) -> list:
    """Every gtest suite of ours is in tools/gtest-suites.json of the series (`proj.series`), the list the candidate runs whole (`<Suite>.*`)."""
    listed = hc.gtest_suites(proj.series) if proj.series else None
    if listed is None:
        return [Finding.failed(7, fail("tools/gtest-suites.json", "the list of the gtest suites is missing or is not readable",
                                       "write it: `python tools/engine.py gtest-list --write`", RULE_GTEST))]
    out = []
    suites: dict = {}
    proj.stats[7] = "%d suites listed" % len(listed)
    for p in proj.own:
        if ext_of(p) not in C_EXT or not proj.in_scope(p):
            continue
        t = proj.read(p)
        if not t or "TEST" not in t:
            continue
        for s, n in GTEST_RE.findall(blank(t)):
            suites.setdefault(s, []).append((n, p))
    for s, tests in sorted(suites.items()):
        if s not in listed:
            out.append(Finding.failed(7, fail(tests[0][1], "gtest suite %s (%d tests) is not in tools/gtest-suites.json, so the candidate does not run it" % (s, len(tests)),
                                              "run `python tools/engine.py gtest-list --write` (it lists every suite of the series)", RULE_GTEST)))
    return out


# ============================================================================================ 8. removed lines
def removed_counts(old: Tree, new: Tree) -> dict:
    """{path: number of `-` lines of the diff old -> new}: the lines of a Mozilla file rewritten or removed (a
    deleted file counts all its lines). Files the diff does not remove a line from are left out."""
    out: dict = {}
    if isinstance(old, GitTree) and isinstance(new, GitTree):
        raw = old.git("diff", "--numstat", "--no-renames", "-z", old.ref, new.ref).split(b"\0")
        for rec in raw:
            parts = rec.decode("utf-8", "replace").lstrip("\n").split("\t", 2)
            if len(parts) == 3 and parts[1].isdigit() and int(parts[1]):
                out[parts[2]] = int(parts[1])
        return out
    status, patch = diff_trees(old, new)
    for f in hc.parse_patch(patch):
        n = sum(1 for h in f["hunks"] for t, _ in h["lines"] if t == "-")
        if n:
            out[f["file"]] = n
    for path, st in status.items():
        if st == "D":
            t = old.read(path) or ""
            n = t.count("\n") + (1 if t and not t.endswith("\n") else 0)
            if n:
                out[path] = n
    return out


def removed_rows(proj: Project) -> list:
    """[(file, base, head, replaces)] for every Mozilla file whose count of rewritten or removed lines differs
    between the base and the head, inside the scope of the folders asked for (all files when none)."""
    base = removed_counts(proj.tag, proj.base)
    head = removed_counts(proj.tag, proj.head)
    replaces: dict = {}
    for e in proj.hook_entries():
        if e.get("replaces"):
            replaces.setdefault(e.get("file"), []).extend(_as_list(e["replaces"]))
    rows = []
    for p in sorted(set(base) | set(head)):
        if not proj.in_scope(p) or base.get(p, 0) == head.get(p, 0) or proj.closed_skip(p):
            continue
        rows.append((p, base.get(p, 0), head.get(p, 0), replaces.get(p, [])))
    return rows


def check_removed_lines(proj: Project) -> list:
    out = []
    for p, b, h, rep in removed_rows(proj):
        if h > b and not rep:
            out.append(Finding.failed(8, fail(p, "Mozilla lines rewritten or removed grew: %d on the base, %d on the head" % (b, h),
                               "rewrite no more Mozilla lines than the base does, or record in HOOKS.json the entry of this file with `replaces` listing the hooks one rewritten line stands for", RULE_REMOVED)))
    return out


# ============================================================================================ files of ours and hook lines
def _own_c_files(proj: Project) -> list:
    """The C and C++ files of ours (sources, headers, tests) inside the scope."""
    return [p for p in proj.own if ext_of(p) in C_EXT and proj.in_scope(p)]


def _hook_hosts(proj: Project) -> list:
    """The Mozilla C and C++ files the head changes, inside the scope: the files that carry hook lines."""
    return [p for p in proj.mozilla if proj.in_scope(p) and ext_of(p) in C_EXT]


def _close_of(s: str, open_idx: int):
    """s[open_idx] opens a ( [ or {: the index of its closing character, or None."""
    d = 0
    for j in range(open_idx, len(s)):
        if s[j] in "([{":
            d += 1
        elif s[j] in ")]}":
            d -= 1
            if d == 0:
                return j
    return None


# ============================================================================================ 9. binding headers
BINDING_INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*["<]mozilla/dom/(\w+)Binding\.h[">]')
WEBIDL_LIST = re.compile(r"\b\w*WEBIDL_FILES\s*\+?=\s*\[(.*?)\]", re.S)
# `partial interface X` does not match: `partial` stands where this expects the keyword.
WEBIDL_DECL = re.compile(r"^[ \t]*(?:\[[^\]]*\]\s*)?(?:callback\s+)?(?:interface|dictionary|namespace|enum)\s+(?:mixin\s+)?(\w+)", re.M)


def webidl_stems(proj: Project) -> set:
    """The names X for which the head generates `<X>Binding.h`: every `X.webidl` file, and every name a moz.build lists in a *WEBIDL_FILES
    variable (a generated file has no `.webidl` in the tree)."""
    stems, dirs = set(), {"dom/webidl", "dom/chrome-webidl"}
    for q in proj.head.all_paths():
        if q.endswith(".webidl"):
            stems.add(base_of(q)[:-len(".webidl")])
            dirs.add(dir_of(q))
    for d in sorted(dirs):
        for m in WEBIDL_LIST.finditer(proj.head.read(d + "/moz.build") or ""):
            stems.update(re.sub(r"\.webidl$", "", x) for x in re.findall(r"""["']([\w.]+)["']""", m.group(1)))
    return stems


def webidl_declaring(proj: Project, name: str) -> list:
    """The `.webidl` files of the head that declare `name` as an interface, dictionary, namespace or enum (not as a `partial` one)."""
    out = []
    for q in proj.head.all_paths():
        if q.endswith(".webidl"):
            t = proj.head.read(q) or ""
            if name in t and any(m.group(1) == name for m in WEBIDL_DECL.finditer(t)):
                out.append(q)
    return out


def check_binding_headers(proj: Project) -> list:
    """Check 9: a `mozilla/dom/<X>Binding.h` include of ours or of a hook line names a header the head generates."""
    out, uses = [], []                          # uses: (where, X)
    for p in _own_c_files(proj):
        for i, line in enumerate((proj.read(p) or "").split("\n"), 1):
            m = BINDING_INCLUDE.match(line)
            if m:
                uses.append(("%s:%d" % (p, i), m.group(1)))
    for p in _hook_hosts(proj):
        for ln, t in proj.added_lines(p):
            m = BINDING_INCLUDE.match(t)
            if m:
                uses.append(("%s:%d" % (p, ln), m.group(1)))
    proj.stats[9] = "%d Binding.h includes of ours" % len(uses)
    if not uses:
        return out
    stems = webidl_stems(proj)
    for where, x in uses:
        if x in stems:
            continue
        decl = webidl_declaring(proj, x)
        if decl:
            stem = base_of(decl[0])[:-len(".webidl")]
            fix = "include `mozilla/dom/%sBinding.h`: %s declares %s, and the header of a webidl file holds every binding the file declares" % (stem, base_of(decl[0]), x)
        else:
            fix = ("no .webidl file of the tree declares %s: fix the name, or find the file that declares the interface (grep `interface %s` in the .webidl "
                   "files) and include the Binding.h of that file" % (x, x))
        out.append(Finding.failed(9, fail(where, "`mozilla/dom/%sBinding.h` does not exist: no %s.webidl file of the tree generates it" % (x, x),
                                          fix, RULE_BINDING)))
    return out


# ============================================================================================ 10. this from a const member
PRIMITIVE_TYPES = {"bool", "int", "long", "short", "char", "float", "double", "unsigned", "signed", "size_t", "ssize_t", "uintptr_t", "intptr_t",
                   "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int8_t", "int16_t", "int32_t", "int64_t", "ptrdiff_t", "nsresult"}


def enclosing_member(scan: CppScan, off: int):
    """(name, const, why) of the function whose body holds off, read from the signature before the body. const is True or False, or None when
    the signature cannot be read (why says why)."""
    b = scan.body_at(off)
    if not b:
        return "", None, "the line is not inside a function body"
    sig = _label_re.sub("", scan.clean[scan.stmt_start(b[0]):b[0]]).strip()
    sig = re.sub(r"noexcept\s*\([^()]*\)", "noexcept", sig)
    if "(" not in sig or ")" not in sig:
        return "", None, "the signature before the body is not readable"
    if re.search(r"\]\s*\(", sig):
        return "", None, "the body is a lambda"
    m = re.search(r"\)\s*const\b[^()]*$", sig)
    close = m.start() if m else sig.rfind(")")
    d, j = 0, close
    while j >= 0:                               # back from the closing parenthesis of the parameters to its opening one
        if sig[j] == ")":
            d += 1
        elif sig[j] == "(":
            d -= 1
            if d == 0:
                break
        j -= 1
    nm = re.search(r"([\w:~]+)\s*$", sig[:j]) if j > 0 else None
    return (nm.group(1) if nm else ""), bool(m), ""


def param_takes_const_this(param: str, star: bool) -> str:
    """Can a const `this` (star False) or `*this` (star True) be passed for this parameter? -> 'ok' | 'bad' | 'unknown'."""
    k = _default_at(param)
    t = re.sub(r"\s+", " ", param[:k] if k is not None else param).strip()
    if "<" in t or "..." in t or not t:
        return "unknown"
    if star:
        if "&&" in t or ("*" in t and "&" not in t):
            return "unknown"
        if "&" in t:
            return "ok" if re.search(r"\bconst\b", t.split("&")[0]) else "bad"
        return "ok"                              # by value: a copy
    if "*" in t:
        return "ok" if re.search(r"\bconst\b", t.split("*")[0]) else "bad"
    if "&" in t:
        return "unknown"
    base = re.sub(r"\s*\b\w+$", "", t) if re.search(r"\w\s+\w+$", t) else t      # the type, without the parameter's name
    words = set(re.findall(r"\w+", base)) - {"const", "volatile", "struct", "class", "enum"}
    return "ok" if words and words <= PRIMITIVE_TYPES else "unknown"


def _declared_in_template(proj: Project, d: Decl) -> bool:
    scan = proj.cscan(d.file)
    if scan is None:
        return False
    a, b = scan.offset_of(d.line)
    k = scan.clean.find(d.name, a, b)
    return "template" in scan.prefix_at(k if k >= 0 else a)


def check_const_this(proj: Project) -> list:
    """Check 10: a hook line in a const member function that passes `this` to a function of ours with a non-const pointer or reference there."""
    out, cands = [], []                         # cands: (site, index of the argument, is it *this)
    rx = call_regex(proj.own_function_names())
    for host in _hook_hosts(proj):
        scan = proj.cscan(host)
        seen = set()
        for s in collect_sites(proj, host, rx):
            if s.kind != "call":
                continue
            seen.add(s.line)
            for i, a in enumerate(split_args(_args_text(proj, s))):
                if re.fullmatch(r"(?:\*\s*)?this", a.strip()):
                    cands.append((s, i, a.strip().startswith("*")))
        for ln, raw in proj.added_lines(host):
            if ln not in seen and rx.search(raw) and re.search(r"\bthis\b", raw):      # a hook the text does not show: inside a macro
                a, b = scan.offset_of(ln)
                if not rx.search(scan.clean[a:b]):
                    out.append(Finding(NOTE, 10, "%s:%d" % (host, ln), "the hook line passes `this` to a function of ours and is inside a macro: "
                                       "the text does not show whether the enclosing member is const"))
    proj.stats[10] = "%d hook calls pass `this`" % len(cands)
    if not cands:
        return out
    idx = DeclIndex(proj, {s.name for s, _, _ in cands})
    for host in {s.host for s, _, _ in cands}:      # the declarations the hook lines themselves add
        lines = {ln for ln, _ in proj.added_lines(host)}
        for d in find_decls(proj.cscan(host), {s.name for s, _, _ in cands if s.host == host}, only_lines=lines):
            idx.add(d)
    done = set()
    for s, i, star in cands:
        where = "%s:%d" % (s.host, s.line)
        if (where, s.name, i) in done:
            continue
        done.add((where, s.name, i))
        shown = "*this" if star else "this"
        fn, const, why = enclosing_member(proj.cscan(s.host), s.off)
        if const is False:
            continue
        if const is None:
            out.append(Finding(NOTE, 10, where, "the hook passes `%s` to %s and the check cannot tell whether the enclosing member is const: %s" % (shown, s.name, why)))
            continue
        argc = 0 if s.argc == 1 and _empty_args(proj, s) else s.argc
        funcs = [d for d in idx.get(s.name) if d.kind == "func" and (argc is None or (d.nmin <= argc and (d.nmax is None or argc <= d.nmax)))]
        if not funcs:
            out.append(Finding(NOTE, 10, where, "the hook passes `%s` to %s from the const member %s and the check found no declaration of %s with %s arguments in our files"
                               % (shown, s.name, fn or "?", s.name, s.argc)))
            continue
        verdicts = []
        for d in funcs:
            ps = split_args(d.params)
            if _declared_in_template(proj, d) or i >= len(ps):
                verdicts.append(("unknown", d, ""))
            else:
                verdicts.append((param_takes_const_this(ps[i], star), d, ps[i]))
        kinds = {v for v, _, _ in verdicts}
        if "ok" in kinds:
            continue
        if kinds == {"bad"}:
            _, d, ptxt = verdicts[0]
            k = _default_at(ptxt)
            written = re.sub(r"\s+", " ", ptxt[:k] if k is not None else ptxt).strip()
            pointee = re.sub(r"\s*\b\w+$", "", written) if re.search(r"[*&]\s*\w+$", written) else written
            out.append(Finding.failed(10, fail(where, "%s(%s, ...) is called inside the const member function %s, where `this` is const, and parameter %d of %s (%s:%d) is `%s`, "
                                                      "which does not take a const object" % (s.name, shown, fn or "?", i + 1, s.name, d.file, d.line, written),
                                               "declare the parameter `const %s` in the header and the definition of ours when the function only reads the object (the usual case); "
                                               "when it must change the object, change a member that is `mutable` or reach the state through a pointer the class already holds"
                                               % pointee, RULE_CONST_THIS)))
        else:
            out.append(Finding(NOTE, 10, where, "the hook passes `%s` to %s from the const member %s and the check cannot read parameter %d of %s "
                               "(a template, a smart pointer, a typedef or a variadic list)" % (shown, s.name, fn or "?", i + 1, s.name)))
    return out


# ============================================================================================ 11. refcounted class on the stack
REFCOUNT_MACRO = re.compile(r"\bNS_(?:INLINE_)?DECL_\w*?(?:REFCOUNTING|ISUPPORTS)\w*")
NOT_A_TYPE = KEYWORDS | {"class", "struct", "union", "enum", "namespace", "typename", "template", "extern", "static_assert", "friend", "public",
                         "private", "protected", "default", "operator", "auto", "typedef"}
STACK_DECL = re.compile(r"(?<![\w$.>:])(?P<q>(?:::)?(?:\w+\s*::\s*)*)(?P<t>[A-Za-z_]\w*)[ \t\n]+(?P<v>[A-Za-z_]\w*)\s*(?P<k>[({;])")
STACK_PREFIX = re.compile(r"^(?:(?:const|static|volatile|thread_local|constexpr|constinit|register)\s+)*$")


@dataclass
class StackUse:
    file: str
    line: int
    qual: list
    type: str
    var: str
    args: str


def stack_uses(proj: Project, path: str) -> list:
    """The `T x(...);`, `T x{...};` and `T x;` statements in the function bodies of a file of ours."""
    scan = proj.cscan(path)
    if scan is None:
        return []
    c, out = scan.clean, []
    for b0, b1 in scan.bodies:
        for m in STACK_DECL.finditer(c, b0 + 1, b1):
            if m.group("t") in NOT_A_TYPE or m.group("v") in NOT_A_TYPE:
                continue
            before = _label_re.sub("", c[scan.stmt_start(m.start()):m.start()]).strip()
            if before and not STACK_PREFIX.match(before + " "):
                continue
            args = ""
            if m.group("k") in "({":
                e = _close_of(c, m.end("k") - 1)
                args = re.sub(r"\s+", " ", scan.text[m.end("k"):e]).strip() if e is not None else ""
            out.append(StackUse(path, scan.line_of(m.start("t")), [x for x in split_qual(m.group("q")) if x != "::"], m.group("t"), m.group("v"), args))
    return out


def class_definitions(proj: Project, names: set) -> dict:
    """{name: [(file, line, scope, why)]}: every definition (not a forward declaration) of a class or struct with one of `names` in the head.
    `why` lists what makes the class refcounted or only destroyable by itself (a refcounting macro, a private or protected destructor);
    it is empty for an ordinary class."""
    out: dict = {}
    if not names:
        return out
    alt = "|".join(sorted(names))
    pat = r"\b(class|struct)[ \t]+[^;{(]*\b(%s)\b" % alt
    rx = re.compile(r"\b(class|struct)\s+(?:[\w:]+(?:\([^)]*\))?\s+)*?(%s)\s*(?:final\s*)?(?::[^{;]*)?\{" % alt)
    for q in proj.head.paths_with(pat, HEADER_EXT | {"cpp", "cc"}):
        scan = proj.cscan(q)
        if scan is None:
            continue
        for m in rx.finditer(scan.clean):
            n = m.group(2)
            o = m.end() - 1
            e = _close_of(scan.clean, o)
            if e is None:
                continue
            top, d = [], 0                      # the body without what lies inside nested braces
            for ch in scan.clean[o + 1:e]:
                if ch == "{":
                    d += 1
                top.append(ch if d == 0 and ch != "}" else ("\n" if ch == "\n" else " "))
                if ch == "}":
                    d -= 1
            top = "".join(top)
            why = sorted(set(REFCOUNT_MACRO.findall(top)))
            dm = re.search(r"(?<![\w:])~%s\s*\(" % re.escape(n), top)
            if dm:
                labels = list(re.finditer(r"\b(public|private|protected)\s*:", top[:dm.start()]))
                access = labels[-1].group(1) if labels else ("public" if m.group(1) == "struct" else "private")
                if access != "public":
                    why.append("%s destructor" % access)
            out.setdefault(n, []).append((q, scan.line_of(m.start(2)), scan.scope_at(m.start(2)), why))
    return out


def resolve_class(proj: Project, u: StackUse, defs: list):
    """(definition, None) of the class a stack declaration builds, or (None, reason): a class defined in the file itself is the one it names; else
    one defined in a header (a class defined in a source file is private to it); two headers that disagree are told apart by the headers the file
    includes."""
    defs = [d for d in defs if not u.qual or d[2][-len(u.qual):] == u.qual]
    local = [d for d in defs if d[0] == u.file]
    defs = local or [d for d in defs if ext_of(d[0]) in HEADER_EXT]
    if not defs:
        return None, None
    if len({bool(d[3]) for d in defs}) > 1:
        scan = proj.cscan(u.file)
        incs = scan.includes if scan else []
        by_path = [d for d in defs if any(d[0] == i or d[0].endswith("/" + i) for i in incs)]      # the path the include names
        defs = by_path or [d for d in defs if any(base_of(d[0]) == base_of(i) for i in incs)] or defs     # an exported path: the name only
        if len({bool(d[3]) for d in defs}) > 1:
            return None, "%d classes named %s (%s) and the file does not say which it means" % (len(defs), u.type, ", ".join(sorted({d[0] for d in defs})))
    return (defs[0] if defs[0][3] else None), None


def check_stack_refcounted(proj: Project) -> list:
    """Check 11: a refcounted class built on the stack in a file of ours."""
    uses = []
    for p in _own_c_files(proj):
        uses += stack_uses(proj, p)
    proj.stats[11] = "%d stack declarations in files of ours" % len(uses)
    classes = class_definitions(proj, {u.type for u in uses})
    out, seen = [], set()
    for u in uses:
        if (u.file, u.line, u.var) in seen or u.type not in classes:
            continue
        seen.add((u.file, u.line, u.var))
        d, why_not = resolve_class(proj, u, classes[u.type])
        where = "%s:%d" % (u.file, u.line)
        if why_not:
            out.append(Finding(NOTE, 11, where, "%s %s is built on the stack and the check cannot tell whether the class is refcounted: %s" % (u.type, u.var, why_not)))
        elif d:
            q, ln, _, why = d
            out.append(Finding.failed(11, fail(where, "%s %s is built on the stack, and %s is refcounted or has a destructor only the class may call (%s, in %s:%d)"
                                               % ("::".join(u.qual + [u.type]), u.var, u.type, ", ".join(why), q, ln),
                                               "build it on the heap and hold it in a smart pointer: `RefPtr<%s> %s = new %s(%s);` or `RefPtr<%s> %s = MakeRefPtr<%s>(%s);`"
                                               % (u.type, u.var, u.type, u.args, u.type, u.var, u.type, u.args), RULE_STACK)))
    return out


# ============================================================================================ 12. host GL reads
HOST_READS_FILE = "tools/host-reads.json"
HOST_READ_DIRS = ("dom/canvas/", "gfx/gl/")


def load_host_reads(series: Path | None) -> list:
    """The rows of tools/host-reads.json of the series: [{"pname", "why"}]."""
    p = (Path(series) if series else ROOT) / HOST_READS_FILE
    try:
        rows = json.loads(p.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise SystemExit(str(fail(HOST_READS_FILE, "cannot read the list of GL parameters never read from the host (%s)" % e,
                                  'keep the file as a JSON list of {"pname": "LOCAL_GL_...", "why": "..."}', RULE_HOST)))
    for r in rows:
        if not isinstance(r, dict) or not re.fullmatch(r"(?:LOCAL_)?GL_\w+", str(r.get("pname", ""))) or len(str(r.get("why", ""))) < 20:
            raise SystemExit(str(fail(HOST_READS_FILE, "the row %r has no pname macro or no why of 20 characters" % (r,),
                                      "give each row the pname macro (LOCAL_GL_...) and a one-line why", RULE_HOST)))
    return rows


def host_read_sites(text: str, rows: list) -> list:
    """[(line, source line, callee, pname, why)]: each call, in `text`, of a getter (a callee with `Get` in its name that does not start
    with Stealth) whose first argument is a pname of `rows` (as LOCAL_GL_X or GL_X). Comments are not read."""
    names = {}
    for r in rows:
        names[r["pname"]] = r
        if r["pname"].startswith("LOCAL_"):
            names[r["pname"][len("LOCAL_"):]] = r
    if not names or not any(n in text for n in names):
        return []
    clean = blank(text)
    starts = line_starts(text)
    lines = text.split("\n")
    out = []
    rx = re.compile(r"\b(?:%s)\b" % "|".join(re.escape(n) for n in sorted(names, key=len, reverse=True)))
    for m in rx.finditer(clean):
        c = re.search(r"([A-Za-z_]\w*)\s*(?:<[^<>;(){}]*>)?\s*\(\s*$", clean[max(0, m.start() - 160):m.start()])
        if not c or "Get" not in c.group(1) or c.group(1).startswith("Stealth"):
            continue
        ln = bisect.bisect_right(starts, m.start())
        out.append((ln, lines[ln - 1].strip(), c.group(1), m.group(0), names[m.group(0)]["why"]))
    return out


def check_host_gl_reads(proj: Project) -> list:
    out = []
    rows = load_host_reads(proj.series)
    proj.stats[12] = "%d parameters never read from the host" % len(rows)
    for p in proj.head.all_paths():
        if not p.startswith(HOST_READ_DIRS) or ext_of(p) not in C_EXT:
            continue
        t = proj.head.read(p)
        if not t:
            continue
        for ln, src, callee, pname, why in host_read_sites(t, rows):
            out.append(Finding.failed(12, fail("%s:%d" % (p, ln), "`%s` calls %s with %s: read of the host; declare it at birth (%s)" % (src, callee, pname, why),
                                               "replace the read with a Stealth-named function of ours that returns the declared or constant value (and drop the host call)",
                                               RULE_HOST)))
    return out


# ============================================================================================ 13. host environment reads
ENV_READ_FILES = (("gfx/wgpu_bindings/src/", False), ("dom/webgpu/", True))      # (prefix, whole subtree); False: only the files directly in the folder
ENV_READ = re.compile(r"\b(?:std::)?env::var(?:_os)?\s*\(|\.with_env\s*\(|\bfrom_env\s*\(|\bgetenv\s*\(|\bPR_GetEnv\s*\(")
ENV_STEALTH_CALL = re.compile(r"\b(?:Stealth|stealth_)\w*\s*\(")
ENV_OUR_FILE = re.compile(r"^(?:Stealth|stealth_)")
# The core removes every WGPU_* variable from the engine's environment (invisible_core environment.HOST_FAMILIES, its test
# test_the_wgpu_variables_of_the_host_do_not_reach_the_engine): wgpu's `with_env()` reads only that family, and so does a read
# that names one of its variables, so neither can bring a value of the host in. Matched on the source line: the name is a string.
ENV_REMOVED_AT_LAUNCH = re.compile(r'\.with_env\s*\(|\b(?:std::)?env::var(?:_os)?\s*\(\s*"WGPU_')


def env_read_scope(path: str) -> bool:
    """A file of the head where check 13 looks: gfx/wgpu_bindings/src/*.rs and dom/webgpu/** (Rust and C++), never a file of ours."""
    if ext_of(path) not in RS_EXT | C_EXT or ENV_OUR_FILE.match(base_of(path)):
        return False
    return any(path.startswith(pre) and (deep or "/" not in path[len(pre):]) for pre, deep in ENV_READ_FILES)


def env_read_sites(path: str, text: str) -> list:
    """[(line, source line)]: each read of the environment in `text` not on a line that calls a Stealth-named function or carries a
    STEALTH-HOOK marker. Comments and strings are not read; a read of a variable the core removes at launch is not listed."""
    clean = blank_for(path, text)
    starts = line_starts(text)
    lines = text.split("\n")
    clean_lines = clean.split("\n")
    out, seen = [], set()
    for m in ENV_READ.finditer(clean):
        ln = bisect.bisect_right(starts, m.start())
        if ln in seen:
            continue
        seen.add(ln)
        if hc.MARKER_RE.search(lines[ln - 1]) or ENV_STEALTH_CALL.search(clean_lines[ln - 1]):
            continue
        if ENV_REMOVED_AT_LAUNCH.match(lines[ln - 1], m.start() - starts[ln - 1]):
            continue
        out.append((ln, lines[ln - 1].strip()))
    return out


def check_host_env_reads(proj: Project) -> list:
    out = []
    files = [p for p in proj.head.all_paths() if env_read_scope(p)]
    proj.stats[13] = "%d files of Mozilla's read" % len(files)
    for p in files:
        t = proj.head.read(p)
        for ln, src in env_read_sites(p, t or ""):
            out.append(Finding.failed(13, fail("%s:%d" % (p, ln), "`%s` reads the process environment: a value a page sees or a cost it feels would come from the host" % src,
                                               "wrap the read in a Stealth-named function of ours that answers nothing or the declared value with the engine on and calls Mozilla's read otherwise (a wrap-call hook)",
                                               RULE_HOST)))
    return out


# ============================================================================================ 14. mirrors
def check_mirrors(proj: Project) -> list:
    import mirrors
    rows = mirrors.load_ledger(proj.series)
    proj.stats[14] = "%d mirrored regions" % len(rows)
    return [Finding.failed(14, f) for f in mirrors.check(proj.tag, proj.head, rows, proj.tag.name)]


# ============================================================================================ 19. copies on the code
def check_copy_blocks(proj: Project) -> list:
    """mirror-01: a block of our files that is Mozilla's and no ledger row pins (tools/copy_blocks.py)."""
    if proj.series is None or not (proj.series / "SERIES").is_file():
        return []
    import copy_blocks
    import hooks_list
    import mirrors
    idioms = copy_blocks.load_idioms(proj.series)
    proj.stats[19] = "%d declared idioms" % len(idioms)
    return [Finding.failed(19, f) for f in copy_blocks.problems(proj.series, hooks_list.series_names(proj.series), proj.tag,
                                                                mirrors.load_ledger(proj.series), idioms)]


# ============================================================================================ 15. nICEr's definitions in our units
NICER_THIRD_PARTY = "dom/media/webrtc/transport/third_party/"        # the gyp targets compile these files with their own definitions: outside the check
NICER_SRC = NICER_THIRD_PARTY + "nICEr/src/"
NICER_GYP = NICER_THIRD_PARTY + "nICEr/nicer.gyp"
NICER_CONFIG = "nr_stealth_nicer_config.h"
INCLUDE_LINE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*["<]([^">]+)[">]')
DEFINE_USE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(USE_\w+)", re.M)
USE_NAME = re.compile(r"USE_\w+")
COMMENTS_ONLY = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', re.S)


def without_comments(text: str) -> str:
    """The text with the comments turned to spaces (strings and preprocessor lines kept), every offset and newline where it was."""
    return COMMENTS_ONLY.sub(lambda m: m.group(0) if m.group(0)[0] == '"' else _blank_match(m), text)


def is_nicer_include(x: str, headers: list) -> bool:
    """Does `#include "x"` name a header of nICEr: the basename is one of theirs, and x has no directory or ends the whole path of one."""
    return any(base_of(h) == base_of(x) and ("/" not in x or h.endswith("/" + x)) for h in headers)


def nicer_include_lines(text: str, headers: list):
    """(line of the first include of a header of nICEr, the file name as written there, line of the first include of the configuration header); 0 when none."""
    first, name, config = 0, "", 0
    for i, line in enumerate(without_comments(text).split("\n"), 1):
        m = INCLUDE_LINE.match(line)
        if not m:
            continue
        x = m.group(1)
        if base_of(x) == NICER_CONFIG:
            config = config or i
        elif not first and is_nicer_include(x, headers):
            first, name = i, x
    return first, name, config


def gyp_uses(text: str):
    """The set of USE_* names in every `defines` list (at any depth) of the target `nicer` of the gyp text, or None when it cannot be read or has no such target."""
    import ast
    try:
        data = ast.literal_eval(text)
    except (ValueError, SyntaxError, MemoryError, RecursionError):
        return None
    targets = [t for t in data.get("targets", []) if isinstance(t, dict) and t.get("target_name") == "nicer"] if isinstance(data, dict) else []
    if not targets:
        return None
    found: set = set()

    def walk(v):
        if isinstance(v, dict):
            for k, x in v.items():
                if k == "defines" and isinstance(x, list):
                    for d in x:
                        if isinstance(d, str) and USE_NAME.fullmatch(d.split("=", 1)[0].strip()):
                            found.add(d.split("=", 1)[0].strip())
                walk(x)
        elif isinstance(v, (list, tuple)):
            for x in v:
                walk(x)
    walk(targets[0])
    return found


def check_nicer_config(proj: Project) -> list:
    """Check 15: (a) a unit of ours that includes a header of nICEr includes nr_stealth_nicer_config.h on an earlier line; (b) that header defines
    the USE_* of the target `nicer` of nicer.gyp, no more and no less."""
    out, users, configs = [], 0, []
    headers = [q for q in proj.head.all_paths() if q.startswith(NICER_SRC) and ext_of(q) == "h"]
    for p in _own_c_files(proj):
        if p.startswith(NICER_THIRD_PARTY):
            continue
        if base_of(p) == NICER_CONFIG:
            configs.append(p)
            continue
        first, x, config = nicer_include_lines(proj.read(p) or "", headers)
        if not first:
            continue
        users += 1
        if config and config < first:
            continue
        out.append(Finding.failed(15, fail("%s:%d" % (p, first),
                                           "includes `%s`, a header of nICEr, %s: the unit reads the structures of nICEr without the USE_* definitions nicer.gyp compiles the library "
                                           "with, and a field after a union that grows with them (`results` after `params` in nr_stun_client_ctx) is read at another offset"
                                           % (x, "and `%s` only after it" % NICER_CONFIG if config else "without `%s` before it" % NICER_CONFIG),
                                           "add `#include \"%s\"` above the first include of a header of nICEr (the first line of the block of nICEr's headers)" % NICER_CONFIG,
                                           RULE_NICER)))
    gyp = proj.head.read(NICER_GYP)
    wanted = gyp_uses(gyp) if gyp is not None else None
    proj.stats[15] = "%d files of ours include a header of nICEr; the target nicer defines %s" % (users, ", ".join(sorted(wanted)) if wanted else "?")
    for p in configs:
        if wanted is None:
            out.append(Finding.failed(15, fail(NICER_GYP, "is missing, cannot be read as a gyp file or has no target `nicer`, so the USE_* of %s cannot be compared with it" % p,
                                               "restore %s (a file of Mozilla's, as the tag has it) with its target `nicer`" % NICER_GYP, RULE_NICER)))
            continue
        have = set(DEFINE_USE.findall(without_comments(proj.read(p) or "")))
        if have == wanted:
            continue
        add, drop = sorted(wanted - have), sorted(have - wanted)
        out.append(Finding.failed(15, fail(p, "#define lines are {%s}, the target `nicer` of nicer.gyp compiles with {%s}%s%s: our units must see the library as it is built"
                                           % (", ".join(sorted(have)), ", ".join(sorted(wanted)),
                                              "; missing: %s" % ", ".join(add) if add else "", "; not in the target: %s" % ", ".join(drop) if drop else ""),
                                           "make the #define lines of the header the USE_* of the target nicer in nicer.gyp:%s%s"
                                           % (" add %s" % ", ".join(add) if add else "", " remove %s" % ", ".join(drop) if drop else ""),
                                           RULE_NICER)))
    return out


# ============================================================================================ 16. blocking waits in our gtests
GTEST_DIRS = {"gtest", "test", "tests"}
# A blocking primitive: a member call (`.wait(`, `->Wait(`) or a free function. The name is the group `name`; a free function that is declared or defined is not a call.
WAIT_MEMBER = re.compile(r"(?:\.|->)\s*(?P<name>wait|wait_for|wait_until|Wait)\s*\(")
WAIT_FREE = re.compile(r"(?<![\w.>])(?P<name>PR_WaitCondVar|PR_Wait|PR_Sleep|sleep_for|sleep_until|usleep|Sleep)\s*\(")
OFF_MAIN_PROOF = re.compile(r"MOZ_RELEASE_ASSERT\s*\(\s*!\s*NS_IsMainThread\s*\(\s*\)\s*(?:,[^;]*)?\)")
OFF_MAIN_COND = re.compile(r"!\s*NS_IsMainThread\s*\(\s*\)")
CONTROL_WORDS = {"if", "for", "while", "switch", "catch"}
FN_QUALIFIERS = {"const", "noexcept", "override", "final", "mutable", "volatile", "constexpr", "&", "&&"}


def is_gtest_source(path: str) -> bool:
    """A source under a directory called gtest, test or tests, or a directory whose name ends in -gtest."""
    return any(d in GTEST_DIRS or d.endswith("-gtest") for d in dir_of(path).split("/"))


def _open_paren_of(c: str, close: int):
    """c[close] is ')': the index of its '(' (None when unbalanced)."""
    d = 0
    for j in range(close, -1, -1):
        if c[j] == ")":
            d += 1
        elif c[j] == "(":
            d -= 1
            if d == 0:
                return j
    return None


def _brace_kind(c: str, i: int, in_body: bool):
    """c[i] is '{': (kind, condition) where kind is `body` (a function or lambda body), `block` (an if, for, while, switch, else, a plain scope, an
    initialiser) or `container` (a class, namespace, enum or extern block); condition is the text of the parentheses of an `if`, else ''."""
    tail = c[:i].rstrip()
    while True:
        m = re.search(r"(\w+|&&|&)$", tail)
        if m and m.group(1) in FN_QUALIFIERS:
            tail = tail[:m.start()].rstrip()
            continue
        m = re.search(r"\)\s*->\s*[\w:<>,*&\s]+$", tail)
        if m:
            tail = tail[:m.start() + 1]
        if tail.endswith(")"):
            o = _open_paren_of(tail, len(tail) - 1)
            if o is not None:
                w = re.search(r"(\w+)\s*$", tail[:o])
                if w and w.group(1) in ("noexcept", "alignas"):
                    tail = tail[:w.start()].rstrip()
                    continue
        break
    if tail.endswith(")"):
        o = _open_paren_of(tail, len(tail) - 1)
        if o is not None:
            w = re.search(r"(\w+)\s*$", tail[:o])
            if w and w.group(1) == "constexpr":
                w = re.search(r"(\w+)\s*$", tail[:w.start()])
            word = w.group(1) if w else ""
            if word in CONTROL_WORDS:
                return "block", tail[o + 1:-1] if word == "if" else ""
        return "body", ""
    if tail.endswith("]"):
        return "body", ""
    word = re.search(r"(\w+)\s*$", tail)
    if word and word.group(1) in ("else", "do", "try"):
        return "block", ""
    head = c[max(c.rfind(";", 0, i), c.rfind("{", 0, i), c.rfind("}", 0, i)) + 1:i]
    if re.search(r"\b(?:class|struct|union|namespace|enum|extern)\b", head):
        return "container", ""
    if not head.strip() and not in_body:
        return "body", ""
    return "block", ""


def _braces(c: str) -> list:
    """The braces of the blanked text: [open, close, kind, condition, parent index] in order of opening."""
    out, stack = [], []
    for m in re.finditer(r"[{}]", c):
        if m.group() == "{":
            in_body = any(out[k][2] == "body" for k in stack)
            kind, cond = _brace_kind(c, m.start(), in_body)
            out.append([m.start(), len(c), kind, cond, stack[-1] if stack else -1])
            stack.append(len(out) - 1)
        elif stack:
            out[stack.pop()][1] = m.start()
    return out


def _innermost(braces: list, off: int) -> int:
    k = -1
    for n, b in enumerate(braces):
        if b[0] < off < b[1]:
            k = n
        elif b[0] > off:
            break
    return k


def _is_declaration(c: str, off: int) -> bool:
    """The free function named at c[off] is declared or defined there (a type before it), not called."""
    j = off
    while True:
        m = re.search(r"(?:\w+\s*::\s*)+$|::\s*$", c[:j])
        if not m:
            break
        j = m.start()
    w = re.search(r"([\w*&>]+)\s*$", c[:j])
    return bool(w) and not (w.group(1) in KEYWORDS)


def gtest_waits(path: str, text: str) -> list:
    """[(line, form, proved)] for each blocking wait of a gtest source: proved when the innermost function or lambda body that holds the call starts
    with `MOZ_RELEASE_ASSERT(!NS_IsMainThread())` at its own level before the call, or the call sits in an `if` block (inside that body) whose condition
    holds `!NS_IsMainThread()` and has no `||` outside parentheses."""
    c = blank_for(path, text)
    starts = line_starts(text)
    calls = [(m.start("name"), m.group("name") + "(", m) for m in WAIT_MEMBER.finditer(c)]
    calls += [(m.start("name"), m.group("name") + "(", m) for m in WAIT_FREE.finditer(c) if not _is_declaration(c, m.start("name"))]
    if not calls:
        return []
    braces = _braces(c)
    out = []
    for off, form, _m in sorted(calls, key=lambda x: x[0]):
        proved, k = False, _innermost(braces, off)
        while k >= 0 and braces[k][2] == "block":
            if braces[k][3] and OFF_MAIN_COND.search(braces[k][3]) and not _has_top_level_or(braces[k][3]):
                proved = True
            k = braces[k][4]
        if k >= 0 and braces[k][2] == "body" and not proved:
            for m in OFF_MAIN_PROOF.finditer(c, braces[k][0] + 1, off):
                if _innermost(braces, m.start()) == k:
                    proved = True
                    break
        if k < 0 or braces[k][2] != "body":
            proved = False
        out.append((bisect.bisect_right(starts, off), form, proved))
    return out


def _has_top_level_or(cond: str) -> bool:
    d = 0
    for n, ch in enumerate(cond):
        if ch in "([{":
            d += 1
        elif ch in ")]}":
            d -= 1
        elif ch == "|" and d == 0 and cond.startswith("||", n):
            return True
    return False


def check_gtest_main_thread_waits(proj: Project) -> list:
    """Check 16: in a gtest source of ours, a blocking wait is proved to run off the main thread: its function or lambda starts with
    MOZ_RELEASE_ASSERT(!NS_IsMainThread()), or the call sits in an `if` block whose condition has `!NS_IsMainThread()`. A wait that is not proved can
    hang the job on the main thread, where the product runs the runnables the wait would need."""
    out, files, waits, proved = [], 0, 0, 0
    for p in _own_c_files(proj):
        if not is_gtest_source(p):
            continue
        files += 1
        for line, form, ok in gtest_waits(p, proj.read(p) or ""):
            waits += 1
            if ok:
                proved += 1
                continue
            out.append(Finding.failed(16, fail("%s:%d" % (p, line),
                                               "`%s` blocks, and the function or lambda that holds it does not prove it runs off the main thread: on the main thread it blocks the "
                                               "event loop the product needs to run its runnables, so the test hangs instead of failing" % form,
                                               "wait with SpinEventLoopUntil on a condition that always arrives (the event, or the end that excludes it) and ASSERT with what was seen; "
                                               "off the main thread put `MOZ_RELEASE_ASSERT(!NS_IsMainThread());` first in that function or lambda",
                                               RULE_GTEST_WAIT)))
    proj.stats[16] = "%d blocking waits in %d gtest sources of ours, %d proved off the main thread" % (waits, files, proved)
    return out


# ============================================================================================ 17. member initializers that read a later member
CLASS_HEAD = re.compile(r"\b(?:class|struct|union)\b")
CTOR_TAIL_SKIP = re.compile(r"\s*(?:noexcept\b(?:\s*\()?)?")


def _class_name(head: str):
    """The name of the class or struct whose head is `head` (the text between the previous `;`, `{` or `}` and its `{`), None when it is not one."""
    if re.search(r"\benum\b", head):
        return None
    ks = list(CLASS_HEAD.finditer(head))
    if not ks:
        return None
    rest = head[ks[-1].end():]
    m = re.search(r"(?<!:):(?!:)", rest)
    if m:
        rest = rest[:m.start()]
    rest = re.sub(r"<[^<>]*(?:<[^<>]*>[^<>]*)*>", "", rest)
    rest = re.sub(r"\[\[[^\]]*\]\]|\bfinal\b|\balignas\s*\([^)]*\)", "", rest)
    w = re.findall(r"\w+", rest)
    return w[-1] if w else None


def _top_commas(t: str) -> list:
    """The offsets of the commas of `t` outside parentheses, brackets, braces and angle brackets."""
    out, d, a = [], 0, 0
    for n, ch in enumerate(t):
        if ch in "([{":
            d += 1
        elif ch in ")]}":
            d -= 1
        elif ch == "<":
            a += 1
        elif ch == ">" and (n == 0 or t[n - 1] != "-"):
            a = max(0, a - 1)
        elif ch == "," and d == 0 and a == 0:
            out.append(n)
    return out


def _class_statements(c: str, braces: list, k: int) -> list:
    """[(start, end)] of the statements at the level of the class body braces[k]: a statement ends at `;` or at the close of a function body or a nested class."""
    o, e = braces[k][0], braces[k][1]
    kids = {b[0]: (b[1], b[2]) for b in braces if b[4] == k}
    out, i, start = [], o + 1, o + 1
    while i < e:
        if i in kids:
            close, kind = kids[i]
            i = close + 1
            if kind in ("body", "container"):
                out.append((start, i))
                start = i
            continue
        if c[i] == ";":
            out.append((start, i))
            start = i + 1
        i += 1
    return out


def _data_members(c: str, braces: list, k: int) -> list:
    """[(name, offset)] of the non-static data members of the class body braces[k], in the order of their declaration. A declaration the text does not
    show as a data member (a function, a type, a using, a macro call) is not listed."""
    out = []
    for s, t in _class_statements(c, braces, k):
        m = re.match(r"\s*(?:(?:public|private|protected)\s*:\s*)*", c[s:t])
        s += m.end()
        txt = c[s:t]
        if not txt.strip() or re.match(r"(?:using|typedef|friend|template|enum|namespace|class|struct|union|static_assert|extern)\b", txt):
            continue
        stop, a = None, 0
        for n, ch in enumerate(txt):
            if ch == "<":
                a += 1
            elif ch == ">" and (n == 0 or txt[n - 1] != "-"):
                a = max(0, a - 1)
            elif a == 0 and (ch in "(={[" or (ch == ":" and txt[n - 1:n] != ":" and txt[n + 1:n + 2] != ":")):
                stop = n
                break
        if stop is not None and txt[stop] == "(":
            continue
        if stop is None:
            stop = len(txt)
        head = txt[:stop]
        if re.search(r"\b(?:static|thread_local|operator)\b", head):
            continue
        m = re.search(r"(\w+)\s*$", head)
        if not m or not head[:m.start()].strip() or m.group(1)[0].isdigit() or m.group(1) in KEYWORDS:
            continue
        out.append((m.group(1), s + m.start(1)))
        rest = txt[stop:]
        for cm in _top_commas(rest):
            m2 = re.match(r"[\s*&]*(\w+)", rest[cm + 1:])
            if m2:
                out.append((m2.group(1), s + stop + cm + 1 + m2.start(1)))
    return out


def _param_names(params: str) -> set:
    """The names of the parameters of a constructor (the last word of each parameter before its default value)."""
    names = set()
    cuts = [-1] + _top_commas(params) + [len(params)]
    for a, b in zip(cuts, cuts[1:]):
        p = params[a + 1:b]
        p = re.split(r"(?<![=!<>])=(?!=)", p, 1)[0]
        p = re.sub(r"\[[^\]]*\]\s*$", "", p)
        w = re.search(r"(\w+)\s*$", p)
        if w and re.search(r"[\w>*&]\s*[*&]*\s*\w+\s*$", p) and p[:w.start()].strip():
            names.add(w.group(1))
    return names


def _ctor_init_items(c: str, open_paren: int):
    """(params, [(name, args_start, args_end)]) for the constructor whose parameter list opens at c[open_paren]: the member initializers of its list, or None
    when it has no initializer list (a declaration, `= default`, a delegating form the text does not show)."""
    close = _close_of(c, open_paren)
    if close is None:
        return None
    params = c[open_paren + 1:close]
    j = close + 1
    m = CTOR_TAIL_SKIP.match(c, j)
    j = m.end()
    if m.group().rstrip().endswith("("):
        cl = _close_of(c, j - 1)
        if cl is None:
            return None
        j = cl + 1
    while j < len(c) and c[j].isspace():
        j += 1
    if not (j < len(c) and c[j] == ":" and c[j + 1:j + 2] != ":"):
        return None
    j += 1
    items = []
    while True:
        m = re.compile(r"\s*(?:::)?\s*(\w+(?:\s*::\s*\w+)*)").match(c, j)
        if not m:
            break
        j, name = m.end(), re.split(r"\s*::\s*", m.group(1))[-1]
        k = j
        while k < len(c) and c[k].isspace():
            k += 1
        if k < len(c) and c[k] == "<":
            t = skip_template(c, k)
            if t is None:
                break
            j = t
        while j < len(c) and c[j].isspace():
            j += 1
        if j >= len(c) or c[j] not in "({":
            break
        end = _close_of(c, j)
        if end is None:
            break
        items.append((name, j + 1, end))
        j = end + 1
        while j < len(c) and (c[j].isspace() or c[j] == "."):
            j += 1
        if j < len(c) and c[j] == ",":
            j += 1
            continue
        break
    return params, items


def _member_reads(c: str, braces: list, a: int, b: int) -> list:
    """[(name, offset)] of the identifiers c[a:b] reads as a name of the class: not after `.` or `->` (unless `this->`), not after or before `::`, not a number,
    not inside the body of a lambda (it does not run at the initialisation)."""
    out = []
    for m in re.finditer(r"(?<![\w$])[A-Za-z_]\w*", c[a:b]):
        off = a + m.start()
        before = c[a:off].rstrip()
        if before.endswith(".") and not before.endswith("..."):
            continue
        if before.endswith("->") and not re.search(r"(?<![\w.>])this\s*->$", before):
            continue
        if before.endswith("::") or c[a + m.end():b].lstrip().startswith("::"):
            continue
        k = _innermost(braces, off)
        if k >= 0 and braces[k][0] >= a and braces[k][2] == "body":
            continue
        out.append((m.group(), off))
    return out


def gtest_member_init_order(path: str, text: str) -> tuple:
    """([(line, class, member, later_member, line of the later one)], number of constructors with an initializer list) for a gtest source: a member
    initializer whose arguments name a member that the class declares after the initialised one (a name that is a parameter of the constructor is the
    parameter). A constructor defined outside its class (`Class::Class(...) : ...`) is read when the class is in the same source."""
    c = blank_for(path, text)
    starts = line_starts(text)
    braces = _braces(c)
    classes = {}
    for k, b in enumerate(braces):
        if b[2] != "container":
            continue
        head = c[max(c.rfind(";", 0, b[0]), c.rfind("{", 0, b[0]), c.rfind("}", 0, b[0])) + 1:b[0]]
        name = _class_name(head)
        if name:
            classes.setdefault(name, []).append((k, _data_members(c, braces, k)))
    ctors = []
    for name, kinds in classes.items():
        for k, members in kinds:
            for m in re.finditer(r"(?<![\w:~.>])%s\s*\(" % re.escape(name), c[braces[k][0] + 1:braces[k][1]]):
                off = braces[k][0] + 1 + m.start()
                if _innermost(braces, off) == k:
                    ctors.append((name, members, c.index("(", off)))
    for m in re.finditer(r"(?<![\w:])(\w+)\s*::\s*\1\s*\(", c):
        kinds = classes.get(m.group(1), [])
        if len(kinds) == 1:
            ctors.append((m.group(1), kinds[0][1], c.index("(", m.start())))
    out, with_list = [], 0
    for name, members, op in sorted(ctors, key=lambda x: x[2]):
        got = _ctor_init_items(c, op)
        if not got or not got[1]:
            continue
        with_list += 1
        params, items = got
        shadow = _param_names(params)
        order = {n: i for i, (n, _o) in reversed(list(enumerate(members)))}
        for init, a, b in items:
            at = order.get(init, -1 if (init == name or not init[0].islower()) else None)
            if at is None:
                continue
            for read, off in _member_reads(c, braces, a, b):
                if read in shadow or read not in order or order[read] <= at:
                    continue
                out.append((bisect.bisect_right(starts, off), name, init, read, bisect.bisect_right(starts, members[order[read]][1])))
    return sorted(set(out)), with_list


def check_gtest_member_init_order(proj: Project) -> list:
    """Check 17: in a gtest source of ours, a member initializer of a constructor does not read a member that the class declares after the initialised one:
    members are constructed in the order of their declaration, so the read member is not constructed yet (undefined behaviour; a SIGSEGV of the gtests on Linux)."""
    out, files, ctors = [], 0, 0
    for p in _own_c_files(proj):
        if not is_gtest_source(p):
            continue
        files += 1
        found, n = gtest_member_init_order(p, proj.read(p) or "")
        ctors += n
        for line, cls, init, read, decl in found:
            out.append(Finding.failed(17, fail("%s:%d" % (p, line),
                                               "in `%s`, the initializer of the member `%s` reads `%s`, which the class declares later (line %d): members are constructed in the order of their "
                                               "declaration, so `%s` is not constructed when `%s` is initialised, which is undefined behaviour" % (cls, init, read, decl, read, init),
                                               "declare `%s` before `%s` in the class, or assign `%s` in the body of the constructor (a member initializer reads only members declared before it, "
                                               "or the parameters)" % (read, init, init),
                                               RULE_GTEST_INIT)))
    proj.stats[17] = "%d constructors with an initializer list in %d gtest sources of ours, %d read a member declared later" % (ctors, files, len(out))
    return out


# ============================================================================================ 18. real transactions given to the manager
GIVES_TO_THE_MANAGER = re.compile(r"\bConnMgr\s*\(\s*\)\s*->\s*ProcessNewTransaction\s*\(\s*(\w+)|"
                                  r"\bStealthConnectTargetPending\s*\(\s*gHttpHandler\s*->\s*ConnMgr\s*\(\s*\)\s*,\s*(\w+)")
LOCAL_REQUEST_HEAD = re.compile(r"\bnsHttpRequestHead\s+\w+\s*[;,({=\[]")
CLOSER_DECLARED = re.compile(r"\bClosedBeforeTheTestEnds\s+(\w+)")


def gtest_given_transactions(path: str, text: str) -> tuple:
    """(given, findings) for a gtest source: `given` counts the transactions a body gives to the real connection manager; a finding (line, name, what)
    is one whose body declares a local nsHttpRequestHead, which the transaction holds by a weak pointer, or ends without the transaction closed:
    neither `closes.Add(name)` on a ClosedBeforeTheTestEnds of the body nor `name->Close(`. A body is the outermost function that holds the call."""
    c = blank_for(path, text)
    braces = _braces(c)
    starts = line_starts(text)
    given, out = 0, []
    for m in GIVES_TO_THE_MANAGER.finditer(c):
        name = m.group(1) or m.group(2)
        given += 1
        k, top = _innermost(braces, m.start()), -1
        while k >= 0:
            if braces[k][2] == "body":
                top = k
            k = braces[k][4]
        body = c[braces[top][0]:braces[top][1]] if top >= 0 else c
        line = bisect.bisect_right(starts, m.start())
        if LOCAL_REQUEST_HEAD.search(body):
            out.append((line, name, "head"))
        elif not (re.search(r"\b%s\s*->\s*Close\s*\(" % name, body)
                  or any(re.search(r"\b%s\s*\.\s*Add\s*\(\s*%s\s*\)" % (closer, name), body) for closer in CLOSER_DECLARED.findall(body))):
            out.append((line, name, "open"))
    return given, out


def check_gtest_given_transactions(proj: Project) -> list:
    """Check 18: a gtest of ours that gives a real transaction to the connection manager keeps no local nsHttpRequestHead and ends with the
    transaction closed: the manager and its connection hold the transaction after the body returns, and it reads its head when it reads the response."""
    out, files, given = [], 0, 0
    for p in _own_c_files(proj):
        if not is_gtest_source(p):
            continue
        files += 1
        n, found = gtest_given_transactions(p, proj.read(p) or "")
        given += n
        for line, name, what in found:
            why = ("`%s` is given to the connection manager by a body that declares a local nsHttpRequestHead: the transaction holds its head by a weak "
                   "pointer and can read it after the body has returned" % name) if what == "head" else (
                   "`%s` is given to the connection manager and the body does not end with it closed: the socket thread can still work on it when the "
                   "next test runs" % name)
            out.append(Finding.failed(18, fail("%s:%d" % (p, line), why,
                                               "make the head live as long as the process (a factory that owns it, not a local) and add the transaction "
                                               "to a `ClosedBeforeTheTestEnds` of the body, or close it in the body", RULE_GTEST_WAIT)))
    proj.stats[18] = "%d transactions given to the connection manager in %d gtest sources of ours, %d left open or with a local head" % (given, files, len(out))
    return out


# ============================================================================================ run
CHECK_NAMES = {1: "hook link", 2: "rename consistency", 3: "Mozilla tokens untouched", 4: "mechanical equivalence",
               5: "restored files", 6: "our files built and unique", 7: "gtest suites", 8: "removed lines not more than the base",
               9: "binding headers exist", 10: "this from a const member", 11: "refcounted class on the stack",
               12: "no host GL read of a declared value", 13: "no host environment read in the WebGPU sources",
               14: "mirrored regions of Mozilla's code unchanged", 15: "nICEr's definitions in our units",
               16: "no blocking wait on the main thread in our gtests", 17: "no member initializer reads a later member in our gtests",
               18: "no real transaction left open or with a local head in our gtests", 19: "no undeclared block of Mozilla's code"}


def run(proj: Project, checks=(1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19), tree_path: str | None = None) -> dict:
    res = {"findings": [], "times": {}, "equivalence": [], "mozilla_lines": None}
    for n in checks:
        t0 = time.time()
        if n == 1:
            f = check_hook_links(proj)
        elif n == 2:
            f = check_rename(proj)
        elif n == 3:
            f, changes = check_mozilla_tokens(proj)
            res["mozilla_lines"] = {"total": sum(c.get("lines", 1) for c in changes),
                                    "by_form": sum(1 for c in changes if c["allowed"] == "form"),
                                    "by_exception": sum(1 for c in changes if c["allowed"] == "exception"),
                                    "unexplained": sum(c.get("lines", 1) for c in changes if not c["allowed"]),
                                    "lines": changes}
        elif n == 4:
            if proj.base is None:
                f = []
            else:
                res["equivalence"] = check_equivalence(proj)
                f = []
        elif n == 5:
            f = check_restored(proj) if proj.base is not None else []
        elif n == 6:
            f = check_our_files(proj, tree_path)
        elif n == 8:
            f = check_removed_lines(proj) if proj.base is not None else []
        elif n == 9:
            f = check_binding_headers(proj)
        elif n == 10:
            f = check_const_this(proj)
        elif n == 11:
            f = check_stack_refcounted(proj)
        elif n == 12:
            f = check_host_gl_reads(proj)
        elif n == 13:
            f = check_host_env_reads(proj)
        elif n == 14:
            f = check_mirrors(proj)
        elif n == 15:
            f = check_nicer_config(proj)
        elif n == 16:
            f = check_gtest_main_thread_waits(proj)
        elif n == 17:
            f = check_gtest_member_init_order(proj)
        elif n == 18:
            f = check_gtest_given_transactions(proj)
        elif n == 19:
            f = check_copy_blocks(proj)
        else:
            f = check_gtest_suites(proj)
        res["findings"] += f
        res["times"][n] = round(time.time() - t0, 2)
    return res


def _out(text: str):
    sys.stdout.buffer.write(text.encode("utf-8"))
    sys.stdout.buffer.flush()


def report(res: dict, proj: Project, checks) -> str:
    lines = []
    for f in res["findings"]:
        lines.append(f.line())
    for n in checks:
        fs = [f for f in res["findings"] if f.check == n]
        extra = "; " + proj.stats[n] if proj.stats.get(n) else ""
        if n == 3 and res["mozilla_lines"]:
            m = res["mozilla_lines"]
            extra += "; Mozilla lines the series changes: %d (%d by a recorded form, %d by exception, %d unexplained)" % (
                m["total"], m["by_form"], m["by_exception"], m["unexplained"])
        if n == 4:
            if proj.base is None:
                lines.append("prebuild 4 %s: skipped (needs --base)" % CHECK_NAMES[4])
                continue
            counts: dict = {}
            for r in res["equivalence"]:
                counts[r["class"]] = counts.get(r["class"], 0) + 1
            extra += "; %d files differ: %s" % (len(res["equivalence"]), ", ".join("%s %d" % kv for kv in sorted(counts.items())))
        if n in (5, 8) and proj.base is None:
            lines.append("prebuild %d %s: skipped (needs --base)" % (n, CHECK_NAMES[n]))
            continue
        notes = sum(1 for f in fs if f.level == NOTE)
        lines.append("prebuild %d %s: %d FAIL, %d WARN%s%s (%.1fs)" % (
            n, CHECK_NAMES[n], sum(1 for f in fs if f.level == FAIL), sum(1 for f in fs if f.level == WARN),
            ", %d NOTE" % notes if notes else "", extra, res["times"].get(n, 0)))
    lines += [closed.not_verified(dest) for dest in sorted(proj.closed_skipped)]
    if 4 in checks and proj.base is not None and res["equivalence"]:
        lines.append("")
        lines.append("%-14s %-8s %5s  %s" % ("class", "owner", "runs", "file"))
        order = {"changed": 0, "added": 1, "removed": 2, "include-order": 3, "identical": 4}
        for r in sorted(res["equivalence"], key=lambda r: (order.get(r["class"], 9), r["file"])):
            lines.append("%-14s %-8s %5d  %s" % (r["class"], r["owner"], r["runs"], r["file"]))
    return "\n".join(lines) + "\n"


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    up = json.loads((ROOT / "UPSTREAM.json").read_text(encoding="utf-8"))
    ap.add_argument("--source", default=os.environ.get("FIREFOX_SOURCE") or None,
                    help="the Firefox repository (read only); or the environment variable FIREFOX_SOURCE; no default")
    ap.add_argument("--head", default=up["source_branch"], help="the source branch to check")
    ap.add_argument("--base", help="the source branch before the rework (checks 4, 5 and 8)")
    ap.add_argument("--tag", help="the Mozilla tag (default: UPSTREAM.json)")
    ap.add_argument("--series", type=Path, default=ROOT, help="the series repository whose HOOKS.json and MANIFEST.json to read")
    ap.add_argument("--folder", action="append", default=[], help="only the files of this series folder (repeatable)")
    ap.add_argument("--tree", help="a full checkout: also run its build/stealth_check_build_files.py (check 6)")
    ap.add_argument("--checks", default="1,2,3,4,5,6,7,9,10,11,12,13,14,15,16,17,18,19", help="which checks, e.g. 1,3 (8 is only run when asked for)")
    ap.add_argument("--json", type=Path, help="write the findings, the Mozilla lines and the per-file classes here")
    a = ap.parse_args(argv)
    if not a.source:
        raise SystemExit(str(fail("python tools/prebuild.py", "the source repository is not given",
                                  "pass --source <path of the Firefox repository> or set FIREFOX_SOURCE", RULE_TOOL)))
    tag = a.tag or up["mozilla_tag"]
    checks = tuple(int(x) for x in a.checks.split(","))
    t0 = time.time()
    scope = folder_scope(a.series, a.folder) if a.folder else None
    proj = Project(GitTree(a.source, tag), GitTree(a.source, a.head), GitTree(a.source, a.base) if a.base else None,
                   a.series, scope)
    res = run(proj, checks, a.tree)
    text = report(res, proj, checks)
    elapsed = time.time() - t0
    count = {lv: sum(1 for f in res["findings"] if f.level == lv) for lv in (FAIL, WARN, NOTE)}
    text += "prebuild: %d FAIL, %d WARN, %d NOTE in %.1fs\n" % (count[FAIL], count[WARN], count[NOTE], elapsed)
    _out(text)
    if a.json:
        data = {"head": a.head, "base": a.base, "tag": tag, "findings": [f.as_dict() for f in res["findings"]],
                "mozilla_lines": res["mozilla_lines"], "equivalence": res["equivalence"], "seconds": round(elapsed, 1)}
        a.json.write_bytes((json.dumps(data, indent=1, ensure_ascii=False) + "\n").encode("utf-8"))
    for t in (proj.tag, proj.head, proj.base):
        if isinstance(t, GitTree):
            t.close()
    return 1 if any(f.level == FAIL for f in res["findings"]) else 0


if __name__ == "__main__":
    sys.exit(main())
