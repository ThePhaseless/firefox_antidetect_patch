#!/usr/bin/env python3
"""objects_first.py: the compile-only step, against the inputs it exists for.

  1. the compilers' error lines, as mach prints them (a time in front, absolute paths, clang's file:line:col and clang-cl's file(line,col)),
     become one row per file and line; warnings and repeats do not;
  2. the directories come from the files that differ from the Mozilla tag: a header and a build file count, a script and a font do not, a source
     a parent's moz.build lists belongs to the parent, a directory this build does not configure is not a target, and the top of the tree never is;
  3. mach stops at the first directory that fails: the step then runs each directory on its own, and every error of every directory is reported;
  4. the whole step on a real git history (a tag commit and the series on it): the list, the summary, the exit code, the events;
  5. the gtest suites come from ONE list, the series' tools/gtest-suites.json (a fixture of its shape here): the plan's default filter names every suite of it, a
     suite added to it is in the filter with no other change, gtest_run.py takes the suites of the other platform from it (a Linux-only suite is no loss on the
     Windows leg and the other way round, also for a suite no hand list ever held), the series' judge reads the same table from `NOT_ON`, and a missing or wrong
     file is red with the reason.

    python3 scripts/ci/test_objects_first.py        (or python -m pytest scripts/ci/test_objects_first.py)
"""
from __future__ import annotations

import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

import gtest_run  # noqa: E402
import gtest_suites  # noqa: E402
import objects_first as o  # noqa: E402
import phase  # noqa: E402
import release_plan  # noqa: E402

ROOT = "/home/runner/work/engine/engine"
CLANG = " 0:45.12 %s/dom/base/Foo.cpp:12:3: error: use of undeclared identifier 'foo'" % ROOT
CLANG_CL = "gfx/thebes/Bar.cpp(7,2): error: no member named 'baz' in 'Qux'"
FATAL = "%s/netwerk/test/gtest/TestStealthX.cpp:3:10: fatal error: 'Missing.h' file not found" % ROOT

#: The series' tools/gtest-suites.json as the series writes it (a fixture of the same shape): the one list of suites and of the platform each one is on.
SUITES_FILE = HERE / "testdata" / "gtest-suites.json"


# ── 1. the errors ───────────────────────────────────────────────────────────────────────────

def test_errors_of_clang_and_clang_cl_are_rows():
    found, other = o.parse_errors([CLANG, CLANG_CL, FATAL], ROOT)
    assert found == [("dom/base/Foo.cpp", 12, "use of undeclared identifier 'foo'"),
                     ("gfx/thebes/Bar.cpp", 7, "no member named 'baz' in 'Qux'"),
                     ("netwerk/test/gtest/TestStealthX.cpp", 3, "'Missing.h' file not found")]
    assert other == 0


def test_warnings_and_repeats_are_not_rows_and_a_failure_with_no_file_is_counted():
    lines = ["%s/a/B.cpp:1:1: warning: unused variable 'x'" % ROOT, CLANG, CLANG, "gmake[4]: *** [Makefile:1: Foo.o] Error 1"]
    found, other = o.parse_errors(lines, ROOT)
    assert [f[0] for f in found] == ["dom/base/Foo.cpp"] and other == 1


def test_paths_lose_the_checkout_and_the_objdirs_dots():
    assert o.clean_path("../../../dom/base/Foo.cpp", ROOT) == "dom/base/Foo.cpp"
    assert o.clean_path("%s/dom/Foo.cpp" % ROOT, ROOT) == "dom/Foo.cpp"
    assert o.clean_path("C:\\src\\x\\a.cpp", "C:\\src\\x") == "a.cpp"


def test_summary_lists_the_errors_by_file_and_says_red():
    text = o.render("linux-x86_64", ["dom/base"], [("dom/base/Foo.cpp", 12, "bad | pipe")], ["dom/base"], [])
    assert text.startswith("❌ **linux-x86_64** objects: 1 directories, 1 errors in 1 files")
    assert "| `dom/base/Foo.cpp` | 12 | bad \\| pipe |" in text
    green = o.render("win-x86_64", ["dom/base"], [], [], [])
    assert green.startswith("✅")
    assert o.annotations([("a.cpp", 2, "100% bad")]) == ["::error file=a.cpp,line=2::100%25 bad"]


# ── 2. the directories ──────────────────────────────────────────────────────────────────────

def test_directories_come_from_the_files_that_are_compiled():
    made = {"dom/base", "dom/base/test/gtest", "gfx/thebes", "toolkit/library"}
    files = ["dom/base/Foo.cpp", "dom/base/nsFoo.h", "dom/base/test/gtest/TestStealthA.cpp", "dom/base/test/gtest/moz.build",
             "gfx/thebes/sub/deep/Parent.cpp",            # listed by gfx/thebes's moz.build: the parent's object
             "dom/system/windows/Win.cpp",                # a directory this build does not configure: climbs to a parent that has one, none here
             "gfx/thebes/data.json", "browser/fonts/a.ttf", "scripts/x.py", "toolkit/library/rust/shared/lib.rs",
             "toolkit/library/gkrust.mozbuild", "moz.build", "Foo.cpp"]
    dirs, outside = o.touched_dirs(files, made.__contains__)
    assert dirs == ["dom/base", "dom/base/test/gtest", "gfx/thebes", "toolkit/library"]
    assert outside == ["Foo.cpp", "dom/system/windows/Win.cpp", "moz.build"]


def test_a_deleted_file_still_names_the_directory_that_exists():
    assert o.touched_dirs(["gfx/gone/Old.cpp"], {"gfx"}.__contains__) == (["gfx"], [])


# ── our sources with no object ──────────────────────────────────────────────────────────────

def test_our_sources_with_no_object_are_listed_with_the_unified_file_that_holds_them():
    with tempfile.TemporaryDirectory() as tmp:
        objdir = Path(tmp)
        write(objdir / "a/Alone.obj")
        write(objdir / "a/Unified_cpp_a0.cpp", '#include "../../../a/Made.cpp"\n')
        write(objdir / "a/Unified_cpp_a0.o")
        write(objdir / "a/Unified_cpp_a1.cpp", '#include "../../../a/Broken.cpp"\n#include "/build/src/a/sub/Deep.cpp"\n')
        ours = ["a/Alone.cpp", "a/Made.cpp", "a/Broken.cpp", "a/sub/Deep.cpp", "a/WinOnly.cpp", "a/Header.h", "b/x.py"]
        assert o.missing_objects(objdir, ours) == [("a/Broken.cpp", "a/Unified_cpp_a1.cpp"), ("a/WinOnly.cpp", ""),
                                                   ("a/sub/Deep.cpp", "a/Unified_cpp_a1.cpp")]


def test_the_list_is_at_the_end_of_the_summary_and_is_not_the_verdict():
    code, text, _, _ = run_step()
    assert code == 0 and text.startswith("✅")
    assert text.rstrip().endswith("our sources with no object (1):\n\n- `dom/base/test/gtest/TestStealthA.cpp`: "
                                  "no object, and no unified file of this build lists it")


# ── 3. mach stops at the first directory that fails ─────────────────────────────────────────

class FakeMach:
    """`./mach build`: runs the targets in order and stops at the first that fails, as building.py does."""

    def __init__(self, broken):
        self.broken, self.calls = broken, []

    def __call__(self, args, log):
        self.calls.append(list(args))
        lines = []
        assert args[:2] == ["-C", "."], "the directories are top-level targets of the compile graph, so they keep their dependencies"
        for target in args[2:]:
            d = target.rsplit("/", 1)[0]
            if d in self.broken:
                lines.append("%s/%s/File.cpp:%d:1: error: %s" % (ROOT, d, len(d), self.broken[d]))
                return 2, lines
        return 0, lines


def test_a_green_batch_is_one_mach_run():
    mach = FakeMach({})
    assert o.build_objects(["a", "b", "c"], mach, None)[:2] == (0, [])
    assert mach.calls == [["-C", ".", "a/target-objects", "b/target-objects", "c/target-objects"]]


def test_a_failing_directory_does_not_hide_the_others():
    mach = FakeMach({"b": "first", "c": "second"})
    code, failed, lines = o.build_objects(["a", "b", "c"], mach, None)
    assert code == 1 and [d for d, _ in failed] == ["b", "c"]
    found, _ = o.parse_errors(lines, ROOT)
    assert {(f[0], f[2]) for f in found} == {("b/File.cpp", "first"), ("c/File.cpp", "second")}
    # the batch, then each directory alone
    assert mach.calls[0] == ["-C", ".", "a/target-objects", "b/target-objects", "c/target-objects"] and len(mach.calls) == 4


# ── 4. the whole step, on a git history ─────────────────────────────────────────────────────

def git(where, *args):
    env = dict(os.environ, GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t", GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t")
    return subprocess.run(["git", "-C", str(where), *args], check=True, capture_output=True, text=True, env=env).stdout


def write(path: Path, text="x\n"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def make_tree(root: Path, tagged: bool, nodes_of=("dom/base", "dom/base/test/gtest", "gfx/thebes")):
    """The Mozilla tag's commit, then the series on it: ours (a gtest, a source) and Mozilla's (a header, a script)."""
    git(root, "init", "-q")
    write(root / "dom/base/Old.cpp")
    write(root / "gfx/thebes/Keep.cpp")
    write(root / "toolkit/x.py")
    git(root, "add", "-A")
    git(root, "commit", "-q", "-m", "tag")
    if tagged:
        git(root, "tag", "FIREFOX_X_RELEASE")
    write(root / "dom/base/Old.cpp", "changed\n")
    write(root / "dom/base/test/gtest/TestStealthA.cpp")
    write(root / "gfx/thebes/nsB.h")
    write(root / "toolkit/x.py", "changed\n")
    git(root, "add", "-A")
    git(root, "commit", "-q", "-m", "series")
    write(root / ".series/UPSTREAM.json", json.dumps({"mozilla_tag": "FIREFOX_X_RELEASE"}))
    # The backend's root.mk: the compile graph's nodes (a directory with no objects has none), the value on continuation lines as the backend writes long ones.
    nodes = ["%s/target-objects" % d for d in nodes_of] + ["layout/base/target-objects", "dom/base/target"]
    write(root / "obj-rel/root.mk", "pre_compile_targets := a/pre-compile\ncompile_targets := %s \\\n  %s\nsyms_targets := x/syms\n"
          % (" ".join(nodes[:2]), " ".join(nodes[2:])))


def run_step(broken=None, tagged=True, export_code=0, series_empty=False, strict=True, nodes_of=("dom/base", "dom/base/test/gtest", "gfx/thebes")):
    """(exit code, summary text, events, the targets mach was given) of main() on a fresh tree."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        make_tree(root, tagged, nodes_of)
        summary = root / "summary.md"
        old = (Path.cwd(), phase.EVENTS, phase.LOGS, os.environ.get("GITHUB_STEP_SUMMARY"), os.environ.get("CI_LEG"))
        os.chdir(root)
        phase.EVENTS, phase.LOGS = root / "events.jsonl", root / "logs"
        os.environ["GITHUB_STEP_SUMMARY"], os.environ["CI_LEG"] = str(summary), "linux-x86_64"
        mach = FakeMach(broken or {})
        calls = []

        def wrapped(args, log):
            calls.append(list(args))
            if args == ["pre-export", "export"]:
                return export_code, ["export failed"] if export_code else []
            return mach(args, log)

        try:
            args = (["--base", "HEAD"] if series_empty else []) + (["--strict"] if strict else [])
            code = o.main(args, mach=wrapped)
            text = summary.read_text(encoding="utf-8") if summary.exists() else ""
            events = [json.loads(l) for l in (root / "events.jsonl").read_text(encoding="utf-8").splitlines()]
        finally:
            os.chdir(old[0])
            phase.EVENTS, phase.LOGS = old[1], old[2]
            for key, value in (("GITHUB_STEP_SUMMARY", old[3]), ("CI_LEG", old[4])):
                if value is None:
                    os.environ.pop(key, None)
                else:
                    os.environ[key] = value
        return code, text, events, calls


def test_the_step_compiles_the_directories_the_series_touches_and_is_green():
    code, text, events, calls = run_step()
    assert code == 0 and text.startswith("✅ **linux-x86_64** objects: 3 directories")
    # the export tier first; then one run for the directories of the series (Mozilla's dom/base and gfx/thebes, our gtest directory), never toolkit (a script)
    assert calls == [["pre-export", "export"],
                     ["-C", ".", "dom/base/target-objects", "dom/base/test/gtest/target-objects", "gfx/thebes/target-objects"]]
    assert [e["event"] for e in events] == ["start", "end"] and events[-1]["exit"] == 0


def test_the_tags_commit_is_found_without_a_ref_for_the_tag():
    """On a node that shares the fetch there is no refs/tags/<tag>: the root of the tree's history is the same commit."""
    code, _, _, calls = run_step(tagged=False)
    assert code == 0 and calls[1][2] == "dom/base/target-objects"


def test_every_error_of_every_directory_is_in_the_summary_and_the_step_fails():
    code, text, events, calls = run_step({"dom/base": "one", "gfx/thebes": "two"})
    assert code == 1
    assert "dom/base/File.cpp" in text and "gfx/thebes/File.cpp" in text and "❌" in text
    assert "dom/base/test/gtest/File.cpp" not in text            # a directory that compiled is not an error
    assert events[-1]["event"] == "end" and events[-1]["exit"] == 1 and len(events[-1]["errors"]) == 2
    assert len(calls) == 1 + 1 + 3                              # the tiers, the batch, each of the three alone


def test_a_failed_export_stops_the_step_red_with_nothing_compiled():
    code, text, events, calls = run_step(export_code=2)
    assert code == 1 and calls == [["pre-export", "export"]] and "❌" in text


def test_a_series_that_changes_no_directory_is_an_error_and_not_a_green_nothing():
    code, _, _, calls = run_step(series_empty=True)
    assert code == 1 and calls == [["pre-export", "export"]]


def test_the_tiers_are_the_two_the_build_runs_before_it_compiles():
    """`export` alone left dist/include empty (run 44942834683): pre-export installs it (Makefile.in:55-59), then export adds the generated headers, in that order."""
    _, _, _, calls = run_step()
    assert calls[0] == ["pre-export", "export"]


def test_a_directory_with_no_objects_is_not_a_target_and_is_said():
    """gfx/thebes has no node in this graph: its header climbs to a parent that has none either, and the file is listed as outside."""
    code, text, _, calls = run_step(nodes_of=("dom/base", "dom/base/test/gtest"))
    assert code == 0 and calls[1] == ["-C", ".", "dom/base/target-objects", "dom/base/test/gtest/target-objects"]
    assert "gfx/thebes/nsB.h" in text


def test_root_mk_compile_targets_are_read_across_continuation_lines():
    with tempfile.TemporaryDirectory() as tmp:
        write(Path(tmp) / "root.mk", "compile_targets := a/target-objects b/target \\\n  c/target-objects\nother := d/target-objects\n")
        assert o.compile_targets(Path(tmp)) == {"a/target-objects", "b/target", "c/target-objects"}
        write(Path(tmp) / "root.mk", "nothing := 1\n")
        try:
            o.compile_targets(Path(tmp))
        except SystemExit:
            pass
        else:
            raise AssertionError("an objdir without compile_targets must refuse")


def test_a_whole_candidate_never_loses_the_leg_to_this_step_and_the_compile_only_one_does():
    errors = {"dom/base": "one"}
    code, text, events, _ = run_step(errors, strict=False)
    assert code == 0 and "dom/base/File.cpp" in text and "does not fail the leg" in text
    assert events[-1]["exit"] == 0 and events[-1]["found"] == 1
    code, text, events, _ = run_step(errors, strict=True)
    assert code == 1 and "does not fail the leg" not in text and events[-1]["exit"] == 1
    # a failed export or an empty list is the same: reported, and only --strict fails
    assert run_step(export_code=2, strict=False)[0] == 0 and run_step(export_code=2, strict=True)[0] == 1
    assert run_step(series_empty=True, strict=False)[0] == 0


def test_annotations_are_warnings_when_the_step_does_not_fail():
    assert o.annotations([("a.cpp", 2, "bad")], "warning") == ["::warning file=a.cpp,line=2::bad"]


# ── the missing *Inlines.h include ──────────────────────────────────────────────────────────

# The lines of candidate 51237677265: green in both legs' compiles, then the Windows link failed.
UNDEFINED_INLINE = [
    " 0:40.91 W %s/dom/base/nsINode.h(1502,33): warning: inline function 'nsINode::GetFlattenedTreeParentElement' is not defined [-Wundefined-inline]" % ROOT,
    " 0:40.91 W  1502 |   inline mozilla::dom::Element* GetFlattenedTreeParentElement() const;",
    " 0:40.91 W       |                                 ^",
    " 0:40.91 W %s/juggler/scroll/nsJugglerScroll.cpp(31,67): note: used here" % ROOT,
    " 1:12.17 W warning: dom/base/nsINode.h:1502:33 [-Wundefined-inline] inline function 'nsINode::GetFlattenedTreeParentElement' is not defined",
]


def _says_the_missing_include(text: str):
    assert "dom/base/nsINode.h" in text and "nsINode::GetFlattenedTreeParentElement" in text
    assert "missing *Inlines.h include" in text


def test_an_undefined_inline_warning_fails_the_compile_only_step():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        make_tree(root, True)
        old = (Path.cwd(), phase.EVENTS, phase.LOGS, os.environ.pop("GITHUB_STEP_SUMMARY", None))
        os.chdir(root)
        phase.EVENTS, phase.LOGS = root / "events.jsonl", root / "logs"
        os.environ["GITHUB_STEP_SUMMARY"] = str(root / "summary.md")
        try:
            code = o.main(["--strict"], mach=lambda args, log: (0, list(UNDEFINED_INLINE) if args[0] == "-C" else []))
            text = (root / "summary.md").read_text(encoding="utf-8")
        finally:
            os.chdir(old[0])
            phase.EVENTS, phase.LOGS = old[1], old[2]
            os.environ.pop("GITHUB_STEP_SUMMARY", None)
            if old[3] is not None:
                os.environ["GITHUB_STEP_SUMMARY"] = old[3]
    assert code == 1 and "1 errors in 1 files" in text
    _says_the_missing_include(text)


def _build_phase(printed: list, objects_log: list = ()) -> tuple:
    """(exit code, summary) of the Build step's phase on a command that succeeds and prints these lines."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        old = (phase.EVENTS, phase.LOGS, os.environ.get("GITHUB_STEP_SUMMARY"))
        phase.EVENTS, phase.LOGS = root / "events.jsonl", root / "logs"
        os.environ["GITHUB_STEP_SUMMARY"] = str(root / "summary.md")
        if objects_log:
            write(root / "logs" / "objects.log", "\n".join(objects_log) + "\n")
        try:
            code = phase.run("build", [sys.executable, "-c", "print(%r)" % "\n".join(printed)])
            text = (root / "summary.md").read_text(encoding="utf-8")
        finally:
            phase.EVENTS, phase.LOGS = old[0], old[1]
            os.environ.pop("GITHUB_STEP_SUMMARY", None)
            if old[2] is not None:
                os.environ["GITHUB_STEP_SUMMARY"] = old[2]
    return code, text


def test_an_undefined_inline_warning_fails_the_build_that_succeeds():
    code, text = _build_phase(UNDEFINED_INLINE)
    assert code == 1
    _says_the_missing_include(text)
    assert _build_phase([" 0:45.12 W a/B.cpp:1:1: warning: unused variable 'x' [-Wunused-variable]"])[0] == 0


def test_an_undefined_inline_warning_of_the_objects_step_fails_the_build():
    """In a whole candidate the objects step compiles the file, so the build does not print the warning again."""
    code, text = _build_phase(["compiled"], objects_log=UNDEFINED_INLINE)
    assert code == 1
    _says_the_missing_include(text)


# ── 5. the gtest filter and the platforms ───────────────────────────────────────────────────

def _rows():
    return gtest_suites.load(SUITES_FILE)


def _series_with(tmp: Path, rows: list) -> Path:
    """A series' tree as the jobs have it: tools/gtest-suites.json at the root and the CI scripts under platform/ci/src/scripts/ci/. -> the copy of gtest_run.py."""
    (tmp / "tools").mkdir(parents=True)
    (tmp / "tools" / "gtest-suites.json").write_text(json.dumps(rows, indent=1) + "\n", encoding="utf-8")
    scripts = tmp / "platform" / "ci" / "src" / "scripts" / "ci"
    scripts.mkdir(parents=True)
    for name in ("gtest_run.py", "gtest_suites.py"):
        shutil.copy(HERE / name, scripts / name)
    return scripts / "gtest_run.py"


def _load_as_the_judge_does(path: Path):
    """tools/hook_tests_judge.py loads the gtest_run.py a job ran by its path, for its NOT_ON and NOT_ON_TESTS."""
    spec = importlib.util.spec_from_file_location("gtest_run_for_judge", str(path))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_the_default_filter_names_every_suite_of_the_series_list_and_nothing_else():
    rows = _rows()
    named = release_plan.suites_json.default_filter(rows).split(":")
    assert named == ["%s.*" % row["suite"] for row in rows]
    assert "StealthBundleFTFace.*" in named and "StealthStartupCache.*" not in named
    grown = rows + [{"suite": "StealthANewSuite", "windows_only": False, "linux_only": False}]
    assert gtest_suites.default_filter(grown).split(":")[-1] == "StealthANewSuite.*" and gtest_suites.default_filter(grown).count(":") == len(rows)


def test_a_suite_of_one_platform_is_not_missing_on_the_other_and_the_real_case_is_in_it():
    rows = _rows()
    default = gtest_suites.default_filter(rows)
    absent = gtest_run.not_on(rows)
    # the real case: StealthBundleFTFace is Linux-only, and a Windows leg that named it said "the filter names suites that are not there"
    assert "StealthBundleFTFace" in absent["win"] and "StealthBundleFTFace" not in absent["linux"]
    on_win = ["StealthBundledCollection", "StealthFontList", "StealthWebGPUAdapter", "StealthMediaDeclaration"]
    on_linux = ["StealthFcFontList", "StealthFontMetrics", "StealthMediaDeclaration"]
    missing_on_win = gtest_run.missing_suites(default, on_win, absent["win"])
    missing_on_linux = gtest_run.missing_suites(default, on_linux, absent["linux"])
    assert "StealthBundleFTFace" not in missing_on_win and "StealthFcFontList" not in missing_on_win and "StealthFontMetrics" not in missing_on_win
    assert "StealthBundledCollection" not in missing_on_linux and "StealthBundleDWrite" not in missing_on_linux and "StealthWebGPUAdapter" not in missing_on_linux
    assert "StealthBundleFTFace" in missing_on_linux          # a suite this platform has, absent: that is the error
    assert "StealthAudioNoise" in missing_on_win and "StealthAudioNoise" in missing_on_linux       # a suite both platforms have, absent
    # a suite that no hand list ever held, marked for one platform: the other platform does not ask for it
    rows = rows + [{"suite": "StealthANewLinuxSuite", "windows_only": False, "linux_only": True}, {"suite": "StealthANewWindowsSuite", "windows_only": True, "linux_only": False}]
    absent = gtest_run.not_on(rows)
    assert gtest_run.missing_suites(gtest_suites.default_filter(rows), on_win, absent["win"]).count("StealthANewLinuxSuite") == 0
    assert gtest_run.missing_suites(gtest_suites.default_filter(rows), on_linux, absent["linux"]).count("StealthANewWindowsSuite") == 0
    assert "StealthANewWindowsSuite" in gtest_run.missing_suites(gtest_suites.default_filter(rows), on_win, absent["win"])


def test_the_series_judge_reads_the_same_table_from_NOT_ON():
    with tempfile.TemporaryDirectory() as tmp:
        rows = _rows() + [{"suite": "StealthANewLinuxSuite", "windows_only": False, "linux_only": True}]
        for row in rows:
            if row["suite"] == "StealthGLMultisample":
                row["windows_only_tests"] = ["BasicRenderDriverBlendsIntoAMultisampledTarget"]
        module = _load_as_the_judge_does(_series_with(Path(tmp), rows))
        assert module.NOT_ON["win"] == {"StealthBundleFTFace", "StealthFcBundleFonts", "StealthFcFontList", "StealthFontMetrics", "StealthGlyphCoverage",
                                        "StealthWebGPUBundledVulkan", "StealthANewLinuxSuite"}
        assert module.NOT_ON["linux"] == {"StealthBundleDWrite", "StealthBundledCollection", "StealthFontList", "StealthTextQuality", "StealthWebGPUAdapter",
                                          "StealthWindowInputDesktop"}
        assert "StealthGLMultisample.BasicRenderDriverBlendsIntoAMultisampledTarget" in module.NOT_ON_TESTS["linux"]    # the single tests are the file's too


def _suite(name: str, **extra) -> dict:
    return dict({"suite": name, "windows_only": False, "linux_only": False}, **extra)


def test_NOT_ON_TESTS_is_what_the_series_list_says_and_no_table_of_the_file():
    rows = [_suite("StealthANewSuite", windows_only_tests=["OnlyOnWindows", "ThenAnotherOnWindows"], linux_only_tests=["OnlyOnLinux"]),
            _suite("StealthAnotherNewSuite", linux_only_tests=["AlsoOnlyOnLinux"]), _suite("StealthAWindowsSuite", windows_only=True), _suite("StealthAPlainSuite")]
    expected = {"linux": {"StealthANewSuite.OnlyOnWindows", "StealthANewSuite.ThenAnotherOnWindows"},
                "win": {"StealthANewSuite.OnlyOnLinux", "StealthAnotherNewSuite.AlsoOnlyOnLinux"}}
    with tempfile.TemporaryDirectory() as tmp:
        module = _load_as_the_judge_does(_series_with(Path(tmp), rows))
        assert module.NOT_ON_TESTS == expected
        assert module.NOT_ON == {"linux": {"StealthAWindowsSuite"}, "win": set()}
    with tempfile.TemporaryDirectory() as tmp:
        module = _load_as_the_judge_does(_series_with(Path(tmp), [_suite("StealthAPlainSuite")]))
        assert module.NOT_ON_TESTS == {"linux": set(), "win": set()}
    with tempfile.TemporaryDirectory() as tmp:        # outside a series: the same AttributeError as NOT_ON's, with the reason
        deep = Path(tmp) / "a" / "b" / "c" / "d" / "e" / "f"
        deep.mkdir(parents=True)
        for name in ("gtest_run.py", "gtest_suites.py"):
            shutil.copy(HERE / name, deep / name)
        module = _load_as_the_judge_does(deep / "gtest_run.py")
        try:
            module.NOT_ON_TESTS
        except AttributeError as exc:
            assert "NOT_ON_TESTS" in str(exc) and "tools/gtest-suites.json" in str(exc)
        else:
            raise AssertionError("a gtest_run.py outside a series had a NOT_ON_TESTS")


def test_absent_tests_are_the_tests_the_other_platform_builds_alone():
    rows = [_suite("StealthASuite", windows_only_tests=["OnWindows"], linux_only_tests=["OnLinux", "OnLinuxToo"]), _suite("StealthBSuite", windows_only_tests=["AlsoOnWindows"]),
            _suite("StealthCSuite")]
    assert gtest_suites.absent_tests(rows, "linux") == {"StealthASuite.OnWindows", "StealthBSuite.AlsoOnWindows"}
    assert gtest_suites.absent_tests(rows, "win") == {"StealthASuite.OnLinux", "StealthASuite.OnLinuxToo"}
    assert gtest_suites.absent_tests([_suite("StealthCSuite")], "win") == set()
    assert gtest_suites.absent_tests(gtest_suites.parse(json.dumps(rows)), "linux") == gtest_suites.absent_tests(rows, "linux")
    try:
        gtest_suites.absent_tests(rows, "mac")
    except ValueError:
        pass
    else:
        raise AssertionError("a platform that is neither linux nor win was taken")


def test_a_record_with_tests_that_are_not_what_the_series_writes_is_refused_with_the_reason():
    one = _suite("StealthASuite", windows_only_tests=["B", "C"], linux_only_tests=["D"])
    assert gtest_suites.parse(json.dumps([one])) == [one]       # the shape that is accepted
    cases = (("a key that is not the series'", _suite("StealthASuite", mac_only_tests=["A"]), "has a key that is not one of the series'"),
             ("a key for a test list that is not a list", _suite("StealthASuite", windows_only_tests="A"), "not a list of test names"),
             ("a test name that is not a string", _suite("StealthASuite", windows_only_tests=[1]), "not a list of test names"),
             ("a name with the suite in it", _suite("StealthASuite", windows_only_tests=["StealthASuite.A"]), "not a list of test names"),
             ("an empty list", _suite("StealthASuite", linux_only_tests=[]), "is empty"),
             ("a list that is not sorted", _suite("StealthASuite", windows_only_tests=["B", "A"]), "is not sorted"),
             ("a name twice", _suite("StealthASuite", linux_only_tests=["A", "A"]), "names a test twice"),
             ("a name in both lists", _suite("StealthASuite", windows_only_tests=["A", "B"], linux_only_tests=["B", "C"]), "on no platform"),
             ("tests on a Windows-only suite", _suite("StealthASuite", windows_only=True, windows_only_tests=["A"]), "one platform only"),
             ("tests on a Linux-only suite", _suite("StealthASuite", linux_only=True, linux_only_tests=["A"]), "one platform only"))
    for what, row, reason in cases:
        try:
            gtest_suites.parse(json.dumps([row]))
        except gtest_suites.Unavailable as exc:
            assert reason in str(exc) and "StealthASuite" in str(exc), "%s: %s" % (what, exc)
        else:
            raise AssertionError("%s was taken as the series' list" % what)
    try:      # the keys a suite must have are still all of {suite, windows_only, linux_only}
        gtest_suites.parse(json.dumps([{"suite": "StealthASuite", "windows_only_tests": ["A"]}]))
    except gtest_suites.Unavailable as exc:
        assert "record 0" in str(exc)
    else:
        raise AssertionError("a record with no windows_only and linux_only was taken")


def test_no_module_docstring_of_scripts_ci_says_a_paragraph_twice():
    import ast
    import warnings
    repeated = []
    for path in sorted(HERE.glob("*.py")):
        with warnings.catch_warnings():       # another file's escapes are not this case's business
            warnings.simplefilter("ignore")
            doc = ast.get_docstring(ast.parse(path.read_text(encoding="utf-8")))
        seen = set()
        for paragraph in (" ".join(p.split()) for p in (doc or "").split(chr(10) * 2)):
            if len(paragraph) >= 80 and paragraph in seen:
                repeated.append("%s: %s..." % (path.name, paragraph[:60]))
            seen.add(paragraph)
    assert not repeated, "a docstring that says a paragraph twice: %s" % repeated


def test_a_gtest_run_that_cannot_read_the_series_list_is_red_with_the_reason():
    with tempfile.TemporaryDirectory() as tmp:
        deep = Path(tmp) / "a" / "b" / "c" / "d" / "e" / "f"
        deep.mkdir(parents=True)
        shutil.copy(HERE / "gtest_run.py", deep / "gtest_run.py")
        shutil.copy(HERE / "gtest_suites.py", deep / "gtest_suites.py")
        module = _load_as_the_judge_does(deep / "gtest_run.py")
        try:
            module.NOT_ON
        except AttributeError as exc:
            assert "tools/gtest-suites.json" in str(exc)
        else:
            raise AssertionError("a gtest_run.py outside a series had a NOT_ON")
        assert not hasattr(module, "WINDOWS_ONLY") and not hasattr(module, "LINUX_ONLY")
    said = []
    assert gtest_run.run(Path(tmp) / "nothing", "StealthA.*", out=said.append) == 2 and "tools/gtest-suites.json" in said[0]
    for text, reason in (("", "not JSON"), ("[]", "non-empty array"), ('[{"suite": "A"}]', "record 0"),
                         ('[{"suite": "A", "windows_only": true, "linux_only": true}]', "on no platform"),
                         ('[{"suite": "A", "windows_only": false, "linux_only": false}, {"suite": "A", "windows_only": false, "linux_only": false}]', "twice")):
        try:
            gtest_suites.parse(text)
        except gtest_suites.Unavailable as exc:
            assert reason in str(exc)
        else:
            raise AssertionError("%r was taken as the series' list" % text)
    for missing in (None, "", str(SUITES_FILE) + ".gone"):
        try:
            gtest_suites.load(missing)
        except gtest_suites.Unavailable as exc:
            assert "tools/gtest-suites.json" in str(exc) or "gone" in str(exc)
        else:
            raise AssertionError("a list that is not there was taken")


def main() -> int:
    failures = 0
    tests = [(n, f) for n, f in sorted(globals().items()) if n.startswith("test_") and callable(f)]
    for name, fn in tests:
        try:
            fn()
        except Exception as exc:  # noqa: BLE001
            print("FAIL  %s: %s: %s" % (name, type(exc).__name__, exc))
            failures += 1
        else:
            print("ok    %s" % name)
    print("%d/%d cases as expected" % (len(tests) - failures, len(tests)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
