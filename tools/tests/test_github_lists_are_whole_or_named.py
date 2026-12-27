"""ci-06 (docs/decisions/ci-06-artifacts-are-taken-by-name.md): a list of the GitHub REST API is read whole or by exact name.

The API answers a list (artifacts, jobs, runs, runners, caches, releases, ...) one page at a time, 30 entries by default and 100 at most. A read of
page one finds what is there only while the list is short: a build that made more than 100 artifacts loses the one the script looks for, and nothing
says so. This test walks the scripts and workflows of the series and is red for every read of a list that neither asks for one name (`?name=`) nor
reads every page (`page=` in the endpoint, a `"page"` key of the query built in the same function, or `gh api --paginate`).

What it scans, found by walking the folders (no list of files): `tools/**/*.py` (not `tools/tests`), `platform/ci/src/scripts/**` (`.py` and `.sh`, not
`test_*.py`), `platform/ci/src/.github/workflows/*.yml` and `.github/workflows/*.yml`.

A read of a list is a path `repos/<repo>/.../<collection>` (the last segment is a collection: artifacts, jobs, runs, runners, caches, releases, ...)
that no id or placeholder follows. A call that creates or changes (POST, PUT, PATCH, DELETE, `-d`, `--data`, `-F`, `gh api -f`) is not a read.
In a Python file the endpoint is a string of the syntax tree and the call is the one that takes it; in a `.sh` or `.yml` file the command is a line
with its `\\` continuations joined.

    python -m pytest -q tools/tests/test_github_lists_are_whole_or_named.py
"""
import ast
import re
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from failure import fail  # noqa: E402

RULE = "ci-06-artifacts-are-taken-by-name"
FIX = ("take the list by exact name (`?name=<name>` in the endpoint) or read every page (`&per_page=100&page=<n>` in a loop until a page is short, "
       "or `gh api --paginate`)")

# The last segment of a list endpoint. An id, a placeholder or a verb after it (`runs/%s`, `runs/%s/cancel`, `artifacts/%d/zip`) makes the path an item.
COLLECTIONS = frozenset({
    "artifacts", "jobs", "runs", "runners", "caches", "releases", "tags", "branches", "pulls", "commits", "issues", "check-runs", "check-suites",
    "comments", "workflows", "assets", "labels", "statuses", "deployments", "environments", "secrets", "variables", "files", "reviews", "events",
    "forks", "hooks", "keys", "milestones", "collaborators", "contributors", "teams", "topics", "repositories", "organizations", "packages", "versions"})
WRITE_METHODS = frozenset({"POST", "PUT", "PATCH", "DELETE"})
WRITE_WORDS = frozenset({"-d", "--data", "--data-raw", "--data-binary", "--data-urlencode", "--input", "--field", "--raw-field", "-F", "--form",
                         "-T", "--upload-file", "--json"})
GH_WRITE_FLAG = "-f"  # `gh api -f key=value` makes a POST unless `-X GET` says otherwise (for curl `-f` is --fail, no write)

# An endpoint inside a Python string: the whole string is the endpoint, with or without the host and a leading slash.
PY_ENDPOINT = re.compile(r"(?:https?://[\w.-]*github\.com)?/?(repos/\S*)")
# An endpoint inside a shell or workflow line.
TEXT_ENDPOINT = re.compile(r"(?<![\w.%${}-])(repos/(?:\$\{\{.*?\}\}|[^\s\"'`)])*)")
NAMED = re.compile(r"(?:[?&]|(?<=\s))name=")
PAGED = re.compile(r"(?:[?&]|(?<=\s))page=")
GH_API = re.compile(r"\bgh\s+api\b")
CALLER = re.compile(r"\b(?:gh\s+api|curl|wget)\b")
SH_METHOD = re.compile(r"(?:-X|--method|--request)[ =]?\s*[\"']?([A-Za-z]+)")


def collection_of(endpoint):
    """The collection a `repos/...` endpoint lists, or '' when the path names one item or an action."""
    path = endpoint.partition("?")[0]
    segments = [s for s in path.split("/") if s]
    if len(segments) >= 3 and segments[0] == "repos" and segments[-1] in COLLECTIONS:
        return segments[-1]
    return ""


def _failure(path, line, endpoint):
    return fail("%s:%d" % (path, line), "`%s` lists %s and reads one page of it: it has no `name=` and no `page=` or `--paginate`"
                % (endpoint, collection_of(endpoint)), FIX, RULE)


# ---- Python --------------------------------------------------------------------------------------------------------------------------

def _text_of(node):
    """The text of a string or f-string node, with `{}` for a formatted value; None for any other node."""
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value
    if isinstance(node, ast.JoinedStr):
        return "".join(v.value if isinstance(v, ast.Constant) else "{}" for v in node.values)
    return None


def _strings_in(node):
    return [t for t in (_text_of(n) for n in ast.walk(node) if not isinstance(n, ast.FormattedValue)) if t is not None]


def _is_write(strings, keywords):
    if any(s in WRITE_METHODS for s in strings) or any(k.arg == "method" and _text_of(k.value) in WRITE_METHODS for k in keywords):
        return True
    if "GET" in strings or "-G" in strings or "--get" in strings:
        return False
    return any(s in WRITE_WORDS or s == GH_WRITE_FLAG for s in strings)


def _paging_in_function(function):
    """Does the function build a query with a "page" key (or text `page=`) or ask for one name in a urlencode()?"""
    named = paged = False
    for node in ast.walk(function):
        text = _text_of(node) if not isinstance(node, ast.FormattedValue) else None
        if text is not None and (text == "page" or PAGED.search(text)):
            paged = True
        if isinstance(node, ast.Call) and getattr(node.func, "attr", getattr(node.func, "id", "")) == "urlencode":
            named = named or any(_text_of(k) == "name" for d in ast.walk(node) if isinstance(d, ast.Dict) for k in d.keys if k is not None)
    return named, paged


def python_reads(path, text):
    """FAIL lines for the unbounded reads of a list in one Python source."""
    tree = ast.parse(text)
    parents = {child: parent for parent in ast.walk(tree) for child in ast.iter_child_nodes(parent)}
    out = []
    for node in ast.walk(tree):
        endpoint = _text_of(node)
        parent = parents.get(node)
        if endpoint is None or isinstance(parent, (ast.JoinedStr, ast.FormattedValue)) or isinstance(parent, ast.Expr):
            continue  # a part of an f-string, or a docstring or a bare string statement
        match = PY_ENDPOINT.fullmatch(endpoint)
        if not match or not collection_of(match.group(1)):
            continue
        call, child, function, current = None, node, None, parent
        while current is not None:
            if call is None and isinstance(current, ast.Call) and child is not current.func:
                call = current
            if isinstance(current, (ast.FunctionDef, ast.AsyncFunctionDef)):
                function = current
                break
            child, current = current, parents.get(current)
        scope = function or tree
        strings = _strings_in(call) if call is not None else _strings_in(scope)
        keywords = call.keywords if call is not None else []
        named_key, paged_key = _paging_in_function(scope)
        if (_is_write(strings, keywords) or NAMED.search(endpoint) or PAGED.search(endpoint) or "--paginate" in strings or named_key or paged_key):
            continue
        out.append(_failure(path, node.lineno, match.group(1)))
    return out


# ---- shell and workflow ---------------------------------------------------------------------------------------------------------------

def logical_lines(text):
    """(first line number, [(offset in the joined text, line number)], joined text) of each command: a `\\` at the end of a line continues it; a line
    whose first character is `#` is a comment."""
    lines = text.splitlines()
    out, i = [], 0
    while i < len(lines):
        if lines[i].lstrip().startswith("#"):
            i += 1
            continue
        start, joined, offsets = i + 1, "", []
        while i < len(lines):
            line = lines[i]
            offsets.append((len(joined), i + 1))
            continued = line.rstrip().endswith("\\")
            joined += (line.rstrip()[:-1] if continued else line) + " "
            i += 1
            if not continued:
                break
        out.append((start, offsets, joined))
    return out


def _line_at(offsets, position):
    line = offsets[0][1]
    for offset, number in offsets:
        if offset <= position:
            line = number
    return line


def text_reads(path, text):
    """FAIL lines for the unbounded reads of a list in a shell script or a workflow."""
    out = []
    for _, offsets, command in logical_lines(text):
        if not CALLER.search(command):
            continue
        method = SH_METHOD.search(command)
        gh = bool(GH_API.search(command))
        write_flags = WRITE_WORDS | ({GH_WRITE_FLAG} if gh else set())
        words = set(command.split())
        if method and method.group(1).upper() in WRITE_METHODS:
            continue
        if not (method and method.group(1).upper() == "GET") and "-G" not in words and "--get" not in words and words & write_flags:
            continue
        for found in TEXT_ENDPOINT.finditer(command):
            endpoint = found.group(1)
            if not collection_of(re.sub(r"\$\{\{.*?\}\}", "x", endpoint)):
                continue
            if "--paginate" in words or NAMED.search(command) or PAGED.search(command):
                continue
            out.append(_failure(path, _line_at(offsets, found.start()), endpoint))
    return out


# ---- the series ----------------------------------------------------------------------------------------------------------------------

def series_files(root):
    """The scripts and workflows to scan, relative to `root`, found by walking the folders."""
    found = [p for p in (root / "tools").rglob("*.py") if "tests" not in p.relative_to(root / "tools").parts[:-1]]
    scripts = root / "platform" / "ci" / "src" / "scripts"
    found += [p for p in scripts.rglob("*") if p.suffix in (".py", ".sh") and not p.name.startswith("test_") and "__pycache__" not in p.parts]
    for folder in (root / "platform" / "ci" / "src" / ".github" / "workflows", root / ".github" / "workflows"):
        found += folder.glob("*.yml")
    return sorted(set(found))


def reads_of(path, text):
    return python_reads(path, text) if path.endswith(".py") else text_reads(path, text)


def unbounded_reads(root):
    out = []
    for file in series_files(root):
        out += reads_of(file.relative_to(root).as_posix(), file.read_text(encoding="utf-8"))
    return out


def test_the_series_reads_every_github_list_whole_or_by_name():
    files = series_files(ROOT)
    assert any(f.suffix == ".py" for f in files) and any(f.suffix == ".sh" for f in files) and any(f.suffix == ".yml" for f in files), \
        "the walk found no .py, .sh or .yml file to scan: %s" % ROOT
    found = unbounded_reads(ROOT)
    assert not found, "\n".join(found)


# ---- the detector on small texts -------------------------------------------------------------------------------------------------------

PY_RED = {
    "gh list of jobs, one page": 'import subprocess\ndef f(repo, run):\n    return subprocess.run(["gh", "api", "repos/%s/actions/runs/%s/jobs" % (repo, run)])\n',
    "per_page is not page": 'def f(gh, repo):\n    return gh(["repos/%s/actions/runs/1/artifacts?per_page=100" % repo])\n',
    "workflow runs with a status filter": 'def f(api, repo):\n    return api("repos/%s/actions/workflows/release.yml/runs?status=success&per_page=30" % repo)\n',
    "runners through a client, GET": 'def f(c, repo):\n    return c.call("GET", "/repos/%s/actions/runners?per_page=100" % repo)\n',
    "an f-string endpoint": 'def f(gh, repo):\n    return gh([f"repos/{repo}/actions/caches?per_page=100"])\n',
    "the host in the string": 'def f(get, repo):\n    return get("https://api.github.com/repos/%s/releases" % repo)\n',
    "a name outside the endpoint is not a filter": 'def f(gh, repo, name):\n    gh(["repos/%s/actions/artifacts" % repo])\n    return name == "name"\n',
    "an explicit GET beside -f stays a read": 'def f(gh, repo):\n    return gh(["-X", "GET", "-f", "state=open", "repos/%s/pulls" % repo])\n',
}
PY_GREEN = {
    "exact name": 'def f(gh, repo, leg):\n    return gh(["repos/%s/actions/runs/1/artifacts?name=symbols-%s" % (repo, leg)])\n',
    "name in a later parameter": 'def f(gh, repo):\n    return gh(["repos/%s/actions/artifacts?per_page=100&name=asset" % repo])\n',
    "page in the endpoint": 'def f(gh, repo, n):\n    return gh(["repos/%s/actions/runs?per_page=100&page=%d" % (repo, n)])\n',
    "page key of the query built in the function": (
        'import urllib.parse\ndef f(get, repo, page):\n    base = "https://api.github.com/repos/%s/actions/caches" % repo\n'
        '    query = urllib.parse.urlencode({"ref": "x", "per_page": 100, "page": page})\n    return get("%s?%s" % (base, query))\n'),
    "name key of a urlencode": (
        'import urllib.parse\ndef f(get, repo):\n    base = "https://api.github.com/repos/%s/actions/artifacts" % repo\n'
        '    return get(base + "?" + urllib.parse.urlencode({"name": "asset"}))\n'),
    "--paginate": 'import subprocess\ndef f(repo):\n    return subprocess.run(["gh", "api", "repos/%s/releases" % repo, "--paginate"])\n',
    "POST as a constant": 'def f(c, repo):\n    return c.call("POST", "/repos/%s/actions/runners" % repo, {"a": 1})\n',
    "-X POST": 'def f(api, repo):\n    return api("-X", "POST", "repos/%s/releases" % repo)\n',
    "--method DELETE": 'def f(api, repo):\n    return api("--method", "DELETE", "repos/%s/actions/caches" % repo)\n',
    "method= keyword": 'def f(req, repo):\n    return req("https://api.github.com/repos/%s/issues" % repo, method="PATCH")\n',
    "-d data": 'def f(sh, repo):\n    return sh(["curl", "-d", "{}", "https://api.github.com/repos/%s/releases" % repo])\n',
    "gh -f makes a POST": 'def f(gh, repo):\n    return gh(["-f", "body=x", "repos/%s/issues/1/comments" % repo])\n',
    "a run of one item": 'def f(gh, repo, run):\n    return gh(["repos/%s/actions/runs/%d" % (repo, run)])\n',
    "a release by tag": 'def f(gh, repo, tag):\n    return gh(["repos/%s/releases/tags/%s" % (repo, tag)])\n',
    "a commit by ref": 'def f(gh, repo, ref):\n    return gh(["repos/%s/commits/%s" % (repo, ref)])\n',
    "a commit by f-string": 'def f(gh, repo, ref):\n    return gh([f"repos/{repo}/commits/{ref}"])\n',
    "a runner token": 'def f(c, repo):\n    return c.call("GET", "/repos/%s/actions/runners/generate-jitconfig" % repo)\n',
    "an action on a run": 'def f(api, repo, run):\n    return api("repos/%s/actions/runs/%s/cancel" % (repo, run))\n',
    "an archive": 'def f(gh, repo, art):\n    return gh(["repos/%s/actions/artifacts/%d/zip" % (repo, art)], binary=True)\n',
    "the contents of a path": 'def f(gh, repo, path):\n    return gh([f"repos/{repo}/contents/{path}"])\n',
    "a docstring": 'def f():\n    """Reads `gh api repos/<repo>/releases`."""\n    return 1\n',
    "a message": 'def f(repo):\n    print("gh api repos/%s/releases failed" % repo)\n',
}
SH_RED = {
    "gh api in a shell script": '#!/bin/sh\ngh api "repos/$REPO/actions/runs/$RUN/artifacts" --jq ".artifacts[].name"\n',
    "gh api with per_page only": 'gh api "repos/$REPO/actions/runs/$RUN/artifacts?per_page=100"\n',
    "curl of a list": 'curl -sS -H "Accept: application/vnd.github+json" "https://api.github.com/repos/$REPO/releases"\n',
    "a workflow step": 'jobs:\n  j:\n    steps:\n      - run: |\n          gh api "repos/${{ github.repository }}/actions/runs/1/jobs" --jq .jobs\n',
    "the endpoint on a continuation line": 'gh api \\\n  "repos/$REPO/actions/runners?per_page=100" \\\n  --jq .runners\n',
    "-X GET beside -f": 'gh api -X GET -f status=open "repos/$REPO/pulls"\n',
    "curl -G with data-urlencode of another key": 'curl -G --data-urlencode "state=open" "https://api.github.com/repos/$REPO/pulls"\n',
    "a name of a jq filter is not a filter": 'gh api "repos/$REPO/actions/artifacts" --jq \'.artifacts[] | select(.name=="x")\'\n',
}
SH_GREEN = {
    "exact name": 'gh api "repos/$REPO/actions/runs/$RUN/artifacts?name=asset-$leg" --jq .artifacts\n',
    "name in a workflow step": 'steps:\n  - run: |\n      id="$(gh api "repos/$GITHUB_REPOSITORY/actions/runs/$RUN/artifacts?name=asset-$leg" --jq \'.artifacts[0].id\')"\n',
    "page in the endpoint": 'gh api "repos/$REPO/actions/runs?per_page=100&page=$n"\n',
    "page as a gh field": 'gh api -X GET "repos/$REPO/actions/runs" -f per_page=100 -f page=2\n',
    "--paginate": 'gh api "repos/$REPO/releases" --paginate\n',
    "--paginate on a continuation line": 'gh api \\\n  "repos/$REPO/actions/runs/1/jobs" \\\n  --paginate --jq .jobs\n',
    "name on a continuation line": 'curl -sS \\\n  "https://api.github.com/repos/$REPO/actions/artifacts" \\\n  --data-urlencode name=asset -G\n',
    "curl -X POST": 'curl -sS -X POST -H "Accept: x" \\\n  "https://api.github.com/repos/$REPO/releases" \\\n  -d "$(python3 -c "print(1)")"\n',
    "curl -XPOST glued": 'curl -XPOST "https://api.github.com/repos/$REPO/releases"\n',
    "curl --request PUT": 'curl --request PUT "https://api.github.com/repos/$REPO/actions/variables"\n',
    "curl -d": 'curl "https://api.github.com/repos/$REPO/releases" -d \'{}\'\n',
    "curl --data": 'curl --data "{}" "https://api.github.com/repos/$REPO/issues/1/comments"\n',
    "gh --method POST": 'gh api --method POST "repos/$REPO/actions/runs/1/artifacts"\n',
    "gh -f makes a POST": 'gh api -f body=x "repos/$REPO/issues/1/comments"\n',
    "a release by tag": 'curl -fsSL "https://api.github.com/repos/$1/releases/tags/$2"\n',
    "a run": 'gh api "repos/$GITHUB_REPOSITORY/actions/runs/$BUILD_RUN_ID" --jq .head_sha\n',
    "an archive": 'gh api "repos/$GITHUB_REPOSITORY/actions/artifacts/$id/zip" > "asset.zip"\n',
    "a comment line": '# gh api "repos/$REPO/actions/runs/1/artifacts" reads one page\nexit 0\n',
    "an assignment is not a call": 'UPLOAD_URL="https://uploads.github.com/repos/$REPO/releases/$ID/assets"\n',
    "no api call": 'echo "repos/$REPO/releases"\n',
}


@pytest.mark.parametrize("name", sorted(PY_RED))
def test_a_python_read_of_a_list_with_one_page_is_red(name):
    found = reads_of("x.py", PY_RED[name])
    assert len(found) == 1, "%s: %r" % (name, found)


@pytest.mark.parametrize("name", sorted(PY_GREEN))
def test_a_python_read_that_is_named_paged_written_or_of_one_item_is_green(name):
    assert reads_of("x.py", PY_GREEN[name]) == [], name


@pytest.mark.parametrize("name", sorted(SH_RED))
def test_a_shell_or_workflow_read_of_a_list_with_one_page_is_red(name):
    for suffix in (".sh", ".yml"):
        found = reads_of("x" + suffix, SH_RED[name])
        assert len(found) == 1, "%s%s: %r" % (name, suffix, found)


@pytest.mark.parametrize("name", sorted(SH_GREEN))
def test_a_shell_or_workflow_read_that_is_named_paged_written_or_of_one_item_is_green(name):
    for suffix in (".sh", ".yml"):
        assert reads_of("x" + suffix, SH_GREEN[name]) == [], name + suffix


def test_a_failure_says_the_line_the_endpoint_and_the_way_out():
    (failure,) = reads_of("scripts/x.py", "def f(gh, repo):\n\n    return gh(['repos/%s/actions/runs/1/artifacts?per_page=100' % repo])\n")
    assert failure.where == "scripts/x.py:3"
    assert "repos/%s/actions/runs/1/artifacts?per_page=100" in failure.what and "one page" in failure.what
    assert "?name=" in failure.fix and "page=" in failure.fix and "--paginate" in failure.fix
    assert failure.rule == RULE
    (failure,) = reads_of("x.sh", "gh api \\\n  -H x \\\n  \"repos/$REPO/actions/runners\"\n")
    assert failure.where == "x.sh:3"


def test_the_walk_finds_the_scripts_and_workflows_and_leaves_the_tests_of_the_series_out(tmp_path):
    for rel in ("tools/a.py", "tools/tests/test_a.py", "tools/tests/helper.py", "platform/ci/src/scripts/x.sh", "platform/ci/src/scripts/ci/y.py",
                "platform/ci/src/scripts/ci/test_y.py", "platform/ci/src/scripts/ci/__pycache__/z.py", "platform/ci/src/.github/workflows/w.yml",
                ".github/workflows/v.yml", "docs/n.py"):
        (tmp_path / rel).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / rel).write_text("", encoding="utf-8")
    assert [f.relative_to(tmp_path).as_posix() for f in series_files(tmp_path)] == [
        ".github/workflows/v.yml", "platform/ci/src/.github/workflows/w.yml", "platform/ci/src/scripts/ci/y.py", "platform/ci/src/scripts/x.sh", "tools/a.py"]
