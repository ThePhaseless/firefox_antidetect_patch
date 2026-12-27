#!/usr/bin/env python3
"""A Linux package asks the machine for no newer system library than the retail Firefox of the same version does.

The retail is built to start on the oldest distributions Mozilla supports: its build links a small
compatibility library and the old C++ ABI (MOZ_STDCXX_COMPAT=1, build/unix/mozconfig.stdcxx), so it
asks for symbol versions of glibc, libstdc++ and libgcc up to a floor. A package above that floor does
not start where the retail does ("version `GLIBCXX_3.4.29' not found"). The limits are not written here:
they are read from the retail package of the same version, every ELF of it, and every ELF of our tree
is held to them.

Weak references are not counted: the loader starts a program without them. A version that is not a
number (GLIBC_PRIVATE) is not a floor and is not counted.

    python3 scripts/library_parity.py <extracted Linux tree>
"""
from __future__ import annotations

import re
import subprocess
import sys
import tempfile
from pathlib import Path

import stock_parity

#: `readelf --dyn-syms -W` of the file at the path, as text.
def run_readelf(path: str) -> str:
    return subprocess.run(["readelf", "--dyn-syms", "-W", path], check=True, capture_output=True,
                          text=True).stdout


VERSION = re.compile(r"^(GLIBC|GLIBCXX|CXXABI|GCC)_(\d+(?:\.\d+)*)$")


def required(listing: str) -> dict:
    """{prefix: {version tuple: [symbol]}} of the undefined, not weak symbols of a readelf listing."""
    out: dict = {}
    for line in listing.splitlines():
        cols = line.split()
        if len(cols) < 8 or cols[6] != "UND" or cols[4] == "WEAK" or "@" not in cols[7]:
            continue
        symbol, version = cols[7].split("@", 1)
        found = VERSION.match(version.lstrip("@"))
        if found:
            number = tuple(int(part) for part in found.group(2).split("."))
            out.setdefault(found.group(1), {}).setdefault(number, []).append(symbol)
    return out


def elf_requirements(files: stock_parity.Files, readelf=run_readelf) -> dict:
    """{path: required(...)} of every ELF among `files`."""
    out = {}
    with tempfile.TemporaryDirectory() as scratch:
        copy = Path(scratch) / "elf"
        for path in sorted(files.under("")):
            data = files.read(path)
            if data[:4] != b"\x7fELF":
                continue
            copy.write_bytes(data)
            out[path] = required(readelf(str(copy)))
    if not out:
        raise stock_parity.ParityError("no ELF file in the tree: nothing was compared")
    return out


def limits(stock: dict) -> dict:
    """{prefix: the highest version any ELF of the retail requires}."""
    out: dict = {}
    for needs in stock.values():
        for prefix, versions in needs.items():
            out[prefix] = max(out.get(prefix, ()), max(versions))
    return out


def dotted(number: tuple) -> str:
    return ".".join(map(str, number))


def above(ours: dict, floor: dict) -> list:
    """One line per file and version of `ours` above the retail's floor."""
    out = []
    for path, needs in sorted(ours.items()):
        for prefix, versions in sorted(needs.items()):
            for number, symbols in sorted(versions.items()):
                if number > floor.get(prefix, ()):
                    out.append("%s needs %s_%s (the retail: up to %s): %d symbols, e.g. %s"
                               % (path, prefix, dotted(number),
                                  dotted(floor[prefix]) if prefix in floor else "none",
                                  len(symbols), ", ".join(sorted(symbols)[:3])))
    return out


def judge(tree: Path, readelf=run_readelf, retail=stock_parity.retail_files) -> tuple:
    """(floor, problems) of the Linux tree against the retail of its version and platform."""
    platform, version = stock_parity.platform_of(tree), stock_parity.version_of(tree)
    floor = limits(elf_requirements(retail(version, platform), readelf))
    return floor, above(elf_requirements(stock_parity.Files.from_directory(tree), readelf), floor)


def main(argv) -> int:
    if len(argv) != 2:
        print("usage: library_parity.py <extracted Linux tree>")
        return 2
    floor, problems = judge(Path(argv[1]))
    print("retail floor: " + ", ".join("%s_%s" % (p, dotted(n)) for p, n in sorted(floor.items())))
    for line in problems:
        print("ABOVE " + line)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
