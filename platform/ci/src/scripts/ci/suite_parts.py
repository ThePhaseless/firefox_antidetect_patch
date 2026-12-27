#!/usr/bin/env python3
"""A required suite of the gate that runs in several legs of the same system, and is judged once.

    split   keep, in the pytest arguments of the suite, the files of one part (every file is in exactly one part)
    record  what a part leg leaves for the judge: the engine's launcher, the seal, the GeoIP evidence, the commit
    join    check that every part is there and that all ran the same thing, and put their junits into one

A part judges nothing: the job of the verdict joins the parts and runs the wrapper's judge once on the whole suite, with its list and its minimum.
A part that is missing, that ran another engine, another commit or another database, or a test that two parts ran, is red.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

META = "suite-part.json"


def _part(text: str) -> tuple:
    i, _, n = text.partition("/")
    if not (i.isdigit() and n.isdigit() and 1 <= int(i) <= int(n)):
        raise ValueError("a part is i/n with 1 <= i <= n, not %r" % text)
    return int(i), int(n)


def split(lines: list, part: str) -> list:
    """The options stay; of the test files, in the order the list names them, part i of n takes every n-th from the i-th. A node id goes with its file."""
    i, n = _part(part)
    head, tests = [], []
    it = iter(lines)
    for line in it:
        if line == "-m":
            head += [line, next(it)]
        else:
            tests.append(line)
    files = list(dict.fromkeys(t.split("::")[0] for t in tests))
    mine = set(files[i - 1::n])
    if not mine:
        raise ValueError("part %s of %d file(s) has nothing to run" % (part, len(files)))
    return head + [t for t in tests if t.split("::")[0] in mine]


def _sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def record(folder: Path, part: str, commit: str, binary: Path, seal: Path, geoip: Path) -> None:
    _part(part)
    folder.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(binary, folder / "binary")
    shutil.copyfile(seal, folder / "seal.json")
    shutil.copyfile(geoip, folder / "geoip-evidence.json")
    meta = {"part": part, "commit": commit, "binary_sha256": _sha(folder / "binary")}
    (folder / META).write_text(json.dumps(meta) + "\n", encoding="utf-8")


def _same_of(folder: Path, meta: dict) -> dict:
    """What every part must have in common."""
    geoip = json.loads((folder / "geoip-evidence.json").read_text(encoding="utf-8"))
    return {"commit": meta.get("commit"), "engine": _sha(folder / "binary"), "seal": _sha(folder / "seal.json"),
            "database": (geoip.get("sha256"), bool(geoip.get("env")), bool(geoip.get("exists")))}


def join(root: Path, parts: int, junit: str, out: Path) -> tuple:
    """`root` has one folder per part leg, with what that leg kept as result/. -> (problems, the folder of part 1's record)."""
    problems, found, seen = [], {}, {}
    merged = ET.Element("testsuites")
    for meta_path in sorted(root.glob("*/part/" + META)):
        folder = meta_path.parent
        try:
            meta = json.loads(meta_path.read_text(encoding="utf-8"))
            i, n = _part(str(meta["part"]))
            same = _same_of(folder, meta)
            tree = ET.parse(folder.parent / junit).getroot()
        except (OSError, ValueError, KeyError, ET.ParseError) as exc:
            problems.append("the part in %s cannot be read: %s" % (folder.parent.name, type(exc).__name__))
            continue
        if n != parts or i in found:
            problems.append("part %s was not expected (%d parts, each once)" % (meta["part"], parts))
            continue
        found[i] = (folder, same)
        for case in tree.iter("testcase"):
            name = (case.get("classname"), case.get("name"))
            if seen.setdefault(name, i) != i:
                problems.append("the test %s::%s ran in part %d and in part %d" % (name[0], name[1], seen[name], i))
        merged.extend([tree] if tree.tag == "testsuite" else list(tree))
    missing = [i for i in range(1, parts + 1) if i not in found]
    if missing:
        problems.append("no result of part %s of %d" % (", ".join(map(str, missing)), parts))
    for key in ("commit", "engine", "seal", "database"):
        if len({same[key] for _, same in found.values()}) > 1:
            problems.append("the parts did not run with the same %s" % key)
    if problems:
        return problems, None
    out.parent.mkdir(parents=True, exist_ok=True)
    ET.ElementTree(merged).write(out, encoding="utf-8", xml_declaration=True)
    return [], found[1][0]


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd")
    s = sub.add_parser("split")
    s.add_argument("--args", required=True)
    s.add_argument("--part", required=True)
    r = sub.add_parser("record")
    for name in ("--part", "--commit", "--binary", "--seal", "--geoip", "--dir"):
        r.add_argument(name, required=True)
    j = sub.add_parser("join")
    for name in ("--dir", "--parts", "--junit", "--out"):
        j.add_argument(name, required=True)
    ns = ap.parse_args(argv)
    if ns.cmd == "split":
        path = Path(ns.args)
        kept = split(path.read_text(encoding="utf-8").split(), ns.part)
        path.write_bytes("".join(line + "\n" for line in kept).encode("utf-8"))
        print("part %s runs: %s" % (ns.part, " ".join(kept)))
        return 0
    if ns.cmd == "record":
        record(Path(ns.dir), ns.part, ns.commit, Path(ns.binary), Path(ns.seal), Path(ns.geoip))
        return 0
    if ns.cmd == "join":
        problems, folder = join(Path(ns.dir), int(ns.parts), ns.junit, Path(ns.out))
        for p in problems:
            print("::error::%s" % p, file=sys.stderr)
        if problems:
            return 1
        print(folder.as_posix())  # the shell reads the engine, the seal and the evidence of part 1 from here
        return 0
    ap.error("split, record or join")


if __name__ == "__main__":
    sys.exit(main())
