"""tools/tests/conftest.py: outside GitHub Actions the whole folder does not run, a named file does."""
import os
import subprocess
import sys
from pathlib import Path

from conftest import REPO, WHOLE_FOLDER_STOP

HERE = Path(__file__).resolve()


def collect(*args, cwd=REPO):
    env = {k: v for k, v in os.environ.items() if k != "GITHUB_ACTIONS"}
    return subprocess.run([sys.executable, "-m", "pytest", "--collect-only", "-q", "-p", "no:cacheprovider", *args],
                          cwd=cwd, env=env, capture_output=True, text=True)


def test_the_folder_stops_with_what_to_do():
    for args, cwd in ((("tools/tests",), REPO), ((), HERE.parent), (("tools",), REPO)):
        done = collect(*args, cwd=cwd)
        assert done.returncode == 4 and WHOLE_FOLDER_STOP in done.stdout + done.stderr, (args, done.stdout, done.stderr)


def test_a_named_file_runs():
    done = collect("tools/tests/%s" % HERE.name)
    assert done.returncode == 0 and "test_a_named_file_runs" in done.stdout, (done.stdout, done.stderr)
