#!/usr/bin/env python3
"""Fetches the closed directories of the series, for the jobs that materialize the engine tree.

A series folder that holds a CLOSED.json owns one directory of the Firefox tree (`dest`) whose files live in a private repository (tools/closed.py of the
series). `engine.py materialize` lays them in when it is given `--closed <dest>=<directory>`, and the build needs them. This script reads every CLOSED.json
of the series checkout, fetches the pinned commit of each private repository read-only, checks the files against the pinned tree_sha256 with the series' own
tools/closed.py (imported from the series checkout, never copied here), and hands the `--closed` arguments to the next step.

    python3 .series/platform/ci/src/scripts/ci/fetch_closed.py --series .series [--into <dir>] [--output <file>] [--require-key]

THE KEY. A read-only deploy key of the private repositories, in the environment variable CLOSED_SOURCE_DEPLOY_KEY (KEY_ENV below: the one place the name is
written; a workflow step maps the repository secret of the same name onto it, in the `env` of this step only). It is written to a file with mode 0600 in a
new directory under RUNNER_TEMP and removed when the script ends, whatever happened. With no key in the environment nothing is fetched and the script says
so in one line, and writes an empty `closed_args`: a pull request from a fork has no secrets, and the run goes on without the closed files. With
--require-key (the job that sends the files to a build node) no key is red.

THE HOST. ssh checks the host key against the GitHub keys pinned in HOST_KEYS (the keys GitHub publishes at
https://docs.github.com/en/authentication/keeping-your-account-and-data-secure/githubs-ssh-key-fingerprints and in the `ssh_keys` of
https://api.github.com/meta), never against what the network answers: no ssh-keyscan, no accept-new.

WHAT IT PRINTS. One line per dest: the dest, the commit and the tree_sha256. Never a file name or a file's content: git's output is not echoed except
the transport's own error lines, and a file the check cannot read is named by its dest only. Once the files are verified the series is judged against them
(tools/closed.py: `caller_problems`, `name_problems`), and a failure is red with no `closed_args`. The output, to the file named by --output (default
$GITHUB_OUTPUT; with neither, to the last line of stdout):

    closed_args=--closed gfx/idwr=<directory> [--closed ...]      (empty when nothing was fetched; paths with forward slashes)

CLOSED_SOURCE_URL_TEMPLATE (default git@github.com:{repo}.git) is the address of a private repository, `{repo}` being its owner/name: a test points it at a
local repository, and no network is then needed.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # -I leaves the folder of the script out
import git_network  # noqa: E402

#: The name of the environment variable that holds the deploy key, and of the repository secret a workflow maps onto it. Defined here and nowhere else.
KEY_ENV = "CLOSED_SOURCE_DEPLOY_KEY"
URL_ENV = "CLOSED_SOURCE_URL_TEMPLATE"
DEFAULT_URL = "git@github.com:{repo}.git"
#: GitHub's published SSH host keys (https://api.github.com/meta, `ssh_keys`; the fingerprints are on the docs page named above).
HOST_KEYS = (
    "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl",
    "ecdsa-sha2-nistp256 AAAAE2VjZHNhLXNoYTItbmlzdHAyNTYAAAAIbmlzdHAyNTYAAABBBEmKSENjQEezOmxkZMy7opKgwFB9nkt5YRrYMjNuG5N87uRgg6CLrbo5wAdT/y6v0mKV0U2w0WZ2YB/++Tpockg=",
    "ssh-rsa AAAAB3NzaC1yc2EAAAADAQABAAABgQCj7ndNxQowgcQnjshcLrqPEiiphnt+VTTvDP6mHBL9j1aNUkY4Ue1gvwnGLVlOhGeYrnZaMgRK6+PKCUXaDbC7qtbW8gIkhL7aGCsOr/C56SJMy/BCZfxd1nWzAOxSDPgVsmerOBYfNqltV9/hWCqBywINIR+5dIg6JTJ72pcEpEjcYgXkE2YEFXV1JHnsKgbLWNlhScqb2UmyRkQyytRLtL+38TGxkxCflmO+5Z8CSSNY7GidjMIZ7Q4zMjA2n1nGrlTDkzwDCsw+wqFPGQA179cnfGWOWRVruj16z6XyvxvjJwbz0wQZ75XK5tKSb7FNyeIEs4TT4jk+S4dhPeAUC5y+bDYirYgM4GC7uEnztnZyaVWQ7B381AK4Qdrwt51ZqExKbQpTUNn+EjqoTwvqNj4kqx5QUCI0ThS/YkOxJCXmPUWZbhjpCg56i+2aB6CmK2JGhn57K5mj0MNdBXA4/WnwH6XoPWJzK5Nyu2zB3nAZp+S5hpQs+p1vN1/wsjk=",
)
#: The fingerprints GitHub publishes for those keys, by key type: SHA256 of the key blob, base64 without padding.
HOST_FINGERPRINTS = {
    "ssh-ed25519": "+DiY3wvvV6TuJJhbpZisF/zLDA0zPMSvHdkr4UvCOqU",
    "ecdsa-sha2-nistp256": "p2QAMXNIC1TJYWeIOttrVc98/R1BUFWu3/LiyKgUfQM",
    "ssh-rsa": "uNiVztksCsDhcc0u9e8BujQXVUpKZIDTMczCvj3tD2s",
}


def fingerprint(host_key: str) -> str:
    """The SHA256 fingerprint of `<type> <base64 blob>`, as GitHub prints it."""
    blob = base64.b64decode(host_key.split()[1])
    return base64.b64encode(hashlib.sha256(blob).digest()).decode().rstrip("=")


def known_hosts_text() -> str:
    return "".join("github.com %s\n" % key for key in HOST_KEYS)


class Stop(Exception):
    """A failure the script reports in one line and exits red on."""


def git(args, cwd=None, env=None, show_stderr: bool = False) -> None:
    """Runs git; on failure raises Stop with the subcommand and the exit code, and with the transport's last error lines when `show_stderr` (the fetch)."""
    command, how = ["git", *args], {"cwd": cwd, "env": env, "capture_output": True, "text": True, "errors": "replace"}
    try:
        done = git_network.run(command, limit_s=600, **how) if args[0] == "fetch" else subprocess.run(command, **how)
    except subprocess.CalledProcessError as exc:
        done = exc
    except subprocess.TimeoutExpired as exc:
        raise Stop("git %s gave no answer in %d s" % (args[0], exc.timeout)) from None
    if done.returncode:
        detail = ""
        if show_stderr:
            tail = [line.strip() for line in done.stderr.strip().splitlines()[-3:] if line.strip()]
            detail = ": " + " | ".join(tail) if tail else ""
        raise Stop("git %s failed (exit %d)%s" % (args[0], done.returncode, detail))


def write_key(directory: Path, key: str) -> Path:
    """The key in a file of its own with mode 0600, created exclusively, with the final newline ssh needs and a secret's text often lacks."""
    path = directory / "deploy-key"
    text = key.replace("\r\n", "\n").strip("\n") + "\n"
    fd = os.open(str(path), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    os.chmod(path, 0o600)
    return path


def ssh_command(key_file: Path, hosts_file: Path) -> str:
    """The GIT_SSH_COMMAND: this key only, host key checking on, against the pinned file only."""
    parts = ["ssh", "-i", key_file.as_posix(), "-o", "IdentitiesOnly=yes", "-o", "IdentityAgent=none", "-o", "BatchMode=yes",
             "-o", "StrictHostKeyChecking=yes", "-o", "UserKnownHostsFile=%s" % hosts_file.as_posix(), "-o", "GlobalKnownHostsFile=/dev/null"]
    return " ".join(shlex.quote(p) for p in parts)


def fetch_one(entry: dict, into: Path, url_template: str, env: dict) -> Path:
    """The pinned commit of the entry's private repository in `into`/<dest>, only its `path` on disk; the directory that holds the closed files."""
    checkout = into / entry["dest"].replace("/", "-")
    if checkout.exists():
        shutil.rmtree(checkout)
    checkout.mkdir(parents=True)
    url = url_template.format(repo=entry["repo"])
    git(["init", "-q", "."], cwd=checkout)
    # The bytes of the commit, whatever the system's line-end settings or the repository's .gitattributes say: info/attributes outranks every other attributes file.
    git(["config", "core.autocrlf", "false"], cwd=checkout)
    (checkout / ".git" / "info").mkdir(exist_ok=True)
    (checkout / ".git" / "info" / "attributes").write_text("* -text -filter -eol" + chr(10), encoding="utf-8", newline=chr(10))
    git(["sparse-checkout", "set", "--no-cone", "/%s/" % entry["path"]], cwd=checkout)
    git(["fetch", "-q", "--no-tags", "--depth=1", url, entry["commit"]], cwd=checkout, env=env, show_stderr=True)
    git(["-c", "advice.detachedHead=false", "checkout", "-q", "--detach", entry["commit"]], cwd=checkout)
    directory = checkout / entry["path"]
    if not directory.is_dir():
        raise Stop("%s: the pinned commit %s has no directory at the pinned path" % (entry["dest"], entry["commit"]))
    return directory


def verified(closed, entry: dict, directory: Path) -> None:
    """The directory hashes to the entry's tree_sha256 (the series' own tools/closed.py), or Stop naming the dest and the two values' source, never a file."""
    try:
        found = closed.problems(entry, directory)
    except SystemExit:
        raise Stop("%s: the fetched files are not all regular files (a link or another kind of file), so they are not the pinned tree" % entry["dest"])
    if found:
        raise Stop("%s: the files of commit %s do not hash to the pinned tree_sha256 %s" % (entry["dest"], entry["commit"], entry["tree_sha256"]))


def shared_problems(closed, series: Path, entry: dict, directory: Path) -> list:
    """What only the files can tell about the open series (tools/closed.py): a symbol of `closed_callers` they do not use, a line of the series that
    names one of their sources. Neither message holds the name of a closed file."""
    return closed.caller_problems(series, entry, directory) + closed.name_problems(series, entry, directory)


def load_closed(series: Path):
    """tools/closed.py of the series checkout, imported from there."""
    tools = Path(series).resolve() / "tools"
    if not (tools / "closed.py").is_file():
        raise Stop("no tools/closed.py in the series checkout %s: --series names the checkout of the series" % series)
    sys.path.insert(0, str(tools))
    import closed
    return closed


def emit(args_text: str, output) -> None:
    line = "closed_args=%s\n" % args_text
    if output:
        with open(output, "a", encoding="utf-8", newline="\n") as handle:
            handle.write(line)
    else:
        sys.stdout.write(line)


def run(series: Path, into: Path | None, output, require_key: bool = False) -> int:
    closed = load_closed(series)
    entries = closed.entries(Path(series))
    if not entries:
        print("closed source: the series has no CLOSED.json, nothing to fetch")
        emit("", output)
        return 0
    key = os.environ.get(KEY_ENV, "")
    if not key.strip() and require_key:
        print("closed source: no %s in the environment and the series pins a closed directory: this job cannot go on without it" % KEY_ENV)
        return 1
    if not key.strip():
        print("closed source: no %s in the environment, nothing fetched (a pull request from a fork has no secrets)" % KEY_ENV)
        emit("", output)
        return 0
    temp = Path(os.environ.get("RUNNER_TEMP") or tempfile.gettempdir())
    work = Path(tempfile.mkdtemp(prefix="closed-", dir=str(temp)))
    arguments = []
    try:
        os.chmod(work, 0o700)
        key_file = write_key(work, key)
        hosts_file = work / "known_hosts"
        hosts_file.write_text(known_hosts_text(), encoding="utf-8", newline="\n")
        env = dict(os.environ, GIT_SSH_COMMAND=ssh_command(key_file, hosts_file), GIT_TERMINAL_PROMPT="0")
        env.pop(KEY_ENV, None)
        into = Path(into) if into else temp / "closed-source"
        template = os.environ.get(URL_ENV) or DEFAULT_URL
        for entry in entries:
            directory = fetch_one(entry, into, template, env)
            verified(closed, entry, directory)
            found = shared_problems(closed, Path(series), entry, directory)
            if found:
                print("\n".join(found))
                return 1
            print("%s commit %s tree_sha256 %s" % (entry["dest"], entry["commit"], entry["tree_sha256"]))
            arguments.append("--closed %s=%s" % (entry["dest"], directory.resolve().as_posix()))
    except Stop as stop:
        print("closed source: %s" % stop)
        return 1
    finally:
        shutil.rmtree(work, ignore_errors=True)
    emit(" ".join(arguments), output)
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--series", type=Path, default=Path(".series"), help="the checkout of the series (default .series)")
    ap.add_argument("--into", type=Path, default=None, help="where the fetched directories go (default $RUNNER_TEMP/closed-source)")
    ap.add_argument("--output", default=os.environ.get("GITHUB_OUTPUT") or None, help="the file that receives closed_args= (default $GITHUB_OUTPUT, else stdout)")
    ap.add_argument("--require-key", action="store_true",
                    help="no key in the environment is red (a job that must have the files, such as the one that sends them to the build node)")
    a = ap.parse_args(argv)
    try:
        return run(a.series, a.into, a.output, a.require_key)
    except Stop as stop:
        print("closed source: %s" % stop)
        return 1


if __name__ == "__main__":
    sys.exit(main())
