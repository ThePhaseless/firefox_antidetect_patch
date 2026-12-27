#!/usr/bin/env python3
"""No workflow and no script of the series names the machine the legs used to be rented on: they build on the managed runner their `runs-on` names, one per job.

The legs compiled on a server rented for the run, turned on and watched and turned off by a job of release.yml and by a sweeper workflow, with an account's secret and a
runner-admin token held behind an environment. All of that is gone, and what stays gone is checked here: a name of that machinery in a workflow or in a script is red, so that a
secret, an environment or a label of it cannot come back as a leftover of a merge or a copy of an old step.

What is looked for (the words are built from pieces below, so that this file does not name them itself):
  * the module that turned the server on, and the bootstrap, runner and resolver scripts it sent;
  * the account's secrets and variables (every name that starts with the provider's in capitals and an underscore) and the runner-admin token;
  * the environment that held them, and any other name that starts with the provider's and a hyphen (a runner label, a workflow, an environment);
  * a `runs-on` that names a runner label of it.
What is allowed: the branch prefix `latitude/` (a candidate is proved on a branch `latitude/<name>`; it names a branch, not a machine).

Two files are left out, each with its reason (LEFT_OUT): scripts/ci/retired-cases.json, the record of the cases that were retired with the machinery, which names their modules and titles, and
scripts/ci/release_graph_before.json, the graph of the commit before, which test_release_graph_unchanged.py compares the graph with. Nothing else is.

    python3 scripts/ci/test_no_rented_node.py
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

PROVIDER = "lati" + "tude"
#: The names, each as (what it is, the pattern).
NAMES = (
    ("the module that turned the server on", re.compile(PROVIDER + "_" + "node", re.I)),
    ("the bootstrap and runner scripts the server was sent", re.compile(r"node_(?:bootstrap|runner|deps_resolve)\b")),
    ("a secret or variable of the account", re.compile(r"\b" + PROVIDER.upper() + r"_[A-Z0-9_]+")),
    ("the runner-admin token", re.compile("RUNNER" + "_ADMIN_TOKEN")),
    ("a job, an input, an output or a variable of the node's machinery (its watches, its stop, the refusal of a re-run, its label, its shared folders), or a `matrix.` field of it",
     re.compile(r"\b(?:" + "|".join(["watch" + r"-\d+", "stop" + "-node", "rerun" + "-refused", "node" + "_label", "NODE" + r"_(?:CLOSED|SHARED|PROVIDER)"]) + r")\b|matrix\." + "node" + r"\b|needs\." + "node" + r"\b|^  " + "node" + ":\\s*$")),
    ("a name of the provider's with a hyphen (the environment, a runner label, a workflow)", re.compile(r"\b" + PROVIDER + r"-[A-Za-z0-9]", re.I)),
)
#: The files that are not read, with why.
LEFT_OUT = {"scripts/ci/retired-cases.json": "the record of the cases retired with the machinery: it names their modules and titles",
            "scripts/ci/release_graph_before.json": "the `needs` and `if` of the jobs of the commit before kind=red-on-old, which test_release_graph_unchanged.py compares the graph with"}
SKIP_DIRS = {"__pycache__", ".git"}


def files_of(root: Path) -> dict:
    """{path relative to root: text} of every text file of .github and scripts, but the ones that are left out."""
    found = {}
    for top in (".github", "scripts"):
        base = root / top
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            relative = path.relative_to(root).as_posix()
            if not path.is_file() or SKIP_DIRS & set(path.relative_to(root).parts) or relative in LEFT_OUT:
                continue
            data = path.read_bytes()
            if b"\0" in data:
                continue
            found[relative] = data.decode("utf-8", errors="replace")
    return found


def findings(files: dict) -> list:
    """Each name of the machinery in each file, as "<file>:<line>: <what it is>: <the text>"; empty when there is none."""
    found = []
    for relative, body in sorted(files.items()):
        for number, line in enumerate(body.splitlines(), 1):
            for what, pattern in NAMES:
                match = pattern.search(line)
                if match:
                    found.append("%s:%d: %s: %s" % (relative, number, what, match.group(0)))
    return found


def runs_on_labels(workflow_text: str) -> list:
    """The `runs-on` of every job of a workflow, as the text of its value (a label, a list, an expression)."""
    import yaml

    doc = yaml.safe_load(workflow_text) or {}
    return [json.dumps(job.get("runs-on")) for job in (doc.get("jobs") or {}).values() if isinstance(job, dict)]


def cases() -> list:
    out = []
    files = files_of(ROOT)
    found = findings(files)
    out.append(("no rented node: no workflow and no script names the server the legs were rented on, its module, scripts, secrets, runner-admin token, environment or labels (%d files read%s)"
                % (len(files), "" if not found else "; first: %s" % "; ".join(found[:3])), len(files) > 50 and not found))
    workflows = {p: b for p, b in files.items() if p.startswith(".github/workflows/") and p.endswith(".yml")}
    labels = [label for body in workflows.values() for label in runs_on_labels(body)]
    out.append(("no rented node: every `runs-on` of every job is read as data, and none names a label of the provider's (%d jobs)" % len(labels),
                len(labels) > 20 and not any(PROVIDER + "-" in label.lower() for label in labels)))
    out.append(("no rented node: the scan reads release.yml and legs.py, and the two files left out are the record of retired cases and the graph of the commit before",
                ".github/workflows/release.yml" in files and "scripts/ci/legs.py" in files
                and sorted(LEFT_OUT) == ["scripts/ci/release_graph_before.json", "scripts/ci/retired-cases.json"]
                and all((ROOT / name).is_file() and name not in files for name in LEFT_OUT)))
    # the check is red on each name, in a workflow and in a script, and green on the branch prefix
    toy = {
        "the environment": ("w.yml", "jobs:\n  build:\n    environment: " + PROVIDER + "-builder\n"),
        "a runner label": ("w.yml", "jobs:\n  build:\n    runs-on: " + PROVIDER + "-7-1\n"),
        "the module": ("s.py", "import " + PROVIDER + "_" + "node\n"),
        "the bootstrap": ("s.sh", "bash scripts/ci/node_" + "bootstrap.sh\n"),
        "a secret": ("w.yml", "env:\n  KEY: ${{ secrets." + PROVIDER.upper() + "_API_KEY }}\n"),
        "the token": ("w.yml", "env:\n  T: ${{ secrets.RUNNER" + "_ADMIN_TOKEN }}\n"),
        "a watch job": ("w.yml", "jobs:\n  watch" + "-1:\n    needs: [plan]\n"),
        "the node job": ("w.yml", "jobs:\n  no" + "de:\n    runs-on: ubuntu-24.04\n  build:\n    needs: no" + "de\n    if: needs.no" + "de.result == 'success' && matrix.no" + "de\n"),
    }
    red = {name: findings({".github/workflows/" + file if file.endswith(".yml") else "scripts/" + file: body}) for name, (file, body) in toy.items()}
    out.append(("no rented node: it is red on the environment, a runner label, the module, the bootstrap script, a secret of the account, the runner-admin token, a watch job and the node job (%s)"
                % ", ".join("%s %d" % (name, len(got)) for name, got in red.items()), all(red.values())))
    prefix = {".github/workflows/w.yml": "on:\n  push:\n    branches: ['" + PROVIDER + "/**', '" + PROVIDER + "/candidate-1']\n"
              "# a candidate is proved on a branch " + PROVIDER + "/<name>\n", "scripts/ci/s.py": "BRANCH = '" + PROVIDER + "/x'\n"}
    out.append(("no rented node: the branch prefix of a candidate (`<provider>/<name>`) is allowed, in a workflow, a comment and a script", findings(prefix) == []))
    # the proof on the real workflow: the environment put back into the build job is red, and so is a label
    release = workflows.get(".github/workflows/release.yml", "")
    build_runs_on = re.search(r"^  build:\n(?:(?!^  \S).*\n)*?    runs-on: .*\n", release, re.M)
    with_environment = release.replace(build_runs_on.group(0), build_runs_on.group(0) + "    environment: " + PROVIDER + "-builder\n", 1) if build_runs_on else ""
    with_label = release.replace(build_runs_on.group(0), re.sub(r"runs-on: .*", "runs-on: " + PROVIDER + "-7-1", build_runs_on.group(0)), 1) if build_runs_on else ""
    now, put_back, put_label = (findings({".github/workflows/release.yml": body}) for body in (release, with_environment, with_label))
    out.append(("no rented node: release.yml with `environment: <provider>-builder` put back into its build job is red, and with a runner label of the provider's in its `runs-on`, "
                "and the release.yml of the tree is neither (%d, %d, %d findings)" % (len(now), len(put_back), len(put_label)),
                build_runs_on is not None and now == [] and len(put_back) == 1 and len(put_label) == 1 and any(PROVIDER + "-builder" in line for line in with_environment.splitlines())
                and any(PROVIDER + "-" in label.lower() for label in runs_on_labels(with_label))))
    return out


# The regression rows of tools/regressions.json name these (pytest from the series' root runs them; test_ci.py runs cases() above):
def _the_case(start: str) -> None:
    found = [(name, ok) for name, ok in cases() if name.startswith(start)]
    assert len(found) == 1 and found[0][1], "the case %r: %r" % (start, found)


def test_the_closed_directories_go_down_no_connection_to_a_rented_node():
    """The closed directories went down on the first ssh connection to the rented node, which accepted any key of the host."""
    _the_case("no rented node: no workflow and no script names")
    _the_case("no rented node: it is red on the environment")
    _the_case("no rented node: release.yml with `environment:")


def test_no_node_job_is_left_to_send_the_closed_directories_before_its_key_is_pinned():
    """The job of the rented node pinned the key of the host only after the bootstrap."""
    _the_case("no rented node: no workflow and no script names")
    _the_case("no rented node: it is red on the environment")
    _the_case("no rented node: release.yml with `environment:")


def test_no_rented_node_is_ordered_so_no_outage_of_its_api_fails_a_leg():
    """Candidate 47849026635: the API of the provider answered 503 at the first look of the turning on, and the turning on gave up."""
    _the_case("no rented node: no workflow and no script names")
    _the_case("no rented node: every `runs-on`")
    _the_case("no rented node: release.yml with `environment:")


def test_no_plan_of_a_rented_node_is_read_so_no_outage_of_its_locations_fails_a_leg():
    """The same outage of the provider, on the read of the locations of the plan of the rented node."""
    _the_case("no rented node: no workflow and no script names")
    _the_case("no rented node: every `runs-on`")
    _the_case("no rented node: release.yml with `environment:")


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
