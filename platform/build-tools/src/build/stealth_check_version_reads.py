#!/usr/bin/env python3
"""Every read of the version of Windows in the tree says which version it wants.

The process declares a version of Windows to the page (the PEB), which a host
may be older than. A call that picks what to do from a version check is one of
two kinds:

  declared  it follows the declaration: a page reads what depends on it, or
            answering as a newer Windows does no harm on an older host;
  host      the question is "can this machine do this": it has to ask the
            kernel (toolkit/xre/StealthWindowsVersion.h), or a call that is
            not there is made and the process ends.

Outside the tests every entry gives its reason: the reading of a page that
depends on the call, or why a host older than the declaration is not harmed.

stealth_version_reads.json lists every file that reads the version, how many
times it makes each call, and the kind. A call a port brings in, or one that
moves, is not on the list and the check is red until somebody has decided its
kind. --write refreshes the list from the tree and keeps the decisions already
made; a new call is written as "declared", a new call to one of our host
questions as "host", both with an empty reason, which the check refuses
outside the tests.

Run: python build/stealth_check_version_reads.py           (exit 1 on any problem)
     python build/stealth_check_version_reads.py --write
     python build/stealth_check_version_reads.py --self-test
"""

import json
import os
import re
import subprocess
import sys

TREE = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
LIST = os.path.join(TREE, "build", "stealth_version_reads.json")
SOURCES = ("*.h", "*.c", "*.cc", "*.cpp", "*.mm", "*.rs")
# The two files that define the questions, and nothing else, are not callers.
DEFINITIONS = {"mfbt/WindowsVersion.h", "toolkit/xre/StealthWindowsVersion.h"}

CALL = re.compile(
    r"(?<![\w])("
    r"(?:Stealth)?IsWin(?:dows)?\w*(?:OrLater|OrGreater)"
    r"|StealthHostBuildAtLeast|StealthHostKernelBuild(?:For)?"
    r"|StealthWithFontFace5"
    r"|IsWindowsBuildOrLater|IsWindowsVersionOrGreater"
    r"|(?:base::win::|rtc_win::|win::)GetVersion"
    r"|GetVersion(?=\(\)\s*(?:<|>|==|!=)=?\s*(?:[\w:]*Version::))"
    r"|OSInfo::GetInstance\(\)->(?:version|version_number|Kernel32Version)"
    r"|RtlGetVersion|RtlGetNtVersionNumbers|GetVersionEx[AW]?|VerifyVersionInfo[AW]?"
    r")(?=\s*\(|\s*$)"
)
# The two lines that give every reader of mfbt/WindowsVersion.h the questions about
# the host: a file that asks one includes no header of ours.
HEADER_HOOKS = {
    "mfbt/WindowsVersion.h": re.compile(r'^#include "mozilla/StealthWindowsVersion\.h"', re.M),
    "mfbt/moz.build": re.compile(
        r'^ *EXPORTS\.mozilla \+= \["\.\./toolkit/xre/StealthWindowsVersion\.h"\]', re.M),
}
# Calls that are host questions by their name.
OUR_HOST = re.compile(r"^Stealth")


def is_test(path):
    return "unittest" in path or "/test" in "/" + path


def calls_in(text):
    found = {}
    for line in text.splitlines():
        code = line.strip()
        if code.startswith(("//", "*", "/*")):
            continue
        for match in CALL.finditer(code.split("//")[0]):
            name = match.group(1)
            found[name] = found.get(name, 0) + 1
    return found


def read_tree():
    grep = subprocess.run(
        ["git", "grep", "-lzE",
         "IsWin|OrLater|OrGreater|GetVersion|VersionInfo|RtlGetNtVersion|OSInfo|StealthHost|StealthWithFontFace5",
         "--", *SOURCES],
        cwd=TREE, check=True, capture_output=True, text=True, encoding="utf-8", errors="replace",
    ).stdout
    tree = {}
    for rel in sorted(p for p in grep.split("\0") if p and p not in DEFINITIONS):
        with open(os.path.join(TREE, rel), encoding="utf-8", errors="replace") as source:
            found = calls_in(source.read())
        if found:
            tree[rel] = found
    return tree


def problems(tree, listed):
    bad = []
    for rel in sorted(set(tree) | set(listed)):
        have, want = tree.get(rel, {}), listed.get(rel, {})
        for name in sorted(set(have) | set(want)):
            entry = want.get(name)
            if entry is None:
                bad.append(f"{rel}: {name} is not classified (declared or host)")
                continue
            if have.get(name, 0) != entry.get("count"):
                bad.append(f"{rel}: {name} is called {have.get(name, 0)} times, the list says "
                           f"{entry.get('count')}: classify the change")
            if entry.get("reads") not in ("declared", "host"):
                bad.append(f"{rel}: {name} reads neither declared nor host")
            elif not is_test(rel) and not entry.get("why", "").strip():
                bad.append(f"{rel}: {name} gives no reason")
            elif OUR_HOST.match(name) and entry["reads"] != "host":
                bad.append(f"{rel}: {name} asks the host but is listed as declared")
    return bad


def header_problems(texts):
    """{path: text} of HEADER_HOOKS: each one holds its line."""
    return [f"{rel}: does not give its readers StealthWindowsVersion.h"
            for rel, text in sorted(texts.items()) if not HEADER_HOOKS[rel].search(text)]


def read_header_hooks():
    texts = {}
    for rel in HEADER_HOOKS:
        with open(os.path.join(TREE, rel), encoding="utf-8", errors="replace") as source:
            texts[rel] = source.read()
    return texts


def refreshed(tree, listed):
    out = {}
    for rel, found in tree.items():
        out[rel] = {}
        for name, count in sorted(found.items()):
            old = listed.get(rel, {}).get(name)
            entry = dict(old) if old else {"reads": "host" if OUR_HOST.match(name) else "declared"}
            if not is_test(rel):
                entry.setdefault("why", "")
            entry["count"] = count
            out[rel][name] = entry
    return out


def load():
    if not os.path.exists(LIST):
        return {}
    with open(LIST, encoding="utf-8") as listed:
        return json.load(listed)


def main(argv):
    tree = read_tree()
    if len(tree) < 30:
        print(f"only {len(tree)} files read the version of Windows: the scan is not reading the tree")
        return 1
    if argv == ["--write"]:
        new = refreshed(tree, load())
        with open(LIST, "w", encoding="utf-8", newline="\n") as out:
            json.dump(new, out, indent=1, sort_keys=True)
            out.write("\n")
    bad = problems(tree, load()) + header_problems(read_header_hooks())
    for line in bad:
        print(line)
    hosts = sum(e["reads"] == "host" for f in load().values() for e in f.values())
    print(f"{len(tree)} files read the version of Windows, {hosts} call sites groups ask the host: {len(bad)} problems")
    return 1 if bad else 0


def self_test():
    text = ("// IsWin10OrLater() in a comment\n"
            "if (mozilla::IsWin11OrLater() || IsWindowsBuildOrLater(19041)) {}  // IsWin8OrLater()\n"
            "if (base::win::GetVersion() >= base::win::Version::WIN8) {}\n"
            "return GetVersion() >= Version::WIN11;\n"
            "if (StealthIsWin11OrLater()) {}\n")
    found = calls_in(text)
    assert found == {"IsWin11OrLater": 1, "IsWindowsBuildOrLater": 1, "base::win::GetVersion": 1,
                     "GetVersion": 1, "StealthIsWin11OrLater": 1}, found
    tree = {"a.cpp": {"IsWin11OrLater": 1}}
    listed = refreshed(tree, {})
    assert problems(tree, listed), "a declared read without its reason"
    listed["a.cpp"]["IsWin11OrLater"]["why"] = "tablet mode, which a page reads"
    assert problems(tree, listed) == []
    in_tests = {"widget/tests/a.cpp": {"IsWin11OrLater": 1}}
    assert problems(in_tests, refreshed(in_tests, {})) == []
    assert listed["a.cpp"]["IsWin11OrLater"]["reads"] == "declared"
    assert problems({"a.cpp": {"IsWin11OrLater": 2}}, listed), "a second call is a new decision"
    assert problems({**tree, "b.cpp": {"IsWin11OrLater": 1}}, listed), "a call a port brings in"
    assert problems({}, listed), "a call that went away"
    ours = {"a.cpp": {"StealthIsWin11OrLater": 1}}
    new = refreshed(ours, {})
    assert problems(ours, new), "a host question without its reason"
    new["a.cpp"]["StealthIsWin11OrLater"]["why"] = "loads a library of Windows 11"
    assert problems(ours, new) == []
    assert refreshed(ours, new) == new, "--write keeps the decisions"
    new["a.cpp"]["StealthIsWin11OrLater"]["reads"] = "declared"
    assert problems(ours, new), "our host question listed as declared"

    def every_read_of_the_version_is_listed_with_its_kind():
        # A hook taken out of a file of Mozilla's, or inverted back to the
        # question about the declaration, is red: its read is not the listed one.
        hooked = {"a.cpp": {"StealthIsWin11OrLater": 1}}
        kept = refreshed(hooked, {})
        kept["a.cpp"]["StealthIsWin11OrLater"]["why"] = "a call of Windows 11"
        assert problems(hooked, kept) == []
        assert problems({"a.cpp": {"IsWin11OrLater": 1}}, kept), "the hook removed"

    every_read_of_the_version_is_listed_with_its_kind()
    hooked = '#include "mozilla/StealthWindowsVersion.h"  // STEALTH-HOOK(x)\nint a;\n'
    assert header_problems({"mfbt/WindowsVersion.h": hooked}) == []
    assert header_problems({"mfbt/WindowsVersion.h": "int a;\n"}), "the include hook removed"
    assert header_problems({"mfbt/WindowsVersion.h": "// " + hooked}), "the include commented out"
    export = '    EXPORTS.mozilla += ["../toolkit/xre/StealthWindowsVersion.h"]  # STEALTH-HOOK(x)\n'
    assert header_problems({"mfbt/moz.build": export}) == []
    assert header_problems({"mfbt/moz.build": ""}), "the export removed"
    print("self-test ok")


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        self_test()
        sys.exit(0)
    sys.exit(main(sys.argv[1:]))
