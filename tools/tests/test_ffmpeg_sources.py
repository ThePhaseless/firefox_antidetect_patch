"""tools/ffmpeg_sources.py: a copy of FFmpeg that is not FFmpeg's, an unlisted file and a release Mozilla does not ship are red.

The real comparison needs FFmpeg and runs in its own job; here a small repository stands for FFmpeg.

    python -m pytest tools/tests/test_ffmpeg_sources.py -q
"""
import hashlib
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ffmpeg_sources as fs  # noqa: E402

README = "The current files are from FFmpeg as of\nFFmpeg release 9.0.1 (libavcodec 63.1.101).\n"
CODE = b"int h264;\n"


def git(repo, *args):
    return subprocess.run(["git", "-C", str(repo), "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "core.autocrlf=false",
                           *args], check=True, capture_output=True, text=True).stdout.strip()


def made(tmp_path, listed_release="9.0.1", local=CODE):
    upstream = tmp_path / "ffmpeg"
    (upstream / "libavcodec").mkdir(parents=True)
    (upstream / "libavcodec" / "h264dec.c").write_bytes(CODE)
    git(upstream, "init", "-q")
    git(upstream, "add", "-A")
    git(upstream, "commit", "-qm", "release")
    src = tmp_path / "src"
    folder = src / "media" / "ffvpx" / "libavcodec"
    folder.mkdir(parents=True)
    (folder / "h264dec.c").write_bytes(local)
    (folder / "StealthCodecList.h").write_bytes(b"// ours\n")
    (src / fs.LIST).write_text("# Copied from FFmpeg n%s, FFmpeg/FFmpeg at %s\n%s  media/ffvpx/libavcodec/h264dec.c  FFmpeg:libavcodec/h264dec.c\n"
                               % (listed_release, git(upstream, "rev-parse", "HEAD"), hashlib.sha256(CODE).hexdigest()),
                               encoding="utf-8")
    return src, upstream


def test_copies_of_the_declared_release_are_green(tmp_path):
    assert fs.check(*made(tmp_path), README) == []


def test_a_changed_copy_is_red(tmp_path):
    failures = fs.check(*made(tmp_path, local=b"int h264 = 1;\n"), README)
    assert [f.where for f in failures] == ["media/ffvpx/libavcodec/h264dec.c"]


def test_a_sum_that_is_not_the_one_of_ffmpeg_is_red(tmp_path):
    src, upstream = made(tmp_path, local=b"int other;\n")
    text = (src / fs.LIST).read_text(encoding="utf-8")
    (src / fs.LIST).write_text(text.replace(hashlib.sha256(CODE).hexdigest(), hashlib.sha256(b"int other;\n").hexdigest()),
                               encoding="utf-8")
    assert "has no file" in str(fs.check(src, upstream, README)[0])


def test_an_unlisted_file_is_red(tmp_path):
    src, upstream = made(tmp_path)
    (src / "media" / "ffvpx" / "libavcodec" / "extra.c").write_bytes(b"int x;\n")
    assert [f.where for f in fs.check(src, upstream, README)] == ["media/ffvpx/libavcodec/extra.c"]


def test_another_release_of_mozilla_is_red(tmp_path):
    failures = fs.check(*made(tmp_path), README.replace("9.0.1", "9.1"))
    assert "README_MOZILLA declares 9.1" in str(failures[0])


def test_the_list_of_the_series_names_its_release_and_commit():
    release, commit, rows = fs.read_list((fs.SRC / fs.LIST).read_text(encoding="utf-8"))
    assert len(commit) == 40 and release and len(rows) > 100


def test_a_row_without_the_mark_of_ffmpeg_is_refused(tmp_path):
    src, upstream = made(tmp_path)
    text = (src / fs.LIST).read_text(encoding="utf-8")
    (src / fs.LIST).write_text(text.replace("FFmpeg:libavcodec", "libavcodec"), encoding="utf-8")
    with pytest.raises(ValueError, match="does not start with"):
        fs.check(src, upstream, README)
