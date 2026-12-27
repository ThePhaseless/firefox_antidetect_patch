"""The files of media/ffvpx the series copies from FFmpeg are compared with FFmpeg itself, and their release with Mozilla's.

    python tools/ffmpeg_sources.py [--ffmpeg <checkout>] [--readme <README_MOZILLA>]

stealth_ffmpeg_sources.sha256 says where the copies come from (the commit in its header) and lists, per file, the sha256, the path in
the tree and the path in FFmpeg. prebuild only proves that the files still have those sums, which a wrong copy would have too. This
script proves the rest: every listed file is the blob of that commit, no other file of FFmpeg's sits in the folder unlisted, and the
release of the list is the one README_MOZILLA declares for ffvpx at the Firefox tag of UPSTREAM.json (when Mozilla moves ffvpx to a
new release the copies have to move with it). Without --ffmpeg the commit is fetched from GitHub, without --readme the file is read
from Mozilla's repository: the job that runs it does both; nothing of FFmpeg is kept.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from failure import fail  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "fingerprint" / "media" / "bundled-h264-aac" / "src"
LIST = "media/ffvpx/stealth_ffmpeg_sources.sha256"
FFMPEG_URL = "https://github.com/FFmpeg/FFmpeg"
README_URL = "https://raw.githubusercontent.com/mozilla-firefox/firefox/%s/media/ffvpx/README_MOZILLA"
RULE = "backport-01-upstream-code-as-is"
UPSTREAM = "FFmpeg:"  # the mark of the third field of a row: the path that follows is one of FFmpeg's repository
HEADER = re.compile(r"FFmpeg n(?P<release>[0-9.]+), \S+ at (?P<commit>[0-9a-f]{40})")
MOZILLA_RELEASE = re.compile(r"FFmpeg release (?P<release>\d+(?:\.\d+)*)")
OURS = re.compile(r"(?i)stealth|^LICENSE|^config_components\.asm$")


def read_list(text: str) -> tuple:
    """(release, commit, [(sha256, path in the tree, path in FFmpeg)])."""
    header = HEADER.search(text)
    rows = [tuple(line.split()) for line in text.splitlines() if line.strip() and not line.startswith("#")]
    if not header or not rows or any(len(row) != 3 for row in rows):
        raise ValueError(str(fail(LIST, "no `FFmpeg n<release>, <repo> at <commit>` header, or a row that is not `sha256 path ffmpeg_path`",
                                  "write the header of the list and three fields in every row", RULE)))
    if any(not row[2].startswith(UPSTREAM) for row in rows):
        raise ValueError(str(fail(LIST, "a row whose path in FFmpeg does not start with `%s`" % UPSTREAM,
                                  "write the third field of every row as %s<path>" % UPSTREAM, RULE)))
    return header["release"], header["commit"], [(sha, path, upstream[len(UPSTREAM):]) for sha, path, upstream in rows]


def check(src: Path, ffmpeg: Path, readme: str) -> list:
    """The failures of the copies under `src` against the FFmpeg repository `ffmpeg` and Mozilla's README."""
    release, commit, rows = read_list((src / LIST).read_text(encoding="utf-8"))
    out = []
    for sha, path, upstream in rows:
        blob = subprocess.run(["git", "-C", str(ffmpeg), "cat-file", "blob", "%s:%s" % (commit, upstream)], capture_output=True)
        local = src / path
        if blob.returncode or hashlib.sha256(blob.stdout).hexdigest() != sha:
            out.append(fail(path, "FFmpeg %s has no file %s with the sha256 the list writes" % (commit[:12], upstream),
                            "copy the file from that commit and write its sum in %s" % LIST, RULE))
        elif not local.is_file() or hashlib.sha256(local.read_bytes()).hexdigest() != sha:
            out.append(fail(path, "the file of the series is not the file of FFmpeg (%s)" % upstream,
                            "copy it again from %s; a change of ours goes in a file of ours" % commit[:12], RULE))
    listed = {path for _, path, _ in rows}
    for found in sorted((src / "media" / "ffvpx").rglob("*")):
        path = found.relative_to(src).as_posix()
        if found.is_file() and path not in listed and path != LIST and not OURS.search(found.name) and found.name != "stealth.build":
            out.append(fail(path, "a file of media/ffvpx that is neither listed nor named as ours", "list it in %s or name it Stealth*" % LIST,
                            RULE))
    mozilla = MOZILLA_RELEASE.search(readme)
    if not mozilla or mozilla["release"] != release:
        out.append(fail(LIST, "the copies are FFmpeg %s, README_MOZILLA declares %s" % (release, mozilla["release"] if mozilla else "no release"),
                        "take the copies again from the release Mozilla ships", RULE))
    return out


def retried(what: str, call, tries: int = 3):
    for attempt in range(tries):
        try:
            return call()
        except (OSError, subprocess.SubprocessError) as error:
            if attempt == tries - 1:
                raise SystemExit(str(fail(what, "failed %d times: %s" % (tries, error), "run the job again when the server answers", RULE)))
            time.sleep(10 * (attempt + 1))


def fetch_ffmpeg(directory: Path, commit: str) -> Path:
    subprocess.run(["git", "init", "-q", "--bare", str(directory)], check=True)
    retried("git fetch %s" % FFMPEG_URL, lambda: subprocess.run(
        ["git", "-C", str(directory), "fetch", "-q", "--depth", "1", FFMPEG_URL, commit], check=True, timeout=600))
    return directory


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--ffmpeg", type=Path, help="a repository that has the commit of the list")
    parser.add_argument("--readme", type=Path, help="Mozilla's media/ffvpx/README_MOZILLA of the tag")
    args = parser.parse_args(argv)
    commit = read_list((SRC / LIST).read_text(encoding="utf-8"))[1]
    if args.readme:
        readme = args.readme.read_text(encoding="utf-8")
    else:
        tag = json.loads((ROOT / "UPSTREAM.json").read_text(encoding="utf-8"))["mozilla_tag"]
        readme = retried(README_URL % tag, lambda: urllib.request.urlopen(README_URL % tag, timeout=60).read().decode("utf-8"))
    with tempfile.TemporaryDirectory() as temp:
        failures = check(SRC, args.ffmpeg or fetch_ffmpeg(Path(temp) / "ffmpeg.git", commit), readme)
    for failure in failures:
        print(failure)
    print("ffmpeg sources: %s" % ("%d failures" % len(failures) if failures else "every listed file is FFmpeg's, at Mozilla's release"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
