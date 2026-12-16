"""No seconds in the series' Python tests, only outcomes (docs/decisions/test-01-no-seconds-in-tests.md).

A test that waits a fixed time, or that fails above a fixed time, depends on the load of the runner and not on the product. This test reads the
syntax tree (ast) of every Python test file of the series, never a comment, and is red on three KINDS:

  sleep    time.sleep / asyncio.sleep (also a bare `sleep` imported from either, and `wait_for_timeout`) with a nonzero number as the delay:
           a literal (0.5), a constant expression (0.1 * 3, -(-2)), or a name that is one (a module constant, or a local assigned once).
  elapsed  a comparison (< <= > >= == !=) of an elapsed time with a nonzero number: `time.monotonic() - t0 > 5`, or a name assigned from such a
           difference (`elapsed = t1 - t0` where t0 / t1 come from a clock; `ms = elapsed * 1000`), against a literal or a constant. The clocks are
           time.time / monotonic / perf_counter / process_time (and their _ns), datetime.now / utcnow.
  timeout  a nonzero literal or constant that a call hands to a wait: a keyword `timeout` / `deadline` (or `*_timeout`, `timeout_*`, `*_deadline`),
           or the first number of `.wait(5)` / `.join(5)` / `.result(5)` / `wait_for(x, 5)` / `asyncio.timeout(5)`; and a deadline made from a
           clock and a number (`time.monotonic() + 10`).

What does not count: a zero (sleep(0), timeout=0), `None`, a bool; a timeout that is a function's default (`def wait(timeout=5)`: the call that
hands it on is the case, and only when it names a number); a name the scan cannot trace to a number (a parameter, an attribute, a call's result:
`self.timeout`, `LIMITS.max`); a decorator (`@pytest.mark.timeout(60)`: the harness's own limit); a clock read with no number beside it.

A case is (file, enclosing function, kind), never a line: `Class.method`, `outer.inner`, `<module>` for code outside any function. The cases that exist
today are in tools/no-seconds-exceptions.json, one row each with its "why". The list only shrinks: main's copy is read
through engine.main_budget_text (the compare ref the budgets use: origin/main, fetched once at depth 1 if it is not there, and the
test stops with a failure if it still is not) and a row main does not have is red. While main has no copy (the commit that creates the list) any rows
are accepted. A row whose case no longer exists is red too: the list burns down.

Scope: every tools/tests/**/*.py, and every test_*.py / *_test.py of the series outside tools/ (the CI scripts' tests under platform/ci/src/scripts/,
a feature's own tests under <folder>/src/). The series repository holds only files of ours (a Mozilla file is a line of a hooks.patch, not a file),
so nothing is left out for being Mozilla's; `.git`, `__pycache__` and the directories of an untracked build are skipped.

    python -m pytest tools/tests/test_no_seconds_in_tests.py
"""
import ast
import json
import os
import re
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402
from failure import fail  # noqa: E402

ROOT = TOOLS.parent
EXCEPTIONS = TOOLS / "no-seconds-exceptions.json"
EXCEPTIONS_NAME = "no-seconds-exceptions.json"
RULE = "test-01-no-seconds-in-tests"
RULE_TEXT = "in tests no seconds, only outcomes"
KINDS = ("sleep", "elapsed", "timeout")
ROW_FIELDS = ("file", "function", "kind", "why")
SKIP_DIRS = {".git", "__pycache__", "node_modules", ".pytest_cache"}

CLOCKS = {"time.time", "time.monotonic", "time.perf_counter", "time.process_time", "time.time_ns", "time.monotonic_ns",
          "time.perf_counter_ns", "time.process_time_ns", "datetime.datetime.now", "datetime.datetime.utcnow"}
SLEEPS = {"time.sleep", "asyncio.sleep"}
SLEEP_METHODS = {"wait_for_timeout"}                      # page.wait_for_timeout(ms): a sleep with another name
POSITIONAL_WAITS = {"wait", "join", "result", "wait_for"}  # a number as the first argument (wait_for: the second) is a timeout
TIMEOUT_KEYWORD = re.compile(r"^(timeout|deadline)(_\w+)?$|^\w+_(timeout|deadline)(_\w+)?$")


class Site:
    """One place a case was found: where, and the form that was found (the source text of the node)."""

    def __init__(self, file, function, kind, line, form):
        self.file, self.function, self.kind, self.line, self.form = file, function, kind, line, form

    @property
    def key(self):
        return (self.file, self.function, self.kind)


# --------------------------------------------------------------------------------------------------------------------------------- the scan
def _dotted(node):
    parts = []
    while isinstance(node, ast.Attribute):
        parts.append(node.attr)
        node = node.value
    if isinstance(node, ast.Name):
        parts.append(node.id)
        return list(reversed(parts))
    return None


def _imports(tree):
    """name -> the dotted name it stands for, from every import of the module (`import time as t` -> t: time; `from time import sleep` -> sleep: time.sleep)."""
    names = {}
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for a in node.names:
                names[(a.asname or a.name).split(".")[0]] = a.name if a.asname else a.name.split(".")[0]
        elif isinstance(node, ast.ImportFrom) and node.module and not node.level:
            for a in node.names:
                names[a.asname or a.name] = node.module + "." + a.name
    return names


def _bindings(scope):
    """Name -> list of the nodes that bind it in this scope (not in a nested def or class): the value of a plain assignment, or None for any other binding."""
    found = {}

    def bind(name, value=None):
        found.setdefault(name, []).append(value)

    def targets(t):
        if isinstance(t, ast.Name):
            bind(t.id)
        elif isinstance(t, (ast.Tuple, ast.List, ast.Starred)):
            for e in (t.elts if not isinstance(t, ast.Starred) else [t.value]):
                targets(e)

    def walk(node):
        for child in ast.iter_child_nodes(node):
            if isinstance(child, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                bind(child.name)
                continue
            if isinstance(child, ast.Assign):
                for t in child.targets:
                    if isinstance(t, ast.Name):
                        bind(t.id, child.value)
                    else:
                        targets(t)
            elif isinstance(child, ast.AnnAssign) and isinstance(child.target, ast.Name):
                bind(child.target.id, child.value)
            elif isinstance(child, (ast.AugAssign,)):
                targets(child.target)
            elif isinstance(child, (ast.For, ast.AsyncFor, ast.comprehension)):
                targets(child.target)
            elif isinstance(child, ast.NamedExpr):
                targets(child.target)
            elif isinstance(child, (ast.With, ast.AsyncWith)):
                for item in child.items:
                    if item.optional_vars is not None:
                        targets(item.optional_vars)
            elif isinstance(child, ast.ExceptHandler) and child.name:
                bind(child.name)
            elif isinstance(child, (ast.Import, ast.ImportFrom)):
                for a in child.names:
                    bind((a.asname or a.name).split(".")[0])
            walk(child)

    if isinstance(scope, (ast.FunctionDef, ast.AsyncFunctionDef)):
        args = scope.args
        for a in args.posonlyargs + args.args + args.kwonlyargs + [x for x in (args.vararg, args.kwarg) if x]:
            bind(a.arg)
    walk(scope)
    return found


def _number(node, consts):
    """The value of `node` when it is a number made of literals and of names that are constants (consts: name -> value); else None. Zero is a number."""
    if isinstance(node, ast.Constant):
        v = node.value
        return v if isinstance(v, (int, float)) and not isinstance(v, bool) else None
    if isinstance(node, ast.Name):
        return consts.get(node.id)
    if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.USub, ast.UAdd)):
        v = _number(node.operand, consts)
        return None if v is None else (-v if isinstance(node.op, ast.USub) else v)
    if isinstance(node, ast.BinOp) and isinstance(node.op, (ast.Add, ast.Sub, ast.Mult, ast.Div, ast.FloorDiv, ast.Pow)):
        a, b = _number(node.left, consts), _number(node.right, consts)
        if a is None or b is None:
            return None
        try:
            return {ast.Add: lambda: a + b, ast.Sub: lambda: a - b, ast.Mult: lambda: a * b, ast.Div: lambda: a / b,
                    ast.FloorDiv: lambda: a // b, ast.Pow: lambda: a ** b if abs(b) < 64 else None}[type(node.op)]()
        except (ArithmeticError, ValueError):
            return None
    return None


def _nonzero(node, consts):
    v = _number(node, consts)
    return v is not None and v != 0


def _constants(scope, inherited):
    """The constants a scope sees: the inherited ones, except a name this scope binds again, and the names this scope binds once to a number."""
    bound = _bindings(scope)
    consts = {n: v for n, v in inherited.items() if n not in bound}
    for _ in range(3):                                     # a constant defined from another constant
        for name, values in bound.items():
            if len(values) == 1 and values[0] is not None:
                v = _number(values[0], consts)
                if v is not None:
                    consts[name] = v
    return consts, bound


def _scopes(tree):
    """(qualified name, node, name of the scope it inherits constants from) for the module and for every def and class in it, outermost first.
    The module is `<module>`. A method inherits from the scope around its class, never from the class body (Python does not show it a class constant by bare name)."""
    out = [("<module>", tree, None)]

    def visit(node, prefix, outer):
        for child in ast.iter_child_nodes(node):
            if isinstance(child, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                q = prefix + child.name
                out.append((q, child, outer))
                visit(child, q + ".", outer if isinstance(child, ast.ClassDef) else q)
            else:
                visit(child, prefix, outer)

    visit(tree, "", "<module>")
    return out


def _own_nodes(scope):
    """Every node of a scope except the insides of a nested def or class (those are scopes of their own) and the decorators of any def."""
    stack = list(ast.iter_child_nodes(scope))
    while stack:
        node = stack.pop()
        yield node
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
            continue                                       # decorators and defaults are the harness's and the signature's, not a wait of the test
        stack.extend(ast.iter_child_nodes(node))


def _qualify(node, imports):
    parts = _dotted(node)
    if not parts:
        return None
    head = imports.get(parts[0])
    if head:
        parts = head.split(".") + parts[1:]
    return ".".join(parts)


def scan_source(source, rel):
    """Every Site of a file's source text, `rel` being its path in the series (with /). A file that does not parse is a site of the kind `parse`."""
    try:
        tree = ast.parse(source)
    except SyntaxError as e:
        return [Site(rel, "<module>", "parse", e.lineno or 1, "it does not parse: %s" % e.msg)]
    imports = _imports(tree)
    sites = []
    inherited = {}                                         # scope name -> (consts, clock names, elapsed names) of the scope
    for qual, scope, outer in _scopes(tree):
        base = inherited.get(outer, ({}, set(), set()))
        consts, bound = _constants(scope, base[0])
        clocks, elapsed = set(base[1]) - set(bound), set(base[2]) - set(bound)

        def is_clock(n):
            return isinstance(n, ast.Call) and _qualify(n.func, imports) in CLOCKS

        def is_clock_value(n):
            return is_clock(n) or (isinstance(n, ast.Name) and n.id in clocks)

        def is_elapsed(n):
            if isinstance(n, ast.Name):
                return n.id in elapsed
            if isinstance(n, ast.BinOp) and isinstance(n.op, ast.Sub):
                return is_clock_value(n.left) or is_clock_value(n.right) or is_elapsed(n.left) or is_elapsed(n.right)
            if isinstance(n, ast.BinOp) and isinstance(n.op, (ast.Mult, ast.Div, ast.FloorDiv)):
                return (is_elapsed(n.left) and _number(n.right, consts) is not None) or (is_elapsed(n.right) and _number(n.left, consts) is not None)
            return False

        for _ in range(3):                                 # clocks first, then what is made of them, a few rounds for a chain
            for name, values in bound.items():
                for v in values:
                    if v is None:
                        continue
                    if is_clock(v):
                        clocks.add(name)
                    elif is_elapsed(v):
                        elapsed.add(name)
        inherited[qual] = (consts, clocks, elapsed)

        def add(kind, node):
            sites.append(Site(rel, qual, kind, node.lineno, ast.unparse(node)))

        for node in _own_nodes(scope):
            if isinstance(node, ast.Call):
                name = _qualify(node.func, imports)
                last = node.func.attr if isinstance(node.func, ast.Attribute) else (node.func.id if isinstance(node.func, ast.Name) else None)
                first = node.args[0] if node.args else None
                if name in SLEEPS or last in SLEEP_METHODS:
                    arg = first if first is not None else next((k.value for k in node.keywords if k.arg in ("delay", "seconds", "timeout")), None)
                    if arg is not None and _nonzero(arg, consts):
                        add("sleep", node)
                    continue
                if any(k.arg and TIMEOUT_KEYWORD.match(k.arg) and _nonzero(k.value, consts) for k in node.keywords):
                    add("timeout", node)
                elif name == "asyncio.timeout" and first is not None and _nonzero(first, consts):
                    add("timeout", node)
                elif last in POSITIONAL_WAITS and isinstance(node.func, (ast.Attribute, ast.Name)):
                    arg = node.args[1] if last == "wait_for" and len(node.args) > 1 else (first if last != "wait_for" else None)
                    if arg is not None and _nonzero(arg, consts):
                        add("timeout", node)
            elif isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
                if (is_clock(node.left) and _nonzero(node.right, consts)) or (is_clock(node.right) and _nonzero(node.left, consts)):
                    add("timeout", node)                   # a deadline: the clock plus a number
            elif isinstance(node, ast.Compare):
                operands = [node.left] + list(node.comparators)
                if any(is_elapsed(o) for o in operands) and any(_nonzero(o, consts) for o in operands):
                    add("elapsed", node)
    return sites


def python_test_files(root):
    """The Python test files of the series at `root`, as paths relative to it (with /): tools/tests/**/*.py, and test_*.py / *_test.py anywhere else."""
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
        for name in sorted(filenames):
            rel = (Path(dirpath) / name).relative_to(root).as_posix()
            if not name.endswith(".py"):
                continue
            if rel.startswith("tools/tests/") or (not rel.startswith("tools/") and (name.startswith("test_") or name.endswith("_test.py"))):
                out.append(rel)
    return out


def sites_of(root):
    root = Path(root)
    found = []
    for rel in python_test_files(root):
        found += scan_source((root / rel).read_text(encoding="utf-8", errors="replace"), rel)
    return found


def cases_of(sites):
    """Site list -> {case key: [sites]} in order of file, function, kind."""
    cases = {}
    for s in sites:
        cases.setdefault(s.key, []).append(s)
    return dict(sorted(cases.items()))


# --------------------------------------------------------------------------------------------------------------------------- the list and the verdict
def list_problems(rows, main_rows):
    """The shape of the exception list, and that it only shrinks against main's copy (None while main has none: the commit that creates it)."""
    where = "tools/%s" % EXCEPTIONS_NAME
    if not isinstance(rows, list):
        return [fail(where, "it is not a list of rows", "write a list of rows {file, function, kind, why}, one per case that exists today", RULE)]
    found, seen = [], set()
    for i, row in enumerate(rows):
        if not isinstance(row, dict) or sorted(row) != sorted(ROW_FIELDS):
            found.append(fail(where, "row %d is not exactly the fields %s" % (i, ", ".join(ROW_FIELDS)), "give the row exactly those four fields", RULE))
            continue
        empty = [f for f in ROW_FIELDS if not isinstance(row[f], str) or not row[f].strip()]
        if empty:
            found.append(fail(where, "row %d has an empty field: %s" % (i, ", ".join(empty)), "write the text of each field; `why` says why this case waits for its own fix", RULE))
        elif row["kind"] not in KINDS:
            found.append(fail(where, "row %d has the kind %r" % (i, row["kind"]), "use one of: %s" % ", ".join(KINDS), RULE))
        key = (row.get("file"), row.get("function"), row.get("kind"))
        if key in seen:
            found.append(fail(where, "two rows for %s %s %s" % key, "keep one row per (file, function, kind)", RULE))
        seen.add(key)
    if main_rows is not None:
        main_keys = {(r.get("file"), r.get("function"), r.get("kind")) for r in main_rows if isinstance(r, dict)}
        for key in sorted(k for k in seen if k not in main_keys and None not in k):
            found.append(fail(where, "the row %s %s %s is not on main: the list only shrinks" % key,
                              "remove the row and take the seconds out of that test (wait on the outcome the product promises); no row is added", RULE))
    return found


def problems(root, rows, main_rows):
    """Every failure of the series at `root`: a case that is not in the list, a row of the list whose case is gone, and the list's own faults."""
    found = list_problems(rows, main_rows)
    cases = cases_of(sites_of(root))
    listed = {(r["file"], r["function"], r["kind"]) for r in rows if isinstance(r, dict) and all(f in r for f in ROW_FIELDS)}
    fix = ("make the test wait on the outcome the product promises (an event, a state it polls under the harness's own limit) or assert the result "
           "with no clock: no sleep, no threshold on an elapsed time, no number of seconds handed to a wait")
    for key, sites in cases.items():
        if key in listed:
            continue
        file, function, kind = key
        sites_text = "; ".join("%s:%d %s" % (s.file, s.line, s.form) for s in sites)
        what = ("%s in %s has %d form(s) of the kind '%s': %s. The rule: \"%s\"" % (function, file, len(sites), kind, sites_text, RULE_TEXT))
        found.append(fail("%s:%d" % (file, sites[0].line), what, fix, RULE))
    for row in rows:
        if isinstance(row, dict) and all(f in row for f in ROW_FIELDS):
            key = (row["file"], row["function"], row["kind"])
            if key not in cases:
                found.append(fail("tools/%s" % EXCEPTIONS_NAME,
                                  "the row %s %s %s has no case in the series any more" % key,
                                  "remove the row: the list burns down", RULE))
    return found


def load_rows():
    return json.loads(EXCEPTIONS.read_text(encoding="utf-8"))


def load_main_rows():
    """Main's copy of the list (the compare ref the budgets use; origin/main is fetched once, and this stops with a failure if it still is not
    there), or None while main has no copy yet."""
    engine.ensure_main_ref()
    text = engine.main_budget_text(EXCEPTIONS_NAME)
    return json.loads(text) if text is not None else None


# ------------------------------------------------------------------------------------------------------------------------------------ the tests
def test_the_series_has_no_seconds_in_its_tests_but_the_listed_cases():
    found = problems(ROOT, load_rows(), load_main_rows())
    assert not found, "\n" + "\n".join(found)


def test_the_scan_reads_the_test_files_of_the_series():
    files = python_test_files(ROOT)
    assert "tools/tests/test_no_seconds_in_tests.py" in files, files
    assert any(f.startswith("platform/ci/src/scripts/ci/test_") for f in files), "the CI scripts' tests are in the scan"
    assert not any(f.startswith("tools/") and not f.startswith("tools/tests/") for f in files), "a tool is not a test"


def _plant(tmp_path, body, name="tools/tests/test_planted.py"):
    path = tmp_path / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(body, encoding="utf-8")
    return tmp_path


def _kinds(body):
    return sorted({(s.function, s.kind) for s in scan_source(body, "t.py")})


# Every negative has its positive next to it: a form that counts is red, the same form without seconds is not.
def test_a_sleep_with_a_number_is_a_case_and_a_zero_or_an_unknown_delay_is_not():
    assert _kinds("import time\ndef test_a():\n    time.sleep(0.5)\n") == [("test_a", "sleep")]
    assert _kinds("import time as t\ndef test_a():\n    t.sleep(2)\n") == [("test_a", "sleep")]
    assert _kinds("from time import sleep\ndef test_a():\n    sleep(1)\n") == [("test_a", "sleep")]
    assert _kinds("import asyncio\nasync def test_a():\n    await asyncio.sleep(0.1 * 3)\n") == [("test_a", "sleep")]
    assert _kinds("import time\nDELAY = 3\ndef test_a():\n    time.sleep(DELAY)\n") == [("test_a", "sleep")]
    assert _kinds("import time\ndef test_a():\n    pause = 2\n    time.sleep(pause)\n") == [("test_a", "sleep")]
    assert _kinds("async def test_a(page):\n    await page.wait_for_timeout(500)\n") == [("test_a", "sleep")]
    assert _kinds("import time\ndef test_a():\n    time.sleep(0)\n") == []
    assert _kinds("import time\ndef test_a(n):\n    time.sleep(n)\n") == []                     # not a number the scan can see
    assert _kinds("import time\ndef test_a():\n    n = 1\n    n = 2\n    time.sleep(n)\n") == []   # bound twice: not a constant
    assert _kinds("import trio\ndef test_a():\n    trio.sleep(1)\n") == []                      # another library: not counted


def test_a_threshold_on_an_elapsed_time_is_a_case_and_a_comparison_with_zero_or_a_value_is_not():
    assert _kinds("import time\ndef test_a():\n    t0 = time.monotonic()\n    run()\n    assert time.monotonic() - t0 < 2.0\n") == [("test_a", "elapsed")]
    assert _kinds("import time\ndef test_a():\n    t0 = time.time()\n    run()\n    elapsed = time.time() - t0\n    assert elapsed < 5\n") == [("test_a", "elapsed")]
    assert _kinds("import time\ndef test_a():\n    t0 = time.perf_counter()\n    run()\n    t1 = time.perf_counter()\n    dt = t1 - t0\n    ms = dt * 1000\n    assert 0 < ms < 300\n") == [("test_a", "elapsed")]
    assert _kinds("import time\nLIMIT = 10\ndef test_a():\n    t0 = time.monotonic()\n    while time.monotonic() - t0 < LIMIT:\n        pass\n") == [("test_a", "elapsed")]
    assert _kinds("import time\ndef test_a():\n    t0 = time.monotonic()\n    run()\n    assert time.monotonic() - t0 > 0\n") == []
    assert _kinds("import time\ndef test_a(limit):\n    t0 = time.monotonic()\n    assert time.monotonic() - t0 < limit\n") == []
    assert _kinds("def test_a(result):\n    assert result.count < 5\n") == []                    # a count is not a time
    assert _kinds("import time\ndef test_a():\n    t0 = time.monotonic()\n    run()\n    took = time.monotonic() - t0\n    print(took)\n") == []   # measured, not judged


def test_a_literal_timeout_handed_to_a_wait_is_a_case_and_none_or_zero_or_a_default_is_not():
    assert _kinds("def test_a(proc):\n    proc.wait(timeout=10)\n") == [("test_a", "timeout")]
    assert _kinds("import subprocess\ndef test_a():\n    subprocess.run(['x'], timeout=30)\n") == [("test_a", "timeout")]
    assert _kinds("def test_a(t):\n    t.join(5)\n") == [("test_a", "timeout")]
    assert _kinds("def test_a(ev):\n    ev.wait(2)\n") == [("test_a", "timeout")]
    assert _kinds("import asyncio\nasync def test_a(f):\n    await asyncio.wait_for(f, 5)\n") == [("test_a", "timeout")]
    assert _kinds("import asyncio\nasync def test_a(f):\n    async with asyncio.timeout(5):\n        await f\n") == [("test_a", "timeout")]
    assert _kinds("import time\ndef test_a():\n    deadline = time.monotonic() + 10\n") == [("test_a", "timeout")]
    assert _kinds("TIMEOUT = 20\ndef test_a(page):\n    page.wait_for_selector('x', timeout=TIMEOUT)\n") == [("test_a", "timeout")]
    assert _kinds("def test_a(proc):\n    proc.wait(timeout=0)\n    proc.wait(timeout=None)\n") == []
    assert _kinds("def test_a(proc, t):\n    proc.wait(timeout=t)\n") == []
    assert _kinds("def helper(proc, timeout=5):\n    proc.wait(timeout=timeout)\n") == []        # a default is not handed to a wait here
    assert _kinds("\n".join(["import pytest", "@pytest.mark.timeout(60)", "def test_a():", "    pass", ""])) == []   # the harness's own limit
    assert _kinds("def test_a():\n    assert ','.join(['a']) == 'a'\n") == []                    # str.join is not a wait


def test_a_case_is_file_function_kind_and_a_nested_or_class_scope_is_named():
    body = ("import time\n"
            "class TestA:\n    def test_x(self):\n        time.sleep(1)\n        time.sleep(2)\n"
            "def test_y():\n    def inner():\n        time.sleep(3)\n    inner()\n"
            "time.sleep(4)\n")
    sites = scan_source(body, "t.py")
    assert sorted(cases_of(sites)) == [("t.py", "<module>", "sleep"), ("t.py", "TestA.test_x", "sleep"), ("t.py", "test_y.inner", "sleep")]
    assert len(cases_of(sites)[("t.py", "TestA.test_x", "sleep")]) == 2, "two sites of one case are one case"
    assert scan_source(body, "t.py")[0].line > 0


def test_a_constant_of_the_module_reaches_a_function_unless_the_function_binds_it_again():
    assert _kinds("import time\nD = 1\ndef test_a():\n    time.sleep(D)\n") == [("test_a", "sleep")]
    assert _kinds("import time\nD = 1\ndef test_a(D):\n    time.sleep(D)\n") == []
    assert _kinds("import time\nD = 1\ndef test_a():\n    D = compute()\n    time.sleep(D)\n") == []


def test_a_planted_violation_is_red_and_the_same_test_without_seconds_is_green(tmp_path):
    root = _plant(tmp_path, "import time\ndef test_a():\n    time.sleep(1)\n")
    found = problems(root, [], None)
    assert len(found) == 1, found
    line = found[0]
    assert line.startswith("FAIL tools/tests/test_planted.py:3: ") and "test_a" in line and "time.sleep(1)" in line, line
    assert "Fix: " in line and "Rule: docs/decisions/%s.md" % RULE in line and RULE_TEXT in line, line
    clean = _plant(tmp_path / "ok", "def test_a(event):\n    assert event.is_set()\n")
    assert problems(clean, [], None) == []


def test_a_planted_violation_in_a_file_outside_tools_tests_is_found(tmp_path):
    root = _plant(tmp_path, "import time\ndef test_a():\n    time.sleep(1)\n", "platform/ci/src/scripts/ci/test_planted.py")
    _plant(root, "import time\ntime.sleep(1)\n", "tools/not_a_test.py")        # a tool, not a test: out of the scan
    _plant(root, "import time\ntime.sleep(1)\n", "platform/ci/src/scripts/ci/helper.py")   # not named test_*: out of the scan
    found = problems(root, [], None)
    assert len(found) == 1 and "platform/ci/src/scripts/ci/test_planted.py:3" in found[0], found


def test_a_listed_case_is_green_a_row_with_no_case_is_red(tmp_path):
    root = _plant(tmp_path, "import time\ndef test_a():\n    time.sleep(1)\n")
    row = {"file": "tools/tests/test_planted.py", "function": "test_a", "kind": "sleep", "why": "waits for the child to settle"}
    assert problems(root, [row], None) == []
    gone = dict(row, function="test_b")
    found = problems(root, [row, gone], None)
    assert len(found) == 1 and "has no case in the series any more" in found[0] and "remove the row" in found[0], found
    found = problems(root, [dict(row, kind="timeout")], None)
    assert len(found) == 2, found                                                     # the sleep is unlisted, the timeout row has no case


def test_a_row_main_does_not_have_is_red_and_main_without_a_copy_accepts(tmp_path):
    root = _plant(tmp_path, "import time\ndef test_a():\n    time.sleep(1)\n    time.sleep(2)\n")
    row = {"file": "tools/tests/test_planted.py", "function": "test_a", "kind": "sleep", "why": "waits for the child to settle"}
    assert problems(root, [row], None) == [], "main has no copy yet: the rows are accepted"
    assert problems(root, [row], [row]) == []
    found = problems(root, [row], [])
    assert len(found) == 1 and "is not on main" in found[0] and "the list only shrinks" in found[0], found
    other = dict(row, function="test_z")
    found = problems(root, [row], [other])
    assert len(found) == 1 and "is not on main" in found[0], found
    assert problems(root, [dict(row, why="another words")], [row]) == [], "the why may be reworded"


def test_the_shape_of_a_row_is_judged():
    row = {"file": "f.py", "function": "test_a", "kind": "sleep", "why": "a reason"}
    assert list_problems([row], None) == []
    for bad in (dict(row, why=" "), dict(row, kind="seconds"), {k: v for k, v in row.items() if k != "why"}, dict(row, extra="x")):
        assert list_problems([bad], None), bad
    assert len(list_problems([row, row], None)) == 1
    assert list_problems({"not": "a list"}, None)


def test_the_list_as_committed_is_well_formed_and_every_row_is_a_case_of_the_series():
    rows = load_rows()
    assert list_problems(rows, None) == []
    assert [r for r in rows if r["kind"] not in KINDS] == []
