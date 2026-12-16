#!/usr/bin/env python3
"""What a run of release.yml or republish.yml is, and what comes out of it.

The ONE place that knows. Every job reads the plan's outputs instead of
deciding again from the event and the inputs.

  candidate  a manual run that builds and gates and publishes NOTHING: no
             seal, no draft, no tag. It has no release tag, and one given to
             it is refused rather than ignored. Its archives are the run's
             `asset-*` artifacts; if they are the ones to ship, republish.yml
             publishes them from this run's id, without a rebuild. The gate
             seals the binary with a LOCAL seal named `firefox-N-candidate`, N
             being the engine this candidate would become: the last published
             `firefox-N` plus one (`--last-release`, read from the tags by the
             workflow). The wrapper's tests ask the engine's number (a property of
             the UDP line is for firefox-63 or later), and a tag with no number
             (`local`) does not say which engine it is: they fail on it.
  release    a manual run with kind=release, or a republish: the seal and the
             DRAFT under a `firefox-N` tag, the tag checked here before any build
             starts.
  red-on-old a manual run on a never-merged `latitude/*-red-on-old` branch (the old code of a fix, plus the test that must be red on it): it
             builds the engine from that branch and runs ONLY the gtests the run names (`gtest_filter`, no default), so that the run proves
             them red on the old code. It publishes nothing and has no seal, no tag, no gate and no reuse: a release tag, a publish request or
             `stop_after` given to it is refused, and so is any other branch. The plan records the commit of the series it built
             (`series_commit`) and the filter in release-plan.json, which a registry tool reads with the run's gtest reports.

A candidate can stop early (`stop_after=objects`): the compile-only run. It builds the objects of every
directory the series touches (scripts/ci/objects_first.py) and stops there: no link, no package, no gtest
run, no gate. Only a candidate by hand, on a `latitude/*` branch (the branches the proofs run on); the
plan refuses it anywhere else, and it turns the gtests off, as a run that does not link has none to run. Every other run, a candidate or a release, runs its gtests: no input
asks for them or turns them off (the binary a release ships is the binary whose gtests ran).

The compile cache (`compile_cache`) is decided here too, for the same reason.
Every run compiles through sccache with GitHub's Actions cache behind it, so a
run after a fix recompiles only what the fix touched instead of the whole tree
(a cold leg is 1-2 hours; a port to a new Firefox needs many runs). Releases too,
since 2026-11-03: the cache's keys are the hash of the
preprocessed source, the arguments and the compiler. `--compile-cache off` asks
for a cold build.

Who compiles is no choice: the two legs, Linux and Windows x86_64, on a build node,
every run, candidates and releases alike (scripts/ci/latitude_node.py); gates and tests
always on GitHub. No linux-arm64 from firefox-56 on, and which
legs a run builds is no choice either: always both. So the plan has no say.

Where a run starts from is checked here too (`--ref-type`, release.yml's own). An
actions/cache entry belongs to its ref, and a run reads only its own ref's and the
default branch's: what a run from a tag saves, nothing after it can read. So no build
runs from a tag, and a release is dispatched from main, where every later run finds
its cache.

Why a plan and not a convention. Until 2026-10-17 a manual run decided only at
its END what it was: a candidate dispatched with a release_tag that was not
`firefox-N` built three legs and passed three gates in about two hours, then
died in publish-draft-release on make_seal.py's tag check, so every candidate
run finished "failure" by construction (twice in two days, for B322). A red
that is always there stops being read. The tag rule itself stays make_seal.py's
(`check_release_tag`): this file asks it, it does not repeat it.

    python3 scripts/release_plan.py --event <event> --kind <kind> \\
        --release-tag <tag> --ref-name <ref> [--compile-cache disk|off] \\
        [--ref-type branch|tag]

prints the outputs as `key=value` lines for $GITHUB_OUTPUT, or exits 1 naming
what is wrong. Its known-bad inputs: scripts/test_release_plan.py.

The core a run uses (ci-05). The engine, the core and the wrapper of a run are one set that pins itself: the wrapper at wrapper_ref pins
`invisible_core==X.Y.Z` in its pyproject.toml, and the core must be that one. Every event and kind: an empty core_ref is `v<X.Y.Z>`, the release
tag of the core the wrapper pins (the tag must exist); a given core_ref is read for the version it BUILDS (the core's own formula, below) and kept
only when that is X.Y.Z, else the plan stops naming both versions. No path falls back to `main`: a push to main ran the wrapper's main (pinned
invisible_core==68.80.0) against the core's main (69.82.0) and every wrapper e2e leg died at import ("invisible-core version mismatch", run
45348928499). A pin that cannot be read, is not exactly one `invisible_core==X.Y.Z`, whose tag is missing, or a core whose version cannot be read
or does not follow the formula is a refused plan, never a guess. The core's version at a ref is `<N>.<CORE_REVISION>.0`: N from the `tag`
(`firefox-N`) of src/invisible_core/seal.json, CORE_REVISION the one `CORE_REVISION = <int>` line of src/invisible_core/_version.py, which must
still carry the derivation from the seal (`core_version_at`). The reading is the caller's (injected into plan()): the decision stays pure and is
tested offline. The refs are resolved once the inputs themselves are valid, still before any build. A ref that names a commit is its full
lower-case 40-hex sha (`check_ref`, asked by `plan` and by `resolve_core_ref`, so every path that reads core_ref and wrapper_ref asks it: the plan's
command line, `--resolve-core-ref`, release.yml and republish.yml): a short sha (7 to 39 hex digits) is ambiguous and resolves to another commit as the
repository grows, and an upper-case one is not the name Git prints; anything else must resolve, by `git ls-remote`, as exactly one branch or tag of its repository (core_ref
in oss-invisible/core, wrapper_ref in oss-invisible/playwright), asked by the plan before anything fetches (an actions/checkout reads a name that is neither as a branch,
and the run then fails far from its cause) and by `--resolve-core-ref`; the runner of ls-remote is injected into the plan (`ref_lister`). `python3 scripts/release_plan.py
--resolve-core-ref --wrapper-ref <ref> [--core-ref <ref>]` prints `core_ref=<resolved>` for another workflow, or `PLAN REFUSED: ...` and exit 1.
A candidate also asks that the core be of an engine no older than the last published firefox-N (`oldest_engine`, the N of the pin X.Y.Z is X): the
candidate builds an engine at or after firefox-N, and that engine refuses every launch through the core of an older one, which declares none of its new
prefs. Run 47585975008, the push to main that merged firefox-72, paired it with the wrapper's main of that moment (pin 71.85.0) and died in every one of
its legs; the plan now stops it before any build, saying the set is whole once the wrapper of firefox-N is released.

The wrapper a run uses (the same rule for the commit). wrapper_ref is a branch, a tag or a sha, and a branch moves between the plan and the job that
checks it out. The plan resolves it ONCE, through the GitHub API (`github_wrapper_commit`: the commit of oss-invisible/playwright that the ref names),
to the 40-hex commit and prints `wrapper_commit=<40-hex>`; the pin of the core is read at that commit, and the jobs that serve the run (the gate, the
publish) check the wrapper out at the commit, so what runs is what the run records (release.yml uploads it in the artifact `release-plan`). A ref that
names no commit, or an answer that is not a full lower-case sha, is a refused plan.
"""
from __future__ import annotations

import argparse
import fnmatch
import json
import re
import subprocess
import sys
from pathlib import Path
from typing import Callable
from urllib.parse import quote

sys.path.insert(0, str(Path(__file__).resolve().parent))

from make_seal import SealBuildError, check_release_tag  # noqa: E402

sys.path.append(str(Path(__file__).resolve().parent / "ci"))   # last: a module of scripts/ci never shadows another one

import gtest_suites as suites_json  # noqa: E402

RED_ON_OLD = "red-on-old"
KINDS = ("candidate", "release", RED_ON_OLD)
# The only branches a red-on-old run starts from: the never-merged ones a regression row names (a name between the two parts).
RED_ON_OLD_BRANCH = "latitude/*-red-on-old"
# A candidate's seal tag: the number of the engine it would become, then "-candidate". It is not a release tag
# (the core reads it as a local seal), and the wrapper's tests read the number from it.
CANDIDATE_SEAL_TAG = "firefox-{n}-candidate"
# What the compile_cache output can say. "disk" is sccache over a disk folder that actions/cache saves and restores; "off" is a cold build. Anything else is
# refused; `gha`, the old name of "disk" (it was never sccache's gha backend, which is forbidden), is refused naming the new one.
COMPILE_CACHES = ("disk", "off")
OLD_COMPILE_CACHE = {"gha": "disk"}
# The only branch a release's cache is readable from afterwards.
RELEASE_BRANCH = "main"
# The events that run a candidate by themselves, from main: a push
# to main and the weekly timer. They keep main's compile cache warm (GitHub keeps a
# cache per branch and drops it after seven days unused; a cold release was 75 min
# against 43 warm, measured 2026-11-07).
AUTOMATIC_EVENTS = ("push", "schedule")
# What an automatic candidate runs, and what a run by hand runs when its input is empty: every suite of the series' tools/gtest-suites.json
# (`suites_json.default_filter`, scripts/ci/gtest_suites.py), given to the plan as `gtest_suites` and written nowhere else.
DEFAULT_REF = "main"
# Where the wrapper's pin is read and the core's tags are looked up (the same repositories gate.yml checks out and installs).
WRAPPER_REPOSITORY = "oss-invisible/playwright"
CORE_REPOSITORY = "oss-invisible/core"
# The one quoted requirement string that names the core in the wrapper's pyproject.toml, either spelling.
CORE_REQUIREMENT = re.compile(r"""["']\s*(invisible[-_.]core(?![\w-])[^"']*)["']""", re.IGNORECASE)
CORE_PIN = re.compile(r"""invisible[-_.]core\s*==\s*([0-9]+\.[0-9]+\.[0-9]+)\s*(?:;[^"']*)?""", re.IGNORECASE)
# The core's own version formula, in src/invisible_core/_version.py (the one the release tooling uses): the lines that must be there, and the
# one hand-edited number.
CORE_VERSION_PY = "src/invisible_core/_version.py"
CORE_SEAL_JSON = "src/invisible_core/seal.json"
CORE_VERSION_DERIVATION = "__version__ = f\"{int(_seal['tag'].split('-')[1])}.{CORE_REVISION}.0\""
CORE_VERSION_SEAL_READ = 'pathlib.Path(__file__).with_name("seal.json")'
CORE_REVISION_LINE = re.compile(r"^CORE_REVISION = ([0-9]+)[ \t]*$", re.MULTILINE)
CORE_REVISION_ANY = re.compile(r"^\s*CORE_REVISION\s*[:=]", re.MULTILINE)
SEAL_TAG = re.compile(r"firefox-([0-9]+)")
# What `stop_after` can say: nothing (the whole run), or the objects of the touched directories.
STOP_AFTERS = ("", "objects")
# The only branches a compile-only run starts from: the ones the proofs run on.
STOP_AFTER_BRANCH_PREFIX = "latitude/"


class PlanError(ValueError):
    pass


SHORT_SHA = re.compile(r"[0-9a-fA-F]{7,39}")
FULL_SHA_ANY_CASE = re.compile(r"[0-9a-fA-F]{40}")
FULL_SHA = re.compile(r"[0-9a-f]{40}")


#: What the refs are looked up in: core_ref in the core, wrapper_ref in the wrapper.
REF_REPOSITORY = {"core_ref": CORE_REPOSITORY, "wrapper_ref": WRAPPER_REPOSITORY}
#: The runner of `git ls-remote`: (repository, ref patterns) -> its stdout. Injected into the plan, so the tests never reach the network.
LsRemote = Callable[..., str]


def check_ref(name: str, value: str, ls_remote: LsRemote | None = None) -> None:
    """core_ref and wrapper_ref (`name`) name a branch, a tag or a commit. A commit is named by its full lower-case 40-hex sha: a short sha
    (hex digits only, 7 to 39 of them) is ambiguous and resolves to another commit as the repository grows, and an upper-case 40-hex is not the
    sha Git prints; both raise PlanError. An empty value (core_ref's default) passes.

    Anything else must RESOLVE, by `ls_remote`, as exactly one branch or tag of its repository (core_ref: oss-invisible/core, wrapper_ref:
    oss-invisible/playwright): actions/checkout reads a name that is neither as a branch, and the run fails far from its cause. Without `ls_remote`
    only the shape of the value is judged (the callers that run after the plan)."""
    if SHORT_SHA.fullmatch(value):
        raise PlanError(f"{name} {value!r} is a short sha ({len(value)} hex digits): a commit is named by its full 40-hex sha "
                        f"(a short one is ambiguous and resolves to another commit over time); give the 40-hex sha, a branch or a tag")
    if FULL_SHA_ANY_CASE.fullmatch(value) and value != value.lower():
        raise PlanError(f"{name} {value!r} has upper-case digits: a commit is named by its full 40-hex sha, lower-case as git prints it "
                        f"(lower-case 40-hex)")
    if ls_remote is None or not value or FULL_SHA.fullmatch(value):
        return
    repository = REF_REPOSITORY[name]
    heads, tags = f"refs/heads/{value}", f"refs/tags/{value}"
    try:
        listed = ls_remote(repository, heads, tags)
    except PlanError:
        raise
    except Exception as exc:  # a runner's own failure is a refusal, not a guess
        raise PlanError(f"{name} {value!r} cannot be looked up in {repository}: {exc}") from None
    # `ls-remote` takes its patterns as globs: only the line that names the value exactly is the value's.
    found = [line.split("\t")[-1].strip() for line in listed.splitlines() if line.strip()]
    found = [ref for ref in found if ref in (heads, tags)]
    if not found:
        raise PlanError(f"{name} {value!r} is not a branch or a tag of {repository} (git ls-remote finds neither {heads} nor {tags}): "
                        f"give the full lower-case 40-hex sha, or the name of an existing branch or tag of {repository}")
    if len(found) > 1:
        raise PlanError(f"{name} {value!r} is both a branch and a tag of {repository}: a checkout would read it as one of them. "
                        f"Give the full lower-case 40-hex sha, or a name that is only one")


def github_ls_remote(repository: str, *refs: str) -> str:
    """`git ls-remote --refs https://github.com/<repository> <refs>`: the stdout (one line per ref that matches; --refs drops the peeled line
    of an annotated tag, so a tag is one line); a git that fails is a PlanError, not an absent ref."""
    done = subprocess.run(["git", "ls-remote", "--refs", f"https://github.com/{repository}", *refs], capture_output=True, text=True, timeout=120)
    if done.returncode != 0:
        raise PlanError(f"the refs of {repository} cannot be read: {done.stderr.strip() or done.returncode}")
    return done.stdout


def core_pin(pyproject: str) -> str:
    """The version X.Y.Z the wrapper's pyproject.toml pins, from its one `invisible_core==X.Y.Z` (or `invisible-core==X.Y.Z`) requirement."""
    found = [m.group(1).strip() for m in CORE_REQUIREMENT.finditer(pyproject)]
    if len(found) != 1:
        raise PlanError(f"the wrapper's pyproject.toml must name the core in exactly one requirement (invisible_core==X.Y.Z), found {len(found)}"
                        + (": " + ", ".join(repr(f) for f in found) if found else ""))
    match = CORE_PIN.fullmatch(found[0])
    if not match:
        raise PlanError(f"the wrapper's requirement on the core is not an exact X.Y.Z pin (invisible_core==X.Y.Z): {found[0]!r}")
    return match.group(1)


def core_version_at(ref: str, read_core_file: Callable[[str, str], str]) -> str:
    """The version `<N>.<CORE_REVISION>.0` the core at `ref` builds, by the core's own formula; PlanError when a file cannot be read or does not match."""
    try:
        version_py = read_core_file(ref, CORE_VERSION_PY)
        seal_text = read_core_file(ref, CORE_SEAL_JSON)
    except PlanError:
        raise
    except Exception as exc:  # a reader's own failure is a refusal, not a guess
        raise PlanError(f"the version of {CORE_REPOSITORY} at {ref!r} cannot be read: {exc}") from None
    where = f"{CORE_REPOSITORY} at {ref!r}"
    if CORE_VERSION_DERIVATION not in version_py or CORE_VERSION_SEAL_READ not in version_py:
        raise PlanError(f"{CORE_VERSION_PY} of {where} does not derive the version from seal.json and CORE_REVISION as expected: no version to compare")
    revisions = CORE_REVISION_LINE.findall(version_py)
    mentions = len(CORE_REVISION_ANY.findall(version_py))
    if len(revisions) != 1 or mentions != 1:
        raise PlanError(f"{CORE_VERSION_PY} of {where} must have exactly one `CORE_REVISION = <int>` line, found {mentions}")
    try:
        tag = json.loads(seal_text)["tag"]
    except (ValueError, KeyError, TypeError):
        raise PlanError(f"{CORE_SEAL_JSON} of {where} is not JSON with a `tag`") from None
    match = SEAL_TAG.fullmatch(tag) if isinstance(tag, str) else None
    if not match:
        raise PlanError(f"the tag in {CORE_SEAL_JSON} of {where} is not firefox-N: {tag!r}")
    return f"{int(match.group(1))}.{int(revisions[0])}.0"


def resolve_core_ref(wrapper_ref: str, core_ref: str, read_pyproject: Callable[[str], str], tag_exists: Callable[[str], bool],
                     read_core_file: Callable[[str, str], str], oldest_engine: int = 0) -> str:
    """The core a run uses: `v<pin>` when core_ref is empty (the tag must exist in the core), the given core_ref when it builds the version the
    wrapper at wrapper_ref pins; PlanError otherwise, naming both versions. Never `main` by default. oldest_engine (a candidate's: the last
    published N) refuses a pin of an older engine (the top of this file says why)."""
    check_ref("wrapper_ref", wrapper_ref)
    check_ref("core_ref", core_ref)
    pin = core_pin(read_pyproject(wrapper_ref))
    engine = int(pin.split(".")[0])
    if engine < oldest_engine:
        raise PlanError(f"the wrapper at {wrapper_ref} pins invisible_core {pin}, the core of firefox-{engine}, and firefox-{oldest_engine} is "
                        f"already published: an engine from firefox-{oldest_engine} on refuses every launch through the core of an older one, "
                        f"which declares none of its new prefs. The set is whole once the wrapper of firefox-{oldest_engine} "
                        f"is released: run the candidate then, or give the core_ref and wrapper_ref of one set")
    if not core_ref:
        tag = "v" + pin
        if not tag_exists(tag):
            raise PlanError(f"the wrapper at {wrapper_ref!r} pins the core {pin}, and {CORE_REPOSITORY} has no tag {tag}: "
                            f"no core to test it with (the plan does not fall back to {DEFAULT_REF})")
        return tag
    built = core_version_at(core_ref, read_core_file)
    if built != pin:
        raise PlanError(f"the wrapper at {wrapper_ref} pins invisible_core {pin}; core_ref {core_ref} builds {built}: "
                        f"one run is one set, so the wrapper and the core must agree (leave core_ref empty for v{pin})")
    return core_ref


def _github_contents(repository: str, path: str, ref: str) -> str:
    """A file of a repository at `ref` (a branch, a tag or a commit), from the contents API; GH_TOKEN is the runner's."""
    done = subprocess.run(["gh", "api", "-X", "GET", "-H", "Accept: application/vnd.github.raw+json", f"repos/{repository}/contents/{path}",
                           "-f", f"ref={ref}"], capture_output=True, text=True, timeout=120)
    if done.returncode != 0:
        raise PlanError(f"{path} of {repository} at {ref!r} cannot be read: {done.stderr.strip() or done.returncode}")
    return done.stdout


def github_pyproject(ref: str) -> str:
    """pyproject.toml of the wrapper at `ref`."""
    return _github_contents(WRAPPER_REPOSITORY, "pyproject.toml", ref)


def github_core_file(ref: str, path: str) -> str:
    """`path` of the core at `ref`."""
    return _github_contents(CORE_REPOSITORY, path, ref)


def github_tag_exists(tag: str) -> bool:
    """Is `tag` a tag of the (public) core repository? A lookup that fails is a PlanError, not an absent tag."""
    done = subprocess.run(["git", "ls-remote", "--tags", "--refs", f"https://github.com/{CORE_REPOSITORY}", f"refs/tags/{tag}"],
                          capture_output=True, text=True, timeout=120)
    if done.returncode != 0:
        raise PlanError(f"the tags of {CORE_REPOSITORY} cannot be read: {done.stderr.strip() or done.returncode}")
    return any(line.split("\t")[-1:] == [f"refs/tags/{tag}"] for line in done.stdout.splitlines())


def resolve_wrapper_commit(wrapper_ref: str, read_commit: Callable[[str], str]) -> str:
    """The 40-hex commit `wrapper_ref` (a branch, a tag or a sha) names, by `read_commit` (the API, injected: the decision stays pure); PlanError when the ref
    names none or the answer is not a full lower-case sha."""
    check_ref("wrapper_ref", wrapper_ref)
    try:
        found = read_commit(wrapper_ref)
    except PlanError:
        raise
    except Exception as exc:  # a reader's own failure is a refusal, not a guess
        raise PlanError(f"the commit of {WRAPPER_REPOSITORY} at {wrapper_ref!r} cannot be read: {exc}") from None
    found = (found or "").strip()
    if not FULL_SHA.fullmatch(found):
        raise PlanError(f"{WRAPPER_REPOSITORY} at {wrapper_ref!r} did not resolve to a full 40-hex commit (got {found!r})")
    return found


def github_wrapper_commit(ref: str) -> str:
    """The commit of the wrapper at `ref` (branch, tag or sha), from the commits API in its sha form; GH_TOKEN is the runner's."""
    done = subprocess.run(["gh", "api", "-X", "GET", "-H", "Accept: application/vnd.github.sha", f"repos/{WRAPPER_REPOSITORY}/commits/{quote(ref, safe='/')}"],
                          capture_output=True, text=True, timeout=120)
    if done.returncode != 0:
        raise PlanError(f"the commit of {WRAPPER_REPOSITORY} at {ref!r} cannot be read: {done.stderr.strip() or done.returncode}")
    return done.stdout


def github_resolve(wrapper_ref: str, core_ref: str, oldest_engine: int = 0) -> str:
    """resolve_core_ref with the real readers (the API and the tags)."""
    return resolve_core_ref(wrapper_ref, core_ref, github_pyproject, github_tag_exists, github_core_file, oldest_engine=oldest_engine)


def red_on_old_branch(ref_name: str) -> bool:
    """Whether `ref_name` is a `latitude/<name>-red-on-old` branch."""
    return fnmatch.fnmatchcase(ref_name, RED_ON_OLD_BRANCH) and len(ref_name) > len(RED_ON_OLD_BRANCH) - 1


def red_on_old(ref_name: str, ref_type: str, release_tag: str, publish: str, stop_after: str, gtest_filter: str,
               compile_cache: str, common: dict[str, str], refs: Callable[[], dict[str, str]], default_filter: str) -> dict[str, str]:
    """The plan of kind=red-on-old (only a run by hand gets here): the branch, the inputs it refuses, the gtests it must name."""
    if ref_type != "branch" or not red_on_old_branch(ref_name):
        raise PlanError(f"kind={RED_ON_OLD} runs from a {RED_ON_OLD_BRANCH} branch, never from {ref_name!r} ({ref_type or 'no ref type'})")
    if release_tag:
        raise PlanError(f"kind={RED_ON_OLD} publishes nothing, so it takes no release tag (got {release_tag!r})")
    if publish and publish != "false":
        raise PlanError(f"kind={RED_ON_OLD} publishes nothing and has no release step (publish={publish!r})")
    if stop_after:
        raise PlanError(f"kind={RED_ON_OLD} runs the gtests, which need the link: it takes no stop_after (got {stop_after!r})")
    if not gtest_filter or gtest_filter == default_filter:
        raise PlanError(f"kind={RED_ON_OLD} runs only the gtests a regression row names: gtest_filter is required, and the default list is not a row")
    if compile_cache in OLD_COMPILE_CACHE:
        raise PlanError(f"compile_cache {compile_cache!r} is now called {OLD_COMPILE_CACHE[compile_cache]!r}: ask for {OLD_COMPILE_CACHE[compile_cache]!r} or 'off'")
    if compile_cache and compile_cache not in COMPILE_CACHES:
        raise PlanError(f"compile_cache must be one of {', '.join(COMPILE_CACHES)}, got {compile_cache!r}")
    return {"kind": RED_ON_OLD, "tag": "", "num": "", "prevtag": "", "seal_tag": "", "compile_cache": compile_cache or "disk", "stop_after": "",
            **common, "gtests": "true", **refs()}


def plan_document(outputs: dict[str, str], series_commit: str, run_id: str = "") -> dict:
    """release-plan.json: every output of the plan (the kind, core_ref, wrapper_commit among them), the commit of the series the run builds and, when the
    run gives it, the id of the run: the artifact `release-plan` of every run."""
    document: dict = {**outputs, "series_commit": series_commit}
    if run_id:
        document["run_id"] = int(run_id)
    return document


def red_on_old_branch(ref_name: str) -> bool:
    """Whether `ref_name` is a `latitude/<name>-red-on-old` branch."""
    return fnmatch.fnmatchcase(ref_name, RED_ON_OLD_BRANCH) and len(ref_name) > len(RED_ON_OLD_BRANCH) - 1


def red_on_old(ref_name: str, ref_type: str, release_tag: str, publish: str, stop_after: str, gtest_filter: str,
               compile_cache: str, common: dict[str, str], refs: Callable[[], dict[str, str]], default_filter: str) -> dict[str, str]:
    """The plan of kind=red-on-old (only a run by hand gets here): the branch, the inputs it refuses, the gtests it must name."""
    if ref_type != "branch" or not red_on_old_branch(ref_name):
        raise PlanError(f"kind={RED_ON_OLD} runs from a {RED_ON_OLD_BRANCH} branch, never from {ref_name!r} ({ref_type or 'no ref type'})")
    if release_tag:
        raise PlanError(f"kind={RED_ON_OLD} publishes nothing, so it takes no release tag (got {release_tag!r})")
    if publish and publish != "false":
        raise PlanError(f"kind={RED_ON_OLD} publishes nothing and has no release step (publish={publish!r})")
    if stop_after:
        raise PlanError(f"kind={RED_ON_OLD} runs the gtests, which need the link: it takes no stop_after (got {stop_after!r})")
    if not gtest_filter or gtest_filter == default_filter:
        raise PlanError(f"kind={RED_ON_OLD} runs only the gtests a regression row names: gtest_filter is required, and the default list is not a row")
    if compile_cache in OLD_COMPILE_CACHE:
        raise PlanError(f"compile_cache {compile_cache!r} is now called {OLD_COMPILE_CACHE[compile_cache]!r}: ask for {OLD_COMPILE_CACHE[compile_cache]!r} or 'off'")
    if compile_cache and compile_cache not in COMPILE_CACHES:
        raise PlanError(f"compile_cache must be one of {', '.join(COMPILE_CACHES)}, got {compile_cache!r}")
    return {"kind": RED_ON_OLD, "tag": "", "num": "", "prevtag": "", "seal_tag": "", "compile_cache": compile_cache or "disk", "stop_after": "",
            **common, "gtests": "true", **refs()}


def plan_document(outputs: dict[str, str], series_commit: str, run_id: str = "") -> dict:
    """release-plan.json: every output of the plan (the kind, core_ref, wrapper_commit among them), the commit of the series the run builds and, when the
    run gives it, the id of the run: the artifact `release-plan` of every run."""
    document: dict = {**outputs, "series_commit": series_commit}
    if run_id:
        document["run_id"] = int(run_id)
    return document


def plan(event: str, kind: str, release_tag: str, ref_name: str,
         compile_cache: str = "", ref_type: str = "",
         gtest_filter: str = "", core_ref: str = "", wrapper_ref: str = "",
         last_release: str = "", stop_after: str = "", publish: str = "",
         core_ref_resolver: Callable[[str, str], str] | None = None,
         wrapper_commit_resolver: Callable[[str], str] | None = None,
         ref_lister: LsRemote | None = None,
         gtest_suites: list | None = None) -> dict[str, str]:
    """The outputs of a run, or PlanError.

    compile_cache is the run's request: "" takes the default. ref_type is what the
    run started from; republish.yml builds nothing, passes none and is not asked.
    gtest_filter, core_ref and wrapper_ref are the run's inputs, empty on an
    automatic run: it is a candidate from main with the defaults. The gtests are no input: a candidate or a release that links runs them (gtests=true),
    a candidate that stops after the objects does not (gtests=false); only stop_after decides.
    last_release is the number N of the last published `firefox-N` (the workflow reads
    it from the tags): a candidate is the engine after it. stop_after is "" or "objects":
    only a candidate by hand on a `latitude/*` branch may stop after the objects. publish is a request to publish ("true"): kind=red-on-old refuses it
    (release.yml has no such input, so nothing passes one today).
    core_ref_resolver(wrapper_ref, core_ref) is the core the run uses (`resolve_core_ref`, see the top of this file): `v<pin>` for an empty core_ref,
    the given one when it builds the pinned version, else PlanError. Every event and kind asks it, once the inputs are valid; without it the plan is
    refused, never planned on `main`. A candidate asks it with oldest_engine=<last_release> as well: no core of an engine older than the last
    published one.
    wrapper_commit_resolver(wrapper_ref) is the commit the wrapper_ref names (`resolve_wrapper_commit`, see the top of this file): the output
    `wrapper_commit`, and the commit the core's pin is read at (core_ref_resolver gets the commit as its wrapper_ref). Every event and kind asks
    it, once the inputs are valid; without it the plan is refused.
    ref_lister(repository, *refs) runs `git ls-remote` (`github_ls_remote`): core_ref and wrapper_ref must each be a full 40-hex sha, or resolve through it as
    a branch or a tag of their repository, here, before anything fetches (`check_ref`); without it the plan is refused.
    gtest_suites is the records of the series' tools/gtest-suites.json (`suites_json.load`): the filter of a run that names none is every suite of it, and
    kind=red-on-old refuses that list as a row; without them the plan is refused, it never plans the gtests from a list of its own."""
    if ref_lister is None:
        raise PlanError("a run checks that its core_ref and wrapper_ref resolve, and no way to look them up was given")
    if gtest_suites is None:
        raise PlanError("a run names its gtests from the series' tools/gtest-suites.json, and none was given")
    default_filter = suites_json.default_filter(gtest_suites)
    if event in AUTOMATIC_EVENTS:
        if ref_type != "branch" or ref_name != RELEASE_BRANCH:
            raise PlanError(f"a run by itself is a candidate from the branch {RELEASE_BRANCH}, "
                            f"not from {ref_name!r} ({ref_type or 'no ref type'})")
        if kind or release_tag or compile_cache or stop_after:
            raise PlanError("a run by itself takes no inputs: it is a candidate with the cache")
        kind = "candidate"
    elif event != "workflow_dispatch":
        raise PlanError(f"release runs by hand, from main for a release, or by itself on "
                        f"{' and '.join(AUTOMATIC_EVENTS)} from {RELEASE_BRANCH}, not on {event!r}")
    wrapper_ref = wrapper_ref or DEFAULT_REF
    check_ref("wrapper_ref", wrapper_ref, ref_lister)
    check_ref("core_ref", core_ref, ref_lister)
    def refs(oldest_engine: int | None = None) -> dict[str, str]:
        if wrapper_commit_resolver is None:
            raise PlanError("a run records the commit of its wrapper, and no way to resolve it was given")
        commit = resolve_wrapper_commit(wrapper_ref, wrapper_commit_resolver)
        if core_ref_resolver is None:
            raise PlanError("a run uses the core its wrapper pins, and no way to read the pin was given")
        core = core_ref_resolver(commit, core_ref) if oldest_engine is None else core_ref_resolver(commit, core_ref, oldest_engine=oldest_engine)
        return {"core_ref": core, "wrapper_commit": commit}

    common = {"gtest_filter": gtest_filter or default_filter,
              "wrapper_ref": wrapper_ref}
    if kind not in KINDS:
        raise PlanError(f"kind must be one of {', '.join(KINDS)}, got {kind!r}")
    if kind == RED_ON_OLD:
        return red_on_old(ref_name, ref_type, release_tag, publish, stop_after, gtest_filter, compile_cache, common, refs, default_filter)
    if stop_after not in STOP_AFTERS:
        raise PlanError(f"stop_after must be empty or one of {', '.join(STOP_AFTERS[1:])}, got {stop_after!r}")
    if stop_after:
        if kind != "candidate":
            raise PlanError(f"stop_after={stop_after} is for a candidate: a release is never cut short (kind={kind!r})")
        if ref_type != "branch" or not ref_name.startswith(STOP_AFTER_BRANCH_PREFIX):
            raise PlanError(f"stop_after={stop_after} runs from a {STOP_AFTER_BRANCH_PREFIX}* branch, "
                            f"not from {ref_name!r} ({ref_type or 'no ref type'})")
    # The gtests: every run that links runs them, a release as a candidate, with no input to say otherwise. Nothing links after the objects, so no gtest binary exists to run.
    common["gtests"] = "false" if stop_after else "true"
    if compile_cache in OLD_COMPILE_CACHE:
        raise PlanError(f"compile_cache {compile_cache!r} is now called {OLD_COMPILE_CACHE[compile_cache]!r} (sccache over a disk folder that actions/cache saves and "
                        f"restores; sccache's own gha backend is not used): ask for {OLD_COMPILE_CACHE[compile_cache]!r} or 'off'")
    if compile_cache and compile_cache not in COMPILE_CACHES:
        raise PlanError(f"compile_cache must be one of {', '.join(COMPILE_CACHES)}, "
                        f"got {compile_cache!r}")
    if ref_type == "tag":
        raise PlanError(f"a build from the tag {ref_name!r} would save cache entries nothing can read: "
                        f"dispatch it from a branch, a release from {RELEASE_BRANCH}")
    if kind == "release" and ref_type and ref_name != RELEASE_BRANCH:
        raise PlanError(f"a release is dispatched from {RELEASE_BRANCH}, whose cache every later run reads, "
                        f"not from {ref_name!r}")
    if kind == "candidate":
        if release_tag:
            raise PlanError(
                f"a candidate publishes nothing, so it takes no release tag (got "
                f"{release_tag!r}). To publish a draft from this run set kind=release; "
                f"to publish a candidate's archives later, run republish.yml with its "
                f"run id.")
        if not re.fullmatch(r"[0-9]+", last_release):
            raise PlanError(f"a candidate is sealed firefox-N-candidate, N being the engine after the last published "
                            f"release: the number of the last release is needed (got {last_release!r})")
        common.update(refs(int(last_release)))
        return {"kind": "candidate", "tag": "", "num": "", "prevtag": "",
                "seal_tag": CANDIDATE_SEAL_TAG.format(n=int(last_release) + 1),
                "compile_cache": compile_cache or "disk", "stop_after": stop_after, **common}
    try:
        n = check_release_tag(release_tag)
    except SealBuildError as exc:
        raise PlanError(f"a release needs a firefox-N tag: {exc}") from None
    common.update(refs())
    return {"kind": "release", "tag": release_tag, "num": str(n),
            "prevtag": f"firefox-{n - 1}" if n > 0 else "", "seal_tag": release_tag,
            "compile_cache": compile_cache or "disk", "stop_after": "", **common}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="what a release run is")
    ap.add_argument("--event", default="")
    ap.add_argument("--kind", default="")
    ap.add_argument("--release-tag", default="")
    ap.add_argument("--ref-name", default="")
    ap.add_argument("--compile-cache", default="")
    ap.add_argument("--ref-type", default="")
    ap.add_argument("--gtest-filter", default="")
    ap.add_argument("--core-ref", default="")
    ap.add_argument("--wrapper-ref", default="")
    ap.add_argument("--stop-after", default="", help="objects: a compile-only candidate on a latitude/* branch")
    ap.add_argument("--publish", default="", help="a request to publish: kind=red-on-old refuses it")
    ap.add_argument("--series-commit", default="", help="the commit of the series this run builds, for --plan-json")
    ap.add_argument("--run-id", default="", help="the id of the run, for --plan-json")
    ap.add_argument("--plan-json", default="", help="also write release-plan.json (the outputs and series_commit) to this path")
    ap.add_argument("--last-release", default="", help="N of the last published firefox-N tag (a candidate is N+1)")
    ap.add_argument("--gtest-suites", default="", help="the series' tools/gtest-suites.json: the gtests of a run that names none are every suite of it (required for a plan)")
    ap.add_argument("--resolve-core-ref", action="store_true",
                    help="print core_ref=<the core to use> for --wrapper-ref [--core-ref] and nothing else (no other input needed)")
    a = ap.parse_args(argv)
    if a.resolve_core_ref:
        try:
            wrapper_ref, core_ref = a.wrapper_ref.strip() or DEFAULT_REF, a.core_ref.strip()
            check_ref("wrapper_ref", wrapper_ref, github_ls_remote)
            check_ref("core_ref", core_ref, github_ls_remote)
            print(f"core_ref={github_resolve(wrapper_ref, core_ref)}")
        except PlanError as exc:
            print(f"PLAN REFUSED: {exc}", file=sys.stderr)
            return 1
        return 0
    if not a.event:
        ap.error("--event is required (or --resolve-core-ref)")
    try:
        suites = suites_json.load(a.gtest_suites.strip()) if a.gtest_suites.strip() else None
    except suites_json.Unavailable as exc:
        print(f"PLAN REFUSED: {exc}", file=sys.stderr)
        return 1
    try:
        outputs = plan(a.event, a.kind, a.release_tag.strip(), a.ref_name,
                       a.compile_cache.strip(), a.ref_type.strip(),
                       a.gtest_filter.strip(), a.core_ref.strip(), a.wrapper_ref.strip(),
                       a.last_release.strip(), a.stop_after.strip(), a.publish.strip(),
                       core_ref_resolver=github_resolve, wrapper_commit_resolver=github_wrapper_commit,
                       ref_lister=github_ls_remote, gtest_suites=suites)
    except PlanError as exc:
        print(f"PLAN REFUSED: {exc}", file=sys.stderr)
        return 1
    if a.plan_json:
        Path(a.plan_json).write_text(json.dumps(plan_document(outputs, a.series_commit.strip(), a.run_id.strip()), indent=1, sort_keys=True) + "\n", encoding="utf-8")
    for key, value in outputs.items():
        print(f"{key}={value}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
