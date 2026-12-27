# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

"""Text checks on our C/C++ sources for mistakes a compiler finds only on a
CI runner, an hour into the build. Each rule comes from a candidate build that
failed on it.

1. Every `mozilla::Name` names something declared in namespace mozilla.
   Code moved out of a Mozilla file loses that file's `using namespace
   mozilla`, and qualifying its names by hand put a global class in the wrong
   namespace: `mozilla::ExpandedPrincipal` (caps/ExpandedPrincipal.h declares
   it at global scope) failed on every platform. The headers that mention a
   name are read with their namespace blocks followed brace by brace; a name
   is reported when headers declare it (class, struct, union, enum,
   enumerator, namespace, using, typedef, function or variable) and none of
   those declarations sits directly in namespace mozilla. A name no header
   declares in a form this reads (an enumerator a macro generates, say) is
   not reported.

2. No identifier that a Windows header defines as a macro: windef.h makes
   `near` and `far` empty, rpcndr.h makes `small` a char, and so on. A local
   `bool near;` compiled on Linux and became `bool ;` on Windows.

3. In our headers, nrappkit's log levels (LOG_INFO, LOG_WARNING, ...) appear
   only inside namespace mozilla. nr_socket_prsock.cpp undefines them around
   Mozilla's includes and redefines them to names that resolve only there
   (mozilla::LOG_INFO on Windows), as its own r_log calls do; a header of
   ours used LOG_INFO at global scope and did not compile on Windows.

4. A flag of ours used in one of Mozilla's flag spaces says which, on the line
   above it: `// STEALTH-FLAG-SPACE(<Mozilla file>, <prefix>)`. Its bit must
   be one that no `<prefix>* = 1 << N` of that file takes. Mozilla appends its
   new flags on the next free bit and a merge does not see two different lines
   that take the same bit: our explicit-size window flag sat on bit 25 of
   nsIWebBrowserChrome, which Firefox 159 gives to CHROME_MEDIA_PIP.

5. A file of ours that splits a string (`.Split(`, `*CharSeparatedTokenizer`)
   includes nsCharSeparatedTokenizer.h itself. Up to 157 nsString.h brought the
   splitter in; from 159 nsTSubstring.h only forward-declares it, and three of
   our files failed with "implicit instantiation of undefined template
   nsTSubstringSplitter<char>" on every platform.

6. Every FFmpeg video context declares the depth of its pictures
   (mStealthTimes.StealthDepth): InitCodecContext (software) and
   InitHWCodecContext both call it, and a function that allocates a context
   calls InitHWCodecContext before it opens it. The hardware paths run on no
   CI runner, so no test there reads the line.

7. The math of the parent process follows zoom.stealth.libraries.enabled:
   Preferences::InitializeUserPrefs calls mozilla::StealthBindMath once the
   user's prefs are read. A gtest cannot see it: gtests run before that call.

8. No file of ours takes a font entry's mLock (UnitsPerEm, GetHarfBuzzShaper,
   HasFontTable, StealthDesignFontAccess) while it holds the FreeType face:
   Mozilla takes mLock first and the face after, and the two orders together
   stopped a worker measuring text while the main thread laid out (F298).

9. A StartupCache write keeps the priority of its thread: the default of
   aUseLowPriorityIO in startupcache/StartupCache.h is false and no call in
   startupcache/StartupCache.cpp asks for true. The write holds mTableLock from
   its first entry to its last and the main thread takes it in GetBuffer(), so a
   lowered write starves the main thread. No test can see the priority of the
   writer from outside, so the declaration is checked here.

These are text checks, not a compiler: they can miss, but what they report
is wrong.

Run: python build/stealth_check_sources.py [file...]   (exit 1 on any problem)
     python build/stealth_check_sources.py --self-test
"""

import os
import re
import subprocess
import sys

TREE = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
OURS = re.compile(r"(^|/)((Test)?Stealth[A-Za-z0-9]*|nr_stealth\w*)\.(h|c|cpp|mm)$")
# Lower-case or short names that Windows headers #define (windef.h, rpcndr.h,
# objbase.h, wingdi.h, winnt.h, minwindef.h).
WINDOWS_MACROS = {"near", "far", "NEAR", "FAR", "small", "hyper", "interface", "pascal", "cdecl",
                  "IN", "OUT", "OPTIONAL", "ERROR", "DELETE", "TRANSPARENT", "OPAQUE"}
NR_LOG_LEVELS = {"LOG_EMERG", "LOG_ALERT", "LOG_CRIT", "LOG_ERR", "LOG_WARNING", "LOG_NOTICE",
                 "LOG_INFO", "LOG_DEBUG"}
QUALIFIED = re.compile(r"(?<![\w:])mozilla::([A-Za-z_]\w*)\b(?!::)")
COMMENTS = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'""", re.S)
TOKEN = re.compile(r"::|[A-Za-z_]\w*|\S")
KEYWORDS = {"return", "case", "else", "new", "delete", "throw", "sizeof", "decltype", "operator"}
# What a file of ours uses -> the header that declares it, which it must include
# itself (rule 5).
OWN_INCLUDES = [(re.compile(r"\.Split\(|\b\w*CharSeparatedTokenizer\b"), "nsCharSeparatedTokenizer.h")]
FLAG_SPACE = re.compile(r"STEALTH-FLAG-SPACE\(\s*([^,\s]+)\s*,\s*(\w+)\s*\)[^\n]*\n[^\n]*?(\w+)\s*=\s*1u?\s*<<\s*(\d+)")


STARTUP_H, STARTUP_CPP = "startupcache/StartupCache.h", "startupcache/StartupCache.cpp"


def startup_cache_problems(header, source):
    """Rule 9 on the two files of the startup cache (raw text)."""
    bad = []
    if not re.search(r"\bMaybeWriteOffMainThread\(WriteType \w+,\s*bool aUseLowPriorityIO = false\);", strip(header)):
        bad.append(f"{STARTUP_H}: the default of aUseLowPriorityIO is not false")
    calls = [c.strip() for c in re.findall(r"(?<!::)\bMaybeWriteOffMainThread\(([^)]*)\)", strip(source))]
    if len(calls) < 2:
        bad.append(f"{STARTUP_CPP}: the calls of MaybeWriteOffMainThread are not found")
    bad += [f"{STARTUP_CPP}: MaybeWriteOffMainThread({c}) asks for the lowered priority" for c in calls
            if not re.fullmatch(r"WriteType::\w+(\s*,\s*false)?", c)]
    return bad


def git(*args):
    return subprocess.run(["git", "-C", TREE, *args], capture_output=True, check=True).stdout.decode()


def strip(text):
    text = COMMENTS.sub(lambda m: " " if m.group(0)[0] == "/" else '""', text)
    return re.sub(r"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", "", text, flags=re.M)  # preprocessor lines


def declarations(text, wanted):
    """{name: set of namespace paths} for the declarations of `wanted` names.
    A path is a tuple of namespace names; None means inside a class or a
    function body, which no `mozilla::Name` can reach."""
    found = {}
    stack = []  # one entry per open brace: ("ns", names) | ("enum", scoped) | ("other",)
    stmt = []

    def path():
        if any(e[0] == "other" for e in stack):
            return None
        return tuple(part for e in stack if e[0] == "ns" for part in e[1])

    def note(name, where):
        if name in wanted:
            found.setdefault(name, set()).add(where)

    def statement(toks, at):
        if not toks or at is None:
            return
        for i, t in enumerate(toks):
            if t in ("class", "struct", "union", "enum", "namespace"):
                j = i + 1
                while j < len(toks) and (toks[j] in ("class", "struct") or re.match(r"(MOZ|NS|JS|alignas)_?\w*$", toks[j]) or toks[j] in "[]()"):
                    j += 1
                if j < len(toks) and re.match(r"\w+$", toks[j]):
                    note(toks[j], at)
            if t == "using" and i + 2 < len(toks) and toks[i + 2] == "=":
                note(toks[i + 1], at)
            if t == "using" and toks[-1:] != ["="]:
                note(toks[-1], at)
        if toks[0] == "typedef":
            note(toks[-1], at)
        for i, t in enumerate(toks[1:], 1):
            nxt = toks[i + 1] if i + 1 < len(toks) else ";"
            prev = toks[i - 1]
            if t in wanted and nxt in ("(", "=", "[", "{", ";", ",") and prev not in KEYWORDS and prev != "::" \
                    and (re.match(r"\w+$", prev) or prev in ("*", "&", ">")):
                note(t, at)

    for tok in TOKEN.findall(text):
        if tok in ("{", "}", ";") or (tok == "," and stack and stack[-1][0] == "enum"):
            top = stack[-1] if stack else None
            if top and top[0] == "enum":
                if stmt and re.match(r"\w+$", stmt[0]):
                    p = path()
                    note(stmt[0], None if p is None or top[1] else p)
            else:
                statement(stmt, path())
            if tok == "{":
                s = " ".join(stmt)
                m = re.search(r"\bnamespace\s*(\w*(?:\s*::\s*\w+)*)\s*$", s)
                if m:  # `namespace a::b {` is one brace; an anonymous namespace adds nothing
                    stack.append(("ns", tuple(m.group(1).replace(" ", "").split("::")) if m.group(1) else ()))
                elif re.search(r'\bextern\s*""\s*$', s):
                    stack.append(("ns", ()))
                elif re.search(r"\benum\b", s) and not re.search(r"[()=]", s.split("enum", 1)[1]):
                    stack.append(("enum", bool(re.search(r"\benum\s+(class|struct)\b", s))))
                else:
                    stack.append(("other",))
            elif tok == "}":
                if stack:
                    stack.pop()
            stmt = []
        else:
            stmt.append(tok)
    return found


def scoped_tokens(text):
    """(identifier, enclosing namespaces) for every identifier of stripped text.
    Class and function bodies do not change the namespaces."""
    stack = []  # namespace names per open brace (None for other braces)
    stmt = []
    for tok in TOKEN.findall(text):
        if tok == "{":
            m = re.search(r"\bnamespace\s*(\w*(?:\s*::\s*\w+)*)\s*$", " ".join(stmt))
            stack.append(tuple(m.group(1).replace(" ", "").split("::")) if m and m.group(1) else (() if m else None))
            stmt = []
        elif tok == "}":
            if stack:
                stack.pop()
            stmt = []
        elif tok == ";":
            stmt = []
        else:
            stmt.append(tok)
            if re.match(r"[A-Za-z_]\w*$", tok):
                yield tok, tuple(part for e in stack if e for part in e)


def text_problems(rel, text):
    """Rules 2 and 3 on one file of ours (raw text)."""
    bad = []
    code = strip(text)
    # A member reached with `->` or `.` (nICEr's own `addr->interface`) is the field Mozilla's code uses
    # in the same translation units, not the macro: the macro rule reads the code without such members.
    members = re.sub(r"(->|\.)\s*(%s)\b" % "|".join(sorted(WINDOWS_MACROS)), r"\1member_", code)
    macro_toks = {tok for tok, _ in scoped_tokens(members)}
    for tok, ns in scoped_tokens(code):
        if tok in WINDOWS_MACROS and tok in macro_toks:
            bad.append(f"{rel}: `{tok}` is a macro in Windows headers")
        if tok in NR_LOG_LEVELS and rel.endswith(".h") and ns[:1] != ("mozilla",):
            bad.append(f"{rel}: {tok} outside namespace mozilla")
    return sorted(set(bad))


def include_problems(rel, text):
    """Rule 5 on one file of ours (raw text)."""
    code = strip(text)
    return [f"{rel}: uses what {header} declares but does not include it"
            for use, header in OWN_INCLUDES
            if use.search(code) and not re.search(
                r'^[ \t]*#[ \t]*include[ \t]+["<](?:[\w/]*/)?%s[">]' % re.escape(header), text, re.M)]


FACE = re.compile(r"[{}]|\bUnlockFTFace\s*\(\s*\)\s*;\s*return\b[^;]*|\bUnlockFTFace\b|\b(?:LockFTFace|gfxFT2LockedFace)\b"
                  r"|\b(?:UnitsPerEm|GetHarfBuzzShaper|HasFontTable)(?=\s*\()|\bStealthDesignFontAccess::\w+")


def face_lock_problems(rel, text):
    """Rule 8 on one file of ours (raw text): nothing that takes a font entry's mLock while the
    FreeType face is held, because Mozilla takes mLock first and the face after (F298)."""
    bad, depth, held = [], 0, None
    for tok in FACE.findall(strip(text)):
        if tok == "{":
            depth += 1
        elif tok == "}":
            depth -= 1
            if held is not None and depth < held:
                held = None
        elif tok == "UnlockFTFace":
            held = None
        elif tok.startswith("UnlockFTFace"):
            continue  # an early exit: the face stays held in what follows it
        elif tok in ("LockFTFace", "gfxFT2LockedFace"):
            held = depth if held is None else min(held, depth)
        elif held is not None:
            bad.append(f"{rel}: {tok} while the FreeType face is held")
    return sorted(set(bad))


def flag_problems(rel, text, read):
    """Rule 4 on one file of ours (raw text); read(path) gives a Mozilla file."""
    bad = []
    for path, prefix, name, bit in FLAG_SPACE.findall(text):
        try:
            space = strip(read(path))
        except OSError:
            bad.append(f"{rel}: {name}: {path} not found")
            continue
        taken = {}
        for n, b in re.findall(r"\b(%s\w*)\s*=\s*1u?\s*<<\s*(\d+)" % re.escape(prefix), space):
            taken.setdefault(int(b), []).append(n)
        if not taken:  # a space this cannot read would pass vacuously
            bad.append(f"{rel}: {name}: no {prefix}* flag read in {path}")
        elif int(bit) in taken:
            bad.append(f"{rel}: {name} takes bit {bit}, as {', '.join(taken[int(bit)])} in {path}")
    return bad


VIDEO_DECODER = "dom/media/platforms/ffmpeg/FFmpegVideoDecoder.cpp"
PREFERENCES = "modules/libpref/Preferences.cpp"


def bodies(text, prefix):
    """{name: body} of the functions `<prefix><name>(` defined at column 0 (raw text)."""
    return dict(re.findall(r"^(?:\S[^\n]*?)?%s(\w+)\((.*?)^\}" % re.escape(prefix), strip(text), re.M | re.S))


def depth_problems(text):
    """Rule 6 on FFmpegVideoDecoder.cpp (raw text)."""
    found = bodies(text, "FFmpegVideoDecoder<LIBAV_VER>::")
    bad = [f"{VIDEO_DECODER}: {name} does not call mStealthTimes.StealthDepth"
           for name in ("InitCodecContext", "InitHWCodecContext")
           if "mStealthTimes.StealthDepth(" not in found.get(name, "")]
    allocating = {n: b for n, b in found.items() if "avcodec_alloc_context3" in b}
    if not allocating:  # nothing read would pass vacuously
        bad.append(f"{VIDEO_DECODER}: no function read that allocates a context")
    for name, body in sorted(allocating.items()):
        if not 0 <= body.find("InitHWCodecContext(") < body.find("avcodec_open2"):
            bad.append(f"{VIDEO_DECODER}: {name} opens a context without InitHWCodecContext")
    return bad


def math_problems(text):
    """Rule 7 on Preferences.cpp (raw text)."""
    body = bodies(text, "Preferences::").get("InitializeUserPrefs", "")
    if "mozilla::StealthBindMath()" in body:
        return []
    return [f"{PREFERENCES}: InitializeUserPrefs does not call mozilla::StealthBindMath"]


def problems(names, headers):
    """names: {name: file of ours}; headers: {path: text}."""
    decl = {}
    for text in headers.values():
        for n, paths in declarations(strip(text), set(names)).items():
            # a member or a scoped enumerator says nothing about namespace scope
            if paths - {None}:
                decl.setdefault(n, set()).update(paths - {None})
    return [f"{rel}: mozilla::{n} is declared only outside namespace mozilla"
            for n, rel in sorted(names.items())
            if n in decl and ("mozilla",) not in decl[n]]


def qualified_names(files):
    names = {}
    for rel in files:
        text = strip(open(os.path.join(TREE, rel), encoding="utf-8", errors="replace").read())
        for n in QUALIFIED.findall(text):
            names.setdefault(n, rel)
    return names


def main(argv):
    files = argv or [p for p in git("ls-files", "-z", "--", "*.h", "*.c", "*.cpp", "*.mm").split("\0") if OURS.search(p)]
    if not argv and len(files) < 50:
        print(f"only {len(files)} Stealth* sources found: the scan is not reading the tree")
        return 1
    names = qualified_names(files)
    pattern = r"\b(" + "|".join(sorted(names)) + r")\b"
    hits = [p for p in git("grep", "-lzE", pattern, "--", "*.h").split("\0") if p] if names else []
    headers = {h: open(os.path.join(TREE, h), encoding="utf-8", errors="replace").read() for h in hits}
    bad = problems(names, headers)
    def read(p):
        return open(os.path.join(TREE, p), encoding="utf-8", errors="replace").read()

    for rel in files:
        bad += text_problems(rel, read(rel))
        bad += include_problems(rel, read(rel))
        bad += face_lock_problems(rel, read(rel))
    marked = argv or [p for p in git("grep", "-lz", "STEALTH-FLAG-SPACE(", "--", "*.h", "*.cpp").split(chr(0)) if p]
    for rel in marked:
        bad += flag_problems(rel, read(rel), read)
    for path, rule in ((VIDEO_DECODER, depth_problems), (PREFERENCES, math_problems)):
        if not argv or path in argv:
            bad += rule(read(path))
    if not argv:
        bad += startup_cache_problems(read(STARTUP_H), read(STARTUP_CPP))
    for line in bad:
        print(line)
    print(f"{len(files)} Stealth* sources, {len(names)} mozilla:: names, {len(headers)} headers read: {len(bad)} problems")
    return 1 if bad else 0


def self_test():
    h = {"caps/E.h": "class E : public I {};\n",
         "caps/B.h": "class E;\nnamespace mozilla {\nclass B { template <class T> bool Is(); };\n"
                     "namespace CanvasUtils { void F(); }\nenum Msg { eA, eB = 2 };\nenum class S { eC };\n}\n",
         "x/N.h": "namespace mozilla::dom { class D; }\nnamespace mozilla { namespace detail { class Q; } }\n"}
    assert problems({"E": "a"}, h) == ["a: mozilla::E is declared only outside namespace mozilla"], problems({"E": "a"}, h)
    assert problems({"B": "a", "CanvasUtils": "a", "eA": "a", "eB": "a", "Gen": "a"}, h) == []
    assert problems({"eC": "a"}, h) == [], "only a scoped enumerator: undecided, not reported"
    assert problems({"D": "a"}, h) and problems({"Q": "a"}, h), "nested namespaces are not mozilla"
    h["x/G.h"] = "namespace mozilla::dom { class D2; }\nclass G;\n"
    assert problems({"G": "a"}, h), "`namespace a::b {` closes both levels at its brace"
    assert text_problems("a.cpp", "bool f() { bool near; near = 1; return near; }")
    assert text_problems("a.cpp", "// near\nbool f() { const char* s = \"near\"; bool nearSegment; }") == []
    hdr = 'inline void F() { r_log(LOG_GENERIC, LOG_INFO, "x"); }\n'
    assert text_problems("a.h", hdr) == ["a.h: LOG_INFO outside namespace mozilla"]
    assert text_problems("a.h", "namespace mozilla {\n" + hdr + "}\n") == []
    assert text_problems("a.cpp", hdr) == [], "a .cpp of ours sets its own context"
    space = {"m.h": "enum {\n  SFE_A = 1 << 0,\n  /* SFE_C = 1 << 31 */\n  SFE_B = 1 << 9,\n};\n"}
    ours = "// STEALTH-FLAG-SPACE(m.h, SFE_)\nconstexpr uint32_t kOurs = 1u << %d;\n"
    assert flag_problems("s.h", ours % 31, space.__getitem__) == [], "a commented flag takes no bit"
    assert flag_problems("s.h", ours % 9, space.__getitem__) == ["s.h: kOurs takes bit 9, as SFE_B in m.h"]
    space["m.h"] = space["m.h"].replace("/* SFE_C = 1 << 31 */", "SFE_C = 1 << 31,")
    assert flag_problems("s.h", ours % 31, space.__getitem__), "Mozilla takes our bit at a port"
    assert flag_problems("s.h", ours % 31, {"m.h": "enum {};"}.__getitem__), "nothing read is a problem"
    split = "void F(const nsCString& s) {\n  for (const auto& t : s.Split(',')) {}\n}\n"
    assert include_problems("a.cpp", '#include "nsString.h"\n' + split) == [
        "a.cpp: uses what nsCharSeparatedTokenizer.h declares but does not include it"], "the 159 failure"
    assert include_problems("a.cpp", '#include "nsCharSeparatedTokenizer.h"\n' + split) == []
    assert include_problems("a.cpp", "// s.Split(',') would need it\nint x;\n") == [], "a comment uses nothing"
    assert include_problems("a.cpp", "nsCCharSeparatedTokenizer t(s, ',');\n")
    held = "void F(Font& f) {\n  FT_Face face = f.LockFTFace();\n%s  f.UnlockFTFace();\n  f.UnitsPerEm();\n}\n"
    assert face_lock_problems("a.h", held % "  Read(face);\n") == [], "taken after the unlock"
    assert face_lock_problems("a.h", held % "  f.UnitsPerEm();\n") == ["a.h: UnitsPerEm while the FreeType face is held"]
    assert face_lock_problems("a.h", held % "  if (!face) { f.UnlockFTFace(); return; }\n  f.HasFontTable(1);\n")
    inside = "void F(Font& f) {\n  if (FT_Face face = f.LockFTFace()) {\n    f.UnlockFTFace();\n  }\n  f.GetHarfBuzzShaper();\n}\n"
    assert face_lock_problems("a.h", inside) == []
    scoped = "void F(Font& f) {\n  {\n    gfxFT2LockedFace face(&f);\n%s  }\n  f.GetHarfBuzzShaper();\n}\n"
    assert face_lock_problems("a.h", scoped % "") == []
    assert face_lock_problems("a.h", scoped % "    StealthDesignFontAccess::Advance(s, 1, a);\n")
    pre = "void FFmpegVideoDecoder<LIBAV_VER>::"
    depth = "  mStealthTimes.StealthDepth(&c->has_b_frames);\n"
    sw = pre + "InitCodecContext() {\n" + depth + "}\n"
    hw = pre + "InitHWCodecContext(ContextType aType) {\n  if (x) {\n  }\n" + depth + "}\n"
    path = ("MediaResult FFmpegVideoDecoder<LIBAV_VER>::InitVAAPIDecoder() {\n  c = avcodec_alloc_context3(codec);\n"
            "  InitHWCodecContext(ContextType::VAAPI);\n  avcodec_open2(c);\n}\n")
    assert depth_problems(sw + hw + path) == [], depth_problems(sw + hw + path)
    assert len(depth_problems(sw.replace(depth, "") + hw + path)) == 1, "software context without depth"
    assert len(depth_problems(sw + hw.replace(depth, "  // StealthDepth\n") + path)) == 1, "hardware without depth"
    assert depth_problems(sw + hw + path.replace("  InitHWCodecContext(ContextType::VAAPI);\n", ""))
    assert depth_problems(sw + hw), "no allocation read"
    init = "/* static */\nvoid Preferences::InitializeUserPrefs() {\n  Read();\n%s}\n"
    assert math_problems(init % "  mozilla::StealthBindMath();\n") == []
    assert math_problems(init % "  // mozilla::StealthBindMath();\n")
    decl = "  void MaybeWriteOffMainThread(WriteType aWriteType,\n                               bool aUseLowPriorityIO = false);  // STEALTH-HOOK(x)\n"
    calls = ("  MaybeWriteOffMainThread(WriteType::Scheduled);\n  MaybeWriteOffMainThread(WriteType::Shutdown,\n"
             "                          /* aUseLowPriorityIO */ false);\nvoid StartupCache::MaybeWriteOffMainThread(WriteType a,\n bool b) {}\n")
    assert startup_cache_problems(decl, calls) == [], startup_cache_problems(decl, calls)
    stock = decl.replace("= false", "= true")
    assert startup_cache_problems(stock, calls), "the line of the hook taken out: the tag's default"
    assert startup_cache_problems("// " + decl.replace("\n", " "), calls), "the declaration commented out"
    assert startup_cache_problems(decl, calls.replace("Scheduled)", "Scheduled, true)")), "a call asks for true"
    assert startup_cache_problems(decl, ""), "nothing read is a problem"
    print("self-test ok")


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        self_test(); sys.exit(0)
    sys.exit(main(sys.argv[1:]))
