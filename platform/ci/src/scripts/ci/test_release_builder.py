#!/usr/bin/env python3
"""Who compiles what in release.yml, read from the file itself.

The x86_64 legs compile on a build node and nowhere else: no input chooses, no
expression falls back, no leg names a hosted runner. No linux-arm64 from firefox-56 on
(the owner, 2026-11-04): two legs, always both. Gates and tests stay on GitHub's runners. And the
guards around that: secrets behind an environment, labels of one run and one leg, no
workflow on our branches that a pull request starts reaching them, no cache entry the
node writes and GitHub's runners read.

A fork's pull request runs the workflow files of its own merge commit, so it can name
any runs-on, a label of ours included: nothing here can rule that out. What stops it is
GitHub's approval of outside contributors, then the job hook (node_runner.sh).

The exposure group is static, and says what it cannot prove: a script a step calls may
print its own environment, a tool's debug output or a crash may carry a value, a value
may be encoded on its way out, and an action's code is not read at all.

    python3 scripts/ci/test_release_builder.py
"""
from __future__ import annotations

import ast
import json
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import fetch_closed  # noqa: E402
import gh_expr  # noqa: E402
import legs  # noqa: E402
import latitude_node  # noqa: E402
import test_red_on_old as red_on_old  # noqa: E402

WORKFLOWS = HERE.parent.parent / ".github" / "workflows"
WORKFLOW = WORKFLOWS / "release.yml"
RUNS_ON = ("${{ matrix.runner || (needs.plan.outputs.attempt == github.run_attempt && "
           "format('{0}-{1}', needs.plan.outputs.node_label, matrix.leg)) || '' }}")
ENVIRONMENT = "latitude-builder"
# Everything a job on GitHub's runners may name. What a job with an expression names is
# looked at by hand below: only `build` and the gate's matrix have one.
HOSTED = re.compile(r"^(ubuntu-[\w.-]+|windows-[\w.-]+|macos-[\w.-]+)$")
PR_EVENTS = {"pull_request", "pull_request_target", "pull_request_review", "pull_request_review_comment",
             "issue_comment", "issues", "workflow_run", "merge_group", "discussion", "discussion_comment", "fork", "watch"}
WATCHES = ("watch-1", "watch-2")
INPUT_IN_EXPRESSION = re.compile(r"\$\{\{[^}]*(?:\binputs\.|\bgithub\.head_ref\b|\bgithub\.event\.)[^}]*\}\}")
SENSITIVE = ("LATITUDE_API_KEY", "LATITUDE_PROJECT", "RUNNER_ADMIN_TOKEN", "GH_TOKEN", "GITHUB_TOKEN", "NODE_ACCESS",
             "ACTIONS_RUNNER_INPUT_JITCONFIG", "encoded_jit_config")
PRINTED = re.compile(r"\b(?:echo|printf|print|tee|cat)\b.*\b(?:%s)\b" % "|".join(SENSITIVE))
TRACED = re.compile(r"\bset\s+-\w*x|\bset\s+-o\s+xtrace\b|\b(?:ba)?sh\s+-\w*x\b")
DUMPED = re.compile(r"^\s*(?:env|printenv|export(?:\s+-p)?|declare\s+-p|set)\s*(?:$|[|>])", re.M)
# Names in latitude_node.py that hold the address or a secret: none is an argument of say() or print().
HOLDS_SECRET_OR_ADDRESS = {"address", "host", "port", "key", "config", "api_key", "token", "admin_token", "secret", "private_key"}
# What a job on the node would otherwise install with sudo: the bootstrap's to install.
NODE_JOB_PACKAGES = {"util-linux", "binutils", "cmake", "ninja-build", "bison", "flex", "patchelf"}


def load(text: str) -> dict:
    import yaml
    return yaml.safe_load(text)


def triggers(doc: dict) -> set:
    # YAML reads the key `on` as true.
    on = doc.get(True, doc.get("on"))
    if isinstance(on, str):
        return {on}
    return set(on) if isinstance(on, (list, dict)) else set()


def cache_keys(doc: dict, leg, runner_arch: str, on_node: bool) -> set:
    """Every key and restore prefix this leg can read or write, in release.yml's cache
    steps, with this leg's own values in place of the expressions, each evaluated."""
    found = set()
    context = {"matrix": {"leg": leg.leg}, "runner": {"os": "Linux", "arch": runner_arch,
                                                      "environment": "self-hosted" if on_node else "github-hosted"}}

    def known(m):
        return gh_expr.to_text(gh_expr.evaluate(m.group(1), context)) if re.search(r"\b(matrix|runner)\.", m.group(1)) else m.group(0)
    for step in doc["jobs"]["build"]["steps"]:
        if "actions/cache" not in step.get("uses", ""):
            continue
        cond = str(step.get("if", ""))
        if ("matrix.node" in cond and "!matrix.node" not in cond and not on_node) or ("matrix.leg == 'linux-x86_64'" in cond and leg.leg != "linux-x86_64"):
            continue
        for text in (step["with"].get("key", ""), step["with"].get("restore-keys", "")):
            for line in str(text).splitlines():
                line = gh_expr.EXPRESSION.sub(known, line)
                # Keys a step computes: a case below holds them to these.
                line = line.replace("${{ steps.toolchains-key.outputs.key }}", "toolchains-%s-*" % leg.leg)
                line = line.replace("${{ steps.lavapipe-key.outputs.key }}", "lavapipe-%s-*" % leg.leg)
                found.add(re.sub(r"\$\{\{.*?\}\}", "*", line))
    return found


def series_root():
    """The series repository, whose root holds the workflows GitHub runs: the plan job's
    checkout, this file's own repository, SERIES_REPO, or the `engine` directory beside the tree."""
    tree = HERE.parent.parent
    places = [Path(os.environ["SERIES_REPO"])] if os.environ.get("SERIES_REPO") else []
    places += [tree / ".series"] + list(HERE.parents[4:5]) + [tree.parent / "engine"]
    for root in places:
        if (root / ".github" / "workflows" / "series.yml").is_file():
            return root
    raise RuntimeError("the series repository is not at %s: set SERIES_REPO" % ", ".join(str(p) for p in places))


def tree_workflows() -> dict:
    return {p.name: load(p.read_text(encoding="utf-8")) for p in sorted(WORKFLOWS.glob("*.yml"))}


def live_workflows() -> dict:
    """What GitHub runs once this tree is exported: the names at the series repository's
    root, with this tree's copy of each it has (tools/engine.py check holds the two equal).
    The source tree's other files, as Mozilla's pr-handler.yml, are on no branch of ours."""
    tree = tree_workflows()
    live = {p.name: tree.get(p.name) or load(p.read_text(encoding="utf-8"))
            for p in sorted((series_root() / ".github" / "workflows").glob("*.yml"))}
    # A workflow this tree adds is on the series' branches as soon as it is exported: a call of it from a file already there is a call of a live workflow
    # (py-deps.yml, called by checks.yml, which a pull request starts), whether or not the series repository checked out here has it yet.
    for name, wf in tree.items():
        if name != "pr-handler.yml":
            live.setdefault(name, wf)
    return live


def starts_from_pull_request(wf: dict, workflows: dict, seen: tuple = ()) -> bool:
    """Whether a pull request, a comment or the like can start this workflow. A `workflow_run`
    only counts when a workflow it names can itself be started that way (or is not one of ours):
    it runs when that other run ends, and release.yml has no pull-request event."""
    events = triggers(wf) & PR_EVENTS
    if "workflow_run" in events:
        on = wf.get(True, wf.get("on"))
        named = on["workflow_run"].get("workflows") if isinstance(on, dict) and isinstance(on["workflow_run"], dict) else None
        by_name = {w.get("name"): (n, w) for n, w in workflows.items()}
        if named and all(x in by_name and by_name[x][0] not in seen and not starts_from_pull_request(by_name[x][1], workflows, seen + (by_name[x][0],))
                         for x in named):
            events = events - {"workflow_run"}
    return bool(events)


def jobs_of_pull_requests(workflows: dict) -> list:
    """Each job a pull request or a comment starts that does not name a hosted runner, literally. A job that calls a workflow of this repository
    (`./.github/workflows/<name>.yml`, as series.yml calls checks.yml) starts every job of that workflow: they are held to the same rule; a call of
    any other workflow is a job that does not name a hosted runner."""
    found = []

    def matrix_hosted(wf: dict, job: dict, handed: dict) -> bool:
        """`runs-on: ${{ matrix.runner }}` over `fromJSON(inputs.runners)`: hosted when the list the call hands over (else the input's default) is all hosted labels."""
        matrix = (job.get("strategy") or {}).get("matrix") or {}
        # a matrix written out in the job (`os: [ubuntu-24.04, windows-latest]`, `runs-on: ${{ matrix.os }}`) is hosted when every label it lists is
        literal = re.fullmatch(r"\$\{\{ matrix\.(\w+) \}\}", str(job.get("runs-on", "")))
        if literal and isinstance(matrix.get(literal.group(1)), list):
            return bool(matrix[literal.group(1)]) and all(isinstance(l, str) and HOSTED.match(l) for l in matrix[literal.group(1)])
        if job.get("runs-on") != "${{ matrix.runner }}" or matrix.get("runner") != "${{ fromJSON(inputs.runners) }}":
            return False
        on = wf.get(True, wf.get("on")) or {}
        declared = (((on.get("workflow_call") or {}).get("inputs") or {}).get("runners") or {}).get("default", "")
        try:
            labels = json.loads(handed.get("runners", declared))
        except (TypeError, ValueError):
            return False
        return isinstance(labels, list) and bool(labels) and all(isinstance(l, str) and HOSTED.match(l) for l in labels)

    def jobs_of(name: str, wf: dict, seen: tuple, handed: dict = {}) -> None:
        for job_name, job in wf["jobs"].items():
            runs_on = job.get("runs-on", "")
            called = str(job.get("uses", ""))
            file = called.rsplit("/", 1)[-1]
            if called.startswith("./.github/workflows/") and file in workflows and file not in seen:
                jobs_of(file, workflows[file], seen + (file,), job.get("with") or {})
            elif "uses" in job or not isinstance(runs_on, str) or not (HOSTED.match(runs_on) or matrix_hosted(wf, job, handed)):
                found.append("%s:%s:%s" % (name, job_name, runs_on or job.get("uses")))

    for name, wf in workflows.items():
        if starts_from_pull_request(wf, workflows, (name,)):
            jobs_of(name, wf, (name,))
    return found


def closed_key_problems(workflows: dict) -> list:
    """The closed-source key (fetch_closed.KEY_ENV) is held in ONE place: the `env` of a step that runs fetch_closed.py, in a job of a GitHub-hosted runner, as
    exactly `${{ secrets.<name> }}`, a step that neither traces nor dumps its environment. Anywhere else it is a problem: a job or a workflow `env`, another
    step, a job on any label that is not a literal hosted runner (the build node's label, a matrix, an expression). A call of another workflow may hand it
    over by name (`secrets: {<name>: ${{ secrets.<name> }}}`, never `inherit`), and a called workflow may declare it under on.workflow_call.secrets."""
    name = fetch_closed.KEY_ENV
    mapped = "${{ secrets.%s }}" % name
    found = []
    for wf_name, wf in workflows.items():
        if name in json.dumps(wf.get("env") or {}):
            found.append("%s: in the workflow's env" % wf_name)
        for job_name, job in (wf.get("jobs") or {}).items():
            where = "%s:%s" % (wf_name, job_name)
            rest = {k: v for k, v in job.items() if k not in ("steps", "secrets")}
            if name in json.dumps(rest):
                found.append("%s: outside a step's env (the job's env, with, runs-on, if)" % where)
            if "secrets" in job and name in json.dumps(job["secrets"]) and (
                    "uses" not in job or job["secrets"] != {name: mapped} or "runs-on" in job):
                found.append("%s: handed over other than by name to a called workflow" % where)
            hosted = isinstance(job.get("runs-on"), str) and bool(HOSTED.match(job["runs-on"]))
            for step in job.get("steps") or []:
                if name not in json.dumps(step):
                    continue
                at = "%s:%s" % (where, step.get("name", ""))
                bare = {k: v for k, v in step.items() if k != "env"}
                run = str(step.get("run") or "")
                if name in json.dumps(bare):
                    found.append("%s: named outside its env" % at)
                elif (step.get("env") or {}).get(name) != mapped:
                    found.append("%s: its value is not exactly %s" % (at, mapped))
                if not hosted:
                    found.append("%s: its job does not name a hosted runner literally (%s)" % (at, job.get("runs-on")))
                if "fetch_closed.py" not in run:
                    found.append("%s: not a step that runs fetch_closed.py" % at)
                if TRACED.search(run) or TRACED.search(str(step.get("shell", ""))) or DUMPED.search(run):
                    found.append("%s: traces or dumps its environment" % at)
    return found


def steps_of(workflows: dict):
    for name, wf in workflows.items():
        for job_name, job in (wf.get("jobs") or {}).items():
            for step in job.get("steps") or []:
                yield "%s:%s:%s" % (name, job_name, step.get("name", "")), wf, job, step


def inputs_in_scripts(workflows: dict) -> list:
    """A value someone typed, pasted into a shell script before the shell reads it."""
    return ["%s: %s" % (where, hit) for where, _, _, step in steps_of(workflows)
            for hit in INPUT_IN_EXPRESSION.findall(step.get("run") or "")]


def printed_secrets(workflows: dict) -> list:
    """Steps that hold a secret and, as far as their own text shows, can print it."""
    found = []
    for where, wf, job, step in steps_of(workflows):
        run = step.get("run") or ""
        env = json.dumps([wf.get("env"), job.get("env"), step.get("env")])
        holds = "secrets." in env or "github.token" in env or any(name in env for name in SENSITIVE)
        if re.search(r"\$\{\{[^}]*\bsecrets\.", run):
            found.append("%s: a secret pasted into the script" % where)
        if holds and (TRACED.search(run) or TRACED.search(str(step.get("shell", "")))):
            found.append("%s: tracing, with a secret in the environment" % where)
        if holds and DUMPED.search(run):
            found.append("%s: dumps its environment" % where)
        found += ["%s: %s" % (where, line.strip()) for line in run.splitlines() if PRINTED.search(line)]
    return found


def printed_names(source: str) -> list:
    """say() and print() calls of latitude_node.py given something that holds the address or a secret."""
    found = []
    for call in ast.walk(ast.parse(source)):
        if isinstance(call, ast.Call) and getattr(call.func, "id", "") in ("say", "print"):
            for node in (n for arg in call.args for n in ast.walk(arg)):
                name = getattr(node, "id", None) or getattr(node, "attr", None)
                if isinstance(node, ast.Subscript) and isinstance(node.slice, ast.Constant):
                    name = node.slice.value
                if name in HOLDS_SECRET_OR_ADDRESS:
                    found.append("line %d: %s" % (call.lineno, name))
    return found


def group_no_fallback(doc, jobs, build, steps) -> list:
    out = []
    inputs = doc[True]["workflow_dispatch"]["inputs"]
    out.append(("no fallback: no input chooses who compiles", "builder" not in inputs))
    out.append(("no fallback: the plan has no such output", "builder" not in jobs["plan"]["outputs"]))
    text = WORKFLOW.read_text(encoding="utf-8")
    out.append(("no fallback: nothing in the workflow reads one", "outputs.builder" not in text and "inputs.builder" not in text and "--builder" not in text))
    out.append(("no fallback: an x86_64 leg names no runner at all, so there is nothing for it to fall back to",
                {l.leg: l.runner for l in legs.LEGS} == {"linux-x86_64": "", "win-x86_64": ""}))
    out.append(("no fallback: both legs on the node, no arm64, and the matrix tells the job",
                {l.leg: l.node for l in legs.LEGS} == {"linux-x86_64": True, "win-x86_64": True}
                and all("node" in e for e in json.loads(legs.matrix("1.0"))["include"])))
    out.append(("no fallback: the legs' runs-on has one way to a hosted runner: the matrix's own, which the x86_64 legs do not have, and it ends empty",
                build.get("runs-on") == RUNS_ON))
    expressions = re.findall(r"'([^']*)'", RUNS_ON)
    out.append(("no fallback: runs-on names no runner literally", not any(HOSTED.match(x) for x in expressions)))
    # What runs-on gives for each leg, in this attempt and in a rerun of failed jobs.
    prefix = jobs["plan"]["outputs"]["node_label"].replace("${{ github.run_id }}", "5").replace("${{ github.run_attempt }}", "1")
    results = {}
    for leg in legs.LEGS:
        for attempt in ("1", "2"):
            results[(leg.leg, attempt)] = leg.runner or (attempt == "1" and "%s-%s" % (prefix, leg.leg)) or ""
    out.append(("no fallback: an x86_64 leg gets the label its runner was registered with, or nothing on a rerun, never a hosted runner",
                all(not HOSTED.match(v) for v in results.values())
                and all(results[(leg, "1")] == latitude_node.leg_label("5", "1", leg) for leg in latitude_node.node_legs())
                and results[("win-x86_64", "2")] == "" and results[("linux-x86_64", "2")] == ""))
    out.append(("runs-on: reads no output of a matrix job, which overwrite each other: nothing in the workflow does",
                "needs.node.outputs" not in text and "outputs" not in jobs["node"]
                and jobs["plan"]["outputs"].get("attempt") == "${{ github.run_attempt }}"))
    node = jobs["node"]
    command = " ".join(s.get("run", "") for s in node["steps"])
    out.append(("node: one job for the run's one node, which serves every leg that compiles on a node: no matrix, no leg to choose",
                "strategy" not in node and node["name"] == "node" and "matrix." not in json.dumps(node)
                and "latitude_node.py up" in command and "latitude_node.py prepare" in command and "--leg" not in command
                and not any("LEG" in s.get("env", {}) for s in node["steps"])))
    out.append(("no fallback: a node job that fails fails the run: nothing swallows it, and the build needs it, so the matrix does not run at all",
                "continue-on-error" not in node and "node" in build["needs"] and build["if"] == red_on_old.BUILD_IF))
    out.append(("node: a rerun of failed jobs turns nothing on: it could not run on it",
                node["if"] == red_on_old.NODE_IF and "needs.plan.outputs.attempt == github.run_attempt && needs.plan.outputs.reuse_run_id == ''" in node["if"]))
    # The conditions a step of the node job has: the resolver and the cache's save run when the cache has no closure for this image; and the four
    # steps that serve a RENTED node (the fetch of the closed directories, the closure's restore, resolve and save) are skipped when the node is a
    # container on the owner's machine (vars.NODE_PROVIDER == 'local', latitude_node.py "the local node"). No condition reads a result: no step of
    # the node can be left out because something before it failed.
    rented = "vars.NODE_PROVIDER != 'local'"
    out.append(("no fallback: the node job's steps always run, but the two that make and keep the closure on a cache miss, and the four of a rented "
                "node when the node is local",
                [s["name"] for s in node["steps"] if "if" in s] == ["The closed directories of the series, fetched here for the node",
                                                                    "The node's closure of packages, from the cache",
                                                                    "Resolve the closure against the node's own image", "Keep the closure"]
                and [s["if"] for s in node["steps"] if "if" in s] == [rented, rented, rented + " && steps.closure.outputs.cache-hit != 'true'",
                                                                      rented + " && steps.closure.outputs.cache-hit != 'true'"]))
    source = (HERE / "latitude_node.py").read_text(encoding="utf-8")
    out.append(("no fallback: nor does the re-launch ask for one", "builder" not in source.replace("test_release_builder", "")))
    gate = jobs["gate"]
    out.append(("gates and tests on GitHub: nothing else runs on a label of ours",
                all(j.get("runs-on") in ("ubuntu-24.04", "windows-latest") for n, j in jobs.items() if n != "build" and "runs-on" in j)
                and gate.get("uses") == "./.github/workflows/gate.yml"))
    out.append(("decision: builds stay full LTO and PGO, nothing here turns them off",
                "--disable-lto" not in text and "MOZ_LTO=" not in text and "disable-pgo" not in text))
    return out


def group_cache_sharing(doc, jobs, build, steps) -> list:
    """Finding 4: is anything the node writes read on GitHub's runners? No build leg runs
    there since linux-arm64 left (firefox-56), and no other workflow restores a cache."""
    out = []
    node_keys = set()
    for leg in legs.LEGS:
        node_keys |= cache_keys(doc, leg, "X64", True)
    out.append(("cache: the node legs have their keys", len(node_keys) >= 4))
    out.append(("cache: the keys a step computes start with their kind and their leg",
                'key=toolchains-${{ matrix.leg }}-' in steps.get("Toolchains - their versions", {}).get("run", "")
                and 'key=lavapipe-${{ matrix.leg }}-' in steps.get("WebGPU's Vulkan driver (linux-x86_64) - its inputs", {}).get("run", "")))
    out.append(("cache: no build leg on GitHub's runners, so none reads an entry the node writes: no executable of the node's runs there",
                not [l.leg for l in legs.LEGS if not l.node]))
    all_files = "\n".join(p.read_text(encoding="utf-8") for p in WORKFLOWS.glob("*.yml")
                          if p.name not in ("release.yml", "linux-deps.yml", "py-deps.yml", "checks.yml"))
    out.append(("cache: and no other workflow restores a cache at all, but linux-deps.yml and py-deps.yml (the resolvers, keyed by the image they resolved on: ci-03)", "actions/cache" not in all_files))
    # checks.yml keeps one cache, of the job `churn` (port-07): the Mozilla release tags, one commit deep, in a bare repository of their own, keyed
    # churn-tags-<the commits tools/churn.json records>. Nothing the node writes is read there and nothing it writes reaches the node.
    checks_jobs = load((WORKFLOWS / "checks.yml").read_text(encoding="utf-8"))["jobs"]
    cache_steps = {name: [st for st in j.get("steps", []) if "actions/cache" in str(st.get("uses", ""))] for name, j in checks_jobs.items()}
    key_step = [st for st in checks_jobs["churn"]["steps"] if st.get("id") == "tags"]
    out.append(("cache: checks.yml restores and saves one cache, the tags of the job `churn` (churn-tags-<commits>, a bare repository of their own), and no other job of it has one",
                [n for n, c in cache_steps.items() if c] == ["churn"] and len(cache_steps["churn"]) == 2
                and all("churn-tags.git" in str(st["with"]["path"]) for st in cache_steps["churn"])
                and len(key_step) == 1 and "key=churn-tags-" in key_step[0]["run"]))
    # linux-deps.yml keeps Ubuntu's .deb files of the Linux jobs (republish 45297517213: a mirror at 102 kB/s): written and read by its one job, on GitHub's
    # ubuntu-24.04, under keys of its own (linux-deps-<image>-<list>), so nothing the node writes is read there and nothing it writes reaches the node.
    deps_doc = load((WORKFLOWS / "linux-deps.yml").read_text(encoding="utf-8"))
    deps_jobs = deps_doc["jobs"]
    deps_caches = [st for j in deps_jobs.values() for st in j.get("steps", []) if str(st.get("uses", "")).startswith("actions/cache")]
    deps_spec = " ".join(str(st.get("run", "")) for j in deps_jobs.values() for st in j.get("steps", []))
    out.append(("cache: linux-deps.yml's entries are .deb files, on GitHub's ubuntu-24.04 only, under linux-deps-<ImageOS>-<release of the image>-<sha of the list>",
                list(deps_jobs) == ["debs"] and deps_jobs["debs"]["runs-on"] == "ubuntu-24.04" and len(deps_caches) == 2
                and all(st["with"]["key"] == "${{ steps.spec.outputs.key }}" and st["with"]["path"] == "/tmp/linux-deps" for st in deps_caches)
                and 'RELEASE="${ImageVersion%%.*}"' in deps_spec and 'echo "key=linux-deps-$ImageOS-$RELEASE-$SHA"' in deps_spec))
    lavapipe = steps.get("WebGPU's Vulkan driver (linux-x86_64) - built before", {})
    tool = steps.get("Toolchains - restore", {})
    out.append(("cache: the executables' entries are the node legs' only", "matrix.leg == 'linux-x86_64'" in lavapipe.get("if", "") and tool.get("if") == "matrix.node"))
    restore = steps.get("Compile cache - restore this leg's last one", {})
    save = steps.get("Compile cache - save this leg's", {})
    out.append(("cache: the compile cache on the node, by leg",
                "runner.environment" not in restore.get("if", "")
                and restore.get("with", {}).get("key") == "sccache-${{ matrix.leg }}-${{ github.run_id }}-${{ github.run_attempt }}"
                and restore.get("with", {}).get("restore-keys") == "sccache-${{ matrix.leg }}-"
                and "runner.environment" not in save.get("if", "")
                and save.get("with", {}).get("key") == restore.get("with", {}).get("key")))
    out.append(("cache: a save only if worth the upload, and never of a build that did not start",
                "steps.cache-worth.outputs.save != 'false'" in save.get("if", "") and "steps.build.outcome" in save.get("if", "")
                and "cache_rules.py worth" in steps.get("Compile cache - is this leg's upload worth it", {}).get("run", "")))
    binary = steps.get("Compile cache - the sccache binary, if built before", {})
    out.append(("cache: the node's sccache binary is its own entry: glibc 2.35 cannot run one built on 24.04",
                any(k.startswith("sccache-bin-") and "-node" in k for k in node_keys)))
    text = WORKFLOW.read_text(encoding="utf-8")
    out.append(("cache: the comment on sccache's key says what its source does", "sccache's version\n          # enters their key" not in text.replace("\r\n", "\n")
                and "neither sccache's version nor" in text))
    tool_restore, tool_save = steps.get("Toolchains - restore", {}), steps.get("Toolchains - save", {})
    names = list(steps)
    out.append(("cache: the toolchains have their own entry, by their versions, restored before Rust and the build",
                "~/.mozbuild" in tool_restore.get("with", {}).get("path", "")
                and tool_restore.get("with", {}).get("key") == tool_save.get("with", {}).get("key")
                and "rust$RUST" in steps.get("Toolchains - their versions", {}).get("run", "")
                and names.index("Toolchains - restore") < names.index("Rust, the retail's release for this tree") < names.index("Build")))
    out.append(("cache: a toolchain entry only from toolchains that compiled the whole build", "steps.build.outputs.compiled == 'true'" in tool_save.get("if", "")))
    env = build.get("env", {})
    out.append(("cache key: CARGO_HOME declared by the job, which no runner's image does, the same on every leg", env.get("CARGO_HOME") == "/home/runner/.cargo"))
    out.append(("cache key: the comment no longer says GitHub's images state it", "as\n      # GitHub's images state it" not in text.replace("\r\n", "\n")))
    guard = steps.get("Compile cache - what its key depends on", {})
    out.append(("cache key: the guard in the step summary, after the build",
                "cache_rules.py guard" in guard.get("run", "") and "GITHUB_STEP_SUMMARY" in guard.get("run", "")
                and names.index("Build") < names.index("Compile cache - what its key depends on")))
    misses = steps.get("Compile cache - which objects missed, by name", {})
    events = steps.get("Upload this leg's events", {})
    out.append(("cache key: the node's first runs name their misses, out of the tree, only the names kept",
                "Cache miss in" in misses.get("run", "") and "matrix.node" in misses.get("if", "")
                and "sccache-misses.txt" in events.get("with", {}).get("path", "") and "sccache-debug" not in events.get("with", {}).get("path", "")))
    return out


def secret_jobs_of(jobs: dict) -> list:
    """The jobs that hold a `secrets.` other than the closed-source key's (which has its own rule: closed_key_problems)."""
    mapped = "${{ secrets.%s }}" % fetch_closed.KEY_ENV
    return sorted(n for n, j in jobs.items() if "secrets." in json.dumps(j).replace(mapped, ""))


def group_closed_key(doc, jobs, build, steps) -> list:
    """The closed-source key: only in a fetch step of a GitHub-hosted job, never on a self-hosted label; the build job holds no secret and runs no fetch."""
    out = []
    name = fetch_closed.KEY_ENV
    mapped = "${{ secrets.%s }}" % name
    fetch = {"name": "fetch", "env": {name: mapped}, "run": "python3 .series/platform/ci/src/scripts/ci/fetch_closed.py --series .series"}

    def toy(job: dict, **wf) -> dict:
        return {"toy.yml": dict({"jobs": {"j": job}}, **wf)}

    good = toy({"runs-on": "ubuntu-24.04", "steps": [fetch]})
    out.append(("closed-source key: a fetch step of a hosted job, the key in its env, is allowed", closed_key_problems(good) == []))
    out.append(("closed-source key: RED on a job whose runner is the node's label (a self-hosted one) that names it",
                len(closed_key_problems(toy({"runs-on": "latitude-5-1-linux-x86_64", "steps": [fetch]}))) == 1))
    out.append(("closed-source key: RED on a job whose runner is the build's expression that names it", len(closed_key_problems(toy({"runs-on": RUNS_ON, "steps": [fetch]}))) == 1))
    out.append(("closed-source key: RED on the key in a job's env", len(closed_key_problems(toy({"runs-on": "ubuntu-24.04", "env": {name: mapped}, "steps": [fetch]}))) == 1))
    out.append(("closed-source key: RED on the key in the workflow's env", len(closed_key_problems(toy({"runs-on": "ubuntu-24.04", "steps": []}, env={name: mapped}))) == 1))
    other = {"name": "other", "env": {name: mapped}, "run": "python3 build.py"}
    out.append(("closed-source key: RED on a step that does not run fetch_closed.py", len(closed_key_problems(toy({"runs-on": "ubuntu-24.04", "steps": [other]}))) == 1))
    pasted = {"name": "fetch", "run": "python3 fetch_closed.py %s" % mapped}
    out.append(("closed-source key: RED on the key pasted into a script instead of the env", closed_key_problems(toy({"runs-on": "ubuntu-24.04", "steps": [pasted]})) != []))
    traced = dict(fetch, run="set -x" + chr(10) + fetch["run"])
    out.append(("closed-source key: RED on a fetch step that traces", len(closed_key_problems(toy({"runs-on": "ubuntu-24.04", "steps": [traced]}))) == 1))
    wrong = dict(fetch, env={name: "${{ secrets.OTHER }}"})
    out.append(("closed-source key: RED on a fetch step whose env is not exactly that secret", len(closed_key_problems(toy({"runs-on": "ubuntu-24.04", "steps": [wrong]}))) == 1))
    call = {"uses": "./.github/workflows/checks.yml", "secrets": {name: mapped}}
    out.append(("closed-source key: a call of another workflow hands it by name", closed_key_problems(toy(call)) == []))
    out.append(("closed-source key: RED on a call that hands it with a runner of its own or with another value",
                len(closed_key_problems(toy(dict(call, **{"runs-on": "latitude-1"})))) == 1 and len(closed_key_problems(toy(dict(call, secrets={name: "x", "y": mapped})))) == 1))
    real = tree_workflows()
    out.append(("closed-source key: the real workflows hold it in fetch steps of hosted jobs only%s" % ("" if not closed_key_problems(real) else ": %s" % closed_key_problems(real)),
                closed_key_problems(real) == []))
    out.append(("closed-source key: it is used (release.yml's node job fetches with it)",
                any(name in json.dumps(s) for s in jobs["node"]["steps"]) and "node" not in [j for j in jobs if jobs[j].get("runs-on") != "ubuntu-24.04" and name in json.dumps(jobs[j])]))
    out.append(("closed-source key: the build job (on the node) has no secret and runs no fetch", "secrets." not in json.dumps(build) and "fetch_closed" not in json.dumps(build)
                and name not in json.dumps(build)))
    return out


def group_secrets_and_labels(doc, jobs, build, steps) -> list:
    """Finding 5, 6, 15, and fork pull requests on a public repository."""
    out = []
    secret_jobs = secret_jobs_of(jobs)
    out.append(("secrets: only on the jobs that run on GitHub's runners (%s; the closed-source key has its own rule below)" % ", ".join(secret_jobs),
                secret_jobs == ["node", "stop-node", "watch-1", "watch-2"]
                and all(jobs[n]["runs-on"] == "ubuntu-24.04" for n in secret_jobs)))
    mapped = "${{ secrets.%s }}" % fetch_closed.KEY_ENV
    other = {"plan": {"steps": [{"env": {"A": "${{ secrets.LATITUDE_API_KEY }}"}}]}, "report": {"steps": [{"env": {"A": mapped}}]},
             "checks": {"uses": "./.github/workflows/checks.yml", "secrets": {fetch_closed.KEY_ENV: mapped}}}
    out.append(("secrets: RED on any other secret in a job such as plan, report or checks, and not on the closed-source key alone",
                secret_jobs_of(other) == ["plan"] and secret_jobs_of({"checks": {"secrets": {"OTHER": "${{ secrets.OTHER }}"}}}) == ["checks"]
                and secret_jobs_of({"plan": {"steps": [{"env": {"A": mapped, "B": "${{ secrets.OTHER }}"}}]}}) == ["plan"]))
    out.append(("secrets: each of those jobs declares the environment that limits them to its branches",
                all(jobs[n].get("environment") == ENVIRONMENT for n in secret_jobs)))
    out.append(("secrets: on the steps that use them, not on the job", all("secrets." not in json.dumps(jobs[n].get("env", {})) for n in secret_jobs)))
    sweeper = load((WORKFLOWS / "latitude-sweeper.yml").read_text(encoding="utf-8"))
    out.append(("secrets: the sweeper's job too", sweeper["jobs"]["sweep"].get("environment") == ENVIRONMENT))
    out.append(("secrets: and no job hands them on to another workflow", "secrets: inherit" not in WORKFLOW.read_text(encoding="utf-8")))
    out.append(("token: the workflow's default reads, the build job's reads, no job on the node can do more",
                doc.get("permissions") == {"contents": "read"} and build.get("permissions") == {"contents": "read"}))
    clock = []

    class Hub:
        def __call__(self, method, url, headers, body):
            clock.append(json.loads(body))
            return 201, b'{"encoded_jit_config":"X"}'
    hub = latitude_node.GitHub("o/r", "T", "A", Hub(), lambda s: None)
    sink = sys.stderr
    sys.stderr = open(os.devnull, "w", encoding="utf-8")
    try:
        hub.jit_config("ci5a1-1", latitude_node.leg_label(5, 1, "linux-x86_64"))
    finally:
        sys.stderr.close()
        sys.stderr = sink
    out.append(("runner: its one label is this run's, this attempt's, this leg's, with no self-hosted among them",
                clock and clock[0]["labels"] == ["latitude-5-1-linux-x86_64"]))
    out.append(("runner: a new attempt never matches an old runner, and two legs never share one",
                latitude_node.leg_label(5, 1, "a") != latitude_node.leg_label(5, 2, "a") != latitude_node.leg_label(5, 2, "b")))
    prepare = jobs["node"]["steps"][-1]
    out.append(("up and prepare: their failure fails the step, with nothing behind a pipe to hide it",
                "|" not in prepare.get("run", "") and all("|" not in s.get("run", "") for s in jobs["node"]["steps"])))
    out.append(("up and prepare: their token can read a run's state, which is how it tells a live run's node from a leftover",
                jobs["node"]["permissions"].get("actions") == "read"))
    out.append(("no key travels: no job hands a node's access to another, no artifact of it, and the watch has nothing to open",
                "node-access" not in WORKFLOW.read_text(encoding="utf-8") and not any("artifact" in s.get("uses", "") for n in ("node",) + WATCHES for s in jobs[n]["steps"])))
    return out


def group_pull_requests(doc, jobs, build, steps) -> list:
    """What the branches' own workflows do on a pull request. Not what a fork can write in
    its copy of them: see the top of this file."""
    out = []
    live = live_workflows()
    out.append(("pull requests: the workflows read are those on the branches: series.yml, the only one with pull_request, and not the source tree's pr-handler.yml",
                "series.yml" in live and "pull_request" in triggers(live["series.yml"]) and "pr-handler.yml" not in live
                and [n for n, wf in live.items() if starts_from_pull_request(wf, live, (n,))] == ["series.yml"]))
    reachable = jobs_of_pull_requests(live)
    out.append(("pull requests: every job those start names a hosted runner, literally (%s)" % reachable, not reachable))
    out.append(("pull requests: the check sees a job on a label of ours",
                jobs_of_pull_requests({"x.yml": {"on": ["pull_request"], "jobs": {"j": {"runs-on": "latitude-5-1-a"}}}}) == ["x.yml:j:latitude-5-1-a"]))
    out.append(("pull requests: the check follows a call of a workflow of this repository into its jobs, and sees a label of ours there, or a call of another repository's",
                jobs_of_pull_requests({"x.yml": {"on": ["pull_request"], "jobs": {"c": {"uses": "./.github/workflows/y.yml"}}},
                                       "y.yml": {"on": {"workflow_call": None}, "jobs": {"j": {"runs-on": "latitude-5-1-a"}}}}) == ["y.yml:j:latitude-5-1-a"]
                and jobs_of_pull_requests({"x.yml": {"on": ["pull_request"], "jobs": {"c": {"uses": "./.github/workflows/y.yml"}}},
                                           "y.yml": {"on": {"workflow_call": None}, "jobs": {"j": {"runs-on": "ubuntu-24.04"}}}}) == []
                and jobs_of_pull_requests({"x.yml": {"on": ["pull_request"], "jobs": {"c": {"uses": "o/r/.github/workflows/y.yml@main"}}}}) == ["x.yml:c:o/r/.github/workflows/y.yml@main"]))
    out.append(("pull requests: the jobs of checks.yml, called by series.yml, are held to it, and so is release.yml's call of it (a candidate: no pull request starts release.yml)",
                "checks.yml" in live and live["series.yml"]["jobs"]["checks"]["uses"] == "./.github/workflows/checks.yml"
                and set(live["checks.yml"]["jobs"]) == {"py-deps-tools", "core-ref", "py-deps-core", "rules", "regressions-prove-linux", "regressions-prove-windows", "churn", "range-diff", "rebuilds", "noreply-identity", "tree"}
                and all(HOSTED.match(j["runs-on"]) or (j["runs-on"] == "${{ matrix.os }}" and all(HOSTED.match(l) for l in j["strategy"]["matrix"]["os"]))
                        for j in live["checks.yml"]["jobs"].values() if "uses" not in j)
                and all(j["uses"] == "./.github/workflows/py-deps.yml" and all(HOSTED.match(r) for r in json.loads(j["with"].get("runners", '["ubuntu-24.04"]'))) for j in live["checks.yml"]["jobs"].values() if "uses" in j)
                and triggers(live["checks.yml"]) == {"workflow_call"}))
    # py-deps.yml's jobs run on `matrix.runner` over its `runners` input: hosted only while the list is (the default, or what the call hands over).
    fanned = lambda default, handed: {"x.yml": {"on": ["pull_request"], "jobs": {"c": {"uses": "./.github/workflows/y.yml", "with": handed}}},
                                      "y.yml": {"on": {"workflow_call": {"inputs": {"runners": {"default": default}}}},
                                                "jobs": {"j": {"runs-on": "${{ matrix.runner }}", "strategy": {"matrix": {"runner": "${{ fromJSON(inputs.runners) }}"}}}}}}
    written = lambda labels: {"x.yml": {"on": ["pull_request"], "jobs": {"c": {"uses": "./.github/workflows/y.yml"}}},
                              "y.yml": {"on": {"workflow_call": None},
                                        "jobs": {"j": {"runs-on": "${{ matrix.os }}", "strategy": {"matrix": {"os": json.loads(labels) if labels.startswith("[") else labels}}}}}}
    out.append(("pull requests: a matrix of runners from an input is hosted when the list is: the default's, or the one the call hands over, or a list written in the job (a label of ours, or a matrix of another shape, is not)",
                jobs_of_pull_requests(fanned('["ubuntu-24.04", "windows-latest"]', {})) == []
                and jobs_of_pull_requests(fanned('["ubuntu-24.04"]', {"runners": '["windows-2022"]'})) == []
                and jobs_of_pull_requests(fanned('["ubuntu-24.04"]', {"runners": '["latitude-5-1-a"]'})) == ["y.yml:j:${{ matrix.runner }}"]
                and jobs_of_pull_requests(fanned('["latitude-5-1-a"]', {})) == ["y.yml:j:${{ matrix.runner }}"]
                and jobs_of_pull_requests(fanned("", {})) == ["y.yml:j:${{ matrix.runner }}"]
                and jobs_of_pull_requests(written('["ubuntu-24.04", "windows-latest"]')) == []
                and jobs_of_pull_requests(written('["ubuntu-24.04", "latitude-5-1-a"]')) == ["y.yml:j:${{ matrix.os }}"]
                and jobs_of_pull_requests(written('"${{ fromJSON(inputs.runners) }}"')) == ["y.yml:j:${{ matrix.os }}"]))
    out.append(("pull requests: release.yml starts by hand, on a push to main or by schedule (a candidate that keeps the cache warm); the sweeper and the workflows they call by hand or by schedule only",
                triggers(doc) == {"workflow_dispatch", "push", "schedule"} and doc[True]["push"] == {"branches": ["main"], "paths-ignore": ["**.md"]}
                and triggers(live["latitude-sweeper.yml"]) == {"schedule", "workflow_dispatch", "workflow_run"}
                and live["latitude-sweeper.yml"][True]["workflow_run"] == {"workflows": [doc["name"]], "types": ["completed"]}
                and triggers(live["gate.yml"]) <= {"workflow_call", "workflow_dispatch"} and triggers(live["publish.yml"]) == {"workflow_call"}))
    # A workflow_run is only as safe as the run it follows: the sweeper after release.yml passes, one after a pull request's workflow (or an unknown one) does not.
    after = lambda *names: {"on": {"workflow_run": {"workflows": list(names), "types": ["completed"]}}, "jobs": {}}
    probe = {"r.yml": {"name": "r", "on": ["push"], "jobs": {}}, "p.yml": {"name": "p", "on": ["pull_request"], "jobs": {}}}
    out.append(("pull requests: a workflow_run of a workflow no pull request starts is not a way in; of one a pull request starts, or of an unknown one, it is",
                not starts_from_pull_request(after("r"), probe) and starts_from_pull_request(after("p"), probe)
                and starts_from_pull_request(after("nobody"), probe) and starts_from_pull_request(after("r", "p"), probe)))
    with_label = []
    for name, wf in live.items():
        for job_name, job in wf["jobs"].items():
            runs_on = json.dumps(job.get("runs-on", ""))
            if "self-hosted" in runs_on or "latitude-" in runs_on:
                with_label.append("%s:%s" % (name, job_name))
    out.append(("pull requests: no workflow on the branches names self-hosted or one of our labels (%s)" % with_label, not with_label))
    return out


def group_exposure(doc, jobs, build, steps) -> list:
    out = []
    everywhere = dict(tree_workflows(), **live_workflows())
    pasted = inputs_in_scripts(everywhere)
    out.append(("shell: no input, head ref or event field is pasted into a script, in any workflow (%s)" % pasted, not pasted))
    out.append(("shell: the check sees one", len(inputs_in_scripts({"x.yml": {"jobs": {"j": {"steps": [
        {"run": 'echo "${{ inputs.a }}"'}, {"run": 'echo "${{ github.event.inputs.a || 1 }}"'}, {"run": 'echo "${{ github.head_ref }}"'},
        {"run": 'echo "${{ github.event_name }}"'}, {"env": {"A": "${{ inputs.a }}"}, "run": 'echo "$A"'}]}}}})) == 3))
    printed = printed_secrets(everywhere)
    out.append(("logs: no step that holds a secret prints it, traces itself or dumps its environment, as far as its own text shows (%s)" % printed, not printed))
    secret = {"LATITUDE_API_KEY": "${{ secrets.LATITUDE_API_KEY }}"}
    bad = [{"env": secret, "run": 'echo "$LATITUDE_API_KEY"'}, {"env": secret, "run": "set -ex\npython3 a.py"}, {"env": secret, "run": "env | sort"},
           {"run": 'curl -H "x: ${{ secrets.LATITUDE_API_KEY }}" u'}, {"env": secret, "shell": "bash -x {0}", "run": "python3 a.py"}]
    out.append(("logs: the check sees each kind of it, and not a step that only uses one",
                all(printed_secrets({"x.yml": {"jobs": {"j": {"steps": [step]}}}}) for step in bad)
                and not printed_secrets({"x.yml": {"jobs": {"j": {"steps": [{"env": secret, "run": "python3 a.py --run 5 | tee -a out"}]}}}})))
    source = (HERE / "latitude_node.py").read_text(encoding="utf-8")
    named = printed_names(source)
    out.append(("logs: latitude_node.py gives say() and print() neither the address nor a secret (%s)" % named, not named))
    out.append(("logs: the check sees that", sorted(printed_names("say('at %s:%d' % (address[0], port))\nprint(access['key'])\nsay('fine %s' % exc)")) ==
                ["line 1: address", "line 1: port", "line 2: key"]))
    runners = (HERE / "node_runner.sh").read_text(encoding="utf-8")
    bootstrap = (HERE / "node_bootstrap.sh").read_text(encoding="utf-8")
    uses = [line.strip() for line in runners.splitlines() if "$config" in line and not line.lstrip().startswith("#")]
    out.append(("logs: on the node nothing traces, and the configuration only goes down the runner's pipe (%s)" % uses,
                not TRACED.search(runners) and not TRACED.search(bootstrap)
                and uses == ['[ -n "$config" ] || { echo "node_runner: ERROR: no runner configuration on stdin" >&2; exit 1; }', "printf '%s\\n' \"$config\" |"]))
    out.append(("logs: the node job has no output at all, so no deployment id reaches one", "outputs" not in jobs["node"]))
    gated = "runner.environment == 'github-hosted'"
    sudo = [s.get("name") for s in build["steps"] if gated not in str(s.get("if", "")) and re.search(r"\bsudo\b", s.get("run") or "")]
    out.append(("node: no step that can run on it uses sudo, which it does not have (%s)" % sudo, not sudo))
    scripts = [p for p in list(HERE.glob("*.py")) + list(HERE.glob("*.sh")) + list(HERE.parent.glob("*.py"))
               if not p.name.startswith("test_") and p.name not in ("node_bootstrap.sh", "latitude_node.py")]
    calling = [p.name for p in scripts if re.search(r"\bsudo\b", p.read_text(encoding="utf-8"))]
    out.append(("node: nor does a script its steps call (%s)" % calling, not calling))
    block = bootstrap.split("PACKAGES=(", 1)[1].split("\n)", 1)[0]
    packages = {word for line in block.splitlines() for word in line.split("#", 1)[0].split()}
    wanted = NODE_JOB_PACKAGES | {p for leg in legs.LEGS if leg.node for p in leg.extra_pkgs.split()}
    out.append(("node: what those steps installed with it, the bootstrap installs (missing: %s)" % sorted(wanted - packages), wanted <= packages))
    return out


def group_watch_and_stop(doc, jobs, build, steps) -> list:
    out = []
    missing = [n for n in WATCHES if n not in jobs]
    out.append(("watch: two jobs in a row, no third", not missing and "watch-3" not in jobs))
    if missing:
        return out
    out.append(("watch: the same steps in each", jobs["watch-1"]["steps"] == jobs["watch-2"]["steps"]))
    per_job = latitude_node.STAGE_LIMIT_S // 60
    timeouts = [jobs[n]["timeout-minutes"] for n in WATCHES]
    build_limit = build["timeout-minutes"]
    out.append(("watch (finding 11): each stops by itself inside its job's limit and GitHub's 360 minutes",
                all(per_job < limit <= 355 for limit in timeouts)))
    stuck = latitude_node.STUCK_S // 60
    out.append(("watch (finding 11): together they outlast a leg at its limit that started as late as its runner may, and one alone would not",
                2 * per_job >= build_limit + stuck + 30 and per_job < build_limit))
    out.append(("watch: a leg's limit and a node job fit the age at which the sweeper deletes a node",
                build_limit + jobs["node"]["timeout-minutes"] + stuck <= latitude_node.GUARD_HOURS * 60))
    out.append(("watch: each survives a cancel and a crash of the one before; none follows a verdict",
                all(jobs[n]["if"].startswith("always()") and "needs.node.result == 'success'" in jobs[n]["if"] for n in WATCHES)
                and "needs.watch-1.outputs.verdict" in jobs["watch-2"]["if"]))
    out.append(("watch: it needs the node job only, so it does not wait for the gates", jobs["watch-1"]["needs"] == ["plan", "node"]))
    step = next(s for s in jobs["watch-1"]["steps"] if s.get("id") == "watch")
    out.append(("watch: its verdict survives its failure, and a crash is not swallowed", step.get("shell") == "bash" and 'tee -a "$GITHUB_OUTPUT"' in step["run"]))
    env = step["env"]
    out.append(("lost node: the watch carries its tokens and the provider of the node, and nothing else (no input by value for a re-launch: nothing "
                "re-launches a run), and no --ref",
                set(env) == {"LATITUDE_API_KEY", "LATITUDE_PROJECT", "NODE_PROVIDER", "RUNNER_ADMIN_TOKEN", "GH_TOKEN"}
                and env["NODE_PROVIDER"] == "${{ vars.NODE_PROVIDER }}" and "--ref" not in step["run"]))
    out.append(("refs: the gate reads the plan's core and the wrapper commit", jobs["gate"]["with"]["core_ref"] == "${{ needs.plan.outputs.core_ref }}"
                and jobs["gate"]["with"]["wrapper_ref"] == "${{ needs.plan.outputs.wrapper_commit }}"))
    # The wrapper the gate checks out is the commit the plan resolved and recorded, never the ref the plan was given (a branch moves).
    commit = "${{ needs.plan.outputs.wrapper_commit }}"
    callers = {name: job for name, job in jobs.items() if str(job.get("uses", "")).endswith(("gate.yml", "publish.yml"))}
    out.append(("wrapper commit: the plan outputs it, and every job that calls the gate or the publish hands it over as the wrapper_ref the wrapper is checked out at (%s)" % sorted(callers),
                "wrapper_commit" in jobs["plan"]["outputs"] and set(callers) == {"gate", "gate-reuse", "publish"}
                and all(job["with"]["wrapper_ref"] == commit for job in callers.values())
                and not any("outputs.wrapper_ref" in str(job.get("with")) for job in callers.values())))
    gate = tree_workflows()["gate.yml"]
    checkouts = [(name, step) for name, job in gate["jobs"].items() for step in job.get("steps", [])
                 if str(step.get("uses", "")).startswith("actions/checkout@") and (step.get("with") or {}).get("repository") == "oss-invisible/playwright"]
    refs = sorted({str(step["with"].get("ref")) for _, step in checkouts})
    out.append(("wrapper commit: every checkout of the wrapper in gate.yml is at inputs.wrapper_ref (the commit release.yml hands over), or main when it is the judge (%s)" % refs,
                len(checkouts) >= 5 and set(refs) == {"${{ inputs.wrapper_ref }}", "main"}
                and all("main" not in str(step.get("name", "")) or step["with"]["ref"] == "main" for _, step in checkouts)
                and all(step["with"]["ref"] == "${{ inputs.wrapper_ref }}" for _, step in checkouts if "main" not in str(step.get("name", "")))))
    plan_step = next(s_ for s_ in jobs["plan"]["steps"] if s_.get("id") == "plan")
    keep = [s_ for s_ in jobs["plan"]["steps"] if str(s_.get("uses", "")).startswith("actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02")]
    out.append(("release-plan: the plan step writes release-plan.json (the plan's outputs, with kind, core_ref and wrapper_commit, plus series_commit and run_id), from the run and the commit",
                '--series-commit "$(git -C .series rev-parse HEAD)"' in plan_step["run"] and '--run-id "$RUN_ID"' in plan_step["run"] and "--plan-json release-plan.json" in plan_step["run"]
                and plan_step["env"].get("RUN_ID") == "${{ github.run_id }}"))
    out.append(("release-plan: it is kept as the artifact `release-plan` by the pinned upload-artifact, in the plan job (no job of its own), after the plan and a missing file is red",
                len(keep) == 1 and keep[0]["with"]["name"] == "release-plan" and keep[0]["with"]["path"] == "release-plan.json"
                and keep[0]["with"].get("if-no-files-found") == "error" and "if" not in keep[0]
                and jobs["plan"]["steps"].index(keep[0]) > jobs["plan"]["steps"].index(plan_step)
                and sum(1 for job in jobs.values() for x in job.get("steps", []) if (x.get("with") or {}).get("name") == "release-plan") == 1))
    backend = re.compile("SCC" + "ACHE_GHA" + r"\w*")           # written in pieces: this file is scanned too
    sources = [p for p in list(WORKFLOWS.glob("*.yml")) + list((HERE.parent).rglob("*.py")) + list(HERE.parent.rglob("*.sh")) + list(HERE.rglob("*.sh")) + list(HERE.rglob("*.json"))]
    found = sorted({"%s: %s" % (p.name, m.group(0)) for p in sources for m in backend.finditer(p.read_text(encoding="utf-8", errors="replace"))})
    out.append(("compile cache: no workflow and no script sets or names sccache's gha backend (its variables, named with the prefix of the backend), which loses entries beyond GitHub's rate: the cache is a disk "
                "folder that actions/cache saves (%s)" % found, not found
                and backend.search("export SCC" + "ACHE_GHA_ENABLED=true") is not None and backend.search("SCC" + "ACHE_GHA_VERSION: x") is not None
                and backend.search("SCC" + "ACHE_DIR: x") is None))
    values = doc[True]["workflow_dispatch"]["inputs"]["compile_cache"]
    out.append(("compile cache: the input is `disk` or `off`, described as sccache over a disk folder saved by actions/cache, and nothing in the workflow asks for `gha`",
                values["options"] == ["disk", "off"] and values["default"] == "disk" and "disk folder" in values["description"] and "actions/cache" in values["description"]
                and not re.search(r"compile_cache\s*(==|=)\s*'?gha|\"gha\"|'gha'", WORKFLOW.read_text(encoding="utf-8"))))
    out.append(("no workflow re-launches a run: no relaunch_of input, no run name for one, no dispatch of a workflow, no `gh workflow run` or `gh run rerun` outside the refusal of a rerun",
                "relaunch_of" not in doc[True]["workflow_dispatch"]["inputs"] and "relaunch" not in doc.get("run-name", "")
                and not any(re.search(r"relaunch|/dispatches|gh workflow run", text) for name, text in
                            ((p.name, p.read_text(encoding="utf-8")) for p in WORKFLOWS.glob("*.yml") if p.name != "gate-only.yml"))
                and not [p.name for p in HERE.glob("*.py") if not p.name.startswith("test_") and re.search(r"relaunch|/dispatches|dispatch_release", p.read_text(encoding="utf-8"))]
                and "gh run rerun" not in "".join(str(s.get("run", "")) for name, job in jobs.items() if name != "rerun-refused" for s in job.get("steps", []))))
    lost_found = jobs["watch-1"]["steps"][-1]["run"]
    out.append(("lost node: the watch fails the job on a lost machine (the run is red) and its verdict list has no `lost` left: done and failed end the watch",
                "tee -a \"$GITHUB_OUTPUT\"" in lost_found and "'[\"done\",\"failed\"]'" in jobs["watch-2"]["if"] and "lost" not in jobs["watch-2"]["if"]))
    stop = jobs["stop-node"]
    delete = next(s for s in stop["steps"] if " off " in s.get("run", ""))
    out.append(("stop: follows a cancel and every watch, and does not wait for the gates",
                stop["if"].startswith("always()") and stop["needs"] == ["plan", "node"] + list(WATCHES) and delete["if"] == "always()"))
    out.append(("stop (finding 1): a watch that crashed is no reason to delete: with the node job done, only if the legs have finished",
                delete["env"]["ONLY_IF"] == "${{ needs.node.result == 'success' && '--if-legs-done' || '' }}" and "$ONLY_IF" in delete["run"]))
    out.append(("stop: its step outlasts the API's silence and one last slow call, and fits in its job, so the script speaks and not a timeout",
                delete["timeout-minutes"] * 60 >= latitude_node.OFF_ANSWER_LIMIT_S + 4 * 60 + 30
                and delete["timeout-minutes"] < stop["timeout-minutes"]))
    out.append(("stop: a stop-node gone red holds nothing up: neither the gate nor the publish needs it",
                "stop-node" not in jobs["gate"]["needs"] and "stop-node" not in jobs["publish"]["needs"]))
    core_ref = doc[True]["workflow_dispatch"]["inputs"]["core_ref"]
    text = WORKFLOW.read_text(encoding="utf-8")
    out.append(("core_ref: no branch by default: the plan reads the input once and answers main for empty; every other place reads the plan",
                core_ref["default"] == "" and "firefox-157" not in core_ref["description"]
                and text.count("inputs.core_ref") == 1 and "github.event.inputs" not in text
                and text.count("needs.plan.outputs.core_ref") >= 4))
    guide = HERE.parent.parent / "STEALTH_CLAUDE.md"
    if guide.exists():
        guide_text = guide.read_text(encoding="utf-8")
        out.append(("guide: says what the plan and publish.yml do: releases use the cache, core_ref has no branch of its own",
                    "always cold" not in guide_text and "refuses it" not in guide_text and "engine/firefox-157" not in guide_text))
    trim = jobs.get("cache-trim", {})
    out.append(("cache-trim: on GitHub's runners with actions: write; the build job never has it",
                trim.get("runs-on") == "ubuntu-24.04" and trim.get("permissions", {}).get("actions") == "write"
                and "actions" not in build.get("permissions", {})))
    return out


def group_node_steps(doc, jobs, build, steps) -> list:
    out = []
    hosted_only = [n for n, st in steps.items() if "runner.environment == 'github-hosted'" in str(st.get("if", ""))]
    hosted_work = [n for n, st in steps.items() if re.search(r"\b(swapon|mkswap|zramctl|apt-get|rm -rf /usr/share)", str(st.get("run", "")))]
    out.append(("node: no step of the build job runs only on a GitHub runner (the legs never run there: scripts/ci/legs.py), and none cleans a disk, makes a swap or reads an apt mirror "
                "(%s)" % (hosted_only + hosted_work),
                not hosted_only and not hosted_work and all(leg.node and not leg.runner for leg in legs.LEGS)))
    parallel = steps.get("The node - compile jobs from its limits", {})
    out.append(("node: its parallelism only on it, and an empty answer stops the step (finding 16)",
                parallel.get("if") == "runner.environment != 'github-hosted'"
                and 'PARALLEL="$(python3 scripts/ci node-parallel)"' in parallel.get("run", "") and '[ "$PARALLEL" -ge 1 ]' in parallel.get("run", "")))
    done = subprocess.run([sys.executable, "-B", str(HERE), "mozconfig", "--help"], env=dict(os.environ, CI_PARALLEL=""), capture_output=True, text=True)
    out.append(("node: an empty CI_PARALLEL does not crash the tool (finding 16)", done.returncode == 0))
    out.append(("node: the build job's token reads, no more", build.get("permissions") == {"contents": "read"}))
    gtests = steps.get("The node - its gtest binaries, for a job on GitHub's runners", {})
    out.append(("node: it only compiles its gtests, and a job on GitHub's runners runs Linux's",
                "recurse_gtest" in gtests.get("run", "") and "mach gtest" not in gtests.get("run", "")
                and jobs.get("gtest-linux", {}).get("runs-on") == "ubuntu-24.04"
                and any(s.get("with", {}).get("name") == "gtest-bin-linux-x86_64" for s in jobs.get("gtest-linux", {}).get("steps", []))))
    sweeper = load((WORKFLOWS / "latitude-sweeper.yml").read_text(encoding="utf-8"))
    out.append(("sweeper: scheduled, and only the sweep", "schedule" in sweeper[True]
                and "latitude_node.py sweep" in sweeper["jobs"]["sweep"]["steps"][-1]["run"]))
    publish = (WORKFLOWS / "publish.yml").read_text(encoding="utf-8")
    out.append(("publish: no refusal of a cached build, and nothing reads a builder record",
                "compile-cache" not in publish and "builder.txt" not in publish))
    report = steps.get("CPU use, by phase", {})
    build_step = steps.get("Build", {})
    events = steps.get("Upload this leg's events", {})
    names = list(steps)
    out.append(("CPU: the node's build watches its CPU, and its table can never fail the build",
                "memory_watch.py" in build_step.get("run", "") and "cpu-report" in report.get("run", "")
                and report.get("continue-on-error") is True and report.get("if") == "always() && matrix.node"
                and names.index("Package + validate") < names.index("CPU use, by phase") < names.index("Upload this leg's events")
                and "cpuwatch.jsonl" in events.get("with", {}).get("path", "")))
    tests = (HERE.parent / "ci" / "__main__.py").read_text(encoding="utf-8")
    import mozconfig
    out.append(("CPU: the node's measured limits give it all its 48 threads, and the report exists", mozconfig.node_parallel(48, 67177832448) == 48 and "cpu-report" in tests))
    out += group_node_python(doc, jobs, build, steps)
    out += group_pgo_profile(build)
    return out


def group_pgo_profile(build) -> list:
    """The PGO profile is an input of every leg (the toolchain layer of the mozconfig has Mozilla's profile for a candidate and for a release alike), and the watch that
    verifies nothing moved it is never skipped for want of the file: a missing profile is red (ci-71 item 3)."""
    out = []
    watchers = [(st.get("name"), st["run"]) for st in build["steps"] if "input-watch" in str(st.get("run", ""))]
    guard = '[ -f "$PROFILE" ] || { echo "::error::the PGO profile $PROFILE is not there'
    out.append(("pgo profile: the three places that watch or verify it (the Build step, its non-node verify, `Build - the link`) fail a leg with no profile, before any watch",
                len(watchers) == 2 and all(run.count(guard) >= 1 for _, run in watchers) and sum(run.count(guard) for _, run in watchers) == 3
                and all(run.index(guard) < run.index("input-watch") for _, run in watchers)
                and not any(re.search(r'if \[ -f "\$PROFILE" \]; then', run) for _, run in watchers)))
    out.append(("pgo profile: no leg and no kind builds without one, and the step says so (the toolchain layer, a candidate and a release alike)",
                "EVERY leg of this job compiles with Mozilla's PGO profile" in watchers[0][1] and "scripts/ci/mozconfig.py" in watchers[0][1]))
    if sys.platform.startswith("linux"):
        import tempfile
        run = watchers[0][1]
        start = run.index('PROFILE="$HOME/pgo/merged.profdata"')
        snippet = run[start:run.index("input-watch", start)].rsplit("\n", 1)[0]       # the assignment and the guard, up to the call of the watch
        with tempfile.TemporaryDirectory() as tmp:
            absent = subprocess.run(["bash", "-c", snippet + "\necho went-on"], env=dict(os.environ, HOME=tmp), capture_output=True, text=True)
            (Path(tmp) / "pgo").mkdir()
            (Path(tmp) / "pgo" / "merged.profdata").write_bytes(b"p")
            present = subprocess.run(["bash", "-c", snippet + "\necho went-on"], env=dict(os.environ, HOME=tmp), capture_output=True, text=True)
        out.append(("pgo profile: the guard as bash runs it: no profile is exit 1 with an error and nothing after it; a profile goes on",
                    absent.returncode == 1 and "::error::the PGO profile" in absent.stdout and "went-on" not in absent.stdout
                    and present.returncode == 0 and "went-on" in present.stdout))
    return out


def group_node_python(doc, jobs, build, steps) -> list:
    """ci-03 on the node: its CPython is the tarball its bootstrap pins by sha256, found in the tool cache and never downloaded; its Python packages come from the
    wheelhouses of py-deps jobs, offline; pip reads no index for the rest of the job."""
    out = []
    bootstrap = (HERE / "node_bootstrap.sh").read_text(encoding="utf-8").replace("\r\n", "\n")
    pinned = re.findall(r'^  "(\d+\.\d+\.\d+) (\d+) ([0-9a-f]{64})"$', re.search(r"^CPYTHON=\((.*?)^\)", bootstrap, re.M | re.S).group(1), re.M)
    versions = [v for v, _, _ in pinned]
    ordered = build["steps"]
    setups = [i for i, st in enumerate(ordered) if str(st.get("uses", "")).startswith("actions/setup-python@")]
    asked = [ordered[i]["with"].get("python-version") for i in setups]
    guards = [ordered[i - 1] for i in setups if i > 0]
    out.append(("node python: the bootstrap pins CPython 3.11 and 3.12 by version, release and sha256 of the tarball actions/python-versions publishes",
                versions == ["3.11.18", "3.12.16"] and [(r, h) for _, r, h in pinned] == [
                    ("40260280589", "099ef30fc27f0d7067a67be5a5fb7fd66154cfa1e4186c88f71c3a3070c81abc"),
                    ("40260402378", "dec61ed20cd3e71143f1642ef9966945dea8ae4f3e96b306205a710da4f2191a")]))
    out.append(("node python: every setup-python step of the build job asks for one of those exact versions, never a minor to resolve to the latest, with check-latest off, "
                "and both are asked for",
                len(setups) == 2 and sorted(asked) == sorted(versions)
                and all(ordered[i]["with"].get("check-latest") is False for i in setups)))
    out.append(("node python: before each setup-python a step stops the job, by name, when the tool cache lacks that version (setup-python has no switch against a download, "
                "and one would fetch the manifest and a tarball, and `pip install pip` after it)",
                len(guards) == 2 and all(
                    "x64.complete" in g.get("run", "") and "exit 1" in g.get("run", "") and "/Python/%s" % v in g.get("run", "") and "RUNNER_TOOL_CACHE:?" in g.get("run", "")
                    and "never downloaded" in g.get("name", "") for g, v in zip(guards, asked))))
    out.append(("node python: the bootstrap puts each tarball where setup-python looks (Python/<version>/x64 and x64.complete beside it), after fetching it by its pin, "
                "and its own pip upgrade is not run",
                'root="/opt/hostedtoolcache/Python/$1"' in bootstrap and 'as_runner touch "$root/x64.complete"' in bootstrap
                and 'tar -xzf /tmp/cpython.tar.gz -C "$root/x64"' in bootstrap and not any(re.search(r"\bpip3?\b", l) for l in bootstrap.splitlines() if not l.lstrip().startswith("#"))
                and bootstrap.index("install_cpython() {") < bootstrap.index("install_cpython $entry") < bootstrap.index('echo "== actions-runner')))
    deps = {"py-deps-build-core": ("scripts/ci/locks/core-checks.txt", "build-core"), "py-deps-build-mach": ("scripts/ci/locks/mach.txt", "build-mach"),
            "py-deps-build-lavapipe": ("scripts/ci/locks/lavapipe.txt", "build-lavapipe")}
    condition = jobs["node"]["if"]
    out.append(("node python: the packages come from three py-deps.yml calls (core, mach, lavapipe: Ubuntu 24.04, Python 3.11), skipped as the node is, and the build job needs all three",
                all(name in jobs and jobs[name].get("uses") == "./.github/workflows/py-deps.yml" and jobs[name].get("if") == condition
                    and jobs[name]["with"]["lock"] == lock and jobs[name]["with"]["name"] == artifact and jobs[name]["with"]["python"] == "3.11"
                    and "runners" not in jobs[name]["with"] and jobs[name]["needs"] == ["plan", "checks", "still-head"]
                    for name, (lock, artifact) in deps.items())
                and jobs["py-deps-build-core"]["with"]["core_ref"] == "${{ needs.plan.outputs.core_ref }}"
                and all("core_ref" not in jobs[n]["with"] for n in ("py-deps-build-mach", "py-deps-build-lavapipe"))
                and all(n in build["needs"] for n in deps)))
    houses = {st.get("with", {}).get("name"): st for st in ordered if str(st.get("uses", "")).startswith("actions/download-artifact@")}
    out.append(("node python: each wheelhouse is downloaded into its own folder of the runner's temp before it is used",
                all(houses.get("py-deps-%s-linux" % h, {}).get("with", {}).get("path") == "${{ runner.temp }}/py-deps-%s" % short
                    for h, short in (("build-core", "core"), ("build-mach", "mach"), ("build-lavapipe", "lavapipe")))))
    names = [st.get("name", "") for st in ordered]
    offline = steps.get("Python packages - the wheelhouses install on this Python, and pip reads no index from here on", {})
    first_mach = min(i for i, st in enumerate(ordered) if re.search(r"\./mach\b|scripts/ci objects|scripts/ci phase|scripts/ci/objects_first", str(st.get("run", ""))))
    out.append(("node python: pip and uv read no index and the mach wheelhouse for every step after it, set before the first command that runs mach, and each wheelhouse is proved "
                "installable on the node's Python first",
                all(l in offline.get("run", "") for l in ('echo "PIP_NO_INDEX=1"', 'echo "PIP_FIND_LINKS=$RUNNER_TEMP/py-deps-mach"', 'echo "UV_NO_INDEX=1"',
                                                         'echo "UV_FIND_LINKS=$RUNNER_TEMP/py-deps-mach"', '>> "$GITHUB_ENV"'))
                and "--dry-run --no-index --find-links" in offline.get("run", "") and "--require-hashes" in offline.get("run", "")
                and names.index(offline["name"]) < first_mach and max(names.index(st["name"]) for st in houses.values()) < names.index(offline["name"])))
    core = steps.get("Install the invisible_core the page-surface gate asks for its branding", {})
    out.append(("node python: the core of the branding gate is the wheel the resolver built from core_ref, by name from its wheelhouse, no dependency of its own, no git URL",
                "--no-index --no-deps --find-links \"$RUNNER_TEMP/py-deps-core\" invisible_core" in core.get("run", "")
                and "--require-hashes -r \"$RUNNER_TEMP/py-deps-core/lock.txt\"" in core.get("run", "")
                and "git+https" not in core.get("run", "") and "git+https" not in "".join(str(st.get("run", "")) for st in ordered)
                and not core.get("env")))
    return out


def cases() -> list:
    try:
        doc = load(WORKFLOW.read_text(encoding="utf-8"))
    except ImportError:
        return [("builder: the workflow can be read (PyYAML is missing)", False)]
    jobs = doc["jobs"]
    build = jobs.get("build", {})
    steps = {s.get("name", ""): s for s in build.get("steps", [])}
    out = []
    for group in (group_no_fallback, group_cache_sharing, group_secrets_and_labels, group_closed_key, group_pull_requests, group_exposure,
                  group_watch_and_stop, group_node_steps):
        try:
            out += group(doc, jobs, build, steps)
        except Exception as exc:
            out.append(("%s: stopped on %s: %s" % (group.__name__, type(exc).__name__, exc), False))
    return out


def main() -> int:
    got = cases()
    failures = 0
    for name, ok in got:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(got) - failures, len(got)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
