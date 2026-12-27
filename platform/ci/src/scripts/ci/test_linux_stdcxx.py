#!/usr/bin/env python3
"""The Linux package starts where the retail Firefox starts: the build asks for the compatibility
library as the retail's does (scripts/ci/mozconfig.py), and the release gate holds every ELF of the
package to the retail's floor (scripts/library_parity.py, scripts/release_gates.py).

Run it directly: `python3 scripts/ci/test_linux_stdcxx.py`. The readelf listings and the retail tree
are made here: no binary tool, no download.
"""
from __future__ import annotations

import struct
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

import py_junit  # noqa: E402


def _need(name: str):
    """The module `name` of scripts/, or an assertion: a tree without it fails the test, not the file."""
    try:
        return __import__(name)
    except ImportError as exc:
        raise AssertionError("no %s: %s" % (name, exc)) from exc


def _listing(*symbols) -> str:
    """A `readelf --dyn-syms -W` listing of (bind, section, name@version)."""
    return "".join("   %d: 0000000000000000     0 FUNC    %-6s DEFAULT %5s %s (%d)\n" % (i, bind, section, name, i)
                   for i, (bind, section, name) in enumerate(symbols, 1))


RETAIL = [("GLOBAL", "UND", "memcpy@GLIBC_2.14"), ("GLOBAL", "UND", "_ZSt4cerr@GLIBCXX_3.4.19"),
          ("GLOBAL", "UND", "__cxa_guard_acquire@CXXABI_1.3.7"), ("WEAK", "UND", "__cxa_thread_atexit_impl@GLIBC_2.18")]


def _judge(ours) -> list:
    """The problems of a tree whose only ELF lists `ours`, against a retail tree whose only ELF lists RETAIL."""
    library_parity, stock_parity = _need("library_parity"), _need("stock_parity")
    elf = b"\x7fELF\x02\x01\x01" + bytes(11) + struct.pack("<H", 0x3E) + bytes(44)
    with tempfile.TemporaryDirectory() as scratch:
        tree = Path(scratch)
        (tree / "firefox").write_bytes(elf + b"ours")
        (tree / "application.ini").write_text("[App]\nVersion=1.0\n", "utf-8")
        retail = stock_parity.Files.from_entries({"firefox": elf + b"retail", "application.ini": b"x"})

        def readelf(path):
            return _listing(*(ours if Path(path).read_bytes().endswith(b"ours") else RETAIL))

        return library_parity.judge(tree, readelf=readelf, retail=lambda version, platform: retail)[1]


def test_the_linux_leg_asks_for_the_compatibility_library_as_the_retail_build_does():
    """The Linux build had no MOZ_STDCXX_COMPAT=1: libxul asked for GLIBCXX_3.4.29 and did not start on Debian 11, where the retail does."""
    legs, mozconfig = _need("legs"), _need("mozconfig")
    lines = {leg.leg: mozconfig.platform(leg, None).lines for leg in legs.LEGS}
    assert "export MOZ_STDCXX_COMPAT=1" in lines["linux-x86_64"], lines["linux-x86_64"]


def test_the_windows_leg_does_not_set_it():
    legs, mozconfig = _need("legs"), _need("mozconfig")
    lines = {leg.leg: mozconfig.platform(leg, None).lines for leg in legs.LEGS}
    assert not [line for line in lines["win-x86_64"] if "MOZ_STDCXX_COMPAT" in line], lines["win-x86_64"]


def test_a_package_above_the_retail_floor_is_refused():
    """The package of firefox-77 asked for GLIBCXX_3.4.29 where the retail of its version asks for no more than 3.4.19: nothing compared them."""
    found = _judge([("GLOBAL", "UND", "_ZSt24__throw_out_of_range_fmt@GLIBCXX_3.4.29")])
    assert len(found) == 1 and "GLIBCXX_3.4.29" in found[0] and "3.4.19" in found[0], found


def test_a_package_at_the_retail_floor_passes():
    found = _judge(RETAIL)
    assert found == [], found


def test_a_weak_reference_above_the_floor_is_not_counted():
    found = _judge([("WEAK", "UND", "arc4random@GLIBC_2.36"), ("GLOBAL", "12", "own@@GLIBCXX_9.9")])
    assert found == [], found


def test_the_gates_hold_a_linux_tree_to_the_floor_and_not_a_windows_one():
    release_gates = _need("release_gates")
    name = "assert_libraries_need_no_newer_than_retail"
    with tempfile.TemporaryDirectory() as scratch:
        linux, windows = Path(scratch) / "l", Path(scratch) / "w"
        linux.mkdir()
        windows.mkdir()
        (linux / "firefox").write_bytes(b"\x7fELF\x02\x01\x01" + bytes(11) + struct.pack("<H", 0x3E) + bytes(44))
        pe = bytearray(256)
        pe[:2], pe[0x3C:0x40], pe[0x80:0x86] = b"MZ", struct.pack("<I", 0x80), b"PE\x00\x00" + struct.pack("<H", 0x8664)
        (windows / "firefox.exe").write_bytes(bytes(pe))
        on = {tree.name: [gate.__name__ for gate in release_gates.gates_for(tree)] for tree in (linux, windows)}
    assert name in on["l"] and name not in on["w"], on


def cases() -> list:
    return py_junit.cases_of(globals(), "linux libraries: ")


def main() -> int:
    failures = 0
    found = cases()
    for case in found:
        print(("ok    " if case[1] else "FAIL  ") + case[0] + ("" if case[1] else "\n" + case.detail))
        failures += not case[1]
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
