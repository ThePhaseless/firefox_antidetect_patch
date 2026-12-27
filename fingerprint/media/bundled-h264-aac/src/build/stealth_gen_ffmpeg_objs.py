#!/usr/bin/env python3
"""Write media/ffvpx/stealth_ffmpeg_objs.txt: every object FFmpeg's own
Makefiles link for the decoders and parsers that
media/ffvpx/StealthConfigH264Aac.h turns on (fingerprint/media/bundled-h264-aac).

Run it again when the FFmpeg revision of stealth_ffmpeg_sources.sha256 moves:

    python build/stealth_gen_ffmpeg_objs.py <dir>

<dir> holds FFmpeg's configure, libavcodec/Makefile, libavcodec/aac/Makefile
and libavcodec/x86/Makefile at that revision. It fails when configure selects
a component that StealthConfigH264Aac.h does not turn on.
"""
import hashlib
import os
import re
import sys

TREE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(TREE, "media/ffvpx/stealth_ffmpeg_objs.txt")
MAKEFILES = ("libavcodec/Makefile", "libavcodec/aac/Makefile", "libavcodec/x86/Makefile")
ASKED = ("h264_decoder", "aac_decoder", "h264_parser", "aac_parser")
# Selected by configure and left off, with the reason.
OFF = {"DOVI_RPUDEC": "itut_t35 selects the Dolby Vision parser; Mozilla's own stubs stand for it"}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def enabled():
    """CONFIG_* that StealthConfigH264Aac.h sets to 1 for Linux x86_64."""
    text = read(os.path.join(TREE, "media/ffvpx/StealthConfigH264Aac.h"))
    return set(re.findall(r"#define CONFIG_(\w+) 1\b", text))


def hardcoded_tables():
    text = read(os.path.join(TREE, "media/ffvpx/config_unix64.h"))
    return re.search(r"#define CONFIG_HARDCODED_TABLES (\d)", text).group(1) == "1"


def check_selects(configure, on):
    todo, seen = [a.upper() for a in ASKED], set()
    selects = dict(re.findall(r'^(\w+)_select="([^"$]*)"', configure, re.M))
    while todo:
        c = todo.pop()
        if c not in seen:
            seen.add(c)
            todo += [s.upper() for s in selects.get(c.lower(), "").split()]
    missing = seen - on - set(OFF)
    if missing:
        sys.exit(f"StealthConfigH264Aac.h does not turn on: {' '.join(sorted(missing))}")


def objects(makefile, on):
    text = makefile.replace("\\\n", " ")
    for name, value in re.findall(r"^(?:X86ASM-)?OBJS-\$\(CONFIG_(\w+)\)\s*\+?=(.*)$", text, re.M):
        if name not in on:
            continue
        value = value.split("#")[0]
        for cond, objs in re.findall(r"\$\(if \$\(!CONFIG_(\w+)\),([^)]*)\)", value):
            if cond != "HARDCODED_TABLES":
                sys.exit(f"unknown condition CONFIG_{cond}")
            if not hardcoded_tables():
                value += " " + objs
        value = re.sub(r"\$\(if \$\(!CONFIG_\w+\),[^)]*\)", " ", value)
        if "$" in value:
            sys.exit(f"cannot read the objects of CONFIG_{name}: {value}")
        for obj in value.split():
            yield obj[: -len(".o")], name


def main(src):
    on = enabled()
    configure = read(os.path.join(src, "configure"))
    check_selects(configure, on)
    pinned = re.search(r"at ([0-9a-f]{40})", read(os.path.join(TREE, "media/ffvpx/stealth_ffmpeg_sources.sha256")))
    rows = {}
    for mk in MAKEFILES:
        for stem, name in objects(read(os.path.join(src, mk)), on):
            rows.setdefault(stem, name)
    out = [
        f"# Written by build/stealth_gen_ffmpeg_objs.py from FFmpeg at {pinned.group(1)}:",
        "# the objects its Makefiles link for what StealthConfigH264Aac.h turns on (path under",
        "# libavcodec without the extension, the CONFIG_ that asks for it). libavutil is",
        "# mozavutil's. stealth_check_build_files.py compares this list with the build files.",
    ] + [f"# off CONFIG_{name}: {why}" for name, why in sorted(OFF.items())]
    for f in ("configure",) + MAKEFILES:
        with open(os.path.join(src, f), "rb") as fh:
            out.append(f"# sha256 {hashlib.sha256(fh.read()).hexdigest()} {f}")
    out += [f"{stem} CONFIG_{rows[stem]}" for stem in sorted(rows)]
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main(sys.argv[1])
