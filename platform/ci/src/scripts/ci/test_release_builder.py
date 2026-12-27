#!/usr/bin/env python3
"""Who compiles what in release.yml, read from the file itself.

The x86_64 legs compile on a managed Ubicloud runner of their own and nowhere else, one VM per leg: no input chooses, no
expression falls back, the runner is the leg's own data (scripts/ci/legs.py). No linux-arm64 from firefox-56 on
(the owner, 2026-11-04): two legs, always both. Gates and tests stay on GitHub's runners. And the
guards around that: the only secret a leg holds is the closed-source key, in one step's env; no
workflow on our branches that a pull request starts reaching a leg's runner; no cache entry a leg
writes and GitHub's runners read.

A fork's pull request runs the workflow files of its own merge commit, so it can name
any runs-on: nothing here can rule that out. What stops it is GitHub's approval of outside contributors.

The exposure group is static, and says what it cannot prove: a script a step calls may
print its own environment, a tool's debug output or a crash may carry a value, a value
may be encoded on its way out, and an action's code is not read at all.

    python3 scripts/ci/test_release_builder.py
"""
from __future__ import annotations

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
import test_every_upload_is_tried_a_second_time as upload_rule  # noqa: E402
import test_red_on_old as red_on_old  # noqa: E402

WORKFLOWS = HERE.parent.parent / ".github" / "workflows"
WORKFLOW = WORKFLOWS / "release.yml"
RUNS_ON = "${{ matrix.runner }}"
#: The one runner type of the legs, as scripts/ci/legs.py has it (Ubuntu 24.04, 30 vCPU, 120 GB of RAM): never written here.
LEG_RUNNER = legs.RUNNER
#: The managed runner families of Ubicloud a leg may be on: a job whose runs-on is the matrix's runner may hold the closed-source key only if every leg's runner is of one of them.
MANAGED_PREFIXES = ("ubicloud-standard-", "ubicloud-premium-")
# Everything a job on GitHub's runners may name. What a job with an expression names is
# looked at by hand below: only `build` and the gate's matrix have one.
HOSTED = re.compile(r"^(ubuntu-[\w.-]+|windows-[\w.-]+|macos-[\w.-]+)$")
PR_EVENTS = {"pull_request", "pull_request_target", "pull_request_review", "pull_request_review_comment",
             "issue_comment", "issues", "workflow_run", "merge_group", "discussion", "discussion_comment", "fork", "watch"}
INPUT_IN_EXPRESSION = re.compile(r"\$\{\{[^}]*(?:\binputs\.|\bgithub\.head_ref\b|\bgithub\.event\.)[^}]*\}\}")
SENSITIVE = ("CLOSED_SOURCE_DEPLOY_KEY", "GH_TOKEN", "GITHUB_TOKEN")
PRINTED = re.compile(r"\b(?:echo|printf|print|tee|cat)\b.*\b(?:%s)\b" % "|".join(SENSITIVE))
TRACED = re.compile(r"\bset\s+-\w*x|\bset\s+-o\s+xtrace\b|\b(?:ba)?sh\s+-\w*x\b")
DUMPED = re.compile(r"^\s*(?:env|printenv|export(?:\s+-p)?|declare\s+-p|set)\s*(?:$|[|>])", re.M)
# What the steps of the build job need installed besides what a leg's image has: the leg's closure of packages installs them (scripts/ci/leg_apt_closure.sh).
LEG_JOB_PACKAGES = {"util-linux", "binutils", "cmake", "ninja-build", "bison", "flex", "patchelf"}


def load(text: str) -> dict:
    import yaml
    return yaml.safe_load(text)


def triggers(doc: dict) -> set:
    # YAML reads the key `on` as true.
    on = doc.get(True, doc.get("on"))
    if isinstance(on, str):
        return {on}
    return set(on) if isinstance(on, (list, dict)) else set()


def cache_keys(doc: dict, leg, runner_arch: str) -> set:
    """Every key and restore prefix this leg can read or write, in release.yml's cache
    steps, with this leg's own values in place of the expressions, each evaluated."""
    found = set()
    context = {"matrix": {"leg": leg.leg}, "runner": {"os": "Linux", "arch": runner_arch}}

    def known(m):
        return gh_expr.to_text(gh_expr.evaluate(m.group(1), context)) if re.search(r"\b(matrix|runner)\.", m.group(1)) else m.group(0)
    for step in doc["jobs"]["build"]["steps"]:
        if "actions/cache" not in step.get("uses", ""):
            continue
        cond = str(step.get("if", ""))
        if "matrix.leg == 'linux-x86_64'" in cond and leg.leg != "linux-x86_64":
            continue
        for text in (step["with"].get("key", ""), step["with"].get("restore-keys", "")):
            for line in str(text).splitlines():
                line = gh_expr.EXPRESSION.sub(known, line)
                # Keys a step computes: a case below holds them to these.
                line = line.replace("${{ steps.toolchains-key.outputs.key }}", "toolchains-%s-*" % leg.leg)
                line = line.replace("${{ steps.apt-key.outputs.key }}", "*")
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


def closed_key_problems(workflows: dict, leg_runners: tuple = tuple(l.runner for l in legs.LEGS)) -> list:
    """The closed-source key (fetch_closed.KEY_ENV) is held in ONE place: the `env` of a step that runs fetch_closed.py, in a job of a GitHub-hosted runner or
    in a job on a leg's own managed runner (`runs-on: ${{ matrix.runner }}` over legs that are all Ubicloud's: a VM of its own, deleted with the job, and the
    step that holds the key is the one that fetches), as exactly `${{ secrets.<name> }}`, a step that neither traces nor dumps its environment. Anywhere else
    it is a problem: a job or a workflow `env`, another step, a job on any other label (a self-hosted one, an input, a matrix of something else). A call of
    another workflow may hand it over by name (`secrets: {<name>: ${{ secrets.<name> }}}`, never `inherit`), and a called workflow may declare it under
    on.workflow_call.secrets."""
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
            on_leg = job.get("runs-on") == RUNS_ON and bool(leg_runners) and all(r.startswith(MANAGED_PREFIXES) for r in leg_runners)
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
                if not hosted and not on_leg:
                    found.append("%s: its job names neither a hosted runner literally nor a leg's own Ubicloud runner (%s)" % (at, job.get("runs-on")))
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


def group_no_fallback(doc, jobs, build, steps) -> list:
    out = []
    inputs = doc[True]["workflow_dispatch"]["inputs"]
    out.append(("no fallback: no input chooses who compiles", "builder" not in inputs))
    out.append(("no fallback: the plan has no such output", "builder" not in jobs["plan"]["outputs"]))
    text = WORKFLOW.read_text(encoding="utf-8")
    out.append(("no fallback: nothing in the workflow reads one", "outputs.builder" not in text and "inputs.builder" not in text and "--builder" not in text))
    out.append(("runner: both legs name the one managed runner type they compile on (Ubuntu 24.04, 30 vCPU, 120 GB of RAM), as data in scripts/ci/legs.py and nowhere else",
                {l.leg: l.runner for l in legs.LEGS} == {"linux-x86_64": LEG_RUNNER, "win-x86_64": LEG_RUNNER}
                and LEG_RUNNER not in text and not hasattr(legs.LEGS[0], "node")))
    out.append(("runner: no arm64, and the matrix tells the job each leg's runner",
                [l.leg for l in legs.LEGS] == ["linux-x86_64", "win-x86_64"]
                and [e["runner"] for e in json.loads(legs.matrix("1.0"))["include"]] == [LEG_RUNNER, LEG_RUNNER]
                and all("node" not in e for e in json.loads(legs.matrix("1.0"))["include"])))
    out.append(("runner: the build job's runs-on is the matrix's runner and nothing else: no label to compose, no output to read, no fallback to a hosted runner",
                build.get("runs-on") == RUNS_ON and not HOSTED.match(LEG_RUNNER)))
    out.append(("runs-on: reads no output of a matrix job, which overwrite each other, and the plan has no output that only a first attempt could match: a re-run of failed jobs "
                "brings a failed leg back alone",
                "attempt" not in jobs["plan"]["outputs"] and "needs.plan.outputs.attempt" not in text
                and "needs.build.outputs" not in text))
    out.append(("no fallback: no job turns a machine on, watches it or turns it off: a runner is the platform's, one per job",
                "build" in jobs and all(set(j.get("needs", [])) <= set(jobs) for j in jobs.values() if isinstance(j.get("needs"), list))))
    out.append(("no fallback: the build is not run when a py-deps job it needs failed: nothing swallows it, so the matrix does not run at all",
                "continue-on-error" not in build and build["needs"] == ["plan", "py-deps-build-core", "py-deps-build-mach", "py-deps-build-lavapipe"]
                and build["if"] == red_on_old.BUILD_IF))
    out.append(("py-deps: skipped in a reused build and run after the guard, beside the checks (or a skipped guard in red-on-old), whatever attempt of the run this is",
                all(jobs[n]["if"] == red_on_old.PY_DEPS_IF and "run_attempt" not in jobs[n]["if"] for n in ("py-deps-build-core", "py-deps-build-mach", "py-deps-build-lavapipe"))))
    gate = jobs["gate"]
    out.append(("gates and tests on GitHub: nothing else runs on a label of ours",
                all(j.get("runs-on") in ("ubuntu-24.04", "windows-latest") for n, j in jobs.items() if n != "build" and "runs-on" in j)
                and gate.get("uses") == "./.github/workflows/gate.yml"))
    out.append(("decision: builds stay full LTO and PGO, nothing here turns them off",
                "--disable-lto" not in text and "MOZ_LTO=" not in text and "disable-pgo" not in text))
    return out


def group_cache_sharing(doc, jobs, build, steps) -> list:
    """Finding 4: is anything a leg writes read on GitHub's runners? No build leg runs
    there since linux-arm64 left (firefox-56), and no other workflow restores a cache."""
    out = []
    leg_keys = set()
    for leg in legs.LEGS:
        leg_keys |= cache_keys(doc, leg, "X64")
    out.append(("cache: the legs have their keys", len(leg_keys) >= 4))
    out.append(("cache: the closure of a leg's apt packages is its own entry, by the leg and the key `leg_apt_closure.sh key` makes (the image's state, the list and the script)",
                {k for k in leg_keys if k.startswith("leg-debs-")} == {"leg-debs-linux-x86_64-*", "leg-debs-win-x86_64-*"}
                and steps["The leg - its closure of packages, from the cache"]["with"]["key"] == "leg-debs-${{ matrix.leg }}-${{ steps.apt-key.outputs.key }}"
                and steps["The leg - keep the closure"]["with"]["key"] == steps["The leg - its closure of packages, from the cache"]["with"]["key"]
                and steps["The leg - keep the closure"]["with"]["path"] == steps["The leg - its closure of packages, from the cache"]["with"]["path"]))
    out.append(("cache: the keys a step computes start with their kind and their leg",
                'key=toolchains-${{ matrix.leg }}-' in steps.get("Toolchains - their versions", {}).get("run", "")
                and 'key=lavapipe-${{ matrix.leg }}-' in steps.get("WebGPU's Vulkan driver (linux-x86_64) - its inputs", {}).get("run", "")))
    out.append(("cache: no build leg on GitHub's runners, so none reads an entry a leg writes: no executable of a leg's runs there",
                all(l.runner.startswith("ubicloud-") for l in legs.LEGS)))
    all_files = "\n".join(p.read_text(encoding="utf-8") for p in WORKFLOWS.glob("*.yml")
                          if p.name not in ("release.yml", "linux-deps.yml", "py-deps.yml", "checks.yml"))
    out.append(("cache: and no other workflow restores a cache at all, but linux-deps.yml and py-deps.yml (the resolvers, keyed by the image they resolved on: ci-03)", "actions/cache" not in all_files))
    # checks.yml keeps one cache, of the job `churn` (port-07): the Mozilla release tags, one commit deep, in a bare repository of their own, keyed
    # churn-tags-<the commits tools/churn.json records>. Nothing a leg writes is read there and nothing it writes reaches a leg.
    checks_jobs = load((WORKFLOWS / "checks.yml").read_text(encoding="utf-8"))["jobs"]
    cache_steps = {name: [st for st in j.get("steps", []) if "actions/cache" in str(st.get("uses", ""))] for name, j in checks_jobs.items()}
    key_step = [st for st in checks_jobs["churn"]["steps"] if st.get("id") == "tags"]
    out.append(("cache: checks.yml restores and saves one cache, the tags of the job `churn` (churn-tags-<commits>, a bare repository of their own), and no other job of it has one",
                [n for n, c in cache_steps.items() if c] == ["churn"] and len(cache_steps["churn"]) == 2
                and all("churn-tags.git" in str(st["with"]["path"]) for st in cache_steps["churn"])
                and len(key_step) == 1 and "key=churn-tags-" in key_step[0]["run"]))
    # linux-deps.yml keeps Ubuntu's .deb files of the Linux jobs (republish 45297517213: a mirror at 102 kB/s): written and read by its one job, on GitHub's
    # ubuntu-24.04, under keys of its own (linux-deps-<image>-<list>), so nothing a leg writes is read there and nothing it writes reaches a leg.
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
    out.append(("cache: the executables' entries are the legs' only", "matrix.leg == 'linux-x86_64'" in lavapipe.get("if", "") and "if" not in tool))
    restore = steps.get("Compile cache - restore this leg's last one", {})
    save = steps.get("Compile cache - save this leg's", {})
    out.append(("cache: the compile cache on a leg, by leg",
                "runner.environment" not in restore.get("if", "")
                and restore.get("with", {}).get("key") == "sccache-${{ matrix.leg }}-${{ github.run_id }}-${{ github.run_attempt }}"
                and restore.get("with", {}).get("restore-keys") == "sccache-${{ matrix.leg }}-"
                and "runner.environment" not in save.get("if", "")
                and save.get("with", {}).get("key") == restore.get("with", {}).get("key")))
    out.append(("cache: a save only if worth the upload, and never of a build that did not start",
                "steps.cache-worth.outputs.save != 'false'" in save.get("if", "") and "steps.build.outcome" in save.get("if", "")
                and "cache_rules.py worth" in steps.get("Compile cache - is this leg's upload worth it", {}).get("run", "")))
    binary = steps.get("Compile cache - the sccache binary, if built before", {})
    out.append(("cache: the sccache binary is an entry of its own, by the image it was built on: glibc 2.35 cannot run one built on 24.04",
                any(k.startswith("sccache-bin-") and "-ubuntu-24.04-" in k for k in leg_keys)
                and "github-hosted" not in str(binary.get("with", {}).get("key", ""))))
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
    out.append(("cache key: the leg's first runs name their misses, out of the tree, only the names kept",
                "Cache miss in" in misses.get("run", "") and misses.get("if") == "always() && needs.plan.outputs.compile_cache == 'disk'"
                and "sccache-misses.txt" in events.get("with", {}).get("path", "") and "sccache-debug" not in events.get("with", {}).get("path", "")))
    return out


def secret_jobs_of(jobs: dict) -> list:
    """The jobs that hold a `secrets.` other than the closed-source key's (which has its own rule: closed_key_problems)."""
    mapped = "${{ secrets.%s }}" % fetch_closed.KEY_ENV
    return sorted(n for n, j in jobs.items() if "secrets." in json.dumps(j).replace(mapped, ""))


def group_closed_key(doc, jobs, build, steps) -> list:
    """The closed-source key: only in a fetch step of a GitHub-hosted job or of a job on a leg's own Ubicloud runner, never on any other label; the build job holds it
    in the env of its one fetch step and no other secret."""
    out = []
    name = fetch_closed.KEY_ENV
    mapped = "${{ secrets.%s }}" % name
    fetch = {"name": "fetch", "env": {name: mapped}, "run": "python3 .series/platform/ci/src/scripts/ci/fetch_closed.py --series .series"}

    def toy(job: dict, **wf) -> dict:
        return {"toy.yml": dict({"jobs": {"j": job}}, **wf)}

    good = toy({"runs-on": "ubuntu-24.04", "steps": [fetch]})
    out.append(("closed-source key: a fetch step of a hosted job, the key in its env, is allowed", closed_key_problems(good) == []))
    out.append(("closed-source key: RED on a job whose runner is a label of a self-hosted machine that names it",
                len(closed_key_problems(toy({"runs-on": "custom-5-1-linux-x86_64", "steps": [fetch]}))) == 1))
    out.append(("closed-source key: RED on a job whose runner is an expression of another shape (an input) that names it",
                len(closed_key_problems(toy({"runs-on": "${{ inputs.runner }}", "steps": [fetch]}))) == 1))
    out.append(("closed-source key: a fetch step of a job on the legs' own runner (the matrix's runner, over Ubicloud's runner types only) is allowed, and RED when one leg's runner is another's",
                closed_key_problems(toy({"runs-on": RUNS_ON, "steps": [fetch]})) == []
                and len(closed_key_problems(toy({"runs-on": RUNS_ON, "steps": [fetch]}), leg_runners=(LEG_RUNNER, "custom-30"))) == 1
                and closed_key_problems(toy({"runs-on": RUNS_ON, "steps": [fetch]}), leg_runners=tuple(prefix + "30" for prefix in MANAGED_PREFIXES)) == []
                and len(closed_key_problems(toy({"runs-on": RUNS_ON, "steps": [fetch]}), leg_runners=())) == 1))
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
                len(closed_key_problems(toy(dict(call, **{"runs-on": "custom-1"})))) == 1 and len(closed_key_problems(toy(dict(call, secrets={name: "x", "y": mapped})))) == 1))
    real = tree_workflows()
    out.append(("closed-source key: the real workflows hold it in fetch steps of hosted jobs only%s" % ("" if not closed_key_problems(real) else ": %s" % closed_key_problems(real)),
                closed_key_problems(real) == []))
    holders = [st for st in build["steps"] if name in json.dumps(st)]
    out.append(("closed-source key: it is used: the build job holds it in the env of one step, the one that runs fetch_closed.py with --require-key into the leg's folder",
                len(holders) == 1 and holders[0].get("env") == {name: mapped} and "fetch_closed.py" in holders[0]["run"] and "--require-key" in holders[0]["run"]
                and "--into /var/lib/ci-node/closed" in holders[0]["run"]
                and [j for j in jobs if jobs[j].get("runs-on") not in ("ubuntu-24.04", RUNS_ON) and "uses" not in jobs[j] and name in json.dumps(jobs[j])] == []))
    out.append(("closed-source key: the build job holds no other secret, and its job-level fields and `with` name no secret at all",
                "secrets." not in json.dumps(build).replace(mapped, "") and name not in json.dumps({k: v for k, v in build.items() if k != "steps"})))
    return out


def group_secrets_and_labels(doc, jobs, build, steps) -> list:
    """Finding 5, 6, 15, and fork pull requests on a public repository."""
    out = []
    secret_jobs = secret_jobs_of(jobs)
    out.append(("secrets: no job of release.yml holds a secret but the closed-source key (it has its own rule below)", secret_jobs == []))
    mapped = "${{ secrets.%s }}" % fetch_closed.KEY_ENV
    other = {"plan": {"steps": [{"env": {"A": "${{ secrets.OTHER_SECRET }}"}}]}, "report": {"steps": [{"env": {"A": mapped}}]},
             "checks": {"uses": "./.github/workflows/checks.yml", "secrets": {fetch_closed.KEY_ENV: mapped}}}
    out.append(("secrets: RED on any other secret in a job such as plan, report or checks, and not on the closed-source key alone",
                secret_jobs_of(other) == ["plan"] and secret_jobs_of({"checks": {"secrets": {"OTHER": "${{ secrets.OTHER }}"}}}) == ["checks"]
                and secret_jobs_of({"plan": {"steps": [{"env": {"A": mapped, "B": "${{ secrets.OTHER }}"}}]}}) == ["plan"]))
    out.append(("secrets: no job of release.yml declares an environment: nothing here needs one", not [n for n, j in jobs.items() if "environment" in j]))
    out.append(("secrets: on the steps that use them, not on the job", all("secrets." not in json.dumps(j.get("env", {})) for j in jobs.values())))
    out.append(("secrets: and no job hands them on to another workflow", "secrets: inherit" not in WORKFLOW.read_text(encoding="utf-8")))
    out.append(("token: the workflow's default reads, the build job's reads, no job of a leg can do more",
                doc.get("permissions") == {"contents": "read"} and build.get("permissions") == {"contents": "read"}))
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
    out.append(("pull requests: the check sees a job on a label that is not a hosted runner",
                jobs_of_pull_requests({"x.yml": {"on": ["pull_request"], "jobs": {"j": {"runs-on": "custom-5-1-a"}}}}) == ["x.yml:j:custom-5-1-a"]))
    out.append(("pull requests: the check follows a call of a workflow of this repository into its jobs, and sees a label of ours there, or a call of another repository's",
                jobs_of_pull_requests({"x.yml": {"on": ["pull_request"], "jobs": {"c": {"uses": "./.github/workflows/y.yml"}}},
                                       "y.yml": {"on": {"workflow_call": None}, "jobs": {"j": {"runs-on": "custom-5-1-a"}}}}) == ["y.yml:j:custom-5-1-a"]
                and jobs_of_pull_requests({"x.yml": {"on": ["pull_request"], "jobs": {"c": {"uses": "./.github/workflows/y.yml"}}},
                                           "y.yml": {"on": {"workflow_call": None}, "jobs": {"j": {"runs-on": "ubuntu-24.04"}}}}) == []
                and jobs_of_pull_requests({"x.yml": {"on": ["pull_request"], "jobs": {"c": {"uses": "o/r/.github/workflows/y.yml@main"}}}}) == ["x.yml:c:o/r/.github/workflows/y.yml@main"]))
    out.append(("pull requests: the jobs of checks.yml, called by series.yml, are held to it, and so is release.yml's call of it (a candidate: no pull request starts release.yml)",
                "checks.yml" in live and live["series.yml"]["jobs"]["checks"]["uses"] == "./.github/workflows/checks.yml"
                and set(live["checks.yml"]["jobs"]) == {"py-deps-tools", "core-ref", "py-deps-core", "rules", "regressions-prove-linux", "regressions-prove-windows", "churn", "ffmpeg-sources", "port-dry", "range-diff", "rebuilds", "noreply-identity", "tree", "main-titles", "floors", "open-defects"}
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
                and jobs_of_pull_requests(fanned('["ubuntu-24.04"]', {"runners": '["custom-5-1-a"]'})) == ["y.yml:j:${{ matrix.runner }}"]
                and jobs_of_pull_requests(fanned('["custom-5-1-a"]', {})) == ["y.yml:j:${{ matrix.runner }}"]
                and jobs_of_pull_requests(fanned("", {})) == ["y.yml:j:${{ matrix.runner }}"]
                and jobs_of_pull_requests(written('["ubuntu-24.04", "windows-latest"]')) == []
                and jobs_of_pull_requests(written('["ubuntu-24.04", "custom-5-1-a"]')) == ["y.yml:j:${{ matrix.os }}"]
                and jobs_of_pull_requests(written('"${{ fromJSON(inputs.runners) }}"')) == ["y.yml:j:${{ matrix.os }}"]))
    out.append(("pull requests: release.yml starts by hand, on a push to main or by schedule (a candidate that keeps the cache warm); the workflows it calls by call or by hand only",
                triggers(doc) == {"workflow_dispatch", "push", "schedule"} and doc[True]["push"] == {"branches": ["main"], "paths-ignore": ["**.md"]}
                and triggers(live["gate.yml"]) <= {"workflow_call", "workflow_dispatch"} and triggers(live["publish.yml"]) == {"workflow_call"}))
    # A workflow_run is only as safe as the run it follows: one after release.yml passes, one after a pull request's workflow (or an unknown one) does not.
    after = lambda *names: {"on": {"workflow_run": {"workflows": list(names), "types": ["completed"]}}, "jobs": {}}
    probe = {"r.yml": {"name": "r", "on": ["push"], "jobs": {}}, "p.yml": {"name": "p", "on": ["pull_request"], "jobs": {}}}
    out.append(("pull requests: a workflow_run of a workflow no pull request starts is not a way in; of one a pull request starts, or of an unknown one, it is",
                not starts_from_pull_request(after("r"), probe) and starts_from_pull_request(after("p"), probe)
                and starts_from_pull_request(after("nobody"), probe) and starts_from_pull_request(after("r", "p"), probe)))
    with_label = []
    for name, wf in live.items():
        for job_name, job in wf["jobs"].items():
            runs_on = json.dumps(job.get("runs-on", ""))
            if "self-hosted" in runs_on:
                with_label.append("%s:%s" % (name, job_name))
    out.append(("pull requests: no workflow on the branches names self-hosted (%s); the legs' runner is a type of the managed service, named once, in scripts/ci/legs.py" % with_label, not with_label))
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
    secret = {"CLOSED_SOURCE_DEPLOY_KEY": "${{ secrets.CLOSED_SOURCE_DEPLOY_KEY }}"}
    bad = [{"env": secret, "run": 'echo "$CLOSED_SOURCE_DEPLOY_KEY"'}, {"env": secret, "run": "set -ex\npython3 a.py"}, {"env": secret, "run": "env | sort"},
           {"run": 'curl -H "x: ${{ secrets.CLOSED_SOURCE_DEPLOY_KEY }}" u'}, {"env": secret, "shell": "bash -x {0}", "run": "python3 a.py"}]
    out.append(("logs: the check sees each kind of it, and not a step that only uses one",
                all(printed_secrets({"x.yml": {"jobs": {"j": {"steps": [step]}}}}) for step in bad)
                and not printed_secrets({"x.yml": {"jobs": {"j": {"steps": [{"env": secret, "run": "python3 a.py --run 5 | tee -a out"}]}}}})))
    scripts = {name: (HERE / name).read_text(encoding="utf-8") for name in ("leg_apt_closure.sh", "leg_toolchain.sh", "leg_memcap.sh", "leg_shell.sh")}
    out.append(("logs: on a leg nothing traces: no `set -x` in the scripts that set it up, and none of them reads the closed-source key or a token",
                not any(TRACED.search(text) for text in scripts.values())
                and not any(re.search(r"CLOSED_SOURCE_DEPLOY_KEY|GH_TOKEN|GITHUB_TOKEN", text) for text in scripts.values())))
    block = scripts["leg_apt_closure.sh"].split("PACKAGES=(", 1)[1].split("\n)", 1)[0]
    packages = {word.split("=")[0] for line in block.splitlines() for word in line.split("#", 1)[0].split()}
    wanted = LEG_JOB_PACKAGES | {p for leg in legs.LEGS for p in leg.extra_pkgs.split()}
    named = packages | {p for leg in legs.LEGS for p in leg.extra_pkgs.split()}
    out.append(("leg: what the build job's steps need installed, the closure installs: the list of every leg and the leg's own packages hold it (missing: %s)" % sorted(wanted - named),
                wanted <= named and LEG_JOB_PACKAGES <= packages))
    return out


def group_refs_and_publish(doc, jobs, build, steps) -> list:
    out = []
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
    out.append(("wrapper commit: every checkout of the wrapper in gate.yml is at inputs.wrapper_ref (the commit release.yml hands over), or the wrapper's main the run pinned when it is the judge (%s)" % refs,
                len(checkouts) >= 5 and set(refs) == {"${{ inputs.wrapper_ref }}", "${{ inputs.wrapper_main }}"}
                and all("main" not in str(step.get("name", "")) or step["with"]["ref"] == "${{ inputs.wrapper_main }}" for _, step in checkouts)
                and all(step["with"]["ref"] == "${{ inputs.wrapper_ref }}" for _, step in checkouts if "main" not in str(step.get("name", "")))))
    plan_step = next(s_ for s_ in jobs["plan"]["steps"] if s_.get("id") == "plan")
    keep = [s_ for s_ in jobs["plan"]["steps"] if str(s_.get("uses", "")).startswith("actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02")
            and not upload_rule.is_second_attempt(s_)]
    out.append(("release-plan: the plan step writes release-plan.json (the plan's outputs, with kind, core_ref and wrapper_commit, plus series_commit and run_id), from the run and the commit",
                '--series-commit "$(git -C .series rev-parse HEAD)"' in plan_step["run"] and '--run-id "$RUN_ID"' in plan_step["run"] and "--plan-json release-plan.json" in plan_step["run"]
                and plan_step["env"].get("RUN_ID") == "${{ github.run_id }}"))
    out.append(("release-plan: it is kept as the artifact `release-plan` by the pinned upload-artifact, in the plan job (no job of its own), after the plan and a missing file is red",
                len(keep) == 1 and keep[0]["with"]["name"] == "release-plan" and keep[0]["with"]["path"] == "release-plan.json"
                and keep[0]["with"].get("if-no-files-found") == "error" and "if" not in keep[0]
                and jobs["plan"]["steps"].index(keep[0]) > jobs["plan"]["steps"].index(plan_step) and not upload_rule.pair_problems_of(jobs["plan"]["steps"], keep[0])
                and sum(1 for job in jobs.values() for x in job.get("steps", []) if (x.get("with") or {}).get("name") == "release-plan" and not upload_rule.is_second_attempt(x)) == 1))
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
    out.append(("no workflow re-launches a run: no relaunch_of input, no run name for one, no dispatch of a workflow, no `gh workflow run` or `gh run rerun`",
                "relaunch_of" not in doc[True]["workflow_dispatch"]["inputs"] and "relaunch" not in doc.get("run-name", "")
                and not any(re.search(r"relaunch|/dispatches|gh workflow run", text) for name, text in
                            ((p.name, p.read_text(encoding="utf-8")) for p in WORKFLOWS.glob("*.yml") if p.name != "gate-only.yml"))
                and not [p.name for p in HERE.glob("*.py") if not p.name.startswith("test_") and re.search(r"relaunch|/dispatches|dispatch_release", p.read_text(encoding="utf-8"))]
                and "gh run rerun" not in "".join(str(s.get("run", "")) for job in jobs.values() for s in job.get("steps", []))))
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
    hosted_only = [n for n, st in steps.items() if "runner.environment" in str(st.get("if", ""))]
    hosted_work = [n for n, st in steps.items() if re.search(r"\b(swapon|mkswap|zramctl|apt-get|rm -rf /usr/share)", str(st.get("run", "")))]
    out.append(("leg: no step of the build job tests what runner it is on (every leg is the same kind of machine: scripts/ci/legs.py), and none cleans a disk, makes a swap or reads an apt "
                "mirror itself (the closure's steps do, through leg_apt_closure.sh) (%s)" % (hosted_only + hosted_work),
                not hosted_only and not hosted_work and all(l.runner and not hasattr(l, "node") for l in legs.LEGS)))
    parallel = steps.get("The leg - compile jobs from its limits", {})
    out.append(("leg: its parallelism from its limits, on every leg, and an empty answer stops the step (finding 16)",
                "if" not in parallel
                and 'PARALLEL="$(python3 scripts/ci node-parallel)"' in parallel.get("run", "") and '[ "$PARALLEL" -ge 1 ]' in parallel.get("run", "")))
    done = subprocess.run([sys.executable, "-B", str(HERE), "mozconfig", "--help"], env=dict(os.environ, CI_PARALLEL=""), capture_output=True, text=True)
    out.append(("leg: an empty CI_PARALLEL does not crash the tool (finding 16)", done.returncode == 0))
    out.append(("leg: the build job's token reads, no more", build.get("permissions") == {"contents": "read"}))
    gtests = steps.get("The leg - its gtest binaries, for a job on GitHub's runners", {})
    out.append(("leg: it only compiles its gtests, and a job on GitHub's runners runs Linux's",
                "recurse_gtest" in gtests.get("run", "") and "mach gtest" not in gtests.get("run", "")
                and jobs.get("gtest-linux", {}).get("runs-on") == "ubuntu-24.04"
                and any(s.get("with", {}).get("name") == "gtest-bin-linux-x86_64" for s in jobs.get("gtest-linux", {}).get("steps", []))))
    publish = (WORKFLOWS / "publish.yml").read_text(encoding="utf-8")
    out.append(("publish: no refusal of a cached build, and nothing reads a builder record",
                "compile-cache" not in publish and "builder.txt" not in publish))
    report = steps.get("CPU use, by phase", {})
    build_step = steps.get("Build", {})
    events = steps.get("Upload this leg's events", {})
    names = list(steps)
    out.append(("CPU: the leg's build watches its CPU, and its table can never fail the build",
                "memory_watch.py" in build_step.get("run", "") and "cpu-report" in report.get("run", "")
                and report.get("continue-on-error") is True and report.get("if") == "always()"
                and names.index("Package + validate") < names.index("CPU use, by phase") < names.index("Upload this leg's events")
                and "cpuwatch.jsonl" in events.get("with", {}).get("path", "")))
    tests = (HERE.parent / "ci" / "__main__.py").read_text(encoding="utf-8")
    import mozconfig
    out.append(("CPU: the measured limits of the machine this was first measured on give it all its 48 threads, and the report exists", mozconfig.node_parallel(48, 67177832448) == 48 and "cpu-report" in tests))
    out += group_leg_python(doc, jobs, build, steps)
    out += group_pgo_profile(build)
    out += group_leg_setup(doc, jobs, build, steps)
    return out


# The steps that run the build, and so run under the leg's memory ceiling (scripts/ci/leg_shell.sh): by name.
UNDER_THE_CEILING = ("The source tree, the Mozilla tag with our series applied (tools/engine.py)", "Compile cache - build the one sccache this build uses",
                     "Our objects first - every directory the series touches, compile only", "Build", "WebGPU's Vulkan driver (linux-x86_64) - build", "Package + validate",
                     "Crash symbols (never shipped)", "The leg - its gtest binaries, for a job on GitHub's runners")
LEG_SHELL = "bash .series/platform/ci/src/scripts/ci/leg_shell.sh {0}"


def group_leg_setup(doc, jobs, build, steps) -> list:
    """What the node gave a leg, a leg does for itself, in its own steps: its memory ceiling, its apt packages, its toolchains and the closed directories of the series, before
    the source tree is made, and with nothing shared with another leg's machine."""
    out = []
    ordered = [st.get("name", "") for st in build["steps"]]
    first = "The series (this repository, this commit)"
    setup = ["The leg - its memory ceiling", "The leg - the key of its closure of packages", "The leg - its closure of packages, from the cache",
             "The leg - resolve the closure against its own image", "The leg - keep the closure", "The leg - install its packages from the closure",
             "The leg - its CPython, Node.js and rustup, by version and sha256", "The leg - everything the job counts on is there",
             "The closed directories of the series, fetched for the build", "The source tree, the Mozilla tag with our series applied (tools/engine.py)"]
    out.append(("leg setup: the series is checked out first, then the leg sets itself up in this order, and every step is before the build's first command: ceiling, apt key, closure from the cache, "
                "resolve, keep, install, toolchains, the check, the closed directories, the source tree",
                ordered[0] == first and [n for n in ordered if n in setup] == setup and ordered.index(setup[-1]) < ordered.index("Build")))
    ceiling = steps["The leg - its memory ceiling"]
    out.append(("leg setup: the memory ceiling is set by leg_memcap.sh before any other step of the leg does work", "leg_memcap.sh set" in ceiling["run"] and ordered.index(ceiling["name"]) == 1))
    out.append(("leg setup: the steps that run the build, the objects, the link, the package and the symbols run under the ceiling through the leg's shell (leg_shell.sh), and no other step "
                "does (%s)" % ", ".join(UNDER_THE_CEILING),
                all(steps[n].get("shell") == LEG_SHELL for n in UNDER_THE_CEILING)
                and sorted(n for n, st in steps.items() if st.get("shell") == LEG_SHELL) == sorted(UNDER_THE_CEILING)))
    key, resolve, keep, install = (steps[n] for n in ("The leg - the key of its closure of packages", "The leg - resolve the closure against its own image",
                                                      "The leg - keep the closure", "The leg - install its packages from the closure"))
    out.append(("leg setup: the closure's key is made by the script from the leg's own packages (matrix.extra_pkgs, through the environment, never pasted into the script); resolve and keep run on a "
                "cache miss only; the install always runs, from the closure and the cache's folder",
                key["id"] == "apt-key" and 'leg_apt_closure.sh key $EXTRA_PKGS | tee -a "$GITHUB_OUTPUT"' in key["run"] and key["env"] == {"EXTRA_PKGS": "${{ matrix.extra_pkgs }}"}
                and resolve["if"] == keep["if"] == "steps.apt-closure.outputs.cache-hit != 'true'" and "if" not in install
                and 'leg_apt_closure.sh resolve "$RUNNER_TEMP/leg-debs" $EXTRA_PKGS' in resolve["run"] and 'leg_apt_closure.sh install "$RUNNER_TEMP/leg-debs" $EXTRA_PKGS' in install["run"]))
    out.append(("leg setup: the closure is resolved and installed in steps with a limit of their own, and the leg's own packages are the matrix's (scripts/ci/legs.py extra_pkgs)",
                resolve["timeout-minutes"] == 15 and install["timeout-minutes"] == 20
                and [e["extra_pkgs"] for e in json.loads(legs.matrix("1.0"))["include"]] == [l.extra_pkgs for l in legs.LEGS]))
    check = steps["The leg - everything the job counts on is there"]
    out.append(("leg setup: toolchains by version and sha256 (leg_toolchain.sh), then a check by name of everything the job counts on, the Windows leg's 7z and msiextract besides",
                "leg_toolchain.sh install" in steps["The leg - its CPython, Node.js and rustup, by version and sha256"]["run"]
                and "leg_toolchain.sh check $EXTRA_TOOLS" in check["run"] and check["env"] == {"EXTRA_TOOLS": "${{ matrix.family == 'win' && '7z msiextract' || '' }}"}))
    fetch = steps["The closed directories of the series, fetched for the build"]
    material = steps["The source tree, the Mozilla tag with our series applied (tools/engine.py)"]
    out.append(("leg setup: the closed directories are fetched by the leg into a folder it owns, with the key in that step's env only, and the build asks for every one of them "
                "(--require-closed) from what the fetch said (closed_args), never a path written here",
                'sudo install -d -o "$(id -u)" -g "$(id -g)" /var/lib/ci-node/closed' in fetch["run"] and fetch.get("id") == "closed"
                and "--series .series --into /var/lib/ci-node/closed --require-key" in fetch["run"]
                and material["env"].get("CLOSED_ARGS") == "${{ steps.closed.outputs.closed_args }}" and "--require-closed" in material["run"] and "$CLOSED_ARGS" in material["run"]
                and "closed-args" not in json.dumps(build)))
    text = WORKFLOW.read_text(encoding="utf-8")
    everything = text + "".join((HERE / n).read_text(encoding="utf-8") for n in ("leg_apt_closure.sh", "leg_toolchain.sh", "leg_memcap.sh", "leg_shell.sh"))
    out.append(("leg setup: nothing is shared with another machine: no /srv/shared, no --shared at the materialize, no sccache port per leg, no prefetch of the Mozilla tag, no runner user per leg",
                not re.search(r"/srv/shared|--shared|SCCACHE_SERVER_PORT|mozilla\.git|runner-[a-z]\b|/srv/legs", everything)))
    out.append(("leg setup: the source tree is made by the leg itself, in the background beside the cache restores, and waited for before it is read",
                "background.py start materialize" in material["run"] and ordered.index("The source tree - materialized") > ordered.index("Compile cache - restore again if the first brought nothing")
                and "background.py wait materialize" in steps["The source tree - materialized"]["run"] and "if" not in steps["The source tree - materialized"]))
    return out


def group_pgo_profile(build) -> list:
    """The PGO profile is an input of every leg (the toolchain layer of the mozconfig has Mozilla's profile for a candidate and for a release alike), and the watch that
    verifies nothing moved it is never skipped for want of the file: a missing profile is red (ci-71 item 3)."""
    out = []
    watchers = [(st.get("name"), st["run"]) for st in build["steps"] if "input-watch" in str(st.get("run", ""))]
    guard = '[ -f "$PROFILE" ] || { echo "::error::the PGO profile $PROFILE is not there'
    out.append(("pgo profile: the two places that watch or verify it (the Build step, `Build - the link`) fail a leg with no profile, before any watch",
                len(watchers) == 2 and all(run.count(guard) >= 1 for _, run in watchers) and sum(run.count(guard) for _, run in watchers) == 2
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


def group_leg_python(doc, jobs, build, steps) -> list:
    """ci-03 on a leg: its CPython is the tarball its toolchain script pins by sha256, found in the tool cache and never downloaded; its Python packages come from the
    wheelhouses of py-deps jobs, offline; pip reads no index for the rest of the job."""
    out = []
    bootstrap = (HERE / "leg_toolchain.sh").read_text(encoding="utf-8").replace("\r\n", "\n")
    pinned = re.findall(r'^  "(\d+\.\d+\.\d+) (\d+) ([0-9a-f]{64})"$', re.search(r"^CPYTHON=\((.*?)^\)", bootstrap, re.M | re.S).group(1), re.M)
    versions = [v for v, _, _ in pinned]
    ordered = build["steps"]
    setups = [i for i, st in enumerate(ordered) if str(st.get("uses", "")).startswith("actions/setup-python@")]
    asked = [ordered[i]["with"].get("python-version") for i in setups]
    guards = [ordered[i - 1] for i in setups if i > 0]
    out.append(("leg python: the toolchain script pins CPython 3.11 and 3.12 by version, release and sha256 of the tarball actions/python-versions publishes",
                versions == ["3.11.18", "3.12.16"] and [(r, h) for _, r, h in pinned] == [
                    ("40260280589", "099ef30fc27f0d7067a67be5a5fb7fd66154cfa1e4186c88f71c3a3070c81abc"),
                    ("40260402378", "dec61ed20cd3e71143f1642ef9966945dea8ae4f3e96b306205a710da4f2191a")]))
    out.append(("leg python: every setup-python step of the build job asks for one of those exact versions, never a minor to resolve to the latest, with check-latest off, "
                "and both are asked for",
                len(setups) == 2 and sorted(asked) == sorted(versions)
                and all(ordered[i]["with"].get("check-latest") is False for i in setups)))
    out.append(("leg python: before each setup-python a step stops the job, by name, when the tool cache lacks that version (setup-python has no switch against a download, "
                "and one would fetch the manifest and a tarball, and `pip install pip` after it)",
                len(guards) == 2 and all(
                    "x64.complete" in g.get("run", "") and "exit 1" in g.get("run", "") and "/Python/%s" % v in g.get("run", "") and "RUNNER_TOOL_CACHE:?" in g.get("run", "")
                    and "never downloaded" in g.get("name", "") and "leg_toolchain.sh" in g.get("run", "") for g, v in zip(guards, asked))))
    out.append(("leg python: the toolchain script puts each tarball where setup-python looks (Python/<version>/x64 under the runner's tool cache, x64.complete beside it), after fetching it by its pin, "
                "and its own pip upgrade is not run",
                'root="$TOOL_CACHE/Python/$1"' in bootstrap and 'touch "$root/x64.complete"' in bootstrap and 'TOOL_CACHE="${RUNNER_TOOL_CACHE:?' in bootstrap
                and 'tar -xzf "$WORK/cpython.tar.gz" -C "$root/x64"' in bootstrap and not any(re.search(r"\bpip3?\b", l) for l in bootstrap.splitlines() if not l.lstrip().startswith("#"))
                and bootstrap.index("install_cpython() {") < bootstrap.index("install_cpython $entry") < bootstrap.index('echo "leg_toolchain: installed')))
    deps = {"py-deps-build-core": ("scripts/ci/locks/core-checks.txt", "build-core"), "py-deps-build-mach": ("scripts/ci/locks/mach.txt", "build-mach"),
            "py-deps-build-lavapipe": ("scripts/ci/locks/lavapipe.txt", "build-lavapipe")}
    condition = jobs["py-deps-build-core"]["if"]
    out.append(("leg python: the packages come from three py-deps.yml calls (core, mach, lavapipe: Ubuntu 24.04, Python 3.11), skipped alike, and the build job needs all three",
                all(name in jobs and jobs[name].get("uses") == "./.github/workflows/py-deps.yml" and jobs[name].get("if") == condition
                    and jobs[name]["with"]["lock"] == lock and jobs[name]["with"]["name"] == artifact and jobs[name]["with"]["python"] == "3.11"
                    and "runners" not in jobs[name]["with"] and jobs[name]["needs"] == ["plan", "still-head"]
                    for name, (lock, artifact) in deps.items())
                and jobs["py-deps-build-core"]["with"]["core_ref"] == "${{ needs.plan.outputs.core_ref }}"
                and all("core_ref" not in jobs[n]["with"] for n in ("py-deps-build-mach", "py-deps-build-lavapipe"))
                and all(n in build["needs"] for n in deps)))
    houses = {st.get("with", {}).get("name"): st for st in ordered if str(st.get("uses", "")).startswith("actions/download-artifact@")}
    out.append(("leg python: each wheelhouse is downloaded into its own folder of the runner's temp before it is used",
                all(houses.get("py-deps-%s-linux" % h, {}).get("with", {}).get("path") == "${{ runner.temp }}/py-deps-%s" % short
                    for h, short in (("build-core", "core"), ("build-mach", "mach"), ("build-lavapipe", "lavapipe")))))
    names = [st.get("name", "") for st in ordered]
    offline = steps.get("Python packages - the wheelhouses install on this Python, and pip reads no index from here on", {})
    first_mach = min(i for i, st in enumerate(ordered) if re.search(r"\./mach\b|scripts/ci objects|scripts/ci phase|scripts/ci/objects_first", str(st.get("run", ""))))
    out.append(("leg python: pip and uv read no index and the mach wheelhouse for every step after it, set before the first command that runs mach, and each wheelhouse is proved "
                "installable on the leg's Python first",
                all(l in offline.get("run", "") for l in ('echo "PIP_NO_INDEX=1"', 'echo "PIP_FIND_LINKS=$RUNNER_TEMP/py-deps-mach"', 'echo "UV_NO_INDEX=1"',
                                                         'echo "UV_FIND_LINKS=$RUNNER_TEMP/py-deps-mach"', '>> "$GITHUB_ENV"'))
                and "--dry-run --no-index --find-links" in offline.get("run", "") and "--require-hashes" in offline.get("run", "")
                and names.index(offline["name"]) < first_mach and max(names.index(st["name"]) for st in houses.values()) < names.index(offline["name"])))
    core = steps.get("Install the invisible_core the page-surface gate asks for its branding", {})
    out.append(("leg python: the core of the branding gate is the wheel the resolver built from core_ref, by name from its wheelhouse, no dependency of its own, no git URL",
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
                  group_refs_and_publish, group_node_steps):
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
