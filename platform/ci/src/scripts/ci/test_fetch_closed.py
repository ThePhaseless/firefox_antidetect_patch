#!/usr/bin/env python3
r"""scripts/ci/fetch_closed.py fetches the closed directories of the series and says nothing about their files.

The cases run the script against a toy private repository made with git in a temporary directory, a fake deploy key in the environment and the series'
own tools/closed.py (the series checkout: SERIES_REPO, or `.series` beside this tree, or the repository this tree is exported into); no network is
used (CLOSED_SOURCE_URL_TEMPLATE points at the local repository). They hold: no key, nothing fetched and one line; a key, the pinned commit fetched and
verified, only the dest, the commit and the tree_sha256 printed, the key file gone; a directory that is not the pinned tree, red; GitHub's host keys are the
published ones and ssh keeps checking the host.

    SERIES_REPO=<the series checkout> python3 scripts/ci/test_fetch_closed.py
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import fetch_closed  # noqa: E402

SCRIPT = HERE / "fetch_closed.py"
DEST = "gfx/toy"
REPO = "toy/private"
PATH_IN_REPO = "firefox/gfx/toy"
SECRET_FILES = {".gitattributes": "* text eol=crlf" + chr(10), "HiddenName.cpp": "int hidden_content_one;\n", "sub/OtherHidden.h": "int hidden_content_two;\n"}
IDENTITY = {"GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@users.noreply.github.com", "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@users.noreply.github.com"}


def series_tools() -> Path:
    """tools/ of the series checkout that holds closed.py."""
    places = [Path(os.environ["SERIES_REPO"])] if os.environ.get("SERIES_REPO") else []
    places += [ROOT / ".series"] + list(HERE.parents[4:5])
    for root in places:
        if (root / "tools" / "closed.py").is_file():
            return root / "tools"
    raise RuntimeError("the series checkout (tools/closed.py) is not at %s: set SERIES_REPO" % ", ".join(str(p) for p in places))


def git(cwd, *args) -> str:
    done = subprocess.run(["git", *args], cwd=str(cwd), capture_output=True, text=True, env=dict(os.environ, **IDENTITY))
    assert done.returncode == 0, done.stderr
    return done.stdout.strip()


def make_private(base: Path) -> tuple:
    """A toy private repository `toy/private` with the closed directory; returns (first commit, second commit)."""
    repo = base / "private" / REPO
    repo.mkdir(parents=True)
    git(repo, "init", "-q", ".")
    directory = repo / PATH_IN_REPO
    for rel, text in SECRET_FILES.items():
        (directory / rel).parent.mkdir(parents=True, exist_ok=True)
        (directory / rel).write_text(text, encoding="utf-8", newline="\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "one")
    first = git(repo, "rev-parse", "HEAD")
    (directory / "HiddenName.cpp").write_text("int hidden_content_changed;\n", encoding="utf-8", newline="\n")
    (repo / "other.txt").write_text("outside the closed path\n", encoding="utf-8", newline="\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "two")
    return first, git(repo, "rev-parse", "HEAD")


def tree_sha256(tools: Path, commit_dir: Path) -> str:
    done = subprocess.run([sys.executable, "-I", str(tools / "closed.py"), "tree-sha256", str(commit_dir)], capture_output=True, text=True)
    assert done.returncode == 0, done.stderr
    return done.stdout.strip()


def make_series(base: Path, tools: Path, commit: str, tree: str) -> Path:
    """A toy series checkout: the real tools/ and the decisions their failures cite, a SERIES with one folder, and its CLOSED.json."""
    series = base / "series"
    shutil.copytree(tools, series / "tools", ignore=shutil.ignore_patterns("__pycache__", "tests"))
    shutil.copytree(tools.parent / "docs" / "decisions", series / "docs" / "decisions")      # a Failure names its rule's file, which it checks
    (series / "SERIES").write_text("toy/folder\n", encoding="utf-8", newline="\n")
    (series / "toy" / "folder").mkdir(parents=True)
    pinned = {"dest": DEST, "repo": REPO, "path": PATH_IN_REPO, "commit": commit, "tree_sha256": tree, "gtest_suites": []}
    (series / "toy" / "folder" / "CLOSED.json").write_text(json.dumps(pinned, indent=1, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    return series


def run(base: Path, series: Path, key: str | None, private: Path, extra=()) -> tuple:
    """Runs the script; returns (exit code, stdout, the closed_args value, the temp directory)."""
    temp = base / "runner-temp"
    temp.mkdir(exist_ok=True)
    out = base / "github-output"
    out.write_text("", encoding="utf-8")
    env = {k: v for k, v in os.environ.items() if k not in (fetch_closed.KEY_ENV, "GITHUB_OUTPUT")}
    env.update({"RUNNER_TEMP": str(temp), "GITHUB_OUTPUT": str(out), fetch_closed.URL_ENV: private.as_uri() + "/{repo}"})
    env.update(IDENTITY)
    if key is not None:
        env[fetch_closed.KEY_ENV] = key
    done = subprocess.run([sys.executable, "-I", str(SCRIPT), "--series", str(series), "--into", str(base / "closed-out"), *extra], capture_output=True, text=True, env=env)
    values = [line[len("closed_args="):] for line in out.read_text(encoding="utf-8").splitlines() if line.startswith("closed_args=")]
    return done.returncode, done.stdout + done.stderr, values, temp


def leftovers(temp: Path) -> list:
    return [p for p in temp.rglob("*") if p.name in ("deploy-key", "known_hosts")]


WORKFLOWS = ROOT / ".github" / "workflows"
KEY_MAPPED = "${{ secrets.%s }}" % fetch_closed.KEY_ENV
ARGS_OUTPUT = "${{ steps.closed.outputs.closed_args }}"


def workflow_cases() -> list:
    """The workflows, read as data: each step that materializes the engine tree gets the closed directories (or none) as the policy says."""
    import yaml

    out = []
    wf = {p.name: yaml.safe_load(p.read_text(encoding="utf-8")) for p in sorted(WORKFLOWS.glob("*.yml"))}

    def steps(name, job):
        return wf[name]["jobs"][job]["steps"]

    def at(found, word):
        return [i for i, st in enumerate(found) if word in str(st.get("run", ""))]

    for name, job, required in (("checks.yml", "rebuilds", False), ("checks.yml", "tree", False), ("release.yml", "plan", True), ("release.yml", "report", True),
                                 ("publish.yml", "publish", True), ("republish.yml", "plan", True)):
        found = steps(name, job)
        # the materialize of this run's tree (`.series/tools/engine.py`); checks.yml:main-titles (which is not in this list) materializes MAIN's tree with main's series (`.series-main`) to
        # run main's test_ci.py for the floors, which reads no closed directory and is not this run's engine
        fetch, mat = at(found, "fetch_closed.py"), [i for i in at(found, "engine.py materialize") if ".series-main/" not in str(found[i].get("run", ""))]
        where = "%s:%s" % (name, job)
        ok = len(fetch) == 1 and len(mat) == 1 and fetch[0] < mat[0]
        fetch_step, mat_step = (found[fetch[0]], found[mat[0]]) if ok else ({}, {})
        out.append(("%s: one fetch before the one materialize; the key only in the fetch step's env, as exactly the secret; the materialize passes the fetch's closed_args%s"
                    % (where, "" if ok else " (steps: %s)" % [found[i].get("name") for i in fetch + mat]),
                    ok and fetch_step.get("id") == "closed" and fetch_step.get("env") == {fetch_closed.KEY_ENV: KEY_MAPPED}
                    and mat_step.get("env") == {"CLOSED_ARGS": ARGS_OUTPUT} and "$CLOSED_ARGS" in mat_step["run"]
                    and "secrets." not in json.dumps(mat_step) and "--series .series" in fetch_step["run"] and "--require-key" not in fetch_step["run"]))
        out.append(("%s: the materialize %s --require-closed (%s)" % (where, "passes" if required else "does not pass", "a release" if required else "a pull request passes --closed when it has the files, nothing when not"),
                    ok and ("--require-closed" in mat_step["run"]) == required))
    for name, declared_required in (("checks.yml", False), ("publish.yml", True)):
        on = wf[name].get(True, wf[name].get("on"))
        declared = on["workflow_call"].get("secrets", {})
        out.append(("%s: it declares the key under on.workflow_call.secrets, %s" % (name, "optional (a pull request from a fork has none)" if not declared_required else "required (a release is always checked with the closed files)"),
                    list(declared) == [fetch_closed.KEY_ENV] and declared[fetch_closed.KEY_ENV].get("required") is declared_required))
    for name, job in (("release.yml", "checks"), ("release.yml", "publish"), ("republish.yml", "publish")):
        out.append(("%s: the job %s hands the key to the called workflow by name, and nothing else" % (name, job), wf[name]["jobs"][job].get("secrets") == {fetch_closed.KEY_ENV: KEY_MAPPED}))
    out.append(("no workflow hands secrets with `inherit`", not any("inherit" in json.dumps(j.get("secrets", "")) for w in wf.values() for j in (w.get("jobs") or {}).values())))
    cargo = steps("cargo-tests.yml", next(iter(wf["cargo-tests.yml"]["jobs"])))
    mat = [st for st in cargo if "engine.py materialize" in str(st.get("run", ""))]
    out.append(("cargo-tests.yml: it materializes a sparse tree of gfx/wr and passes no closed directory, fetches none and holds no key",
                len(mat) == 1 and "--closed" not in mat[0]["run"] and "--require-closed" not in mat[0]["run"]
                and "fetch_closed" not in json.dumps(wf["cargo-tests.yml"]) and fetch_closed.KEY_ENV not in json.dumps(wf["cargo-tests.yml"])))
    build = steps("release.yml", "build")
    fetch, mat = at(build, "fetch_closed.py"), at(build, "engine.py materialize")
    ok = len(fetch) == 1 and len(mat) == 1 and fetch[0] < mat[0]
    fetch_step, mat_step = (build[fetch[0]], build[mat[0]]) if ok else ({}, {})
    out.append(("release.yml: the build job fetches the closed directories on its own runner, once, with the key only in that step's env and --require-key, and the materialize takes the fetch's closed_args and requires them",
                ok and fetch_step.get("id") == "closed" and fetch_step.get("env") == {fetch_closed.KEY_ENV: KEY_MAPPED} and "--require-key" in fetch_step["run"]
                and "--series .series" in fetch_step["run"] and mat_step.get("env", {}).get("CLOSED_ARGS") == ARGS_OUTPUT and "$CLOSED_ARGS" in mat_step["run"]
                and "--require-closed" in mat_step["run"] and "secrets." not in json.dumps(mat_step)
                and json.dumps(build).count("secrets.") == 1))
    return out


def cases() -> list:
    out = workflow_cases()

    def add(name, ok):
        out.append((name, bool(ok)))

    # the host keys are the published ones, and ssh keeps checking
    got = {key.split()[0]: fetch_closed.fingerprint(key) for key in fetch_closed.HOST_KEYS}
    add("host keys: the three keys pinned have the fingerprints GitHub publishes (docs.github.com, githubs-ssh-key-fingerprints)", got == fetch_closed.HOST_FINGERPRINTS and len(got) == 3)
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        command = fetch_closed.ssh_command(base / "k", base / "h")
        add("ssh: host key checking is on, against the pinned file alone, and this key only",
            "StrictHostKeyChecking=yes" in command and "UserKnownHostsFile=" in command and "GlobalKnownHostsFile=/dev/null" in command and "IdentitiesOnly=yes" in command
            and "accept-new" not in command and "StrictHostKeyChecking=no" not in command)
        keyfile = fetch_closed.write_key(base, "-----BEGIN FAKE-----\nabc\r\n-----END FAKE-----")
        text = keyfile.read_bytes()
        add("key file: written with its final newline and without carriage returns", text.endswith(b"-----END FAKE-----\n") and b"\r" not in text)
        add("key file: mode 0600 (a system with POSIX modes)", os.name == "nt" or (keyfile.stat().st_mode & 0o777) == 0o600)
    source = SCRIPT.read_text(encoding="utf-8")
    add("script: no ssh-keyscan and no copy of tools/closed.py (it is imported from the series checkout)",
        "ssh-keyscan" not in source.replace("no ssh-keyscan", "") and "from closed import" not in source and "def tree_sha256_of_dir" not in source)
    add("script: the secret's name is written once, as KEY_ENV", source.count('"CLOSED_SOURCE_DEPLOY_KEY"') == 1 and fetch_closed.KEY_ENV == "CLOSED_SOURCE_DEPLOY_KEY")

    try:
        tools = series_tools()
    except RuntimeError as error:
        add("series: %s" % error, False)
        return out

    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        first, second = make_private(base)
        private = base / "private"
        good_dir = base / "expect"
        for rel, text in SECRET_FILES.items():
            (good_dir / rel).parent.mkdir(parents=True, exist_ok=True)
            (good_dir / rel).write_text(text, encoding="utf-8", newline="\n")
        tree = tree_sha256(tools, good_dir)
        series = make_series(base, tools, first, tree)

        # no key
        code, said, values, temp = run(base, series, None, private)
        add("no key: nothing is fetched, one line says so, closed_args is empty and the run goes on",
            code == 0 and len([l for l in said.splitlines() if l.strip()]) == 1 and fetch_closed.KEY_ENV in said and values == [""]
            and not (base / "closed-out").exists())
        code, said, values, temp = run(base, series, "  \n", private)
        add("a blank key is no key", code == 0 and values == [""] and not (base / "closed-out").exists())
        code, said, values, temp = run(base, series, None, private, ("--require-key",))
        add("--require-key: no key is red, in one line that names the variable, with no closed_args (the build job, which needs the files)",
            code == 1 and len([l for l in said.splitlines() if l.strip()]) == 1 and fetch_closed.KEY_ENV in said and values == [] and not (base / "closed-out").exists())

        # a key: fetched at the pinned commit (the first, though the repository has a second), verified, and quiet
        fake = "FAKE-KEY-TEXT-0123456789"
        code, said, values, temp = run(base, series, fake, private)
        lines = [l for l in said.splitlines() if l.strip()]
        add("fetch: exit 0 and one line per dest, the dest, the commit and the tree_sha256 and nothing else%s" % ("" if code == 0 else ": %s" % said),
            code == 0 and lines == ["%s commit %s tree_sha256 %s" % (DEST, first, tree)])
        add("fetch: no file name and no file content on the output (stdout and stderr)",
            not any(name in said for name in list(SECRET_FILES) + ["OtherHidden", "hidden_content", "other.txt", "firefox/"]) and fake not in said)
        arg = values[0] if len(values) == 1 else ""
        prefix = "--closed %s=" % DEST
        directory = Path(arg[len(prefix):]) if arg.startswith(prefix) else None
        add("fetch: closed_args is one --closed <dest>=<directory> with forward slashes, and the directory holds exactly the pinned files",
            directory is not None and "\\" not in arg and directory.is_dir()
            and sorted(p.relative_to(directory).as_posix() for p in directory.rglob("*") if p.is_file()) == sorted(SECRET_FILES)
            and (directory / "HiddenName.cpp").read_text(encoding="utf-8") == SECRET_FILES["HiddenName.cpp"])
        add("fetch: the directory is the one tools/closed.py hashes to the pinned value (the pinned commit, not the repository's head)",
            directory is not None and tree_sha256(tools, directory) == tree)
        add("fetch: the key file and the host file are removed at the end", leftovers(temp) == [])

        # the pin is not the files
        (base / "bad").mkdir()
        bad = make_series(base / "bad", tools, first, "0" * 64)
        code, said, values, temp = run(base / "bad", bad, fake, private)
        add("a directory that is not the pinned tree: red, the dest and the pinned hash said, no file named, no closed_args, the key file gone",
            code == 1 and DEST in said and "do not hash to the pinned tree_sha256" in said and not any(name in said for name in SECRET_FILES) and values == []
            and leftovers(temp) == [])
        # the series and the closed files do not agree (tools/closed.py: caller_problems, name_problems)
        (base / "unused").mkdir()
        unused = make_series(base / "unused", tools, first, tree)
        (unused / "toy" / "folder" / "FOLDER.json").write_text(json.dumps({"closed_callers": ["StealthNobodyCalls"]}), encoding="utf-8")
        code, said, values, temp = run(base / "unused", unused, fake, private)
        add("a closed_callers symbol the closed files do not use: red, the symbol said, no file named, no closed_args, the key file gone",
            code == 1 and "StealthNobodyCalls" in said and not any(name in said for name in ("HiddenName", "OtherHidden")) and values == []
            and leftovers(temp) == [])
        (base / "named").mkdir()
        named = make_series(base / "named", tools, first, tree)
        (named / "toy" / "folder" / "FEATURE.md").write_text("see HiddenName.cpp\n", encoding="utf-8", newline="\n")
        code, said, values, temp = run(base / "named", named, fake, private)
        add("a series line that names a closed source file: red, the line said and not the name, no closed_args, the key file gone",
            code == 1 and "toy/folder/FEATURE.md:1" in said and "HiddenName" not in said and values == [] and leftovers(temp) == [])
        # a commit the private repository does not have
        (base / "none").mkdir()
        none = make_series(base / "none", tools, "1" * 40, tree)
        code, said, values, temp = run(base / "none", none, fake, private)
        add("a pinned commit the private repository does not have: red, one failure, the key file gone",
            code == 1 and said.startswith("closed source: git fetch failed") and values == [] and leftovers(temp) == [] and fake not in said)
    return out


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
