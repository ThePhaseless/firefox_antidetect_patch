"""prebuild check 17, proved through the command: `python tools/engine.py prebuild --checks 17` run on a git tree whose head adds gtest sources of ours is red
(with the rule line of check 17) on a constructor of a class or struct whose member initializer reads a member declared later in the class (members are
constructed in the order of their declaration: the read member is not constructed yet), and green when the initializer reads a member declared before it, a
parameter of the constructor (even one named like a later member) or nothing of the class, when the member is assigned in the body of the constructor, and on a
source outside the test directories.

The test runs the tool of the tree under test as a subprocess; it imports no function of the tool, and states no seconds.

    python -m pytest tools/tests/test_prebuild_check_17_member_init_order.py -q
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GTEST = "dom/media/gtest/TestStealthInit.cpp"
OUTSIDE = "dom/media/StealthInit.cpp"
RULE_LINE = "Rule: docs/decisions/test-01-no-seconds-in-tests.md"
SUMMARY = "prebuild 17 no member initializer reads a later member in our gtests: "
MARK = "// READ_HERE"

PREF_SAVED = """// A pref put back as it was.
struct PrefSaved {
  const char* mName;
  bool mHad;
  nsCString mOld;
  explicit PrefSaved(const char* aName) : mName(aName), mHad(NS_SUCCEEDED(Preferences::GetCString(aName, mOld))) {}  // READ_HERE
  ~PrefSaved() {
    if (mHad) {
      Preferences::SetCString(mName, mOld);
    }
  }
};
"""
THIS_ARROW = """class Counter {
 public:
  Counter() : mSeen(this->mTotal), mTotal(0) {}  // READ_HERE
  int mSeen;
  int mTotal;
};
"""
ADDRESS_OF = """struct Holder {
  int* mPtr;
  int mValue;
  Holder() : mPtr(&mValue), mValue(0) {}  // READ_HERE
};
"""
BRACE_INIT = """struct Pair {
  int mFirst;
  int mSecond;
  Pair() : mFirst{mSecond}, mSecond{1} {}  // READ_HERE
};
"""
MEMBERS_AFTER_THE_CONSTRUCTOR = """class Late {
 public:
  Late() : mA(mB + 1), mB(2) {}  // READ_HERE
  ~Late() = default;

 private:
  int mA;
  int mB;
};
"""
OUTSIDE_THE_CLASS = """class Remote {
 public:
  Remote();
  int mFirst;
  int mSecond;
};
Remote::Remote() : mFirst(mSecond), mSecond(3) {}  // READ_HERE
"""
IN_A_TEST_BODY = """TEST(StealthInit, LocalStruct) {
  struct Local {
    int mA;
    int mB;
    Local() : mA(mB), mB(0) {}  // READ_HERE
  };
  Local l;
}
"""
RIGHT_ORDER = """struct PrefSaved {
  const char* mName;
  nsCString mOld;
  bool mHad;
  explicit PrefSaved(const char* aName) : mName(aName), mHad(NS_SUCCEEDED(Preferences::GetCString(aName, mOld))) {}
};
struct Chain {
  int mA;
  int mB;
  int mC;
  Chain() : mA(1), mB(mA + 1), mC(mB + mA) {}
};
"""
ASSIGNED_IN_THE_BODY = """struct PrefSaved {
  const char* mName;
  bool mHad;
  nsCString mOld;
  explicit PrefSaved(const char* aName) : mName(aName), mHad(false) {
    mHad = NS_SUCCEEDED(Preferences::GetCString(aName, mOld));
  }
};
"""
SAME_NAME_AS_A_PARAMETER = """struct Named {
  int mA;
  int mB;
  Named(int mB) : mA(mB), mB(mB) {}
};
class Outside {
 public:
  Outside(int aTotal);
  int mCount;
  int aTotal;
};
Outside::Outside(int aTotal) : mCount(aTotal), aTotal(aTotal) {}
"""
EARLIER_MEMBER_AND_ITSELF = """struct Early {
  int mA;
  int mB;
  int mC;
  Early() : mA(1), mB(mA), mC(mC) {}
  explicit Early(const Early& aOther) : mA(aOther.mC), mB(aOther.mB), mC(aOther.mA) {}
};
"""
NOT_A_READ = """struct Lazy {
  int mA;
  std::function<int()> mFn;
  int mLater;
  Lazy() : mA(0), mFn([this] { return mLater; }), mLater(1) {}
  Lazy(int) : mA(sizeof(Lazy::mLater)), mFn(nullptr), mLater(2) {}
  // Lazy() : mA(mLater), mLater(1) {} in a comment
  const char* Text() { return "Lazy() : mA(mLater)"; }
  static int sStatic;
  Lazy(char) : mA(sStatic), mFn(nullptr), mLater(3) {}
};
int Lazy::sStatic = 1;
"""
UNKNOWN_CLASS = """Remote::Remote() : mFirst(mSecond), mSecond(3) {}
"""


def git(repo, *args):
    env = {**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.invalid",
           "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.invalid"}
    r = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True, env=env)
    assert r.returncode == 0, r.stderr
    return r.stdout


def write(repo, path, text):
    f = repo / path
    f.parent.mkdir(parents=True, exist_ok=True)
    f.write_text(text, encoding="utf-8", newline="\n")


def fixture(tmp_path, files):
    """A git repository with a branch `tag` (one file of Mozilla's) and a branch `work` that adds `files` (path -> text)."""
    repo = tmp_path / "source"
    repo.mkdir(parents=True)
    git(repo, "init", "-q", "-b", "tag")
    write(repo, "dom/Other.cpp", "int o;\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "tag")
    git(repo, "checkout", "-q", "-b", "work")
    for path, text in files.items():
        write(repo, path, text)
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "work")
    return repo


def default_checks():
    """The checks prebuild runs when none is named, read from the text of its `--checks` option (the tool is not imported)."""
    text = (ROOT / "tools" / "prebuild.py").read_text(encoding="utf-8")
    m = re.search(r'add_argument\("--checks", default="([0-9,]+)"', text)
    assert m, "tools/prebuild.py has no `--checks` option with a default list"
    return m.group(1).split(",")


def prebuild(repo):
    """The command of the series root on the fixture (tag `tag`, base `tag`, head `work`), asking for check 17 alone: the fixture's sources are no
    part of the build files that checks 6 and 7 read. That 17 is one of the defaults is asserted apart (test_check_17_is_a_default_check)."""
    env = {k: v for k, v in os.environ.items() if k != "FIREFOX_SOURCE"}
    return subprocess.run([sys.executable, "tools/engine.py", "prebuild", "--source", str(repo), "--head", "work", "--base", "tag",
                           "--tag", "tag", "--checks", "17"], cwd=ROOT, env=env, capture_output=True, text=True)


def marked_lines(text):
    return [n for n, line in enumerate(text.splitlines(), 1) if MARK in line]


def failed_lines(out, path):
    return sorted(set(int(m.group(1)) for m in re.finditer(r"^FAIL %s:(\d+): " % re.escape(path), out, re.M)))


def red(tmp_path, text):
    r = prebuild(fixture(tmp_path, {GTEST: text}))
    out = r.stdout + r.stderr
    assert r.returncode != 0, out
    assert failed_lines(out, GTEST) == marked_lines(text), out
    assert RULE_LINE in out, out
    return out


def green(tmp_path, files, summary):
    r = prebuild(fixture(tmp_path, files))
    out = r.stdout + r.stderr
    assert r.returncode == 0, out
    assert SUMMARY + "0 FAIL" in out, out
    assert summary in out, out


def test_check_17_is_a_default_check():
    assert "17" in default_checks(), default_checks()


def test_prebuild_is_red_with_the_rule_of_check_17_on_the_pref_saved_struct_that_reads_a_member_declared_after_it(tmp_path):
    out = red(tmp_path, PREF_SAVED)
    assert "in `PrefSaved`, the initializer of the member `mHad` reads `mOld`, which the class declares later (line 5)" in out, out
    assert "declare `mOld` before `mHad`" in out and "assign `mHad` in the body of the constructor" in out, out
    assert SUMMARY + "1 FAIL" in out and "1 constructors with an initializer list in 1 gtest sources of ours, 1 read a member declared later" in out, out


def test_prebuild_is_red_on_a_member_read_as_this_arrow_or_by_its_address(tmp_path):
    assert "reads `mTotal`" in red(tmp_path / "a", THIS_ARROW)
    assert "reads `mValue`" in red(tmp_path / "b", ADDRESS_OF)


def test_prebuild_is_red_on_a_brace_initializer_and_on_members_declared_after_the_constructor(tmp_path):
    assert "reads `mSecond`" in red(tmp_path / "a", BRACE_INIT)
    assert "reads `mB`" in red(tmp_path / "b", MEMBERS_AFTER_THE_CONSTRUCTOR)


def test_prebuild_is_red_on_a_constructor_defined_outside_its_class_and_on_a_struct_local_to_a_test(tmp_path):
    out = red(tmp_path / "a", OUTSIDE_THE_CLASS)
    assert "in `Remote`, the initializer of the member `mFirst` reads `mSecond`" in out, out
    assert "reads `mB`" in red(tmp_path / "b", IN_A_TEST_BODY)


def test_prebuild_is_green_when_every_initializer_reads_a_member_declared_before_it(tmp_path):
    green(tmp_path, {GTEST: RIGHT_ORDER}, "2 constructors with an initializer list in 1 gtest sources of ours, 0 read a member declared later")


def test_prebuild_is_green_when_the_member_is_assigned_in_the_body_of_the_constructor(tmp_path):
    green(tmp_path, {GTEST: ASSIGNED_IN_THE_BODY}, "1 constructors with an initializer list in 1 gtest sources of ours, 0 read a member declared later")


def test_prebuild_is_green_when_the_name_is_a_parameter_of_the_constructor_even_one_named_like_a_later_member(tmp_path):
    green(tmp_path, {GTEST: SAME_NAME_AS_A_PARAMETER}, "2 constructors with an initializer list in 1 gtest sources of ours, 0 read a member declared later")


def test_prebuild_is_green_on_an_earlier_member_the_member_itself_a_member_of_another_object_and_a_lambda_body(tmp_path):
    green(tmp_path, {GTEST: EARLIER_MEMBER_AND_ITSELF}, "2 constructors with an initializer list in 1 gtest sources of ours, 0 read a member declared later")
    green(tmp_path / "lazy", {GTEST: NOT_A_READ}, "3 constructors with an initializer list in 1 gtest sources of ours, 0 read a member declared later")


def test_prebuild_is_green_on_a_source_outside_the_test_directories_and_on_a_constructor_whose_class_is_not_in_the_source(tmp_path):
    green(tmp_path, {OUTSIDE: PREF_SAVED + THIS_ARROW, GTEST: UNKNOWN_CLASS}, "0 constructors with an initializer list in 1 gtest sources of ours, 0 read a member declared later")
