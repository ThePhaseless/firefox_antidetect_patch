#!/usr/bin/env python3
"""Puts the files of windows-font-source.json into browser/fonts.

Usage: python put_windows_fonts.py <folder holding the files> [<fonts dir>]

Every file is read from <folder>, checked against its sha256 and written under
the name of the source; every other font file of the fonts dir is removed,
except the one Firefox ships. Nothing is written if one file is wrong.
"""
from __future__ import annotations

import hashlib
import json
import os
import sys

from gen_bundle_font_manifest import SOURCE_FILE, _FIREFOX_SUPPLIED_FILES

_FONT_SUFFIXES = (".ttf", ".ttc", ".otf")


def put(folder, fonts_dir, source_path=SOURCE_FILE):
    with open(source_path, encoding="utf-8") as fh:
        rows = json.load(fh)["files"]
    contents = {}
    wrong = []
    for row in rows:
        try:
            with open(os.path.join(folder, row["file"]), "rb") as fh:
                data = fh.read()
        except FileNotFoundError:
            wrong.append("missing %s" % row["file"])
            continue
        if hashlib.sha256(data).hexdigest() != row["sha256"]:
            wrong.append("other bytes %s" % row["file"])
        contents[row["file"]] = data
    if wrong:
        raise SystemExit("put_windows_fonts: %s does not hold the source: %s"
                         % (folder, "; ".join(wrong)))
    # Removed first: on a case-insensitive volume an old file whose name
    # differs only in case would otherwise keep its spelling.
    for name in os.listdir(fonts_dir):
        if name.lower().endswith(_FONT_SUFFIXES) and name not in _FIREFOX_SUPPLIED_FILES:
            os.remove(os.path.join(fonts_dir, name))
    for name, data in contents.items():
        with open(os.path.join(fonts_dir, name), "wb") as fh:
            fh.write(data)
    return len(contents)


def main():
    scripts_dir = os.path.dirname(os.path.abspath(__file__))
    fonts_dir = (sys.argv[2] if len(sys.argv) > 2 else
                 os.path.join(scripts_dir, "..", "browser", "fonts"))
    print("%d files put in %s" % (put(sys.argv[1], fonts_dir), fonts_dir))


if __name__ == "__main__":
    main()
