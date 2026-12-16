#!/usr/bin/env python3
"""scripts/ci/py_junit.py: which python tests of ours the `checks` job runs with pytest.

Red cases first: a Mozilla test of the tree is not ours and is not listed, a file of ours that the tree does not have is not listed, a script with nothing for
pytest to collect is not listed, scripts/ci/ is left out, a series with none of ours exits 1 (a `checks` step with no test must not be green).

    python3 scripts/ci/test_py_junit.py
"""
from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import py_junit as pj  # noqa: E402


def put(root: Path, rel: str, text: str = "def test_x():\n    pass\n") -> None:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def cases() -> list:
    out = []

    def add(name, ok):
        out.append(("py_junit: " + name, bool(ok)))

    with tempfile.TemporaryDirectory() as tmp:
        series, tree = Path(tmp) / "series", Path(tmp) / "tree"
        for rel in ("modules/libpref/test/test_stealth_a.py", "scripts/test_b.py", "scripts/ci/test_c.py",
                    "modules/libpref/test/test_not_in_tree.py", "scripts/test_main_only.py"):
            put(series / "grp" / "fold" / "src", rel, "import sys\nassert True\n" if rel.endswith("main_only.py") else "def test_x():\n    pass\n")
            if "not_in_tree" not in rel:
                put(tree, rel)
        put(tree, "browser/components/x/marionette/test_mozilla.py")
        put(series / "grp" / "other" / "src", "tools/test_class_style.py", "class TestIt:\n    def test_a(self):\n        pass\n")
        put(tree, "tools/test_class_style.py")
        put(series / "fingerprint" / "area" / "deep" / "src", "tools/test_three_deep.py")
        put(tree, "tools/test_three_deep.py")
        add("the tests of ours with something to collect are listed, sorted, as paths in the tree (a feature three deep too)",
            pj.ours(series, tree) == ["modules/libpref/test/test_stealth_a.py", "scripts/test_b.py", "tools/test_class_style.py",
                                      "tools/test_three_deep.py"])
        add("scripts/ci/ is left out", not any(p.startswith(pj.SKIPPED) for p in pj.ours(series, tree)))
        add("a Mozilla test of the tree (not in the series' src) is not listed", "browser/components/x/marionette/test_mozilla.py" not in pj.ours(series, tree))
        add("a file of ours that the tree does not have, and a script with no `def test_`, are not listed",
            "modules/libpref/test/test_not_in_tree.py" not in pj.ours(series, tree) and "scripts/test_main_only.py" not in pj.ours(series, tree))
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            code = pj.main(["list", "--series", str(series), "--tree", str(tree)])
        add("main prints the list and exits 0", code == 0 and buf.getvalue().split() == pj.ours(series, tree))

    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / "series" / "g" / "f" / "src").mkdir(parents=True)
        with contextlib.redirect_stderr(io.StringIO()):
            code = pj.main(["list", "--series", str(Path(tmp) / "series"), "--tree", str(Path(tmp))])
        add("a series with no python test of ours exits 1 (a step with no test is not green)", code == 1)

    # --- `ran`: the junit of the checks' pytest holds a test that ran
    def junit(body: str) -> str:
        return '<?xml version="1.0"?><testsuites><testsuite name="pytest">%s</testsuite></testsuites>' % body

    err = '<testcase classname="" name="scripts.test_a"><error message="collection failure">ModuleNotFoundError: No module named fontTools</error></testcase>'
    passed = '<testcase classname="scripts.test_b" name="test_x"/>'
    failed = '<testcase classname="scripts.test_b" name="test_y"><failure message="assert 1 == 2">boom</failure></testcase>'
    with tempfile.TemporaryDirectory() as tmp:
        def run(body=None):
            path = Path(tmp) / "t.xml"
            if path.exists():
                path.unlink()
            if body is not None:
                path.write_text(junit(body), encoding="utf-8")
            err_out = io.StringIO()
            with contextlib.redirect_stderr(err_out):
                code = pj.main(["ran", str(path)])
            return code, err_out.getvalue()

        code, msg = run(err + err.replace("test_a", "test_c"))
        add("ran: only collection errors is red, and the message names them", code == 1 and "scripts.test_a" in msg and "scripts.test_c" in msg and "fontTools" in msg)
        add("ran: a junit with no testcase is red", run("")[0] == 1)
        add("ran: one passed test among the errors is green", run(err + passed)[0] == 0)
        add("ran: a failed test is green, it ran (its verdict is the judge's)", run(failed)[0] == 0 and run(err + failed)[0] == 0)
        add("ran: a missing file is red", run(None)[0] == 1)

    # --- the plan's own tests (scripts/ci/test_ci.py --junit): one testcase per case, named so that a registry row finds it
    FLAGS = "test_the_flags_page_is_explained_by_a_changed_mozconfig_or_the_ci_layer_of_it"

    def green():
        pass

    def red():
        assert 1 == 2, "the flags page is not explained"

    ns = {FLAGS: green, "test_a_red_one": red, "helper_not_a_test": green, "ROOT": 1}
    got = pj.cases_of(ns, "package A/B: ")
    add("cases_of: the test_* functions, in name order, as (title, ok) pairs (what every cases() returns: `for title, ok in found` still works) that also carry the function's name; "
        "the title is the label + the name without test_, underscores as spaces",
        [tuple(c) for c in got] == [("package A/B: a red one", False), ("package A/B: the flags page is explained by a changed mozconfig or the ci layer of it", True)]
        and [c.name for c in got] == ["test_a_red_one", FLAGS] and all(isinstance(c, tuple) and len(c) == 2 for c in got))
    add("cases_of: a failed assertion is a red case with its traceback as the detail, a green one has none",
        "the flags page is not explained" in got[0].detail and "AssertionError" in got[0].detail and got[1].detail == "")

    def root_of(path: Path) -> ET.Element:
        return ET.parse(path).getroot()

    with tempfile.TemporaryDirectory() as tmp:
        target = Path(tmp) / "junit-py" / "checks" / "plan-tests.xml"  # the folder does not exist yet: the writer makes it
        entries = [("test_ab_package", c) for c in got] + [("test_ci", ("asset names as the release has always published them", True)),
                                                         ("test_ci", ("a hand-written case that fails", False))]
        pj.write_cases(target, entries)
        found = list(root_of(target).iter("testcase"))
        by = {(c.get("classname"), c.get("name")): c for c in found}
        add("write_cases: one testcase per case, classname the module's dotted path in the tree (scripts.ci.<module>), name the test function; a hand-written case, which has no function, is named by its title",
            len(found) == len(entries) == 4 and set(by) == {("scripts.ci.test_ab_package", "test_a_red_one"), ("scripts.ci.test_ab_package", FLAGS),
                                                            ("scripts.ci.test_ci", "asset names as the release has always published them"),
                                                            ("scripts.ci.test_ci", "a hand-written case that fails")})
        red_case = by[("scripts.ci.test_ab_package", "test_a_red_one")]
        suite = root_of(target).find("testsuite")
        add("write_cases: a case that failed is a <failure> carrying its text, one that passed has no child, and the suite counts them (the file is there although cases failed)",
            red_case.find("failure") is not None and "the flags page is not explained" in red_case.find("failure").text and red_case.find("error") is None
            and list(by[("scripts.ci.test_ab_package", FLAGS)]) == [] and by[("scripts.ci.test_ci", "a hand-written case that fails")].find("failure") is not None
            and suite.get("tests") == "4" and suite.get("failures") == "2" and suite.get("errors") == "0")

        # a module that stops (an exception out of its cases()) is an <error>, whatever the other modules did
        try:
            raise RuntimeError("boom in cases()")
        except RuntimeError:
            stopped = pj.stopped("test_gate_legs")
        pj.write_cases(target, [("test_gate_legs", c) for c in stopped])
        err = list(root_of(target).iter("testcase"))
        add("write_cases: a module that stopped is one <error> testcase of its classname, with the traceback, not a <failure>",
            len(err) == 1 and err[0].get("classname") == "scripts.ci.test_gate_legs" and err[0].find("error") is not None and err[0].find("failure") is None
            and "boom in cases()" in err[0].find("error").text and root_of(target).find("testsuite").get("errors") == "1")
        pj.write_cases(target, [("test_ci", ("a title with a control character \x01 and è", False))])
        add("write_cases: a character XML cannot hold does not make the junit unreadable (it would be a missing junit: every row of it without a result)",
            len(list(root_of(target).iter("testcase"))) == 1)

        # the id the regression checker builds: core main's ci_skips.Case takes the classname's path up to the first module named test_* (or the longest prefix that is a file under the
        # root) as the file, the rest of the classname as the class, then the name: `<path>.py::<name>`; the registry row `tree:<that>` is matched after the prefix is cut
        pj.write_cases(target, [("test_ab_package", c) for c in got])
        case = next(c for c in root_of(target).iter("testcase") if c.get("name") == FLAGS)
        parts = case.get("classname").split(".")
        first = next(i for i, part in enumerate(parts) if part.startswith("test_"))
        node = "::".join(x for x in ("/".join(parts[:first + 1]) + ".py", "::".join(parts[first + 1:]), case.get("name")) if x)
        add("the node id of the flags-page test in this junit is scripts/ci/test_ab_package.py::" + FLAGS + " (the row `tree:` + that, os linux)",
            node == "scripts/ci/test_ab_package.py::" + FLAGS)

    import test_ab_package
    ab_source = (HERE / "test_ab_package.py").read_text(encoding="utf-8")
    add("test_ab_package: the flags-page test exists under that very name, and its cases() takes (title, name) from the function through py_junit.cases_of, not from a title turned back into a name",
        callable(getattr(test_ab_package, FLAGS, None)) and 'return py_junit.cases_of(globals(), "package A/B: ")' in ab_source and 'replace("_", " ")' not in ab_source)
    ci_source = (HERE / "test_ci.py").read_text(encoding="utf-8")
    add("test_ci.py: --junit writes the junit of every case (its own, each module's, the floors') before the verdict is printed, whatever the cases said; no module's cases() is called outside `safe`, "
        "which turns a module that raises into one errored case, so one module that stops neither hides the others nor ends the file with no junit",
        'if "--junit" in sys.argv:' in ci_source and 'py_junit.write_cases(sys.argv[sys.argv.index("--junit") + 1], entries)' in ci_source
        and ci_source.index("py_junit.write_cases(") < ci_source.index('print(("ok    "') and ".cases()" not in ci_source.replace("def cases()", "")
        and "py_junit.stopped(module)" in ci_source and ci_source.count('entries.append(("test_ci", cases[-1]))') == 2
        and "entries += [(module, case) for case in found]" in ci_source)
    return out


if __name__ == "__main__":
    results = cases()
    for label, ok in results:
        print(("ok    " if ok else "FAIL  ") + label)
    print("%d/%d cases as expected" % (sum(ok for _, ok in results), len(results)))
    sys.exit(0 if all(ok for _, ok in results) else 1)
