"""prebuild check 16, proved through the command: `python tools/engine.py prebuild --checks 16` run on a git tree whose head adds gtest sources of ours is red
(with the rule line of check 16) on a blocking wait (a condition variable, a Monitor, PR_Sleep) in a function or lambda that does not prove it runs off the main
thread, and green when the function or lambda starts with `MOZ_RELEASE_ASSERT(!NS_IsMainThread());` or the call sits in an `if` block whose condition holds
`!NS_IsMainThread()`. A wait in a comment or a string, a definition named Wait and a source outside the test directories are not findings.

The test runs the tool of the tree under test as a subprocess; it imports no function of the tool, and states no seconds.

    python -m pytest tools/tests/test_prebuild_check_16_main_thread_waits.py -q
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GTEST = "dom/media/gtest/TestStealthWaits.cpp"
OUTSIDE = "dom/media/StealthWaits.cpp"
RULE_LINE = "Rule: docs/decisions/test-01-no-seconds-in-tests.md"
SUMMARY = "prebuild 16 no blocking wait on the main thread in our gtests: "
MARK = "// WAIT_HERE"

CV_IN_A_HELPER = """#include <condition_variable>
struct Fixture {
  std::mutex mMutex;
  std::condition_variable mCv;
  bool mDone = false;
  void WaitUntilDone() {
    std::unique_lock<std::mutex> lock(mMutex);
    mCv.wait(lock, [&] { return mDone; });  // WAIT_HERE
  }
};
TEST(StealthWaits, Helper) {
  Fixture fx;
  fx.WaitUntilDone();
}
"""
SLEEP_IN_A_TEST = """TEST(StealthWaits, Sleep) {
  PR_Sleep(PR_MillisecondsToInterval(10));  // WAIT_HERE
}
"""
MONITOR_IN_A_LAMBDA = """TEST_F(StealthWaitsFixture, Monitor) {
  auto wait = [&] {
    MonitorAutoLock lock(mMonitor);
    lock.Wait();  // WAIT_HERE
  };
  wait();
}
"""
PROVED = """TEST(StealthWaits, Function) {
  MOZ_RELEASE_ASSERT(!NS_IsMainThread());
  PR_Sleep(PR_MillisecondsToInterval(10));
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
void Drain(Monitor& aMonitor) {
  MOZ_RELEASE_ASSERT(!NS_IsMainThread(), "a thread of the pool");
  MonitorAutoLock lock(aMonitor);
  lock.Wait();
}
TEST(StealthWaits, Lambda) {
  auto wait = [&] {
    MOZ_RELEASE_ASSERT(!NS_IsMainThread());
    MonitorAutoLock lock(mMonitor);
    lock.Wait();
    mCv.wait(lock, [&] { return mDone; });
  };
  NS_DispatchToThreadPool(wait);
}
void Maybe(bool aHolds, Monitor& aMonitor) {
  if (aHolds && !NS_IsMainThread()) {
    MonitorAutoLock lock(aMonitor);
    for (int i = 0; i < 3; i++) {
      lock.Wait();
    }
  }
}
"""
NOT_CALLS = """// mMonitor.Wait(); and PR_Sleep(1); in a comment
/* std::this_thread::sleep_for(x); lock.Wait(); */
const char* kText = "lock.Wait(); PR_Sleep(1); mCv.wait(lock);";
struct Gate {
  void Wait() {}
  void Sleep(int aMilliseconds) {}
  void Use() { Wait(); }
};
void Wait() {
  Use();
}
"""
UNPROVED = """TEST(StealthWaits, AfterTheCall) {
  PR_Sleep(1);  // WAIT_HERE
  MOZ_RELEASE_ASSERT(!NS_IsMainThread());
}
TEST(StealthWaits, InABlock) {
  {
    MOZ_RELEASE_ASSERT(!NS_IsMainThread());
  }
  PR_Sleep(2);  // WAIT_HERE
}
TEST(StealthWaits, OuterProofInnerLambda) {
  MOZ_RELEASE_ASSERT(!NS_IsMainThread());
  auto f = [&] { PR_Sleep(3); };  // WAIT_HERE
}
TEST(StealthWaits, OrCondition) {
  if (!NS_IsMainThread() || aMaybe) {
    PR_Sleep(4);  // WAIT_HERE
  }
  if (aMaybe) {
    PR_Sleep(5);  // WAIT_HERE
  } else if (!NS_IsMainThread()) {
    PR_Sleep(6);
  } else {
    PR_Sleep(7);  // WAIT_HERE
  }
  if (NS_IsMainThread()) {
    lock->Wait();  // WAIT_HERE
  }
  ::Sleep(8);  // WAIT_HERE
  usleep(9);  // WAIT_HERE
  PR_WaitCondVar(cv, PR_INTERVAL_NO_TIMEOUT);  // WAIT_HERE
  future.wait_for(d);  // WAIT_HERE
}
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
    """The command of the series root on the fixture (tag `tag`, base `tag`, head `work`), asking for check 16 alone: the fixture's sources are no
    part of the build files that checks 6 and 7 read. That 16 is one of the defaults is asserted apart (test_check_16_is_a_default_check)."""
    env = {k: v for k, v in os.environ.items() if k != "FIREFOX_SOURCE"}
    return subprocess.run([sys.executable, "tools/engine.py", "prebuild", "--source", str(repo), "--head", "work", "--base", "tag",
                           "--tag", "tag", "--checks", "16"], cwd=ROOT, env=env, capture_output=True, text=True)


def marked_lines(text):
    return [n for n, line in enumerate(text.splitlines(), 1) if MARK in line]


def failed_lines(out, path):
    return sorted(int(m.group(1)) for m in re.finditer(r"^FAIL %s:(\d+): " % re.escape(path), out, re.M))


def test_check_16_is_a_default_check():
    assert "16" in default_checks(), default_checks()


def test_prebuild_is_red_with_the_rule_of_check_16_on_a_condition_variable_wait_in_a_helper_called_from_a_test(tmp_path):
    red = prebuild(fixture(tmp_path, {GTEST: CV_IN_A_HELPER}))
    out = red.stdout + red.stderr
    assert red.returncode != 0, out
    assert failed_lines(out, GTEST) == marked_lines(CV_IN_A_HELPER), out
    assert "`wait(`" in out and "MOZ_RELEASE_ASSERT(!NS_IsMainThread());" in out, out
    assert RULE_LINE in out, out
    assert SUMMARY + "1 FAIL" in out and "1 blocking waits in 1 gtest sources of ours, 0 proved off the main thread" in out, out


def test_prebuild_is_red_with_the_rule_of_check_16_on_pr_sleep_directly_in_a_test_body(tmp_path):
    red = prebuild(fixture(tmp_path, {GTEST: SLEEP_IN_A_TEST}))
    out = red.stdout + red.stderr
    assert red.returncode != 0, out
    assert failed_lines(out, GTEST) == marked_lines(SLEEP_IN_A_TEST), out
    assert "`PR_Sleep(`" in out, out
    assert RULE_LINE in out, out
    assert SUMMARY + "1 FAIL" in out, out


def test_prebuild_is_red_with_the_rule_of_check_16_on_a_monitor_wait_in_a_lambda_without_the_proof(tmp_path):
    red = prebuild(fixture(tmp_path, {GTEST: MONITOR_IN_A_LAMBDA}))
    out = red.stdout + red.stderr
    assert red.returncode != 0, out
    assert failed_lines(out, GTEST) == marked_lines(MONITOR_IN_A_LAMBDA), out
    assert "`Wait(`" in out, out
    assert RULE_LINE in out, out
    assert SUMMARY + "1 FAIL" in out, out


def test_prebuild_is_red_on_every_form_the_proof_does_not_cover(tmp_path):
    red = prebuild(fixture(tmp_path, {GTEST: UNPROVED}))
    out = red.stdout + red.stderr
    assert red.returncode != 0, out
    assert failed_lines(out, GTEST) == marked_lines(UNPROVED), out
    assert RULE_LINE in out, out
    assert "12 blocking waits in 1 gtest sources of ours, 1 proved off the main thread" in out, out


def test_prebuild_is_green_when_the_wait_sits_under_a_proof_of_the_thread(tmp_path):
    green = prebuild(fixture(tmp_path, {GTEST: PROVED}))
    out = green.stdout + green.stderr
    assert green.returncode == 0, out
    assert "FAIL" not in out.replace("0 FAIL", ""), out
    assert "6 blocking waits in 1 gtest sources of ours, 6 proved off the main thread" in out, out


def test_prebuild_is_green_on_a_comment_a_string_a_definition_and_a_source_outside_the_test_directories(tmp_path):
    outside = CV_IN_A_HELPER + SLEEP_IN_A_TEST + MONITOR_IN_A_LAMBDA
    green = prebuild(fixture(tmp_path, {GTEST: NOT_CALLS, OUTSIDE: outside, "dom/media/gtest/other.txt": outside}))
    out = green.stdout + green.stderr
    assert green.returncode == 0, out
    assert "0 blocking waits in 1 gtest sources of ours, 0 proved off the main thread" in out, out
