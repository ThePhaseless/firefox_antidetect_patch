"""The shared fixture of tools/tests.

`series`: a copy of this series that a test may change or write in (hard links, its own git repository with the origin/main `check` compares with); the real tree is never written.
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
import engine  # noqa: E402

SKIP = {".git", "__pycache__", ".pytest_cache", "node_modules"}

WHOLE_FOLDER_STOP = ("tools/tests is not run whole outside GitHub Actions: name the test files of what you changed "
                     "(python -m pytest -q tools/tests/test_<name>.py); the rest is run by series.yml on GitHub")


def pytest_configure(config):
    """Outside GitHub Actions a run that collects the whole folder (no file named) stops here: a developer's machine runs only the
    files it touched. No variable turns this off; on GitHub nothing changes."""
    if os.environ.get("GITHUB_ACTIONS") == "true":
        return
    here = Path(__file__).resolve().parent
    for arg in config.args:
        target = (Path(config.invocation_params.dir) / arg.split("::")[0]).resolve()
        if target == here or target in here.parents:
            pytest.exit(WHOLE_FOLDER_STOP, returncode=4)


def git(*args, cwd, check=True):
    done = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True)
    assert done.returncode == 0 or not check, "git %s failed: %s" % (" ".join(args), done.stderr)
    return done.stdout.strip()


def link_or_copy(src, dst):
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


@pytest.fixture(scope="module")
def series(tmp_path_factory):
    """A copy of this series that the test may change."""
    root = tmp_path_factory.mktemp("series")
    copy = root / "series"
    shutil.copytree(REPO, copy, ignore=lambda d, names: [n for n in names if n in SKIP], copy_function=link_or_copy)
    git("init", "-q", ".", cwd=copy)
    objects = Path(git("rev-parse", "--git-common-dir", cwd=REPO))
    objects = (objects if objects.is_absolute() else REPO / objects) / "objects"
    (copy / ".git" / "objects" / "info").mkdir(parents=True, exist_ok=True)
    (copy / ".git" / "objects" / "info" / "alternates").write_bytes((objects.as_posix() + "\n").encode("utf-8"))
    git("update-ref", "refs/remotes/origin/main", git("rev-parse", engine.compare_ref() + "^{commit}", cwd=REPO), cwd=copy)
    return copy
