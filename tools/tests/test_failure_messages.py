"""repo-04 (docs/decisions/repo-04-every-failure-says-where-what-fix-rule.md): every failure of the series tools is built by
`tools/failure.py fail()`, so it says where, what, how to fix and which rule.

The scan reads the syntax tree of every tools/*.py (SCOPE is derived from the folder, not listed by hand: a new tool is in it the day it
is added) and lists, one line per site as `file:line`:

  1. every message that is not built through `fail()` (the patterns are in PATTERNS below);
  2. every cut of a message (a `[:N]`, `[-N:]`, `[a:b]` slice) in text a failure prints;
  3. every bare `assert`;
  4. every `fail()` call whose rule is not the id of a file in docs/decisions/ (or cannot be read as one), or has an empty field;
  5. every `fail()` call whose `fix` is a placeholder ("see the script", "see above", "see <file>", "fix it", "TODO", "n/a", empty or one
     word): the same judgement as failure.why_not_a_fix(), which fail() itself makes at run time.

A text that is not a failure (an info line, a table row, the verdict line of the judge) is told apart by what the scan looks for, not by a
list: a text is a failure here only when it is added to a problem list, starts with FAIL, is raised or exited with, or is returned by a
function named like a message producer. `print("HOOK TESTS GREEN: ...")` is none of those, so it is not a site.

The exemptions (whatever lets a file or a call skip the scan) are rows of tools/failure-scan-exemptions.json, each with a `why`. The list
may only shrink: the test of the exemptions reads main's copy (engine.main_budget_text) and is red on a row main lacks, and on a row whose
file, function or list no longer exists. Not scanned: tools/tests (a test may assert).

What the scan cannot see: a message built far from where it is stored (a text kept in a variable, a dict or a constant and added
to a problem list by a name the scan does not know), a function that returns a message and is not named like one (see
RETURNS_MESSAGE), a cut made by `textwrap` or by `str.partition`, a list of problems built by a call to a helper in another file,
a message printed by a program that is not Python (workflows), and the wording itself: the scan proves the constructor is used,
not that `fix` is a good fix.

    python -m pytest tools/tests/test_failure_messages.py
"""
import ast
import json
import re
import sys
from collections import Counter
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402
import failure  # noqa: E402
from failure import FailureError, fail  # noqa: E402

REPO = TOOLS.parent
RULE = "repo-04-every-failure-says-where-what-fix-rule"
EXEMPTIONS_NAME = "failure-scan-exemptions.json"
EXEMPTIONS_PATH = TOOLS / EXEMPTIONS_NAME
KINDS = ("file", "function", "list")


def load_exemptions(text: str) -> list:
    """The rows of tools/failure-scan-exemptions.json: `file` (a tool the scan does not read), `function` (a function the scan does not
    read: file + function) and `list` (a list that has a problem-list name and is not one: file + function + name). Each has a `why`."""
    rows = json.loads(text)
    if not isinstance(rows, list):
        raise ValueError("the exemptions are a list of rows")
    return rows


def row_key(row: dict) -> tuple:
    return (row.get("kind"), row.get("file"), row.get("function", ""), row.get("name", ""))


def row_text(row: dict) -> str:
    return " ".join("%s=%s" % (k, row[k]) for k in ("kind", "file", "function", "name") if row.get(k))


EXEMPTIONS = load_exemptions(EXEMPTIONS_PATH.read_text(encoding="utf-8"))


def scope(exemptions=None, root: Path = TOOLS) -> tuple:
    """Every tools/*.py that is not a `file` exemption: derived from the folder, so a tool added later is scanned without an edit here."""
    skipped = {r["file"] for r in (EXEMPTIONS if exemptions is None else exemptions) if r.get("kind") == "file"}
    return tuple(sorted(p.name for p in root.glob("*.py") if p.name not in skipped))


SCOPE = scope()
# The places that may hold the template of a failure line, and the lists that look like problem lists and are not: exemption rows.
TEMPLATE = {(r["file"], r["function"]) for r in EXEMPTIONS if r.get("kind") == "function"}

PROBLEM_NAMES = {"found", "problems", "problem", "bad", "errors"}
# Problem lists that carry another name: (file, function, name). A list with such a name elsewhere is not a problem list.
OTHER_PROBLEM_LISTS = {
    ("births.py", "judge", "what"),
    ("births.py", "_entry_against_tree", "out"),
    ("churn.py", "differences", "out"),
    ("hook_contract.py", "churn_violations", "out"),
    ("backport_replay.py", "_replay", "notes"),
}
# Problem lists that share a name with a list that is not one: (file, function, name), from the exemption rows (kind `list`).
NOT_PROBLEM_LISTS = {(r["file"], r["function"], r["name"]) for r in EXEMPTIONS if r.get("kind") == "list"}
# Calls that return the text of a problem, per file. (churn.py's `say` is a progress callback, not one of them.)
MESSAGE_BUILDERS = {"folders.py": {"say"}, "range_diff.py": {"say"}}
RETURNS_MESSAGE = re.compile(r"say|rule_c\d+|_exception_of|quiet_anchor_problem|\w+_problem|judge_\w+")   # functions whose return is a message

PATTERNS = {
    "append": "text added to a problem list (found, problems, problem, bad, errors, or a list in OTHER_PROBLEM_LISTS): .append(), "
              ".extend(), `+= [...]`, `= [...]`, a list comprehension",
    "fail-text": "a text that starts with FAIL, anywhere, or print('FAIL', ...)",
    "raise": "raise <Exception>(text) of any class, sys.exit(text), parser.error(text)",
    "builder": "Finding(FAIL, ...), violate(..., detail) with a detail that is not '', say(...): the templates that carry a problem",
    "return": "a text returned by say, rule_cNN, _exception_of, quiet_anchor_problem, a *_problem function or a judge_* function",
}


# --------------------------------------------------------------------------------------------------- the scan
TEXT_METHODS = {"format", "join", "strip", "lstrip", "rstrip", "replace", "decode", "ljust", "rjust"}


def is_text(n) -> bool:
    """Is this expression a piece of text built here (a literal, an f-string, `%`, `+`, format, join, a cut of one)?"""
    if isinstance(n, ast.Constant):
        return isinstance(n.value, str) and bool(n.value)
    if isinstance(n, ast.JoinedStr):
        return True
    if isinstance(n, ast.BinOp) and isinstance(n.op, (ast.Mod, ast.Add)):
        return is_text(n.left) or is_text(n.right)
    if isinstance(n, ast.IfExp):
        return is_text(n.body) or is_text(n.orelse)
    if isinstance(n, ast.BoolOp):
        return any(is_text(v) for v in n.values)
    if isinstance(n, ast.Subscript):
        return is_text(n.value)
    if isinstance(n, ast.Call):
        f = n.func
        if isinstance(f, ast.Attribute) and f.attr in TEXT_METHODS:
            return True
        return isinstance(f, ast.Name) and f.id == "str" and not any(is_fail_call(a) for a in n.args)
    return False


def call_name(n):
    if not isinstance(n, ast.Call):
        return None
    f = n.func
    return f.id if isinstance(f, ast.Name) else f.attr if isinstance(f, ast.Attribute) else None


# fail() is the constructor; hook_contract.violation_failure and rule_failure return a Failure whose decision comes from the RULES table
# (a Failure refuses a decision with no file, and test_every_rule_of_the_table_names_a_decision_file reads the table), so a call of
# either is a message built by the constructor, like a call of fail().
FAILURE_BUILDERS = {"fail", "violation_failure", "rule_failure"}


# Calls that build a Failure from (.., what, fix) with the rule set inside: the position of their `fix` argument.
# failed(where, what, fix) of backport_replay, churn, folders and range_diff; rule_failure(rule_id, where, what, fix) of hook_contract.
FIX_AFTER = {"failed": 2, "rule_failure": 3}


def is_fail_call(n) -> bool:
    return isinstance(n, ast.Call) and call_name(n) in FAILURE_BUILDERS


def is_message(n, builders=frozenset()) -> bool:
    """A text, or a call of one of `builders`: and not a message that fail() builds."""
    if is_fail_call(n):
        return False
    if isinstance(n, ast.Call) and call_name(n) == "str" and n.args and is_fail_call(n.args[0]):
        return False
    return is_text(n) or (isinstance(n, ast.Call) and call_name(n) in builders) or (
        isinstance(n, ast.Tuple) and any(is_message(e, builders) for e in n.elts))


def leading_literal(n) -> str:
    if isinstance(n, ast.Constant) and isinstance(n.value, str):
        return n.value
    if isinstance(n, ast.JoinedStr) and n.values and isinstance(n.values[0], ast.Constant):
        return str(n.values[0].value)
    if isinstance(n, ast.BinOp) and isinstance(n.op, (ast.Mod, ast.Add)):
        return leading_literal(n.left)
    if isinstance(n, ast.IfExp):
        return leading_literal(n.body)
    return ""


HOLE = "\x00"
_SPEC = re.compile(r"%(?:\([^)]*\))?[-#0 +]*\d*(?:\.\d+)?[sdrfxXiog]|\{[^{}]*\}")


def skeletons(n) -> list:
    """The texts an expression can take with every value left out (each hole is HOLE): a literal, an f-string, `'..' % x`, `'..'.format(x)`,
    a `+` of those, either side of `a if c else b` and `a or b`. A fix that is only a hole has no skeleton worth judging: [HOLE]."""
    if isinstance(n, ast.Constant):
        return [n.value] if isinstance(n.value, str) else [HOLE]
    if isinstance(n, ast.JoinedStr):
        return ["".join(v.value if isinstance(v, ast.Constant) else HOLE for v in n.values)]
    if isinstance(n, ast.BinOp) and isinstance(n.op, ast.Mod):
        return [_SPEC.sub(HOLE, left) for left in skeletons(n.left)]
    if isinstance(n, ast.BinOp) and isinstance(n.op, ast.Add):
        return [a + b for a in skeletons(n.left) for b in skeletons(n.right)]
    if isinstance(n, ast.IfExp):
        return skeletons(n.body) + skeletons(n.orelse)
    if isinstance(n, ast.BoolOp):
        return [t for v in n.values for t in skeletons(v)]
    if isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute) and n.func.attr == "format" and isinstance(n.func.value, ast.Constant):
        return [_SPEC.sub(HOLE, str(n.func.value.value))]
    return [HOLE]


def has_cut(n) -> list:
    """Every slice with a bound inside the expression."""
    return [s for s in ast.walk(n) if isinstance(s, ast.Subscript) and isinstance(s.slice, ast.Slice)
            and (s.slice.lower is not None or s.slice.upper is not None)]


class Scan:
    """What one file shows: `sites` (pattern, line) of messages not built by fail(), `cuts`, `asserts`, `rules` (fail() calls
    with a rule that is not a decision file or a field that is empty)."""

    def __init__(self, name: str, text: str):
        self.name = name
        self.builders = MESSAGE_BUILDERS.get(name, set())
        self.tree = ast.parse(text)
        self.sites, self.cuts, self.asserts, self.rules, self.fixes = set(), set(), set(), set(), set()
        self.parent = {c: p for p in ast.walk(self.tree) for c in ast.iter_child_nodes(p)}
        self.constants = {}
        for stmt in self.tree.body:
            if isinstance(stmt, ast.Assign) and isinstance(stmt.value, ast.Constant) and isinstance(stmt.value.value, str):
                for target in stmt.targets:
                    if isinstance(target, ast.Name):
                        self.constants[target.id] = stmt.value.value
        self.messages = []          # (function node or None, expression that carries a message)
        self.run()

    def msg(self, e) -> bool:
        return is_message(e, self.builders)

    def function(self, n):
        while n in self.parent:
            n = self.parent[n]
            if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef)):
                return n
        return None

    def skip(self, n) -> bool:
        f = self.function(n)
        return f is not None and (self.name, f.name) in TEMPLATE

    def site(self, pattern: str, n, carried=()):
        if self.skip(n):
            return
        self.sites.add((n.lineno, pattern))
        for expr in carried:
            self.messages.append((self.function(n), expr))

    def is_problem_list(self, recv, n) -> bool:
        name = ast.unparse(recv)
        f = self.function(n)
        if f is not None and (self.name, f.name, name) in NOT_PROBLEM_LISTS:
            return False
        if isinstance(recv, ast.Attribute) and recv.attr in PROBLEM_NAMES:
            return True                     # `res.problems.append(...)`: the list of an object
        return name in PROBLEM_NAMES or (f is not None and (self.name, f.name, name) in OTHER_PROBLEM_LISTS)

    def run(self):
        for n in ast.walk(self.tree):
            if isinstance(n, ast.Assert):
                if not self.skip(n):
                    self.asserts.add(n.lineno)
            elif isinstance(n, ast.Call):
                self.call(n)
            elif isinstance(n, ast.AugAssign) and isinstance(n.op, ast.Add) and self.is_problem_list(n.target, n):
                self.list_value(n.value, n)
            elif isinstance(n, ast.Assign) and any(self.is_problem_list(t, n) for t in n.targets):
                self.list_value(n.value, n)
            elif isinstance(n, ast.Return) and n.value is not None:
                f = self.function(n)
                if f is not None and RETURNS_MESSAGE.fullmatch(f.name) and self.msg(n.value):
                    self.site("return", n, [n.value])
            if isinstance(n, (ast.Constant, ast.JoinedStr, ast.BinOp, ast.IfExp)) and is_text(n):
                self.fail_text(n)
        self.cut_sites()

    def list_value(self, v, n):
        elts = v.elts if isinstance(v, (ast.List, ast.Tuple)) else [v.elt] if isinstance(v, ast.ListComp) else []
        for e in elts:
            if self.msg(e):
                self.site("append", e, [e])

    def fail_text(self, n):
        parent = self.parent.get(n)
        if isinstance(parent, (ast.BinOp, ast.IfExp, ast.JoinedStr, ast.Expr)) or isinstance(parent, ast.Compare):
            return                          # the outer expression decides; an Expr is a docstring
        if leading_literal(n).startswith("FAIL"):
            lit = leading_literal(n)
            if lit.startswith("FAIL ") or lit.startswith("FAIL:") or lit == "FAIL":
                if not (isinstance(parent, ast.Call) and call_name(parent) == "print") and lit == "FAIL":
                    return                  # the level marker (FAIL, WARN = ...), not a message
                self.site("fail-text", n, [n])

    def call(self, n):
        name = call_name(n)
        if name == "fail":
            self.fail_call(n)
        elif name in FIX_AFTER:
            fix = n.args[FIX_AFTER[name]] if len(n.args) > FIX_AFTER[name] else next((k.value for k in n.keywords if k.arg == "fix"), None)
            if fix is not None:
                self.check_fix(fix, n.lineno)
        elif name in ("append", "extend") and isinstance(n.func, ast.Attribute) and n.args \
                and self.is_problem_list(n.func.value, n):
            arg = n.args[0]
            elts = arg.elts if (name == "extend" and isinstance(arg, (ast.List, ast.Tuple))) \
                else [arg.elt] if isinstance(arg, (ast.ListComp, ast.GeneratorExp)) else [arg]
            for e in elts:
                if self.msg(e):
                    self.site("append", e, [e])
        elif name == "print" and n.args and (isinstance(n.args[0], ast.Constant) and n.args[0].value == "FAIL"):
            self.site("fail-text", n, list(n.args))
        elif name == "Finding" and n.args and isinstance(n.args[0], ast.Name) and n.args[0].id == "FAIL":
            self.site("builder", n, list(n.args[2:]))
        elif name == "violate":
            carried = [n.args[4]] if len(n.args) > 4 else [k.value for k in n.keywords if k.arg == "detail"]
            if any(not (isinstance(c, ast.Constant) and c.value == "") for c in carried):
                self.site("builder", n, carried)
        elif name in self.builders:
            self.site("builder", n, list(n.args))
        elif name in ("exit", "error") and n.args and self.msg(n.args[0]):
            self.site("raise", n, [n.args[0]])
        if isinstance(self.parent.get(n), ast.Raise) and self.parent[n].exc is n and n.args:
            if any(self.msg(a) for a in n.args) or any(self.msg(k.value) for k in n.keywords):
                self.site("raise", n, list(n.args))

    def check_fix(self, expr, line: int):
        """A fix that is only a hole (a variable, a call) is judged by fail() when it runs; any text in it is judged here."""
        for sk in skeletons(expr):
            text = sk.replace(HOLE, "<x>")
            refused = failure.why_not_a_fix(text)
            if refused and re.search(r"[A-Za-z]", sk.replace(HOLE, "")):
                self.fixes.add((line, "the fix %r is %s" % (text, refused)))

    def fail_call(self, n):
        args = dict(zip(("where", "what", "fix", "rule"), n.args))
        args.update({k.arg: k.value for k in n.keywords if k.arg})
        rule = args.get("rule")
        if len(args) < 4 or any(isinstance(a, ast.Starred) for a in n.args):
            self.rules.add((n.lineno, "fail() is not called with where, what, fix and rule"))
            return
        for field in ("where", "what", "fix"):
            v = args[field]
            if isinstance(v, ast.Constant) and not (isinstance(v.value, str) and v.value.strip()):
                self.rules.add((n.lineno, "fail() has an empty `%s`" % field))
        self.check_fix(args["fix"], n.lineno)
        lit = rule.value if isinstance(rule, ast.Constant) and isinstance(rule.value, str) else \
            self.constants.get(rule.id) if isinstance(rule, ast.Name) else None
        if lit is None:
            self.rules.add((n.lineno, "the rule of fail() is neither a text nor a constant of this file: its file cannot be checked"))
        elif not failure.rule_exists(lit):
            self.rules.add((n.lineno, "the rule %r names no file docs/decisions/%s.md" % (lit, lit)))

    def cut_sites(self):
        """A cut inside a message, or inside what a name used by a message was given in the same function."""
        for func, expr in self.messages:
            seen, todo = set(), [expr]
            while todo:
                e = todo.pop()
                for s in has_cut(e):
                    self.cuts.add((s.lineno, s.col_offset))
                if func is None:
                    continue
                for name in {x.id for x in ast.walk(e) if isinstance(x, ast.Name)} - seen:
                    seen.add(name)
                    for a in ast.walk(func):
                        if isinstance(a, ast.Assign) and any(isinstance(t, ast.Name) and t.id == name for t in a.targets):
                            todo.append(a.value)


def scan_source(name: str, text: str) -> Scan:
    return Scan(name, text)


def scan_tools(root: Path = TOOLS, names=None) -> dict:
    return {name: Scan(name, (root / name).read_text(encoding="utf-8")) for name in (scope(root=root) if names is None else names)}


def site_lines(results: dict, attr: str) -> list:
    """One line per site, `tools/<file>:<line>: <what>`; a line that two patterns see (a `found.append(say(...))`) is one site."""
    out = []
    for name, sc in results.items():
        by_line = {}
        for item in sorted(getattr(sc, attr)):
            line, what = (item, "bare assert") if attr == "asserts" else (item[0], "cut of a message" if attr == "cuts" else item[1])
            by_line.setdefault(line, [])
            if what not in by_line[line]:
                by_line[line].append(what)
        out += ["tools/%s:%d: %s" % (name, line, ", ".join(whats)) for line, whats in sorted(by_line.items())]
    return out


def per_file(lines: list) -> str:
    counts = Counter(l.split(":")[0] for l in lines)
    return ", ".join("%s %d" % (k, v) for k, v in sorted(counts.items()))


def report(where: str, what: str, fix: str, lines: list):
    pytest.fail(str(fail(where, what, fix, RULE)) + "\n" + "\n".join(lines), pytrace=False)


# --------------------------------------------------------------------------------------------------- the rules
@pytest.fixture(scope="module")
def results():
    return scan_tools()


def test_every_message_is_built_by_fail(results):
    lines = site_lines(results, "sites")
    if lines:
        report("tools/ (the series tools)",
               "%d failure messages are not built through fail(): %s" % (len(lines), per_file(lines)),
               "replace each site below with fail(where, what, fix, rule) from tools/failure.py, where `fix` is the next command or the "
               "edit to make and `rule` the decision id; a site is a text added to a problem list, a FAIL print, a raise with text, "
               "or a message builder", lines)


def test_no_message_is_cut(results):
    lines = site_lines(results, "cuts")
    if lines:
        report("tools/ (the series tools)",
               "%d slice cuts of a text a failure prints: %s" % (len(lines), per_file(lines)),
               "print the whole text: delete the [:N] / [-N:] cut at each site below (a long text is a reason to split it, not to cut it)",
               lines)


def test_no_bare_assert(results):
    lines = site_lines(results, "asserts")
    if lines:
        report("tools/ (the series tools)",
               "%d bare asserts: a failed assert prints no where, no fix and no rule: %s" % (len(lines), per_file(lines)),
               "turn each site below into `if not <condition>: raise SystemExit(str(fail(...)))`, or return the fail(...) to the caller",
               lines)


def test_every_fail_call_names_a_decision(results):
    lines = site_lines(results, "rules")
    if lines:
        report("tools/ (the series tools)",
               "%d fail() calls with a rule that names no decision or with an empty field: %s" % (len(lines), per_file(lines)),
               "give each call below the id of a file in docs/decisions/ (without .md) and a non-empty where, what and fix",
               lines)


def test_no_fix_is_a_placeholder(results):
    lines = site_lines(results, "fixes")
    if lines:
        report("tools/ (the series tools)",
               "%d fix texts are placeholders (a pointer, a stand-in, an empty or one-word fix): %s" % (len(lines), per_file(lines)),
               "replace each fix below with the command to run or the edit to make, read from what the check does: a path, a key, a value; "
               "'see the script', 'see above', 'see <file>', 'fix it', 'TODO', 'n/a' and a single word say neither", lines)


def test_the_scope_is_every_tool_and_names_the_three_that_were_left_out():
    on_disk = sorted(p.name for p in TOOLS.glob("*.py"))
    skipped = {r["file"] for r in EXEMPTIONS if r.get("kind") == "file"}
    left_out = [n for n in on_disk if n not in SCOPE and n not in skipped]
    must = [n for n in ("split.py", "export_paths.py", "hook_tests_judge.py") if n not in SCOPE]
    if left_out or must:
        report("tools/tests/test_failure_messages.py scope()",
               "the scan leaves out %s" % ", ".join(sorted(set(left_out + must))),
               "keep SCOPE derived from tools/*.py (scope()); a tool is out of it only by a `file` row of tools/%s, which may not grow" % EXEMPTIONS_NAME,
               ["tools/%s: not scanned" % n for n in sorted(set(left_out + must))])


# --------------------------------------------------------------------------------------------------- the exemptions
def exemption_lines(rows: list, text: str, main_rows, root: Path = TOOLS) -> list:
    """One line per fault of the exemption rows, as `tools/failure-scan-exemptions.json:<line>: <fault>`: a row that is not whole
    (kind, fields, a non-empty why), a row whose case no longer exists (stale: remove the row), and, when main has a copy
    (`main_rows` is not None), a row that main does not have (the list may only shrink)."""
    starts = [i + 1 for i, l in enumerate(text.splitlines()) if l.strip() == "{"]
    main_keys = None if main_rows is None else {row_key(m) for m in main_rows}
    out = []
    for i, row in enumerate(rows):
        at = "tools/%s:%d" % (EXEMPTIONS_NAME, starts[i] if i < len(starts) else i + 1)
        kind = row.get("kind")
        need = {"file": ("file",), "function": ("file", "function"), "list": ("file", "function", "name")}.get(kind)
        if need is None:
            out.append("%s: kind %r is not one of %s" % (at, kind, ", ".join(KINDS)))
            continue
        absent = [f for f in need if not (isinstance(row.get(f), str) and row[f].strip())]
        if absent:
            out.append("%s: the row %s has no %s" % (at, row_text(row), ", ".join(absent)))
            continue
        if not (isinstance(row.get("why"), str) and row["why"].strip()):
            out.append("%s: the row %s has no `why`" % (at, row_text(row)))
        path = root / row["file"]
        if not path.is_file():
            out.append("%s: stale: %s names a file that does not exist; remove the row" % (at, row_text(row)))
        elif kind != "file":
            tree = ast.parse(path.read_text(encoding="utf-8"))
            funcs = [f for f in ast.walk(tree) if isinstance(f, (ast.FunctionDef, ast.AsyncFunctionDef)) and f.name == row["function"]]
            if not funcs:
                out.append("%s: stale: %s names a function that does not exist; remove the row" % (at, row_text(row)))
            elif kind == "list" and not any(ast.unparse(x) == row["name"] for f in funcs for x in ast.walk(f) if isinstance(x, (ast.Name, ast.Attribute))):
                out.append("%s: stale: %s names a list that the function no longer has; remove the row" % (at, row_text(row)))
        if main_keys is not None and row_key(row) not in main_keys:
            out.append("%s: the row %s is not on origin/main: the exemptions may only shrink, so fix the site instead of exempting it" % (at, row_text(row)))
    return out


def main_exemptions():
    """Main's rows, or None while main has no copy of the file (the change that creates it: nothing to compare with yet)."""
    engine.ensure_main_ref()
    text = engine.main_budget_text(EXEMPTIONS_NAME)
    return None if text is None else load_exemptions(text)


def test_the_exemptions_are_whole_current_and_only_shrink():
    lines = exemption_lines(EXEMPTIONS, EXEMPTIONS_PATH.read_text(encoding="utf-8"), main_exemptions())
    if lines:
        report("tools/%s" % EXEMPTIONS_NAME, "%d faults in the rows that let a file or a call skip the scan" % len(lines),
               "give each row a kind, its fields and a `why`, remove the rows whose case is gone, and delete (never add) a row that origin/main lacks: "
               "fix the site the scan names, a row is not a fix", lines)


def test_the_scan_covers_the_files_it_names():
    missing = [n for n in SCOPE if not (TOOLS / n).is_file()]
    if missing:
        report("tools/tests/test_failure_messages.py SCOPE", "the scan names files that do not exist: %s" % ", ".join(missing),
               "delete the name from SCOPE, or restore the file", [])


# --------------------------------------------------------------------------------------------------- the scan on small sources
def lines_of(text: str, attr: str, name: str = "x.py") -> list:
    name = {"x.py": "folders.py"}.get(name, name)      # `say` is a builder in folders.py and range_diff.py
    sc = scan_source(name, text)
    return sorted(getattr(sc, attr))


@pytest.mark.parametrize("text, pattern", [
    ("def f():\n    found = []\n    found.append('bad thing')\n", "append"),
    ("def f(p):\n    problems = []\n    problems.append('%s is bad' % p)\n", "append"),
    ("def f(p):\n    found = []\n    found += ['%s is bad' % x for x in p]\n", "append"),
    ("def f(p):\n    found = []\n    found.extend(['%s is bad' % p])\n", "append"),
    ("def f(p):\n    found = ['%s is bad' % p]\n", "append"),
    ("def f(p):\n    found = []\n    found.append(say('a', 'b', 'c'))\n", "append"),
    ("def f(p):\n    print('FAIL %s' % p)\n", "fail-text"),
    ("def f(p):\n    print('FAIL', p)\n", "fail-text"),
    ("def f(p):\n    return 'FAIL ' + p\n", "fail-text"),
    ("def f(p):\n    raise SystemExit('refused: %s' % p)\n", "raise"),
    ("def f(p):\n    raise KeyError('no folder %s' % p)\n", "raise"),
    ("def f(p):\n    raise MyError(say('a', 'b', 'c'))\n", "raise"),
    ("def f(p):\n    raise SystemExit(str(p))\n", "raise"),
    ("import sys\ndef f(p):\n    sys.exit('refused')\n", "raise"),
    ("def f(ap, p):\n    ap.error('%s needs --x' % p)\n", "raise"),
    ("def f():\n    return Finding(FAIL, 1, 'w', 'what', 'fix')\n", "builder"),
    ("def f(rule):\n    def violate(rule, file, function, txt, detail='', hs=()):\n        pass\n    violate(rule, 'f', 'g', 't', 'detail')\n", "builder"),
    ("def say(a, b, c):\n    return '%s: %s' % (a, b)\n", "return"),
    ("def rule_c13(r):\n    return 'a rewrite %s' % r\n", "return"),
    ("def quiet_anchor_problem(v):\n    return 'it is not an object'\n", "return"),
])
def test_the_scan_sees_each_pattern(text, pattern):
    assert pattern in {p for _, p in lines_of(text, "sites")}, "the scan misses the pattern %r in %r" % (pattern, text)


@pytest.mark.parametrize("text", [
    "def f(p):\n    found = []\n    found.append(fail('w', 'what', 'edit the line', %r))\n" % RULE,
    "def f(p):\n    raise SystemExit(str(fail('w', 'what', 'edit the line', %r)))\n" % RULE,
    "def f(p):\n    raise SystemExit(fail('w', 'what', 'edit the line', %r))\n" % RULE,
    "def f(p):\n    print(fail('w', 'what', 'edit the line', %r))\n" % RULE,
    "def f(p):\n    out = []\n    out.append('not a problem list')\n    return out\n",
    "def f(p):\n    lines = ['info %s' % p]\n    print('ok: %s' % p)\n    return lines\n",
    "FAIL, WARN = 'FAIL', 'WARN'\n",
    "def f():\n    '''FAIL is the word the docstring uses'''\n",
    "def f(p):\n    raise SystemExit(2)\n",
    # violation_failure and rule_failure (hook_contract.py) take the decision from RULES: the scan accepts them
    "def f(v):\n    found = []\n    found.append(violation_failure(v))\n    return found\n",
    "def f(v):\n    problems = [violation_failure(x) for x in v]\n    return problems\n",
    "def f(v):\n    found = []\n    found.append(rule_failure('C12', 'w', 'what', 'fix'))\n    return found\n",
    "def f(v):\n    raise SystemExit(str(violation_failure(v)))\n",
    "def f(v):\n    print(violation_failure(v))\n",
])
def test_the_scan_leaves_what_fail_builds(text):
    assert lines_of(text, "sites") == []


@pytest.mark.parametrize("text", [
    "def f(v):\n    found = []\n    found.append('%s is bad' % v)\n    return found\n",
    "def f(v):\n    found = []\n    found.append('FAIL ' + str(violation_failure(v)))\n    return found\n",
    "def f(v):\n    return 'FAIL ' + str(rule_failure('C12', 'w', 'x', 'y'))\n",
])
def test_the_scan_still_sees_a_text_next_to_violation_failure(text):
    assert lines_of(text, "sites") != []


def test_every_rule_of_the_table_names_a_decision_file():
    import hook_contract
    missing = sorted(rid for rid, r in hook_contract.RULES.items() if not failure.rule_exists(r.decision))
    assert missing == [], str(fail("tools/hook_contract.py RULES", "the rules %s name no file in docs/decisions/" % ", ".join(missing),
                                   "give each rule the id of its decision file, without the .md", RULE))


def test_the_scan_sees_a_cut_in_a_message_and_in_what_it_uses():
    direct = "def f(p):\n    found = []\n    found.append('%s' % p[:10])\n"
    named = "def f(p):\n    text = p.strip()[:80]\n    found = []\n    found.append('bad %s' % text)\n"
    joined = "def f(p):\n    raise SystemExit('%s' % ', '.join(p[:3]))\n"
    unrelated = "def f(p):\n    key = p[:12]\n    found = []\n    found.append(fail('w', 'x', 'edit the line', %r))\n    return key\n" % RULE
    assert len(lines_of(direct, "cuts")) == 1
    assert len(lines_of(named, "cuts")) == 1
    assert len(lines_of(joined, "cuts")) == 1
    assert lines_of(unrelated, "cuts") == []


def test_the_scan_sees_a_bare_assert():
    assert lines_of("def f(x):\n    assert x\n", "asserts") == [2]
    assert lines_of("def f(x):\n    if not x:\n        raise SystemExit(1)\n", "asserts") == []


def test_the_scan_checks_the_rule_of_each_fail_call():
    bad = "def f():\n    fail('w', 'x', 'edit the line', 'no-such-decision')\n"
    good = "def f():\n    fail('w', 'x', 'edit the line', %r)\n" % RULE
    constant = "R = %r\ndef f():\n    fail('w', 'x', 'edit the line', R)\n" % RULE
    dynamic = "def f(r):\n    fail('w', 'x', 'edit the line', r)\n"
    empty = "def f():\n    fail('', 'x', 'edit the line', %r)\n" % RULE
    short = "def f():\n    fail('w', 'x')\n"
    assert len(lines_of(bad, "rules")) == 1
    assert lines_of(good, "rules") == [] and lines_of(constant, "rules") == []
    assert len(lines_of(dynamic, "rules")) == 1
    assert len(lines_of(empty, "rules")) == 1
    assert len(lines_of(short, "rules")) == 1


def test_the_template_of_failure_py_is_the_only_one_allowed():
    template = "def _render(w):\n    return 'FAIL %s' % w\n"
    elsewhere = "def other(w):\n    return 'FAIL %s' % w\n"
    assert lines_of(template, "sites", "failure.py") == []
    assert lines_of(elsewhere, "sites", "failure.py") != []


# --------------------------------------------------------------------------------------------------- fail()
def test_fail_prints_where_what_fix_and_rule_whole():
    long = " ".join(["word"] * 1000)
    got = fail("tools/engine.py:12", "the folder is red", "run `python tools/engine.py check`", "hook-02-shape-and-contract")
    assert str(got) == ("FAIL tools/engine.py:12: the folder is red. Fix: run `python tools/engine.py check`. "
                        "Rule: docs/decisions/hook-02-shape-and-contract.md")
    assert long in str(fail(long, long, long, "hook-02-shape-and-contract"))
    assert str(fail(long, long, long, "hook-02-shape-and-contract")).count(long) == 3


def test_fail_is_immutable():
    got = fail("w", "x", "edit the line", "hook-02-shape-and-contract")
    with pytest.raises(Exception):
        got.where = "other"
    assert got == fail("w", "x", "edit the line", "hook-02-shape-and-contract")


@pytest.mark.parametrize("args", [
    ("", "what", "edit the line", "hook-02-shape-and-contract"),
    ("where", "  ", "edit the line", "hook-02-shape-and-contract"),
    ("where", "what", "", "hook-02-shape-and-contract"),
    ("where", "what", "fix", ""),
    (None, "what", "edit the line", "hook-02-shape-and-contract"),
    ("where", "what", ["fix"], "hook-02-shape-and-contract"),
])
def test_fail_refuses_an_empty_field(args):
    with pytest.raises(FailureError) as err:
        fail(*args)
    text = str(err.value)
    assert text.startswith("FAIL ") and "Fix: " in text and text.endswith("Rule: docs/decisions/%s.md" % RULE)
    assert (REPO / "docs" / "decisions" / (RULE + ".md")).is_file()


@pytest.mark.parametrize("rule", ["no-such-decision", "hook-02-shape-and-contract.md", "../README", "docs/decisions/hook-02", "HOOK-02"])
def test_fail_refuses_a_rule_with_no_decision_file(rule):
    with pytest.raises(FailureError) as err:
        fail("where", "what", "edit the line", rule)
    assert repr(rule) in str(err.value) and "Fix: pass the id of a file in docs/decisions/" in str(err.value)


def test_every_decision_file_can_be_named():
    for path in sorted((REPO / "docs" / "decisions").glob("*.md")):
        assert str(fail("w", "x", "edit the line", path.stem)).endswith("docs/decisions/%s.md" % path.stem), path.name


# --------------------------------------------------------------------------------------------------- the fix text is judged
PLACEHOLDERS = ["see the script", "See above.", "see above", "see the docs", "see docs", "see tools/engine.py", "see <file>", "see %s", "fix it", "TODO", "todo: write it",
                "n/a", "N/A", "", "   ", "x", "run", "fix", "read the docs", "refer to the script", "see the README"]
FIXES = ["run `python tools/engine.py check`", "delete the line", "write the relation in FOLDER.json", "see tools/x.py for the table of shapes",
         "check the budget of the file against main's", "edit HOOKS.json and set `test`"]


@pytest.mark.parametrize("text", [t for t in PLACEHOLDERS if t.strip() and t != "todo: write it"])
def test_fail_refuses_a_placeholder_fix(text):
    with pytest.raises(FailureError) as err:
        fail("where", "what", text, RULE)
    line = str(err.value)
    assert line.startswith("FAIL ") and "the fix %r is " % text in line and line.endswith("Rule: docs/decisions/%s.md" % RULE), line


@pytest.mark.parametrize("text", ["", "   "])
def test_fail_refuses_an_empty_fix(text):
    with pytest.raises(FailureError) as err:
        fail("where", "what", text, RULE)
    assert "the field `fix` is" in str(err.value)


@pytest.mark.parametrize("text", FIXES)
def test_fail_takes_a_real_fix(text):
    assert str(fail("where", "what", text, RULE)) == "FAIL where: what. Fix: %s. Rule: docs/decisions/%s.md" % (text, RULE)


@pytest.mark.parametrize("fix", ["'see the script'", "'see above'", "'see the docs'", "'TODO'", "'fix it'", "'n/a'", "'ok'", "'see ' + name", "'see %s' % name",
                                 "'see {}'.format(name)", "f'see {name}'", "'see the script' if a else 'edit the line'"])
def test_the_scan_sees_a_placeholder_fix(fix):
    assert len(lines_of("def f(name, a):\n    fail('w', 'x', %s, %r)\n" % (fix, RULE), "fixes")) == 1, fix


@pytest.mark.parametrize("fix", ["'run `git status`'", "'edit ' + name", "'delete %s' % name", "f'write {name} in FOLDER.json'", "fix_of(name)", "name",
                                 "'run `x`' if a else 'edit the line'"])
def test_the_scan_leaves_a_real_or_computed_fix(fix):
    assert lines_of("def f(name, a):\n    fail('w', 'x', %s, %r)\n" % (fix, RULE), "fixes") == [], fix


def test_the_scan_judges_the_fix_of_failed_and_rule_failure():
    assert len(lines_of("def f():\n    return failed('w', 'x', 'see the script')\n", "fixes")) == 1
    assert len(lines_of("def f():\n    return rule_failure('C1', 'w', 'x', 'TODO')\n", "fixes")) == 1
    assert lines_of("def f():\n    return failed('w', 'x', 'edit the line')\n", "fixes") == []
    assert lines_of("def f():\n    return rule_failure('C1', 'w', 'x', rule_fix('C1'))\n", "fixes") == []


def test_the_scan_sees_the_problem_list_of_an_object():
    assert lines_of("def f(res):\n    res.problems.append('%s cannot be read' % res)\n", "sites") != []
    assert lines_of("def f(res):\n    res.problems.append(fail('w', 'x', 'edit the line', %r))\n" % RULE, "sites") == []
    assert lines_of("def judge_gtest(r):\n    return 'it did not pass'\n", "sites") != []


# --------------------------------------------------------------------------------------------------- the scope
def test_a_tool_added_to_the_folder_is_in_the_scope(tmp_path):
    for name in ("a.py", "b.py", "c.txt"):
        (tmp_path / name).write_text("x = 1\n", encoding="utf-8")
    assert scope([], tmp_path) == ("a.py", "b.py")
    assert scope([{"kind": "file", "file": "b.py", "why": "w"}], tmp_path) == ("a.py",)
    assert {"split.py", "export_paths.py", "hook_tests_judge.py"} <= set(scope([]))


def test_the_scan_names_a_tool_that_prints_a_failure_without_fail(tmp_path):
    (tmp_path / "tool.py").write_text("def f(p):\n    print('FAIL %s' % p)\n", encoding="utf-8")
    assert site_lines(scan_tools(tmp_path), "sites") == ["tools/tool.py:2: fail-text"]


# --------------------------------------------------------------------------------------------------- the exemptions, on small lists
ROWS = [{"kind": "function", "file": "failure.py", "function": "_render", "why": "the template"},
        {"kind": "list", "file": "births.py", "function": "_signature", "name": "found", "why": "matches, not problems"}]


def lines_for(rows, main_rows):
    return exemption_lines(rows, json.dumps(rows, indent=2), main_rows)


def test_the_exemptions_of_this_checkout_pass_their_own_rules_without_main():
    assert exemption_lines(EXEMPTIONS, EXEMPTIONS_PATH.read_text(encoding="utf-8"), None) == []


def test_an_exemption_main_lacks_is_red_and_one_it_has_is_not():
    assert lines_for(ROWS, ROWS) == []
    assert lines_for(ROWS, ROWS[:1])[0].endswith("the exemptions may only shrink, so fix the site instead of exempting it")
    extra = ROWS + [{"kind": "file", "file": "engine.py", "why": "to make the scan green"}]
    got = lines_for(extra, ROWS)
    assert len(got) == 1 and "kind=file file=engine.py is not on origin/main" in got[0], got


def test_a_row_dropped_from_the_list_is_fine():
    assert lines_for(ROWS[:1], ROWS) == []
    assert lines_for([], ROWS) == []


def test_main_with_no_copy_yet_accepts_the_list():
    assert lines_for(ROWS, None) == []


@pytest.mark.parametrize("row, needle", [
    ({"kind": "other", "file": "failure.py", "why": "w"}, "kind 'other'"),
    ({"kind": "function", "file": "failure.py", "why": "w"}, "has no function"),
    ({"kind": "function", "file": "failure.py", "function": "_render", "why": ""}, "has no `why`"),
    ({"kind": "function", "file": "failure.py", "function": "_render"}, "has no `why`"),
    ({"kind": "file", "file": "gone.py", "why": "w"}, "stale: kind=file file=gone.py names a file that does not exist"),
    ({"kind": "function", "file": "failure.py", "function": "_gone", "why": "w"}, "names a function that does not exist"),
    ({"kind": "list", "file": "births.py", "function": "_signature", "name": "gone", "why": "w"}, "names a list that the function no longer has"),
])
def test_a_row_that_is_not_whole_or_not_current_is_red(row, needle):
    got = exemption_lines([row], json.dumps([row], indent=2), None)
    assert len(got) == 1 and needle in got[0] and got[0].startswith("tools/%s:2: " % EXEMPTIONS_NAME), got


# --------------------------------------------------------------------------------------------------- the judge
def judge_series(tmp_path):
    """A series whose one hook names a wrapper test that no result has: the judge is red for it."""
    series = tmp_path / "series"
    (series / "a").mkdir(parents=True)
    (series / "SERIES").write_text("a\n", encoding="utf-8")
    (series / "a" / "HOOKS.json").write_text(json.dumps([{"file": "x.cpp", "test": "wrapper:tests/test_x.py::test_x"}]), encoding="utf-8")
    return series


FOUR_PARTS = re.compile(r"FAIL (?P<where>.+?): (?P<what>.+?)\. Fix: (?P<fix>.+?)\. Rule: docs/decisions/(?P<rule>[a-z0-9-]+)\.md")


def test_every_red_item_of_the_judge_says_where_what_fix_and_rule(tmp_path, capsys):
    import hook_tests_judge
    series = judge_series(tmp_path)
    code = hook_tests_judge.main(["--series", str(series), "--summary", "", "--min-named", "2"])
    out = capsys.readouterr().out.splitlines()
    verdict = [l for l in out if l.startswith("HOOK TESTS ")]
    items = [l for l in out if not l.startswith("HOOK TESTS ")]
    assert code == 1 and len(verdict) == 1 and verdict[0].startswith("HOOK TESTS RED: "), out
    assert len(items) == 2, out        # the row of the missing test, and the series that names fewer tests than --min-named
    for line in items:
        got = FOUR_PARTS.fullmatch(line)
        assert got, line
        assert failure.rule_exists(got["rule"]) and not failure.why_not_a_fix(got["fix"]), line
    assert any("a/HOOKS.json" in l and "wrapper:tests/test_x.py::test_x" in l for l in items), items


def test_the_judge_reads_its_rule_from_the_series_when_it_runs_from_tools_alone(tmp_path):
    """The CI judge is main's tools/ in a sparse checkout (no docs/ beside it): its failures still name an existing decision file."""
    import shutil
    import subprocess
    sparse = tmp_path / "main-tools"
    sparse.mkdir()
    for name in ("hook_tests_judge.py", "failure.py"):
        shutil.copy(TOOLS / name, sparse / name)
    series = judge_series(tmp_path)
    (series / "docs" / "decisions").mkdir(parents=True)
    (series / "docs" / "decisions" / "hook-04-one-test-per-hook.md").write_text("# hook-04\n", encoding="utf-8")
    done = subprocess.run([sys.executable, "-B", str(sparse / "hook_tests_judge.py"), "--series", str(series), "--summary", ""],
                          capture_output=True, text=True, cwd=str(tmp_path))
    assert done.returncode == 1 and "Traceback" not in done.stderr, done.stderr
    first = done.stdout.splitlines()[0]
    assert FOUR_PARTS.fullmatch(first) and first.endswith("Rule: docs/decisions/hook-04-one-test-per-hook.md"), done.stdout
