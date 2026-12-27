"""An element of a Mozilla array that points into itself is relocated by its move constructor, never by memmove.

nsTArray (and AutoTArray, CopyableTArray, CopyableAutoTArray, FallibleTArray, nsTArray_Impl) moves its elements with memmove when the array grows
or an element is removed, unless the element type declares MOZ_DECLARE_RELOCATE_USING_MOVE_CONSTRUCTOR(<type>) at global scope
(xpcom/ds/nsTArray.h, nsTArray_RelocationStrategy). Mozilla declares it for std::function (nsTArray.h:732) and for a few more types; a struct that
merely contains one does not inherit it. The MSVC std::function and the libstdc++ std::string keep a pointer to a place inside themselves (a small
buffer), so a memmove of the element leaves that pointer on the old place: nsTArray<StealthConnectHeld> crashed with 0xC0000005 on Windows when its
array grew, because the struct held a std::function and nothing declared how to relocate it.

This test reads the C++ of the series and is red on a type that both
  * holds, as a non-static data member, a std::function, a std::string / wstring / u16string / u32string / basic_string, one of them inside a
    Maybe<...> or std::optional<...> (which keep it in line), or a member of a type of ours that is marked in the same way (to a fixed point, by
    simple name), and
  * is the element of one of the arrays above (nsTArray<T>, AutoTArray<T, N>, CopyableTArray<T>, CopyableAutoTArray<T, N>, FallibleTArray<T>,
    nsTArray_Impl<T, ...>, T by its simple or qualified name) anywhere in the files read,
and whose defining file has no MOZ_DECLARE_RELOCATE_USING_MOVE_CONSTRUCTOR(<qualified name>) outside every namespace and type. Each red line says the
type, the member and its type, the first use as an element, the line to add and the rule.

What does not count as a member: a pointer or a reference, a RefPtr / UniquePtr / nsCOMPtr (they hold a heap pointer that memmove carries along), a
static member, using / typedef / friend, a method (also one with a std::function parameter), a parameter, and a type defined inside a function body.

Scope: every *.h, *.hpp, *.cpp and *.cc under <folder>/src/ of the series, with comments, string literals and preprocessor lines removed first. A
hooks.patch is not read: a hook is one line and defines no struct. A hook can add a member to a class of Mozilla, and that is not seen here: whether
that class is an element of an array is decided in Mozilla's tree, which the series does not hold. The shape of the scan is a stack of braces
(namespaces, anonymous namespaces that do not enter the name, nested types Outer::Inner), not a C++ parser: a type that a macro defines, or a member
that a macro declares, is not seen.
The cases on text in memory below show what the scan sees and what it leaves.

    python -m pytest -q tools/tests/test_an_array_element_that_points_into_itself_is_relocated_by_its_move_constructor.py
"""
import bisect
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import engine  # noqa: E402

SOURCES = ("*.h", "*.hpp", "*.cpp", "*.cc")
MACRO = "MOZ_DECLARE_RELOCATE_USING_MOVE_CONSTRUCTOR"
RULE = ("xpcom/ds/nsTArray.h, nsTArray_RelocationStrategy: an element is moved with memmove unless the type declares it; Mozilla declares "
        "std::function at nsTArray.h:732; a struct that contains one does not inherit that")

# comments, raw strings, string literals and character literals (a digit separator is not one), blanked with the newlines kept
_NOISE = re.compile(
    r"//[^\n]*"
    r"|/\*.*?\*/"
    r"|(?:u8|u|U|L)?R\"(?P<d>[^()\\\s]{0,16})\(.*?\)(?P=d)\""
    r"|\"(?:\\.|[^\"\\\n])*\""
    r"|(?<![0-9A-Fa-f])'(?:\\.[^'\n]*|[^'\\\n])'",
    re.S)
_PREPROCESSOR = re.compile(r"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", re.M)
_ELEMENT = re.compile(
    r"\b(?P<tmpl>nsTArray_Impl|nsTArray|AutoTArray|CopyableTArray|CopyableAutoTArray|FallibleTArray)\s*<\s*"
    r"(?P<t>(?:::)?[A-Za-z_]\w*(?:\s*::\s*[A-Za-z_]\w*)*)\s*(?P<sep>[,>])")
_STD_HOLDER = re.compile(r"^std::(?:function<.*>|string|wstring|u16string|u32string|basic_string<.*>)$")
_MAYBE = re.compile(r"^(?:mozilla::)?Maybe<(.*)>$|^std::optional<(.*)>$")
_CAPS = r"[A-Z][A-Z0-9_]+\b"
_CAPS_CALL = re.compile(_CAPS + r"\s*\((?:[^()]|\([^()]*\))*\)")
_LEADING_MACROS = re.compile(r"^(?:" + _CAPS + r"\s*(?:\((?:[^()]|\([^()]*\))*\))?\s*)+")
_ACCESS = re.compile(r"^(?:(?:public|private|protected)\s*:\s*)+")


def _blank(m):
    return re.sub(r"[^\n]", " ", m.group(0))


def strip_code(text):
    """The text with comments, string and character literals and preprocessor lines blanked, the lines and offsets unchanged."""
    return _PREPROCESSOR.sub(_blank, _NOISE.sub(_blank, text))


def _line(code, offset):
    return code.count("\n", 0, offset) + 1


def _top_level(h):
    """(index of the first `(`, index of the first `=`) outside every <>, () and []; None where there is none."""
    depth = 0
    paren = eq = None
    for i, c in enumerate(h):
        if c in "<([":
            depth += 1
        elif c in ")]" or (c == ">" and (i == 0 or h[i - 1] != "-")):
            depth = max(depth - 1, 0)
        elif depth == 0 and c == "=" and eq is None and h[i - 1:i] not in ("=", "!", "<", ">") and h[i + 1:i + 2] != "=":
            eq = i
        if c == "(" and depth == 1 and paren is None:
            paren = i
    return paren, eq


def _drop_angles(s):
    """s without its balanced <...> groups."""
    out, depth = [], 0
    for i, c in enumerate(s):
        if c == "<":
            depth += 1
        elif c == ">" and depth and (i == 0 or s[i - 1] != "-"):
            depth -= 1
        elif not depth:
            out.append(c)
    return "".join(out)


def _drop_template_prefix(h):
    while re.match(r"template\s*<", h):
        depth, j = 0, h.index("<")
        while j < len(h):
            if h[j] == "<":
                depth += 1
            elif h[j] == ">" and h[j - 1] != "-":
                depth -= 1
                if depth == 0:
                    break
            j += 1
        h = h[j + 1:].lstrip()
    return h


def _header_core(header):
    h = _ACCESS.sub("", header.strip())
    h = _LEADING_MACROS.sub("", h).strip()
    return _drop_template_prefix(h)


def _is_body(header):
    """A `{` that follows a method, a constructor or an initializer list opens a body; one that follows a member does not (`mFn{}`, `= [] {...}`)."""
    h = header.strip()
    if not h or h[0] in ",:":
        return True
    h = re.sub(r"\boperator\s*(?:\(\s*\)|[^\s(]+)", "operator", h)
    paren, eq = _top_level(h)
    return paren is not None and (eq is None or eq > paren)


def _classify(header, stack, code, offset):
    """The scope that a `{` opens: ns, type (with its record or None for an anonymous one), enum or other."""
    h = _header_core(header)
    m = re.match(r"(?:inline\s+)?namespace\b(.*)$", h, re.S)
    if m:
        names = [n for n in re.findall(r"[A-Za-z_]\w*", re.sub(r"\[\[.*?\]\]", "", m.group(1))) if n != "inline"]
        return {"kind": "ns", "names": names}
    if re.match(r"(?:typedef\s+)?enum\b", h):
        return {"kind": "enum"}
    m = re.match(r"(?:typedef\s+)?(?:struct|class|union)\b(.*)$", h, re.S)
    top = stack[-1] if stack else None
    if m:
        head = re.split(r"(?<!:):(?!:)", m.group(1), maxsplit=1)[0]
        head = re.sub(r"\[\[.*?\]\]|alignas\s*\([^)]*\)", " ", head)
        head = _CAPS_CALL.sub(" ", head)
        head = _drop_angles(re.sub(r"\bfinal\b", " ", head))
        if not re.search(r"[()=*&,]", head):
            names = re.findall(r"[A-Za-z_]\w*(?:\s*::\s*[A-Za-z_]\w*)*", head)
            if not names:
                return {"kind": "type", "rec": None, "owner": top["owner"] if top and top["kind"] == "type" else None, "qual": ""}
            name = re.sub(r"\s+", "", names[-1])
            namespaces = [n for e in stack if e["kind"] == "ns" for n in e["names"]]
            prefix = top["qual"] if top and top["kind"] == "type" else "::".join(namespaces)
            rec = {"qual": (prefix + "::" if prefix else "") + name, "simple": name.split("::")[-1], "ns": namespaces,
                   "line": _line(code, max(code.rfind(name.split("::")[0], 0, offset), 0)), "members": []}
            return {"kind": "type", "rec": rec, "owner": rec, "qual": rec["qual"]}
    return {"kind": "other", "init": top is not None and top["kind"] == "type" and not _is_body(header), "header": header.strip()}


def _member(stmt):
    """(member name, its type) of a data member declaration, None for anything else (method, static, using, pointer, reference...)."""
    s = _ACCESS.sub("", stmt.strip())
    s = re.sub(r"\[\[.*?\]\]|alignas\s*\([^)]*\)", " ", s)
    s = _CAPS_CALL.sub(" ", s)
    s = _LEADING_MACROS.sub("", s).strip()
    if not s or re.match(r"(?:using|typedef|friend|template|enum|namespace|extern)\b", s):
        return None
    if re.match(r"(?:struct|class|union)\s+[\w:]+\s*$", s):
        return None
    depth, cut = 0, len(s)
    for i, c in enumerate(s):
        if c in "<([":
            if c == "(" and depth == 0:
                return None
            if c == "[" and depth == 0:
                cut = i
                break
            depth += 1
        elif c in ")]" or (c == ">" and s[i - 1:i] != "-"):
            depth = max(depth - 1, 0)
        elif depth == 0 and (c in "={,"
                             or (c == ":" and s[i - 1:i] != ":" and s[i + 1:i + 2] != ":")):
            cut = i
            break
    decl = s[:cut].strip()
    if re.search(r"\b(?:static|thread_local)\b", decl):
        return None
    decl = re.sub(r"\b(?:const|volatile|mutable|inline|constexpr|register|typename)\b", " ", decl)
    decl = re.sub(r"^\s*(?:struct|class)\s+", "", decl)
    m = re.match(r"^(.*?)([A-Za-z_]\w*)\s*$", decl, re.S)
    if not m or not m.group(1).strip() or m.group(1).rstrip()[-1] in "*&":
        return None
    return m.group(2), re.sub(r"\s+", " ", m.group(1)).strip()


def parse(name, text):
    """(type records, macro declarations (qualified name, line, brace depth), the stripped code) of one file."""
    code = strip_code(text)
    types, stack = [], []
    opens, closes = [], []
    cur, last = "", 0
    for m in re.finditer(r"[{};]", code):
        ch, i = m.group(), m.start()
        top = stack[-1] if stack else None
        kind = top["kind"] if top else "global"
        if ch == "{":
            opens.append(i)
            header = cur + code[last:i]
            if kind in ("global", "ns", "type"):
                ent = _classify(header, stack, code, i)
                if ent["kind"] == "type" and ent["rec"] is not None:
                    ent["rec"]["file"] = name
                    types.append(ent["rec"])
            else:
                ent = {"kind": "other", "init": False, "header": header.strip()}
            stack.append(ent)
            cur, last = "", i + 1
        elif ch == "}":
            closes.append(i)
            ent = stack.pop() if stack else {"kind": "other", "init": False}
            cur = (ent["header"] + " {} ") if ent["kind"] == "other" and ent.get("init") else ""
            last = i + 1
        else:
            if kind == "type" and top["owner"] is not None:
                got = _member(cur + code[last:i])
                if got:
                    top["owner"]["members"].append(got)
            cur, last = "", i + 1
    macros = []
    for m in re.finditer(r"\b" + MACRO + r"\s*\(\s*((?:::)?\s*[A-Za-z_]\w*(?:\s*::\s*[A-Za-z_]\w*)*)\s*\)", code):
        depth = bisect.bisect(opens, m.start()) - bisect.bisect(closes, m.start())
        macros.append((re.sub(r"\s+", "", m.group(1)).lstrip(":"), _line(code, m.start()), depth))
    return types, macros, code


def _holder(t, marked):
    """Why a member of type t (blanks removed) keeps a pointer into itself: the type, or None."""
    t = t.lstrip(":")
    m = _MAYBE.match(t)
    if m:
        return _holder(m.group(1) or m.group(2), marked)
    if _STD_HOLDER.match(t):
        return t
    if re.sub(r"<.*$", "", t).split("::")[-1] in marked:
        return t
    return None


def findings(files):
    """The red lines for {file name: text}: a marked type used as an element of an array whose file has no global relocation declaration."""
    parsed = {name: parse(name, text) for name, text in files.items()}
    defs = [t for types, _, _ in parsed.values() for t in types]
    marked = {}                            # simple name -> number of definitions marked, for the transitive step
    changed = True
    while changed:
        changed = False
        for t in defs:
            if "why" in t:
                continue
            for member, mtype in t["members"]:
                why = _holder(mtype.replace(" ", ""), marked)
                if why:
                    t["why"] = (member, mtype)
                    marked[t["simple"]] = marked.get(t["simple"], 0) + 1
                    changed = True
                    break
    uses = []
    for name, (_, _, code) in parsed.items():
        for m in _ELEMENT.finditer(code):
            shown = m.group("tmpl") + "<" + re.sub(r"\s+", "", m.group("t")) + (", ...>" if m.group("sep") == "," else ">")
            uses.append((re.sub(r"\s+", "", m.group("t")).lstrip(":"), "%s:%d" % (name, _line(code, m.start())), shown))
    out = []
    for t in defs:
        if "why" not in t:
            continue
        found = [(site, shown) for used, site, shown in uses
                 if used == t["qual"] or t["qual"].endswith("::" + used) or used == t["simple"]]
        if not found:
            continue
        macros = parsed[t["file"]][1]
        if any(q == t["qual"] and depth == 0 for q, _, depth in macros):
            continue
        member, mtype = t["why"]
        inside = [line for q, line, depth in macros if q == t["qual"] and depth > 0]
        line = "%s(%s)" % (MACRO, t["qual"])
        if t["ns"]:
            ns = "::".join(t["ns"])
            fix = ("close the namespace, add `%s` at global scope after the definition, and reopen it: `}  // namespace %s` / `%s` / `namespace %s {`"
                   % (line, ns, line, ns))
        else:
            fix = "add `%s` at global scope after the definition" % line
        what = ("%s has the member %s of type `%s` (a pointer into itself) and is an element of `%s` at %s; "
                % (t["qual"], member, mtype, found[0][1], found[0][0]))
        what += ("%s is declared at line %d but inside a namespace, so it does not apply" % (MACRO, inside[0]) if inside
                 else "%s is not declared" % MACRO)
        out.append("FAIL %s:%d: %s. Fix: %s. Rule: %s" % (t["file"], t["line"], what, fix, RULE))
    return out


def series_files():
    files = {}
    for pattern in SOURCES:
        for p in engine.ROOT.glob("**/src/**/" + pattern):
            files[p.relative_to(engine.ROOT).as_posix()] = p.read_text(encoding="utf-8", errors="replace")
    return files


def test_no_array_element_of_ours_that_points_into_itself_lacks_its_relocation():
    files = series_files()
    assert files, "the series has no C++ under <folder>/src/: the scan reads nothing"
    bad = findings(files)
    assert bad == [], "\n" + "\n".join(bad)


# ---- the scan on text in memory: every red case beside its green one --------------------------------------------------------------------------------

OLD = """\
#include <functional>
namespace mozilla::net {
// holds a lookup answer
struct StealthConnectHeld {
  RefPtr<ARefBase> mTransaction;
  std::function<void(nsresult)> mSpeculative;
};
struct StealthConnectLiteral {
  nsCString mHost;
  nsTArray<StealthConnectHeld> mHeld;
};
}  // namespace mozilla::net
"""
QUAL = "mozilla::net::StealthConnectHeld"
DECL = MACRO + "(" + QUAL + ")"
FIXED = OLD.replace("};\nstruct StealthConnectLiteral", "};\n}  // namespace mozilla::net\n\n" + DECL + "\n\nnamespace mozilla::net {\nstruct StealthConnectLiteral")


def red(text, name="a.h"):
    return findings({name: text})


def test_the_old_header_is_red_with_the_type_the_member_the_use_and_the_fix():
    got = red(OLD)
    assert len(got) == 1
    line = got[0]
    assert line.startswith("FAIL a.h:4: ")
    assert QUAL in line and "mSpeculative" in line and "std::function<void(nsresult)>" in line
    assert "`nsTArray<StealthConnectHeld>` at a.h:10" in line
    assert "Fix: close the namespace" in line and DECL in line and "namespace mozilla::net {" in line
    assert line.endswith("Rule: " + RULE)


def test_the_macro_at_global_scope_after_the_namespace_is_green():
    assert red(FIXED) == []
    assert red(FIXED.replace(DECL, MACRO + "( :: mozilla :: net :: StealthConnectHeld )")) == []


def test_the_macro_inside_the_namespace_is_red():
    inside = OLD.replace("};\nstruct StealthConnectLiteral", "};\n" + DECL + "\nstruct StealthConnectLiteral")
    got = red(inside)
    assert len(got) == 1 and "inside a namespace" in got[0] and "line 8" in got[0]


def test_the_macro_of_another_type_does_not_cover_this_one():
    other = FIXED.replace(QUAL, "mozilla::net::StealthConnectLiteral")
    assert len(red(other)) == 1


def test_a_string_member_is_red_and_a_pointer_or_static_or_method_is_not():
    arr = "nsTArray<Held> mHeld;\n"
    assert len(red("struct Held { std::string mName; };\n" + arr)) == 1
    assert len(red("struct Held { const std::wstring mName; };\n" + arr)) == 1
    assert len(red("struct Held { std::basic_string<char16_t> mName; };\n" + arr)) == 1
    assert len(red("struct Held { std::string mName = \"x\"; };\n" + arr)) == 1
    assert red("struct Held { std::string* mName; };\n" + arr) == []
    assert red("struct Held { const std::string& mName; };\n" + arr) == []
    assert red("struct Held { static std::string sName; };\n" + arr) == []
    assert red("struct Held { RefPtr<X> mA; UniquePtr<std::string> mB; nsCOMPtr<nsIFoo> mC; };\n" + arr) == []
    assert red("struct Held { void Run(std::function<void()> aCb); int mX; };\n" + arr) == []
    assert red("struct Held { using Cb = std::function<void()>; friend class std::string; int mX; };\n" + arr) == []
    assert red("struct Held { int Get() const { return 1; } std::function<void()> Make(std::string aName); };\n" + arr) == []


def test_a_type_that_is_not_an_array_element_is_not_asked():
    assert red("struct Held { std::function<void()> mFn; };\nHeld gHeld;\nstd::vector<Held> mV;\nRefPtr<Held> mP;\nnsTArray<Held*> mQ;\n") == []
    assert len(red("struct Held { std::function<void()> mFn; };\nnsTArray<Held> mH;\n")) == 1


def test_every_array_kind_counts_as_a_use():
    for use in ("nsTArray<Held>", "AutoTArray<Held, 4>", "CopyableTArray<Held>", "CopyableAutoTArray<Held, 2>", "FallibleTArray<Held>",
                "nsTArray_Impl<Held, nsTArrayInfallibleAllocator>", "nsTArray< Held >", "nsTArray<::Held>"):
        assert len(red("struct Held { std::function<void()> mFn; };\n" + use + " mH;\n")) == 1, use
    assert red("struct Held { std::function<void()> mFn; };\nFooArray<Held> mH;\n") == []


def test_a_use_by_the_qualified_name_in_another_file_counts():
    files = {"a.h": "namespace n { struct Held { std::function<void()> mFn; }; }\n", "b.cpp": "static nsTArray<n::Held> sHeld;\n"}
    got = findings(files)
    assert len(got) == 1 and got[0].startswith("FAIL a.h:1: ") and "b.cpp:1" in got[0]
    assert findings({"a.h": files["a.h"]}) == []


def test_maybe_and_optional_keep_the_member_in_line():
    arr = "nsTArray<Held> mH;\n"
    assert len(red("struct Held { Maybe<std::function<void()>> mFn; };\n" + arr)) == 1
    assert len(red("struct Held { mozilla::Maybe<std::string> mName; };\n" + arr)) == 1
    assert len(red("struct Held { std::optional<std::u16string> mName; };\n" + arr)) == 1
    assert red("struct Held { Maybe<int> mN; Maybe<RefPtr<X>> mR; };\n" + arr) == []


def test_a_type_that_holds_a_marked_type_is_marked_in_turn():
    base = "struct A { std::function<void()> mFn; };\nstruct B { A a; };\n"
    got = red(base + "nsTArray<B> mB;\n")
    assert len(got) == 1 and got[0].startswith("FAIL a.h:2: ") and "B has the member a of type `A`" in got[0]
    assert len(red(base + "struct C { Maybe<B> mB; };\nnsTArray<C> mC;\n")) == 1
    assert red(base + "struct C { B* mB; };\nnsTArray<C> mC;\n") == []
    assert len(red(base + "nsTArray<B> mB;\n" + MACRO + "(B)\n")) == 0
    assert len(red(base + "nsTArray<A> mA;\nnsTArray<B> mB;\n" + MACRO + "(B)\n")) == 1


def test_nested_and_anonymous_scopes_name_the_type_as_it_is_written():
    nested = "namespace a::b {\nstruct Outer {\n  struct Inner { std::string mS; };\n  nsTArray<Inner> mI;\n};\n}\n"
    got = red(nested)
    assert len(got) == 1 and "a::b::Outer::Inner" in got[0] and got[0].startswith("FAIL a.h:3: ")
    assert red(nested + MACRO + "(a::b::Outer::Inner)\n") == []
    anon = "namespace a {\nnamespace {\nstruct Held { std::string mS; };\n}\nnsTArray<Held> mH;\n}\n"
    got = red(anon)
    assert len(got) == 1 and "a::Held " in got[0]
    assert red("namespace a {\nnamespace {\nstruct Held { std::string mS; };\n}\n}\n" + MACRO + "(a::Held)\nnamespace a {\nnsTArray<Held> mH;\n}\n") == []


def test_what_is_not_code_is_not_read():
    text = ("// struct Held { std::string mS; };\n/* struct Held { std::string mS; }; */\nconst char* k = \"struct Held { std::string mS; };\";\n"
            "struct Held {\n  int mX;  // std::function<void()> mFn;\n  char mC = '{';\n};\nnsTArray<Held> mH;\n")
    assert red(text) == []
    assert red('struct Held { std::string mS; };\nconst char* k = "nsTArray<Held>"; // nsTArray<Held>\n') == []
    assert red("struct Held { std::string mS; };\n#define USE nsTArray<Held>\n") == []


def test_members_after_a_method_body_or_an_initializer_are_still_read():
    text = ("struct Held {\n  Held() : mA{1}, mB{2} {}\n  int Get() const { return mA; }\n  int mA{0};\n  int mB = [] { return 2; }();\n"
            "  std::function<void()> mFn{};\n};\nnsTArray<Held> mH;\n")
    got = red(text)
    assert len(got) == 1 and "mFn" in got[0]
    assert red(text.replace("std::function<void()> mFn{};", "int mC{};")) == []
    assert len(red("struct Held {\n  std::string mS MOZ_GUARDED_BY(mLock);\n};\nnsTArray<Held> mH;\n")) == 1
