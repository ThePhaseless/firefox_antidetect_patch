#!/usr/bin/env python3
"""release_plan.py, driven against the inputs it exists to refuse.

The plan decides before any build what a run is. These are the runs it must
refuse, each one a real way to get it wrong, and the runs it must accept:

  known-bad
    1. a candidate given a release tag - the old habit of naming a candidate
       `firefox-N` or `firefox-N-candidate-x`, which either collided with the
       real draft or died at the seal two hours later;
    2. a release by hand whose tag is not firefox-N (`firefox-49-candidate-b322`,
       the run that died at the seal twice);
    3. a release by hand with no tag at all;
    4. a pushed tag, any tag: the trigger is gone, and what a run from a tag saves
       nothing after it can read;
    5. a kind nobody declared;
    6. an event that is not a run by hand;
    7. a build dispatched from a tag ref, and a release from any branch but main;
    8. a compile cache nobody declared;
    8b. --builder: there is no such choice any more.
  known-good
    9. a candidate: nothing published, the gate's seal LOCAL and numbered
       (firefox-N-candidate, N the last release plus one), the cache on;
   10. a candidate with the cache off, a cold build;
   11. a release by hand: tag, number, previous tag, the seal under the tag,
       the cache on;
   12. a release by hand that asks for the cache off, or for it by name;
   13. a release from main, a candidate from a branch; republish.yml passes no ref
       type and is not asked.
  stop_after (the compile-only candidate: build the touched directories' objects and stop)
   14. refused: for a release, from main, from another branch, from a tag, with no ref
       type, by a push or the timer, and with a value nobody declared;
   15. accepted: a candidate by hand on a latitude/* branch, with the gtests off (nothing links,
       so none can run); the other plans carry stop_after empty.
  the gtests (no input: the kind decides)
   15b. every run that links has gtests=true: a candidate by hand, on a push and on the timer, and a release, with no way to turn them off: the plan takes no `gtests`
       argument, the command line refuses `--gtests`; only a compile-only candidate has gtests=false.
  the core of every run (ci-05: the wrapper's pin and the core are one set; the resolved core_ref is `v<pin>`, or the plan stops naming both versions)
   16. accepted: an empty core_ref is `v<the version the wrapper at wrapper_ref pins>` for every event and kind (either spelling of the
       requirement, read at wrapper_ref); a given core_ref that builds the pinned version is kept;
       refused: a given core_ref that builds another version (the case the old plan accepted: it kept any given ref unchecked), no pin, two pins,
       a pin that is not X.Y.Z, a tag the core does not have, a pin or a core file that cannot be read, a core whose _version.py lacks the
       derivation or has no (or two) CORE_REVISION lines, a seal tag that is not firefox-N, no way to read at all.
   16b. the refs themselves: a commit is named by its full lower-case 40-hex sha (`check_ref`, every path that reads core_ref and wrapper_ref): a
       short sha (7 to 39 hex digits) is refused for both inputs, naming the input and saying "a commit is named by its full 40-hex sha"; a 40-hex
       sha with an upper-case digit is refused ("lower-case 40-hex"); a 40-hex sha, a branch and a tag are accepted.
   16c. the refs resolve (`check_ref` with the injected `git ls-remote`, in the plan before anything fetches): a core_ref or wrapper_ref that is not a full
       lower-case 40-hex sha is refused unless it is exactly one branch or tag of its repository (oss-invisible/core, oss-invisible/playwright), naming the value, the
       repository and what to give instead; a name that is neither, one that is both, a glob that only matches, and a lookup that fails are refused; a plan with no way
       to look refs up is refused; an empty core_ref and a 40-hex sha ask nothing.
   16d. the gtests of a run come from ONE list, the series' tools/gtest-suites.json (`--gtest-suites`, `gtest_suites` of the plan): a run that names no filter gets every
       suite of it (`Name.*`), a suite added to the file is in the filter with no other change, a filter the run names is kept as it is, kind=red-on-old refuses
       the list as a row, and a plan with no list, a missing file or a file that is not the series' array is refused.
   16e. a candidate's core is of an engine no older than the last published one (run 47585975008: the push that merged firefox-72 tested it with
       the wrapper's main pinning 71.85.0, and the engine refused every launch): refused for a push, the timer and a candidate by hand when the pin's
       engine is older than last_release, naming both engines; accepted when it is the same or newer; a release is not asked.
   17. the command line: `--resolve-core-ref --wrapper-ref <ref> [--core-ref <ref>]` prints `core_ref=<resolved>` and nothing else, or exits 1
       with `PLAN REFUSED:`; the plan's own command line asks the same resolver.
  kind=red-on-old (a never-merged latitude/*-red-on-old branch is built and only the gtests of the run are run, to prove them red on the old code)
   18. refused: any branch that is not latitude/<name>-red-on-old (main, another latitude branch, a name with nothing between, a tag, no ref type, another event), a
       release_tag, a publish request, a stop_after, and a gtest_filter that is missing or is the default list (no default: the run names the tests of its row);
       accepted: latitude/e72-red-on-old with its filter, a plan with no seal, no tag and the gtests on, and release-plan.json (the outputs and `series_commit`,
       with `gtest_filter`), also from the command line, where a refusal is `PLAN REFUSED:` and exit 1.

Run it directly, like test_make_seal.py: `python3 scripts/test_release_plan.py`.
"""
from __future__ import annotations

import builtins
import fnmatch
import hashlib
import io
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import release_plan as p  # noqa: E402

REFUSED = [
    ("a candidate given a release tag", ("workflow_dispatch", "candidate", "firefox-49", "x")),
    ("a candidate given a candidate's name",
     ("workflow_dispatch", "candidate", "firefox-49-candidate-b322", "x")),
    ("a release whose tag is not firefox-N",
     ("workflow_dispatch", "release", "firefox-49-candidate-b322", "x")),
    ("a release with no tag", ("workflow_dispatch", "release", "", "x")),
    ("a pushed tag that is not firefox-N", ("push", "", "", "firefox-49-rc")),
    ("a pushed firefox-N tag: its cache entries nothing could read", ("push", "", "", "firefox-50")),
    ("a candidate dispatched from a tag", ("workflow_dispatch", "candidate", "", "firefox-50", "", "tag")),
    ("a release dispatched from a tag", ("workflow_dispatch", "release", "firefox-50", "firefox-50", "", "tag")),
    ("a release dispatched from another branch", ("workflow_dispatch", "release", "firefox-50", "latitude/executor", "", "branch")),
    ("an undeclared kind", ("workflow_dispatch", "nightly", "", "x")),
    ("an empty kind by hand", ("workflow_dispatch", "", "", "x")),
    ("another event", ("pull_request", "release", "firefox-49", "x")),
    ("an undeclared compile cache", ("workflow_dispatch", "candidate", "", "x", "on")),
    ("the old name of the disk cache, `gha`", ("workflow_dispatch", "candidate", "", "x", "gha")),
    # by itself: only from the branch main, and with no inputs
    ("a push to another branch", ("push", "", "", "latitude/executor", "", "branch")),
    ("a timer on another branch", ("schedule", "", "", "next/firefox-57", "", "branch")),
    ("a push to main that names a kind", ("push", "release", "", "main", "", "branch")),
    ("a push to main that asks for a cold build", ("push", "", "", "main", "off", "branch")),
]

#: A full sha as git prints it, and the spellings of it that are not a name of a commit.
SHA40 = "0123456789abcdef0123456789abcdef01234567"
SHORT_SHAS = {"7 hex digits": SHA40[:7], "12 hex digits": SHA40[:12], "12 hex digits that look like a real commit": "ce511697fe28", "39 hex digits": SHA40[:39], "7 digits, all of them numbers": "1234567",
              "7 upper-case hex digits": SHA40[:7].upper()}
CAPS_SHAS = {"40 hex digits, all in capitals": SHA40.upper(), "40 hex digits, one in capital": SHA40[:-1] + "A"}

#: The series' tools/gtest-suites.json as the series writes it (a fixture of the same shape): the one list the plan builds its default filter from.
SUITES_FILE = Path(__file__).resolve().parent / "ci" / "testdata" / "gtest-suites.json"
SUITES = p.suites_json.load(SUITES_FILE)
DEFAULT_FILTER = p.suites_json.default_filter(SUITES)

#: The last published release the workflow reads from the tags: a candidate is the engine after it.
LAST_RELEASE = "67"

#: The wrapper's dependencies as pyproject.toml has them, with the one core pin: every run uses that core.
PYPROJECT = 'dependencies = [\n    "playwright==1.49.0",\n    "invisible_core==68.80.0",\n]\n'
CORE_TAGS = {"v68.80.0", "v69.82.0"}

#: The core's _version.py as it is (the derivation from seal.json and the one hand-edited number), and a seal with its tag.
VERSION_PY = ('"""Package version."""\nimport json\nimport pathlib\n\nCORE_REVISION = {rev}\n\n_seal = json.loads(\n'
              '    pathlib.Path(__file__).with_name("seal.json").read_text(encoding="utf-8")\n)\n'
              '__version__ = f"{{int(_seal[\'tag\'].split(\'-\')[1])}}.{{CORE_REVISION}}.0"\n')


def core_files(rev=82, tag="firefox-69"):
    return {p.CORE_VERSION_PY: VERSION_PY.format(rev=rev), p.CORE_SEAL_JSON: json.dumps({"tag": tag, "assets": {}})}


#: What the core has at each ref: the tag of a release is that release; main is ahead of the wrapper's pin.
CORE_AT = {"v68.80.0": core_files(80, "firefox-68"), "v69.82.0": core_files(82, "firefox-69"), "main": core_files(82, "firefox-69"),
           "same-pin-branch": core_files(80, "firefox-68"),
           # refs of every kind that build the pinned version: a full sha, a tag and a branch with dots and a slash
           "0123456789abcdef0123456789abcdef01234567": core_files(80, "firefox-68"), "v70.83.0": core_files(80, "firefox-68"),
           "release/0.60.0-firefox-70": core_files(80, "firefox-68")}


#: The branches and tags each repository has, as `git ls-remote` would list them: a ref that is in neither list does not exist.
REMOTE_REFS = {
    p.CORE_REPOSITORY: {"heads": {"main", "same-pin-branch", "release/0.60.0-firefox-70", "both-ways"}, "tags": {"v68.80.0", "v69.82.0", "v70.83.0", "both-ways"}},
    p.WRAPPER_REPOSITORY: {"heads": {"main", "some-branch", "remove-font-gate", "feature", "same-pin-branch", "release/0.60.0-firefox-70", "both-ways"},
                           "tags": {"v1.2.3", "v70.83.0", "both-ways"}},
}


def fake_ls_remote(repository, *refs):
    """`git ls-remote --refs https://github.com/<repository> <refs>` on text: one `<sha>\t<ref>` line per listed ref that a pattern matches (patterns are globs)."""
    have = REMOTE_REFS[repository]
    listed = [f"refs/heads/{n}" for n in sorted(have["heads"])] + [f"refs/tags/{n}" for n in sorted(have["tags"])]
    return "".join(f"{hashlib.sha1(r.encode()).hexdigest()}\t{r}\n" for r in listed if any(fnmatch.fnmatchcase(r, pattern) for pattern in refs))


def fake_core_file(ref, path):
    try:
        return CORE_AT[ref][path]
    except KeyError:
        raise p.PlanError(f"{path} of the core at {ref!r} cannot be read: not found") from None


def fake_resolve(wrapper_ref, core_ref, **kw):
    """What the plan step does with the API and the tags, on text: the plan's own resolver, offline."""
    return p.resolve_core_ref(wrapper_ref, core_ref, lambda ref: PYPROJECT, lambda tag: tag in CORE_TAGS, fake_core_file, **kw)


def resolve_pinned(engine):
    """fake_resolve where the wrapper pins the core of firefox-<engine>: a candidate refuses a core of a later number than its own."""
    def resolve(wrapper_ref, core_ref, **kw):
        pyproject = PYPROJECT.replace("68.80.0", f"{engine}.80.0")
        return p.resolve_core_ref(wrapper_ref, core_ref, lambda ref: pyproject, lambda tag: True,
                                  lambda ref, path: core_files(80, f"firefox-{engine}")[path], **kw)
    return resolve


def commit_of(ref):
    """The commit a ref names, offline: a full sha is itself, a name is a fixed 40-hex made from it (a branch moves, so the plan must not use the name)."""
    return ref if p.FULL_SHA.fullmatch(ref) else hashlib.sha1(ref.encode()).hexdigest()


def fake_commit(ref):
    """The commits API on text: every ref names a commit but `no-such-ref`."""
    if ref == "no-such-ref":
        raise p.PlanError(f"the commit of {p.WRAPPER_REPOSITORY} at {ref!r} cannot be read: not found")
    return commit_of(ref)


def plan(*args, **kw):
    """p.plan with the offline resolvers: every plan asks the commit of the wrapper, the pin and the core, so every test hands them in."""
    return p.plan(*args, core_ref_resolver=kw.pop("core_ref_resolver", fake_resolve),
                  wrapper_commit_resolver=kw.pop("wrapper_commit_resolver", fake_commit), ref_lister=kw.pop("ref_lister", fake_ls_remote),
                  gtest_suites=kw.pop("gtest_suites", SUITES), **kw)


#: What every plan carries besides its kind: the gtests and the refs.
DEFAULTS = {"gtests": "true", "gtest_filter": DEFAULT_FILTER,
            "core_ref": "v68.80.0", "wrapper_ref": "main", "wrapper_commit": commit_of("main"), "stop_after": ""}

#: (name, positional inputs, stop_after): the plan must refuse each.
STOP_REFUSED = [
    ("stop_after=objects on a release from main", ("workflow_dispatch", "release", "firefox-50", "main", "", "branch"), "objects"),
    ("stop_after=objects on a release from a latitude branch",
     ("workflow_dispatch", "release", "firefox-50", "latitude/x", "", "branch"), "objects"),
    ("stop_after=objects on a candidate from main", ("workflow_dispatch", "candidate", "", "main", "", "branch"), "objects"),
    ("stop_after=objects on a candidate from another branch",
     ("workflow_dispatch", "candidate", "", "next/firefox-49", "", "branch"), "objects"),
    ("stop_after=objects on a candidate from a tag", ("workflow_dispatch", "candidate", "", "latitude/x", "", "tag"), "objects"),
    ("stop_after=objects with no ref type", ("workflow_dispatch", "candidate", "", "latitude/x"), "objects"),
    ("stop_after=objects on a push", ("push", "", "", "main", "", "branch"), "objects"),
    ("stop_after=objects on the weekly timer", ("schedule", "", "", "main", "", "branch"), "objects"),
    ("a stop_after nobody declared", ("workflow_dispatch", "candidate", "", "latitude/x", "", "branch"), "package"),
    ("stop_after=link on a release from main", ("workflow_dispatch", "release", "firefox-50", "main", "", "branch"), "link"),
    ("stop_after=link on a release from a latitude branch",
     ("workflow_dispatch", "release", "firefox-50", "latitude/x", "", "branch"), "link"),
    ("stop_after=link on a candidate from main", ("workflow_dispatch", "candidate", "", "main", "", "branch"), "link"),
    ("stop_after=link on a push", ("push", "", "", "main", "", "branch"), "link"),
    ("a stop_after that is only a prefix", ("workflow_dispatch", "candidate", "", "latitude/x", "", "branch"), "object"),
]

STOP_ACCEPTED = [
    ("a candidate on a latitude branch that stops after the link: no gtests",
     ("workflow_dispatch", "candidate", "", "latitude/link-only", "", "branch"), "link",
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68",
      "compile_cache": "disk", "stop_after": "link", "gtests": "false"}),
    ("a candidate on a latitude branch that stops after the objects",
     ("workflow_dispatch", "candidate", "", "latitude/objects-only", "", "branch"), "objects",
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68",
      "compile_cache": "disk", "stop_after": "objects", "gtests": "false"}),
    ("the same naming a filter: the gtests stay off, nothing links",
     ("workflow_dispatch", "candidate", "", "latitude/objects-only", "", "branch", "StealthA.*"), "objects",
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68",
      "compile_cache": "disk", "stop_after": "objects", "gtests": "false", "gtest_filter": "StealthA.*"}),
    ("a candidate on a latitude branch that does not stop",
     ("workflow_dispatch", "candidate", "", "latitude/objects-only", "", "branch"), "",
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68",
      "compile_cache": "disk", "stop_after": "", "gtests": "true"}),
]

RED_BRANCH = "latitude/e72-red-on-old"
RED_FILTER = "StealthA.*:StealthB.One"
#: (name, the inputs of a red-on-old plan as keywords): the plan must refuse each.
RED_REFUSED = [
    ("kind=red-on-old on main", dict(ref_name="main", ref_type="branch")),
    ("kind=red-on-old on another latitude branch", dict(ref_name="latitude/e72", ref_type="branch")),
    ("kind=red-on-old on a branch that only ends in red-on-old", dict(ref_name="next/e72-red-on-old", ref_type="branch")),
    ("kind=red-on-old on latitude/-red-on-old (no name between)", dict(ref_name="latitude/-red-on-old", ref_type="branch")),
    ("kind=red-on-old on a branch with a suffix after red-on-old", dict(ref_name="latitude/e72-red-on-old-2", ref_type="branch")),
    ("kind=red-on-old on a tag of that name", dict(ref_name=RED_BRANCH, ref_type="tag")),
    ("kind=red-on-old with no ref type", dict(ref_name=RED_BRANCH, ref_type="")),
    ("kind=red-on-old with no gtest_filter", dict(gtest_filter="")),
    ("kind=red-on-old with the default gtest_filter (no default: the run names its row's tests)", dict(gtest_filter=DEFAULT_FILTER)),
    ("kind=red-on-old with a release_tag", dict(release_tag="firefox-50")),
    ("kind=red-on-old with a candidate's tag", dict(release_tag="firefox-50-candidate")),
    ("kind=red-on-old asking to publish", dict(publish="true")),
    ("kind=red-on-old with stop_after=objects", dict(stop_after="objects")),
    ("kind=red-on-old with stop_after=link", dict(stop_after="link")),
    ("kind=red-on-old with a compile cache nobody declared", dict(compile_cache="on")),
    ("kind=red-on-old by a push", dict(event="push", ref_type="branch")),
    ("kind=red-on-old by the weekly timer", dict(event="schedule", ref_type="branch")),
]

RED_BRANCH = "latitude/e72-red-on-old"
RED_FILTER = "StealthA.*:StealthB.One"
#: (name, the inputs of a red-on-old plan as keywords): the plan must refuse each.
RED_REFUSED = [
    ("kind=red-on-old on main", dict(ref_name="main", ref_type="branch")),
    ("kind=red-on-old on another latitude branch", dict(ref_name="latitude/e72", ref_type="branch")),
    ("kind=red-on-old on a branch that only ends in red-on-old", dict(ref_name="next/e72-red-on-old", ref_type="branch")),
    ("kind=red-on-old on latitude/-red-on-old (no name between)", dict(ref_name="latitude/-red-on-old", ref_type="branch")),
    ("kind=red-on-old on a branch with a suffix after red-on-old", dict(ref_name="latitude/e72-red-on-old-2", ref_type="branch")),
    ("kind=red-on-old on a tag of that name", dict(ref_name=RED_BRANCH, ref_type="tag")),
    ("kind=red-on-old with no ref type", dict(ref_name=RED_BRANCH, ref_type="")),
    ("kind=red-on-old with no gtest_filter", dict(gtest_filter="")),
    ("kind=red-on-old with the default gtest_filter (no default: the run names its row's tests)", dict(gtest_filter=DEFAULT_FILTER)),
    ("kind=red-on-old with a release_tag", dict(release_tag="firefox-50")),
    ("kind=red-on-old with a candidate's tag", dict(release_tag="firefox-50-candidate")),
    ("kind=red-on-old asking to publish", dict(publish="true")),
    ("kind=red-on-old with stop_after=objects", dict(stop_after="objects")),
    ("kind=red-on-old with stop_after=link", dict(stop_after="link")),
    ("kind=red-on-old with a compile cache nobody declared", dict(compile_cache="on")),
    ("kind=red-on-old by a push", dict(event="push", ref_type="branch")),
    ("kind=red-on-old by the weekly timer", dict(event="schedule", ref_type="branch")),
]

ACCEPTED = [
    ("a candidate: with the gtests, which nothing asked for", ("workflow_dispatch", "candidate", "", "next/firefox-49"),
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68",
      "compile_cache": "disk", "gtests": "true"}),
    ("a candidate without the cache",
     ("workflow_dispatch", "candidate", "", "next/firefox-49", "off"),
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68",
      "compile_cache": "off", "gtests": "true"}),
    ("a release by hand", ("workflow_dispatch", "release", "firefox-49", "next/firefox-49"),
     {"kind": "release", "tag": "firefox-49", "num": "49", "prevtag": "firefox-48",
      "seal_tag": "firefox-49", "compile_cache": "disk"}),
    ("a push to main: a candidate with the gtests and the cache",
     ("push", "", "", "main", "", "branch"),
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68-candidate",
      "compile_cache": "disk", "gtests": "true"}),
    ("the weekly timer on main: the same candidate, on the core its wrapper pins",
     ("schedule", "", "", "main", "", "branch"),
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68-candidate",
      "compile_cache": "disk", "gtests": "true"}),
    ("a candidate by hand with its filter and its own refs (a core ref that builds the pinned version is kept)",
     ("workflow_dispatch", "candidate", "", "main", "", "branch",
      "StealthGfxFeatureStatus.*", "same-pin-branch", "remove-font-gate"),
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68",
      "compile_cache": "disk", "gtests": "true", "gtest_filter": "StealthGfxFeatureStatus.*",
      "core_ref": "same-pin-branch", "wrapper_ref": "remove-font-gate", "wrapper_commit": commit_of("remove-font-gate")}),
    ("a release by hand asking for the cache",
     ("workflow_dispatch", "release", "firefox-49", "next/firefox-49", "disk"),
     {"kind": "release", "tag": "firefox-49", "num": "49", "prevtag": "firefox-48",
      "seal_tag": "firefox-49", "compile_cache": "disk"}),
    ("a release by hand asking for no cache",
     ("workflow_dispatch", "release", "firefox-49", "next/firefox-49", "off"),
     {"kind": "release", "tag": "firefox-49", "num": "49", "prevtag": "firefox-48",
      "seal_tag": "firefox-49", "compile_cache": "off"}),
    ("a release dispatched from main",
     ("workflow_dispatch", "release", "firefox-50", "main", "", "branch"),
     {"kind": "release", "tag": "firefox-50", "num": "50", "prevtag": "firefox-49",
      "seal_tag": "firefox-50", "compile_cache": "disk"}),
    ("a candidate dispatched from a branch",
     ("workflow_dispatch", "candidate", "", "latitude/executor", "", "branch"),
     {"kind": "candidate", "tag": "", "num": "", "prevtag": "firefox-67", "seal_tag": "firefox-68",
      "compile_cache": "disk", "gtests": "true"}),
]


def main() -> int:
    failures = 0
    cases = 0
    # The command line asks GitHub through `git ls-remote`; here it asks the table above, and no test reaches the network.
    real_ls_remote, p.github_ls_remote = getattr(p, "github_ls_remote", None), fake_ls_remote

    def print(*args, **kw):  # every verdict line ("ok ..." or "FAIL ...") is a case; the count is what was said, not a sum kept by hand
        nonlocal cases
        cases += bool(args) and str(args[0]).startswith(("ok  ", "FAIL  "))
        builtins.print(*args, **kw)

    for name, args in REFUSED:
        try:
            got = plan(*args, last_release=LAST_RELEASE)
        except p.PlanError as exc:
            print(f"ok    refused: {name}: {exc}")
        else:
            print(f"FAIL  accepted: {name}: {got}")
            failures += 1
    for name, args, want in ACCEPTED:
        want = {**DEFAULTS, **want}
        try:
            got = plan(*args, last_release=LAST_RELEASE)
        except p.PlanError as exc:
            print(f"FAIL  refused: {name}: {exc}")
            failures += 1
            continue
        if got != want:
            print(f"FAIL  {name}: {got} != {want}")
            failures += 1
        else:
            print(f"ok    {name}")
    # the command line: outputs on stdout for $GITHUB_OUTPUT, a refusal as exit 1
    if p.main(["--event", "workflow_dispatch", "--kind", "release",
               "--release-tag", "firefox-49-candidate-b322"]) != 1:
        print("FAIL  the command line accepted a bad release tag")
        failures += 1
    # The old value is refused and the message names the new one, on the plan and on the command line.
    try:
        plan("workflow_dispatch", "candidate", "", "latitude/x", "gha", "branch", last_release=LAST_RELEASE)
        named = ""
    except p.PlanError as exc:
        named = str(exc)
    stderr, sys.stderr = sys.stderr, io.StringIO()
    try:
        code = p.main(["--event", "workflow_dispatch", "--kind", "candidate", "--ref-name", "latitude/x", "--ref-type", "branch", "--last-release", LAST_RELEASE,
                       "--compile-cache", "gha", "--gtest-suites", str(SUITES_FILE)])
        said = sys.stderr.getvalue()
    finally:
        sys.stderr = stderr
    ok = "'gha' is now called 'disk'" in named and code == 1 and "PLAN REFUSED" in said and "'disk'" in said and p.COMPILE_CACHES == ("disk", "off")
    print(("ok    " if ok else "FAIL  ") + "compile_cache gha is refused by the plan and by its command line, naming `disk`; the values are disk and off")
    failures += not ok
    # A candidate is sealed firefox-N-candidate (the wrapper's tests read N from the seal, and fail on `local`): N is the
    # last published release plus one, and a candidate without the last release is refused, not sealed `local`.
    for name, last, want in (("a candidate after firefox-62 is firefox-63-candidate", "62", "firefox-63-candidate"),
                             ("a candidate after firefox-9 is firefox-10-candidate (numbers, not strings)", "9", "firefox-10-candidate")):
        got = plan("workflow_dispatch", "candidate", "", "latitude/firefox-63-udp", "", "branch", last_release=last,
                   core_ref_resolver=resolve_pinned(int(last)))
        if got["seal_tag"] != want:
            print(f"FAIL  {name}: {got['seal_tag']} != {want}")
            failures += 1
        else:
            print(f"ok    {name}")
    # 16e. The fixture's wrapper pins 68.80.0, the core of firefox-68.
    for args in (("push", "", "", "main", "", "branch"), ("schedule", "", "", "main", "", "branch"),
                 ("workflow_dispatch", "candidate", "", "latitude/x", "", "branch")):
        name = f"a candidate ({args[0]}) after firefox-69 with the core of firefox-68"
        try:
            got = plan(*args, last_release="69")
        except p.PlanError as exc:
            if "firefox-68" in str(exc) and "firefox-69" in str(exc):
                print(f"ok    refused: {name}: {exc}")
            else:
                print(f"FAIL  refused without naming both engines: {name}: {exc}")
                failures += 1
        else:
            print(f"FAIL  accepted: {name}: {got}")
            failures += 1
    for name, args, last, core_ref in (("a candidate whose core is of a later engine than its number", ("push", "", "", "main", "", "branch"), "66", ""),
                                       ("a candidate with a core_ref of another engine", ("workflow_dispatch", "candidate", "", "latitude/x", "", "branch"), "68", "same-pin-branch")):
        try:
            got = plan(*args, last_release=last, core_ref=core_ref)
        except p.PlanError as exc:
            if "one run is one number" in str(exc):
                print(f"ok    refused: {name}: {exc}")
            else:
                print(f"FAIL  refused for another reason: {name}: {exc}")
                failures += 1
        else:
            print(f"FAIL  accepted: {name}: {got}")
            failures += 1
    for name, args, last in (("a candidate after firefox-68 with the core of firefox-68", ("push", "", "", "main", "", "branch"), "68"),
                             ("a candidate after firefox-67 with the core of firefox-68", ("workflow_dispatch", "candidate", "", "latitude/x", "", "branch"), "67"),
                             ("a release of firefox-70 is not asked", ("workflow_dispatch", "release", "firefox-70", "main", "", "branch"), "69")):
        try:
            got = plan(*args, last_release=last)
        except p.PlanError as exc:
            print(f"FAIL  refused: {name}: {exc}")
            failures += 1
        else:
            print(f"ok    {name}: core_ref {got['core_ref']}")
    for name, last in (("a candidate without the last release", ""), ("a candidate with a last release that is no number", "firefox-62"),
                       ("a candidate with a negative last release", "-1")):
        try:
            got = plan("workflow_dispatch", "candidate", "", "latitude/firefox-63-udp", "", "branch", last_release=last)
        except p.PlanError as exc:
            print(f"ok    refused: {name}: {exc}")
        else:
            print(f"FAIL  accepted: {name}: {got}")
            failures += 1
    for name, args, stop in STOP_REFUSED:
        try:
            got = plan(*args, last_release=LAST_RELEASE, stop_after=stop)
        except p.PlanError as exc:
            print(f"ok    refused: {name}: {exc}")
        else:
            print(f"FAIL  accepted: {name}: {got}")
            failures += 1
    for name, args, stop, want in STOP_ACCEPTED:
        want = {**DEFAULTS, **want}
        try:
            got = plan(*args, last_release=LAST_RELEASE, stop_after=stop)
        except p.PlanError as exc:
            print(f"FAIL  refused: {name}: {exc}")
            failures += 1
            continue
        if got != want:
            print(f"FAIL  {name}: {got} != {want}")
            failures += 1
        else:
            print(f"ok    {name}")
    # The command line says it too: the workflow passes --stop-after, and a refusal is exit 1.
    base = ["--event", "workflow_dispatch", "--kind", "candidate", "--last-release", LAST_RELEASE, "--ref-type", "branch", "--gtest-suites", str(SUITES_FILE)]
    stderr, sys.stderr = sys.stderr, open(os.devnull, "w")
    real_readers = (p.github_pyproject, p.github_tag_exists, p.github_core_file, p.github_wrapper_commit)
    p.github_pyproject, p.github_tag_exists, p.github_core_file, p.github_wrapper_commit = (lambda ref: PYPROJECT), (lambda tag: tag in CORE_TAGS), fake_core_file, fake_commit
    try:
        stops = (p.main(base + ["--ref-name", "main", "--stop-after", "objects"]),
                 p.main(base + ["--ref-name", "latitude/x", "--stop-after", "objects"]))
    finally:
        p.github_pyproject, p.github_tag_exists, p.github_core_file, p.github_wrapper_commit = real_readers
        sys.stderr.close()
        sys.stderr = stderr
    if stops != (1, 0):
        print(f"FAIL  --stop-after objects: main refused and latitude/x accepted, got {stops}")
        failures += 1
    else:
        print("ok    --stop-after objects on the command line")
    # kind=red-on-old: the branch it runs from, the inputs it refuses, the filter it requires, and release-plan.json
    def red(**kw):
        inputs = dict(event="workflow_dispatch", kind="red-on-old", release_tag="", ref_name=RED_BRANCH, ref_type="branch", gtest_filter=RED_FILTER)
        inputs.update(kw)
        return plan(inputs.pop("event"), inputs.pop("kind"), inputs.pop("release_tag"), inputs.pop("ref_name"), inputs.pop("compile_cache", ""), inputs.pop("ref_type"),
                    last_release="", **inputs)

    for name, kw in RED_REFUSED:
        try:
            got = red(**kw)
        except p.PlanError as exc:
            print(f"ok    refused: {name}: {exc}")
        except TypeError as exc:   # the plan does not take an input it must
            print(f"FAIL  {name}: {exc}")
            failures += 1
        else:
            print(f"FAIL  accepted: {name}: {got}")
            failures += 1
    want = {"kind": "red-on-old", "tag": "", "num": "", "prevtag": "", "seal_tag": "", "compile_cache": "disk", "stop_after": "", "gtests": "true",
            "gtest_filter": RED_FILTER, "core_ref": "v68.80.0", "wrapper_ref": "main", "wrapper_commit": commit_of("main")}
    for name, kw, expected in (("kind=red-on-old on latitude/e72-red-on-old with its filter: no seal, no tag, the gtests on", {}, want),
                               ("kind=red-on-old with the cache off and its own refs", {"compile_cache": "off", "core_ref": "same-pin-branch", "wrapper_ref": "feature"},
                                {**want, "compile_cache": "off", "core_ref": "same-pin-branch", "wrapper_ref": "feature", "wrapper_commit": commit_of("feature")}),
                               ("kind=red-on-old on any latitude/<name>-red-on-old", {"ref_name": "latitude/stealth-timezone-red-on-old"}, want)):
        try:
            got = red(**kw)
        except (p.PlanError, TypeError) as exc:
            print(f"FAIL  refused: {name}: {exc}")
            failures += 1
            continue
        if got != expected:
            print(f"FAIL  {name}: {got} != {expected}")
            failures += 1
        else:
            print(f"ok    {name}")
    document = p.plan_document(want, "0123abcd", "4242") if hasattr(p, "plan_document") else {}
    if document != {**want, "series_commit": "0123abcd", "run_id": 4242} or document.get("gtest_filter") != RED_FILTER or p.plan_document(want, "0123abcd") != {**want, "series_commit": "0123abcd"}:
        print(f"FAIL  release-plan.json holds the plan's outputs and series_commit: {document}")
        failures += 1
    else:
        print("ok    release-plan.json holds the plan's outputs, series_commit and gtest_filter")
    # The command line: a refusal is exit 1 with PLAN REFUSED, an accepted plan prints the outputs and writes release-plan.json
    import tempfile

    cli_base = ["--event", "workflow_dispatch", "--kind", "red-on-old", "--ref-type", "branch", "--gtest-suites", str(SUITES_FILE)]
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "release-plan.json")
        stderr, sys.stderr = sys.stderr, io.StringIO()
        stdout, sys.stdout = sys.stdout, io.StringIO()
        real_readers = (p.github_pyproject, p.github_tag_exists, p.github_core_file, p.github_wrapper_commit)
        p.github_pyproject, p.github_tag_exists, p.github_core_file, p.github_wrapper_commit = (lambda ref: PYPROJECT), (lambda tag: tag in CORE_TAGS), fake_core_file, fake_commit
        main_refused = refused_said = no_filter = wrote_on_refusal = accepted = printed = publish = None
        try:
            main_refused = p.main(cli_base + ["--ref-name", "main", "--gtest-filter", RED_FILTER, "--plan-json", path])
            refused_said = sys.stderr.getvalue()
            no_filter = p.main(cli_base + ["--ref-name", RED_BRANCH, "--plan-json", path])
            wrote_on_refusal = os.path.exists(path)
            accepted = p.main(cli_base + ["--ref-name", RED_BRANCH, "--gtest-filter", RED_FILTER, "--series-commit", "0123abcd", "--run-id", "4242", "--plan-json", path])
            printed = sys.stdout.getvalue()
            publish = p.main(cli_base + ["--ref-name", RED_BRANCH, "--gtest-filter", RED_FILTER, "--publish", "true"])
        except SystemExit as exc:   # an option the command line lacks
            publish = "exit %s" % exc.code
        finally:
            p.github_pyproject, p.github_tag_exists, p.github_core_file, p.github_wrapper_commit = real_readers
            sys.stderr, sys.stdout = stderr, stdout
        written = json.loads(open(path, encoding="utf-8").read()) if os.path.exists(path) else {}
    cli_ok = (main_refused == 1 and refused_said.startswith("PLAN REFUSED: ") and no_filter == 1 and not wrote_on_refusal and accepted == 0 and publish == 1
              and "kind=red-on-old\n" in (printed or "") and "series_commit" not in (printed or "")
              and written == {**want, "series_commit": "0123abcd", "run_id": 4242})
    if not cli_ok:
        print(f"FAIL  the command line: red-on-old refused on main, with no filter and asking to publish (exit 1, PLAN REFUSED), accepted on {RED_BRANCH} with release-plan.json: "
              f"{(main_refused, refused_said, no_filter, wrote_on_refusal, accepted, publish, written)}")
        failures += 1
    else:
        print("ok    the command line: red-on-old is refused on main, with no filter and asking to publish; accepted it writes release-plan.json with series_commit and gtest_filter")
    got = plan("workflow_dispatch", "release", "firefox-63", "main", "", "branch", last_release="62")
    if got["seal_tag"] != "firefox-63":
        print(f"FAIL  a release is sealed under its own tag whatever the last release: {got['seal_tag']}")
        failures += 1
    else:
        print("ok    a release is sealed under its own tag")

    # The core of every run: the one its wrapper pins (ci-05), never `main` by default (run 45348928499: wrapper 0.58.1 pinned invisible_core==68.80.0, the
    # core's main was 69.82.0, and every wrapper e2e died at import). Offline: the pyproject text, the tags and the core's files are handed in.
    def run(pyproject=PYPROJECT, tags=CORE_TAGS, core="", wrapper="", args=("push", "", "", "main", "", "branch"), core_files_at=None):
        seen = []

        def read(ref):
            seen.append(ref)
            return pyproject

        files = CORE_AT if core_files_at is None else core_files_at

        def read_core(ref, path):
            try:
                return files[ref][path]
            except KeyError:
                raise p.PlanError(f"{path} of the core at {ref!r} cannot be read") from None

        got = p.plan(*args, core_ref=core, wrapper_ref=wrapper, last_release=LAST_RELEASE, wrapper_commit_resolver=fake_commit,
                     core_ref_resolver=lambda w, c, **kw: p.resolve_core_ref(w, c, read, lambda tag: tag in tags, read_core, **kw), ref_lister=fake_ls_remote,
                     gtest_suites=SUITES)
        return got, seen

    every = (("push", "", "", "main", "", "branch"), ("schedule", "", "", "main", "", "branch"),
             ("workflow_dispatch", "candidate", "", "main", "", "branch"), ("workflow_dispatch", "candidate", "", "latitude/x", "", "branch"),
             ("workflow_dispatch", "release", "firefox-50", "main", "", "branch"))
    pin_ok = True
    for args in every:
        got, seen = run(args=args)
        pin_ok = pin_ok and (got["core_ref"], got["wrapper_ref"], seen) == ("v68.80.0", "main", [commit_of("main")])
    got, seen = run(PYPROJECT.replace("invisible_core", "invisible-core"), wrapper="some-branch")
    pin_ok = pin_ok and (got["core_ref"], got["wrapper_ref"], seen) == ("v68.80.0", "some-branch", [commit_of("some-branch")])
    same_ok = True
    for args in every:
        for given in ("same-pin-branch", "v68.80.0"):
            got, _ = run(core=given, args=args)
            same_ok = same_ok and got["core_ref"] == given
    for name, ok in (("every event and kind with no core_ref uses v<the core its wrapper pins>, either spelling, read at wrapper_ref", pin_ok),
                     ("a given core_ref that builds the pinned version is kept, for every event and kind", same_ok)):
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok

    def refused(name, **kw):
        nonlocal failures
        try:
            got, _ = run(**kw)
        except p.PlanError as exc:
            print(f"ok    refused: {name}: {exc}")
            return str(exc)
        print(f"FAIL  accepted: {name}: {got}")
        failures += 1
        return ""

    # The red-on-old case: the old plan kept any given core_ref unchecked.
    for args in every:
        said = refused(f"a given core_ref that builds another version ({args[0]} {args[1] or '-'})", core="main", args=args)
        named = "pins invisible_core 68.80.0" in said and "core_ref main builds 69.82.0" in said
        print(("ok    " if named else "FAIL  ") + "  ... and the refusal names both versions")
        failures += not named
    # A commit is named by its full lower-case 40-hex sha (check_ref): the refusal names the input and says so, for core_ref and for wrapper_ref,
    # through the plan and through resolve_core_ref. The old plan refused these too (the core had no such ref), but for another reason, so the
    # message is what is checked.
    for field in ("core_ref", "wrapper_ref"):
        for what, value in SHORT_SHAS.items():
            said = refused(f"{field} as a short sha ({what})", **{field.split("_")[0]: value})
            named = f"{field} {value!r}" in said and "a commit is named by its full 40-hex sha" in said
            print(("ok    " if named else "FAIL  ") + f"  ... and the refusal names {field} and says a commit is named by its full 40-hex sha")
            failures += not named
        for what, value in CAPS_SHAS.items():
            said = refused(f"{field} as a sha with {what}", **{field.split("_")[0]: value})
            named = f"{field} {value!r}" in said and "lower-case 40-hex" in said
            print(("ok    " if named else "FAIL  ") + f"  ... and the refusal names {field} and says lower-case 40-hex")
            failures += not named
    for field in ("core", "wrapper"):
        for args in every:
            said = refused(f"a short sha as {field}_ref ({args[0]} {args[1] or '-'})", args=args, **{field: SHA40[:7]})
            named = "short sha" in said
            print(("ok    " if named else "FAIL  ") + "  ... and the refusal says it is a short sha")
            failures += not named
    ref_ok = True
    for given in (SHA40, "main", "v70.83.0", "release/0.60.0-firefox-70", "same-pin-branch"):
        got, _ = run(core=given if given != "main" else "same-pin-branch", wrapper=given)
        ref_ok = ref_ok and got["wrapper_ref"] == given
    got, _ = run(core=SHA40)
    ref_ok = ref_ok and got["core_ref"] == SHA40
    got, _ = run(core="v70.83.0")
    ref_ok = ref_ok and got["core_ref"] == "v70.83.0"
    got, _ = run(core="release/0.60.0-firefox-70")
    ref_ok = ref_ok and got["core_ref"] == "release/0.60.0-firefox-70"
    print(("ok    " if ref_ok else "FAIL  ") + "a 40-hex sha, a branch and a tag are accepted as core_ref and as wrapper_ref")
    failures += not ref_ok
    # The refs RESOLVE (check_ref with the injected ls-remote), in the plan, before the pin, the tags or the core are read: a name that is neither a branch nor a
    # tag of its repository is refused, naming the value, the repository and what to give instead. (A short sha, above, is refused as one, whatever it names.)
    repo_of = {"core": p.CORE_REPOSITORY, "wrapper": p.WRAPPER_REPOSITORY}
    for field in ("core", "wrapper"):
        for args in every:
            said = refused(f"a {field}_ref that is neither a branch nor a tag ({args[0]} {args[1] or '-'})", args=args, **{field: "no-such-branch"})
            named = (f"{field}_ref 'no-such-branch'" in said and repo_of[field] in said and "is not a branch or a tag" in said
                     and "give the full lower-case 40-hex sha" in said)
            print(("ok    " if named else "FAIL  ") + f"  ... and the refusal names {field}_ref, {repo_of[field]} and what to give instead")
            failures += not named
    for what, value in (("a name that is both a branch and a tag", "both-ways"), ("a glob that only matches a ref ('mai*')", "mai*"),
                        ("a prefix of a branch ('releas')", "releas")):
        for field in ("core", "wrapper"):
            said = refused(f"{field}_ref as {what}", **{field: value})
            named = f"{field}_ref {value!r}" in said and repo_of[field] in said
            print(("ok    " if named else "FAIL  ") + f"  ... and the refusal names {field}_ref {value!r} and {repo_of[field]}")
            failures += not named
    said = refused("a wrapper_ref that is a tag of the core only", wrapper="v68.80.0")
    named = "wrapper_ref 'v68.80.0'" in said and p.WRAPPER_REPOSITORY in said
    print(("ok    " if named else "FAIL  ") + "  ... and the refusal names the wrapper's repository: the lookup is in the repository of the input")
    failures += not named
    # The lookup is asked of the right repository, once per ref that needs it, and a sha or an empty core_ref asks nothing; a lookup that fails is a refusal.
    asked = []

    def spy(repository, *refs):
        asked.append((repository, refs))
        return fake_ls_remote(repository, *refs)

    plan("push", "", "", "main", "", "branch", last_release=LAST_RELEASE, core_ref="same-pin-branch", wrapper_ref="some-branch", ref_lister=spy)
    asks_ok = asked == [(p.WRAPPER_REPOSITORY, ("refs/heads/some-branch", "refs/tags/some-branch")),
                        (p.CORE_REPOSITORY, ("refs/heads/same-pin-branch", "refs/tags/same-pin-branch"))]
    asked.clear()
    plan("push", "", "", "main", "", "branch", last_release=LAST_RELEASE, core_ref=SHA40, wrapper_ref=SHA40, ref_lister=spy)
    plan("push", "", "", "main", "", "branch", last_release=LAST_RELEASE, ref_lister=spy)
    asks_ok = asks_ok and asked == [(p.WRAPPER_REPOSITORY, ("refs/heads/main", "refs/tags/main"))]
    print(("ok    " if asks_ok else "FAIL  ") + f"the plan asks ls-remote for wrapper_ref in the wrapper and core_ref in the core, and nothing for a 40-hex sha or an empty core_ref {asked}")
    failures += not asks_ok

    def broken_runner(repository, *refs):
        raise p.PlanError(f"the refs of {repository} cannot be read: no network")

    def crashing_runner(repository, *refs):
        raise OSError("git is missing")

    for what, runner in (("a lookup that fails", broken_runner), ("a lookup that crashes", crashing_runner)):
        try:
            got = plan("push", "", "", "main", "", "branch", last_release=LAST_RELEASE, ref_lister=runner)
        except p.PlanError as exc:
            print(f"ok    refused: {what}: {exc}")
        else:
            print(f"FAIL  accepted: {what}: {got}")
            failures += 1
    try:
        got = p.plan("push", "", "", "main", "", "branch", last_release=LAST_RELEASE, core_ref_resolver=fake_resolve, wrapper_commit_resolver=fake_commit)
    except p.PlanError as exc:
        print(f"ok    refused: a plan with no way to look the refs up: {exc}")
    else:
        print(f"FAIL  accepted: a plan with no way to look the refs up: {got}")
        failures += 1
    # The real runner asks git for both names of the ref in the repository, with --refs (an annotated tag is then one line, not two).
    real_run, calls = p.subprocess.run, []

    def fake_run(cmd, **kw):
        calls.append(cmd)
        return p.subprocess.CompletedProcess(cmd, 0, stdout="x\trefs/heads/main\n", stderr="")

    p.subprocess.run = fake_run
    try:
        out = real_ls_remote(p.CORE_REPOSITORY, "refs/heads/main", "refs/tags/main")
    finally:
        p.subprocess.run = real_run
    cmd_ok = calls == [["git", "ls-remote", "--refs", "https://github.com/oss-invisible/core", "refs/heads/main", "refs/tags/main"]] and out == "x\trefs/heads/main\n"
    print(("ok    " if cmd_ok else "FAIL  ") + f"the real runner is git ls-remote --refs https://github.com/<repository> refs/heads/<name> refs/tags/<name> {calls}")
    failures += not cmd_ok
    refused("a pin whose tag the core does not have (no fall back to main)", tags={"v69.82.0"})
    refused("no core pin", pyproject='dependencies = ["playwright==1.49.0"]')
    refused("two core pins", pyproject=PYPROJECT + '"invisible-core==68.80.0"')
    refused("a core requirement that is no exact pin", pyproject='dependencies = ["invisible_core>=68.80.0"]')
    refused("a core pin that is not X.Y.Z", pyproject='dependencies = ["invisible_core==68.80"]')
    refused("a given core_ref when the pyproject has no pin", pyproject="", core="same-pin-branch")
    refused("a given core_ref the core does not have", core="no-such-branch")
    good = CORE_AT["same-pin-branch"]

    def broken(**files):
        return {"core": "same-pin-branch", "core_files_at": {"same-pin-branch": files}}

    refused("a core with no _version.py", **broken(**{p.CORE_SEAL_JSON: good[p.CORE_SEAL_JSON]}))
    refused("a core with no seal.json", **broken(**{p.CORE_VERSION_PY: good[p.CORE_VERSION_PY]}))
    version_py = good[p.CORE_VERSION_PY]
    refused("a _version.py without the derivation from the seal (a hand-written version)",
            **broken(**{p.CORE_SEAL_JSON: good[p.CORE_SEAL_JSON], p.CORE_VERSION_PY: 'CORE_REVISION = 80\n__version__ = "68.80.0"\n'}))
    refused("a _version.py that derives the version some other way",
            **broken(**{p.CORE_SEAL_JSON: good[p.CORE_SEAL_JSON], p.CORE_VERSION_PY: version_py.replace("[1]", "[-1]")}))
    refused("a _version.py with no CORE_REVISION line",
            **broken(**{p.CORE_SEAL_JSON: good[p.CORE_SEAL_JSON], p.CORE_VERSION_PY: version_py.replace("CORE_REVISION = 80\n", "")}))
    refused("a _version.py with two CORE_REVISION lines",
            **broken(**{p.CORE_SEAL_JSON: good[p.CORE_SEAL_JSON], p.CORE_VERSION_PY: version_py + "CORE_REVISION = 81\n"}))
    refused("a CORE_REVISION that is no integer",
            **broken(**{p.CORE_SEAL_JSON: good[p.CORE_SEAL_JSON], p.CORE_VERSION_PY: version_py.replace("CORE_REVISION = 80", "CORE_REVISION = 8x")}))
    refused("a seal that is not JSON", **broken(**{p.CORE_VERSION_PY: version_py, p.CORE_SEAL_JSON: "not json"}))
    refused("a seal with no tag", **broken(**{p.CORE_VERSION_PY: version_py, p.CORE_SEAL_JSON: "{}"}))
    for bad in ("local", "firefox-68-candidate", "firefox-x", "68", ""):
        refused(f"a seal tag that is not firefox-N ({bad!r})", **broken(**{p.CORE_VERSION_PY: version_py, p.CORE_SEAL_JSON: json.dumps({"tag": bad})}))
    refused("a seal tag that is not a string", **broken(**{p.CORE_VERSION_PY: version_py, p.CORE_SEAL_JSON: json.dumps({"tag": 68})}))

    def unreadable_pin(ref):
        raise p.PlanError("pyproject.toml cannot be read: no API")

    for name, resolver in (("a run with no way to read the pin", None),
                           ("a pyproject that cannot be read", lambda w, c, **kw: p.resolve_core_ref(w, c, unreadable_pin, lambda t: True, fake_core_file, **kw))):
        for args in every:
            try:
                got = p.plan(*args, last_release=LAST_RELEASE, core_ref_resolver=resolver, wrapper_commit_resolver=fake_commit, ref_lister=fake_ls_remote, gtest_suites=SUITES)
            except p.PlanError as exc:
                print(f"ok    refused: {name} ({args[0]} {args[1] or '-'}): {exc}")
            else:
                print(f"FAIL  accepted: {name} ({args[0]} {args[1] or '-'}): {got}")
                failures += 1

    # The core's version by its formula: N from the seal tag, the revision from its one line.
    versions_ok = all(p.core_version_at("r", lambda ref, path, f=core_files(rev, tag): f[path]) == want
                      for rev, tag, want in ((82, "firefox-69", "69.82.0"), (80, "firefox-68", "68.80.0"), (5, "firefox-9", "9.5.0"),
                                             (100, "firefox-100", "100.100.0")))
    print(("ok    " if versions_ok else "FAIL  ") + "the core's version at a ref is <N from the seal tag>.<CORE_REVISION>.0")
    failures += not versions_ok

    # The command line, the readers replaced by text. The plan's own: a push says v<pin>, a pin with no tag is exit 1. And the mode
    # another workflow calls: one line `core_ref=<resolved>` on stdout, or `PLAN REFUSED:` on stderr and exit 1; no other argument.
    real = (p.github_pyproject, p.github_tag_exists, p.github_core_file, p.github_wrapper_commit)

    def cli(argv, tags=CORE_TAGS):
        out, err = io.StringIO(), io.StringIO()
        old_out, old_err = sys.stdout, sys.stderr
        sys.stdout, sys.stderr = out, err
        try:
            p.github_pyproject, p.github_tag_exists, p.github_core_file = (lambda ref: PYPROJECT), (lambda tag: tag in tags), fake_core_file
            p.github_wrapper_commit = fake_commit
            code = p.main(argv)
        finally:
            p.github_pyproject, p.github_tag_exists, p.github_core_file, p.github_wrapper_commit = real
            sys.stdout, sys.stderr = old_out, old_err
        return code, out.getvalue(), err.getvalue()

    push_cli = ["--event", "push", "--ref-name", "main", "--ref-type", "branch", "--last-release", LAST_RELEASE, "--gtest-suites", str(SUITES_FILE)]
    code, out, err = cli(push_cli)
    plan_ok = code == 0 and "core_ref=v68.80.0\n" in out
    code, out, err = cli(push_cli, tags={"v69.82.0"})
    plan_ok = plan_ok and code == 1 and "PLAN REFUSED" in err and out == ""
    code, out, err = cli(push_cli + ["--core-ref", "main"])
    plan_ok = plan_ok and code == 1 and "pins invisible_core 68.80.0; core_ref main builds 69.82.0" in err and out == ""
    print(("ok    " if plan_ok else "FAIL  ") + "the plan's command line plans on the pinned core, and refuses a pin with no tag or a core that is another version")
    failures += not plan_ok
    resolve = ["--resolve-core-ref", "--wrapper-ref", "main"]
    results = (cli(resolve), cli(resolve + ["--core-ref", "same-pin-branch"]), cli(resolve + ["--core-ref", "main"]),
               cli(resolve + ["--core-ref", "no-such-branch"]), cli(resolve, tags=set()), cli(["--resolve-core-ref"]))
    shape_ok = (results[0] == (0, "core_ref=v68.80.0\n", "")
                and results[1] == (0, "core_ref=same-pin-branch\n", "")
                and results[2][0] == 1 and results[2][1] == "" and results[2][2].startswith("PLAN REFUSED: ")
                and "pins invisible_core 68.80.0; core_ref main builds 69.82.0" in results[2][2]
                and results[3][0] == 1 and results[3][1] == "" and results[3][2].startswith("PLAN REFUSED: ")
                and results[4][0] == 1 and results[4][1] == "" and results[4][2].startswith("PLAN REFUSED: ")
                and results[5] == (0, "core_ref=v68.80.0\n", ""))
    print(("ok    " if shape_ok else "FAIL  ") + f"--resolve-core-ref prints one core_ref= line or PLAN REFUSED and exit 1, with no other argument {'' if shape_ok else results}")
    failures += not shape_ok

    # The command line refuses a short sha in both modes, naming the input: exit 1, PLAN REFUSED, nothing on stdout.
    short_ok = True
    for flag in ("--core-ref", "--wrapper-ref"):
        for argv in (resolve + [flag, SHA40[:7]], push_cli + [flag, SHA40[:7]], resolve + [flag, SHA40.upper()], push_cli + [flag, SHA40.upper()]):
            code, out, err = cli(argv)
            short_ok = short_ok and code == 1 and out == "" and err.startswith("PLAN REFUSED: ") and flag[2:].replace("-", "_") in err
    code, out, err = cli(resolve + ["--core-ref", SHA40])
    short_ok = short_ok and (code, out) == (0, f"core_ref={SHA40}\n")
    print(("ok    " if short_ok else "FAIL  ") + "the command line refuses a short or upper-case sha of --core-ref and --wrapper-ref, and takes the 40-hex one")
    failures += not short_ok

    # The command line resolves the names too, in both modes: a name that is neither a branch nor a tag is PLAN REFUSED, exit 1, nothing on stdout, naming the input.
    name_ok = True
    for flag in ("--core-ref", "--wrapper-ref"):
        for argv in (resolve + [flag, "no-such-branch"], push_cli + [flag, "no-such-branch"]):
            code, out, err = cli(argv)
            name_ok = name_ok and code == 1 and out == "" and err.startswith("PLAN REFUSED: ") and flag[2:].replace("-", "_") in err and "no-such-branch" in err
    code, out, err = cli(resolve + ["--core-ref", "v68.80.0"])
    name_ok = name_ok and (code, out) == (0, "core_ref=v68.80.0\n")
    print(("ok    " if name_ok else "FAIL  ") + "the command line refuses a --core-ref and a --wrapper-ref that are neither a branch nor a tag, in both modes, and takes a tag")
    failures += not name_ok

    # The wrapper's commit: the ref (a branch, a tag or a sha) resolved once to the 40-hex commit that the run records and checks out. The API is a fake.
    api = {"main": "a" * 40, "v1.2.3": "b" * 40, "release/0.60.0-firefox-70": "d" * 40, "c" * 40: "c" * 40}

    def read_api(ref):
        try:
            return api[ref] + "\n"
        except KeyError:
            raise p.PlanError(f"the commit of {p.WRAPPER_REPOSITORY} at {ref!r} cannot be read: 404") from None

    got = {ref: p.resolve_wrapper_commit(ref, read_api) for ref in api}
    commits_ok = got == api and all(p.FULL_SHA.fullmatch(c) for c in got.values())
    print(("ok    " if commits_ok else "FAIL  ") + f"a branch, a tag and a sha each resolve to their 40-hex commit {'' if commits_ok else got}")
    failures += not commits_ok
    for name, ref, reader in (("an unknown ref", "no-such-ref", read_api), ("an answer that is not a commit", "main", lambda ref: "not-a-sha"),
                              ("an answer in capitals", "main", lambda ref: "A" * 40), ("a short answer", "main", lambda ref: "a" * 12),
                              ("an empty answer", "main", lambda ref: ""), ("a reader that crashes", "main", lambda ref: 1 / 0)):
        try:
            got = p.resolve_wrapper_commit(ref, reader)
        except p.PlanError as exc:
            print(f"ok    refused: {name}: {exc}")
        else:
            print(f"FAIL  accepted: {name}: {got}")
            failures += 1
    plan_ok = True
    for args in every:
        got, seen = run(args=args, wrapper="main")
        plan_ok = plan_ok and got["wrapper_commit"] == commit_of("main") and p.FULL_SHA.fullmatch(got["wrapper_commit"]) and seen == [commit_of("main")]
    got, seen = run(wrapper=SHA40, core="same-pin-branch")
    plan_ok = plan_ok and got["wrapper_commit"] == SHA40 and seen == [SHA40]
    print(("ok    " if plan_ok else "FAIL  ") + "every plan outputs wrapper_commit, and the pin of the core is read at that commit and not at the ref")
    failures += not plan_ok
    refused("a wrapper_ref that names no commit", wrapper="no-such-ref")
    try:
        p.plan(*every[0], last_release=LAST_RELEASE, core_ref_resolver=fake_resolve, ref_lister=fake_ls_remote, gtest_suites=SUITES)
    except p.PlanError as exc:
        print(f"ok    refused: a plan with no way to resolve the wrapper's commit: {exc}")
    else:
        print("FAIL  accepted: a plan with no way to resolve the wrapper's commit")
        failures += 1
    on_main = ["--event", "push", "--ref-name", "main", "--ref-type", "branch", "--last-release", LAST_RELEASE, "--gtest-suites", str(SUITES_FILE)]
    code, out, err = cli(on_main + ["--wrapper-ref", "v1.2.3"])
    cli_ok = code == 0 and f"wrapper_commit={commit_of('v1.2.3')}\n" in out and "wrapper_ref=v1.2.3\n" in out
    code, out, err = cli(on_main + ["--wrapper-ref", "no-such-ref"])
    cli_ok = cli_ok and code == 1 and out == "" and err.startswith("PLAN REFUSED: ")
    print(("ok    " if cli_ok else "FAIL  ") + "the plan's command line prints wrapper_commit=<40-hex> and refuses a wrapper_ref that names no commit")
    failures += not cli_ok

    # The gtests are no input: every candidate that links has them, and nothing says otherwise.
    import inspect
    kinds = {name: plan(*args, last_release=LAST_RELEASE, **kw)["gtests"] for name, args, kw in (
        ("by hand", ("workflow_dispatch", "candidate", "", "main", "", "branch"), {}),
        ("on another branch", ("workflow_dispatch", "candidate", "", "next/firefox-49", "off", "branch"), {}),
        ("on a push", ("push", "", "", "main", "", "branch"), {}),
        ("on the timer", ("schedule", "", "", "main", "", "branch"), {}),
        ("compile-only", ("workflow_dispatch", "candidate", "", "latitude/x", "", "branch"), {"stop_after": "objects"}),
        ("a release", ("workflow_dispatch", "release", "firefox-50", "main", "", "branch"), {}))}
    ok = (kinds == {"by hand": "true", "on another branch": "true", "on a push": "true", "on the timer": "true", "compile-only": "false", "a release": "true"}
          and "gtests" not in inspect.signature(p.plan).parameters)
    print(("ok    " if ok else "FAIL  ") + f"every run that links, a candidate or a release, has gtests=true and a compile-only run has false, and the plan takes no gtests input: {kinds}")
    failures += not ok
    stderr, sys.stderr = sys.stderr, open(os.devnull, "w")
    try:
        p.main(["--event", "workflow_dispatch", "--kind", "candidate", "--gtests", "false"])
        took = True
    except SystemExit as exc:
        took = exc.code != 2
    finally:
        sys.stderr.close()
        sys.stderr = stderr
    print(("FAIL  " if took else "ok    ") + "the command line refuses --gtests: nothing turns the gtests of a candidate off")
    failures += took

    # The gtests come from ONE list, the series' tools/gtest-suites.json. A run that names no filter runs every suite of it; there is no list in the plan.
    import tempfile as _tempfile
    new_suite = {"suite": "StealthANewSuiteNobodyListedAnywhere", "windows_only": False, "linux_only": True}
    grown = SUITES + [new_suite]
    runs = (("a candidate by hand", ("workflow_dispatch", "candidate", "", "next/firefox-49")), ("a push to main", ("push", "", "", "main", "", "branch")),
            ("the weekly timer", ("schedule", "", "", "main", "", "branch")), ("a release by hand", ("workflow_dispatch", "release", "firefox-49", "main", "", "branch")))
    for name, args in runs:
        before = plan(*args, last_release=LAST_RELEASE)["gtest_filter"]
        after = plan(*args, last_release=LAST_RELEASE, gtest_suites=grown)["gtest_filter"]
        ok = (before == DEFAULT_FILTER and before.split(":") == [row["suite"] + ".*" for row in SUITES]
              and after == before + ":StealthANewSuiteNobodyListedAnywhere.*" and "StealthBundleFTFace.*" in before.split(":"))
        print(("ok    " if ok else "FAIL  ") + f"{name}: a suite added to tools/gtest-suites.json is in the default filter with no other change, and the filter is the list's {'' if ok else (before, after)}")
        failures += not ok
    kept = plan("workflow_dispatch", "candidate", "", "next/firefox-49", gtest_filter="StealthA.*:StealthB.One", last_release=LAST_RELEASE, gtest_suites=grown)["gtest_filter"]
    print(("ok    " if kept == "StealthA.*:StealthB.One" else "FAIL  ") + "a filter the run names is kept as it is, whatever the list holds")
    failures += kept != "StealthA.*:StealthB.One"
    red_kept = plan("workflow_dispatch", "red-on-old", "", RED_BRANCH, "", "branch", gtest_filter=RED_FILTER, gtest_suites=grown)["gtest_filter"]
    try:
        plan("workflow_dispatch", "red-on-old", "", RED_BRANCH, "", "branch", gtest_filter=p.suites_json.default_filter(grown), gtest_suites=grown)
        listed_as_row = True
    except p.PlanError:
        listed_as_row = False
    print(("ok    " if red_kept == RED_FILTER and not listed_as_row else "FAIL  ") + "kind=red-on-old keeps its own filter, and the whole list of the file is not a row")
    failures += not (red_kept == RED_FILTER and not listed_as_row)
    try:
        got = p.plan("workflow_dispatch", "candidate", "", "next/firefox-49", last_release=LAST_RELEASE, core_ref_resolver=fake_resolve, wrapper_commit_resolver=fake_commit,
                     ref_lister=fake_ls_remote)
    except p.PlanError as exc:
        print(f"ok    refused: a plan with no list of the series' gtest suites: {exc}")
    else:
        print(f"FAIL  accepted: a plan with no list of the series' gtest suites: {got}")
        failures += 1
    # The command line: the filter comes from the file it is given; a file that is missing or is not the series' array is PLAN REFUSED, naming it.
    with _tempfile.TemporaryDirectory() as tmp:
        grown_file = os.path.join(tmp, "gtest-suites.json")
        with open(grown_file, "w", encoding="utf-8") as handle:
            handle.write(p.suites_json.json.dumps(grown, indent=1) + "\n")
        code, out, err = cli(push_cli[:-1] + [grown_file])
        lines = dict(line.split("=", 1) for line in out.splitlines())
        cli_filter_ok = code == 0 and lines.get("gtest_filter") == p.suites_json.default_filter(grown) and lines["gtest_filter"].endswith(":StealthANewSuiteNobodyListedAnywhere.*")
        code, out, err = cli(push_cli[:-1] + [grown_file, "--gtest-filter", "StealthA.*"])
        cli_filter_ok = cli_filter_ok and code == 0 and "gtest_filter=StealthA.*\n" in out
        broken = {"missing": os.path.join(tmp, "nothing.json"), "not JSON": None, "an empty array": "[]", "a record with no flags": '[{"suite": "StealthA"}]',
                  "a suite on no platform": '[{"suite": "StealthA", "windows_only": true, "linux_only": true}]',
                  "a suite twice": '[{"suite": "StealthA", "windows_only": false, "linux_only": false}, {"suite": "StealthA", "windows_only": false, "linux_only": false}]',
                  "a name that is a filter": '[{"suite": "StealthA.*", "windows_only": false, "linux_only": false}]'}
        for what, text in broken.items():
            path = text if what == "missing" else os.path.join(tmp, "broken.json")
            if what != "missing":
                with open(path, "w", encoding="utf-8") as handle:
                    handle.write("{not json" if text is None else text)
            code, out, err = cli(push_cli[:-1] + [path])
            said = code == 1 and out == "" and err.startswith("PLAN REFUSED: ") and path in err
            print(("ok    " if said else "FAIL  ") + f"the command line refuses a tools/gtest-suites.json that is {what}: {err.strip()}")
            failures += not said
        code, out, err = cli([a for a in push_cli if a not in ("--gtest-suites", str(SUITES_FILE))])
        no_file = code == 1 and out == "" and err.startswith("PLAN REFUSED: ") and "gtest-suites.json" in err
    print(("ok    " if cli_filter_ok else "FAIL  ") + "the command line builds the default filter from the file it is given, a suite added to it included, and keeps a filter it is given")
    print(("ok    " if no_file else "FAIL  ") + "the command line without --gtest-suites is PLAN REFUSED")
    failures += not cli_filter_ok
    failures += not no_file

    # No fallback: the choice of who compiles does not exist, so it cannot be made.
    stderr, sys.stderr = sys.stderr, open(os.devnull, "w")
    try:
        p.main(["--event", "workflow_dispatch", "--kind", "candidate", "--builder", "github"])
        took = True
    except SystemExit as exc:
        took = exc.code != 2
    finally:
        sys.stderr.close()
        sys.stderr = stderr
    if took:
        print("FAIL  the command line took a builder")
        failures += 1
    total = cases
    print(f"{total - failures}/{total} cases as expected")
    return 1 if failures else 0


def test_the_plan_refuses_and_accepts_what_it_must(capsys):
    """pytest's door to the same cases: every line is printed, and none may say FAIL."""
    code = main()
    assert "FAIL" not in capsys.readouterr().out
    assert code == 0


if __name__ == "__main__":
    sys.exit(main())
