#!/usr/bin/env python3
"""scripts/ci/py_deps.py, scripts/ci/locks/*.txt, .github/workflows/py-deps.yml and scripts/ci/retail_ref.py: the rule of ci-03 for pip, and the retail Firefox reference.

A list of packages is resolved against the exact state it is installed on, once per state, by one job; the result is kept in a cache keyed by that state and the
list; the legs install only from it, offline, by name; no unpinned install anywhere.

Red cases first, each against a known-bad copy of what it checks: a lock line that is a range, a URL, an editable or has no hash; a lock made from another input
than the one committed; a workflow whose key lacks the image's OS, its release, the Python or the spec's hash, whose step that reaches the index has no
cache-miss condition, whose artifact has another name; a consumer that would reach the index. The committed locks and workflow must pass the same checks.

    python3 scripts/ci/test_py_deps.py
"""
from __future__ import annotations

import json
import re
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import py_deps as pd  # noqa: E402
import test_every_upload_is_tried_a_second_time as upload_rule  # noqa: E402
from zip_fixture import zipped  # noqa: E402

WORKFLOW = HERE.parent.parent / ".github" / "workflows" / "py-deps.yml"
MISS = "steps.restore.outputs.cache-hit != 'true'"
# What reaches an index (or any host) in a step's script: pip, uv, our build command, curl, apt.
REACHES = re.compile(r"\b(pip3?\s+(install|download|wheel)|-m\s+pip\s+(install|download|wheel)|py_deps\.py\s+build|uv\s+pip|curl|wget|apt-get|apt\s+install)\b")
ARTIFACT = re.compile(r"^py-deps-[a-z0-9-]+-(linux|windows)$")

GOOD = ("sample==1.0 ; sys_platform == 'win32' \\\n    --hash=sha256:" + "a" * 64 + " \\\n    --hash=sha256:" + "b" * 64 + "\n"
        "other==2.1.0 \\\n    --hash=sha256:" + "c" * 64 + "\n")


def workflow_problems(text: str) -> list:
    """What is wrong with a py-deps.yml: the rule, as checks on its steps."""
    import yaml
    doc = yaml.safe_load(text)
    problems = []
    steps = doc["jobs"]["wheels"]["steps"]
    by_id = {s.get("id"): s for s in steps if s.get("id")}
    spec = by_id.get("spec", {}).get("run", "")
    key_lines = [ln for ln in spec.splitlines() if ln.strip().startswith('echo "key=')]
    if len(key_lines) != 1:
        problems.append("no single `echo key=` line in the spec step")
    else:
        key = key_lines[0]
        for need, label in (("py-deps-$ImageOS-", "the image's OS (ImageOS)"), ("$RELEASE", "the image's release"), ("-py$PYMINOR-", "the Python's minor"),
                            ("-$SHA", "the spec's hash")):
            if need not in key:
                problems.append("the key lacks %s: %s" % (label, key.strip()))
    if 'RELEASE="${ImageVersion%%.*}"' not in spec:
        problems.append("the release is not the first number of ImageVersion")
    if "sha256sum" not in spec or "py_deps.py spec" not in spec:
        problems.append("the key's hash is not the sha256 of the spec py_deps.py writes")
    if "${ImageOS:?" not in spec or "${ImageVersion:?" not in spec:
        problems.append("the spec step does not fail on a missing ImageOS or ImageVersion")
    restore, save = by_id.get("restore"), None
    for s in steps:
        if str(s.get("uses", "")).startswith("actions/cache/save@"):
            save = s
    if restore is None or not str(restore.get("uses", "")).startswith("actions/cache/restore@"):
        problems.append("no actions/cache/restore step with id restore")
    elif restore["with"].get("key") != "${{ steps.spec.outputs.key }}":
        problems.append("the restore key is not the spec's")
    if save is None:
        problems.append("no actions/cache/save step")
    else:
        if save["with"].get("key") != "${{ steps.spec.outputs.key }}":
            problems.append("the save key is not the spec's")
        if save.get("if") != "steps.restore.outputs.cache-hit != 'true'":
            problems.append("the save step has no cache-miss condition")
    for s in steps:
        scripts = "\n".join([s.get("run", "")])
        if REACHES.search(scripts) and MISS not in str(s.get("if", "")):
            problems.append("step %r reaches the index and has no `if: %s`" % (s.get("name"), MISS))
    builds = [s for s in steps if "py_deps.py build" in s.get("run", "")]
    if len(builds) != 1:
        problems.append("%d steps run `py_deps.py build`, not one" % len(builds))
    uploads = [s for s in steps if str(s.get("uses", "")).startswith("actions/upload-artifact@") and not upload_rule.is_second_attempt(s)]
    if len(uploads) != 1 or uploads[0]["with"].get("name") != "py-deps-${{ inputs.name }}-${{ steps.spec.outputs.os }}":
        problems.append("the artifact is not py-deps-<name>-<os>")
    elif upload_rule.pair_problems_of(steps, uploads[0]):
        problems.append("the artifact has no second attempt right after its upload (test_every_upload_is_tried_a_second_time.py)")
    for s in steps:
        uses = str(s.get("uses", ""))
        if uses and not re.search(r"@[0-9a-f]{40}$", uses.split(" ")[0]):
            problems.append("%s is not pinned to a commit" % uses)
    # Workflows run in the series repository, where this tree's scripts live under platform/ci/src/ (as release.yml's node job and checks.yml's core-ref job read them):
    # the resolver and the series' locks are checked out from there, the resolver runs from there, a series-owned lock is relative to it, and a lock of another
    # repository stays relative to that repository's root.
    first = steps[0]
    sparse = str((first.get("with") or {}).get("sparse-checkout", "")).split()
    if first.get("with", {}).get("path") != "py-deps-tools" or sparse != ["platform/ci/src/scripts/ci/py_deps.py", "platform/ci/src/scripts/ci/locks"]:
        problems.append("the resolver and the locks are not checked out from platform/ci/src/scripts/ci/ of the series")
    series = [s for job in ("wheels", "retail-ref") for s in doc["jobs"][job]["steps"] if (s.get("with") or {}).get("path") == "py-deps-tools"]
    if len(series) != 2 or any(s["with"].get("repository") != "${{ inputs.series_repository || github.repository }}" or s["with"].get("ref") != "${{ inputs.series_ref }}" for s in series):
        problems.append("a checkout of the series does not read series_repository at series_ref (a caller of another repository would read its own)")
    if 'series_repository needs series_ref' not in spec:
        problems.append("series_repository without series_ref is not refused")
    runs = "\n".join(str(s.get("run", "")) for s in steps)
    calls = re.findall(r"python (\S*py_deps\.py) ", runs)
    if not calls or any(c != "py-deps-tools/platform/ci/src/scripts/ci/py_deps.py" for c in calls):
        problems.append("py_deps.py is not run from py-deps-tools/platform/ci/src/scripts/ci/ (%s)" % calls)
    if 'LOCK_FILE="py-deps-tools/platform/ci/src/$LOCK"' not in spec or 'LOCK_FILE="py-deps-lock/$LOCK"' not in spec:
        problems.append("a series lock is not relative to platform/ci/src/, or a lock of another repository is not relative to its root")
    inputs = doc[True]["workflow_call"]["inputs"] if True in doc else doc["on"]["workflow_call"]["inputs"]
    for need in ("name", "python", "lock", "lock_repository", "lock_ref", "core_ref", "wrapper_ref", "extra_locks", "layer_locks", "runners", "series_repository", "series_ref"):
        if need not in inputs:
            problems.append("no input %s" % need)
    # The extra locks (the build leg's wheelhouse also holds the taskgraph site's lock): in the spec and so the key, downloaded into the same house and proved by
    # py_deps.py build, and compared with the entry's in "The wheelhouse is the lock's".
    if inputs.get("extra_locks", {}).get("default") != "":
        problems.append("extra_locks does not default to none: a call that does not pass it must do what it did before")
    if "--extra-lock" not in spec or '"${EXTRA_ARGS[@]}"' not in spec:
        problems.append("the extra locks are not in the spec (and so the key)")
    if not any("py_deps.py build" in s.get("run", "") and "--extra-lock" in s.get("run", "") for s in steps):
        problems.append("the extra locks are not handed to py_deps.py build (the same house, each proved offline)")
    if not any("cmp " in s.get("run", "") and 'lock-$(basename "$F")' in s.get("run", "") for s in steps):
        problems.append("the extra locks are not compared with the entry's in `The wheelhouse is the lock's`")
    # The layer locks (the wrapper's published set, read beside the lock at its ref): in the spec and so the key, downloaded into the same house and proved together with
    # the lock, compared with the entry's, and checked out with the lock.
    if inputs.get("layer_locks", {}).get("default") != "":
        problems.append("layer_locks does not default to none: a call that does not pass it must do what it did before")
    if "--layer-lock" not in spec or '"${EXTRA_ARGS[@]}"' not in spec:
        problems.append("the layer locks are not in the spec (and so the key)")
    if not any("py_deps.py build" in s.get("run", "") and "--layer-lock" in s.get("run", "") for s in steps):
        problems.append("the layer locks are not handed to py_deps.py build (the house would not hold the published set)")
    if not any("cmp " in s.get("run", "") and 'cmp "py-deps-lock/$F" "$HOUSE/lock-$(basename "$F")"' in s.get("run", "") for s in steps):
        problems.append("the layer locks are not compared with the entry's in `The wheelhouse is the lock's`")
    lock_checkout = [s for s in steps if (s.get("with") or {}).get("path") == "py-deps-lock"]
    if len(lock_checkout) != 1 or "${{ inputs.layer_locks }}" not in str(lock_checkout[0]["with"].get("sparse-checkout", "")):
        problems.append("the layer locks are not checked out with the lock (sparse-checkout of py-deps-lock)")
    if doc["permissions"] != {"contents": "read"}:
        problems.append("permissions are not contents: read")
    return problems


def cases() -> list:
    out = []

    def add(name, ok):
        out.append(("py_deps: " + name, bool(ok)))

    def bad_lock(text):
        try:
            pd.parse_lock(text)
        except ValueError:
            return True
        return False

    # ── the lock format: red on a known-bad line of each kind
    add("a lock line with a range is refused", bad_lock("pytest>=7 \\\n    --hash=sha256:" + "a" * 64 + "\n"))
    add("a lock line with no version is refused", bad_lock("pytest \\\n    --hash=sha256:" + "a" * 64 + "\n"))
    add("an entry with no --hash is refused", bad_lock("pytest==9.0.0\nother==1.0 \\\n    --hash=sha256:" + "a" * 64 + "\n"))
    add("a hash that is not 64 hex characters of sha256 is refused", bad_lock("pytest==9.0.0 \\\n    --hash=sha256:abc\n")
        and bad_lock("pytest==9.0.0 \\\n    --hash=md5:" + "a" * 32 + "\n"))
    add("a URL, an editable and an index option are refused", all(bad_lock(t) for t in (
        "pytest @ https://example.invalid/p.whl \\\n    --hash=sha256:" + "a" * 64 + "\n", "-e ./core\n", "--index-url https://example.invalid/simple\n",
        "git+https://example.invalid/core@main\n")))
    add("a hash with no entry above it is refused", bad_lock("    --hash=sha256:" + "a" * 64 + "\n"))
    add("name==version with markers and hashes parses to name, version, marker, hashes",
        pd.parse_lock(GOOD) == [("sample", "1.0", "sys_platform == 'win32'", ["a" * 64, "b" * 64]), ("other", "2.1.0", "", ["c" * 64])])

    # ── the committed locks pass: every line name==version, every entry hashed, made from the committed input, the input from its source
    for name in pd.LOCK_NAMES:
        problems = pd.check_lock(name)
        add("lock %s: every line is name==version with a hash, made from its input, and its input is its source's%s"
            % (name, "" if not problems else ": " + "; ".join(problems)), not problems)
    for name in pd.LOCK_NAMES:
        entries = pd.parse_lock((pd.LOCKS / ("%s.txt" % name)).read_text(encoding="utf-8"))
        add("lock %s: %d entries, each with at least one sha256" % (name, len(entries)), entries and all(h for *_, h in entries))
    lav = {n: v for n, v, *_ in pd.parse_lock((pd.LOCKS / "lavapipe.txt").read_text(encoding="utf-8"))}
    pins = json.loads((HERE / "lavapipe" / "VERSIONS.json").read_text(encoding="utf-8"))["pip"]
    add("lock lavapipe holds exactly the versions lavapipe_build.py installs (VERSIONS.json), and MarkupSafe for mako",
        all(lav.get(pd.norm(k)) == v for k, v in pins.items()) and "markupsafe" in lav)
    mach = {pd.norm(n) for n, *_ in pd.parse_lock((pd.LOCKS / "mach.txt").read_text(encoding="utf-8"))}
    add("lock mach holds what mach.txt and build.txt install from the index (glean-sdk, orjson, psutil, rtoml, zstandard, pyyaml, taskcluster-taskgraph)",
        {"glean-sdk", "orjson", "psutil", "rtoml", "zstandard", "pyyaml", "taskcluster-taskgraph"} <= mach)
    tools = {pd.norm(n): v for n, v, *_ in pd.parse_lock((pd.LOCKS / "tools.txt").read_text(encoding="utf-8"))}
    add("lock tools holds pytest, pyyaml and fonttools==4.51.0", {"pytest", "pyyaml"} <= set(tools) and tools.get("fonttools") == "4.51.0")
    # A drifted input is red: the input of lavapipe says a package the source does not.
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp)
        (tree / "scripts" / "ci" / "lavapipe").mkdir(parents=True)
        (tree / "scripts" / "ci" / "lavapipe" / "VERSIONS.json").write_text(json.dumps({"pip": {"meson": "9.9.9"}}), encoding="utf-8")
        drift = pd.check_lock("lavapipe", tree)
        add("a lock whose input is not its source's is named (lavapipe against another VERSIONS.json)", any("not what its source says" in p for p in drift))

    # ── the generator is deterministic: same input, same bytes, whatever order and whatever uv printed
    header = "# header\n"
    raw_a = GOOD
    raw_b = ("other==2.1.0 \\\n    --hash=sha256:" + "c" * 64 + "\n"
             "sample==1.0 ; sys_platform == 'win32' \\\n    --hash=sha256:" + "b" * 64 + " \\\n    --hash=sha256:" + "a" * 64 + "\n")
    add("normalise: the same entries in another order, with the hashes in another order, give the same bytes",
        pd.normalise(raw_a, header) == pd.normalise(raw_b, header) and pd.normalise(raw_a, header) == pd.normalise(pd.normalise(raw_a, header), header))
    add("normalise: entries by name, hashes sorted, the last hash with no continuation",
        pd.normalise(raw_b, header).splitlines()[1].startswith("other==2.1.0") and pd.normalise(raw_b, header).endswith("--hash=sha256:" + "b" * 64 + "\n")
        and ("--hash=sha256:" + "a" * 64 + " \\\n") in pd.normalise(raw_b, header))
    with tempfile.TemporaryDirectory() as tmp:
        fake = Path(tmp) / "fake_uv.py"
        calls = Path(tmp) / "calls.json"
        fake.write_text("import json, sys\nopen(%r, 'a').write(json.dumps(sys.argv[1:]) + '\\n')\nsys.stdout.write(open(%r).read())\n" % (str(calls), str(Path(tmp) / "raw.txt")),
                        encoding="utf-8")
        (Path(tmp) / "raw.txt").write_text(raw_b, encoding="utf-8")
        in_text = "# python-version: 3.11\n# exclude-newer: 2026-01-02T00:00:00Z\nsample\nother\n"
        first = pd.compile_lock(in_text, "fixture", [sys.executable, str(fake)])
        second = pd.compile_lock(in_text, "fixture", [sys.executable, str(fake)])
        argv = json.loads(calls.read_text(encoding="utf-8").splitlines()[0])
        add("compile_lock: a fixture compiled twice is byte-identical, and a lock made from it parses", first == second and len(pd.parse_lock(first)) == 2)
        add("compile_lock: uv is asked for a universal resolution with hashes, wheels only, at the input's Python and date",
            argv[:2] == ["pip", "compile"] and {"--universal", "--generate-hashes", "--no-build"} <= set(argv) and argv[argv.index("--python-version") + 1] == "3.11"
            and argv[argv.index("--exclude-newer") + 1] == "2026-01-02T00:00:00Z")
        add("compile_lock: the header names the input's sha256, the date and the Python (a lock is a function of its input)",
            hashlib_hex(in_text) in first and "--exclude-newer 2026-01-02T00:00:00Z" in first and "--python-version 3.11" in first)
        refused = False
        try:
            pd.compile_lock("sample\n", "fixture", [sys.executable, str(fake)])
        except SystemExit:
            refused = True
        add("compile_lock: an input with no date is refused (it would resolve to whatever is newest that day)", refused)

    # ── the spec, the wheelhouse, the consumer
    with tempfile.TemporaryDirectory() as tmp:
        lock_a, lock_b = Path(tmp) / "a.txt", Path(tmp) / "b.txt"
        lock_a.write_text(GOOD, encoding="utf-8")
        lock_b.write_text(GOOD.replace("2.1.0", "2.1.1"), encoding="utf-8")
        s = pd.spec_text(lock_a, "c" * 40, "d" * 40)
        add("spec: names the lock's sha256, the exact python -VV, both commits and the builder", pd.sha256(lock_a) in s and pd.python_vv() in s
            and "c" * 40 in s and "d" * 40 in s and "builder: sha256" in s and "wheel-build: sha256" in s)
        add("spec: another lock, another core commit, another wrapper commit or other extras is another spec",
            len({s, pd.spec_text(lock_b, "c" * 40, "d" * 40), pd.spec_text(lock_a, "e" * 40, "d" * 40), pd.spec_text(lock_a, "c" * 40, "e" * 40),
                 pd.spec_text(lock_a, "c" * 40, "d" * 40, core_extras="dev")}) == 5)
        house = Path(tmp) / "house"
        house.mkdir()
        (house / "lock.txt").write_text(GOOD, encoding="utf-8")
        (house / "refs.json").write_text(json.dumps({"core": {"dist": "invisible_core", "wheel": "x.whl", "sha256": "0", "commit": "c", "extras": ""},
                                                     "wrapper": {"dist": "invisible_playwright", "wheel": "y.whl", "sha256": "0", "commit": "d", "extras": ""}}),
                                         encoding="utf-8")
        cmds = pd.install_commands(house)
        flat = [" ".join(c) for c in cmds]
        add("consumer: every pip call has --no-index and --find-links, never an index option", all("--no-index" in c and "--find-links" in c for c in flat)
            and not any("--index-url" in c or "--extra-index-url" in c for c in flat))
        add("consumer: the lock's packages with --require-hashes -r lock.txt", "--require-hashes" in flat[0] and flat[0].rstrip().endswith("lock.txt"))
        add("consumer: ours by name with --no-deps (no path, no URL)", len(flat) == 3 and all("--no-deps" in c and not re.search(r"[/\\]\S*\.whl|://", c.split("--find-links", 1)[1].split(None, 1)[1])
                                                                                          for c in flat[1:]) and flat[1].endswith("invisible_core") and flat[2].endswith("invisible_playwright"))
        add("consumer: pip's own version check (a read of the index) is off", all("--disable-pip-version-check" in c for c in flat))

    # ── the exit status of a command: the workflow's `set -e` step reads it (the first run, 45528380482, died with 116 and 158 and printed nothing: `spec` exited with the
    # number of characters it wrote, `Path.write_text(...) or 0`, taken mod 256)
    import subprocess
    with tempfile.TemporaryDirectory() as tmp:
        out_file = Path(tmp) / "spec.txt"
        done = subprocess.run([sys.executable, str(HERE / "py_deps.py"), "spec", "--lock", str(pd.LOCKS / "tools.txt"), "--core", "", "--wrapper", "", "--core-extras", "",
                               "--wrapper-extras", "", "--out", str(out_file)], capture_output=True, text=True)
        written = out_file.read_text(encoding="utf-8") if out_file.exists() else ""
        old_form = Path(tmp) / "old.txt"
        old_status = old_form.write_text(written, encoding="utf-8") or 0
        add("spec exits 0 when it wrote the spec (not the number of characters, which a `set -e` step reads as a failure); the old form `write_text(...) or 0` exits %d on the same text"
            % (old_status % 256), done.returncode == 0 and len(written) > 255 and old_status % 256 != 0
            and pd.main(["spec", "--lock", str(pd.LOCKS / "tools.txt"), "--out", str(out_file)]) == 0)
        add("every subcommand's function returns 0 or 1: spec, check, build and install are bound to a cmd_ function, not to a lambda",
            all(name in pd.__dict__ for name in ("cmd_spec", "cmd_check", "cmd_build", "cmd_install", "cmd_lock"))
            and "lambda" not in (HERE / "py_deps.py").read_text(encoding="utf-8").split("def main(", 1)[1])

    # ── the sites `./mach build` creates (ci-03): the wheelhouse of the build leg holds every pinned row of every `requirements-txt:` file of each of them. The first
    # round of a Windows build died in configure, at `checking for bootstrappable toolchains`: `mach taskgraph` creates the site `taskgraph` and installs
    # taskcluster/requirements.txt offline from a house that held mach.txt only (aiohappyeyeballs==2.6.1, the house had 2.7.1), once the cached toolchain was evicted.
    release_text = (WORKFLOW.parent / "release.yml").read_text(encoding="utf-8")
    leg_locks = pd.build_leg_locks(release_text)
    real = pd.site_problems(pd.TREE, leg_locks)
    add("ci-03: the wheelhouse of the build leg (release.yml py-deps-build-mach: %s) holds every pinned row of every requirements-txt file of every site ./mach build creates (%s)%s"
        % (" + ".join(leg_locks), ", ".join(pd.BUILD_SITES), "" if not real else ":\n  " + "\n  ".join(real)), not real)
    add("ci-03: the sites of BUILD_SITES are the ones the tree creates: mach, build and taskgraph, each with the reason it is created, and toolchains.py still runs `mach taskgraph`",
        set(pd.BUILD_SITES) == {"mach", "build", "taskgraph"} and not any("BUILD_SITES" in p for p in real)
        and re.search(pd.BUILD_SITES["taskgraph"][2], (pd.TREE / pd.BUILD_SITES["taskgraph"][1]).read_text(encoding="utf-8")))
    add("ci-03: the taskgraph site reads taskcluster/requirements.txt, and the lock the build leg's call passes for it is that file as it is",
        pd.site_requirements_files("taskgraph") == ["taskcluster/requirements.txt"] and "scripts/ci/locks/taskgraph.txt" in leg_locks
        and not pd.check_lock("taskgraph"))

    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp)
        for rel, body in (("python/sites/mach.txt", "pth:build\n"), ("python/sites/build.txt", "pypi-optional:x==1:y\n"),
                          ("python/sites/taskgraph.txt", "requires-python:>=3.10\nrequirements-txt:req.txt\nvendored:v\n"),
                          ("python/mozbuild/mozbuild/toolchains.py", 'cmd = [sys.executable, mach, "taskgraph", "tasks", "-k", "fetch"]\n'),
                          ("req.txt", "# a comment\nalpha==1.0 \\\n    --hash=sha256:%s \\\n    --hash=sha256:%s\n    # via x\n"
                                      "beta==2.0 ; sys_platform == 'win32' \\\n    --hash=sha256:%s\n" % ("a" * 64, "b" * 64, "c" * 64)),
                          ("both.txt", "alpha==1.0 \\\n    --hash=sha256:%s\nbeta==2.0 \\\n    --hash=sha256:%s\n" % ("b" * 64, "c" * 64)),
                          ("alpha-only.txt", "alpha==1.0 \\\n    --hash=sha256:%s\n" % ("a" * 64)),
                          ("beta-only.txt", "beta==2.0 \\\n    --hash=sha256:%s\n" % ("c" * 64)),
                          ("other-version.txt", "alpha==0.9 \\\n    --hash=sha256:%s\nbeta==2.0 \\\n    --hash=sha256:%s\n" % ("d" * 64, "c" * 64)),
                          ("other-hash.txt", "alpha==1.0 \\\n    --hash=sha256:%s\nbeta==2.0 \\\n    --hash=sha256:%s\n" % ("d" * 64, "e" * 64))):
            (tree / rel).parent.mkdir(parents=True, exist_ok=True)
            (tree / rel).write_text(body, encoding="utf-8")
        add("site coverage: one lock that holds every pinned row of the site's requirements-txt file (same version, a sha256 in common) is covered",
            pd.site_problems(tree, ["both.txt"]) == [])
        add("site coverage: the union of two locks covers the rows between them (one row in each)", pd.site_problems(tree, ["alpha-only.txt", "beta-only.txt"]) == [])
        add("site coverage: a lock that holds only part of the file is red, and the message names the rule, the site, the file, the row missing and how to fix it",
            len(pd.site_problems(tree, ["alpha-only.txt"])) == 1 and all(w in pd.site_problems(tree, ["alpha-only.txt"])[0] for w in (
                "ci-03", "site taskgraph", "req.txt", "1 of 2 pinned rows", "beta==2.0: missing", "to fix:", "extra_locks")))
        add("site coverage: another version of the package is red, and the message says the wanted version and the lock's",
            any("alpha==1.0: the lock has 0.9" in p for p in pd.site_problems(tree, ["other-version.txt"])))
        add("site coverage: the same version with no sha256 in common is red (a lock for another file of that version is not this file's)",
            len([r for p in pd.site_problems(tree, ["other-hash.txt"]) for r in p.splitlines() if "no sha256 is common" in r]) == 2)
        add("site coverage: for a file no lock is made from, the fix is to make a lock that holds the rows (no `lock taskgraph`)",
            "py_deps.py lock taskgraph" not in "\n".join(pd.site_problems(tree, ["alpha-only.txt"])) and "make a lock that holds these rows" in "\n".join(pd.site_problems(tree, ["alpha-only.txt"])))
        (tree / "taskcluster").mkdir()
        (tree / "taskcluster" / "requirements.txt").write_text((tree / "req.txt").read_text(encoding="utf-8"), encoding="utf-8")
        (tree / "python" / "sites" / "taskgraph.txt").write_text("requirements-txt:taskcluster/requirements.txt\n", encoding="utf-8")
        add("site coverage: for taskcluster/requirements.txt the fix is `python scripts/ci/py_deps.py lock taskgraph`",
            any("python scripts/ci/py_deps.py lock taskgraph" in p for p in pd.site_problems(tree, ["alpha-only.txt"])))
        (tree / "taskcluster" / "requirements.txt").write_text("alpha==1.0\n", encoding="utf-8")
        add("site coverage: a requirements-txt file with a row that has no hash is red (mach would install it with --require-hashes)",
            any("not a file of pinned rows with hashes" in p for p in pd.site_problems(tree, ["both.txt"])))
        (tree / "python" / "mozbuild" / "mozbuild" / "toolchains.py").write_text('cmd = [sys.executable, mach, "tasks"]\n', encoding="utf-8")
        add("site coverage: a toolchains.py that no longer runs `mach taskgraph` is red: the entry of BUILD_SITES has lost its reason",
            any("BUILD_SITES" in p and "toolchains.py no longer says so" in p for p in pd.site_problems(tree, ["both.txt"])))
        shared = ("name: x\njobs:\n  py-deps-build-mach:\n    with:\n      lock: scripts/ci/locks/mach.txt\n")
        add("build_leg_locks: the call's `lock`, then each line of `extra_locks`",
            pd.build_leg_locks(shared) == ["scripts/ci/locks/mach.txt"]
            and pd.build_leg_locks(shared + "      extra_locks: |\n        scripts/ci/locks/a.txt\n        scripts/ci/locks/b.txt\n")
            == ["scripts/ci/locks/mach.txt", "scripts/ci/locks/a.txt", "scripts/ci/locks/b.txt"])

    # ── the lock taken as it is: the tree's file's requirement lines verbatim under a header that names the file and its sha256; another file, another lock
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp)
        (tree / "taskcluster").mkdir()
        src = "# autogenerated\nalpha==1.0 \\\n    --hash=sha256:%s \\\n    --hash=sha256:%s\n    # via\n    #   beta\nbeta==2.0 ; sys_platform == 'win32' \\\n    --hash=sha256:%s\n" % ("a" * 64, "b" * 64, "c" * 64)
        (tree / "taskcluster" / "requirements.txt").write_bytes(src.replace("\n", "\r\n").encode("utf-8"))
        made = pd.tree_lock_text("taskgraph", tree)
        add("taskgraph lock: the header names the file and its sha256 (line endings of the checkout do not change it), the body is the file's requirement lines verbatim, the `# via` comments left out",
            "# source: taskcluster/requirements.txt sha256 %s" % hashlib_hex(src) in made.splitlines()
            and made.split("sha256 %s\n" % hashlib_hex(src), 1)[1].split("\n", 2)[2] == "alpha==1.0 \\\n    --hash=sha256:%s \\\n    --hash=sha256:%s\nbeta==2.0 ; sys_platform == 'win32' \\\n    --hash=sha256:%s\n"
            % ("a" * 64, "b" * 64, "c" * 64) and len(pd.parse_lock(made)) == 2)
        add("taskgraph lock: the committed lock is not the tree's file of another state (check_lock names it, and says what to run)",
            any("lock taskgraph" in p for p in pd.check_lock("taskgraph", tree)))
        add("taskgraph lock: the tree's real file gives the committed lock (49 pinned rows or whatever it holds now, none lost)",
            pd.tree_lock_text("taskgraph") == (pd.LOCKS / "taskgraph.txt").read_text(encoding="utf-8")
            and len(pd.parse_lock(pd.tree_lock_text("taskgraph"))) == sum(1 for ln in (pd.TREE / "taskcluster" / "requirements.txt").read_text(encoding="utf-8").splitlines()
                                                                         if re.match(r"^[A-Za-z0-9][^ ]*==", ln)))

    # ── the extra locks of a wheelhouse: in the spec, each downloaded into the same house and proved offline on its own; none given, what it was
    with tempfile.TemporaryDirectory() as tmp:
        lock_a, extra = Path(tmp) / "a.txt", Path(tmp) / "taskgraph.txt"
        lock_a.write_text(GOOD, encoding="utf-8")
        extra.write_text(GOOD.replace("2.1.0", "2.0.0"), encoding="utf-8")
        plain = pd.spec_text(lock_a)
        with_extra = pd.spec_text(lock_a, extra_locks=[extra])
        add("spec: no extra lock gives the spec it gave before (no extra-lock line), an extra lock adds a line naming it and its sha256 and is another spec",
            "extra-lock" not in plain and "extra-lock: lock-taskgraph.txt sha256 %s" % pd.sha256(extra) in with_extra and plain != with_extra
            and pd.spec_text(lock_a, extra_locks=[extra]) == with_extra)
        calls = []
        real_run = pd.subprocess.run
        pd.subprocess.run = lambda cmd, **kw: calls.append(list(cmd)) or None
        try:
            for extras in ((), (extra,)):
                del calls[:]
                house = Path(tmp) / ("house%d" % len(extras))
                pd.build_house(lock_a, house, extra_locks=extras)
                downloads = [c for c in calls if "download" in c]
                proofs = [c for c in calls if "--dry-run" in c]
                files = sorted(p.name for p in house.iterdir())
                if not extras:
                    add("build_house: no extra lock is what it was: one download of the lock, one offline proof of lock.txt, lock.txt and refs.json in the house",
                        len(downloads) == 1 and len(proofs) == 1 and proofs[0][-1].endswith("lock.txt") and files == ["lock.txt", "refs.json"])
                else:
                    add("build_house: an extra lock is downloaded into the same house (--only-binary, --require-hashes, wheels only), proved offline on its own with --no-index and --require-hashes, "
                        "and kept as lock-<name>",
                        len(downloads) == 2 and all(d[d.index("-d") + 1] == str(house) and "--only-binary=:all:" in d and "--require-hashes" in d for d in downloads)
                        and downloads[1][downloads[1].index("-r") + 1] == str(extra) and len(proofs) == 2 and proofs[1][-1].endswith("lock-taskgraph.txt")
                        and all("--no-index" in p and "--require-hashes" in p for p in proofs) and files == ["lock-taskgraph.txt", "lock.txt", "refs.json"]
                        and (house / "lock-taskgraph.txt").read_bytes() == extra.read_bytes())
        finally:
            pd.subprocess.run = real_run

    # ── the layer locks of a wheelhouse (the wrapper's published set): in the spec, downloaded into the same house like the others, kept as lock-<name>, and proved
    # offline TOGETHER with the lock (their requirements are rows of the lock, so --require-hashes holds for the whole); none given, what it was
    with tempfile.TemporaryDirectory() as tmp:
        lock_a, layer = Path(tmp) / "a.txt", Path(tmp) / "published.txt"
        lock_a.write_text(GOOD, encoding="utf-8")
        layer.write_text(GOOD.replace("2.1.0", "2.0.0"), encoding="utf-8")
        plain = pd.spec_text(lock_a)
        with_layer = pd.spec_text(lock_a, layer_locks=[layer])
        add("spec: a layer lock adds a line naming it and its sha256 (so the key moves with it), and none is the spec it gave before",
            "layer-lock" not in plain and "layer-lock: lock-published.txt sha256 %s" % pd.sha256(layer) in with_layer and plain != with_layer
            and pd.spec_text(lock_a, layer_locks=[layer]) == with_layer and pd.spec_text(lock_a, extra_locks=[layer]) != with_layer)
        calls = []
        real_run = pd.subprocess.run
        import types
        pd.subprocess.run = lambda cmd, **kw: calls.append(list(cmd)) or types.SimpleNamespace(returncode=0, stdout="", stderr="")
        try:
            house = Path(tmp) / "house-layer"
            pd.build_house(lock_a, house, layer_locks=[layer])
            downloads = [c for c in calls if "download" in c]
            proofs = [c for c in calls if "--dry-run" in c]
            add("build_house: a layer lock is downloaded into a folder of its own in the house (house/published, never the root; --only-binary, --require-hashes, --no-deps: wheels of the index, hash-checked), kept as lock-<name>",
                len(downloads) == 2 and downloads[0][downloads[0].index("-d") + 1] == str(house) and downloads[1][downloads[1].index("-d") + 1] == str(house / "published")
                and all("--only-binary=:all:" in d and "--require-hashes" in d and "--no-deps" in d for d in downloads)
                and downloads[1][downloads[1].index("-r") + 1] == str(layer) and sorted(p.name for p in house.iterdir()) == ["lock-published.txt", "lock.txt", "refs.json"]
                and (house / "lock-published.txt").read_bytes() == layer.read_bytes())
            venvs = [n for n, c in enumerate(calls) if c[1:3] == ["-m", "venv"]]
            steps = calls[venvs[0] + 1:venvs[0] + 4] if len(venvs) == 1 else []
            links = lambda c: [c[n + 1] for n, a in enumerate(c) if a == "--find-links"]
            add("build_house: a layer lock is proved offline in a venv of its own in three steps: the gate lock from the root, the layer alone from its folder with --no-deps (never the root), "
                "then pip check; all with --no-index, the installs with --require-hashes, all by the venv's python",
                len(venvs) == 1 and len(steps) == 3 and len({c[0] for c in steps}) == 1 and steps[0][0] != sys.executable
                and steps[0][-2:] == ["-r", str(house / "lock.txt")] and links(steps[0]) == [str(house)] and "--no-deps" not in steps[0]
                and steps[1][-2:] == ["-r", str(house / "lock-published.txt")] and links(steps[1]) == [str(house / "published")] and "--no-deps" in steps[1]
                and all("--no-index" in c and "--require-hashes" in c for c in steps[:2]) and "check" in steps[2] and "install" not in steps[2]
                and calls.index(steps[2]) == calls.index(steps[1]) + 1 and not any("--dry-run" in c and str(house / "lock-published.txt") in c for c in calls))
        finally:
            pd.subprocess.run = real_run

    # ── the published core and the core built from core_ref can be the same version, so their wheels have one file name: a layer's files never go to the house's root
    with tempfile.TemporaryDirectory() as tmp:
        import types
        lock_a, layer = Path(tmp) / "a.txt", Path(tmp) / "published.txt"
        lock_a.write_text(GOOD, encoding="utf-8")
        layer.write_text(GOOD.replace("sample", "invisible-core"), encoding="utf-8")
        core_src, wrapper_src = Path(tmp) / "core-src", Path(tmp) / "wrapper-src"
        core_src.mkdir()
        wrapper_src.mkdir()
        WHEEL = "invisible_core-70.83.0-py3-none-any.whl"
        pips = []

        def fake_run(cmd, **kw):
            cmd = list(cmd)
            if cmd[0] == "git":
                return types.SimpleNamespace(stdout="c" * 40)
            if "download" in cmd:
                folder = Path(cmd[cmd.index("-d") + 1])
                folder.mkdir(parents=True, exist_ok=True)
                (folder / (WHEEL if "invisible-core" in Path(cmd[cmd.index("-r") + 1]).read_text(encoding="utf-8") else "sample-1.0-py3-none-any.whl")).write_bytes(b"from the index")
            elif "wheel" in cmd:
                out = Path(cmd[cmd.index("-w") + 1])
                (out / ("invisible_core-70.83.0-py3-none-any.whl" if cmd[-1] == str(core_src) else "invisible_playwright-0.60.0-py3-none-any.whl")).write_bytes(b"built from the ref")
            pips.append(cmd)
            return types.SimpleNamespace(stdout="", stderr="", returncode=0)

        real_run = pd.subprocess.run
        pd.subprocess.run = fake_run
        failure = ""
        house = Path(tmp) / "house-same-name"
        try:
            pd.build_house(lock_a, house, core=core_src, wrapper=wrapper_src, layer_locks=[layer])
        except SystemExit as e:
            failure = str(e)
        finally:
            pd.subprocess.run = real_run
        refs = json.loads((house / "refs.json").read_text(encoding="utf-8")) if (house / "refs.json").exists() else {}
        add("build_house: the published core of a layer and the core built from a ref have one file name (same version): each is in its own folder, the build makes its wheel and refs.json is the built one%s"
            % (": " + failure if failure else ""),
            not failure and (house / WHEEL).read_bytes() == b"built from the ref" and (house / "published" / WHEEL).read_bytes() == b"from the index"
            and not (house / "published" / "invisible_playwright-0.60.0-py3-none-any.whl").exists() and refs.get("core", {}).get("wheel") == WHEEL
            and refs["core"]["sha256"] == pd.sha256(house / WHEEL))
        steps = [c for c in pips if c[1:3] == ["-m", "pip"] and ("check" in c or str(house / "lock-published.txt") in c or c[-2:] == ["-r", str(house / "lock.txt")]) and "--dry-run" not in c]
        add("build_house: the proof of the layer in that house reads the root for the gate lock and only the layer's folder for the layer",
            len(steps) == 3 and [steps[0][n + 1] for n, a in enumerate(steps[0]) if a == "--find-links"] == [str(house)]
            and [steps[1][n + 1] for n, a in enumerate(steps[1]) if a == "--find-links"] == [str(house / "published")])

    # ── the proof of a layer with REAL pip and real wheels (built here): two wheels of one name and version with different bytes, the one built from a ref in the
    # root and the published one in published/. pip does not choose between them by the hash a lock names, so a single call over both folders is red when the root is read first;
    # the three steps are green in both orders, red on a lock that names neither file, and red (pip check) on a layer that requires what the gate lock does not provide.
    import hashlib
    import subprocess

    def tiny_wheel(folder, name, which, requires=()):
        folder.mkdir(parents=True, exist_ok=True)
        path = folder / ("%s-1.0-py3-none-any.whl" % name)
        files = {"%s/__init__.py" % name: 'WHICH = "%s"\n' % which,
                 "%s-1.0.dist-info/METADATA" % name: "Metadata-Version: 2.1\nName: %s\nVersion: 1.0\n%s" % (name, "".join("Requires-Dist: %s\n" % r for r in requires)),
                 "%s-1.0.dist-info/WHEEL" % name: "Wheel-Version: 1.0\nGenerator: test\nRoot-Is-Purelib: true\nTag: py3-none-any\n"}
        files["%s-1.0.dist-info/RECORD" % name] = "".join("%s,,\n" % n for n in files) + "%s-1.0.dist-info/RECORD,,\n" % name
        path.write_bytes(zipped(files))
        return path

    def sha(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    def real_proof(root_which, published_which, locked, tag, requires=("basepkg",), one_call=False):
        """The house of the run: basepkg (the gate lock), invcore in the root (the built one) and in published/. `locked` is "root", "published" or a hash. Returns (the outcome,
        what a page of the venv's invcore says): "ok", the SystemExit of pip check, or the pip error of a step."""
        work = Path(tmp) / tag
        house = work / "house"
        base = tiny_wheel(house, "basepkg", "base")
        in_root = tiny_wheel(house, "invcore", root_which)
        in_layer = tiny_wheel(house / "published", "invcore", published_which, requires)
        digest = sha({"root": in_root, "published": in_layer}[locked]) if locked in ("root", "published") else locked
        (house / "lock.txt").write_text("basepkg==1.0 --hash=sha256:%s\n" % sha(base), encoding="utf-8")
        layer_file = work / "published.txt"
        layer_file.write_text("invcore==1.0 --hash=sha256:%s\n" % digest, encoding="utf-8")
        (house / "lock-published.txt").write_bytes(layer_file.read_bytes())
        env = dict(os.environ, PIP_DISABLE_PIP_VERSION_CHECK="1")
        venv = work / "venv"
        outcome = "ok"
        try:
            if one_call:
                subprocess.run([sys.executable, "-m", "venv", str(venv)], check=True, capture_output=True)
                subprocess.run(pd.pip("install", "--no-index", "--find-links", str(house), "--find-links", str(house / "published"), "--require-hashes", "-r", str(house / "lock.txt"),
                                      "-r", str(house / "lock-published.txt"), python=pd.venv_python(venv)), check=True, capture_output=True, text=True, env=env)
            else:
                pd.prove_layer(house, layer_file, sys.executable, env, venv=venv)
        except SystemExit as e:
            outcome = str(e)
        except subprocess.CalledProcessError as e:
            outcome = "pip: " + str(e.stderr or e).strip()
        got = subprocess.run([pd.venv_python(venv), "-c", "import invcore; print(invcore.WHICH)"], capture_output=True, text=True).stdout.strip() if venv.exists() else ""
        return outcome, got

    import os
    with tempfile.TemporaryDirectory() as tmp:
        built_first = real_proof("built-from-ref", "published", "published", "built-first")
        same_bytes = real_proof("published", "published", "published", "same-bytes")
        neither = real_proof("built-from-ref", "other", "0" * 64, "neither")
        unmet = real_proof("built-from-ref", "published", "published", "unmet", requires=("basepkg", "missingpkg"))
        single_call = real_proof("built-from-ref", "published", "published", "one-call", one_call=True)
        add("layer proof, real pip: the built wheel in the root has the name and version of the published one, and the lock names the published one's hash: the three steps are green and "
            "the venv has the published file (%s)" % built_first[0][:200], built_first == ("ok", "published"))
        add("layer proof, real pip: the same with the published file also in the root (the root cannot make a green proof red, nor the folder's file be another): green (%s)"
            % same_bytes[0][:200], same_bytes == ("ok", "published"))
        add("layer proof, real pip: a lock that names the hash of neither file is red at the layer's step, and nothing of the layer is installed (the hash check is real)",
            neither[0].startswith("the layer lock published is red at the layer alone from its folder; pip says:") and "do not match the hashes" in neither[0].lower() and neither[1] == "")
        add("layer proof, real pip: a layer that requires what the gate lock does not provide is red at pip check, and the message names what pip says (the missing package)",
            unmet[0].startswith("the layer lock published is red at pip check: the gate lock holds what the layer requires; pip says:") and "missingpkg" in unmet[0] and "invcore" in unmet[0])
        add("layer proof, real pip: ONE call over the root and the folder is red when the root is read first (the reason for the three steps: pip takes the first file it finds)",
            single_call[0].startswith("pip: ") and "do not match the hashes" in single_call[0].lower())

    # ── the workflow: the committed file passes, a known-bad copy of each rule does not
    text = WORKFLOW.read_text(encoding="utf-8")
    add("py-deps.yml: the committed workflow follows the rule%s" % ("" if not workflow_problems(text) else ": " + "; ".join(workflow_problems(text))), not workflow_problems(text))
    key = 'echo "key=py-deps-$ImageOS-$RELEASE-py$PYMINOR-$SHA"'
    add("py-deps.yml: the key is the image's OS, its release, the Python's minor and the spec's hash", key in text)

    def red(label, mutated, expect):
        found = workflow_problems(mutated) if mutated != text else []
        add("py-deps.yml: %s is red (%s)" % (label, expect), any(expect in p for p in found))

    red("a key without ImageOS", text.replace("py-deps-$ImageOS-", "py-deps-"), "image's OS")
    red("an artifact upload without its second attempt", re.sub(r"      - name: The wheelhouse for the jobs of this run \(second attempt\)\n(?:        .*\n)+", "", text), "no second attempt")
    red("a key without the image's release", text.replace("-$RELEASE-py", "-py"), "image's release")
    red("a key without the Python's minor", text.replace("-py$PYMINOR-", "-"), "Python's minor")
    red("a key without the spec's hash", text.replace("py$PYMINOR-$SHA\"", "py$PYMINOR\""), "spec's hash")
    red("a release that is the whole ImageVersion (a key per build)", text.replace('RELEASE="${ImageVersion%%.*}"', 'RELEASE="$ImageVersion"'), "first number of ImageVersion")
    red("a build step without the cache-miss condition", re.sub(r"(      - name: A new image, Python, lock or ref[^\n]*\n)        if: [^\n]*\n", r"\1", text), "reaches the index")
    red("a checkout of the series that reads the caller's repository", text.replace("          repository: ${{ inputs.series_repository || github.repository }}\n", "", 1), "a checkout of the series")
    red("a checkout of the series at a moving commit", text.replace("          ref: ${{ inputs.series_ref }}\n", "", 1), "a checkout of the series")
    red("a series_repository without a series_ref accepted", text.replace("series_repository needs series_ref", "series_repository"), "is not refused")
    red("a cache save without the cache-miss condition", text.replace("      - name: Keep the entry\n        if: steps.restore.outputs.cache-hit != 'true'\n",
                                                                     "      - name: Keep the entry\n"), "save step has no cache-miss condition")
    red("an added unpinned pip install with no condition",
        text.replace("      - name: Keep the entry\n", "      - name: extra\n        run: python -m pip install pytest\n      - name: Keep the entry\n"), "reaches the index")
    red("an added curl with no condition", text.replace("      - name: Keep the entry\n", "      - name: extra\n        run: curl -sSL https://example.invalid/x\n      - name: Keep the entry\n"),
        "reaches the index")
    red("an artifact with another name", text.replace("name: py-deps-${{ inputs.name }}-${{ steps.spec.outputs.os }}", "name: wheels-${{ inputs.name }}"), "py-deps-<name>-<os>")
    red("an action that is not pinned to a commit", text.replace("actions/cache/save@55cc8345863c7cc4c66a329aec7e433d2d1c52a9", "actions/cache/save@v4"), "not pinned")
    red("a restore key that is not the spec's", text.replace("key: ${{ steps.spec.outputs.key }}\n      - name: A new image", "key: py-deps-fixed\n      - name: A new image"),
        "restore key")
    red("the resolver and the locks checked out from scripts/ci/ of the root (the old path: nothing there in the series)",
        text.replace("            platform/ci/src/scripts/ci/py_deps.py\n            platform/ci/src/scripts/ci/locks\n",
                     "            scripts/ci/py_deps.py\n            scripts/ci/locks\n"),
        "not checked out from platform/ci/src")
    red("the resolver run from scripts/ci/ of the checkout (the old path)", text.replace("py-deps-tools/platform/ci/src/scripts/ci/py_deps.py spec", "py-deps-tools/scripts/ci/py_deps.py spec"),
        "py_deps.py is not run from")
    red("a series lock read from the root of the checkout (the old path)", text.replace('LOCK_FILE="py-deps-tools/platform/ci/src/$LOCK"', 'LOCK_FILE="py-deps-tools/$LOCK"'),
        "not relative to platform/ci/src/")
    red("a lock of another repository read under platform/ci/src/", text.replace('LOCK_FILE="py-deps-lock/$LOCK"', 'LOCK_FILE="py-deps-lock/platform/ci/src/$LOCK"'),
        "not relative to platform/ci/src/")
    red("a spec step that does not fail without ImageOS", text.replace('"${ImageOS:?no ImageOS: not a GitHub runner image}" ', ""), "missing ImageOS")
    red("a call that cannot pass extra locks (no input)", text.replace("      extra_locks:\n", "      extra_locks_none:\n"), "no input extra_locks")
    red("extra locks that are not in the spec, and so not in the key", text.replace('"${EXTRA_ARGS[@]}" --out', "--out"), "not in the spec")
    red("extra locks that py_deps.py build is not given (the house would hold the first lock only)",
        text.replace('          for F in $EXTRA_LOCKS; do ARGS+=(--extra-lock "py-deps-tools/platform/ci/src/$F"); done\n', ""), "not handed to py_deps.py build")
    red("extra locks that the entry is not compared against", text.replace('lock-$(basename "$F")', "lock.txt"), "not compared with the entry's")
    red("a call that cannot pass layer locks (no input)", text.replace("      layer_locks:\n", "      layer_locks_none:\n"), "no input layer_locks")
    red("layer locks that are not in the spec, and so not in the key", text.replace('EXTRA_ARGS+=(--layer-lock "py-deps-lock/$F")', ":"), "layer locks are not in the spec")
    red("layer locks that py_deps.py build is not given (the house would not hold the published set)",
        text.replace('          for F in $LAYER_LOCKS; do ARGS+=(--layer-lock "py-deps-lock/$F"); done\n', ""), "layer locks are not handed to py_deps.py build")
    red("layer locks that the entry is not compared against", text.replace('cmp "py-deps-lock/$F" "$HOUSE/lock-$(basename "$F")"', 'cmp "py-deps-lock/$F" "$HOUSE/lock.txt"'),
        "layer locks are not compared with the entry's")
    red("layer locks that are not checked out with the lock", text.replace("            ${{ inputs.layer_locks }}\n", ""), "layer locks are not checked out with the lock")
    add("artifact names: py-deps-<name>-linux and -windows match the pattern, anything else does not",
        all(ARTIFACT.match(n) for n in ("py-deps-tools-linux", "py-deps-gate-windows", "py-deps-core-checks-linux"))
        and not any(ARTIFACT.match(n) for n in ("py-deps-tools", "wheels-tools-linux", "py-deps-tools-macos", "py-deps--linux ")))
    retail_workflow_cases(add, text)
    retail_ref_cases(add)
    return out


# ── the retail reference: py-deps.yml's job retail-ref, and scripts/ci/retail_ref.py against a fake core
RETAIL_MISS = "steps.restore.outputs.cache-hit != 'true'"
RETAIL_REACHES = re.compile(r"firefox_build\.py|retail_ref\.py\s+(key|house)|\bcurl\b|\bwget\b|urlopen")
RETAIL_SCRIPT = "py-deps-tools/platform/ci/src/scripts/ci/retail_ref.py"


def retail_problems(text: str) -> list:
    """What is wrong with the job retail-ref of a py-deps.yml: the reference is resolved once, keyed by the signed sha256, proved on a hit and on a miss."""
    import yaml
    doc = yaml.safe_load(text)
    problems = []
    inputs = doc[True]["workflow_call"]["inputs"] if True in doc else doc["on"]["workflow_call"]["inputs"]
    outputs = doc[True]["workflow_call"]["outputs"] if True in doc else doc["on"]["workflow_call"]["outputs"]
    if inputs.get("retail_firefox", {}).get("default") != "" or inputs.get("retail_firefox", {}).get("type") != "string":
        problems.append("no string input retail_firefox with an empty default")
    if "retail_artifact_prefix" not in outputs or "retail_firefox" not in outputs:
        problems.append("the outputs retail_artifact_prefix and retail_firefox are missing (the legs name the artifact from them)")
    if "THE RETAIL REFERENCE" not in text.split("\nname: py-deps\n", 1)[0]:
        problems.append("the header comment has no THE RETAIL REFERENCE paragraph")
    job = (doc.get("jobs") or {}).get("retail-ref")
    if job is None:
        return problems + ["no job retail-ref"]
    wheels = doc["jobs"]["wheels"]
    if job.get("if") != "inputs.retail_firefox != ''":
        problems.append("the job does not run only when retail_firefox is set")
    if job["strategy"]["matrix"] != wheels["strategy"]["matrix"] or job["runs-on"] != wheels["runs-on"]:
        problems.append("the job does not run on the runners of `wheels`")
    if job.get("env") != wheels.get("env"):
        problems.append("the Windows TEMP and TMP of the job are not those of `wheels`")
    if job.get("timeout-minutes") != 15:
        problems.append("the job has not a timeout of 15 minutes")
    steps = job["steps"]

    def find(pred):
        return [i for i, s in enumerate(steps) if pred(s)]

    def run_of(s):
        return str(s.get("run", ""))
    named = find(lambda s: s.get("if") == "inputs.core_ref == ''")
    if len(named) != 1 or "reference unavailable" not in run_of(steps[named[0]]) or "exit 1" not in run_of(steps[named[0]]) or named[0] != 0:
        problems.append("an empty core_ref is not red first, as reference unavailable")
    tools = find(lambda s: (s.get("with") or {}).get("path") == "py-deps-tools")
    if len(tools) != 1 or str(steps[tools[0]]["with"].get("sparse-checkout", "")).split() != ["platform/ci/src/scripts/ci/retail_ref.py"] \
            or steps[tools[0]]["with"].get("persist-credentials") is not False:
        problems.append("the resolver is not checked out alone from platform/ci/src/scripts/ci/retail_ref.py with no credentials")
    core = find(lambda s: (s.get("with") or {}).get("repository") == "oss-invisible/core")
    if len(core) != 1:
        problems.append("%d checkouts of the core, not one" % len(core))
    else:
        w = steps[core[0]]["with"]
        if w.get("ref") != "${{ inputs.core_ref }}" or w.get("path") != "py-deps-core" or w.get("persist-credentials") is not False \
                or not {"scripts/retail/", "captures/runner/"} <= set(str(w.get("sparse-checkout", "")).split()):
            problems.append("the core is not read at core_ref, sparse (scripts/retail/, captures/runner/), at py-deps-core, with no credentials")
    if not find(lambda s: str(s.get("uses", "")).startswith("actions/setup-python@") and (s.get("with") or {}).get("python-version") == "${{ inputs.python }}"):
        problems.append("no setup-python of inputs.python")
    key = find(lambda s: s.get("id") == "key")
    if len(key) != 1 or "retail_ref.py key" not in run_of(steps[key[0]]) or "set -euo pipefail" not in run_of(steps[key[0]]) \
            or 'echo "key=$KEY"' not in run_of(steps[key[0]]) or "'win64' || 'linux-x86_64'" not in str(steps[key[0]].get("env", {}).get("PLATFORM", "")):
        problems.append("the key step (id key) does not print the key of retail_ref.py key under set -e, with win64 on Windows and linux-x86_64 otherwise")
    restore = find(lambda s: s.get("id") == "restore")
    if len(restore) != 1 or not str(steps[restore[0]].get("uses", "")).startswith("actions/cache/restore@") \
            or steps[restore[0]]["with"].get("key") != "${{ steps.key.outputs.key }}" or steps[restore[0]]["with"].get("path") != "${{ runner.temp }}/retail-house":
        problems.append("the house is not restored by the key of the key step, to ${{ runner.temp }}/retail-house")
    for s in steps:
        if RETAIL_REACHES.search(run_of(s)) and s.get("id") != "key" and RETAIL_MISS not in str(s.get("if", "")):
            problems.append("step %r reaches archive.mozilla.org (or makes the house) and has no `if: %s`" % (s.get("name"), RETAIL_MISS))
    fetch = find(lambda s: "firefox_build.py fetch" in run_of(s))
    verify = find(lambda s: "retail_ref.py verify" in run_of(s))
    save = find(lambda s: str(s.get("uses", "")).startswith("actions/cache/save@"))
    upload = find(lambda s: str(s.get("uses", "")).startswith("actions/upload-artifact@") and not upload_rule.is_second_attempt(s))
    if len(fetch) != 1 or "--platform" not in run_of(steps[fetch[0]]) or "retail_ref.py house" not in run_of(steps[fetch[0]]):
        problems.append("the fetch (firefox_build.py fetch, then retail_ref.py house) is not one step")
    if len(verify) != 1 or "if" in steps[verify[0]] or steps[verify[0]].get("continue-on-error") \
            or "--house \"$RUNNER_TEMP/retail-house\"" not in run_of(steps[verify[0]]) or "set -euo pipefail" not in run_of(steps[verify[0]]):
        problems.append("the verification is not one unconditional step (a hit and a miss), under set -e, reading the house")
    if len(save) != 1 or steps[save[0]].get("if") != RETAIL_MISS or steps[save[0]]["with"].get("key") != "${{ steps.key.outputs.key }}" \
            or steps[save[0]]["with"].get("path") != "${{ runner.temp }}/retail-house":
        problems.append("the house is not saved only on a miss, under the same key and path")
    if len(upload) != 1 or steps[upload[0]]["with"].get("name") != \
            "retail-firefox-${{ inputs.retail_firefox }}-${{ startsWith(matrix.runner, 'windows') && 'windows' || 'linux' }}" \
            or steps[upload[0]]["with"].get("path") != "${{ runner.temp }}/retail-house" or steps[upload[0]]["with"].get("retention-days") != 1 \
            or steps[upload[0]]["with"].get("if-no-files-found") != "error":
        problems.append("the artifact is not retail-firefox-<version>-<os> of the house, kept 1 day, red when empty")
    elif upload_rule.pair_problems_of(steps, steps[upload[0]]):
        problems.append("the artifact of the house has no second attempt right after its upload (test_every_upload_is_tried_a_second_time.py)")
    if restore and fetch and verify and save and upload:
        if not (restore[0] < fetch[0] < verify[0] < save[0] < upload[0]):
            problems.append("the order is not restore, fetch, verify, save, upload (the entry is saved only after it is proved)")
    for s in steps:
        uses = str(s.get("uses", ""))
        if uses and not re.search(r"@[0-9a-f]{40}$", uses.split(" ")[0]):
            problems.append("%s is not pinned to a commit" % uses)
    calls = re.findall(r"python (\S*retail_ref\.py) ", "\n".join(run_of(s) for s in steps))
    if not calls or any(c != RETAIL_SCRIPT for c in calls):
        problems.append("retail_ref.py is not run from %s (%s)" % (RETAIL_SCRIPT, calls))
    return problems


def retail_workflow_cases(add, text: str) -> None:
    found = retail_problems(text)
    add("py-deps.yml: the committed retail-ref job follows the rule%s" % ("" if not found else ": " + "; ".join(found)), not found)

    def red(label, mutated, expect):
        got = retail_problems(mutated) if mutated != text else []
        add("py-deps.yml: %s is red (%s)" % (label, expect), any(expect in p for p in got))

    red("an artifact upload without its second attempt", re.sub(r"      - name: The house for the legs of this run \(second attempt\)\n(?:        .*\n)+", "", text), "no second attempt")
    red("a job that also runs when retail_firefox is empty", text.replace("    if: inputs.retail_firefox != ''\n", ""), "only when retail_firefox is set")
    red("an empty core_ref that is not red", text.replace("        if: inputs.core_ref == ''\n", "        if: inputs.core_ref == 'x'\n"), "empty core_ref is not red")
    red("a cache of the house keyed by something else than the signed sha256 key", text.replace("          path: ${{ runner.temp }}/retail-house\n          key: ${{ steps.key.outputs.key }}\n      - name: A new build",
                                                                                                  "          path: ${{ runner.temp }}/retail-house\n          key: retail-fixed\n      - name: A new build"), "not restored by the key")
    red("a fetch without the cache-miss condition", re.sub(r"(      - name: A new build[^\n]*\n)        if: [^\n]*\n", r"\1", text), "reaches archive.mozilla.org")
    red("a cache save without the cache-miss condition", text.replace("      - name: Keep the house\n        if: steps.restore.outputs.cache-hit != 'true'\n", "      - name: Keep the house\n"), "not saved only on a miss")
    red("a verification that runs on a miss only", text.replace("      - name: The house is proved (a hit or a miss; red as reference unavailable)\n",
                                                                   "      - name: The house is proved (a hit or a miss; red as reference unavailable)\n        if: steps.restore.outputs.cache-hit != 'true'\n"),
        "not one unconditional step")
    red("a verification that is continue-on-error", text.replace("      - name: The house is proved (a hit or a miss; red as reference unavailable)\n",
                                                                    "      - name: The house is proved (a hit or a miss; red as reference unavailable)\n        continue-on-error: true\n"), "not one unconditional step")
    red("an entry saved before it is proved", text.replace("      - name: Keep the house\n        if: steps.restore.outputs.cache-hit != 'true'\n        uses: actions/cache/save@55cc8345863c7cc4c66a329aec7e433d2d1c52a9 # v6.1.0\n"
                                                          "        with:\n          path: ${{ runner.temp }}/retail-house\n          key: ${{ steps.key.outputs.key }}\n", "")
        .replace("      - name: The house is proved", "      - name: Keep the house\n        if: steps.restore.outputs.cache-hit != 'true'\n        uses: actions/cache/save@55cc8345863c7cc4c66a329aec7e433d2d1c52a9 # v6.1.0\n"
                 "        with:\n          path: ${{ runner.temp }}/retail-house\n          key: ${{ steps.key.outputs.key }}\n      - name: The house is proved"), "entry is saved only after it is proved")
    red("an artifact with another name", text.replace("name: retail-firefox-${{ inputs.retail_firefox }}-", "name: retail-${{ inputs.retail_firefox }}-"), "retail-firefox-<version>-<os>")
    red("a key step that does not stop on a failure", text.replace('          set -euo pipefail\n          KEY="$(python', '          KEY="$(python'), "key step")
    red("a Windows key that is not win64", text.replace("startsWith(matrix.runner, 'windows') && 'win64' || 'linux-x86_64'", "'linux-x86_64'"), "key step")
    red("a core read at the default branch", text.replace("          ref: ${{ inputs.core_ref }}\n          path: py-deps-core\n", "          path: py-deps-core\n"), "not read at core_ref")
    red("a core checkout that keeps the credentials", text.replace("          path: py-deps-core\n          fetch-depth: 1\n          persist-credentials: false\n", "          path: py-deps-core\n          fetch-depth: 1\n"),
        "not read at core_ref")
    red("an action that is not pinned to a commit", text.replace("actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02", "actions/upload-artifact@v4"), "not pinned")
    red("the resolver run from the root of the checkout", text.replace("python py-deps-tools/platform/ci/src/scripts/ci/retail_ref.py verify", "python py-deps-tools/scripts/ci/retail_ref.py verify"), "retail_ref.py is not run from")
    red("an input retail_firefox that is missing", text.replace("      retail_firefox:\n        description: the official Firefox version", "      retail_not:\n        description: the official Firefox version"), "no string input retail_firefox")
    red("a Windows job without the TEMP of the other Windows jobs", text.replace("      TEMP: ${{ startsWith(matrix.runner, 'windows') && 'D:\\a\\_temp' || '/tmp' }}\n      TMP: ${{ startsWith(matrix.runner, 'windows') && 'D:\\a\\_temp' || '/tmp' }}\n    strategy:\n      fail-fast: false\n      matrix:\n        runner: ${{ fromJSON(inputs.runners) }}\n    steps:\n      - name: The core is named",
                                                                                "      TEMP: /tmp\n      TMP: /tmp\n    strategy:\n      fail-fast: false\n      matrix:\n        runner: ${{ fromJSON(inputs.runners) }}\n    steps:\n      - name: The core is named"), "TEMP and TMP")
    red("a header without the retail paragraph", text.replace("# THE RETAIL REFERENCE (input", "# THE RETAIL (input"), "THE RETAIL REFERENCE paragraph")


FAKE_CORE = r'''
"""A core checkout's scripts/retail/firefox_build.py, as far as retail_ref.py uses it: the same names and the same order of fetch (sums, signature, signature check,
the build, its sha256, extraction, the version), over a folder (FAKE_ARCHIVE) instead of archive.mozilla.org. A signature is `GOODSIG <sha256 of the sums>`."""
import hashlib
import os
import shutil
from pathlib import Path
from urllib.parse import unquote

BASE = "https://archive.mozilla.org/pub/firefox/releases/"
BUILD_PATHS = {"win64": "win64/en-US/Firefox Setup {version}.exe", "linux-x86_64": "linux-x86_64/en-US/firefox-{version}.tar.xz"}
LAYOUT = {"win64": "core/firefox.exe", "linux-x86_64": "firefox/firefox"}
SHA256SUMS = "SHA256SUMS"
SIGNATURE = "SHA256SUMS.asc"
LOG = []


class VerifyError(Exception):
    pass


def build_path(version, platform):
    if platform not in BUILD_PATHS:
        raise VerifyError("unknown platform %r" % platform)
    return BUILD_PATHS[platform].format(version=version)


def check_url(url, version):
    if not url.startswith("%s%s/" % (BASE, version)) or ".." in url:
        raise VerifyError("%r is not in the release directory of %s" % (url, version))
    return url


def download(url, dest, attempts=3):
    src = Path(os.environ["FAKE_ARCHIVE"]) / unquote(url.rsplit("/", 1)[-1])
    if not src.is_file():
        raise VerifyError("reference unavailable: %s" % url)
    shutil.copyfile(src, dest)


def verify_signature(sums, signature, key=None, fingerprint=None, gpg=None):
    if key is None or fingerprint is None or not Path(key).is_file() or not Path(fingerprint).is_file():
        raise VerifyError("the key and its fingerprint are not those of captures/runner/")
    if Path(signature).read_text(encoding="utf-8") != "GOODSIG " + hashlib.sha256(Path(sums).read_bytes()).hexdigest():
        raise VerifyError("the signature is not good: BADSIG")
    return {"primary_fingerprint": "F" * 40, "signing_key": "E" * 40}


def sums_line(text, version, platform="win64"):
    path = build_path(version, platform)
    for line in text.splitlines():
        digest, _, name = line.partition("  ")
        if name == path:
            return digest, line
    raise VerifyError("SHA256SUMS has no line for %r" % path)


def fetch(version, work, get=download, gpg=None, sevenzip=None, unpack=None, key=None, fingerprint=None, platform="win64"):
    path = build_path(version, platform)
    build = work / ("firefox.tar.xz" if platform == "linux-x86_64" else "installer.exe")
    sums, asc = work / SHA256SUMS, work / SIGNATURE
    work.mkdir(parents=True, exist_ok=True)
    release = "%s%s/" % (BASE, version)
    get(check_url(release + SHA256SUMS, version), sums)
    get(check_url(release + SIGNATURE, version), asc)
    verify_signature(sums, asc, key=key, fingerprint=fingerprint, gpg=gpg)
    sha, _line = sums_line(sums.read_text(encoding="utf-8"), version, platform)
    get(check_url(release + path.replace(" ", "%20"), version), build)
    got = hashlib.sha256(build.read_bytes()).hexdigest()
    if got != sha:
        raise VerifyError("installer sha256 %s is not the %s that SHA256SUMS names" % (got, sha))
    exe = work / "extracted" / LAYOUT[platform]
    exe.parent.mkdir(parents=True, exist_ok=True)
    exe.write_bytes(build.read_bytes())
    if build.read_text(encoding="utf-8") != "Firefox " + version:
        raise VerifyError("application.ini says another Firefox, not %s" % version)
    return {"firefox_version": version, "platform": platform, "binary": "extracted/" + LAYOUT[platform], "file_sha256": sha}
'''


def retail_ref_cases(add) -> None:
    import contextlib
    import hashlib
    import io
    import os
    import shutil
    import retail_ref as rr

    version = "159.0"
    builds = {"win64": "Firefox Setup %s.exe" % version, "linux-x86_64": "firefox-%s.tar.xz" % version}
    path_in_sums = {"win64": "win64/en-US/Firefox Setup %s.exe" % version, "linux-x86_64": "linux-x86_64/en-US/firefox-%s.tar.xz" % version}
    content = "Firefox " + version

    def sha(data: str) -> str:
        return hashlib.sha256(data.encode("utf-8")).hexdigest()

    def run(argv, archive, github_env=None):
        """(exit status, stdout, stderr) of retail_ref.main(argv) with the fake archive and, when given, $GITHUB_ENV."""
        out, err = io.StringIO(), io.StringIO()
        saved = {k: os.environ.get(k) for k in ("FAKE_ARCHIVE", "GITHUB_ENV")}
        os.environ["FAKE_ARCHIVE"] = str(archive)
        if github_env is None:
            os.environ.pop("GITHUB_ENV", None)
        else:
            os.environ["GITHUB_ENV"] = str(github_env)
        try:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                rc = rr.main(argv)
        finally:
            for k, v in saved.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v
        return rc, out.getvalue(), err.getvalue()

    with tempfile.TemporaryDirectory() as raw:
        tmp = Path(raw)
        core = tmp / "core"
        (core / "scripts" / "retail").mkdir(parents=True)
        (core / "captures" / "runner").mkdir(parents=True)
        (core / "scripts" / "retail" / "firefox_build.py").write_text(FAKE_CORE, encoding="utf-8")
        (core / "captures" / "runner" / "mozilla-release-key.asc").write_text("key", encoding="utf-8")
        (core / "captures" / "runner" / "mozilla-release-key.fingerprint").write_text("F" * 40, encoding="utf-8")

        def archive(name: str, **bad) -> Path:
            """A release directory: SHA256SUMS of both builds, its signature and the two builds; `bad` changes one thing."""
            d = tmp / name
            d.mkdir()
            sums = "".join("%s  %s\n" % (sha(content), path_in_sums[p]) for p in builds if p not in bad.get("no_line", ()))
            (d / "SHA256SUMS").write_bytes(sums.encode("utf-8"))
            sig = "GOODSIG " + hashlib.sha256(sums.encode("utf-8")).hexdigest()
            (d / "SHA256SUMS.asc").write_text("BADSIG" if bad.get("bad_signature") else sig, encoding="utf-8")
            for p, f in builds.items():
                (d / f).write_text(content, encoding="utf-8")
            return d

        good = archive("good")
        common = ["--core", str(core), "--version", version]
        for platform in ("win64", "linux-x86_64"):
            tag = platform
            rc, out, err = run(["key", *common, "--platform", platform, "--sums-dir", str(tmp / ("sums-" + tag))], good)
            add("retail_ref key (%s): prints retail-firefox-<version>-<platform>-<the signed sha256 of that platform's build> and nothing else%s" % (platform, "" if rc == 0 else ": " + err),
                rc == 0 and out == "retail-firefox-%s-%s-%s\n" % (version, platform, sha(content)) and (tmp / ("sums-" + tag) / "SHA256SUMS.asc").is_file())
            work, house = tmp / ("work-" + tag), tmp / ("house-" + tag)
            fb_fetch_ok = run(["house", *common, "--platform", platform, "--work", str(work), "--house", str(house)], good)
            add("retail_ref house (%s) is red, as reference unavailable, when the fetch left nothing in the work folder" % platform,
                fb_fetch_ok[0] == 1 and "reference unavailable" in fb_fetch_ok[2] and not any(house.glob("*")))
            # what `firefox_build.py fetch` leaves: the three downloads, and the extraction
            work.mkdir()
            for name in ("SHA256SUMS", "SHA256SUMS.asc"):
                (work / name).write_bytes((good / name).read_bytes())
            (work / rr.BUILD_FILES[platform]).write_text(content, encoding="utf-8")
            (work / "extracted").mkdir()
            (work / "extracted" / "firefox").write_text(content, encoding="utf-8")
            (work / "build.json").write_text("{}", encoding="utf-8")
            rc, out, err = run(["house", *common, "--platform", platform, "--work", str(work), "--house", str(house)], good)
            add("retail_ref house (%s): the house holds the three downloads, SHA256SUMS, SHA256SUMS.asc and %s, and nothing extracted%s" % (platform, rr.BUILD_FILES[platform], "" if rc == 0 else ": " + err),
                rc == 0 and sorted(p.name for p in house.iterdir()) == sorted(["SHA256SUMS", "SHA256SUMS.asc", rr.BUILD_FILES[platform]]))
            env_file = tmp / ("env-" + tag)
            gone = tmp / "no-archive-here"
            rc, out, err = run(["verify", *common, "--platform", platform, "--house", str(house), "--work", str(tmp / ("check-" + tag)), "--env", "INVPW_RETAIL_FIREFOX"], gone, env_file)
            binary = Path(out.strip()) if out.strip() else None
            add("retail_ref verify (%s): green on a good house, with no archive to read (the house is the only source), prints the absolute path of the binary and writes it to $GITHUB_ENV%s"
                % (platform, "" if rc == 0 else ": " + err),
                rc == 0 and binary is not None and binary.is_absolute() and binary.is_file() and binary.name == ("firefox.exe" if platform == "win64" else "firefox")
                and env_file.read_text(encoding="utf-8") == "INVPW_RETAIL_FIREFOX=%s\n" % binary)
            # a house whose build is another file: red, by the check of the signed sha256, and nothing written to the environment
            other = tmp / ("other-" + tag)
            shutil.copytree(house, other)
            (other / rr.BUILD_FILES[platform]).write_text("Firefox 158.0", encoding="utf-8")
            env_file2 = tmp / ("env2-" + tag)
            rc, out, err = run(["verify", *common, "--platform", platform, "--house", str(other), "--work", str(tmp / ("check2-" + tag)), "--env", "INVPW_RETAIL_FIREFOX"], gone, env_file2)
            add("retail_ref verify (%s): RED on a house whose build file has another sha256, as reference unavailable, with no path printed and nothing in $GITHUB_ENV" % platform,
                rc == 1 and "reference unavailable" in err and "sha256" in err and out == "" and not env_file2.exists())
            bad_sig = tmp / ("badsig-" + tag)
            shutil.copytree(house, bad_sig)
            (bad_sig / "SHA256SUMS.asc").write_text("GOODSIG " + "0" * 64, encoding="utf-8")
            rc, out, err = run(["verify", *common, "--platform", platform, "--house", str(bad_sig), "--work", str(tmp / ("check3-" + tag))], gone)
            add("retail_ref verify (%s): RED on a house whose signature does not verify (firefox_build.VerifyError), as reference unavailable" % platform,
                rc == 1 and "reference unavailable" in err and "signature is not good" in err and out == "")
            short = tmp / ("short-" + tag)
            shutil.copytree(house, short)
            (short / rr.BUILD_FILES[platform]).unlink()
            rc, out, err = run(["verify", *common, "--platform", platform, "--house", str(short), "--work", str(tmp / ("check4-" + tag))], gone)
            add("retail_ref verify (%s): RED on a house with no build file" % platform, rc == 1 and "reference unavailable" in err and rr.BUILD_FILES[platform] in err)

        # the key
        bad = archive("badsig", bad_signature=True)
        rc, out, err = run(["key", *common, "--platform", "win64", "--sums-dir", str(tmp / "sums-bad")], bad)
        add("retail_ref key: RED on a signature that does not verify, as reference unavailable, with no key printed", rc == 1 and "reference unavailable" in err and "signature is not good" in err and out == "")
        noline = archive("noline", no_line=("linux-x86_64",))
        rc, out, err = run(["key", *common, "--platform", "linux-x86_64", "--sums-dir", str(tmp / "sums-noline")], noline)
        add("retail_ref key: RED when the signed SHA256SUMS has no line for the platform's build", rc == 1 and "reference unavailable" in err and "no line" in err and out == "")
        rc, out, err = run(["key", *common, "--platform", "win64", "--sums-dir", str(tmp / "sums-gone")], tmp / "nowhere")
        add("retail_ref key: RED when the archive cannot be read", rc == 1 and "reference unavailable" in err and out == "")
        empty_core = tmp / "empty-core"
        empty_core.mkdir()
        rc, out, err = run(["verify", "--core", str(empty_core), "--version", version, "--platform", "win64", "--house", str(tmp / "house-win64"), "--work", str(tmp / "check5")], good)
        add("retail_ref verify: RED when the core checkout has no scripts/retail/firefox_build.py", rc == 1 and "reference unavailable" in err and "firefox_build.py" in err)
        add("retail_ref: the core's module is imported from its file and no bytecode is written next to it",
            not (core / "scripts" / "retail" / "__pycache__").exists())


def hashlib_hex(text: str) -> str:
    import hashlib
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


if __name__ == "__main__":
    results = cases()
    for label, ok in results:
        print(("ok    " if ok else "FAIL  ") + label)
    print("%d/%d cases as expected" % (sum(ok for _, ok in results), len(results)))
    sys.exit(0 if all(ok for _, ok in results) else 1)
