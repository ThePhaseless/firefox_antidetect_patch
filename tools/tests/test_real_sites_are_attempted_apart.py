"""The harmless check and the attempt on a real site live in separate files (docs/decisions/test-02-real-sites-apart.md).

    "the harmless check and the attempt on a real site live in separate files" - in other words, the outcome of a real attempt is never read as the
    outcome of a check. A test that goes to a real site depends on that site, the network and the day; a check that needs nothing outside the machine
    must not share a file, a run or a verdict with it.

This test reads the syntax tree (ast) of every Python test file of the series, never a comment and never a docstring: tools/tests/**/*.py, and every
test_*.py / *_test.py outside tools/ (the CI scripts' tests under platform/ci/src/scripts/, a feature's own tests under <folder>/src/).

WHAT IS A HOST. A string counts only when the code USES it as a URL or a host, decided from the syntax:
  1. it is an argument of a sink call: goto, urlopen, urlretrieve, Request, connect, connect_ex, create_connection, open_connection, getaddrinfo,
     gethostbyname, HTTPConnection, HTTPSConnection, and get / post / put / patch / delete / head / options / request / stream when the receiver is
     requests, httpx, urllib3, aiohttp, a session, a client, `request` or `http`; the argv of subprocess.run / Popen / check_call / check_output /
     call, where an element with its `scheme://` (also `git+https://`) is a URL given to a command (`git clone <url>`);
  2. it is the value of a keyword named url, base_url, proxy, proxy_server, server, host, hostname, origin or endpoint of any call;
  3. it reaches either through a NAME: a name assigned from a string (a module constant, a local, the loop variable of `for u in SITES`, a
     `pytest.mark.parametrize` argument, a fixture that returns it) is followed to the call that uses it, through f-strings, `+`, `%` and
     `.format`; and a function of the same file that passes its parameter to a sink is a sink itself.
A string that is code run in a child interpreter (an element of an argv list that follows "-c") is parsed and scanned the same way. A string that
nothing hands to a sink (a sample for a parser, an expected value, a message) is not a host. The host is read from `scheme://authority` for http,
https, ws, wss, ftp, ssh and socks, or from a bare `name.tld[:port][/path]` whose last label is a known suffix.

WHAT IS REAL. A host is NOT real, and so is no reason to leave the file, when it is:
  loopback            localhost, *.localhost, 127.0.0.0/8, ::1;
  unspecified         0.0.0.0, ::;
  reserved name       the reserved top-level names .test, .example, .invalid, .localhost (RFC 2606) and .local and .internal (never resolved on the
                      public internet), and any name under them;
  TEST-NET            192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24 and 2001:db8::/32;
  private             an address that is not global: 10/8, 172.16/12, 192.168/16, 169.254/16, 100.64/10, 198.18/15, fc00::/7, fe80::/10 (the fake web
                      serves on loopback and on .test names; the private ranges only appear as sample addresses of a machine).
Everything else is REAL. DECISION on RFC 2606's example.com, example.net and example.org: they are reserved for documentation but they are ordinary
public hosts that answer, so a test that goes to one depends on the network exactly as one that goes to any site, and they count as REAL. A real host
counts even where a proxy or a guard of the test answers it before it leaves the machine: the syntax cannot tell, so such a case is a row of the
list with its why (or the host is written as a reserved name).

A REAL-SITE FILE is a test file with one real host. It is RED when
  mixed       it also holds a LOCAL-ONLY CHECK: a test function that uses at least one host and only non-real hosts (a function that uses no host at
              all is not counted), or
  unmarked    a real use is not under the real-site marker `e2e` (the word of the core and of the wrapper: "needs something outside this process - the
              network, the real patched binary, or a display"; the series has no marker list of its own, so the decision names the word): a test
              function with a real use carries it on the function, on its class or as `pytestmark` of the module; real code outside a test function
              (a helper, a fixture, the module body) needs the module-level `pytestmark`; a conftest.py carries no marker, so real code there is red.

A CASE is (file, enclosing function, kind), never a line (`mixed`: the local-only test; `unmarked`: the function or helper with the real use). The cases
that exist today are the rows of tools/real-sites-exceptions.json, one row each with its "why". The list only shrinks: main's copy is read through
engine.main_budget_text (the compare ref the budgets use: origin/main, fetched once at depth 1 if it is not there, and the test stops with a failure if
it still is not) and a row main does not have is red. While main has no copy (the commit that creates the list) any rows are accepted. A row whose case
no longer exists is red too: the list burns down.

    python -m pytest tools/tests/test_real_sites_are_attempted_apart.py
"""
from __future__ import annotations

import ast
import ipaddress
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
EXCEPTIONS = TOOLS / "real-sites-exceptions.json"
EXCEPTIONS_NAME = "real-sites-exceptions.json"
RULE = "test-02-real-sites-apart"
RULE_TEXT = "the harmless check and the attempt on a real site live in separate files"
KINDS = ("mixed", "unmarked")
ROW_FIELDS = ("file", "function", "kind", "why")
MARKER = "e2e"
SKIP_DIRS = {".git", "__pycache__", "node_modules", ".pytest_cache"}
FIXES = {
    "mixed": "move the local-only check to a test file of its own (no real host in it), or move the real attempt out of this file into a file "
             "marked `pytest.mark.e2e`; a file holds one of the two",
    "unmarked": "mark the real attempt `pytest.mark.e2e` (a module-level `pytestmark = pytest.mark.e2e` in a file that holds only real attempts), "
                "or take the real host out of the test",
}

# ----------------------------------------------------------------------------------------------------------------------- what is a host
SCHEMES = {"http", "https", "ws", "wss", "ftp", "ssh", "socks4", "socks4a", "socks5", "socks5h"}
SUBPROCESS_CALLS = {"run", "Popen", "check_call", "check_output", "call"}
SINK_NAMES = {"goto", "urlopen", "urlretrieve", "Request", "connect", "connect_ex", "create_connection", "open_connection", "getaddrinfo",
              "gethostbyname", "gethostbyname_ex", "gethostbyaddr", "HTTPConnection", "HTTPSConnection"}
VERBS = {"get", "post", "put", "patch", "delete", "head", "options", "request", "stream"}
VERB_RECEIVERS = {"requests", "httpx", "urllib3", "aiohttp", "session", "client", "request", "http"}
SINK_KEYWORDS = {"url", "base_url", "proxy", "proxy_server", "server", "host", "hostname", "origin", "endpoint"}
NOT_A_URL_KEYWORDS = {"headers", "data", "json", "params", "body", "cookies", "auth", "timeout"}
TLDS = {"com", "net", "org", "io", "de", "fr", "it", "uk", "ru", "cn", "jp", "dev", "app", "co", "me", "us", "eu", "info", "biz", "tv", "ai", "xyz",
        "gov", "edu", "mil", "cloud", "sh", "ch", "nl", "es", "se", "no", "fi", "pl", "cz", "at", "be", "dk", "pt", "br", "in", "au", "ca", "mx",
        "kr", "tw", "hk", "sg", "tr", "ua", "gr", "il", "cc", "ly", "to", "gg", "page", "site", "online", "store", "tech", "pro", "name"}
RESERVED_TLDS = {"test", "example", "invalid", "localhost", "local", "internal"}
PLACEHOLDER = "\x00"
_HOSTNAME = re.compile(r"^[A-Za-z0-9._\x00-]+$")


def parse_host(template: str) -> str | None:
    """The host of a string used as a URL or a host, or None. `template` may hold PLACEHOLDER where a value is not known."""
    text = template.strip()
    match = re.match(r"^([A-Za-z][A-Za-z0-9+.-]*)://(.*)$", text, re.S)
    if match:
        if match.group(1).lower().removeprefix("git+") not in SCHEMES:
            return None
        rest, bare = match.group(2), False
    else:
        rest, bare = (text[2:] if text.startswith("//") else text), True
    authority = re.split(r"[/?#]", rest, maxsplit=1)[0]
    if bare and "@" in authority:                             # an e-mail address, not a host
        return None
    authority = authority.rsplit("@", 1)[-1]
    if authority.startswith("["):
        host = authority[1:].split("]", 1)[0]
    else:
        host = authority.rsplit(":", 1)[0] if re.search(r":[0-9\x00]*$", authority) else authority
    host = host.lower().rstrip(".")
    if not host:
        return None
    if PLACEHOLDER in host:
        suffix = host.rsplit(PLACEHOLDER, 1)[-1]
        if not suffix.startswith(".") or suffix.count(".") < 2:
            return None
        host = suffix.lstrip(".")
    if ":" in host:                                           # an IPv6 address
        try:
            ipaddress.ip_address(host)
        except ValueError:
            return None
        return host
    if not _HOSTNAME.match(host):
        return None
    try:
        ipaddress.ip_address(host)
        return host
    except ValueError:
        pass
    if host == "localhost":
        return host
    labels = host.split(".")
    if len(labels) < 2:
        return None
    if bare and labels[-1] not in TLDS | RESERVED_TLDS:
        return None
    return host


def is_real(host: str) -> bool:
    """True when the host is a public one (see the module docstring for what is not)."""
    try:
        return ipaddress.ip_address(host).is_global
    except ValueError:
        pass
    labels = host.split(".")
    if host == "localhost" or labels[-1] in RESERVED_TLDS:
        return False
    return True


# ----------------------------------------------------------------------------------------------------------------------- the scanner
class Use:
    """One use of a host: where, which host, whether it is real, and the unit (outermost function) that holds it."""

    def __init__(self, host: str, real: bool, line: int, unit: str, is_test: bool, via: str):
        self.host, self.real, self.line, self.unit, self.is_test, self.via = host, real, line, unit, is_test, via


class Case:
    """One case: file + enclosing function + kind. `line` and `what` are only for the message and are not part of the identity."""

    def __init__(self, file: str, function: str, kind: str, line: int, what: str):
        self.file, self.function, self.kind, self.line, self.what = file, function, kind, line, what

    @property
    def key(self) -> tuple[str, str, str]:
        return (self.file, self.function, self.kind)


def _dotted(node: ast.AST) -> list[str] | None:
    parts: list[str] = []
    while isinstance(node, ast.Attribute):
        parts.append(node.attr)
        node = node.value
    if isinstance(node, ast.Name):
        parts.append(node.id)
        return list(reversed(parts))
    return None


def _is_e2e(node: ast.AST) -> bool:
    """`pytest.mark.e2e`, `mark.e2e`, either called, or a list or tuple holding one."""
    if isinstance(node, (ast.List, ast.Tuple)):
        return any(_is_e2e(e) for e in node.elts)
    if isinstance(node, ast.Call):
        return _is_e2e(node.func)
    return isinstance(node, ast.Attribute) and node.attr == MARKER and (_dotted(node.value) or [""])[-1] == "mark"


def _is_test_name(name: str) -> bool:
    return name.startswith("test")


class _Scan:
    def __init__(self, source: str):
        self.tree = ast.parse(source)
        self.docstrings = self._docstrings(self.tree)
        self.module_env: dict[str, set[str]] = {}
        self.returns: dict[str, set[str]] = {}
        self.helpers: dict[str, bool] = {}                   # function of the file that hands a parameter to a sink -> its strings need a scheme
        self.aliases: set[str] = set()                       # names assigned `pytest.mark.e2e`
        self.module_marked = False
        self.units: list[tuple[str, ast.AST, bool, bool]] = []   # (name, node, is_test, marked)

    @staticmethod
    def _docstrings(tree: ast.AST) -> set[int]:
        found: set[int] = set()
        for node in ast.walk(tree):
            if isinstance(node, (ast.Module, ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef)) and node.body:
                first = node.body[0]
                if isinstance(first, ast.Expr) and isinstance(first.value, ast.Constant) and isinstance(first.value.value, str):
                    found.add(id(first.value))
        return found

    # -- values: the strings an expression can hold
    def values(self, node: ast.AST | None, env: dict[str, set[str]], depth: int = 0) -> set[str]:
        """The strings an expression can hold, kept small (at most 32 of at most 20000 characters: a product of long concatenations is no host)."""
        found = self._values(node, env, depth)
        if len(found) > 32 or any(len(s) > 20000 for s in found):
            found = set(sorted((s for s in found if len(s) <= 20000), key=lambda s: (len(s), s))[:32])
        return found

    def _values(self, node: ast.AST | None, env: dict[str, set[str]], depth: int) -> set[str]:
        if node is None or depth > 8:
            return set()
        if isinstance(node, ast.Constant):
            return {node.value} if isinstance(node.value, str) and id(node) not in self.docstrings else set()
        if isinstance(node, ast.JoinedStr):
            out = {""}
            for part in node.values:
                if isinstance(part, ast.Constant):
                    piece = {str(part.value)}
                else:
                    piece = self.values(part.value, env, depth + 1) or {PLACEHOLDER}
                out = {a + b for a in out for b in piece}
                if len(out) > 32:
                    return set(list(out)[:32])
            return out
        if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
            left, right = self.values(node.left, env, depth + 1), self.values(node.right, env, depth + 1)
            if left and not right:
                right = {PLACEHOLDER}
            if right and not left:
                left = {PLACEHOLDER}
            return {a + b for a in left for b in right}
        if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Mod):
            return {re.sub(r"%(\([^)]*\))?[sdrif]", PLACEHOLDER, s) for s in self.values(node.left, env, depth + 1)}
        if isinstance(node, ast.Call):
            if isinstance(node.func, ast.Attribute) and node.func.attr == "format":
                return {re.sub(r"\{[^{}]*\}", PLACEHOLDER, s) for s in self.values(node.func.value, env, depth + 1)}
            name = node.func.id if isinstance(node.func, ast.Name) else None
            if name and name in self.returns:
                return set(self.returns[name])
            out: set[str] = set()
            for arg in list(node.args) + [k.value for k in node.keywords]:
                out |= self.values(arg, env, depth + 1)
            return out
        if isinstance(node, ast.Name):
            if node.id in env:
                return set(env[node.id])
            return set(self.module_env.get(node.id, set())) | set(self.returns.get(node.id, set()))
        if isinstance(node, (ast.Subscript, ast.Starred, ast.Await)):
            return self.values(node.value, env, depth + 1)
        if isinstance(node, ast.IfExp):
            return self.values(node.body, env, depth + 1) | self.values(node.orelse, env, depth + 1)
        if isinstance(node, ast.BoolOp):
            return set().union(*(self.values(v, env, depth + 1) for v in node.values))
        if isinstance(node, (ast.Tuple, ast.List, ast.Set)):
            return set().union(*(self.values(e, env, depth + 1) for e in node.elts)) if node.elts else set()
        if isinstance(node, ast.Dict):
            return set().union(*(self.values(e, env, depth + 1) for e in list(node.keys) + list(node.values) if e is not None)) if node.values else set()
        if isinstance(node, (ast.ListComp, ast.SetComp, ast.GeneratorExp)):
            inner = dict(env)
            for gen in node.generators:
                self._bind(gen.target, self.values(gen.iter, inner, depth + 1), inner)
            return self.values(node.elt, inner, depth + 1)
        return set()

    def _bind(self, target: ast.AST, vals: set[str], env: dict[str, set[str]]) -> None:
        if isinstance(target, ast.Name):
            env.setdefault(target.id, set()).update(vals)
        elif isinstance(target, (ast.Tuple, ast.List)):
            for e in target.elts:
                self._bind(e, vals, env)
        elif isinstance(target, ast.Starred):
            self._bind(target.value, vals, env)
        elif isinstance(target, ast.Subscript) and isinstance(target.value, ast.Name):
            env.setdefault(target.value.id, set()).update(vals)

    def build_env(self, node: ast.AST, base: dict[str, set[str]]) -> dict[str, set[str]]:
        """The names of one unit and the strings they can hold: assignments, loops, `with ... as`, and the parametrize of its decorators."""
        env: dict[str, set[str]] = {k: set(v) for k, v in base.items()}
        for _ in range(3):
            for sub in ast.walk(node):
                if isinstance(sub, ast.Assign):
                    vals = self.values(sub.value, env)
                    for target in sub.targets:
                        self._bind(target, vals, env)
                elif isinstance(sub, ast.AnnAssign) and sub.value is not None:
                    self._bind(sub.target, self.values(sub.value, env), env)
                elif isinstance(sub, ast.AugAssign):
                    self._bind(sub.target, self.values(sub.value, env), env)
                elif isinstance(sub, (ast.For, ast.AsyncFor)):
                    self._bind(sub.target, self.values(sub.iter, env), env)
                elif isinstance(sub, ast.NamedExpr):
                    self._bind(sub.target, self.values(sub.value, env), env)
                elif isinstance(sub, (ast.With, ast.AsyncWith)):
                    for item in sub.items:
                        if item.optional_vars is not None:
                            self._bind(item.optional_vars, self.values(item.context_expr, env), env)
                elif isinstance(sub, (ast.FunctionDef, ast.AsyncFunctionDef)):
                    for deco in sub.decorator_list:
                        self._parametrize(deco, env)
        return env

    def _parametrize(self, deco: ast.AST, env: dict[str, set[str]]) -> None:
        if not (isinstance(deco, ast.Call) and isinstance(deco.func, ast.Attribute) and deco.func.attr == "parametrize" and len(deco.args) >= 2):
            return
        names_node = deco.args[0]
        if isinstance(names_node, ast.Constant) and isinstance(names_node.value, str):
            names = [n.strip() for n in names_node.value.split(",") if n.strip()]
        elif isinstance(names_node, (ast.List, ast.Tuple)):
            names = [e.value for e in names_node.elts if isinstance(e, ast.Constant) and isinstance(e.value, str)]
        else:
            return
        vals = self.values(deco.args[1], env)
        for name in names:
            env.setdefault(name, set()).update(vals)

    # -- sinks
    def _sink_arguments(self, call: ast.Call) -> list[tuple[ast.AST, bool]]:
        """The expressions of a call that are used as a URL or a host, or [] when the call is no sink. The flag says the string must carry its
        `scheme://` to count (the argv of a command: `git clone <url>`, where a bare word is not a host)."""
        func = call.func
        kind = None
        if isinstance(func, ast.Attribute):
            if func.attr in SINK_NAMES:
                kind = func.attr
            elif func.attr in VERBS:
                chain = _dotted(func.value) or []
                if any(part.lower() in VERB_RECEIVERS or part.lower().endswith(("session", "client")) for part in chain):
                    kind = func.attr
        elif isinstance(func, ast.Name) and func.id in SINK_NAMES:
            kind = func.id
        elif isinstance(func, ast.Name) and func.id in self.helpers:
            return [(a, self.helpers[func.id]) for a in list(call.args) + [k.value for k in call.keywords if k.arg not in NOT_A_URL_KEYWORDS]]
        out: list[tuple[ast.AST, bool]] = []
        if kind:
            out += [(a, False) for a in list(call.args) + [k.value for k in call.keywords if k.arg not in NOT_A_URL_KEYWORDS]]
        elif (isinstance(func, ast.Attribute) and func.attr in SUBPROCESS_CALLS and "subprocess" in (_dotted(func.value) or [])) or (
                isinstance(func, ast.Name) and func.id in SUBPROCESS_CALLS):
            out += [(a, True) for a in call.args[:1]]
        out += [(k.value, False) for k in call.keywords if k.arg in SINK_KEYWORDS]
        return out

    def _calls_of(self, node: ast.AST):
        return [n for n in ast.walk(node) if isinstance(n, ast.Call)]

    def find_helpers(self) -> None:
        """A function of the file that hands one of its parameters to a sink is a sink itself (two rounds: a helper of a helper)."""
        defs = [n for n in ast.walk(self.tree) if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef)) and not _is_test_name(n.name)]
        for _ in range(2):
            for fn in defs:
                params = {a.arg for a in fn.args.args + fn.args.kwonlyargs + fn.args.posonlyargs} - {"self", "cls"}
                if not params:
                    continue
                for call in self._calls_of(fn):
                    for arg, need_scheme in self._sink_arguments(call):
                        if any(isinstance(n, ast.Name) and n.id in params for n in ast.walk(arg)):
                            self.helpers[fn.name] = self.helpers.get(fn.name, True) and need_scheme

    def uses_of(self, node: ast.AST, env: dict[str, set[str]], unit: str, is_test: bool, depth: int = 0) -> list[Use]:
        out: list[Use] = []
        for call in self._calls_of(node):
            for arg, need_scheme in self._sink_arguments(call):
                for template in self.values(arg, env):
                    if need_scheme and not re.match(r"^[A-Za-z][A-Za-z0-9+.-]*://", template.strip()):
                        continue
                    host = parse_host(template)
                    if host:
                        out.append(Use(host, is_real(host), call.lineno, unit, is_test, "a sink call"))
        if depth == 0:
            out += self._script_uses(node, env, unit, is_test)
        return out

    def _script_uses(self, node: ast.AST, env: dict[str, set[str]], unit: str, is_test: bool) -> list[Use]:
        """A string handed to a child interpreter (the element after "-c" in an argv list) is code: scan it as code."""
        out: list[Use] = []
        for seq in ast.walk(node):
            if not isinstance(seq, (ast.List, ast.Tuple)):
                continue
            for i, elt in enumerate(seq.elts[:-1]):
                if isinstance(elt, ast.Constant) and elt.value == "-c":
                    for text in self.values(seq.elts[i + 1], env):
                        try:
                            inner = _Scan(text.replace(PLACEHOLDER, "0"))
                        except SyntaxError:
                            continue
                        inner.find_helpers()
                        inner_env = inner.build_env(inner.tree, {})
                        for use in inner.uses_of(inner.tree, inner_env, unit, is_test, depth=1):
                            out.append(Use(use.host, use.real, seq.lineno, unit, is_test, "a script run with -c"))
        return out

    # -- the file
    def run(self) -> tuple[list[Use], dict[str, tuple[bool, bool]], bool]:
        """(the uses, unit name -> (is a test function, carries the marker), the module carries the marker)."""
        body = self.tree.body
        for stmt in body:
            if isinstance(stmt, ast.Assign):
                for target in stmt.targets:
                    if isinstance(target, ast.Name):
                        if target.id == "pytestmark" and _is_e2e(stmt.value):
                            self.module_marked = True
                        elif _is_e2e(stmt.value):
                            self.aliases.add(target.id)
        self.find_helpers()
        # module-level env and the values that functions return (fixtures that hand out a URL)
        for stmt in body:
            if not isinstance(stmt, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                self.module_env = self.build_env(ast.Module(body=[stmt], type_ignores=[]), self.module_env)
            elif isinstance(stmt, ast.ClassDef):
                for sub in stmt.body:
                    if isinstance(sub, ast.Assign):
                        self.module_env = self.build_env(ast.Module(body=[sub], type_ignores=[]), self.module_env)
        for _ in range(2):
            for fn in [n for n in ast.walk(self.tree) if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef))]:
                local = self.build_env(fn, self.module_env)
                got: set[str] = set()
                for sub in ast.walk(fn):
                    if isinstance(sub, (ast.Return, ast.Yield)) and sub.value is not None:
                        got |= self.values(sub.value, local)
                if got:
                    self.returns.setdefault(fn.name, set()).update(got)
        uses: list[Use] = []
        units: dict[str, tuple[bool, bool]] = {}

        def marked(decos: list[ast.AST]) -> bool:
            return any(_is_e2e(d) or (isinstance(d, ast.Name) and d.id in self.aliases) for d in decos)

        def unit(name: str, node: ast.AST, is_test: bool, carries: bool) -> None:
            env = self.build_env(node, self.module_env)
            units[name] = (is_test, carries)
            uses.extend(self.uses_of(node, env, name, is_test))

        loose = [s for s in body if not isinstance(s, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef))]
        for stmt in loose:
            unit("<module>", stmt, False, False)
        for stmt in body:
            if isinstance(stmt, (ast.FunctionDef, ast.AsyncFunctionDef)):
                unit(stmt.name, stmt, _is_test_name(stmt.name), marked(stmt.decorator_list))
            elif isinstance(stmt, ast.ClassDef):
                class_marked = marked(stmt.decorator_list)
                for sub in stmt.body:
                    if isinstance(sub, (ast.FunctionDef, ast.AsyncFunctionDef)):
                        unit(stmt.name + "." + sub.name, sub, _is_test_name(sub.name),
                             class_marked or marked(sub.decorator_list))
                    elif not isinstance(sub, (ast.Assign, ast.Expr)):
                        pass
        return uses, units, self.module_marked


def scan_source(source: str, filename: str) -> list[Case]:
    """Every case of one test file (the file is a real-site file when it has a real use; otherwise there is no case)."""
    uses, units, module_marked = _Scan(source).run()
    real = [u for u in uses if u.real]
    if not real:
        return []
    is_conftest = Path(filename).name == "conftest.py"
    cases: list[Case] = []
    by_unit: dict[str, list[Use]] = {}
    for use in uses:
        by_unit.setdefault(use.unit, []).append(use)
    for name, held in by_unit.items():
        is_test, carries = units.get(name, (False, False))
        real_here = [u for u in held if u.real]
        if real_here and not (module_marked or (carries and is_test)) :
            first = real_here[0]
            cases.append(Case(filename, name, "unmarked", first.line, "a real host `%s` (%s) with no `%s` marker on %s" % (
                first.host, first.via, MARKER, "the conftest, which carries none" if is_conftest else "the test or its module")))
        if is_test and held and not real_here:
            first = held[0]
            cases.append(Case(filename, name, "mixed", first.line, "a local-only check (host `%s`) in a file that also goes to the real host `%s` (line %d)" % (
                first.host, real[0].host, real[0].line)))
    return cases




# --------------------------------------------------------------------------------------------------------------------------- the files and the cases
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


def cases_of(root):
    """Every case of the tree at `root` grouped by identity; the case keeps the FIRST occurrence for the message."""
    found = {}
    for rel in python_test_files(Path(root)):
        for case in scan_source((Path(root) / rel).read_text(encoding="utf-8", errors="replace"), rel):
            found.setdefault(case.key, case)
    return dict(sorted(found.items()))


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
            found.append(fail(where, "row %d has an empty field: %s" % (i, ", ".join(empty)),
                              "write the text of each field; `why` says why this case still mixes a real site with a check", RULE))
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
                              "remove the row and separate the files (the real attempt in its own e2e file); no row is added", RULE))
    return found


def problems(root, rows, main_rows):
    """Every failure of the tree at `root`: a case not in the list, a row whose case is gone, and the list's own faults."""
    found = list_problems(rows, main_rows)
    cases = cases_of(root)
    listed = {(r["file"], r["function"], r["kind"]) for r in rows if isinstance(r, dict) and all(f in r for f in ROW_FIELDS)}
    for key, case in cases.items():
        if key not in listed:
            what = "real-site rule broken, kind `%s`, in %s: %s. The rule: \"%s\"" % (case.kind, case.function, case.what, RULE_TEXT)
            found.append(fail("%s:%d" % (case.file, case.line), what, FIXES[case.kind], RULE))
    for row in rows:
        if isinstance(row, dict) and all(f in row for f in ROW_FIELDS):
            key = (row["file"], row["function"], row["kind"])
            if key not in cases:
                found.append(fail("tools/%s" % EXCEPTIONS_NAME, "the row %s %s %s has no case in the series any more" % key,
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


# --------------------------------------------------------------------------------------------------------------------------- the check on the series
def test_the_series_attempts_no_real_site_beside_a_check_but_the_listed_cases():
    found = problems(ROOT, load_rows(), load_main_rows())
    assert not found, "\n" + "\n".join(found)


def test_the_scan_reads_the_test_files_of_the_series():
    files = python_test_files(ROOT)
    assert "tools/tests/test_real_sites_are_attempted_apart.py" in files, files
    assert any(f.startswith("platform/ci/src/scripts/ci/test_") for f in files), "the CI scripts' tests are in the scan"
    assert not any(f.startswith("tools/") and not f.startswith("tools/tests/") for f in files), "a tool is not a test"


# --------------------------------------------------------------------------------------------------------------------------- the scanner: red cases and the legitimate case beside each
def _src(*lines: str) -> str:
    return "\n".join(lines) + "\n"


def _kinds(source: str) -> set[tuple[str, str]]:
    return {(c.function, c.kind) for c in scan_source(source, "tests/test_x.py")}


E2E = "pytestmark = pytest.mark.e2e"


@pytest.mark.parametrize("host, real", [
    ("localhost", False), ("127.0.0.1", False), ("127.8.9.10", False), ("::1", False), ("0.0.0.0", False), ("a.test", False), ("x.example", False),
    ("b.invalid", False), ("app.localhost", False), ("db.internal", False), ("192.0.2.7", False), ("198.51.100.9", False), ("203.0.113.5", False),
    ("10.0.0.1", False), ("192.168.1.5", False), ("172.16.0.9", False), ("100.64.0.1", False), ("169.254.10.1", False), ("fd00::1", False),
    ("github.com", True), ("api.github.com", True), ("pypi.org", True), ("example.com", True), ("www.example.org", True), ("8.8.8.8", True),
    ("2606:4700::1111", True), ("archive.mozilla.org", True),
])
def test_what_is_a_real_host_and_what_is_not(host, real):
    assert is_real(host) is real


@pytest.mark.parametrize("template, host", [
    ("https://github.com/x/y", "github.com"), ("http://127.0.0.1:8080/a?b=c", "127.0.0.1"), ("wss://u:p" "@echo.invalid:9/z", "echo.invalid"),
    ("socks5://10.0.0.1:1080", "10.0.0.1"), ("http://[::1]:80/", "::1"), ("github.com/x", "github.com"), ("localhost:9222", "localhost"),
    ("proxy.example:3128", "proxy.example"), ("https://" + PLACEHOLDER + ".example.com/p", "example.com"), ("https://" + PLACEHOLDER, None),
    ("file:///tmp/x.html", None), ("about:blank", None), ("state.json", None), ("data.db", None), ("hello", None), ("a b c", None),
])
def test_how_a_host_is_read_from_a_string(template, host):
    assert parse_host(template) == host


@pytest.mark.parametrize("source, expected", [
    # a real attempt without the marker, through each way a host reaches a sink
    (_src("def test_a(page):", "    page.goto('https://github.com/')"), {("test_a", "unmarked")}),
    (_src("import urllib.request", "def test_a():", "    urllib.request.urlopen('https://pypi.org/pypi/x/json')"), {("test_a", "unmarked")}),
    (_src("from urllib.request import urlopen", "def test_a():", "    urlopen('https://pypi.org/pypi/x/json')"), {("test_a", "unmarked")}),
    (_src("import requests", "def test_a():", "    requests.get('https://api.ipify.org')"), {("test_a", "unmarked")}),
    (_src("import socket", "def test_a():", "    socket.create_connection(('github.com', 443))"), {("test_a", "unmarked")}),
    (_src("URL = 'https://github.com/'", "def test_a(page):", "    page.goto(URL)"), {("test_a", "unmarked")}),
    (_src("def test_a(page):", "    base = 'https://api.github.com'", "    page.goto(base + '/repos')"), {("test_a", "unmarked")}),
    (_src("def test_a(page, n):", "    page.goto(f'https://api.github.com/page/{n}')"), {("test_a", "unmarked")}),
    (_src("SITES = ['https://github.com', 'https://pypi.org']", "def test_a(page):", "    for site in SITES:", "        page.goto(site)"),
     {("test_a", "unmarked")}),
    (_src("import pytest", "@pytest.mark.parametrize('url', ['https://github.com/'])", "def test_a(page, url):", "    page.goto(url)"),
     {("test_a", "unmarked")}),
    (_src("import pytest", "@pytest.fixture", "def target():", "    return 'https://github.com/'", "def test_a(page, target):", "    page.goto(target)"),
     {("test_a", "unmarked")}),
    (_src("def fetch(u):", "    return urlopen(u)", "def test_a():", "    fetch('https://pypi.org/')"), {("test_a", "unmarked")}),
    (_src("def test_a(run):", "    run(url='https://github.com/')"), {("test_a", "unmarked")}),
    (_src("def test_a(run, clean):", "    script = 'page.goto(\"https://example.com\")'", "    run([clean, '-c', script])"), {("test_a", "unmarked")}),
    # a real attempt and a local-only check in one file, with the marker on the real one
    (_src("import pytest", E2E, "def test_real(page):", "    page.goto('https://github.com/')", "def test_local(page):",
          "    page.goto('http://127.0.0.1:8000/')"), {("test_local", "mixed")}),
    (_src("import pytest", "@pytest.mark.e2e", "def test_real(page):", "    page.goto('https://github.com/')", "def test_local(page):",
          "    page.goto('http://127.0.0.1:8000/')"), {("test_local", "mixed")}),
    (_src("def test_local(page):", "    page.goto('http://a.test/')", "def test_real(page):", "    page.goto('https://github.com/')"),
     {("test_local", "mixed"), ("test_real", "unmarked")}),
    (_src("import pytest", E2E, "class TestK:", "    def test_real(self, page):", "        page.goto('https://pypi.org/')", "    def test_local(self, page):",
          "        page.goto('http://localhost:1/')"), {("TestK.test_local", "mixed")}),
])
def test_a_real_site_rule_broken_is_red(source, expected):
    assert _kinds(source) >= expected, _kinds(source)


@pytest.mark.parametrize("source", [
    # the real attempt under the marker, alone in its file
    _src("import pytest", E2E, "def test_real(page):", "    page.goto('https://github.com/')", "def test_real_too(page):", "    page.goto('https://pypi.org/')"),
    _src("import pytest", "@pytest.mark.e2e", "def test_real(page):", "    page.goto('https://github.com/')"),
    _src("import pytest", "@pytest.mark.e2e", "class TestK:", "    def test_real(self, page):", "        page.goto('https://github.com/')"),
    _src("import pytest", "e2e = pytest.mark.e2e", "@e2e", "def test_real(page):", "    page.goto('https://github.com/')"),
    _src("import pytest", "pytestmark = [pytest.mark.e2e, pytest.mark.wall_clock]", "def test_real(page):", "    page.goto('https://github.com/')"),
    # a file that holds only local checks, and a function with no host at all beside a real attempt under the marker
    _src("def test_a(page):", "    page.goto('http://127.0.0.1:8000/')", "def test_b(page):", "    page.goto('http://a.test/')"),
    _src("import pytest", E2E, "def test_real(page):", "    page.goto('https://github.com/')", "def test_no_host():", "    assert 1 + 1 == 2"),
    # a host that no sink uses is no host: a sample for a parser, an expected value, a message
    _src("def test_a(parse):", "    assert parse('https://github.com/x') == ('github.com', '/x')"),
    _src("def test_a(d):", "    assert d.get('github.com') is None"),
    _src("def test_a():", "    names = ['github.com', 'pypi.org']", "    assert sorted(names) == names"),
    # a comment and a docstring are never read
    _src("def test_a(page):", "    \"\"\"goes to page.goto('https://github.com/')\"\"\"", "    # page.goto('https://pypi.org/')",
         "    page.goto('http://127.0.0.1:1/')"),
    # reserved names and addresses are not real
    _src("def test_a(page):", "    page.goto('http://a.test/')", "    page.goto('http://198.51.100.9/')", "    page.goto('http://[::1]:1/')"),
    # the code of a child interpreter that goes nowhere real
    _src("def test_a(run, clean):", "    run([clean, '-c', 'page.goto(\"http://127.0.0.1:8/\")'])"),
])
def test_a_legitimate_case_is_green(source):
    assert _kinds(source) == set(), _kinds(source)


def test_a_case_is_a_file_a_function_and_a_kind_never_a_line():
    one = _src("def test_a(page):", "    page.goto('https://github.com/')", "    page.goto('https://pypi.org/')")
    shifted = "# a comment\n\n\n" + one
    assert {c.key for c in scan_source(one, "tests/test_x.py")} == {("tests/test_x.py", "test_a", "unmarked")}
    assert {c.key for c in scan_source(one, "tests/test_x.py")} == {c.key for c in scan_source(shifted, "tests/test_x.py")}


def test_a_conftest_with_a_real_host_is_red_because_it_carries_no_marker():
    source = _src("import pytest", "@pytest.fixture", "def site(page):", "    page.goto('https://github.com/')")
    assert {c.kind for c in scan_source(source, "tests/conftest.py")} == {"unmarked"}




# --------------------------------------------------------------------------------------------------------------------------- a planted violation in a tree
def _plant(tmp_path, body, name="tools/tests/test_planted.py"):
    path = tmp_path / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(body, encoding="utf-8")
    return tmp_path


def test_a_planted_real_attempt_beside_a_local_check_is_red_with_where_what_fix_and_rule(tmp_path):
    root = _plant(tmp_path, _src("def test_local(page):", "    page.goto('http://127.0.0.1:1/')", "def test_real(page):", "    page.goto('https://github.com/')"))
    _plant(root, _src("def site(page):", "    page.goto('https://pypi.org/')"), "tools/tests/conftest.py")
    _plant(root, _src("import pytest", E2E, "def test_t(page):", "    page.goto('https://github.com/')"), "platform/ci/src/scripts/ci/test_alone.py")
    _plant(root, _src("def f(page):", "    page.goto('https://github.com/')"), "platform/ci/src/scripts/ci/helper.py")   # not a test file: out of the scan
    found = problems(root, [], None)
    assert len(found) == 3, found
    joined = "\n".join(found)
    for needle in ("tools/tests/test_planted.py:2", "kind `mixed`", "tools/tests/test_planted.py:4", "kind `unmarked`", "tools/tests/conftest.py:2",
                   "Fix:", "Rule: docs/decisions/test-02-real-sites-apart.md", "the harmless check and the attempt on a real site live in separate files"):
        assert needle in joined, needle
    assert "helper.py" not in joined and "test_alone" not in joined


def test_a_listed_case_is_green_a_row_with_no_case_is_red(tmp_path):
    root = _plant(tmp_path, _src("def test_real(page):", "    page.goto('https://github.com/')"))
    row = {"file": "tools/tests/test_planted.py", "function": "test_real", "kind": "unmarked", "why": "names a public host to a guard that refuses it"}
    assert problems(root, [row], None) == []
    gone = dict(row, function="test_other")
    found = problems(root, [row, gone], None)
    assert len(found) == 1 and "has no case in the series any more" in found[0] and "remove the row" in found[0], found
    found = problems(root, [dict(row, kind="mixed")], None)
    assert len(found) == 2, found                                                  # the unmarked case is unlisted, the mixed row has no case


def test_a_row_main_does_not_have_is_red_and_main_without_a_copy_accepts(tmp_path):
    root = _plant(tmp_path, _src("def test_a(page):", "    page.goto('https://github.com/')", "def test_z(page):", "    page.goto('https://pypi.org/')"))
    row_a = {"file": "tools/tests/test_planted.py", "function": "test_a", "kind": "unmarked", "why": "a reason"}
    row_z = dict(row_a, function="test_z")
    assert problems(root, [row_a, row_z], None) == [], "main has no copy yet: the rows are accepted"
    assert problems(root, [row_a, row_z], [row_a, row_z]) == []
    found = problems(root, [row_a, row_z], [row_a])
    assert len(found) == 1 and "test_z" in found[0] and "is not on main" in found[0] and "the list only shrinks" in found[0], found
    assert problems(root, [row_a, dict(row_z, why="another words")], [row_a, row_z]) == [], "the why may be reworded"


def test_the_shape_of_a_row_is_judged():
    row = {"file": "f.py", "function": "test_a", "kind": "mixed", "why": "a reason"}
    assert list_problems([row], None) == []
    for bad in (dict(row, why=" "), dict(row, kind="both"), {k: v for k, v in row.items() if k != "why"}, dict(row, extra="x")):
        assert list_problems([bad], None), bad
    assert len(list_problems([row, row], None)) == 1
    assert list_problems({"not": "a list"}, None)


def test_the_list_as_committed_is_well_formed():
    rows = load_rows()
    assert list_problems(rows, None) == []
    assert rows == sorted(rows, key=lambda r: (r["file"], r["function"], r["kind"])), "keep the list sorted (file, function, kind)"
