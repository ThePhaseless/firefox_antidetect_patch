"""The jobs of the workflows, the legs of release.yml among them, run with this repository
checked out as `.series` and no source tree: they take their scripts from the series' own copy
(`.series/platform/ci/src/...`), so every one of those paths must exist, and a Python script must
start from there alone.

    python -m pytest tools/tests
"""
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKFLOWS = ROOT / ".github" / "workflows"
PATH = re.compile(r"\.series/(platform/ci/src/\S+?\.(?:py|sh))(?![\w.])")
#: What the build job of release.yml (the two legs) runs from the series' copy: the closed directories, the leg's packages, its toolchain, its memory ceiling and the shell of its steps.
LEG_SCRIPTS = ("fetch_closed.py", "leg_apt_closure.sh", "leg_toolchain.sh", "leg_memcap.sh", "leg_shell.sh")


def referenced(kind=None):
    found = sorted({m for wf in WORKFLOWS.glob("*.yml") for m in PATH.findall(wf.read_text(encoding="utf-8"))})
    return [rel for rel in found if kind is None or rel.endswith(kind)]


def test_the_workflows_name_the_leg_scripts():
    assert "platform/ci/src/scripts/ci/cache_rules.py" in referenced()
    import yaml

    build = yaml.safe_load((WORKFLOWS / "release.yml").read_text(encoding="utf-8"))["jobs"]["build"]
    named = {rel.rsplit("/", 1)[1] for step in build["steps"] for rel in PATH.findall(json.dumps(step))}
    assert set(LEG_SCRIPTS) <= named, "the build job of release.yml does not name %s" % ", ".join(sorted(set(LEG_SCRIPTS) - named))


def test_every_script_the_workflows_name_travels_with_the_series():
    missing = [rel for rel in referenced() if not (ROOT / rel).is_file()]
    assert not missing, "named by a workflow, not in the series: %s" % ", ".join(missing)
    for rel in referenced(".sh"):
        first = (ROOT / rel).read_text(encoding="utf-8").splitlines()[:1]
        assert first and first[0].startswith("#!"), "%s: a shell script of a step starts with its interpreter line" % rel


def test_no_pull_request_reaches_a_runner_of_ours():
    """The repository is public: every job a pull request or a comment can start names a
    GitHub runner by its literal name, series.yml included, which the source tree's own
    test cannot see. And no workflow here names self-hosted or one of our labels.

    The only `uses:` a pull request's job may have is a workflow of this repository (`./.github/workflows/<name>.yml`,
    as series.yml's call of checks.yml), and then every job of that workflow is held to the same rule: a called workflow
    starts from the pull request too."""
    import yaml

    pr_events = {"pull_request", "pull_request_target", "pull_request_review", "pull_request_review_comment",
                 "issue_comment", "issues", "workflow_run", "merge_group", "discussion", "discussion_comment"}
    hosted = re.compile(r"^(ubuntu|windows|macos)-[\w.-]+$")
    docs = {wf.name: yaml.safe_load(wf.read_text(encoding="utf-8")) for wf in WORKFLOWS.glob("*.yml")}

    def runners_of(job, doc, given):
        """The runners a job names: its literal `runs-on`, or, for `runs-on: ${{ matrix.runner }}` over `fromJSON(inputs.runners)` (py-deps.yml),
        the list its caller passes (or the input's default): each must then be a hosted runner's literal name."""
        runs_on = str(job.get("runs-on", ""))
        matrix = ((job.get("strategy") or {}).get("matrix") or {})
        if runs_on == "${{ matrix.runner }}" and str(matrix.get("runner", "")).replace(" ", "") == "${{fromJSON(inputs.runners)}}":
            inputs = ((doc.get(True, doc.get("on")) or {}).get("workflow_call") or {}).get("inputs") or {}
            value = given.get("runners", (inputs.get("runners") or {}).get("default", "[]"))
            try:
                return [str(r) for r in json.loads(value)]
            except (TypeError, ValueError):
                return [str(value)]
        return [runs_on]

    def reach(name, doc, seen=(), docs=docs, given=None):
        """Every job a run of this workflow starts, the jobs of the workflows it calls included, that does not name a hosted runner."""
        bad = []
        for job_name, job in doc["jobs"].items():
            local = str(job.get("uses", ""))
            if local.startswith("./.github/workflows/") and local.rsplit("/", 1)[1] in docs and local not in seen:
                bad += reach(local.rsplit("/", 1)[1], docs[local.rsplit("/", 1)[1]], seen + (local,), docs, job.get("with") or {})
            elif "uses" in job or not all(hosted.match(r) for r in runners_of(job, doc, given or {})):
                bad.append("%s: %s" % (name, job_name))
        return bad

    for name, doc in docs.items():
        on = doc.get(True, doc.get("on"))
        events = {on} if isinstance(on, str) else set(on)
        for job_name, job in doc["jobs"].items():
            where = json.dumps(job.get("runs-on", ""))
            assert "self-hosted" not in where and "ubicloud-" not in where, "%s: %s" % (name, job_name)
        if events & pr_events:
            assert not reach(name, doc), reach(name, doc)
    # the rule sees a local call whose job is on a runner of ours, and a call of another repository's workflow
    probe = {"a.yml": {"jobs": {"c": {"uses": "./.github/workflows/b.yml"}}}, "b.yml": {"jobs": {"j": {"runs-on": "ubicloud-premium-30-ubuntu-2404"}}}}
    assert reach("a.yml", probe["a.yml"], docs=probe) == ["b.yml: j"]
    assert reach("a.yml", {"jobs": {"c": {"uses": "oss-invisible/core/.github/workflows/x.yml@main"}}}, docs=probe) == ["a.yml: c"]
    # a called workflow whose runner comes from its caller (py-deps.yml): a hosted list passes, a label of ours does not
    called = {"on": {"workflow_call": {"inputs": {"runners": {"default": '["ubuntu-24.04"]'}}}},
              "jobs": {"w": {"runs-on": "${{ matrix.runner }}", "strategy": {"matrix": {"runner": "${{ fromJSON(inputs.runners) }}"}}}}}
    probe2 = {"p.yml": called}
    assert reach("a.yml", {"jobs": {"c": {"uses": "./.github/workflows/p.yml", "with": {"runners": '["ubuntu-24.04", "windows-latest"]'}}}}, docs=probe2) == []
    assert reach("a.yml", {"jobs": {"c": {"uses": "./.github/workflows/p.yml", "with": {"runners": '["ubicloud-premium-30-ubuntu-2404"]'}}}}, docs=probe2) == ["p.yml: w"]


def test_every_python_script_exists_and_starts_without_the_tree():
    for rel in referenced(".py"):
        # Nothing written beside the script: a .pyc in the series is not in its MANIFEST.
        done = subprocess.run([sys.executable, "-B", str(ROOT / rel), "--help"], capture_output=True, text=True)
        assert done.returncode == 0, "%s: %s" % (rel, done.stderr)
