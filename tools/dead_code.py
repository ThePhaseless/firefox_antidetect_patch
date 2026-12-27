"""Code of ours that nothing runs.

Two shapes, read from the source the series carries (the files under `*/src/` and the lines a hooks.patch adds), tests apart:
  * a function, a method, an IPDL message or a member named `*Stealth*` that is declared or defined and never used outside the tests.
    A test seam says so in its name (`...ForTests`, `...ForTesting`) and then a test must use it;
  * a boolean of ours (a static or a member of a file named Stealth*, declared with `false` or `true` or nothing for a static) that is never
    written with the other value: the branch it guards cannot run.

It reads text, not the compiled program, so it decides only what text can say and stays silent on the rest: an XPIDL attribute is used by its
JavaScript name, a member of an aggregate or of a member-pointer table is taken as written, a name that appears anywhere in a use is used.
"""
import collections
import re
from pathlib import Path

from failure import fail

RULE = "repo-08-no-unread-file-no-outside-reference"
EXTENSIONS = {".c", ".cc", ".cpp", ".h", ".mm", ".rs", ".js", ".mjs", ".idl", ".webidl", ".ipdl", ".yaml", ".py", ".build", ".mozbuild",
              ".conf", ".in", ".manifest", ".toml", ".json"}
HASH_COMMENTS = {".py", ".yaml", ".toml", ".build", ".mozbuild", ".conf", ".in", ".manifest"}
TEST = re.compile(r"(^|/)(tests?|gtest)(/|$)|Test[A-Z]\w*\.(cpp|h)$|test_|_test\.")
NAME = re.compile(r"\b(\w*Stealth\w*)\b")
NOT_A_TYPE = {"return", "new", "delete", "else", "co_return", "throw", "case", "await", "typeof", "co_await", "and", "or", "not", "in", "of",
              "yield", "if"}
SEAM = re.compile(r"ForTest(s|ing)?$")
BOOLEAN = re.compile(r"^\s*(?:(?:static|inline|extern|constinit|thread_local|MOZ_\w+)\s+)*"
                     r"(?:bool|(?:mozilla::)?Atomic<bool[^>]*>|std::atomic<bool>|std::atomic_bool)\s+([smg][A-Z]\w*)\s*"
                     r"(?:=\s*(true|false)|\{\s*(true|false)?\s*\}|\((true|false)\))?\s*;", re.M)


def closed_callers(root: Path, folder: str) -> list:
    """The `closed_callers` of the folder (tools/closed.py, which imports this module: hence the import here)."""
    import closed
    return closed.closed_callers(root, folder)


def strip(text: str, suffix: str) -> str:
    """`text` without its comments, the line numbers kept."""
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return re.sub(r"#.*", "", text) if suffix in HASH_COMMENTS else re.sub(r"(?<!:)//.*", "", text)


def read(root: Path, folders: list) -> tuple:
    """([(folder, path, code)] outside the tests, the text of the tests)."""
    code, tests = [], []
    for folder in folders:
        src = Path(root) / folder / "src"
        for p in sorted(src.rglob("*")) if src.is_dir() else []:
            rel = p.relative_to(src).as_posix()
            if not p.is_file() or p.suffix not in EXTENSIONS:
                continue
            text = p.read_text(encoding="utf-8", errors="replace")
            (tests if TEST.search(rel) else code).append((folder, rel, strip(text, p.suffix)))
        patch = Path(root) / folder / "hooks.patch"
        if not patch.is_file():
            continue
        path, added = None, collections.defaultdict(list)
        for line in patch.read_text(encoding="utf-8", errors="replace").split("\n"):
            if line.startswith("+++ b/"):
                path = line[6:].strip()
            elif line.startswith("+") and path:
                added[path].append(line[1:])
        for rel, lines in added.items():
            text = strip("\n".join(lines), Path(rel).suffix)
            (tests if TEST.search(rel) else code).append((folder, "hooks.patch (%s)" % rel, text))
    return code, "\n".join(t[2] for t in tests)


def declares(lines: list, i: int, start: int, end: int) -> bool:
    """True when the name at lines[i][start:end] is being declared or defined there, not used."""
    line = lines[i]
    if not line[end:].lstrip().startswith("("):
        return False
    head = re.sub(r"(\w+::)+$", "", line[:start]).strip()
    if head.endswith((",", "&&", "||", "?")) or (head.endswith(":") and not head.endswith("::")):
        return False
    if not head:
        above = lines[i - 1] if i else ""
        previous = above.strip()
        words = previous.split()
        if not words or not re.match(r"^[\w:<>,\*&\[\] ]+$", previous) or words[0] in NOT_A_TYPE or previous.endswith((",", "&&", ":")):
            return False
        return line[:1] not in (" ", "\t") or len(line) - len(line.lstrip()) == len(above) - len(above.lstrip())
    if re.match(r"^(async |static |export )*(function\*?|fn|pub\s*(\([^)]*\)\s*)?(unsafe\s*)?(extern\s*\"C\"\s*)?fn|def)$", head):
        return True
    words = head.split()
    return bool(re.match(r"^[\w:<>,\*&\[\] ]+$", head)) and words[0] not in NOT_A_TYPE and words[-1] not in NOT_A_TYPE


def unused(code: list, tests: str) -> list:
    """[(folder, path, line, name, seam)] for the names of ours that nothing outside the tests uses (a seam: that no test uses)."""
    found = collections.defaultdict(list)
    for folder, rel, text in code:
        lines = text.split("\n")
        for i, line in enumerate(lines):
            if line.lstrip().startswith("#") and not line.lstrip().startswith("#define"):
                continue
            for m in NAME.finditer(line):
                message = rel.rstrip(")").endswith(".ipdl")
                declared = message or declares(lines, i, m.start(), m.end())
                found[m.group(1)].append((folder, rel, i + 1, declared, message))
    everything = "\n".join(c[2] for c in code)
    out = []
    for name, seen in sorted(found.items()):
        member = bool(re.match(r"[ms]Stealth", name))
        if name.startswith(("Recv", "Send")) or (len(seen) > 1 if member else not all(s[3] for s in seen)):
            continue
        folder, rel, number, _, message = seen[0]
        if message:
            if "Send" + name in found:
                continue
        elif SEAM.search(name):
            if not re.search(r"\b%s\b" % name, tests):
                out.append((folder, rel, number, name, True))
            continue
        else:
            attribute = re.sub(r"^(Get|Set)(?=Stealth)", "", name)
            if attribute[0] == "S" and re.search(r"\bs%s\b" % attribute[1:], everything):
                continue
        out.append((folder, rel, number, name, False))
    return out


def stuck(code: list) -> list:
    """[(folder, path, line, name, value)] for the booleans of ours that are never written with the other value."""
    everything = "\n".join(c[2] for c in code)
    out = []
    for folder, rel, text in code:
        if "Stealth" not in rel:
            continue
        for m in BOOLEAN.finditer(text):
            name = m.group(1)
            initial = next((g for g in m.groups()[1:] if g), None)
            if initial is None and not name.startswith("s"):
                continue                      # a member without an initializer is written by whoever builds it
            owners = list(re.finditer(r"\b(?:struct|class)\s+(?:MOZ_\w+\s+)?(\w+)[^;{]*\{", text[:m.start()]))
            if owners and name.startswith("m"):
                owner = owners[-1].group(1)
                bare = re.sub(r"\b(?:struct|class)\s+(?:MOZ_\w+\s+)?%s\b[^;{]*\{" % owner, "", everything)
                if re.search(r"\b%s\s*\{" % owner, bare):
                    continue                  # an aggregate: its braces write the member
            if re.search(r"&\s*(\w+::)+%s\b" % name, everything) or re.search(r"bool\s*&\s*\w+\([^)]*\)\s*\{[^}]*\b%s\b" % name, text):
                continue                      # written through a member pointer or a returned reference
            declaration = text[m.start():m.end()]
            rest = everything.replace(declaration.strip(), "")
            values = {(w.group(1) or w.group(2) or "?").strip() for w in re.finditer(
                r"\b%s\b\s*(?:=(?!=)\s*([^;,)]+)|\.(?:store|exchange|compareExchange)\s*\(\s*([^,)]+)|\|=|&=)" % name, rest)}
            if re.search(r"(?<!&)&\s*%s\b(?!\s*[&.\[])" % name, rest) or re.search(r"[:(,]\s*%s\s*[({]" % name, rest):
                values.add("?")
            if not values - {initial or "false"}:
                number = text[:m.start(1)].count("\n") + 1
                out.append((folder, rel, number, name, initial or "false"))
    return out


def problems(root: Path, folders: list) -> list:
    """The FAILs for the dead code of the folders of the series."""
    code, tests = read(root, folders)
    out = []
    declared = {(folder, name) for folder in folders if (Path(root) / folder / "CLOSED.json").is_file()
                for name in closed_callers(root, folder)}      # only the closed files call these (tools/closed.py)
    accepted = set()
    for folder, rel, number, name, seam in unused(code, tests):
        if not seam and (folder, name) in declared:
            accepted.add((folder, name))
            continue
        what = ("`%s` is a seam for tests and no test uses it" if seam else "`%s` is declared and nothing outside the tests uses it") % name
        out.append(fail("%s/%s:%d" % (folder, rel if rel.startswith("hooks.patch") else "src/" + rel, number), what,
                        "remove it in the source (and the test that only exercises it), or call it where the behaviour needs it; "
                        "a seam for tests only ends in ForTests", RULE))
    for folder, name in sorted(declared - accepted):
        out.append(fail("%s/FOLDER.json" % folder, "closed_callers lists `%s`, and it is not a symbol of this folder that has no caller in the open code" % name,
                        "remove it from closed_callers", "series-01-export-is-the-only-writer"))
    for folder, rel, number, name, value in stuck(code):
        out.append(fail("%s/%s:%d" % (folder, rel if rel.startswith("hooks.patch") else "src/" + rel, number),
                        "`%s` is always %s: nothing writes the other value" % (name, value),
                        "remove the flag and the branch it guards in the source, or write it where the state it names is born", RULE))
    return out
