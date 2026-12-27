"""Closed directories: a series folder that holds CLOSED.json instead of its src/ files.

A closed directory is a directory of the Firefox tree (`dest`, such as gfx/idwr) whose files live in a private repository and are fetched at build
time. The folder keeps one file, CLOSED.json, that pins what the build must fetch and what it must find:

    {"dest": "gfx/idwr", "repo": "oss-invisible/DWriteCore", "path": "firefox/gfx/idwr", "commit": <40 hex>, "tree_sha256": <64 hex>,
     "gtest_suites": [{"suite": "Idwr", "windows_only": false, "linux_only": false}]}

`tree_sha256` is the sha256 of the UTF-8 text made of one line per regular file under the directory, sorted by relative POSIX path:
`<sha256 of the file bytes>  <relative path>` and a newline. A build that has the files hashes them again and is red on any difference; a run
without them says `<dest> not verified` and trusts the pin. Every closed file is laid into the tree with mode 100644. `gtest_suites` are the rows
of tools/gtest-suites.json the directory defines, derived by tools/gtest_list.py from the files, so the list holds a suite whose sources are
closed. Nothing in CLOSED.json is written by hand: `pin` reads the commit from the checkout, hashes the directory and derives the rows.

WHAT THE OPEN CODE AND THE CLOSED CODE SHARE. A symbol of ours that only the closed files call is listed in `closed_callers` of the FOLDER.json of the
folder that holds the CLOSED.json: tools/dead_code.py accepts exactly those symbols, and a build that has the closed files is red when one of them is not
used there (`caller_problems`). The names of the closed source files are written nowhere in the series: a build that has the files looks for each of
them in every file of the series (`name_problems`), and `check`, which has no list of them, refuses a path under a closed `dest` that names a file no
MANIFEST registers (`path_problems`). No failure of the three prints a name of a closed file.

    python tools/closed.py tree-sha256 <dir>                  prints the tree_sha256 of a directory
    python tools/closed.py pin --folder <series folder> --dest <dest> --repo <owner/name> --path <path in the repo> --checkout <local checkout>
                                                              writes <series folder>/CLOSED.json from a clean checkout of the private repo

    entries(root)                      -> list[dict]          the CLOSED.json of every folder of SERIES, each with its `folder`
    parse_args(values)                 -> dict[str, Path]     `--closed <dest>=<dir>` values: the directory that holds each closed dest
    files_of_dir(directory)            -> list[str]           the regular files under a directory, relative POSIX paths, sorted
    tree_sha256_of_dir(directory)      -> str                 the tree_sha256 of the files on disk
    tree_sha256_of_git(source, treeish, dest) -> str | None   the same from the blobs of `dest` in `treeish`; None when `dest` is absent there
    problems(entry, directory)         -> list[Failure]       the directory is not the pinned one
    lay_in(source, dest, directory, env)                      puts every file at dest/<relative path> into the index of `env`, mode 100644
    not_verified(dest)                 -> str                 the line printed when a check ran without the closed files
    closed_callers(root, folder)       -> list[str]           the `closed_callers` of the folder's FOLDER.json
    caller_problems(root, entry, directory) -> list[Failure]  a declared symbol the closed files do not use outside their tests
    name_problems(root, entry, directory)   -> list[Failure]  one per line of the series that names a closed source file
    path_problems(root, dests)         -> list[Failure]       one per line that names a file under a closed dest no MANIFEST registers
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from dead_code import TEST, strip  # noqa: E402
from failure import fail  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
NAME = "CLOSED.json"
MODE = "100644"
KEYS = ("dest", "repo", "path", "commit", "tree_sha256", "gtest_suites")
ROW_KEYS = {"suite", "windows_only", "linux_only"}
REGULAR_MODES = (b"100644", b"100755")
CALLERS = "closed_callers"
SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".h", ".inc", ".mm", ".rs", ".s", ".asm"}
SKIPPED_DIRS = {".git", "__pycache__", ".pytest_cache"}
RULE_SERIES = "series-01-export-is-the-only-writer"
RULE = "repo-06-what-a-tool-can-write-a-tool-writes"
RULE_TOOL = "repo-04-every-failure-says-where-what-fix-rule"
REPO = re.compile(r"[\w.-]+/[\w.-]+")
COMMIT = re.compile(r"[0-9a-f]{40}")
SHA256 = re.compile(r"[0-9a-f]{64}")
BLOCK = 1 << 20


def not_verified(dest: str) -> str:
    """The line a check prints when it ran without the files of the closed directory `dest`: the pinned values are trusted, not checked."""
    return "%s not verified: no closed source given" % dest


def _halt(failure, next_command: str) -> str:
    """What a command that stops prints: the failure, then `next: <the exact command to run>`."""
    return "%s\nnext: %s" % (failure, next_command)


def pin_command(folder: str, dest: str = "<dest>", repo: str = "<owner/name>", path: str = "<path in the repo>") -> str:
    """The command that writes the CLOSED.json of `folder`, as a failure's fix and next step name it."""
    return "python tools/closed.py pin --folder %s --dest %s --repo %s --path %s --checkout <checkout>" % tuple(
        shlex.quote(v) if re.search(r"[^\w./:@=+-]", v) and not v.startswith("<") else v for v in (folder, dest, repo, path))


def _relative_posix(value) -> bool:
    """A path with `/` separators and no empty, `.` or `..` part, no drive and no backslash."""
    if not isinstance(value, str) or not value or "\\" in value or "\0" in value:
        return False
    return all(part not in ("", ".", "..") and ":" not in part for part in value.split("/"))


def _row_malformed(row) -> str:
    if not isinstance(row, dict) or set(row) != ROW_KEYS:
        return "a row of gtest_suites is not a {suite, windows_only, linux_only} record"
    if not isinstance(row["suite"], str) or not row["suite"] or not all(isinstance(row[k], bool) for k in ("windows_only", "linux_only")):
        return "a row of gtest_suites has a suite that is not text or a platform that is not true or false"
    return ""


def _malformed(data) -> str:
    """Why `data` is not the content of a CLOSED.json, '' when it is."""
    if not isinstance(data, dict):
        return "it is not an object"
    if set(data) != set(KEYS):
        return "its keys are %s and must be exactly %s" % (sorted(data), ", ".join(KEYS))
    for key, pattern, shape in (("repo", REPO, "owner/name"), ("commit", COMMIT, "40 lowercase hex digits"),
                                ("tree_sha256", SHA256, "64 lowercase hex digits")):
        if not isinstance(data[key], str) or not pattern.fullmatch(data[key]):
            return "`%s` is %r and must be %s" % (key, data[key], shape)
    for key in ("dest", "path"):
        if not _relative_posix(data[key]):
            return "`%s` is %r and must be a relative path with / separators, no empty, . or .. part" % (key, data[key])
    if not isinstance(data["gtest_suites"], list):
        return "`gtest_suites` is not a list"
    for row in data["gtest_suites"]:
        if _row_malformed(row):
            return _row_malformed(row)
    return ""


def _overlap(a: str, b: str) -> bool:
    return a == b or a.startswith(b + "/") or b.startswith(a + "/")


def _overlap_failure(first: dict, second: dict):
    return fail("%s/%s" % (second["folder"], NAME), "its dest %s overlaps the dest %s of %s/%s" % (second["dest"], first["dest"], first["folder"], NAME),
                "give each closed directory a dest that is not inside another one: edit dest, or write the file again with `%s`"
                % pin_command(second["folder"]), RULE)


def validated(folder: str, data) -> dict:
    """`data` with its `folder`, or a stop (`halt`) when it is not a well formed entry."""
    problem = _malformed(data)
    if problem:
        raise SystemExit(_halt(fail("%s/%s" % (folder, NAME), problem,
                                    "write the file with `%s`, never by hand" % pin_command(folder), RULE), pin_command(folder)))
    return dict(data, folder=folder)


def entries(root: Path) -> list:
    """The CLOSED.json of every folder named in root/SERIES that has one: the parsed object plus the key `folder`. A malformed file, or two entries
    whose dests overlap, stops."""
    root = Path(root)
    found = []
    for folder in (root / "SERIES").read_text(encoding="utf-8").split():
        path = root / folder / NAME
        if not path.is_file():
            continue
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except ValueError as error:
            raise SystemExit(_halt(fail("%s/%s" % (folder, NAME), "it is not JSON: %s" % error,
                                        "write the file with `%s`, never by hand" % pin_command(folder), RULE), pin_command(folder)))
        found.append(validated(folder, data))
    for i, second in enumerate(found):
        for first in found[:i]:
            if _overlap(first["dest"], second["dest"]):
                raise SystemExit(_halt(_overlap_failure(first, second), pin_command(second["folder"])))
    return found


def parse_args(values: list, root: Path | None = None) -> dict:
    """The `--closed <dest>=<dir>` values: dest -> the directory that holds its files. A value without `=`, a dest twice, a dest no entry of the
    series at `root` (default: this repository) declares, or a directory that does not exist stops."""
    declared = {entry["dest"] for entry in entries(ROOT if root is None else root)}
    given = {}
    for value in values:
        dest, equals, directory = value.partition("=")
        where = "--closed %s" % value
        if not equals or not dest or not directory:
            raise SystemExit(_halt(fail(where, "it is not <dest>=<directory>", "write it as --closed <dest>=<directory of the files>, for example "
                                        "--closed gfx/idwr=/path/to/checkout/firefox/gfx/idwr", RULE_TOOL), "python tools/engine.py check"))
        if dest not in declared:
            raise SystemExit(_halt(fail(where, "no CLOSED.json declares the dest %s (declared: %s)" % (dest, ", ".join(sorted(declared)) or "none"),
                                        "give a dest that a CLOSED.json of SERIES names, or remove the option", RULE_TOOL), "python tools/engine.py check"))
        if dest in given:
            raise SystemExit(_halt(fail(where, "the dest %s is given twice" % dest, "give each dest once, with the one directory that holds its files",
                                        RULE_TOOL), "python tools/engine.py check"))
        if not Path(directory).is_dir():
            raise SystemExit(_halt(fail(where, "%s is not a directory" % directory, "give the directory that holds the files of %s" % dest,
                                        RULE_TOOL), "python tools/engine.py check"))
        given[dest] = Path(directory)
    return given


def files_of_dir(directory) -> list:
    """The regular files under `directory`, as sorted relative POSIX paths. A symbolic link, or a file that is not a regular file, stops: a closed
    directory is laid into the tree as plain files."""
    base = Path(directory)
    found = []
    for current, dirs, names in os.walk(base):
        for name in dirs + names:
            full = os.path.join(current, name)
            if os.path.islink(full) or (name in names and not os.path.isfile(full)):
                raise SystemExit(_halt(fail(full, "it is a symbolic link or not a regular file, and a closed directory holds regular files only",
                                            "replace it with a regular file that has the bytes the tree needs, then write CLOSED.json again with `%s`"
                                            % pin_command("<series folder>"), RULE), "python tools/engine.py check"))
        found += [Path(os.path.join(current, name)).relative_to(base).as_posix() for name in names]
    return sorted(found)


def _tree_text(pairs) -> str:
    """The text that is hashed: one `<sha256 of the bytes>  <relative path>` line per file, sorted by path."""
    return "".join("%s  %s\n" % (sha, rel) for rel, sha in sorted(pairs))


def _digest(pairs) -> str:
    return hashlib.sha256(_tree_text(pairs).encode("utf-8")).hexdigest()


def closed_callers(root: Path, folder: str) -> list:
    """The `closed_callers` of `folder`'s FOLDER.json; [] when there is none. tools/folders.py judges the shape."""
    try:
        data = json.loads((Path(root) / folder / "FOLDER.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []
    names = data.get(CALLERS) if isinstance(data, dict) else None
    return [n for n in names if isinstance(n, str) and re.fullmatch(r"\w+", n)] if isinstance(names, list) else []


def caller_problems(root: Path, entry: dict, directory) -> list:
    """A declared symbol no file of the closed directory uses, tests and comments apart."""
    names = closed_callers(root, entry["folder"])
    if not names:
        return []
    base = Path(directory)
    code = "\n".join(strip((base / rel).read_text(encoding="utf-8", errors="replace"), Path(rel).suffix)
                     for rel in files_of_dir(base) if not TEST.search(rel))
    return [fail("%s/FOLDER.json" % entry["folder"], "%s lists `%s`, and the files of %s do not use it outside their tests" % (CALLERS, name, entry["dest"]),
                 "remove it from %s (and the symbol, if nothing else uses it), or call it in the closed repository and pin that commit" % CALLERS,
                 RULE_SERIES) for name in names if not re.search(r"\b%s\b" % name, code)]


def _series_lines(root: Path, wanted):
    """(relative path, line number, line) of every line of each text file of the series checkout at `root` in which `wanted` is found.
    `wanted` never matches across a newline, so a file it does not find anywhere has no line to give and is not split into lines."""
    root = Path(root)
    for current, dirs, names in os.walk(root):
        dirs[:] = sorted(d for d in dirs if d not in SKIPPED_DIRS)
        for name in sorted(names):
            path = Path(current) / name
            data = path.read_bytes() if path.is_file() else b"\0"
            if b"\0" in data[:8192]:
                continue
            text = data.decode("utf-8", errors="replace")
            if not wanted.search(text):
                continue
            relative = path.relative_to(root).as_posix()
            for number, line in enumerate(text.split("\n"), 1):
                yield relative, number, line


def _registered(root: Path) -> set:
    """Every path of the tree a MANIFEST.json of the series lists as modified or added."""
    found = set()
    for path in Path(root).rglob("MANIFEST.json"):
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except ValueError:
            continue
        if isinstance(data, dict):
            found.update(data.get("modified", []))
            found.update(data.get("added", {}))
    return found


def name_problems(root: Path, entry: dict, directory) -> list:
    """One failure per line of the series that holds the name of a source file of the closed directory. The names the series itself
    carries (registered files) are not secrets of the closed directory. The name is never printed."""
    public = {path.rsplit("/", 1)[-1] for path in _registered(root)}
    names = {rel.rsplit("/", 1)[-1] for rel in files_of_dir(directory) if Path(rel).suffix.lower() in SOURCE_SUFFIXES} - public
    if not names:
        return []
    wanted = re.compile(r"(?<![\w.-])(?:%s)(?![\w-])" % "|".join(map(re.escape, sorted(names, key=len, reverse=True))))
    return [fail("%s:%d" % (rel, number), "it names a source file of the closed directory of %s/%s (the name is not printed)" % (entry["folder"], NAME),
                 "write \"the closed directory\" in place of the file name", RULE_SERIES)
            for rel, number, line in _series_lines(root, wanted) if wanted.search(line)]


def path_problems(root: Path, dests: list) -> list:
    """One failure per line of the series that writes a file under a closed `dest` no MANIFEST.json registers. It needs no list of the closed files."""
    if not dests:
        return []
    heads = "|".join(r"[\\/]".join(map(re.escape, dest.split("/"))) for dest in dests)
    wanted = re.compile(r"(?<![\w-])(?:%s)(?:[\\/][\w.-]+)*[\\/][\w-]+(?:\.[A-Za-z0-9]+)+(?![\w-])" % heads, re.I)
    registered = _registered(root)
    return [fail("%s:%d" % (rel, number), "it names a file under a closed directory that no MANIFEST.json registers (the name is not printed)",
                 "write \"the closed directory\" (or a directory of it) in place of the file path", RULE_SERIES)
            for rel, number, line in _series_lines(root, wanted)
            if any(m.group(0).replace("\\", "/") not in registered for m in wanted.finditer(line))]


def _file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(BLOCK), b""):
            digest.update(block)
    return digest.hexdigest()


def tree_sha256_of_dir(directory) -> str:
    """The tree_sha256 of the regular files under `directory`."""
    base = Path(directory)
    return _digest([(rel, _file_sha256(base / rel)) for rel in files_of_dir(base)])


def _git(source, *args, env=None, input_bytes=None) -> subprocess.CompletedProcess:
    return subprocess.run(["git", "-C", str(source), *args], capture_output=True, env=env, input=input_bytes)


def _blob_sha256s(source, shas: list) -> list:
    """The sha256 of the bytes of each blob of `shas`, in order, from one `git cat-file --batch`."""
    done = _git(source, "cat-file", "--batch", input_bytes=("\n".join(shas) + "\n").encode())
    data, at, out = done.stdout, 0, []
    for sha in shas:
        end = data.find(b"\n", at)
        head = data[at:end].split() if end >= 0 else []
        if done.returncode or len(head) != 3 or head[1] != b"blob":
            raise SystemExit(_halt(fail(str(source), "git cat-file did not return the blob %s: %s" % (sha, done.stderr.decode(errors="replace").strip()),
                                        "run `git cat-file -p %s` in that repository and read its error" % sha, RULE_TOOL), "python tools/engine.py check"))
        size = int(head[2])
        out.append(hashlib.sha256(data[end + 1:end + 1 + size]).hexdigest())
        at = end + 1 + size + 1
    return out


def tree_sha256_of_git(source: Path, treeish: str, dest: str):
    """The tree_sha256 of the blobs of `dest` in `treeish` of the git repository at `source`, None when `dest` is not a directory there. A
    symbolic link or a submodule under it stops."""
    spec = "%s:%s" % (treeish, dest)
    kind = _git(source, "cat-file", "-t", spec)
    if kind.returncode or kind.stdout.strip() != b"tree":
        return None
    listing = _git(source, "ls-tree", "-r", "-z", spec)
    if listing.returncode:
        raise SystemExit(_halt(fail(str(source), "git ls-tree of %s failed: %s" % (spec, listing.stderr.decode(errors="replace").strip()),
                                    "run `git ls-tree -r %s` in that repository and read its error" % spec, RULE_TOOL), "python tools/engine.py check"))
    names, shas = [], []
    for record in listing.stdout.split(b"\0"):
        if not record:
            continue
        meta, _, name = record.partition(b"\t")
        mode, _kind, sha = meta.split()
        if mode not in REGULAR_MODES:
            raise SystemExit(_halt(fail("%s:%s/%s" % (treeish, dest, name.decode("utf-8", "replace")),
                                        "its mode is %s and a closed directory holds regular files only" % mode.decode(),
                                        "replace it with a regular file in the private repository, then write CLOSED.json again with `%s`"
                                        % pin_command("<series folder>"), RULE), "python tools/engine.py check"))
        names.append(name.decode("utf-8"))
        shas.append(sha.decode())
    return _digest(list(zip(names, _blob_sha256s(source, shas) if shas else [])))


def problems(entry: dict, directory) -> list:
    """The directory is the pinned one: its tree_sha256 is the entry's. A difference names both hashes."""
    have = tree_sha256_of_dir(directory)
    if have == entry["tree_sha256"]:
        return []
    return [fail("%s/%s" % (entry["folder"], NAME),
                 "the files of %s in %s hash to tree_sha256 %s and the file pins %s" % (entry["dest"], directory, have, entry["tree_sha256"]),
                 "give the directory %s of commit %s of %s, or pin the new content with `%s`"
                 % (entry["path"], entry["commit"], entry["repo"], pin_command(entry["folder"], entry["dest"], entry["repo"], entry["path"])), RULE)]


def lay_in(source: Path, dest: str, directory, env: dict) -> None:
    """Puts every file of `directory` at dest/<relative path> into the index of `env` (GIT_INDEX_FILE), mode 100644, with a fixed number of git
    processes whatever their count, as `engine.add_files` does: one `hash-object` for all the bytes (--no-filters: stored verbatim) and one
    `update-index` for all the entries."""
    files = files_of_dir(directory)
    if not files:
        return
    paths = [str(Path(directory) / rel) for rel in files]
    shas = subprocess.run(["git", "-C", str(source), "hash-object", "-w", "--no-filters", "--stdin-paths"], check=True, capture_output=True,
                          input=("\n".join(paths) + "\n").encode()).stdout.decode().split()
    if len(shas) != len(paths):
        raise SystemExit(_halt(fail(str(directory), "git hash-object returned %d objects for %d files" % (len(shas), len(paths)),
                                    "look for a file name with a newline or a file that is not readable under %s, then run the command again" % directory,
                                    RULE), "python tools/engine.py check"))
    lines = "".join("%s %s\t%s/%s\n" % (MODE, sha, dest, rel) for rel, sha in zip(files, shas))
    subprocess.run(["git", "-C", str(source), "update-index", "--add", "--index-info"], check=True, capture_output=True, env=env,
                   input=lines.encode())


def _checkout_git(checkout: Path, *args) -> str:
    done = _git(checkout, *args)
    if done.returncode:
        raise SystemExit(_halt(fail(str(checkout), "`git %s` failed: %s" % (" ".join(args), done.stderr.decode(errors="replace").strip()),
                                    "give --checkout the path of a git checkout of the private repository", RULE_TOOL), "python tools/closed.py pin --help"))
    return done.stdout.decode("utf-8", "replace").strip()


def pin(root: Path, folder: str, dest: str, repo: str, path: str, checkout: Path) -> str:
    """Writes <root>/<folder>/CLOSED.json from a clean checkout of the private repository: its HEAD commit, the tree_sha256 of <checkout>/<path>,
    the gtest suites tools/gtest_list.py derives from the files. Returns the line that says what was written."""
    import gtest_list    # imported here: gtest_list reads CLOSED.json through this module
    root, checkout = Path(root), Path(checkout)
    target = root / folder / NAME
    if not (root / folder).is_dir():
        raise SystemExit(_halt(fail(folder, "it is not a folder of the series at %s" % root,
                                    "give --folder the series folder (the directory that is to hold %s)" % NAME, RULE_TOOL), "python tools/closed.py pin --help"))
    commit = _checkout_git(checkout, "rev-parse", "HEAD")
    if _checkout_git(checkout, "status", "--porcelain", "--untracked-files=all"):
        raise SystemExit(_halt(fail(str(checkout), "the checkout has uncommitted or untracked files, so its files are not those of commit %s" % commit,
                                    "commit or remove the changes in that checkout, then run the command again", RULE), "python tools/closed.py pin --help"))
    directory = checkout / path
    if not directory.is_dir():
        raise SystemExit(_halt(fail(str(directory), "%s is not a directory of the checkout" % path,
                                    "give --path the directory of the private repository that holds the files of %s" % dest, RULE_TOOL),
                               "python tools/closed.py pin --help"))
    data = {"dest": dest, "repo": repo, "path": path, "commit": commit, "tree_sha256": tree_sha256_of_dir(directory),
            "gtest_suites": gtest_list.closed_rows(dest, directory)}
    entry = validated(folder, data)
    others = [e for e in (entries(root) if (root / "SERIES").is_file() else []) if e["folder"] != folder]
    for other in others:
        if _overlap(other["dest"], dest):
            raise SystemExit(_halt(_overlap_failure(other, entry), pin_command(folder)))
    target.write_text(json.dumps(data, indent=1, ensure_ascii=False, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    return "%s/%s: commit %s, tree_sha256 %s, %d suites" % (folder, NAME, commit, data["tree_sha256"], len(data["gtest_suites"]))


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    one = sub.add_parser("tree-sha256", help="print the tree_sha256 of a directory")
    one.add_argument("directory", type=Path)
    pinned = sub.add_parser("pin", help="write <folder>/CLOSED.json from a clean checkout of the private repository")
    pinned.add_argument("--folder", required=True, help="the series folder that holds CLOSED.json")
    pinned.add_argument("--dest", required=True, help="the directory of the Firefox tree, such as gfx/idwr")
    pinned.add_argument("--repo", required=True, help="owner/name of the private repository")
    pinned.add_argument("--path", required=True, help="the directory of that repository that holds the files")
    pinned.add_argument("--checkout", required=True, type=Path, help="a clean local checkout of that repository")
    pinned.add_argument("--root", type=Path, default=ROOT, help="the series repository (default: this one)")
    a = ap.parse_args(argv)
    if a.command == "tree-sha256":
        print(tree_sha256_of_dir(a.directory))
    else:
        print(pin(a.root, a.folder, a.dest, a.repo, a.path, a.checkout))
    return 0


if __name__ == "__main__":
    sys.exit(main())
