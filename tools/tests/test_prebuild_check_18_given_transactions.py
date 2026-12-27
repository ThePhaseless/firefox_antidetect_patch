"""prebuild check 18, proved through the command: `python tools/engine.py prebuild --checks 18` run on a git tree whose head adds gtest sources of ours is red
(with the rule line of check 18) on a body that gives a real transaction to the connection manager and keeps a local nsHttpRequestHead, or ends without the
transaction closed, and green when the head is not a local of the body and the transaction is added to a ClosedBeforeTheTestEnds or closed.

The test runs the tool of the tree under test as a subprocess; it imports no function of the tool.

    python -m pytest tools/tests/test_prebuild_check_18_given_transactions.py -q
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GTEST = "netwerk/test/gtest/TestStealthGiven.cpp"
RULE_LINE = "Rule: docs/decisions/test-01-no-seconds-in-tests.md"
SUMMARY = "prebuild 18 no real transaction left open or with a local head in our gtests: "
MARK = "// GIVEN_HERE"

LOCAL_HEAD = """TEST(StealthGiven, AHeadOnTheStack)
{
  nsHttpRequestHead head1, head2;
  RefPtr<nsHttpTransaction> first;
  RunOnSts([&] {
    first = Make(ci, &head1);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(first), NS_OK);  // GIVEN_HERE
  });
}
TEST(StealthGiven, AHeadOnTheStackEvenWhenTheTransactionCloses)
{
  nsHttpRequestHead head;
  RefPtr<nsHttpTransaction> trans;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    trans = Make(ci, &head);
    closes.Add(trans);
    StealthConnectTargetPending(gHttpHandler->ConnMgr(), trans);  // GIVEN_HERE
  });
}
"""
LEFT_OPEN = """TEST(StealthGiven, NothingClosesIt)
{
  RefPtr<nsHttpTransaction> first;
  RefPtr<nsHttpTransaction> second;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    closes.Add(first);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(first), NS_OK);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(second), NS_OK);  // GIVEN_HERE
  });
}
TEST(StealthGiven, AListThatIsNotTheCloser)
{
  RefPtr<nsHttpTransaction> trans;
  nsTArray<RefPtr<nsHttpTransaction>> kept;
  RunOnSts([&] {
    kept.Add(trans);
    StealthConnectTargetPending(gHttpHandler->ConnMgr(), trans, ci, true);  // GIVEN_HERE
  });
}
"""
CLOSED = """TEST(StealthGiven, Added)
{
  RefPtr<nsHttpTransaction> first;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    first = Make(ci);
    closes.Add(first);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(first), NS_OK);
  });
}
TEST(StealthGiven, ClosedByTheTest)
{
  RefPtr<nsHttpTransaction> trans;
  RunOnSts([&] {
    trans = Make(ci);
    StealthConnectTargetPending(gHttpHandler->ConnMgr(), trans);
    trans->Close(NS_BINDING_ABORTED);
  });
}
TEST(StealthGiven, AHeadOnTheStackThatNoManagerSees)
{
  nsHttpRequestHead head;
  RefPtr<nsHttpTransaction> trans = Make(ci, &head);
  StealthConnectTargetPending(nullptr, trans);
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
    """The command of the series root on the fixture (tag `tag`, base `tag`, head `work`), asking for check 18 alone: the fixture's sources are no
    part of the build files that checks 6 and 7 read. That 18 is one of the defaults is asserted apart (test_check_18_is_a_default_check)."""
    env = {k: v for k, v in os.environ.items() if k != "FIREFOX_SOURCE"}
    return subprocess.run([sys.executable, "tools/engine.py", "prebuild", "--source", str(repo), "--head", "work", "--base", "tag",
                           "--tag", "tag", "--checks", "18"], cwd=ROOT, env=env, capture_output=True, text=True)


def marked_lines(text):
    return [n for n, line in enumerate(text.splitlines(), 1) if MARK in line]


def failed_lines(out, path):
    return sorted(int(m.group(1)) for m in re.finditer(r"^FAIL %s:(\d+): " % re.escape(path), out, re.M))


def test_check_18_is_a_default_check():
    assert "18" in default_checks(), default_checks()


def test_prebuild_is_red_on_a_local_head_beside_a_transaction_given_to_the_manager(tmp_path):
    red = prebuild(fixture(tmp_path, {GTEST: LOCAL_HEAD}))
    out = red.stdout + red.stderr
    assert red.returncode != 0, out
    assert failed_lines(out, GTEST) == marked_lines(LOCAL_HEAD), out
    assert RULE_LINE in out, out
    assert SUMMARY + "2 FAIL" in out, out


def test_prebuild_is_red_on_a_transaction_given_to_the_manager_and_left_open(tmp_path):
    red = prebuild(fixture(tmp_path, {GTEST: LEFT_OPEN}))
    out = red.stdout + red.stderr
    assert red.returncode != 0, out
    assert failed_lines(out, GTEST) == marked_lines(LEFT_OPEN), out
    assert "3 transactions given to the connection manager in 1 gtest sources of ours, 2 left open or with a local head" in out, out


def test_prebuild_is_green_when_the_transaction_ends_closed_and_its_head_is_not_a_local(tmp_path):
    green = prebuild(fixture(tmp_path, {GTEST: CLOSED}))
    out = green.stdout + green.stderr
    assert green.returncode == 0, out
    assert "2 transactions given to the connection manager in 1 gtest sources of ours, 0 left open or with a local head" in out, out
