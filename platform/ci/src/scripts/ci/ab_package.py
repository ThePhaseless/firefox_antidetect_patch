#!/usr/bin/env python3
"""The package manifest A/B of the engine's gate: the files of the archives of the engine published before, against the candidate's.

    python3 scripts/ci/ab_package.py seal-check <dir> [--github-output file]
    python3 scripts/ci/ab_package.py list <archive> [--out list.json]
    python3 scripts/ci/ab_package.py explain --series <dir> --from <commit> --to <commit> [--out explained.json]
    python3 scripts/ci/ab_package.py compare <published> <candidate> [--explained explained.json] [--report report.json] [--summary summary.md]
                                              [--published-archive a] [--candidate-archive b] [--expect-identical] [--newer-is-release]
                                              [--intended rows.json | --rows-at <series commit>]

`seal-check` judges a downloaded release: every archive the seal names is in <dir>, with the sha256 and the size the seal says and the sha256 of
checksums.txt; it prints the series commit of the seal (and appends series_commit=<sha> to the file of --github-output).
`list` reads a .tar.gz or .zip and writes one entry per file: path, kind (by magic bytes: elf, so, pe, dll, exe, chk, ja, text, other, link), size and
sha256. A .ja (omni.ja, browser/omni.ja), .xpi or .jar is read with a reader of its own (Mozilla's optimized layout puts the central directory first,
which zipfile refuses) and every member is an entry too, at "<container>!<path inside>".
`compare` takes two lists or two archives. Exit 1 when it is red, 2 when an input cannot be read.

  RED      a file added that no source of ours explains, or a file missing (also a member of a .ja); a file of a non-binary kind (text, other, link) whose content changed and that is neither
           explained nor build identity (the members of a .ja are such files: each one is judged, none is only reported); a kind that changed from or
           to a non-binary one.
  REPORTED compiled files whose content changed (elf, so, pe, dll, exe, chk: the build writes them again; ja: the container).
  BUILD IDENTITY. A changed text file (a member of a .ja too) is build identity when, line by line, the only lines that differ are lines that carry a
           token the build writes (IDENTITY_TOKENS: MOZ_BUILDID, the source stamp, repository and URL, by the shape of the line and of its value, never by the
           name of the file): the file with those values masked is the same on both sides. The proof is printed: of every changed text file (members of a
           .ja included) the report and the summary carry a unified diff, capped at DIFF_LINES lines. The content is read from the archives (compare given
           lists only cannot prove it: --published-archive / --candidate-archive, or archives instead of lists).
  --expect-identical (the A/A: a package against itself) is red when anything at all changed, of any class, binaries and linkage included.

CALLS INTO THE HOST. `list` also reads the linkage of every binary (elf, so, pe, dll, exe), with readers of its own: of a PE the import table and the
delay-load table (per DLL, every function by name or "#ordinal") and the exports; of an ELF the undefined symbols of .dynsym with their version and the
library the version names (.gnu.version, .gnu.version_r: "getifaddrs@GLIBC_2.3" from libc.so.6), DT_NEEDED, DT_SONAME and the defined symbols. For every
binary whose bytes changed, `compare` lists both directions: a new import or a new DT_NEEDED that the package itself does not answer is RED (a new call
into the host, even if no test runs it); one the package answers, and one that is gone, are REPORTED. linkage_ab() says when the package answers it. A
table that cannot be read in the candidate is RED, unless it could not be read in the published package either.

DECLARED IMPORTS. A new call into the host that the series makes on purpose is declared in scripts/ci/ab_intended_imports.json (next to this script; --intended
<json> reads another file): one row per import, {os: linux|windows, library: the string this gate records (a PE: the DLL in lower case; an ELF: the library the
version names, "" for an unversioned symbol), symbol, folder: the series folder, source: "<tree path>" (the FILE, never a line: a line moves with every edit
of the file, and a ":<n>" suffix is refused), why: why no host value reaches a page, and optionally
via: the function the cited file calls, when the symbol is a call of libm.so.6 inside the math implementation the build links that function to (powf ->
fdlibm_powf -> scalbnf)}. In the Firefox tree the chain is read too (the #define of the math override and the fdlibm file); the series holds neither file, so
there the row proves only the call of `via`. A new host import is accepted (reported as "declared", with its source,
the line numbers where the call is, and why) only when a row has its os, library and symbol AND the cited file holds a call of the symbol on any line (the
symbol, then "(", "::" before it allowed; the symbol without its version and without glibc's __isoc99_ rename, or `via`). The file is read from where this script lies: in the series (<root>/platform/ci/src/scripts/ci) at
<root>/<folder>/src/<tree path>, in the Firefox tree (<root>/scripts/ci) at <root>/<tree path>. A row whose file is missing or holds no call of the symbol is RED
(and its import stays red); a row is STALE, RED too, when its import is new in no binary of the candidate (new: in a binary whose bytes changed, an import its published version lacks) while the
PUBLISHED package already has it (in any binary of that OS): the declaration accepts nothing any more, the row goes. An import that is new in one binary keeps its row
even when another published binary already imports the same symbol.
CLASS ROWS. A build setting of ours that changes many imports at once is declared by one row: {os: linux, library: the library of the class, runtime:
"cxx-old-abi", floor: {version namespace: highest version}, also: [{library, symbol}], folder, source: the file that holds the setting, why}. cxx-old-abi is
MOZ_STDCXX_COMPAT=1: the row is valid only while its cited file holds "export MOZ_STDCXX_COMPAT=1". It accepts (1) a new import of its library whose
version is not above the floor (the floor is the libstdc++ of the oldest system the package is meant to start on, so what raises it is red), (2) a new
unversioned import that the same binary had under its C++11-ABI name, and (3) an import of its closed list `also` that the published package already has in
some binary. It stands only while the change of ABI lasts: once the published package imports no C++11-ABI name from the library, the row accepts nothing. A class
row that accepts nothing is stale. A cxx-old-abi row speaks of libstdc++.so.6 and of the version namespaces GLIBCXX and CXXABI only.
Every `compare` run from the command line also lists, for the pm's read, the rows of the file in use that main's copy of the file lacks (same os, library,
symbol; a class row also by its floor and its closed list): a GitHub "::notice title=declared by this branch" header (the count, 0 included) and one "::notice" line per row (os, library, symbol, source, why), and
the same list in the --summary file under "declared by this branch". Main is the commit given by --main-commit, whose default is the environment variable SERIES_MAIN
(a full lower-case 40-hex sha either way, else exit 2; empty or absent = no main commit): the commit of main the run pinned once, never the name main read when this
step runs. Its copy is read with git (`<sha>:<path>`) from the repository that holds the file in use; with --intended naming another file, the comparison is against
main's copy of the DEFAULT file's path. Without --main-commit and SERIES_MAIN, where that commit is not in the checkout, or where it has no such file, every row counts
and the header says why. It is information only: it changes neither the verdict nor the exit code.
The rows and the lines they cite belong to the NEWER side of a comparison: --rows-at <commit> (the series commit of the newer side) reads the rows with git, from
the series checkout this script lies in, as <commit>:platform/ci/src/scripts/ci/ab_intended_imports.json, and each cited file as <commit>:<folder>/src/<tree path>,
never from the working tree (the call is searched on any line of that file, rows cite the file only); a commit that is not in that checkout, or a commit without the rows file, exits 2 (never an empty list); a cited file the commit lacks
is a row that stands for nothing (intended_invalid). It excludes --intended and needs this script in the series layout. A stale row is judged against the OLDER side
(the published list): RED when the newer side is a candidate (its rows can still be edited); with --newer-is-release (the newer side is a sealed release: the A/B of
two releases, the A/A) it is reported as a "::notice" line and in the summary, never red, and not counted by --expect-identical.

EXPLAINED. `explain` names the files of ours that changed between the series commit of the published seal and the candidate's: the paths of the
series' git diff under <folder>/src/<tree path> (the file as it lies in Firefox's tree), and, for a changed <folder>/hooks.patch, the Mozilla files
whose section of the patch differs between the two commits. A package file is explained when it is one of those, by this rule (the whole of it):
  1. juggler/<rest>  ->  modules/juggler/<rest>   (juggler/moz.build serves it from resource://gre/modules/juggler/; loose on Linux, inside omni.ja on
     Windows: the "<container>!" prefix is dropped before the comparison)
  2. any other source that is not C, C++, Rust, build or script code  ->  the package files with the same basename (jar.mn and moz.build flatten and move
     files, so the basename is what is stable: StealthPingsender.sys.mjs, firefox.js, ...)
  3. a record that one of our builds writes (OWN_BUILD_RECORDS: lavapipe/VERSION.json, whose "inputs" line is the build's cache key)  ->  a source that is
     one of the files that build's key reads (lavapipe_build.INPUTS: tree paths and globs, `*` never crosses `/`); the whole file is explained
  4. the build's own flags page (chrome/toolkit/content/global/buildconfig.html, in omni.ja: about:buildconfig, which prints the configure flags)  ->  a
     changed .mozconfig or scripts/ci/mozconfig.py (BUILD_FLAGS_SOURCES): the page prints the flags those files set (CFLAGS, CXXFLAGS, ...); a web page cannot read it
  5. a changed scripts/linux_sanitize.py  ->  a changed text file (a member of a .ja too) with the same number of lines on both sides whose every differing
     line is the same line once each /home/<name> of the published side has become the home template of linux_sanitize (the template padded to the length of
     that path the way linux_sanitize pads it: its _same_length and _HOME_TEMPLATE, no copy here): the sanitizer rewrote the build user's home, and the
     published package was sanitized by the older version. The candidate's line must carry the template at every such place, so a line that keeps a host
     home, or differs in anything else, stays red. The report says it ("sanitized_homes": the lines, and "explained": scripts/linux_sanitize.py).
A file ADDED to the package is explained by the same rule (the new file of ours that the series adds, named by its source: StealthAtoms.sys.mjs under
juggler/, StealthLaunchCounter.sys.mjs in browser/components/): it is then reported with its source and is not red; an added file that no source maps to is red.
Three records are explained by their content, never by their name alone:
  6. greprefs.js (generated by the preprocessor): every line it gains or loses is, word for word, a pref line that a source one of its //@line markers names
     gains or loses the same way (a pref that got a new line there has one here too), a marker of a file the series changed (its lines moved) or blank
  7. a file that is gone from fonts/: its name is in the install manifest (browser/fonts/StealthFonts.mozbuild) of the published series commit and not in the
     candidate's. A file that is gone from anywhere else: a source of ours that would explain it by rule 1 or 2 was DELETED between the two series commits (the
     tree path is under no folder's src/ any more: a move between folders is no deletion). Any other file that is gone is red
  8. precomplete: the lines it gains and loses are exactly the loose files and directories the package gains and loses, each of them explained; a file that a
     packaging script of the series copies into the staged package (cp ... "$STAGING/<name>") comes after precomplete is written, so no line is due for it
  9. components.manifest (the build concatenates the *.manifest files): every line it gains is a line that a *.manifest source of ours gained between the two
     commits, every line it loses one that such a source lost, as many times; lines that only changed place are red
A changed source that maps to nothing is no reason: a package file that changed and that no source maps to is red. A hooks.patch is named by its files,
not by its hunks: a section that changed explains its whole file. An explained file always says which source explained it: "explained" is the list of
those sources (empty when none does), and the report and the summary print it: "(explained by <source>, <source>)".
"""
from __future__ import annotations

import argparse
import collections
import difflib
import hashlib
import json
import os
import posixpath
import re
import struct
import subprocess
import sys
import tarfile
import zipfile
import zlib
from pathlib import Path, PurePosixPath

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # the sibling module, whichever directory the script is run from
import lavapipe_build  # noqa: E402
# scripts/linux_sanitize.py lies one directory above this one in both layouts (Firefox tree: scripts/ci/ -> scripts/; series: platform/ci/src/scripts/ci/ -> platform/ci/src/scripts/)
sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import linux_sanitize  # noqa: E402

JA_EXTS = (".ja", ".xpi", ".jar")
BINARY_KINDS = {"elf", "so", "pe", "dll", "exe", "chk", "ja"}
# What the build writes into a file of the package, and where the tree says so (the Firefox tree of the series, line numbers of the file named):
#   buildid.h        build/variables.py buildid_header(): "#define MOZ_BUILDID <14 digits>" (MOZ_BUILD_DATE or the time of the build)
#   source-repo.h    build/variables.py source_repo_header(): MOZ_SOURCE_STAMP (the changeset), MOZ_SOURCE_REPO, MOZ_SOURCE_URL (<repo>/rev|commit/<changeset>)
#   AppConstants.sys.mjs (#include of both headers, toolkit/modules/moz.build EXTRA_PP_JS_MODULES): MOZ_BUILDID: "@MOZ_BUILDID@" (line 171),
#                    SOURCE_REVISION_URL: "@MOZ_SOURCE_URL@" (line 194; "" when the build records no source info)
#   application.ini  build/application.ini.in: BuildID=@MOZ_BUILDID@ (29), SourceRepository=@MOZ_SOURCE_REPO@ (31), SourceStamp=@MOZ_SOURCE_STAMP@ (34),
#                    ServerURL=...&buildid=@MOZ_BUILDID@ (50); platform.ini carries the same BuildID and source stamp
#   sourcestamp.txt  python/mozbuild/mozbuild/action/make_sourcestamp_file.py: line 1 the BuildID, line 2 the MOZ_SOURCE_URL
# A line is a token line when it matches one of these (group p: before the value, v: the value, s: after it) and its value has the shape of the token.
_HEX = r"[0-9a-f]{12,40}"
_SOURCE_URL = r"https?://[^\s\"']+/(?:rev|commit)/" + _HEX
IDENTITY_TOKENS = tuple((name, re.compile(rx)) for name, rx in (
    ("MOZ_BUILDID", r'^(?P<p>\s*MOZ_BUILDID:\s*")(?P<v>\d{14})(?P<s>",?\s*)$'),
    ("MOZ_SOURCE_URL", r'^(?P<p>\s*SOURCE_REVISION_URL:\s*")(?P<v>|' + _SOURCE_URL + r')(?P<s>",?\s*)$'),
    ("MOZ_BUILDID", r"^(?P<p>BuildID=)(?P<v>\d{14})(?P<s>\s*)$"),
    ("MOZ_SOURCE_STAMP", r"^(?P<p>SourceStamp=)(?P<v>" + _HEX + r")(?P<s>\s*)$"),
    ("MOZ_SOURCE_REPO", r"^(?P<p>SourceRepository=)(?P<v>https?://\S+)(?P<s>\s*)$"),
    ("MOZ_BUILDID", r"^(?P<p>ServerURL=.*[?&]buildid=)(?P<v>\d{14})(?P<s>(?:&.*)?\s*)$"),
    ("MOZ_BUILDID", r"^(?P<p>)(?P<v>\d{14})(?P<s>\s*)$"),  # sourcestamp.txt, line 1
    ("MOZ_SOURCE_URL", r"^(?P<p>)(?P<v>" + _SOURCE_URL + r")(?P<s>\s*)$"),  # sourcestamp.txt, line 2
))
DIFF_LINES = 40
DIFF_LINE_CHARS = 200
MAX_DIFF_BYTES = 4 << 20
# What a source of ours ships as, by rule 2: everything but code that is compiled and files that only describe the build.
NOT_SHIPPED_AS_TEXT = (".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".rs", ".mm", ".m", ".build", ".mozbuild", ".py", ".patch", ".md", ".conf",
                       ".yaml", ".yml", ".toml", ".sh", ".ini", ".in", ".idl", ".webidl", ".ipdl", ".ipdlh", ".gyp", ".gn", ".cmake")
NOT_SHIPPED_NAMES = {"jar.mn", "moz.build", "hooks.patch", "CMakeLists.txt", "Cargo.toml", "Cargo.lock", "BUILD.gn"}


class Unreadable(Exception):
    """An input that cannot be listed: never a pass."""


# ---------------------------------------------------------------- the reader of a .ja

def read_jar(data: bytes) -> list:
    """[(name, bytes)] of every member of a zip, ordinary or Mozilla's optimized layout (central directory first, offsets from the start of the file)."""
    end = data.rfind(b"PK\x05\x06", max(0, len(data) - 0xFFFF - 22))
    if end < 0 or end + 22 > len(data):
        raise Unreadable("no end of central directory record")
    _sig, _d1, _d2, _n1, total, cd_size, cd_off, _clen = struct.unpack("<4s4H2LH", data[end:end + 22])
    pos, base = cd_off, 0
    if data[pos:pos + 4] != b"PK\x01\x02":  # an ordinary zip behind a prefix: the directory ends where the record starts
        pos = end - cd_size
        base = pos - cd_off
        if pos < 0 or data[pos:pos + 4] != b"PK\x01\x02":
            raise Unreadable("no central directory where the end record says")
    members = []
    for _ in range(total):
        if data[pos:pos + 4] != b"PK\x01\x02":
            raise Unreadable("a central directory entry is not where the one before ends")
        (_s, _vm, _vn, _fl, method, _t, _d, _crc, csize, _usize, nlen, elen, clen, _dk, _ia, _ea, loff) = struct.unpack("<4s6H3L5H2L", data[pos:pos + 46])
        name = data[pos + 46:pos + 46 + nlen].decode("utf-8", "replace")
        pos += 46 + nlen + elen + clen
        if name.endswith("/"):
            continue
        lpos = loff + base
        if data[lpos:lpos + 4] != b"PK\x03\x04":
            raise Unreadable("%s: no local header at its offset" % name)
        lnlen, lelen = struct.unpack("<2H", data[lpos + 26:lpos + 30])
        start = lpos + 30 + lnlen + lelen
        raw = data[start:start + csize]
        if method == 0:
            members.append((name, raw))
        elif method == 8:
            members.append((name, zlib.decompress(raw, -15)))
        else:
            raise Unreadable("%s: compression method %d" % (name, method))
    return members


# ---------------------------------------------------------------- the linkage of a binary: what it asks of the libraries it is loaded with

LINKED_KINDS = {"elf", "so", "pe", "dll", "exe"}
# On Windows 10 and later the loader takes the UCRT and the API sets from System32 even when the application ships a copy: a function of theirs is a call
# into the host whatever the package holds.
SYSTEM_PE = ("api-ms-", "ext-ms-")
SYSTEM_PE_NAMES = {"ucrtbase.dll"}


def _cstr(data: bytes, off: int, limit: int = 4096) -> str:
    end = data.find(b"\0", off, off + limit)
    if off < 0 or off >= len(data) or end < 0:
        raise Unreadable("a string at %#x runs off the file" % off)
    return data[off:end].decode("latin-1")


def pe_linkage(data: bytes) -> dict:
    """{"imports": {dll: [function or "#ordinal"]}, "delay_imports": {...}, "exports": [name and "#ordinal" of every export that is not a forwarder]}."""
    try:
        lfanew = struct.unpack_from("<I", data, 0x3C)[0]
        if data[lfanew:lfanew + 4] != b"PE\0\0":
            raise Unreadable("no PE signature at %#x" % lfanew)
        nsec, opt_size = struct.unpack_from("<H12xH", data, lfanew + 6)
        opt = lfanew + 24
        magic = struct.unpack_from("<H", data, opt)[0]
        if magic == 0x20B:
            image_base, nrva, dirs, tfmt, flag = struct.unpack_from("<Q", data, opt + 24)[0], struct.unpack_from("<I", data, opt + 108)[0], opt + 112, "<Q", 1 << 63
        elif magic == 0x10B:
            image_base, nrva, dirs, tfmt, flag = struct.unpack_from("<I", data, opt + 28)[0], struct.unpack_from("<I", data, opt + 92)[0], opt + 96, "<I", 1 << 31
        else:
            raise Unreadable("optional header magic %#x" % magic)
        headers = struct.unpack_from("<I", data, opt + 60)[0]
        sections = [struct.unpack_from("<8xIIII", data, opt + opt_size + 40 * i) for i in range(nsec)]

        def off(rva: int) -> int:
            if rva < headers:
                return rva
            for vsize, va, rsize, raw in sections:
                if va <= rva < va + max(vsize, rsize) and rva - va < rsize:
                    return rva - va + raw
            raise Unreadable("rva %#x is in no section" % rva)

        def directory(i: int):
            return struct.unpack_from("<II", data, dirs + 8 * i) if i < nrva else (0, 0)

        tsize = struct.calcsize(tfmt)

        def thunks(rva: int) -> list:
            names, pos = [], off(rva)
            for _ in range(1 << 20):
                value = struct.unpack_from(tfmt, data, pos)[0]
                if not value:
                    return names
                names.append("#%d" % (value & 0xFFFF) if value & flag else _cstr(data, off(value & 0x7FFFFFFF) + 2))
                pos += tsize
            raise Unreadable("a thunk array with no end")

        imports, delay, exports = {}, {}, set()
        rva, _size = directory(1)
        if rva:
            pos = off(rva)
            while True:
                oft, _t, _f, name, ft = struct.unpack_from("<5I", data, pos)
                if not (oft or name or ft):
                    break
                imports.setdefault(_cstr(data, off(name)).lower(), set()).update(thunks(oft or ft))
                pos += 20
        rva, _size = directory(13)
        if rva:
            pos = off(rva)
            while True:
                attrs, name, _h, iat, inta, _b, _u, _t = struct.unpack_from("<8I", data, pos)
                if not (name or iat or inta):
                    break
                base = 0 if attrs & 1 else image_base  # attribute bit 0 clear: the fields are addresses, not rvas
                delay.setdefault(_cstr(data, off(name - base)).lower(), set()).update(thunks(inta - base))
                pos += 32
        rva, size = directory(0)
        if rva:
            ordbase, nfun, nnames, afun, anames, aords = struct.unpack_from("<16x6I", data, off(rva))
            funcs = struct.unpack_from("<%dI" % nfun, data, off(afun)) if nfun else ()
            ords = struct.unpack_from("<%dH" % nnames, data, off(aords)) if nnames else ()
            nrvas = struct.unpack_from("<%dI" % nnames, data, off(anames)) if nnames else ()
            real = {i for i, f in enumerate(funcs) if f and not rva <= f < rva + size}  # in the export directory: a forwarder to another DLL
            exports |= {"#%d" % (ordbase + i) for i in real}
            exports |= {_cstr(data, off(n)) for n, i in zip(nrvas, ords) if i in real}
    except (struct.error, IndexError) as exc:
        raise Unreadable("a PE that ends early: %s" % exc)
    return {"imports": {k: sorted(v) for k, v in sorted(imports.items())}, "delay_imports": {k: sorted(v) for k, v in sorted(delay.items())}, "exports": sorted(exports)}


def elf_linkage(data: bytes) -> dict:
    """{"soname", "needed": [DT_NEEDED], "imports": {library of the version, "" when unversioned: ["symbol@VERSION" or "symbol"]}, "exports": [defined names]}."""
    try:
        if data[4] not in (1, 2) or data[5] not in (1, 2):
            raise Unreadable("ELF class %d, data %d" % (data[4], data[5]))
        e = "<" if data[5] == 1 else ">"
        wide = data[4] == 2
        if wide:
            phoff, shoff, phentsize, phnum, shentsize, shnum = struct.unpack_from(e + "8xQQ6xHHHH", data, 24)
        else:
            phoff, shoff, phentsize, phnum, shentsize, shnum = struct.unpack_from(e + "4xII6xHHHH", data, 24)
        shfmt = e + ("IIQQQQIIQQ" if wide else "IIIIIIIIII")
        if shoff and shnum == 0:
            shnum = struct.unpack_from(shfmt, data, shoff)[5]  # more sections than e_shnum holds: section 0 carries the count
        sh = [struct.unpack_from(shfmt, data, shoff + shentsize * i) for i in range(shnum)] if shoff else []
        # (name, type, flags, addr, offset, size, link, info, align, entsize)
        by_type = {}
        for s in sh:
            by_type.setdefault(s[1], s)
        dynamic_segment = any(struct.unpack_from(e + "I", data, phoff + phentsize * i)[0] == 2 for i in range(phnum)) if phoff else False
        dynsym = by_type.get(11)
        if dynsym is None:
            if dynamic_segment or 6 in by_type:
                raise Unreadable("a dynamic ELF with no .dynsym section")
            return {"soname": None, "needed": [], "imports": {}, "exports": []}

        def strtab(link: int):
            s = sh[link]
            return lambda o: _cstr(data, s[4] + o)

        names = strtab(dynsym[6])
        symfmt = e + ("IBBHQQ" if wide else "IIIBBH")
        count = dynsym[5] // struct.calcsize(symfmt)
        syms = list(struct.iter_unpack(symfmt, data[dynsym[4]:dynsym[4] + count * struct.calcsize(symfmt)]))
        if not wide:
            syms = [(n, info, other, shndx, value, size) for n, value, size, info, other, shndx in syms]
        versym = by_type.get(0x6FFFFFFF)
        versions = struct.unpack_from(e + "%dH" % count, data, versym[4]) if versym else (0,) * count
        needed_versions = {}  # index -> (version, file)
        verneed = by_type.get(0x6FFFFFFE)
        if verneed and verneed[5]:
            vstr, pos = strtab(verneed[6]), verneed[4]
            for _ in range(verneed[7] or 1 << 16):
                _v, cnt, vfile, aux, nxt = struct.unpack_from(e + "HHIII", data, pos)
                apos = pos + aux
                for _ in range(cnt):
                    _h, _fl, other, vname, anext = struct.unpack_from(e + "IHHII", data, apos)
                    needed_versions[other] = (vstr(vname), vstr(vfile))
                    apos += anext
                if not nxt:
                    break
                pos += nxt
        imports, exports = {}, set()
        for i, (n, info, _other, shndx, _value, _size) in enumerate(syms):
            if not n or info >> 4 not in (1, 2, 10):  # GLOBAL, WEAK, GNU_UNIQUE
                continue
            name = names(n)
            if shndx:
                exports.add(name)
                continue
            version, vfile = needed_versions.get(versions[i] & 0x7FFF, (None, ""))
            imports.setdefault(vfile, set()).add(name + "@" + version if version else name)
        needed, soname = [], None
        dyn = by_type.get(6)
        if dyn:
            dstr, dfmt = strtab(dyn[6]), e + ("qQ" if wide else "iI")
            for tag, val in struct.iter_unpack(dfmt, data[dyn[4]:dyn[4] + dyn[5] - dyn[5] % struct.calcsize(dfmt)]):
                if tag == 0:
                    break
                if tag == 1:
                    needed.append(dstr(val))
                elif tag == 14:
                    soname = dstr(val)
    except (struct.error, IndexError) as exc:
        raise Unreadable("an ELF that ends early: %s" % exc)
    return {"soname": soname, "needed": needed, "imports": {k: sorted(v) for k, v in sorted(imports.items())}, "exports": sorted(exports)}


def linkage(kind: str, data: bytes) -> dict:
    """The linkage of a binary of the package, or {"error": why} when it cannot be read (red in the candidate when the published one could be read)."""
    try:
        return elf_linkage(data) if kind in ("elf", "so") else pe_linkage(data)
    except Unreadable as exc:
        return {"error": str(exc)}


def _pe_calls(link: dict) -> set:
    """{(dll, function)} of a PE, the delay-loaded ones too: a function moved between the two tables is not a new call."""
    return {(dll, f) for table in ("imports", "delay_imports") for dll, fs in link[table].items() for f in fs}


def _elf_calls(link: dict) -> set:
    return {(lib, s) for lib, ss in link["imports"].items() for s in ss}


def _is_system_pe(name: str) -> bool:
    return name.startswith(SYSTEM_PE) or name in SYSTEM_PE_NAMES


INTENDED_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ab_intended_imports.json")
INTENDED_KEYS = ("os", "library", "symbol", "folder", "source", "why")
# A CLASS row declares every import that one build setting of ours brings, not one symbol: {os, library, runtime, floor, also, folder, source, why}.
CLASS_KEYS = ("os", "library", "runtime", "floor", "also", "folder", "source", "why")
CLASS_SYMBOL = "*"  # what a class row carries as "symbol" after parsing, so that every list of rows reads it like any other
# runtime -> the line its cited file must hold (not in a comment)
CLASS_RUNTIMES = {"cxx-old-abi": re.compile(r"^[^#\n]*export MOZ_STDCXX_COMPAT=1\b", re.M)}
CXX_RUNTIME, CXX_NAMESPACES = "libstdc++.so.6", ("GLIBCXX", "CXXABI")  # the only library and version namespaces a class row of the C++ runtime speaks of
CXX11_NAMES = ("__cxx11", "B5cxx11")  # what a mangled name of the C++11 ABI carries
INTENDED_NAME = "scripts/ci/ab_intended_imports.json"


SERIES_INTENDED = "platform/ci/src/" + INTENDED_NAME  # where the series holds the file, from the root of the series checkout


def parse_intended(text: str, label: str) -> list:
    """The rows in `text` (read from `label`); not a list of complete rows is an error, never an empty list."""
    rows = json.loads(text)
    if not isinstance(rows, list):
        raise ValueError("%s: a list of rows is expected" % label)
    for i, row in enumerate(rows):
        if isinstance(row, dict) and "runtime" in row:
            problem = class_problem(row)
            if problem:
                raise ValueError("%s: row %d: %s" % (label, i, problem))
            row["symbol"] = CLASS_SYMBOL
        elif (not isinstance(row, dict) or set(row) - {"via"} != set(INTENDED_KEYS) or not all(isinstance(v, str) and v for k, v in row.items() if k == "via")
              or not all(isinstance(row[k], str) for k in INTENDED_KEYS)
              or row["os"] not in ("linux", "windows") or not row["symbol"] or row["symbol"] == CLASS_SYMBOL or not row["why"].strip()):
            raise ValueError("%s: row %d needs exactly %s (os linux or windows, a symbol, a why)" % (label, i, ", ".join(INTENDED_KEYS)))
        problem = source_problem(row["source"], row["folder"])
        if problem:
            raise ValueError("%s: row %d: %s" % (label, i, problem))
    return rows


def class_problem(row: dict):
    """None when `row` is a complete class row, else the sentence that says what it needs."""
    if (set(row) != set(CLASS_KEYS) or not all(isinstance(row[k], str) for k in ("os", "library", "runtime", "folder", "source", "why"))
            or row["os"] != "linux" or not row["library"] or not row["why"].strip()):
        return "a class row needs exactly %s (os linux, a library, a why)" % ", ".join(CLASS_KEYS)
    if row["runtime"] not in CLASS_RUNTIMES:
        return "no runtime %r; fix: one of %s" % (row["runtime"], ", ".join(CLASS_RUNTIMES))
    floor, also = row["floor"], row["also"]
    if not isinstance(floor, dict) or not floor or not all(isinstance(v, str) and re.fullmatch(r"\d+(\.\d+)*", v) for v in floor.values()):
        return "floor needs {version namespace: highest version}"
    if row["library"] != CXX_RUNTIME or set(floor) - set(CXX_NAMESPACES):
        return "a %s row speaks of %s and of the version namespaces %s only" % (row["runtime"], CXX_RUNTIME, ", ".join(CXX_NAMESPACES))
    if not isinstance(also, list) or not all(isinstance(a, dict) and set(a) == {"library", "symbol"} and all(isinstance(v, str) for v in a.values()) for a in also):
        return "also needs a list of {library, symbol}"
    return None


def within_floor(symbol: str, floor: dict) -> bool:
    """True when the version of "name@NS_1.2.3" is one of the namespaces of `floor` and not above it."""
    namespace, _, number = symbol.partition("@")[2].rpartition("_")
    if namespace not in floor or not re.fullmatch(r"\d+(\.\d+)*", number):
        return False
    return [int(x) for x in number.split(".")] <= [int(x) for x in floor[namespace].split(".")]


def _template_end(name: str, pos: int) -> int:
    """The index after the template arguments that start at name[pos] ("I" ... "E"), in a mangled C++ name; -1 when they do not close."""
    depth = 0
    while pos < len(name):
        digits = re.match(r"\d+", name[pos:])
        if digits:
            pos += len(digits[0]) + int(digits[0])
            continue
        depth += {"I": 1, "N": 1, "E": -1}.get(name[pos], 0)
        pos += 1
        if depth == 0:
            return pos
    return -1


def old_abi_name(name: str) -> str:
    """The mangled name that `name`, compiled with the C++11 ABI of libstdc++, has with the old one (_GLIBCXX_USE_CXX11_ABI=0): the [abi:cxx11] tag goes,
    and a std::__cxx11::X<...> is std::X<...>, which the mangling writes without its N ... E."""
    name = name.replace("B5cxx11", "")
    while "NSt7__cxx11" in name:
        start = name.index("NSt7__cxx11")
        pos = start + len("NSt7__cxx11")
        length = re.match(r"\d+", name[pos:])
        if not length:
            break
        end = pos + len(length[0]) + int(length[0])
        if name[end:end + 1] == "I":
            end = _template_end(name, end)
        if end < 0 or name[end:end + 1] != "E":
            break
        name = name[:start] + "St" + name[pos:end] + name[end + 1:]
    return name


def load_intended(path: str = None) -> list:
    """The rows of the declared imports (INTENDED_FILE by default); a file that is not a list of complete rows is an error, never an empty list."""
    with open(path or INTENDED_FILE, encoding="utf-8") as f:
        return parse_intended(f.read(), path or INTENDED_FILE)


def _show(root, commit: str, path: str):
    """The text of <commit>:<path> in the git checkout `root`, None when git cannot read it."""
    try:
        done = subprocess.run(["git", "-C", str(root), "show", "%s:%s" % (commit, path)], capture_output=True, check=False)
    except OSError as exc:
        raise Unreadable("git cannot run: %s" % exc)
    return done.stdout.decode("utf-8", errors="replace") if done.returncode == 0 else None


def load_rows_at(root, commit: str) -> list:
    """The rows of the declared imports as the series holds them at `commit` (a commit of the checkout `root`); a commit or a file that cannot be read is an
    error (Unreadable), never an empty list."""
    try:
        done = subprocess.run(["git", "-C", str(root), "rev-parse", "--verify", "--quiet", commit + "^{commit}"], capture_output=True, text=True, check=False)
    except OSError as exc:
        raise Unreadable("git cannot run: %s" % exc)
    if done.returncode != 0 or not done.stdout.strip():
        raise Unreadable("--rows-at %s: not a commit of the series checkout" % commit)
    text = _show(root, commit, SERIES_INTENDED)
    if text is None:
        raise Unreadable("--rows-at %s: the commit has no %s" % (commit, SERIES_INTENDED))
    return parse_intended(text, "%s:%s" % (commit, SERIES_INTENDED))


def source_root(script: str = None) -> tuple:
    """(root, in_series): where the files that the rows cite lie, from where this script lies. In the series the script is at
    <root>/platform/ci/src/scripts/ci and a file is <root>/<folder>/src/<tree path>; in the Firefox tree it is at <root>/scripts/ci and a file is <root>/<tree path>."""
    here = Path(script or os.path.abspath(__file__)).resolve().parent
    up = here.parents
    if len(up) > 4 and (up[1].name, up[2].name, up[3].name) == ("src", "ci", "platform"):
        return up[4], True
    return up[1], False


def check_row(row: dict, source: tuple = None):
    """None when the cited file of the row holds a call of its symbol on any line, else what was found (a sentence). source: as for find_row."""
    return find_row(row, source)[1]


def source_problem(source: str, folder: str = ""):
    """None when `source` is a tree path of a file (the file, never a line), else the sentence that says how to fix it."""
    if re.search(r":\d*$", source) and len(source) > 1:
        return "the source %r cites a line; fix: cite the file only: %s" % (source, source.rsplit(":", 1)[0])
    parts = (source + "/" + folder).replace("\\", "/").split("/")
    if not source or source.startswith(("/", "\\")) or ":" in source or ".." in parts:
        return "the source %r is not a tree path of a file; fix: cite the file only, as a path inside the tree (no leading /, no .., no drive): <tree path>" % source
    return None


C_LIKE = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".m", ".mm", ".rs", ".js", ".mjs", ".java", ".idl"}
# a string or a character literal is matched first, so that a // or a /* inside one stays code
_COMMENT_OR_LITERAL = re.compile(r""""(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])'|//[^\n]*|/\*.*?\*/""", re.DOTALL)


def without_comments(text: str) -> str:
    """The text of a C-like file with every comment blanked, the line numbers kept."""
    return _COMMENT_OR_LITERAL.sub(lambda m: "\n" * m.group().count("\n") + " " if m.group().startswith("/") else m.group(), text)


def chain_problem(row: dict, root: Path, in_series: bool) -> str:
    """Why a `via` row cannot stand, or None: only a libm call hides inside the implementation of a math function, and in the Firefox tree the chain is read."""
    via, symbol = row["via"], row["symbol"].split("@", 1)[0]
    if row["library"] != "libm.so.6":
        return "via is for a call of libm.so.6 inside a math function, not for %s" % (row["library"] or "an unversioned symbol")
    if in_series:
        return None  # the series holds neither Mozilla's math override nor fdlibm
    override = Path(root, "modules/fdlibm/inexact-math-override/math.h")
    if not override.is_file() or not re.search(r"^#define\s+%s\s+fdlibm_%s\b" % (re.escape(via), re.escape(via)), override.read_text(encoding="utf-8"), re.M):
        return "%s does not rename %s to fdlibm_%s" % ("modules/fdlibm/inexact-math-override/math.h", via, via)
    files = sorted(Path(root, "modules/fdlibm/src").glob("?_%s.cpp" % via))
    if not any(re.search(r"(?<![A-Za-z0-9_])%s\s*\(" % re.escape(symbol), without_comments(f.read_text(encoding="utf-8", errors="replace"))) for f in files):
        return "no fdlibm file of %s calls %s(" % (via, symbol)
    return None


def find_row(row: dict, source: tuple = None) -> tuple:
    """([the 1-based line numbers of the calls of the row's symbol in its cited file], None), or ([], what was found: a sentence). source: (root, in_series) of
    the files on disk, or (root, True, commit): the file is read with git from the series checkout `root` at that commit, never from the working tree."""
    tree = row["source"]
    problem = source_problem(tree, row["folder"])
    if problem:
        return [], problem
    root, series, *at = source or source_root()
    where = "%s/src/%s" % (row["folder"], tree) if series else tree
    path = Path(root, row["folder"], "src", tree) if series else Path(root, tree)
    if at:
        text = _show(root, at[0], where)
        if text is None:
            return [], "the file %s is not in commit %s" % (where, at[0])
    elif not path.is_file():
        return [], "the file %s is not there" % where
    else:
        text = path.read_text(encoding="utf-8", errors="replace")
    if "runtime" in row:
        wanted = CLASS_RUNTIMES[row["runtime"]]
        found = [n for n, line in enumerate(text.splitlines(), 1) if wanted.search(line)]
        return (found, None) if found else ([], "no line of %s sets MOZ_STDCXX_COMPAT=1" % where)
    # the source calls the function by its plain name: the binary's symbol has a version, and glibc's headers rename the scanf family (__isoc99_sscanf)
    name = row.get("via") or re.sub(r"^__isoc(99|23)_", "", row["symbol"].split("@", 1)[0])
    if row.get("via"):
        problem = chain_problem(row, root, series)
        if problem:
            return [], problem
    call = re.compile(r"(?<![A-Za-z0-9_])%s\s*\(" % re.escape(name))
    if Path(tree).suffix.lower() in C_LIKE:
        text = without_comments(text)
    found = [n for n, line in enumerate(text.splitlines(), 1) if call.search(line)]
    if not found:
        return [], "no line of %s calls %s(" % (where, name)
    return found, None


def linkage_ab(published: dict, candidate: dict, intended=(), source: tuple = None) -> dict:
    """The calls of every binary of both packages whose bytes changed: new and gone imports (PE: per DLL, the delay-loaded included; ELF: the undefined
    symbols of .dynsym with their version and the library the version names), new and gone libraries (ELF: DT_NEEDED). A new call is inside the package
    when the candidate package itself answers it, by this rule (the whole of it):
      PE   the DLL it names is a file of the package (by basename, any folder) that exports the function (by name, or "#ordinal") and not as a forwarder,
           and the DLL is not one the loader takes from System32 anyway (api-ms-*, ext-ms-*, ucrtbase.dll);
      ELF  a versioned symbol: the library its version names (vn_file) is an ELF of the package (by DT_SONAME or basename) that defines the symbol;
           an unversioned symbol: an ELF of the package that the binary loads (DT_NEEDED, followed through the package's own libraries) defines it;
      a new DT_NEEDED: the library is an ELF of the package.
    Anything else is a call into the host: red, unless a row of `intended` declares it (load_intended: os, library, symbol) and check_row finds a call of the
    symbol in the file the row cites (on any line): then it is "declared" (reported, with its source, the lines of the call and its why). A row that check_row
    refuses is red (intended_invalid), a row whose import is new in no binary of the candidate while the published package already has it, in any binary of its
    OS, is red (intended_stale: stale is judged per binary, as new is), and neither accepts an import. A call that is gone is reported."""
    pub = {e["path"]: e for e in published["entries"] if e.get("kind") in LINKED_KINDS}
    cand = {e["path"]: e for e in candidate["entries"] if e.get("kind") in LINKED_KINDS}
    pe_files, elf_files = {}, {}
    for path, e in cand.items():
        link = e.get("linkage") or {}
        if "!" in path or "error" in link or not link:
            continue
        base = posixpath.basename(path)
        if e["kind"] in ("elf", "so"):
            for name in {base, link.get("soname") or base}:
                elf_files.setdefault(name, []).append((path, link))
        elif not _is_system_pe(base.lower()):
            pe_files.setdefault(base.lower(), []).append((path, link))

    def pe_provider(dll: str, func: str):
        return next((p for p, link in pe_files.get(dll, ()) if func in link["exports"]), None)

    def elf_closure(link: dict) -> list:
        seen, todo, out = set(), list(link["needed"]), []
        while todo:
            name = todo.pop(0)
            if name in seen:
                continue
            seen.add(name)
            for p, l in elf_files.get(name, ()):
                out.append((p, l))
                todo += l["needed"]
        return out

    def elf_provider(link: dict, lib: str, sym: str):
        bare = sym.split("@", 1)[0]
        candidates = elf_files.get(lib, ()) if lib else elf_closure(link)
        return next((p for p, l in candidates if bare in l["exports"]), None)

    held = {"linux": set(), "windows": set()}  # what the published package imports, by OS: a declaration lasts only until the import is in it
    for e in pub.values():
        link = e.get("linkage")
        if link and "error" not in link:
            held["linux" if e["kind"] in ("elf", "so") else "windows"] |= _elf_calls(link) if e["kind"] in ("elf", "so") else _pe_calls(link)
    out = {k: [] for k in ("new_imports", "gone_imports", "new_needed", "gone_needed", "linkage_unreadable", "declared_imports", "intended_invalid", "intended_stale")}
    changed, fresh = [], set()  # the readable binaries whose bytes changed (path, os, provider, before, after); fresh: what is a new import of at least one of them
    for path in sorted(set(pub) & set(cand)):
        a, b = pub[path], cand[path]
        if a["sha256"] == b["sha256"]:
            continue
        la, lb = a.get("linkage"), b.get("linkage")
        if la is None or lb is None or "error" in la or "error" in lb or (a["kind"] in ("elf", "so")) != (b["kind"] in ("elf", "so")):
            # a table that cannot be read is never a pass: red, but for a binary that could not be read in the published package either (reported)
            both = bool(la and lb and "error" in la and "error" in lb)
            out["linkage_unreadable"].append({"path": path, "published": (la or {"error": "not read"}).get("error", "read"),
                                              "candidate": (lb or {"error": "not read"}).get("error", "read"), "red": not both})
            continue
        if b["kind"] in ("elf", "so"):
            os_name, before, after = "linux", _elf_calls(la), _elf_calls(lb)
            provider = lambda lib, sym, lb=lb: elf_provider(lb, lib, sym)  # noqa: E731
            for lib in sorted(set(lb["needed"]) - set(la["needed"])):
                out["new_needed"].append({"path": path, "library": lib, "provider": next((p for p, _l in elf_files.get(lib, ())), None)})
            for lib in sorted(set(la["needed"]) - set(lb["needed"])):
                out["gone_needed"].append({"path": path, "library": lib})
        else:
            os_name, before, after = "windows", _pe_calls(la), _pe_calls(lb)
            provider = pe_provider
        changed.append((path, os_name, provider, before, after))
        fresh |= {(os_name, lib, sym) for lib, sym in after - before}
    usable, classes, refused = {}, [], {}  # refused: by OS, why its class row cannot stand
    for row in intended:
        lines, found = find_row(row, source)
        key = (row["os"], row["library"], row["symbol"])
        if found:
            out["intended_invalid"].append(dict(row, found=found))
            if "runtime" in row:
                refused[row["os"]] = "the class row is refused: " + found
        elif "runtime" in row:
            classes.append(dict(row, lines=lines))
        elif (row["library"], row["symbol"]) in held[row["os"]] and key not in fresh:
            out["intended_stale"].append(dict(row))  # the published package imports it and no binary of the candidate gains it: the row accepts nothing any more
        else:
            usable[key] = dict(row, lines=lines)
    used = set()  # the class rows (by index) that accepted an import

    def class_row(os_name: str, lib: str, sym: str, gone: set):
        """(row, None) when a class row accepts the import, else (None, which of its rules it breaks); (None, None) with no class row for the OS."""
        why = refused.get(os_name)
        for i, row in enumerate(classes):
            if row["os"] != os_name:
                continue
            if not any(l == row["library"] and any(n in s for n in CXX11_NAMES) for l, s in held[os_name]):
                broken = "the change of ABI is over: the published package imports no C++11-ABI name from %s" % row["library"]
            elif lib == row["library"]:
                floor = ", ".join("%s %s" % kv for kv in sorted(row["floor"].items()))
                broken = None if within_floor(sym, row["floor"]) else "above the floor or outside it (%s)" % floor
            elif not lib:  # the same function of the same binary, under the name of the old ABI
                broken = None if sym in gone else "unversioned with no twin: this binary loses no C++11-ABI name of it"
            elif {"library": lib, "symbol": sym} not in row["also"]:
                broken = "not in the closed list of the class row"
            else:
                broken = None if (lib, sym) in held[os_name] else "in the closed list, but no binary of the published package imports it from %s" % lib
            if broken is None:
                used.add(i)
                return row, None
            why = broken
        return None, why

    for path, os_name, provider, before, after in changed:
        gone = {old_abi_name(s) for lib, s in before - after if not lib and old_abi_name(s) != s}
        for lib, sym in sorted(after - before):
            entry = {"path": path, "library": lib, "symbol": sym, "provider": provider(lib, sym)}
            row = usable.get((os_name, lib, sym))
            if entry["provider"] is None and not row:
                row, broken = class_row(os_name, lib, sym, gone)
                if broken:
                    entry["class_rule"] = broken
            if entry["provider"] is None and row:
                entry["declared"] = {k: row[k] for k in ("folder", "source", "why", "lines")}
                out["declared_imports"].append(entry)
            out["new_imports"].append(entry)
        for lib, sym in sorted(before - after):
            out["gone_imports"].append({"path": path, "library": lib, "symbol": sym})
    out["intended_stale"] += [{k: v for k, v in row.items() if k != "lines"} for i, row in enumerate(classes) if i not in used and held[row["os"]]]  # accepts nothing any more
    out["red"] = {
        "new_host_import": [r for r in out["new_imports"] if r["provider"] is None and "declared" not in r],
        "new_host_library": [r for r in out["new_needed"] if r["provider"] is None],
        "linkage_unreadable": [r for r in out["linkage_unreadable"] if r["red"]],
        "intended_invalid": out["intended_invalid"],
        "intended_stale": out["intended_stale"],
    }
    return out


# ---------------------------------------------------------------- list

def kind_of(path: str, head: bytes) -> str:
    low = path.lower()
    base = posixpath.basename(low)
    if low.endswith(JA_EXTS):
        return "ja"
    if head[:4] == b"\x7fELF":
        return "so" if ".so" in base else "elf"
    if head[:2] == b"MZ":
        return "dll" if low.endswith(".dll") else "exe" if low.endswith(".exe") else "pe"
    if low.endswith(".chk"):
        return "chk"  # NSS's signature of a library: written again with the library
    return "other" if b"\0" in head[:8000] else "text"


def _entry(path: str, data: bytes) -> dict:
    entry = {"path": path, "kind": kind_of(path, data[:8192]), "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
    if entry["kind"] in LINKED_KINDS:
        entry["linkage"] = linkage(entry["kind"], data)
    return entry


def _files(archive: str):
    """(path, bytes or None for a link, link target) of every file of the archive, whole in memory one at a time."""
    if archive.endswith((".tar.gz", ".tgz", ".tar")):
        with tarfile.open(archive, "r:*") as tf:
            for m in tf:
                name = m.name[2:] if m.name.startswith("./") else m.name
                if m.isfile():
                    yield name, tf.extractfile(m).read(), None
                elif m.issym() or m.islnk():
                    yield name, None, m.linkname
    elif archive.endswith(".zip"):
        with zipfile.ZipFile(archive) as zf:
            for i in zf.infolist():
                if not i.is_dir():
                    yield i.filename, zf.read(i), None
    else:
        raise Unreadable("%s: neither .tar.gz nor .zip" % archive)


def list_archive(archive: str) -> dict:
    entries = []
    for name, data, target in _files(archive):
        if data is None:
            entries.append({"path": name, "kind": "link", "size": 0, "sha256": hashlib.sha256(target.encode()).hexdigest()})
            continue
        entry = _entry(name, data)
        entries.append(entry)
        if entry["kind"] == "ja":
            try:
                members = read_jar(data)
            except (Unreadable, struct.error, zlib.error) as exc:
                raise Unreadable("%s!: cannot read it as a zip: %s" % (name, exc))
            entries += [_entry("%s!%s" % (name, inner), blob) for inner, blob in members]
    entries.sort(key=lambda e: e["path"])
    return {"archive": os.path.basename(archive), "count": len(entries), "entries": entries}


# ---------------------------------------------------------------- the published release

def seal_check(directory: str) -> dict:
    with open(os.path.join(directory, "seal.json"), encoding="utf-8") as f:
        seal = json.load(f)
    with open(os.path.join(directory, "checksums.txt"), encoding="utf-8") as f:
        sums = {line.split(None, 1)[1].strip().lstrip("*"): line.split()[0] for line in f if line.strip()}
    problems = []
    for name, want in sorted(seal["assets"].items()):
        path = os.path.join(directory, name)
        if not os.path.isfile(path):
            problems.append("%s: named by the seal, not downloaded" % name)
            continue
        h, size = hashlib.sha256(), 0
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
                size += len(chunk)
        if h.hexdigest() != want["sha256"]:
            problems.append("%s: sha256 %s, the seal says %s" % (name, h.hexdigest(), want["sha256"]))
        if size != want["size"]:
            problems.append("%s: %d bytes, the seal says %d" % (name, size, want["size"]))
        if sums.get(name) != want["sha256"]:
            problems.append("%s: checksums.txt says %s, the seal says %s" % (name, sums.get(name), want["sha256"]))
    return {"tag": seal["tag"], "series_commit": seal["series_commit"], "source_commit": seal["source_commit"], "assets": sorted(seal["assets"]), "problems": problems}


# ---------------------------------------------------------------- explain

def _sections(patch: str) -> dict:
    """{file: the section of the patch for it, without the index line}."""
    out, name, lines = {}, None, []
    for line in patch.splitlines():
        if line.startswith("diff --git "):
            if name:
                out[name] = "\n".join(lines)
            name, lines = line.split(" b/", 1)[1], []
        elif not line.startswith("index "):
            lines.append(line)
    if name:
        out[name] = "\n".join(lines)
    return out


def _git(series: str, *args: str) -> str:
    done = subprocess.run(["git", "-C", series, *args], capture_output=True, text=True, encoding="utf-8", check=False)
    return done.stdout if done.returncode == 0 else ""


def explain(series: str, old: str, new: str) -> dict:
    names = _git(series, "diff", "--name-only", "--no-renames", old, new).splitlines()
    if not names and _git(series, "rev-parse", "--verify", old + "^{commit}") == "":
        raise Unreadable("%s is not a commit of %s" % (old, series))
    sources = set()
    for path in names:
        if posixpath.basename(path) == "hooks.patch":
            before, after = _sections(_git(series, "show", "%s:%s" % (old, path))), _sections(_git(series, "show", "%s:%s" % (new, path)))
            sources |= {f for f in set(before) | set(after) if before.get(f) != after.get(f)}
        elif "/src/" in path:
            sources.add(path.split("/src/", 1)[1])
    prefs, fonts = changed_prefs(series, old, new, names), removed_fonts(series, old, new)
    return {"from": old, "to": new, "changed_files_of_the_series": len(names), "sources": sorted(sources), "prefs": prefs, "removed_fonts": fonts, "staged": staged_files(series, new),
            "removed_sources": removed_sources(series, old, new), "manifests": changed_manifests(series, old, new, names)}


# ---------------------------------------------------------------- what a source declares, for the package files the build generates from it

PREF_LINE = re.compile(r'\s*(?:pref|user_pref|sticky_pref|lockPref)\(\s*"([^"]+)"')
GENERATED_MARKER = re.compile(r'//@line \d+ "\$SRCDIR/([^"]+)"')
FONT_MANIFEST = "browser/fonts/StealthFonts.mozbuild"
_FONT_LIST = re.compile(r"FINAL_TARGET_FILES\.fonts \+= \[(.*?)\]", re.S)


def _changed_lines(before: list, after: list) -> list:
    a, b = collections.Counter(before), collections.Counter(after)
    return list((a - b).elements()) + list((b - a).elements())


def changed_prefs(series: str, old: str, new: str, names) -> dict:
    """{tree path: {"added": [...], "removed": [...]}}: the pref definition lines (stripped) that the source gains and loses between the two series commits. A
    hooks.patch is a patch on Mozilla's file, so the file gains what the patch newly adds or no longer removes."""
    out = {}

    def add(tree, gained, lost):
        for side, lines in (("added", gained), ("removed", lost)):
            found = [l.strip() for l in lines.elements() if PREF_LINE.match(l)]
            if found:
                out.setdefault(tree, {"added": [], "removed": []})[side] += found

    for path in names:
        if posixpath.basename(path) == "hooks.patch":
            before, after = _sections(_git(series, "show", "%s:%s" % (old, path))), _sections(_git(series, "show", "%s:%s" % (new, path)))
            for tree in set(before) | set(after):
                was, now = ({s: collections.Counter(l[1:] for l in side.get(tree, "").splitlines() if l[:1] == s and l[:3] not in ("+++", "---")) for s in "+-"}
                            for side in (before, after))
                add(tree, (now["+"] - was["+"]) + (was["-"] - now["-"]), (was["+"] - now["+"]) + (now["-"] - was["-"]))
        elif "/src/" in path and path.endswith(".js"):  # a pref file; a font or another binary file of the series is not text
            a, b = (collections.Counter(_git(series, "show", "%s:%s" % (c, path)).splitlines()) for c in (old, new))
            add(path.split("/src/", 1)[1], b - a, a - b)
    return out


def fonts_of(series: str, commit: str) -> set:
    """The font files the install manifest of the series installs at a commit."""
    out = set()
    for path in _git(series, "ls-tree", "-r", "--name-only", commit).splitlines():
        if path.endswith("/src/" + FONT_MANIFEST):
            text = "\n".join(l.split("#", 1)[0] for l in _git(series, "show", "%s:%s" % (commit, path)).splitlines())  # comments go first: one may hold a "]"
            for block in _FONT_LIST.findall(text):
                out |= set(re.findall(r'"([^"]+)"', block))
    return out


def removed_fonts(series: str, old: str, new: str) -> list:
    """The font files the older manifest installs and the newer one does not; [] when the newer manifest cannot be read."""
    now = fonts_of(series, new)
    return sorted(fonts_of(series, old) - now) if now else []


def removed_sources(series: str, old: str, new: str) -> list:
    """The tree paths that have a file of ours under some <folder>/src/ at the older commit and under none at the newer; [] when the newer tree cannot be read."""
    before, now = ({p.split("/src/", 1)[1] for p in _git(series, "ls-tree", "-r", "--name-only", c).splitlines() if "/src/" in p} for c in (old, new))
    return sorted(before - now) if now else []


def changed_manifests(series: str, old: str, new: str, names) -> dict:
    """{tree path: {"added": [...], "removed": [...]}}: the lines (stripped) that a *.manifest source of ours gains and loses between the two series commits."""
    out = {}
    for path in names:
        if "/src/" in path and path.endswith(".manifest"):
            a, b = (collections.Counter(l.strip() for l in _git(series, "show", "%s:%s" % (c, path)).splitlines() if l.strip()) for c in (old, new))
            out[path.split("/src/", 1)[1]] = {"added": sorted((b - a).elements()), "removed": sorted((a - b).elements())}
    return out


STAGED_COPY = re.compile(r'^\s*cp\s+(?:-\S+\s+)*\S+\s+"?\$STAGING/([^"\s*]+[^"\s*/])"?\s*$', re.M)


def staged_files(series: str, commit: str) -> list:
    """The files that a packaging script of the series copies by name into the staged package at a commit."""
    out = set()
    for path in _git(series, "ls-tree", "-r", "--name-only", commit).splitlines():
        if posixpath.basename(path).startswith("package_") and path.endswith(".sh"):
            out |= set(STAGED_COPY.findall(_git(series, "show", "%s:%s" % (commit, path))))
    return sorted(out)


def greprefs_explained(old: bytes, new: bytes, prefs: dict, sources=()) -> list:
    """The generating sources (those the //@line markers of greprefs.js name) that account for every differing line; [] when one line has none. A pref line is
    accounted for when a generator gains (or loses) that very line; a pref the package loses and a generator gives a new line must have one in the package too,
    and the other way round. A differing marker names a changed source of the series."""
    a, b = _text(old), _text(new)
    generators = {m.group(1) for m in map(GENERATED_MARKER.match, a + b) if m}
    left = {side: {g: collections.Counter(prefs.get(g, {}).get(side, ())) for g in generators} for side in ("added", "removed")}
    names = {side: {PREF_LINE.match(l).group(1) for c in left[side].values() for l in c} for side in left}
    seen = {"added": set(), "removed": set()}
    by = set()
    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
        if tag == "equal":
            continue
        for side, line in [("removed", l) for l in a[i1:i2]] + [("added", l) for l in b[j1:j2]]:
            line = line.strip()
            if not line:
                continue
            marker = GENERATED_MARKER.fullmatch(line)
            if marker:
                if marker.group(1) not in sources:
                    return []
                by.add(marker.group(1))
                continue
            found = next((g for g in sorted(generators) if left[side][g][line] > 0), None)
            if found is None:
                return []
            left[side][found][line] -= 1
            seen[side].add(PREF_LINE.match(line).group(1))
            by.add(found)
    if (seen["removed"] & names["added"]) - seen["added"] or (seen["added"] & names["removed"]) - seen["removed"]:
        return []
    return sorted(by)


def components_explained(old: bytes, new: bytes, manifests: dict) -> list:
    """The *.manifest sources that account for every line components.manifest gains or loses; [] when one line has none, or no line is gained or lost."""
    a, b = (collections.Counter(l.strip() for l in _text(data) if l.strip()) for data in (old, new))
    by = set()
    for side, lines in (("added", b - a), ("removed", a - b)):
        left = {source: collections.Counter(m[side]) for source, m in manifests.items()}
        for line in lines.elements():
            found = next((source for source in sorted(left) if left[source][line] > 0), None)
            if found is None:
                return []
            left[found][line] -= 1
            by.add(found)
    return sorted(by)


def _directories(entries) -> set:
    out = set()
    for path in entries:
        if "!" not in path:
            out.update("/".join(path.split("/")[:n]) + "/" for n in range(1, len(path.split("/"))))
    return out


def precomplete_explained(old: bytes, new: bytes, pub: dict, cand: dict, added: list, missing: list, staged=()) -> bool:
    """True when the lines precomplete gains and loses are exactly the loose files (and directories) the package gains and loses, each already explained."""
    if any(not r["explained"] for r in added) or any(r["red"] for r in missing):
        return False
    a, b = collections.Counter(_text(old)), collections.Counter(_text(new))
    was, now = _directories(pub), _directories(cand)
    lost = ['remove "%s"' % r["path"] for r in missing if "!" not in r["path"]] + ['rmdir "%s"' % d for d in was - now]
    listed = set(_text(new))
    gained = ['remove "%s"' % r["path"] for r in added if "!" not in r["path"] and (r["path"] not in staged or 'remove "%s"' % r["path"] in listed)] + ['rmdir "%s"' % d for d in now - was]
    return bool(lost or gained) and a - b == collections.Counter(lost) and b - a == collections.Counter(gained)


# Records one of our builds writes into the package, and the files that build's key reads: a changed source among them explains the record.
# The flags page (rule 4) is such a record too: about:buildconfig prints the configure flags, which the series' .mozconfig and the CI layer set.
BUILD_FLAGS_SOURCES = (".mozconfig", "scripts/ci/mozconfig.py")
OWN_BUILD_RECORDS = {"lavapipe/VERSION.json": lavapipe_build.INPUTS,
                     "chrome/toolkit/content/global/buildconfig.html": BUILD_FLAGS_SOURCES}


def _matches(src: str, pattern: str) -> bool:
    """A tree path against a tree path or a glob: segment by segment, so `*` never crosses `/` and the pattern is anchored at the root."""
    return len(PurePosixPath(src).parts) == len(PurePosixPath(pattern).parts) and PurePosixPath(src).match(pattern)


def _explained_by(path: str, sources) -> list:
    """The sources that explain a package file, sorted; [] when none does."""
    inside = path.rsplit("!", 1)[-1]
    base = posixpath.basename(inside)
    own = OWN_BUILD_RECORDS.get(inside, ())
    by = set()
    for src in sources:
        if src.startswith("juggler/") and inside == "modules/" + src:
            by.add(src)
        elif posixpath.basename(src) == base and base not in NOT_SHIPPED_NAMES and not src.lower().endswith(NOT_SHIPPED_AS_TEXT):
            by.add(src)
        elif any(_matches(src, pattern) for pattern in own):
            by.add(src)
    return sorted(by)


# ---------------------------------------------------------------- the content of a changed file: its diff, and the proof that it is build identity

def read_entries(archive: str, paths) -> dict:
    """{path: bytes} of the given paths of the archive ("<container>!<member>" for a member of a .ja), in one pass over it."""
    want = set(paths)
    containers = {p.split("!", 1)[0] for p in want if "!" in p}
    out = {}
    for name, data, _target in _files(archive):
        if data is None:
            continue
        if name in want:
            out[name] = data
        if name in containers:
            for inner, blob in read_jar(data):
                if name + "!" + inner in want:
                    out[name + "!" + inner] = blob
    return out


def _text(data: bytes) -> list:
    return data.decode("utf-8", "replace").splitlines()


def _mask(line: str):
    """(the line with the value of the token it carries replaced by <NAME>, the name), or (the line, None) when it carries none."""
    for name, rx in IDENTITY_TOKENS:
        m = rx.match(line)
        if m:
            return m.group("p") + "<" + name + ">" + m.group("s"), name
    return line, None


def build_identity(old: bytes, new: bytes) -> list:
    """The tokens that differ when the two texts differ in nothing else: the same number of lines, and every line that differs is a token line on both
    sides, the same line once its value is masked. [] otherwise. By the content of the lines, never by the name of the file."""
    a, b = _text(old), _text(new)
    if len(a) != len(b):
        return []
    tokens = set()
    for x, y in zip(a, b):
        if x == y:
            continue
        mx, nx = _mask(x)
        my, ny = _mask(y)
        if nx is None or mx != my:
            return []
        tokens.add(nx)
    return sorted(tokens)


SANITIZER_SOURCE = "scripts/linux_sanitize.py"
_HOME_PATH = re.compile(r"/home/[A-Za-z0-9_.-]+")


def _home_rewritten(published: str, candidate: str) -> bool:
    """True when the candidate's line is the published one with each /home/<name> replaced by the home template of linux_sanitize, padded to that path's length."""
    def template(m):
        return linux_sanitize._same_length(linux_sanitize._HOME_TEMPLATE, len(m.group(0))).decode()
    return _HOME_PATH.sub(template, published) == candidate


def sanitized_homes(old: bytes, new: bytes) -> int:
    """How many lines differ, when the two texts have the same number of lines and every differing line is a build home that the sanitizer rewrote
    (_home_rewritten); 0 otherwise (also when no line differs)."""
    a, b = _text(old), _text(new)
    if len(a) != len(b):
        return 0
    differing = [(x, y) for x, y in zip(a, b) if x != y]
    return len(differing) if all(_home_rewritten(x, y) for x, y in differing) else 0


def unified_diff(old: bytes, new: bytes, cap: int = DIFF_LINES) -> list:
    """The unified diff of two texts (one line of context), at most `cap` lines, each at most DIFF_LINE_CHARS characters, then a line saying how many more."""
    lines = list(difflib.unified_diff(_text(old), _text(new), "published", "candidate", n=1, lineterm=""))
    out = [l if len(l) <= DIFF_LINE_CHARS else l[:DIFF_LINE_CHARS] + "..." for l in lines[:cap]]
    if len(lines) > cap:
        out.append("... %d more lines" % (len(lines) - cap))
    return out


# ---------------------------------------------------------------- compare

def compare(published: dict, candidate: dict, sources=(), published_archive=None, candidate_archive=None, expect_identical=False,
            intended=None, source=None, newer_is_release=False, prefs=None, removed_fonts=(), staged=(), removed_sources=(), manifests=None) -> dict:
    """The A/B of two lists. The archives (when given) are read for the content of the changed text files: their diff and the proof of build identity.
    intended: the rows of the declared imports (None: the file next to this script); source: (root, in_series) of the files they cite (None: from this script),
    or (root, True, commit) to read them with git at a commit. newer_is_release: the newer side is a sealed release, whose rows can no longer be edited: a stale
    row (judged against the older side) is reported, never red, and not counted by expect_identical."""
    pub = {e["path"]: e for e in published["entries"]}
    cand = {e["path"]: e for e in candidate["entries"]}
    out = {k: [] for k in ("added", "missing", "changed_binary", "changed_ja_entry", "changed_build_identity", "changed_non_binary")}
    same = 0
    changed = []
    sanitizer_changed = SANITIZER_SOURCE in set(sources)
    for path in sorted(set(pub) | set(cand)):
        a, b = pub.get(path), cand.get(path)
        if a is None:
            out["added"].append({"path": path, "kind": b["kind"], "explained": _explained_by(path, sources)})
        elif b is None:
            folder, name = posixpath.split(path)
            gone = folder == "fonts" and name in removed_fonts
            why = [FONT_MANIFEST] if gone else [] if folder == "fonts" else _explained_by(path, removed_sources)
            out["missing"].append({"path": path, "kind": a["kind"], "explained": why, "red": not why})
        elif a["sha256"] == b["sha256"] and a["kind"] == b["kind"]:
            same += 1
        else:
            changed.append((path, a, b))
    # the content of the changed text files, one pass over each archive
    texts = [p for p, a, b in changed if a["kind"] == "text" and b["kind"] == "text" and max(a["size"], b["size"]) <= MAX_DIFF_BYTES]
    old_data = read_entries(published_archive, texts) if published_archive and texts else {}
    new_data = read_entries(candidate_archive, texts) if candidate_archive and texts else {}
    for path, a, b in changed:
        row = {"path": path, "kind": b["kind"], "was": a["kind"], "size": [a["size"], b["size"]], "explained": _explained_by(path, sources)}
        compiled = a["kind"] in BINARY_KINDS and b["kind"] in BINARY_KINDS
        row["build_identity"] = []
        if path in old_data and path in new_data:
            row["diff"] = unified_diff(old_data[path], new_data[path])
            row["build_identity"] = build_identity(old_data[path], new_data[path])
            if sanitizer_changed and not row["build_identity"] and not row["explained"]:
                row["sanitized_homes"] = sanitized_homes(old_data[path], new_data[path])
                if row["sanitized_homes"]:
                    row["explained"] = [SANITIZER_SOURCE]
        if path in old_data and path in new_data and not row["explained"] and not row["build_identity"]:
            if posixpath.basename(path.rsplit("!", 1)[-1]) == "greprefs.js":
                row["explained"] = greprefs_explained(old_data[path], new_data[path], prefs or {}, sources)
            elif posixpath.basename(path.rsplit("!", 1)[-1]) == "components.manifest":
                row["explained"] = components_explained(old_data[path], new_data[path], manifests or {})
            elif path == "precomplete" and precomplete_explained(old_data[path], new_data[path], pub, cand, out["added"], out["missing"], staged):
                row["explained"] = ["the files the package gains and loses"]
        # green when the build wrote the whole difference (proved by the content) or a source of ours explains it; compiled files are only reported
        row["red"] = not compiled and not row["build_identity"] and not row["explained"]
        if "!" in path:
            out["changed_ja_entry"].append(row)
        elif compiled:
            out["changed_binary"].append(row)
        elif row["build_identity"]:
            out["changed_build_identity"].append(row)
        else:
            out["changed_non_binary"].append(row)
    links = linkage_ab(published, candidate, load_intended() if intended is None else intended, source)
    red = {"added": [r for r in out["added"] if not r["explained"]], "missing": [r for r in out["missing"] if r["red"]],
           "changed_non_binary_unexplained": [r for r in out["changed_non_binary"] if r["red"]],
           "changed_ja_entry_unexplained": [r for r in out["changed_ja_entry"] if r["red"]]}
    red.update(links.pop("red"))
    if newer_is_release:
        red["intended_stale"] = []
    report = {"published": published.get("archive"), "candidate": candidate.get("archive"), "unchanged": same, "sources_named": len(sources),
              "newer_is_release": bool(newer_is_release)}
    report.update(out)
    report.update(links)
    report["counts"] = {k: len(v) for k, v in out.items()}
    report["counts"].update({k: len(v) for k, v in links.items()})
    report["counts"]["unchanged"] = same
    if expect_identical:  # the A/A: a package against itself changes nothing, in any class
        red["not_identical"] = ["%s %d" % (k, n) for k, n in report["counts"].items() if k != "unchanged" and n and not (newer_is_release and k == "intended_stale")]
    report["red"] = {k: len(v) for k, v in red.items() if v}
    report["verdict"] = "red" if report["red"] else "green"
    return report


def summary(report: dict, limit: int = 40) -> str:
    lines = ["package A/B: %s -> %s: %s" % (report["published"], report["candidate"], report["verdict"].upper())]
    lines.append("  " + ", ".join("%s %d" % (k.replace("_", " "), n) for k, n in report["counts"].items()) + "; %d sources named" % report["sources_named"])
    if report["red"]:
        lines.append("  red: " + ", ".join("%s %d" % (k.replace("_", " "), n) for k, n in report["red"].items()))
    for key in ("added", "missing", "changed_non_binary", "changed_build_identity", "changed_ja_entry"):
        for row in report[key][:limit]:
            if key in ("added", "missing") and not row["explained"]:
                mark = "  <-- RED"
            elif key in ("added", "missing"):
                mark = "  (explained by %s)" % ", ".join(row["explained"])
            elif row.get("build_identity"):
                mark = "  (build identity: %s)" % ", ".join(row["build_identity"])
            elif row.get("sanitized_homes"):
                mark = "  (explained by %s: the build home of %d lines is rewritten to its template)" % (SANITIZER_SOURCE, row["sanitized_homes"])
            elif row["explained"]:
                mark = "  (explained by %s)" % ", ".join(row["explained"])
            elif row["red"]:
                mark = "  <-- RED: no source of ours explains it and its differing lines are not build identity"
            else:
                mark = "  (reported)"
            lines.append("  %-22s %s [%s]%s" % (key.replace("_", " "), row["path"], row["kind"], mark))
            lines += ["      | " + d for d in row.get("diff", ())]
        if len(report[key]) > limit:
            lines.append("  %s: %d more in the report" % (key, len(report[key]) - limit))
    lines.append("  changed binaries (reported): %d" % report["counts"]["changed_binary"])
    # the calls into libraries, both directions: a new one into the host is red, a new one the package answers and a gone one are reported
    for key, label in (("new_imports", "new import"), ("new_needed", "new library"), ("gone_imports", "gone import"), ("gone_needed", "gone library"),
                       ("linkage_unreadable", "unreadable table")):
        rows = report.get(key, [])
        for row in rows[:limit]:
            if key == "linkage_unreadable":
                what, mark = "published: %s; candidate: %s" % (row["published"], row["candidate"]), "  <-- RED" if row["red"] else "  (reported)"
            else:
                what = "%s %s" % (row["library"] or "(unversioned)", row["symbol"]) if "symbol" in row else row["library"]
                if key.startswith("new"):
                    host = ("  <-- RED: a new call into the host; fix: remove the call, or declare it in %s (os, library, symbol, series folder, source file, why); "
                            "rule: a call into the host is accepted only when the series declares it and the declared file holds a call of the symbol" % INTENDED_NAME
                            if "symbol" in row else "  <-- RED: a new library of the host")
                    if row["provider"] is not None:
                        mark = "  (inside the package: %s)" % row["provider"]
                    elif row.get("declared"):
                        at = row["declared"]["lines"]
                        mark = "  (declared: %s (line%s %s), series folder %s: %s)" % (row["declared"]["source"], "s" if len(at) > 1 else "", ", ".join(map(str, at)),
                                                                                     row["declared"]["folder"], row["declared"]["why"])
                    else:
                        mark = host + ("; class row: " + row["class_rule"] if row.get("class_rule") else "")
                else:
                    mark = "  (reported)"
            lines.append("  %-16s %s: %s%s" % (label, row["path"], what, mark))
        if len(rows) > limit:
            lines.append("  %s: %d more in the report" % (label, len(rows) - limit))
    # the rows of the declared imports that cannot stand, whether or not their import is in this candidate
    for key, why in (("intended_invalid", "{found}; fix: make the row cite the file that holds the call, or delete the row; "
                                          "rule: a declared import is accepted only when the cited file of the series holds a call of the symbol, and an import with a refused row stays red"),
                     ("intended_stale", "the published package already imports it and no binary of the candidate gains it; fix: delete the row; rule: a declaration lasts only until the import is in the published package")):
        for row in report.get(key, [])[:limit]:
            mark = ("  (reported, not red: the newer side is a release, its rows are sealed; delete the row in the next candidate)"
                    if key == "intended_stale" and report.get("newer_is_release") else "  <-- RED")
            lines.append("  %-16s %s (%s %s %s): %s%s" % ("declared import", row["source"], row["os"], row["library"] or "(unversioned)", row["symbol"],
                                                         why.format(found=row.get("found")), mark))
        if len(report.get(key, [])) > limit:
            lines.append("  %s: %d more in the report" % (key, len(report[key]) - limit))
    return "\n".join(lines)


def _git_out(directory: str, *args: str):
    """The stdout of `git -C directory args`, None when git fails or is not there."""
    try:
        done = subprocess.run(["git", "-C", directory, *args], capture_output=True, text=True, encoding="utf-8", check=False)
    except OSError:
        return None
    return done.stdout if done.returncode == 0 else None


def _repo_path(file: str):
    """The path of `file` relative to the root of the git repository that holds it (with /), None when it is in none."""
    prefix = _git_out(os.path.dirname(os.path.abspath(file)), "rev-parse", "--show-prefix")
    return None if prefix is None else prefix.strip() + os.path.basename(file)


def _row_key(row: dict) -> tuple:
    """What makes a row the same row on main: a class row (no symbol in the file) accepts what its floor and its closed list say."""
    return (row["os"], row["library"], row.get("symbol", CLASS_SYMBOL), json.dumps(row.get("floor"), sort_keys=True),
            json.dumps(sorted((a["library"], a["symbol"]) for a in row.get("also") or ())))


def declared_by_branch(rows: list, used: str = None, at: tuple = None, main_commit: str = None) -> tuple:
    """(new_rows, header, label): the rows of `rows` (read from the file `used`, INTENDED_FILE by default) that main's copy of the file lacks (same os,
    library, symbol; a class row also by its floor and its closed list), and the header line. Main is `main_commit`, the full sha of the commit of main the run pinned (--main-commit, default the environment variable SERIES_MAIN): its copy is read with git
    (`<sha>:<path>`) from the repository that holds `used`, at the path of the DEFAULT file relative to the root of its own repository (the path of `used` itself
    when it is the default). Without a main commit, without that commit in the checkout, or without the file there, every row counts and the header says why.
    `at` = (root, rel): the rows were read with git at a series commit (--rows-at), so main's copy is read from the series checkout `root` at `rel`.
    Never raises: this is information, not a check."""
    used = os.path.abspath(used or INTENDED_FILE)
    default = os.path.abspath(INTENDED_FILE)
    rel = _repo_path(default) or INTENDED_NAME
    label = rel if used == default else os.path.basename(used)
    where = os.path.dirname(used)
    if at:
        where, rel = str(at[0]), at[1]
        label = rel
    reason, known = None, set()
    if _git_out(where, "rev-parse", "--show-toplevel") is None:
        reason = "%s is in no git checkout" % label
    elif not main_commit:
        reason = "no main commit was given (--main-commit, or SERIES_MAIN in the environment)"
    elif _git_out(where, "rev-parse", "--verify", "--quiet", main_commit + "^{commit}") is None:
        reason = "main's commit %s is not in this checkout" % main_commit
    else:
        text = _git_out(where, "show", main_commit + ":" + rel)
        if text is None:
            reason = "main has no %s" % rel
        else:
            try:
                known = {_row_key(r) for r in json.loads(text)}
            except (ValueError, KeyError, TypeError):
                reason = "main's %s is not a list of rows" % rel
    new = [r for r in rows if _row_key(r) not in known]
    header = "%d rows of %s that main lacks" % (len(new), label)
    return new, header + (" (%s: every row counts)" % reason if reason else ""), label


def _notice_text(text: str) -> str:
    """The data of a GitHub workflow command: % and the line ends are escaped."""
    return text.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def declared_by_branch_lines(rows: list, used: str = None, at: tuple = None, main_commit: str = None) -> tuple:
    """(notices, plain): the `::notice` lines for the log and the same list as plain lines for the summary file."""
    new, header, _ = declared_by_branch(rows, used, at, main_commit)
    items = ["%s %s %s; source %s; why: %s" % (r["os"], r["library"] or "(unversioned)", r["symbol"], r["source"], r["why"]) for r in new]
    notices = ["::notice title=declared by this branch::" + _notice_text(header)] + ["::notice::" + _notice_text(i) for i in items]
    plain = ["declared by this branch: " + header] + ["  - " + i for i in items]
    return notices, plain


def stale_lines(report: dict) -> tuple:
    """(notices, plain): the stale rows of a comparison whose newer side is a release (reported, never red); both empty otherwise or with no stale row."""
    rows = report.get("intended_stale", []) if report.get("newer_is_release") else []
    if not rows:
        return [], []
    header = "%d declared imports that the published package already has: the newer side is a release, so they are reported, not red; delete the rows in the next candidate" % len(rows)
    items = ["%s %s %s; source %s" % (r["os"], r["library"] or "(unversioned)", r["symbol"], r["source"]) for r in rows]
    return (["::notice title=stale declared imports::" + _notice_text(header)] + ["::notice::" + _notice_text(i) for i in items],
            ["stale declared imports: " + header] + ["  - " + i for i in items])


def _load(path: str) -> dict:
    if path.endswith(".json"):
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    return list_archive(path)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("seal-check")
    p.add_argument("directory")
    p.add_argument("--github-output")
    p.add_argument("--output-name", default="series_commit", help="the name of the output that carries the series commit of the seal")
    p = sub.add_parser("list")
    p.add_argument("archive")
    p.add_argument("--out")
    p = sub.add_parser("explain")
    p.add_argument("--series", required=True)
    p.add_argument("--from", dest="old", required=True)
    p.add_argument("--to", required=True)
    p.add_argument("--out")
    p = sub.add_parser("compare")
    p.add_argument("published")
    p.add_argument("candidate")
    p.add_argument("--explained")
    p.add_argument("--report")
    p.add_argument("--summary")
    p.add_argument("--published-archive", help="the archive the published list was made from (default: the first argument when it is an archive)")
    p.add_argument("--candidate-archive", help="the archive the candidate list was made from (default: the second argument when it is an archive)")
    p.add_argument("--expect-identical", action="store_true", help="the A/A: red when anything changed, of any class")
    p.add_argument("--newer-is-release", action="store_true", help="the newer side is a sealed release: a stale declared import is reported, not red")
    p.add_argument("--rows-at", help="the series commit of the newer side: the declared imports and the lines they cite are read with git at that commit "
                   "from the series checkout this script lies in (excludes --intended)")
    p.add_argument("--intended", help="the declared host imports (default: %s next to this script); the list of the rows that main lacks "
                   "compares against main's copy of the DEFAULT file's path, whichever file this names" % os.path.basename(INTENDED_FILE))
    p.add_argument("--main-commit", help="the commit of main (a full lower-case 40-hex sha, the one the run pinned) whose copy of the declared imports the list of the rows "
                   "that main lacks is made against; the default is the environment variable SERIES_MAIN (empty or absent: none), checked the same way; "
                   "with neither, every row counts and the header says why")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "seal-check":
            result = seal_check(a.directory)
            for problem in result["problems"]:
                print("ab_package: " + problem, file=sys.stderr)
            print("%s: series %s, source %s, %d assets, %d problems" % (result["tag"], result["series_commit"], result["source_commit"], len(result["assets"]), len(result["problems"])))
            if a.github_output and not result["problems"]:
                with open(a.github_output, "a", encoding="utf-8", newline="\n") as f:
                    f.write("%s=%s\n" % (a.output_name, result["series_commit"]))
            return 1 if result["problems"] else 0
        if a.cmd == "list":
            result = list_archive(a.archive)
            text = json.dumps(result, indent=0)
            print("%s: %d entries" % (result["archive"], result["count"]))
        elif a.cmd == "explain":
            result = explain(a.series, a.old, a.to)
            text = json.dumps(result, indent=1)
            print("%d files of the series changed, %d tree paths named" % (result["changed_files_of_the_series"], len(result["sources"])))
        else:
            explained = {"sources": []}
            if a.explained:
                with open(a.explained, encoding="utf-8") as f:
                    explained = json.load(f)
            sources = explained["sources"]
            source, at = None, None
            main_commit, from_env = a.main_commit, False
            if main_commit is None and os.environ.get("SERIES_MAIN"):
                main_commit, from_env = os.environ["SERIES_MAIN"], True
            if main_commit is not None and not re.fullmatch(r"[0-9a-f]{40}", main_commit):
                raise ValueError("%s must be a full lower-case 40-hex sha, got %r" % ("SERIES_MAIN" if from_env else "--main-commit", main_commit))
            if a.rows_at:
                if a.intended:
                    raise ValueError("--rows-at and --intended exclude each other")
                root, in_series = source_root()
                if not in_series:
                    raise ValueError("--rows-at needs this script in the series layout (<root>/platform/ci/src/scripts/ci)")
                rows = load_rows_at(root, a.rows_at)
                source, at = (root, True, a.rows_at), (root, SERIES_INTENDED)
            else:
                rows = load_intended(a.intended)
            result = compare(_load(a.published), _load(a.candidate), sources,
                             a.published_archive or (None if a.published.endswith(".json") else a.published),
                             a.candidate_archive or (None if a.candidate.endswith(".json") else a.candidate), a.expect_identical,
                             intended=rows, source=source, newer_is_release=a.newer_is_release, prefs=explained.get("prefs"),
                             removed_fonts=explained.get("removed_fonts", ()), staged=explained.get("staged", ()),
                             removed_sources=explained.get("removed_sources", ()), manifests=explained.get("manifests"))
            text = json.dumps(result, indent=1)
            print(summary(result))
            notices, plain = declared_by_branch_lines(rows, a.intended, at, main_commit)
            stale_notices, stale_plain = stale_lines(result)
            print("\n".join(notices + stale_notices))
            if a.summary:
                with open(a.summary, "w", encoding="utf-8", newline="\n") as f:
                    f.write(summary(result, 200) + "\n\n## declared by this branch\n\n" + "\n".join(plain) + "\n"
                            + ("\n" + "\n".join(stale_plain) + "\n" if stale_plain else ""))
    except (Unreadable, OSError, ValueError, KeyError, tarfile.TarError, zipfile.BadZipFile) as exc:
        print("ab_package: %s: %s" % (type(exc).__name__, exc), file=sys.stderr)
        return 2
    target = getattr(a, "out", None) or getattr(a, "report", None)
    if target:
        with open(target, "w", encoding="utf-8", newline="\n") as f:
            f.write(text + "\n")
    return 1 if a.cmd == "compare" and result["verdict"] == "red" else 0


if __name__ == "__main__":
    sys.exit(main())
