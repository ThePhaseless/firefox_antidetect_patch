"""The hook contract of the series: what a hooks.patch may add to a Mozilla file, and the debt list.

A Mozilla file carries only hooks: each ONE line with the marker `// STEALTH-HOOK(<folder>)` on it and nothing else in the
comment, in one of the forms of FORMS_TABLE. Each rule the contract enforces is one entry of the RULES table below (its id, its
text, its fix and the decision it belongs to); each G code that this file or tools/hooks_list.py prints or accepts is one entry of
EXPLAIN. Nothing else restates them: docs/STRUCTURE.md and docs/decisions/hook-02-shape-and-contract.md carry them as generated
sections, written by `python tools/engine.py docs --write` and compared by `python tools/engine.py docs --check`.

Public API (stable: the HOOKS.json generator reads it):

    series_hooks(root)         -> list[Hook]        every added line / rewrite of every non-backport hooks.patch
    contract_violations(root)  -> list[Violation]   every rule the series breaks now, with a stable key
    analyse_patch(folder, text) -> (hooks, violations)   the same for one hooks.patch text
    violation_failure(v)       -> Failure           the one message of a violation (where, what, fix, rule: tools/failure.py)
    load_debt(path) / write_debt(path, violations) / debt_problems(violations, debt, main_debt)
    debt_summary(entries)      -> text
    docs_main(root, argv)      -> int               `engine.py docs --write | --check`

The key of a violation is rule|folder|file|function|sha1(normalized text)[:12]: no line number, so a hook that only moved keeps its
key. Folders with a BACKPORT.json are exempt (upstream code). The anchor form is classified here and not refused: the HOOKS.json
step requires its declaration.

Two things about the rules that the table cannot say. A HOOKS.json entry with the hand fields `exception` and `pm: "approvato"` is
a declared exception (G35): contract_violations leaves out every violation of such a hook (C1..C11, T1, T2, T3), and `check`
counts them ("declared exceptions: N"); C12..C15 (port-06) are the opposite: they judge the exception itself, by its `reason_kind`.
C12..C18, C20 and C21 never enter the debt list, and a declared exception does not leave them out.
"""
from __future__ import annotations

import hashlib
import json
import re
from dataclasses import dataclass, field
from pathlib import Path

from failure import Failure, fail

HUNK_RE = re.compile(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@ ?(.*)$")
MARKER_RE = re.compile(r"STEALTH-HOOK\(([^)]*)\)")
REWRITE_FORMS = ("wrap-expression", "wrap-call", "wrap-function", "declared-value", "shadow")
REASON_KINDS = ("expression", "declaration", "macro", "skip")
PM_APPROVED = "approvato"         # the value of the HOOKS.json hand field `pm` that grants an exception (G35)
FORMS = ("guard", "notice", "wrap-expression", "wrap-call", "wrap-function", "declared-value", "registration",
         "member", "shadow", "scope", "rewire", "parameter", "anchor", "excepted", "unknown")

def gtest_suites(root) -> set | None:
    """The names of the gtest suites the candidate runs: the `suite` of every record of tools/gtest-suites.json (the one list, written by
    `python tools/engine.py gtest-list --write`), or None when the series has no readable list. The prebuild check of the gtest suites
    (tools/prebuild.py) and the rounds of rule T3 (tools/hooks_list.py) both read it here."""
    path = Path(root) / "tools" / "gtest-suites.json"
    try:
        rows = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    if not isinstance(rows, list):
        return None
    return {r["suite"] for r in rows if isinstance(r, dict) and isinstance(r.get("suite"), str)}


# The decisions the rules belong to (the id of a file in docs/decisions/, without .md).
D_HOOK02 = "hook-02-shape-and-contract"
D_HOOK03 = "hook-03-budgets-and-debt-only-go-down"
D_HOOK04 = "hook-04-one-test-per-hook"
D_HOOK05 = "hook-05-no-values-in-mozilla-numbered-spaces"
D_PORT06 = "port-06-hooks-only-add"
D_PORT07 = "port-07-quiet-anchors"
D_TABLES = "hook-02-shape-and-contract"     # the decision of the tables themselves (RULES, FORMS_TABLE, EXPLAIN) and of the generated sections

_FORMS_LIST = ", ".join(REWRITE_FORMS)
_KINDS_LIST = "/".join(REASON_KINDS)


@dataclass(frozen=True)
class Rule:
    """One rule of the contract. `text` is the broken state in a few words; `fix` is the next step, a template (str.format) that
    may use {folder}, {file} and {detail}; `decision` is the id of the decision it belongs to; `shows` is the template of the
    sentence that names the detail of one violation (the called function of C10, the test of T3), if it has one."""
    id: str
    text: str
    fix: str
    decision: str
    shows: str = ""


def _rules(*rows: Rule) -> dict:
    return {r.id: r for r in rows}


RULES = _rules(
    Rule("C1", "a hook is more than one line (a run of added lines where a line has no marker of its own, or one statement over several lines)",
         "write the hook as one line with its own marker `STEALTH-HOOK({folder})`, or move the code into a function of ours in {folder}/src and call it from one line",
         D_HOOK02, "the run has {detail}"),
    Rule("C2", "the marker STEALTH-HOOK(<folder>) is missing on the hook line",
         "add the marker `STEALTH-HOOK({folder})` on the same line, in the file's comment syntax, with nothing else in the comment",
         D_HOOK02),
    Rule("C3", "the marker comment carries more than the marker",
         "delete the extra text from the comment: it holds `STEALTH-HOOK({folder})` and nothing else",
         D_HOOK02, "the comment also says `{detail}`"),
    Rule("C4", "a comment line is added to a Mozilla file besides the marker",
         "delete the comment line; the explanation goes in our own file, in FEATURE.md or in HOOKS.json",
         D_HOOK02),
    Rule("C5", "the hook has logic (&&, ||, a ternary or arithmetic)",
         "move the condition into the function of ours that the hook calls; the hook keeps the call and, in a guard, the return",
         D_HOOK02),
    Rule("C6", "Mozilla lines are removed or changed, and the change is none of the rewriting forms (%s)" % _FORMS_LIST,
         "keep Mozilla's lines as Mozilla wrote them and add our one line beside them, or write the change as one of the forms (%s: "
         "docs/STRUCTURE.md, hook forms); Mozilla code that must not run stays in the tree behind a guard at its only entry" % _FORMS_LIST,
         D_HOOK02, "the hunk has {detail}"),
    Rule("C7", "a whole Mozilla file is deleted or replaced",
         "restore the Mozilla file and make its code unreachable by a guard at its only entry, proven by a test",
         D_HOOK02, "the file is {detail}"),
    Rule("C8", "an include of ours is inside Mozilla's include block",
         "move `#include \"Stealth...h\"` to a block of ours after Mozilla's block, with a blank line between them",
         D_HOOK02),
    Rule("C9", "the hook is inside a Mozilla list or on the last line of a block",
         "move the hook one line up, so one untouched Mozilla line stays between our line and what Mozilla appends at each release; "
         "an anchor on the last statement of a block or of a JS module declares `anchor` and `why` in HOOKS.json (G30, G33)",
         D_HOOK02, "its place is {detail}"),
    Rule("C10", "the called function is not named Stealth<What> and is not an existing function (G41: tools/hook-names.json)",
         "rename `{detail}` to Stealth<What> and define it in a file of ours in {folder}; tools/hook-names.json is closed: a new "
         "function takes a Stealth name and never joins the list",
         D_HOOK02, "it calls `{detail}`"),
    Rule("C11", "a value of ours is in a numbered space of Mozilla (an IDL const or enum)",
         "take the number out of Mozilla's IDL: our constants live in our own files, outside the numbered spaces Mozilla owns",
         D_HOOK05),
    Rule("C12", "a rewrite of Mozilla lines is none of the rewriting forms and has no declared exception with an allowed reason_kind",
         "write it as one of the forms (%s), or declare it in HOOKS.json (`exception`, `reason_kind` in %s, `pm`)" % (_FORMS_LIST, _KINDS_LIST),
         D_PORT06),
    Rule("C13", "a `skip` rewrite whose removed Mozilla lines are not all kept verbatim among the added lines",
         "keep each removed Mozilla line verbatim among the added lines, inside our guard",
         D_PORT06),
    Rule("C14", "a rewrite fits wrap-expression: Mozilla's expression survives intact in our line, or the change adds ||, && or ?: around it",
         "write it as a wrap-expression: Mozilla's expression unchanged inside our call (extra leading arguments and our call go around it)",
         D_PORT06),
    Rule("C15", "a parameter is threaded through a C++ signature or call",
         "carry it by our own state set by a guard at the entry (a thread-local, or a member of our side object); otherwise declare "
         "it with reason_kind declaration and an exception that says why no side state can carry it",
         D_PORT06),
    Rule("C16", "a hook passes a local of Mozilla's function as an argument outside an anchor (read from the lines the hunks show, or with --against from the whole function)",
         "pass `this`, a parameter of the function or the wrapped expression instead of the local, or make the hook an anchor (`anchor` and `why` in HOOKS.json)",
         D_HOOK02, "it passes a local of Mozilla's function (at {detail})"),
    Rule("C17", "a Stealth-named function sits in the top-level namespace of someone else (JS::, js::, xpc::, a library's): ours live in `mozilla` or the global namespace",
         "define the function in `mozilla` (or a namespace nested in it, or as a member of a class of ours) and call it as `mozilla::StealthFoo(` or `StealthFoo(`; "
         "a rewrite may replace Mozilla's `JS::Foo(` by `mozilla::StealthFoo(` (G29)",
         D_HOOK02, "{detail}"),
    Rule("C18", "a hook sits in the churn band of tools/churn.py with no reason why no quieter anchor serves, or its hunk has no churn",
         "move the hook to a quieter anchor, or name why none serves in the `quiet_anchor_why` of its HOOKS.json entry, or run "
         "`python tools/churn.py --source <repo with the tags> --write` and commit tools/churn.json",
         D_PORT07),
    # C19 was an interim rule (where a HOOKS.json entry sits); it is retired and its id is not reused.
    Rule("C20", "a hook line's marker STEALTH-HOOK(<folder>) names another folder than the one whose hooks.patch holds the line (a file of category backport has no markers and is left out)",
         "run `python tools/engine.py export`: it writes each hook line into the hooks.patch of the folder its marker names",
         D_HOOK02, "the marker names `{detail}`"),
    Rule("C21", "a hook line has the form `unknown`: no form of FORMS_TABLE takes it, and no complete exception row (`exception`, `reason_kind`, `pm`) makes it `excepted`",
         "write the line as one of the forms (docs/STRUCTURE.md, hook forms), or move the logic it carries into a function of ours in {folder}/src and "
         "call it from one line of a form; a rewrite of Mozilla's lines that no form can express is declared in its HOOKS.json entry (`exception` with the "
         "reason, `reason_kind` in %s, `pm`) and its form is then `excepted` (G63)" % _KINDS_LIST,
         D_HOOK02, "{detail}"),
    Rule("C22", "a behaviour hook has no `red_on_old`: nothing shows that its test is red without the hook",
         "run the hook's test on a branch without the hook (release.yml, kind=red-on-old) and write that GitHub run, its id or URL, "
         "in the `red_on_old` field of the HOOKS.json entry", D_HOOK04),
    Rule("C23", "a `red_on_old` that does not name a GitHub run",
         "write the run id (digits) or https://github.com/<owner>/<repo>/actions/runs/<id>", D_HOOK04, "it holds {detail}"),
    Rule("T1", "a hook has no test (the `test` of its HOOKS.json entry is empty)",
         "write the test, with a negative control, and name it in the `test` field of the HOOKS.json entry of this hook (grammar: docs/STRUCTURE.md, test references)",
         D_HOOK04),
    Rule("T2", "an anchor hook has no `anchor` and `why` in HOOKS.json",
         "fill `anchor` (the Mozilla statement the hook follows) and `why` (why a guard, a wrap-function and a wrap-expression are not enough) in its HOOKS.json entry",
         D_HOOK04),
    Rule("T3", "a hook names a test that no round runs (a suite of tools/gtest-suites.json, a node job, a python step, a cargo step)",
         "make a round run `{detail}` (a gtest suite is run when `python tools/engine.py gtest-list --write` lists it in tools/gtest-suites.json, a `node --test` line, "
         "a workflow step that runs the python file, a `cargo test` step), or name a test that a round already runs",
         D_HOOK04, "it names the test `{detail}`"),
)
# Rules added after main's debt list was written: main's list has no entry of them yet, so the entries,
# they add to the list are not "entries main does not have" (tools/hooks_list.py; remove this once main has them).
INTRODUCED_RULES = {"T1", "T2", "T3", "C22"}
# port-06: these rules are fixed by the engine change and the HOOKS.json fields, never by the debt list (debt_problems refuses them)
PORT06_RULES = ("C12", "C13", "C14", "C15", "C16", "C17")      # C16 and C17 are hook-02 rules: fixed by the hook, never by the debt
PORT07_RULES = ("C18",)         # port-07: fixed by moving the hook or by its reason in HOOKS.json, never by the debt
HOOK02_NEVER_DEBT = ("C20", "C21")    # C20: fixed by the export (a line in the hooks.patch of its marker's folder); C21: by a form or an exception row; never by the debt
NEVER_DEBT_RULES = PORT06_RULES + PORT07_RULES + HOOK02_NEVER_DEBT + ("C23",)
NO_BEHAVIOUR_FORMS = ("registration", "member", "notice")     # C22: these forms change no behaviour by themselves
RED_ON_OLD_RE = re.compile(r"\d{8,}|https://github\.com/[\w.-]+/[\w.-]+/actions/runs/\d+(?:/job/\d+)?")
QUIET_KINDS = ("only-place", "deferred")        # the two forms of the HOOKS.json hand field `quiet_anchor_why`

# The forms of a hook line, in the order of STRUCTURE.md: (form, where, looks like). The one table of the forms.
FORMS_TABLE = (
    ("guard", "First statement of a function", "`if (StealthX(this, aArg, &rv)) return rv;`; with a value to return (G15) the guard returns it; in "
     "JavaScript `if (stealthX(this, aArg)) { return; }` (G66); it may leave by `goto <label>;` of Mozilla's own cleanup (G67)"),
    ("notice", "First statement of a function", "`StealthX(this, aArg);`, in JavaScript `stealthX(this, aArg);`: one call and nothing else (a `try { ... } catch {}` "
     "around it is more than the call and is no notice)"),
    ("wrap-expression", "The line where the value is born",
     "Mozilla's expression, unchanged, inside our call (the whole expression, or a sub-expression of the line, with our extra leading "
     "arguments such as `this, `): `return StealthX(<expression>);`; over several lines (G53) one line of ours opens the call with the "
     "marker on it, Mozilla's lines between stay unchanged, and the closing line is Mozilla's plus our `)` and the marker"),
    ("wrap-function", "The signature line",
     "Mozilla's `Foo` becomes `Foo_Mozilla` (G1) or another suffix such as `FooAsDrawn`; our `Foo` calls it and treats the result, and the "
     "one-line declarations and the internal calls take the same new name (G2); or the called function is replaced and exactly one "
     "plain argument of ours is added (G29, G9)"),
    ("wrap-call", "The line of a call",
     "The called identifier `Foo` becomes `StealthFoo`, same arguments (G29); or one argument of ours, a Stealth call, is added to a "
     "call of Mozilla's line (G9)"),
    ("declared-value", "The line that gives a default",
     "The value on Mozilla's line is replaced: a literal in place of a literal (in any language: a Python line too), or one STEALTH_ macro in place of one literal "
     "or one macro of Mozilla's"),
    ("registration", "Includes, build files, declarative files",
     "`#include \"StealthX.h\"` in a block of ours after Mozilla's; `VAR += [\"StealthX.cpp\"]` after the closing `]` of a `moz.build`; one "
     "line in `.ipdl`, `.webidl`, `components.conf`, `jar.mn`; a forward declaration `class X;` or a file-scope declaration of a function of ours (G40); "
     "and, of ours (G64): a moz.build `include(\"StealthX.mozbuild\")` or `include(\"stealth.build\")`, a line of a test manifest `.toml` that names a test "
     "of ours (`[\"test_stealth_x.js\"]`), a Rust module declaration of ours (`pub mod stealth_x;`, `#[path = \"stealth_x.rs\"] mod stealth_x;`, "
     "`#[cfg(test)] mod stealth_tests;`), one line of a `.md` that imports or links our own file (`@STEALTH_X.md`, `[text](STEALTH_X.md)`)"),
    ("member", "A Mozilla class", "One declaration after an existing member, never the last in the block; of ours (G65): a data member of a Stealth type or "
     "named `mStealth...`, whose initializer, if any, is only a call of ours (`StealthX mStealth;`, `uint32_t mStealthId = StealthId();`, and for a Stealth type the braces of its constructor, `StealthX mStealth{mContent};`), a Rust field "
     "of ours with its initializer (`stealth_x: T,` and `stealth_x: T::empty(),`, both in the file), a one-line accessor of ours "
     "(`bool StealthIsX() const { return mX; }`)"),
    ("shadow", "Top of a function", "`const auto GetX = StealthGetX;` (G21: our value under a Mozilla name)"),
    ("scope", "First statement of a function", "One local of a Stealth-named type, built by its arguments, that lives to the end of the function: "
     "`StealthXScope s(this, aArg);`, `const StealthXAnswer a(*this, aArg);` (G60); mid-function the same line is an anchor"),
    ("rewire", "A new line after the line where the value is born", "One line of ours that passes a variable through one call of ours and assigns "
     "it back: `x = StealthX(this, x);`, `out = stealth_long_path(out)`, in Rust only `let backends = stealth_x(backends);` (one call of ours, `stealth_` prefix, whose one argument is the variable it shadows; never `let mut`, a type or more than the call) (G61); a line that replaces a Mozilla line is no rewire, it is a rewrite (C12)"),
    ("parameter", "A declaration of a chain: definition, declaration, `.idl`, `.webidl`", "Exactly one trailing parameter of ours added to Mozilla's "
     "parameter list on its line (`(nsIPrincipal& aSubject)`, `, double aLatency`), or the extended attribute `[NeedsSubjectPrincipal]` that makes the "
     "binding add it (G62); the recogniser is the one of rule C15, and the rewrite is judged by C12 and C15 as before"),
    ("anchor", "Right after a named Mozilla statement, mid-function (last resort)",
     "`StealthX(this, &locale);` or `if (StealthX(this)) return rv;`; as the last line of a block or of a JS module (G30, G33) it "
     "carries its `anchor` and `why` in HOOKS.json"),
    ("excepted", "A line that no other form takes", "The line has no form and its HOOKS.json entry has the complete exception row: "
     "`exception` (why), `reason_kind` (expression, declaration, macro or skip) and `pm` (G63, G35); with the row incomplete the form is `unknown` (rule C21)"),
)

# G68: the one file of ours under */src/ that may call `GetHBFace(`: the header that defines StealthHBFace and StealthGetHBFace;
# every other file of ours goes through StealthGetHBFace. prebuild check 6 reads this and nothing else. The constant is the path in the
# Firefox tree, the part after `<folder>/src/`, whatever series folder holds the file (the export decides which folder's MANIFEST does).
GETHBFACE_ALLOWED_FILE = "gfx/thebes/StealthHBFace.h"
GETHBFACE_CALL = re.compile(r"\bGetHBFace\s*\(")        # `StealthGetHBFace(` is no match: no word boundary inside the name


def gethbface_lines(tree_path: str, code: str) -> list:
    """G68: the line numbers where the file of ours at `tree_path` calls `GetHBFace(`; `code` has its comments and literals blanked.
    The allowed file has none to report."""
    if tree_path == GETHBFACE_ALLOWED_FILE:
        return []
    return [code.count("\n", 0, m.start()) + 1 for m in GETHBFACE_CALL.finditer(code)]


# What each G code means, in words. A G code is a case that the code accepts or prints; the code itself is all the
# repository says of it, so every G code that tools/hook_contract.py or tools/hooks_list.py names is explained here and nowhere else.
EXPLAIN = {
    "G1": "A function signature or a macro of Mozilla's is renamed on one line, `Foo` to `Foo_Mozilla` or to another suffix (wrap-function).",
    "G2": "The one-line declarations and the internal calls of a renamed `Foo` are rewritten to the same new name as part of the same wrap.",
    "G9": "One plain argument of ours, a Stealth call, is added to a call on Mozilla's line (wrap-call, wrap-function).",
    "G15": "A guard with a value: `if (StealthX(this, aArg, &rv)) return rv;`, the guard returns the value our function computed.",
    "G19": "No two files of ours share a basename: among the C, C++, JavaScript and Rust files of ours (but lib.rs, mod.rs, main.rs and build.rs), two with the same name in any folders fail prebuild, as soon as one of them is in scope, unless every one of them is a file media/ffvpx/stealth_ffmpeg_sources.sha256 lists whose sha256 is still the one written there (a byte for byte copy of FFmpeg).",
    "G20": "A test must also be run by a round: a suite of tools/gtest-suites.json, a node job, a python step or a cargo step runs it (rule T3).",
    "G21": "A shadow: `const auto GetX = StealthGetX;` at the top of a function gives Mozilla's name our value.",
    "G23": "An anchor on the last statement of a block, declared with its `anchor` and `why`, is not a C9.",
    "G29": "A call wrap: the called identifier `Foo` of Mozilla's line becomes `StealthFoo` with the same arguments; the qualifier may change only when the new last component is Stealth-named.",
    "G30": "An anchor may be the last line of a block; it carries its `anchor` and `why` in HOOKS.json (rule T2).",
    "G33": "An anchor may be the last line of a JS module; it carries its `anchor` and `why` in HOOKS.json (rule T2).",
    "G35": "A declared exception: a HOOKS.json entry with the hand fields `exception` (the reason) and `pm: \"approvato\"` is a rewritten line no form can express; its violations of C1..C11, T1, T2 and T3 are left out and counted.",
    "G40": "A forward declaration `class X;` (alone, or inside one namespace on one line: `namespace net { class X; }`) or a file-scope declaration of a function of ours is a registration.",
    "G41": "tools/hook-names.json lists the functions that existed when rule C10 came; a hook may call them without the Stealth prefix, and a new function takes a Stealth name.",
    "G50": "In a preprocessed pref file or a JSON file, where a trailing comment is impossible, a marker comment alone on the line before a directive is the marker of the directive: one hook.",
    "G51": "Per Mozilla file, the lines the head removes or rewrites (the `-` lines of the diff against the tag) are not more than the base's, unless a HOOKS.json entry of the file carries `replaces` (one rewritten line standing for several hooks); prebuild check 8.",
    "G60": "A scope: the first statement of a function is one local of a Stealth-named type built by its arguments (`StealthXScope s(this, aArg);`); the same line mid-function is an anchor (it carries its `anchor` and `why`, rule T2).",
    "G61": "A rewire: an added line of ours (never a rewrite of a Mozilla line) that assigns a variable the result of one call of ours that takes the variable itself (`x = StealthX(this, x);`, `out = stealth_long_path(out)`); in Rust, where a `let` variable is not mutable, only the shadowing `let backends = stealth_x(backends);`: one call of ours (last component `stealth_...`, qualifiers `stealth_...`, `crate`, `super` or `self`, no turbofish) whose one argument is the variable, nothing else on the line, never `let mut` or a type; it names the variable it reassigns, so rule C16 does not read it as a local passed by a hook.",
    "G62": "A parameter: one trailing parameter of ours is added to Mozilla's parameter list on its line, or the extended attribute `NeedsSubjectPrincipal` is added to a WebIDL member; rule C15 finds the parameter (the same insertion), and C12 and C15 judge the rewrite as before, so it still needs its exception row.",
    "G63": "An excepted line: a line that no form takes and whose HOOKS.json entry has `exception`, `reason_kind` (one of expression, declaration, macro, skip) and `pm: \"approvato\"`; the form is written `excepted` by the tool, and C12 to C15 judge the exception itself.",
    "G64": "Registrations of ours: a moz.build `include()` of a file named stealth (`.mozbuild` or `.build`), a test manifest `.toml` line that names a test with stealth in its name, a Rust module declaration of a module named stealth_*, and one `.md` line that imports or links a file named STEALTH_*.",
    "G65": "Members of ours: a data member of a Stealth-named type, or named `mStealth...`, whose initializer is only a call of ours (for a Stealth type also the braces of its constructor, with no logic in them); a Rust field `stealth_x:` that has its initializer in the same file (and the initializer that has its field); a one-line accessor of ours `T StealthX() const { return mY; }` in a header.",
    "G66": "A guard in JavaScript: `if (stealthX(this, aArg)) { return; }`, the call named stealth<What> or Stealth<What> and a block holding only the return.",
    "G67": "A guard may leave by `goto <label>;` of Mozilla's own cleanup of the function instead of a return.",
    "G68": "No file of ours under */src/ calls `GetHBFace(` but the one that defines our wrapper type StealthHBFace and StealthGetHBFace (GETHBFACE_ALLOWED_FILE): our code goes through StealthGetHBFace, whose result cannot be turned into a raw hb_face_t* from a temporary, because a direct call could dangle again, as it did in StealthDesignMetrics; Mozilla's files are not scanned (prebuild check 6).",
    "G53": "A wrap-expression over several lines: one line of ours opens the call (marker on it), Mozilla's lines between stay unchanged, the closing line is Mozilla's plus our `)` and the marker.",
}


HASH_COMMENT = {"py", "yaml", "yml", "toml", "build", "configure", "sh", "txt", "in", "ini",
                "cfg", "cmake", "gitignore", "mk", "conf", "lock"}
SLASH_COMMENT = {"cpp", "cc", "c", "h", "hpp", "mm", "m", "rs", "js", "mjs", "jsm", "jsx",
                 "ts", "java", "kt", "idl", "ipdl", "ipdlh", "webidl", "css", "glsl", "go",
                 "proto", "swift", "cs"}
CLIKE = {"cpp", "cc", "c", "h", "hpp", "mm", "m", "rs", "js", "mjs", "jsm", "jsx", "ts",
         "java", "kt", "idl", "ipdl", "ipdlh", "webidl", "go", "swift", "cs"}
BUILDISH = {"build", "toml", "configure"}
IDL = {"idl", "webidl", "ipdl", "ipdlh"}
HEADERS = {"h", "hpp", "idl"}


@dataclass(frozen=True)
class Hook:
    """One added line of a hooks.patch in a Mozilla file (or one rewrite pair, or a deletion).

    folder, file, function, form, line, removed are the stable part.
    function: the hunk's section header (git's host function); line: the added text without trailing
    whitespace ('' for a deletion); removed: the Mozilla line this one rewrites ('' for a pure addition;
    for a rewrite of unequal sizes the removed lines joined by a newline, on the first hook of the block).
    kind: add | rewrite | delete | file (a whole file deleted or replaced); placement: the position
    class (function_top, mid_function, before_return, end_of_block, list_entry, include_block,
    build_file, file_scope, other, unknown); run / run_index: the length of the run of consecutive
    added lines this line belongs to, and its place in it; marker: the folder named by the marker, or None."""
    folder: str
    file: str
    function: str
    form: str
    line: str
    removed: str = ""
    kind: str = "add"
    placement: str = "unknown"
    run: int = 1
    run_index: int = 0
    marker: str | None = None
    hunk: int = 0


@dataclass(frozen=True)
class Rewrite:
    """port-06: one block of a hunk that removes Mozilla lines (a rewrite, or a deletion when `add` is empty).
    rem / add: the removed lines and the non-blank added lines of the block; hunk_added: every added line of the git hunk
    (a `skip` keeps Mozilla's text among them); is_form: it is one of the rewriting forms (REWRITE_FORMS); hooks: the
    Hook of each added line (the one of a deletion)."""
    folder: str
    file: str
    hunk: int
    function: str
    rem: tuple
    add: tuple
    hunk_added: tuple
    is_form: bool
    hooks: tuple


@dataclass(frozen=True)
class Violation:
    rule: str
    folder: str
    file: str
    function: str
    text: str
    key: str
    detail: str = ""       # the fact the rule names (the called function of C10, the test of T3), not a sentence
    ids: tuple = ()        # the identity (hook_identity) of every hook the violation concerns: a declared exception looks here
    failure: Failure | None = field(default=None, compare=False)    # the message, when the rule that judged it built it whole (C12..C15, C18)


# --------------------------------------------------------------------------- the messages (repo-04)
def hook_where(folder: str, file: str, function: str = "") -> str:
    """Where a hook is: the folder's hooks.patch, the Mozilla file and the host function."""
    return "%s/hooks.patch, %s%s" % (folder, file, ", " + _squeeze(function) if function and function.strip() else "")


def rule_failure(rule_id: str, where: str, what: str, fix: str) -> Failure:
    """A failure of the rule `rule_id` of RULES: its decision is the rule's own (data, so it is built by Failure, which refuses a
    decision with no file; tools/tests/test_failure_messages.py reads only a literal in a call of fail())."""
    return Failure(where, what, fix, RULES[rule_id].decision)


def rule_fix(rule_id: str, folder: str = "<folder>", file: str = "<file>", detail: str = "") -> str:
    """The fix template of a rule, filled in."""
    return RULES[rule_id].fix.format(folder=folder, file=file, detail=detail)


def violation_failure(v: Violation) -> Failure:
    """The one message of a violation: where the hook is, what is broken (the rule's text, the fact it names, the hook line whole),
    the fix of the rule, the decision the rule belongs to. A violation whose rule built its message whole (C12..C15, C18) carries it."""
    if v.failure is not None:
        return v.failure
    rule = RULES[v.rule]
    named = ("; " + rule.shows.format(detail=v.detail)) if rule.shows and v.detail else (("; " + v.detail) if v.detail else "")
    what = "%s: %s%s; the hook is `%s`" % (v.rule, rule.text, named, _squeeze(v.text))
    return rule_failure(v.rule, hook_where(v.folder, v.file, v.function), what, rule_fix(v.rule, v.folder, v.file, v.detail))


# --------------------------------------------------------------------------- reading a hooks.patch
def file_type_of(path: str) -> str:
    base = path.rsplit("/", 1)[-1]
    if base == "moz.build" or base.endswith(".mozbuild"):
        return "build"
    if "." in base.lstrip("."):
        return base.rsplit(".", 1)[-1].lower()
    return base.lstrip(".").lower() or "none"


def _split_diff_header(s: str):
    if not s.startswith("a/"):
        return s, s
    rest = s[2:]
    for i in range(len(rest)):
        if rest.startswith(" b/", i) and rest[:i] == rest[i + 3:]:
            return rest[:i], rest[:i]
    i = rest.find(" b/")
    return rest[:i], rest[i + 3:]


def parse_patch(text: str) -> list:
    """-> [dict(file, status, hunks=[dict(old_start, old_len, new_start, new_len, section, lines)])];
    lines are (tag, text) with tag in ' ', '+', '-'; a trailing carriage return is dropped."""
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    files, cur, i, n = [], None, 0, len(lines)
    while i < n:
        ln = lines[i]
        if ln.startswith("diff --git "):
            _, b = _split_diff_header(ln[len("diff --git "):])
            cur = {"file": b, "status": "modified", "hunks": []}
            files.append(cur)
            i += 1
            continue
        if cur is not None and not cur["hunks"]:
            if ln.startswith("new file mode"):
                cur["status"] = "new"
            elif ln.startswith("deleted file mode"):
                cur["status"] = "deleted"
        m = HUNK_RE.match(ln) if cur is not None else None
        if not m:
            i += 1
            continue
        old_len = 1 if m.group(2) is None else int(m.group(2))
        new_len = 1 if m.group(4) is None else int(m.group(4))
        h = {"old_start": int(m.group(1)), "old_len": old_len, "new_start": int(m.group(3)),
             "new_len": new_len, "section": m.group(5).strip(), "lines": []}
        i += 1
        ro, rn = old_len, new_len
        while (ro > 0 or rn > 0) and i < n:
            l = lines[i]
            tag = l[:1]
            if tag == "\\":
                i += 1
                continue
            if tag == "+":
                rn -= 1
            elif tag == "-":
                ro -= 1
            elif tag == " " or l == "":
                ro -= 1
                rn -= 1
                tag = " "
            else:
                break
            h["lines"].append((tag, l[1:].rstrip("\r")))
            i += 1
        while i < n and lines[i].startswith("\\"):
            i += 1
        cur["hunks"].append(h)
    return files


# --------------------------------------------------------------------------- shapes of lines
INCLUDE_RES = [re.compile(p) for p in (
    r"^\s*#\s*(include|import)\b", r"^\s*import\b", r"^\s*from\s+\S+\s+import\b",
    r"^\s*use\s+[\w:{]", r"^\s*(extern\s+crate|mod)\s+\w",
    r"^\s*(const|let|var)\s+.*=\s*(ChromeUtils\.(importESModule|import)|require)\(")]
PP_COND = re.compile(r"^\s*#\s*(if|ifdef|ifndef|else|elif|endif)\b")
DOC_TYPES = {"md", "rst", "txt"}
PP_FILE_TYPES = {"js", "json", "inc"}       # G50: preprocessed pref files and JSON, where a trailing comment is impossible
PP_DIRECTIVE = re.compile(r"^\s*#\s*(include|if|ifdef|ifndef|else|elif|endif|define|undef|filter|expand)\b")
CONTROL = re.compile(r"^(\}\s*)?(if|else|for|while|switch|do|try|catch|namespace|struct|class|enum|union|extern|case|default)\b")
OPENERS = ("//", "/*", "<!--", "#", ";")
CLOSERS = ("", "*/", "-->")
OURS = r"(?:Stealth|stealth_)"        # the name of a function or type of ours: Stealth<What>, stealth_<what>
STEALTH_NAME = re.compile(r"^(?:nr_)?" + OURS + r"\w*")
STEALTH_NAME_JS = re.compile(r"^(?:Stealth|stealth_|stealth(?=[A-Z]))\w*")      # G66: JavaScript names a function stealth<What>
CALL = re.compile(r"((?:[A-Za-z_]\w*(?:::|\.|->))*[A-Za-z_]\w*)\s*\(")
KEYWORDS = {"if", "while", "for", "switch", "return", "sizeof", "catch", "else", "do"}
BUILD_ADD = re.compile(r"^[A-Za-z_][\w.\[\]\"']*\s*\+=\s*\[.*\]$")
GUARD_C = re.compile(r"^if\s*\(.*\)\s*(?:return\b[^;{}]*|goto\s+\w+);$")        # a guard: a call in its condition; it may leave by goto (G67)
GUARD_JS = re.compile(r"^if\s*\(.*\)\s*\{\s*return\b[^;{}]*;\s*\}$")       # G66: the guard of JavaScript, a block holding only the return
JS_TYPES = {"js", "mjs", "jsm", "jsx", "ts"}
GUARD_PY = re.compile(r"^if\s+.*:\s*return\b.*$")
NOTICE = re.compile(r"^([\w:.\->]+)\s*\(.*\)\s*;?$")
BLOCK_CONTINUATION = re.compile(r"^\*(\s|$)")      # ` * text` inside a block comment; `*aSurface = x;` is code
STEALTH_CALL = re.compile(r"(?:[A-Za-z_]\w*::)*(?:nr_stealth_|" + OURS + r")\w*\s*\(")
STEALTH_CHAIN = re.compile(r"(?:[A-Za-z_]\w*::)*(?:nr_stealth_|" + OURS + r")\w*")
IDENT = re.compile(r"^[A-Za-z_]\w*$")
FORWARD_DECL = re.compile(r"^(?:class|struct)\s+\w+\s*;$|^namespace\s+\w+\s*\{\s*(?:class|struct)\s+\w+\s*;\s*\}$")      # G40, also inside one namespace on one line
# G64: registrations of ours outside C++ includes. A file of ours is named stealth (a build file, a test) or STEALTH_ (a doc).
BUILD_INCLUDE_OURS = re.compile(r"""^include\(\s*["'](?:[^"'\n]*/)?[Ss]tealth[^"'/\n]*\.(?:mozbuild|build)["']\s*\)$""")
TEST_MANIFEST_OURS = re.compile(r"""^\[\s*["'][^"'\]\n]*stealth[^"'\]\n]*["']\s*\]$""", re.I)
RUST_MOD_OURS = re.compile(r"^(?:#\[(?:[^\[\]\n]|\[[^\[\]\n]*\])*\]\s*)*(?:pub(?:\([^)]*\))?\s+)?mod\s+stealth_\w+\s*;$")
DOC_IMPORT_OURS = re.compile(r"^(?:@STEALTH_\w+\.md|\[[^\]\n]+\]\((?:\./)?STEALTH_\w+\.md\))$")
# G60: a local of a Stealth-named type built by its arguments; G61: a variable passed through one call of ours and assigned back;
# G65: a data member of ours, a one-line accessor of ours, a Rust field of ours.
SCOPE_LOCAL = re.compile(r"^(?:const\s+)?(?:[A-Za-z_]\w*::)*Stealth\w*(?:<[^;()]*>)?\s+[A-Za-z_]\w*\s*(\(.*\))\s*;$")
REWIRE_LHS = re.compile(r"^([A-Za-z_]\w*)\s*=\s*")
# Rust (G61): `let x = stealth_f(x);` shadows an immutable variable; the qualifiers are modules of ours or crate/super/self, no turbofish, no `mut`, no type
REWIRE_RUST = re.compile(r"^let\s+(?P<x>[A-Za-z_]\w*)\s*=\s*(?:(?:stealth_\w*|crate|super|self)::)*stealth_\w+\s*(?P<args>\(\s*(?P=x)\s*\))\s*;$")
DATA_MEMBER = re.compile(r"^(?:(?:static|mutable|const|constexpr|inline)\s+)*(?P<type>[A-Za-z_][\w:]*(?:<[^;=()]*>)?(?:\s*[*&]+\s*|\s+))"
                         r"(?P<name>[A-Za-z_]\w*)\s*(?:=\s*(?P<init>.+?)|(?P<braced>\{[^{}]*\}))?;$")
OUR_MEMBER_NAME = re.compile(r"^(?:[ms]?Stealth\w*|stealth(?:_|(?=[A-Z]))\w*)$")
MOZILLA_MEMBER_NAME = re.compile(r"^(?:m|s)[A-Z]")
ACCESSOR_OURS = re.compile(r"^(?:(?:static|inline|virtual|constexpr)\s+)*[\w:<>,]+(?:\s*[*&]+\s*|\s+)(?:[A-Za-z_]\w*::)*" + OURS + r"\w*\s*\(\s*\)\s*(?:const\s*)?"
                           r"\{\s*return\s+[A-Za-z_]\w*(?:(?:->|\.|::)[A-Za-z_]\w*)*\s*;\s*\}$")
# Rust: a tuple or struct pattern given exactly one call of ours: `let` and the pattern are no call. Any other `let (` line reads as before.
RUST_DESTRUCTURE = re.compile(r"^let\s+(?:\([^=;]*\)|(?:[A-Za-z_]\w*::)*[A-Z]\w*\s*\{[^=;]*\})\s*=(?!=)\s*(?P<call>.+?)\s*;$")
RUST_FIELD = re.compile(r"^(stealth_\w+)\s*:\s*\S.*,$")
PARAMETER_ATTRIBUTES = {"NeedsSubjectPrincipal", "NeedsCallerType"}     # G62: the WebIDL extended attributes that make the binding add a parameter
OWN_DECL = re.compile(r"^(?:[\w:<>,\[\]]+[\s*&]+)+(?:[A-Za-z_]\w*::)*(?:nr_stealth_|Stealth|stealth_)\w*\s*\([^;{}]*\)\s*(?:const\s*)?;$")
SHADOW = re.compile(r"^(?:const\s+)?(?:auto|[\w:<>,*]+)\s*&?\s*[A-Za-z_]\w*\s*=\s*(?:[A-Za-z_]\w*::)*(?:nr_stealth_|Stealth|stealth_)\w*\s*;$")
CONST_LINE = re.compile(r"^\s*const\s")
NUMBERED = re.compile(r"(=\s*(0x[0-9a-fA-F]+|\d+)\s*;)|(1\s*<<\s*\d+)")


def norm(t: str) -> str:
    return re.sub(r"\s+", "", t)


def _squeeze(t: str) -> str:
    return re.sub(r"\s+", " ", t.strip())


def is_comment_line(t: str, ft: str) -> bool:
    s = t.strip()
    if not s:
        return False
    if s.startswith(("//", "/*", "*/")) or (ft in SLASH_COMMENT and BLOCK_CONTINUATION.match(s)):
        return True
    if ft in HASH_COMMENT and s.startswith("#"):
        return True
    if s.startswith("<!--"):
        return True
    if ft == "in" and s.startswith(";"):
        return True
    return False


def is_include(t: str) -> bool:
    return any(r.match(t) for r in INCLUDE_RES)


def indent_of(t: str) -> int:
    return len(t) - len(t.lstrip(" \t"))


def list_item(s: str) -> bool:
    return bool(re.match(r"""^["'][^"']*["'],?\s*(#.*)?$""", s)) or s.endswith(",")


def marker_split(line: str):
    """-> (code, marker_folder or None, extra): the line without its marker comment, the folder the
    marker names, and the text of the comment beyond the marker (before or after it)."""
    m = MARKER_RE.search(line)
    if not m:
        return line.strip(), None, ""
    pre, post = line[:m.start()].rstrip(), line[m.end():].strip()
    extra = ""
    opener = next((o for o in OPENERS if pre.endswith(o)), None)
    if opener:
        code = pre[:-len(opener)].rstrip()
    else:
        # text between the comment opener and the marker: `// note STEALTH-HOOK(x)`
        k = max((pre.rfind(o) for o in OPENERS), default=-1)
        if k >= 0:
            code, extra = pre[:k].rstrip(), pre[k:]
        else:
            code, extra = pre, pre
    cont = re.fullmatch(r"(?:\*/)?\s*\\", post) if opener == "/*" else None
    if cont:       # G2: the marker as a block comment before the backslash of a macro line is the marker on the line
        return (code.strip() + " \\"), m.group(1), extra
    if post not in CLOSERS:
        extra = (extra + " " + post).strip()
    return code.strip(), m.group(1), extra


def calls(code: str) -> list:
    bound = RUST_DESTRUCTURE.match(code)
    if bound and _whole_call(bound.group("call")):
        code = bound.group("call")
    return [c for c in CALL.findall(code) if c.rsplit("::", 1)[-1] not in KEYWORDS and c not in KEYWORDS]


def is_stealth_chain(chain: str, ft: str = "") -> bool:
    """`StealthX`, `Class::StealthX`, `ns::Class::StealthX`, `obj->StealthX`: some segment is Stealth-named (in a JavaScript file `stealthX` too)."""
    named = STEALTH_NAME_JS if ft in JS_TYPES else STEALTH_NAME
    return any(named.match(seg) for seg in re.split(r"::|\.|->", chain))


MOZILLA_CALLS = {"MOZ_RELEASE_ASSERT", "ABORT", "NS_ENSURE_SUCCESS", "Services.prefs.getBoolPref",
                 "ChromeUtils.importESModule"}
# A preference declared in a JavaScript preference file: `pref` is Mozilla's declaration, and the whole line is its call.
PREF_DECLARATION = re.compile(r'^\s*pref\("[\w.\-]+",')
KNOWN_NAMES_FILE = Path(__file__).with_name("hook-names.json")
_known_names = None


def known_names() -> set:
    """G41: the called names of the hooks that existed when the rule came (tools/hook-names.json, written once by
    write_known_names): a function that exists keeps its name, only a new one must be Stealth-named. A name is known
    whole (`nsContentUtils::SessionSystemLocales`) or by its last segment."""
    global _known_names
    if _known_names is None:
        names = json.loads(KNOWN_NAMES_FILE.read_text(encoding="utf-8")) if KNOWN_NAMES_FILE.is_file() else []
        _known_names = set(names) | {re.split(r"::|\.|->", n)[-1] for n in names}
    return _known_names


def is_known_name(chain: str) -> bool:
    names = known_names()
    return chain in names or re.split(r"::|\.|->", chain)[-1] in names


_our_call_re = None


def our_calls(code: str):
    """G41: the calls of `code` to a function of ours, Stealth-named (G29) or an existing one listed in hook-names.json."""
    global _our_call_re
    if _our_call_re is None:
        names = sorted((re.escape(n) for n in known_names() if re.fullmatch(r"\w+", n)), key=len, reverse=True)
        known = (r"|(?:[A-Za-z_]\w*::)*(?<!\w)(?:%s)\s*\(" % "|".join(names)) if names else ""
        _our_call_re = re.compile(STEALTH_CALL.pattern + known)
    return _our_call_re.finditer(code)


def write_known_names(root) -> list:
    """Writes tools/hook-names.json: the non-Stealth names called by the hooks of the series now (the C10 details).
    Run once (G41); a new function is not added to it, it is named Stealth<What>."""
    global _known_names, _our_call_re
    _our_call_re = None
    names = sorted({v.detail for v in _analyse(root)[1] if v.rule == "C10"})
    KNOWN_NAMES_FILE.write_text(json.dumps(names, indent=1, ensure_ascii=False) + "\n", encoding="utf-8", newline="")
    _known_names = None
    return names


def _strip_literals(code: str) -> str:
    code = re.sub(r'"(?:\\.|[^"\\])*"', '""', code)
    return re.sub(r"'(?:\\.|[^'\\])*'", "''", code)


def has_logic(code: str, ft: str) -> bool:
    s = _strip_literals(code).replace("->", ".")
    if "&&" in s or "||" in s or "?" in s.replace("?.", "."):
        return True
    if re.search(r"\s[-+*/%]\s", s) or "<<" in s:
        return True
    if ft == "py" and re.search(r"\b(and|or)\b", s):
        return True
    return False


# --------------------------------------------------------------------------- position of a change
def classify(ft: str, section: str, lines: list):
    """-> (placement, at_block_end) for the changed lines of `lines` (a block with its context)."""
    tags = [t for t, _ in lines]
    idx = [k for k, t in enumerate(tags) if t != " "]
    first, last = idx[0], idx[-1]
    prev = ""
    for k in range(first - 1, -1, -1):
        if lines[k][1].strip():
            prev = lines[k][1].strip()
            break
    nxt = ""
    for k in range(last + 1, len(lines)):
        if lines[k][1].strip():
            nxt = lines[k][1].strip()
            break
    eof = len(lines) - 1 - last < 3
    added = [x for t, x in lines if t == "+"]
    removed = [x for t, x in lines if t == "-"]
    code = [x for x in added if x.strip() and not is_comment_line(x, ft)]
    if not code:
        code = [x for x in added if x.strip()]
    if not code:
        code = [x for x in removed if x.strip() and not is_comment_line(x, ft)] or [x for x in removed if x.strip()]
    if not code:
        return "unknown", False
    cs = [x.strip() for x in code]
    closing = nxt.startswith(("}", "]", ")"))
    at_end = (closing or eof) and ft not in DOC_TYPES      # a Markdown line is not the last line of a block
    if ft in BUILDISH:
        if (list_item(cs[-1]) and (list_item(prev) or list_item(nxt) or prev.endswith(("[", "(")))) or \
           (list_item(prev) and nxt.startswith(("]", ")"))):
            return "list_entry", at_end
        return "build_file", at_end
    if any(is_include(x) for x in code) and all(is_include(x) or PP_COND.match(x) for x in code):
        return "include_block", at_end
    if ft in ("yaml", "yml"):
        if cs[0].startswith("-") or prev.startswith("-"):
            return "list_entry", at_end
        return "other", at_end
    if ft not in CLIKE and ft != "py":
        return "other", at_end
    ends_comma = cs[-1].endswith(",")
    pc, nc = prev.endswith(","), nxt.endswith(",")
    opener_list = prev.endswith(("{", "[", "(")) and (("=" in prev) or prev.startswith(("enum", "static", "const")) or prev.endswith(("[", "(")))
    if ft != "py" and ((ends_comma and (pc or nc or opener_list)) or (pc and closing)):
        return "list_entry", at_end
    if ft == "py":
        if re.match(r"^(async\s+)?def\s.*:$", prev):
            return "function_top", at_end
    elif prev.endswith("{") and not CONTROL.match(prev) and ")" in prev and "= {" not in prev and "={" not in prev:
        return "function_top", at_end
    if re.match(r"^return\b", nxt):
        return "before_return", at_end
    if at_end:
        return "end_of_block", at_end
    mind = min(indent_of(x) for x in code)
    if mind == 0:
        return "file_scope", at_end
    if ft in IDL:
        return "other", at_end
    if ft in ("h", "hpp"):
        return ("mid_function" if mind >= 4 else "other"), at_end
    if ft in ("cpp", "cc", "mm", "c", "m"):
        return "mid_function", at_end
    if "(" in section or (mind >= 2 and re.search(r"[;)]$", prev)):
        return "mid_function", at_end
    return "unknown", at_end


# --------------------------------------------------------------------------- form of a line
def _mozilla_expression(removed: str, code: str):
    """The part of `code` that is Mozilla's removed line (whitespace-insensitive) and what is left of
    `code` without it, or None if Mozilla's expression is not in `code` unchanged."""
    r = removed.strip()
    variants = [r, r.rstrip(";").strip()]
    if r.startswith("return "):
        variants.append(r[len("return "):].rstrip(";").strip())
    for v in variants:
        if not v:
            continue
        pat = r"\s*".join(re.escape(tok) for tok in v.split())
        m = re.search(pat, code)
        if m:
            return v, code[:m.start()] + " " + code[m.end():]
    return None


TOKEN = re.compile(r"""\s*("(?:\\.|[^"\\])*"(?:_\w+)?|'(?:\\.|[^'\\])*'|\w+|\S)""")
LITERAL = re.compile(r"""^("|'|\d|true$|false$|nullptr$|null$|None$|True$|False$)""")


def _value_change(removed: str, code: str) -> bool:
    """True if `code` is `removed` with only literals (numbers, strings, true/false) changed."""
    def toks(t):
        return TOKEN.findall(re.sub(r"\s(//|#)\s.*$", "", t.strip()))
    r, c = toks(removed), toks(code)
    return len(r) == len(c) and any(x != y for x, y in zip(r, c)) and \
        all(x == y or (LITERAL.match(x) and LITERAL.match(y)) for x, y in zip(r, c))


def _toks(t: str) -> list:
    return TOKEN.findall(re.sub(r"\s(//|#)\s.*$", "", t.strip()))


LITERAL_AT = {'"': re.compile(r'"(?:\\.|[^"\\])*"'), "'": re.compile(r"'(?:\\.|[^'\\])*'")}


def _close_paren(code: str, o: int) -> int:
    """The index of the `)` that closes the `(` at code[o], or -1; string and character literals are skipped."""
    depth, i, n = 0, o, len(code)
    while i < n:
        ch = code[i]
        if ch in LITERAL_AT:
            m = LITERAL_AT[ch].match(code, i)
            if m:
                i = m.end()
                continue
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
            if depth == 0:
                return i if ch == ")" else -1
        i += 1
    return -1


def _arg_starts(code: str, lo: int, hi: int) -> list:
    """The start index of every top-level argument of code[lo:hi] (split at the commas outside brackets and literals)."""
    starts, depth, i = [lo], 0, lo
    while i < hi:
        ch = code[i]
        if ch in LITERAL_AT:
            m = LITERAL_AT[ch].match(code, i)
            if m:
                i = m.end()
                continue
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            starts.append(i + 1)
        i += 1
    return starts


def _wrapped_subexpression(removed: str, code: str):
    """Wrap-expression of a sub-expression: removing our call `StealthX(` / `Ns::StealthX(` / `nr_stealth_x(`, its
    matching `)` and the extra leading arguments inside it (`this, `, parameters) from `code` gives back Mozilla's
    removed line, token for token. -> our call with its extra arguments (what the logic and name rules look at), or None."""
    want = _toks(removed)
    if not want:
        return None
    for m in our_calls(code):
        o = m.end() - 1
        c = _close_paren(code, o)
        if c < 0:
            continue
        for start in _arg_starts(code, o + 1, c):
            if _toks(code[:m.start()] + " " + code[start:c] + " " + code[c + 1:]) == want:
                return code[m.start():o + 1] + code[o + 1:start].rstrip() + ")"
    return None


def _one_identifier_differs(removed: str, code: str):
    """(index, old, new, code tokens) if the two lines have the same tokens but for one identifier, else None."""
    r, c = _toks(removed), _toks(code)
    if len(r) != len(c):
        return None
    diff = [i for i, (x, y) in enumerate(zip(r, c)) if x != y]
    if len(diff) != 1:
        return None
    i = diff[0]
    return (i, r[i], c[i], c) if IDENT.match(r[i]) and IDENT.match(c[i]) else None


def _added_argument(removed: str, code: str):
    """G9: the Stealth name if our line is Mozilla's with exactly one argument of ours, a Stealth call, added to one of
    its calls (first, last or only argument), else None."""
    want = _toks(removed)
    if not want:
        return None
    for m in our_calls(code):
        o = m.end() - 1
        c = _close_paren(code, o)
        if c < 0 or has_logic(code[m.start():c + 1], "cpp"):
            continue
        before, after = code[:m.start()].rstrip(), code[c + 1:].lstrip()
        options = []
        if before.endswith(","):
            options.append((before[:-1], after))              # ..., Stealth(...))
        if after.startswith(","):
            options.append((before, after[1:]))               # (Stealth(...), ...
        if before.endswith("(") and after.startswith(")"):
            options.append((before, after))                   # (Stealth(...))
        for left, right in options:
            if _toks(left + " " + right) == want:
                return m.group(0)[:-1].rstrip()
    return None


def renamed_identifier(removed: str, code: str):
    """G1/G2: the new name if the only token difference between Mozilla's line and ours is one identifier extended by
    a suffix and it is a function or macro (a `(` follows it, or the suffix is `_Mozilla`/`_MOZILLA`), else None."""
    removed = re.sub(r"^(?:(?:static|inline)\s+)+", "", removed.strip())     # a definition made visible to our file
    code = re.sub(r"^(?:(?:static|inline)\s+)+", "", code.strip())
    got = _one_identifier_differs(removed, code)
    if not got:
        return None
    i, old, new, c = got
    if not (new.startswith(old) and len(new) > len(old)):
        return None
    if (i + 1 < len(c) and c[i + 1] == "(") or new.endswith(("_Mozilla", "_MOZILLA")):
        return new
    return None


def called_replacement(removed: str, code: str):
    """G29: the Stealth name if our line is Mozilla's with exactly one called identifier `Foo` replaced by a Stealth-named
    one (`StealthFoo`, `Ns::StealthFoo`, `nr_stealth_foo`), same arguments, else None."""
    r, c = _toks(removed), _toks(code)
    i = 0
    while i < min(len(r), len(c)) and r[i] == c[i]:
        i += 1
    j = 0
    while j < min(len(r), len(c)) - i and r[len(r) - 1 - j] == c[len(c) - 1 - j]:
        j += 1
    mr, mc = r[i:len(r) - j], c[i:len(c) - j]
    if len(mr) != 1 or not IDENT.match(mr[0]) or not mc or not IDENT.match(mc[-1]):
        return None
    if i + 1 >= len(r) or r[i + 1] != "(" or i + len(mc) >= len(c) or c[i + len(mc)] != "(":
        return None
    name = "".join(mc)
    if STEALTH_CHAIN.fullmatch(name) or is_known_name(name):
        return name
    return None


def _namespace_chain(chain: str) -> bool:
    """A name qualified by namespaces only (`A::B::Foo`), not a member of an object (`x.Foo`, `p->Foo`)."""
    return "." not in chain and "->" not in chain


def namespace_replacement(removed: str, code: str):
    """G29, the qualifier may change: our line is Mozilla's with the qualified called name `JS::Foo` replaced by a name of ours
    whose LAST component is Stealth-named (`mozilla::StealthFoo`, `StealthFoo`, `mozilla::stealth::StealthFoo`), the arguments and
    the rest of the line Mozilla's, unchanged. A receiver (`x.Foo(`, `p->Foo(`) is never dropped. -> our chain or None."""
    want = removed.strip()
    for rm in CALL.finditer(want):
        r_chain = rm.group(1)
        if not _namespace_chain(r_chain) or r_chain.rsplit("::", 1)[-1] in KEYWORDS or STEALTH_NAME.match(r_chain.rsplit("::", 1)[-1]):
            continue
        for cm in CALL.finditer(code):
            c_chain = cm.group(1)
            if not _namespace_chain(c_chain) or not STEALTH_NAME.match(c_chain.rsplit("::", 1)[-1]):
                continue
            if _toks(code[:cm.start(1)]) == _toks(want[:rm.start(1)]) and _toks(code[cm.end(1):]) == _toks(want[rm.end(1):]):
                return c_chain
    return None


def called_with_plain_arguments(removed: str, code: str):
    """G29 + G9: the Stealth chain if our line is Mozilla's with the called function replaced by a Stealth-named one of the
    same qualifier and exactly one plain argument of ours (`this`, a member or a parameter) added before or after
    Mozilla's arguments, which stay as they are and in order; the rest of the line identical. Else None."""
    want = removed.strip()
    for rm in CALL.finditer(want):
        r_chain = rm.group(1)
        r_name = re.split(r"::|\.|->", r_chain)[-1]
        ro = rm.end() - 1
        rc = _close_paren(want, ro)
        if rc < 0 or r_name in KEYWORDS or STEALTH_NAME.match(r_name):
            continue
        r_args = _args(want, ro + 1, rc)
        r_prefix = r_chain[:len(r_chain) - len(r_name)]
        for cm in CALL.finditer(code):
            c_chain = cm.group(1)
            c_name = re.split(r"::|\.|->", c_chain)[-1]
            co = cm.end() - 1
            cc = _close_paren(code, co)
            if cc < 0 or not (STEALTH_NAME.match(c_name) or is_known_name(c_name)):
                continue
            # the qualifier is Mozilla's, or it changes to ours (the new last component is Stealth-named): never a receiver
            if c_chain[:len(c_chain) - len(c_name)] != r_prefix and not (
                    STEALTH_NAME.match(c_name) and _namespace_chain(r_chain) and _namespace_chain(c_chain)):
                continue
            if _toks(code[:cm.start()]) != _toks(want[:rm.start()]) or _toks(code[cc + 1:]) != _toks(want[rc + 1:]):
                continue
            c_args = _args(code, co + 1, cc)
            m = len(r_args)
            for k in range(0, len(c_args) - m + 1):
                if [_toks(a) for a in c_args[k:k + m]] != [_toks(a) for a in r_args]:
                    continue
                extra = c_args[:k] + c_args[k + m:]
                if len(extra) == 1 and SIMPLE_ARG.match(extra[0]):
                    return c_chain
    return None


SIMPLE_ARG = re.compile(r"^(?:this|[A-Za-z_]\w*(?:(?:->|\.|::)[A-Za-z_]\w*)*)$")


def _args(code: str, lo: int, hi: int) -> list:
    """The top-level arguments of code[lo:hi], stripped ([] for an empty list)."""
    if not code[lo:hi].strip():
        return []
    starts = _arg_starts(code, lo, hi) + [hi + 1]
    return [code[a:b - 1].strip() for a, b in zip(starts, starts[1:])]


def added_leading_argument(removed: str, code: str) -> bool:
    """G9 on one physical line of a call that spans several: Mozilla's line closes or continues the argument list
    (`aLastModified);`), ours is the same with one plain argument of ours in front (`this, aLastModified);`)."""
    r = removed.strip()
    if not r or (r.count(")") <= r.count("(") and not r.endswith(",")):
        return False
    m = re.match(r"^(this|[A-Za-z_]\w*)\s*,\s*(.+)$", code.strip())
    return bool(m) and _toks(m.group(2)) == _toks(r)


MACRO_VALUE = re.compile(r"^[A-Z][A-Z0-9_]*$")
OUR_MACRO = re.compile(r"^STEALTH_[A-Z0-9_]+$")


def declared_by_macro(removed: str, code: str) -> bool:
    """A value of Mozilla's given by a macro of ours: one token of the line, a macro of Mozilla's or a literal, replaced
    one for one by a STEALTH_ macro, the rest of the line identical."""
    r, c = _toks(removed), _toks(code)
    diff = [(x, y) for x, y in zip(r, c) if x != y]
    return len(r) == len(c) and len(diff) == 1 and bool(MACRO_VALUE.match(diff[0][0]) or LITERAL.match(diff[0][0])) and bool(OUR_MACRO.match(diff[0][1]))


def own_registration(ft: str, base: str, code: str) -> bool:
    """G64: a line of a build file, a test manifest, a Rust file or a Markdown file that registers a file of ours."""
    if ft == "build":
        return bool(BUILD_INCLUDE_OURS.match(code))
    if ft == "toml":
        return bool(TEST_MANIFEST_OURS.match(code))
    if ft == "rs":
        return bool(RUST_MOD_OURS.match(code))
    return ft == "md" and bool(DOC_IMPORT_OURS.match(code))


def _whole_call(text: str):
    """The argument list `(...)` of `text` when `text` is exactly one call of ours (`StealthX(...)`, `ns::StealthX(...)`), else None."""
    m = STEALTH_CALL.match(text)
    if not m:
        return None
    o = m.end() - 1
    return text[o:] if _close_paren(text, o) == len(text) - 1 else None


def scope_arguments(ft: str, code: str):
    """G60: the argument list of a line that is one local of a Stealth-named type built by its arguments (`StealthXScope s(this, aArg);`), else None."""
    m = SCOPE_LOCAL.match(code) if ft in C_FAMILY else None
    return m.group(1) if m and _close_paren(m.group(1), 0) == len(m.group(1)) - 1 else None


def rewire_arguments(code: str, ft: str = ""):
    """G61: the argument list of a line `x = StealthF(..., x, ...);` (the `;` may be absent: Python), a variable assigned the result of one
    call of ours that takes the variable itself, else None. In Rust (`ft == "rs"`) the line is exactly `let x = stealth_f(x);`: the `let`
    binding is not mutable and the new one shadows it; the one argument is the variable, the call is ours (`stealth_` last component, qualifiers
    `stealth_*`, `crate`, `super` or `self`, no turbofish); `let mut`, a type, another argument or more than the call is none."""
    if ft == "rs" and re.match(r"let\s", code):
        m = REWIRE_RUST.match(code)
        return m.group("args") if m else None
    m = REWIRE_LHS.match(code)
    if not m:
        return None
    rest = code[m.end():].rstrip()
    args = _whole_call(rest[:-1].rstrip() if rest.endswith(";") else rest)
    if args is None or not re.search(r"(?<![\w.>:])%s(?!\w)" % re.escape(m.group(1)), args):
        return None
    return args


def member_of_ours(ft: str, code: str, fields=()) -> bool:
    """G65: a data member of a Stealth type or named for ours whose initializer, if any, is only a call of ours; a Rust field of ours that has
    its initializer in the file (`fields`: the names that occur twice); a one-line accessor of ours in a header."""
    if ft == "rs":
        m = RUST_FIELD.match(code)
        return bool(m) and m.group(1) in fields
    if ft not in C_FAMILY:
        return False
    if ft in ("h", "hpp") and ACCESSOR_OURS.match(code):
        return True
    m = DATA_MEMBER.match(code)
    if not m:
        return False
    name, init = m.group("name"), m.group("init")
    our_type = any(STEALTH_NAME.match(seg) for seg in re.split(r"::|[<>,\s*&]", m.group("type")) if seg)
    if m.group("braced") and not our_type:      # braces call the constructor of the type: it must be ours, the name is not enough
        return False
    ours = OUR_MEMBER_NAME.match(name) or our_type
    return bool(ours) and (ft in HEADERS or bool(MOZILLA_MEMBER_NAME.match(name))) and (init is None or _whole_call(init.strip()) is not None)


def line_form(ft: str, base: str, code: str, removed: str, kind: str, placement: str, pair: bool, renames=(), value_pair: bool = False,
              fields=()):
    """-> (form, remainder): the form of one added code line. remainder: for wrap-expression, the
    line without Mozilla's expression (what the logic and name rules look at), else the code.
    renames: the new names of the renames of the whole patch (G1): a one-line declaration of one is part of the wrap.
    value_pair: the rewrite is a block of as many lines as it removes (a literal changed on each: declared-value).
    fields: the Rust field names of ours that occur twice in the file (G65)."""
    if not code or is_comment_line(code, ft):
        return "unknown", code
    if kind == "rewrite":
        if "_Mozilla" in code and re.sub(r"_Mozilla\b", "", norm(code)) == norm(removed or ""):
            return "wrap-function", code
        if removed and renamed_identifier(removed, code):
            return "wrap-function", code
        if pair and removed:
            call = (called_replacement(removed, code) or namespace_replacement(removed, code) or _added_argument(removed, code)
                    or called_with_plain_arguments(removed, code))
            if call:
                return "wrap-call", call + "()"
            if added_leading_argument(removed, code):
                return "wrap-call", ""
            if declared_by_macro(removed, code):
                return "declared-value", ""
            got = _mozilla_expression(removed, code)
            if got and got[1].strip() not in ("", ";") and calls(got[1]):
                return "wrap-expression", got[1]
            sub = _wrapped_subexpression(removed, code)
            if sub:
                return "wrap-expression", sub
            if _value_change(removed, code):
                # logic is judged in the part that is ours: the values that changed, not Mozilla's own text around them
                r, c = _toks(removed), _toks(code)
                return "declared-value", " ".join(y for x, y in zip(r, c) if x != y)
        elif value_pair and removed and _value_change(removed, code):
            r, c = _toks(removed), _toks(code)
            return "declared-value", " ".join(y for x, y in zip(r, c) if x != y)
        return "unknown", code
    if is_include(code) or (ft in PP_FILE_TYPES and PP_DIRECTIVE.match(code)) or own_registration(ft, base, code):
        return "registration", code
    if ft in ("ipdl", "ipdlh", "webidl") or base in ("components.conf", "jar.mn"):
        return "registration", code
    if ft == "build":
        return ("registration" if BUILD_ADD.match(code) else "unknown"), code
    if ft in CLIKE and (FORWARD_DECL.match(code) or (placement == "file_scope" and OWN_DECL.match(code))):
        return "registration", code
    if "_Mozilla" in code and ft in HEADERS and code.rstrip().endswith(";"):
        return "wrap-function", code
    if ft in HEADERS and code.rstrip().endswith(";") and any(re.search(r"\b%s\s*\(" % re.escape(n), code) for n in renames):
        return "wrap-function", code
    if ft in CLIKE and placement == "function_top" and SHADOW.match(code):
        return "shadow", code
    args = scope_arguments(ft, code)
    if args is not None:
        return ("scope" if placement == "function_top" else "anchor"), args       # G60; the remainder is the arguments: the logic rule reads them
    args = rewire_arguments(code, ft) if ft in CLIKE or ft == "py" else None
    if args is not None:
        return "rewire", args       # G61
    guard = GUARD_PY.match(code) if ft == "py" else (GUARD_C.match(code) or (ft in JS_TYPES and GUARD_JS.match(code)))
    if guard and calls(code):
        return ("guard" if placement == "function_top" else "anchor"), code
    bound = ft == "rs" and RUST_DESTRUCTURE.match(code)        # the pattern takes the answer of one call: a notice
    if (bound and _whole_call(bound.group("call"))) or (NOTICE.match(code) and not re.match(r"^(return|else|do|goto|delete|throw|co_return)\b", code)):
        return ("notice" if placement == "function_top" else "anchor"), code
    if member_of_ours(ft, code, fields):
        m = DATA_MEMBER.match(code)
        return "member", (m and m.group("braced")) or code       # G65; of braces, the logic rule reads what is in them
    if ft in HEADERS and re.search(r"[;,]$", code) and not NOTICE.match(code):
        return "member", code
    return "unknown", code


def _is_multi_ok(ft: str, code: str) -> bool:
    return is_include(code) or (ft == "build" and bool(BUILD_ADD.match(code)))


PY_HEADER = re.compile(r"^(?:if|elif|else|for|while|with|try|except|finally|def|class)\b.*:$")
INCOMPLETE_CONTROL = re.compile(r"^(?:\}\s*)?(?:else(?:\s+if\s*\(.*\))?|if\s*\(.*\)|for\s*\(.*\)|while\s*\(.*\)|do|try)$")


def _balanced(code: str) -> bool:
    depth = 0
    for ch in _strip_literals(code):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
            if depth < 0:
                return False
    return depth == 0


def _complete(ft: str, code: str) -> bool:
    """A complete statement or declaration on one line: brackets closed, not ending on an operator, a comma or an
    opening, not a bare `if (...)` / `else` that waits for its statement."""
    c = code.strip()
    if ft == "py" and PY_HEADER.match(c):
        return _balanced(c)         # `if x > 30:` is complete: its body is the next line
    if not c or not _balanced(c) or c[-1] in ",(+-*/&|=?:\\.<":
        return False
    return not INCOMPLETE_CONTROL.match(c)


def _marker_before_directive(ft: str, run: list, codes: list) -> bool:
    """G50: in a preprocessed pref file or a JSON file a marker comment alone on the line immediately before a
    preprocessor directive line (`#include init/StealthPrefs.js`) forms one hook with it."""
    return (ft in PP_FILE_TYPES and len(run) == 2 and codes[0][0] == "" and codes[0][1] is not None and not codes[0][2]
            and bool(PP_DIRECTIVE.match(codes[1][0])) and codes[1][1] is None and run[1][0] == run[0][0] + 1)


def _own_line(ft: str, code: str, marker) -> bool:
    """A line of a run that is a hook by itself: an include / moz.build addition, or a marked complete statement."""
    return _is_multi_ok(ft, code) or (marker is not None and _complete(ft, code))


# --------------------------------------------------------------------------- the analysis
def _key(rule: str, folder: str, file: str, function: str, text: str) -> str:
    return "%s|%s|%s|%s|%s" % (rule, folder, file, _squeeze(function),
                               hashlib.sha1(_squeeze(text).encode("utf-8")).hexdigest()[:12])


def _whole_file(f: dict) -> str:
    """'deleted' or 'replaced' if the file's diff takes the Mozilla file away: its status says so,
    or one hunk from the first line with no context that removes at least 20 lines."""
    if f["status"] == "deleted":
        return "deleted"
    for h in f["hunks"]:
        lines = h["lines"]
        if (h["old_start"] <= 1 and len(f["hunks"]) == 1 and lines and all(t != " " for t, _ in lines)
                and sum(1 for t, _ in lines if t == "-") >= 20):
            return "replaced"
    return ""


def _blocks(lines: list) -> list:
    """The blocks of changed lines of a hunk: dict(rem, add, lo, hi, ns); ns: how many lines of the new
    side come before the block, so add[i] is new_side[ns + i]."""
    blocks, k, ns = [], 0, 0
    while k < len(lines):
        if lines[k][0] == " ":
            ns += 1
            k += 1
            continue
        b = {"rem": [], "add": [], "lo": k, "ns": ns}
        while k < len(lines) and lines[k][0] != " ":
            if lines[k][0] == "-":
                b["rem"].append(lines[k][1])
            else:
                b["add"].append(lines[k][1])
                ns += 1
            k += 1
        b["hi"] = k
        blocks.append(b)
    return blocks


def _runs(nonblank: list) -> list:
    """Runs of consecutive added lines: nonblank is [(index in the block's added lines, text)]."""
    runs, cur, last = [], [], None
    for i, x in nonblank:
        if cur and i != last + 1:
            runs.append(cur)
            cur = []
        cur.append((i, x))
        last = i
    if cur:
        runs.append(cur)
    return runs


def _closes_wrap(removed: str, code: str) -> bool:
    """Our line is Mozilla's closing line with exactly one more `)` (the one that closes our opened call), nothing else."""
    r, c = _toks(removed), _toks(code)
    return len(c) == len(r) + 1 and any(t == ")" and c[:k] + c[k + 1:] == r for k, t in enumerate(c))


def _wrap_roles(ft: str, hunks_blocks: list) -> dict:
    """G53: a multi-line expression wrap. One line of ours is ADDED to open our call (`StealthX(a,  // STEALTH-HOOK(f)`,
    marker on it), Mozilla's expression lines in between stay as they are (context), and only the closing line is
    rewritten: Mozilla's closing text plus our `)` and the marker. `hunks_blocks` is the list of blocks of every hunk of
    one file: the two ends may fall in two hunks (git cuts a hunk when the lines between are far apart), and they are
    paired only when they are consecutive changes of the file, so every line between them is Mozilla's, unchanged.
    -> {(hunk index, block index): "open" | "close"}. A wrap where a middle line changes (another block between the
    two, in this hunk or in one between) or where a line lacks the marker is not recognised."""
    roles = {}
    if ft not in CLIKE:
        return roles
    flat = [(hi, bi, b) for hi, blocks in enumerate(hunks_blocks) for bi, b in enumerate(blocks)]
    for i in range(len(flat) - 1):
        (ha, ba, a), (hz, bz, z) = flat[i], flat[i + 1]
        if a["rem"] or len(a["add"]) != 1 or len(z["rem"]) != 1 or len(z["add"]) != 1 or (ha, ba) in roles:
            continue
        o_code, o_mk, o_extra = marker_split(a["add"][0].rstrip())
        c_code, c_mk, c_extra = marker_split(z["add"][0].rstrip())
        if o_mk is None or c_mk is None or o_extra or c_extra or is_comment_line(a["add"][0], ft):
            continue
        m = STEALTH_CALL.match(o_code)
        if not m or _close_paren(o_code, m.end() - 1) >= 0 or not _balanced_open_one(o_code):
            continue
        if _closes_wrap(z["rem"][0], c_code):
            roles[(ha, ba)], roles[(hz, bz)] = "open", "close"
    return roles


def _balanced_open_one(code: str) -> bool:
    """The brackets of `code` leave exactly one `(` open."""
    depth = 0
    for ch in _strip_literals(code):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
    return depth == 1


def hook_identity(h: Hook) -> tuple:
    """The identity of a hook (the one of its HOOKS.json entry): file, function, kind, line, removed line."""
    return (h.file, _squeeze(h.function), h.kind, norm(h.line), norm(h.removed))


def _renames(files: list) -> set:
    """G1: the new names of every rewrite pair of the patch that is a rename (`Foo` -> `Foo_Mozilla`, `GetX` ->
    `GetXAsDrawn`): the one-line declarations of these names, added in a header, are part of the same wrap."""
    names = set()
    for f in files:
        for h in f["hunks"]:
            for b in _blocks(h["lines"]):
                add = [marker_split(x.rstrip())[0] for x in b["add"] if x.strip()]
                if b["rem"] and len(b["rem"]) == len(add):
                    for r, a in zip(b["rem"], add):
                        n = renamed_identifier(r, a)
                        if n:
                            names.add(n)
    return names


_SECTION_START = re.compile(r"^[A-Za-z_$]")


_SECTION_TYPES = ("c", "cc", "cpp", "cxx", "h", "hh", "hpp", "m", "mm")


def enclosing_section(ft: str, lines, upto: int, header: str) -> str:
    """The host function of the block that starts at `lines[upto]`: git prints, as the section header of a hunk, the
    nearest line above its first line that starts at column 0 with a letter, `_` or `$`; a hunk that holds a whole
    function signature above the block (the hunk starts in the function before it) has a nearer one in its own lines
    (context and removed lines, the old side), and that is the function the block is in. A line without a `(` is a
    namespace, a class or a `using`, not a function, and the header stays. Only for C and C++ files: in the other
    languages a line at column 0 with a `(` is a call (`include(...)` in a moz.build), not a definition."""
    if ft not in _SECTION_TYPES:
        return header
    for t, x in reversed(lines[:upto]):
        if t != "+" and _SECTION_START.match(x) and "(" in x:
            return x.strip()
    return header


def analyse_patch(folder: str, text: str):
    """-> (hooks, violations) of one hooks.patch (folder: its series folder). Does not look at
    BACKPORT.json: series_hooks skips those folders."""
    hooks, found, _ = _analyse_patch(folder, text)
    return hooks, found


def _analyse_patch(folder: str, text: str):
    """-> (hooks, violations, rewrites): the same, and every block that removes Mozilla lines (port-06)."""
    hooks, found, rewrites = [], [], []

    def violate(rule, file, function, txt, *, hooks=(), fact=""):
        """`fact` is data (a count, a name, a place); the message is violation_failure's, built from RULES."""
        found.append(Violation(rule, folder, file, function, txt, _key(rule, folder, file, function, txt), fact,
                               tuple(hook_identity(h) for h in hooks)))

    parsed = parse_patch(text)
    renames = _renames(parsed)
    for f in parsed:
        path, ft = f["file"], file_type_of(f["file"])
        base = path.rsplit("/", 1)[-1]
        whole = _whole_file(f)
        if whole:
            hooks.append(Hook(folder, path, "", "unknown", "", "<%s file>" % whole, "file", "unknown"))
            violate("C7", path, "", "<%s>" % whole, hooks=hooks[-1:], fact=whole)
            continue
        file_blocks = [_blocks(h["lines"]) for h in f["hunks"]]
        file_roles = _wrap_roles(ft, file_blocks)
        fields = rust_fields(file_blocks) if ft == "rs" else frozenset()
        for hno, h in enumerate(f["hunks"], 1):
            lines, section = h["lines"], h["section"]
            new_side = [(t, x) for t, x in lines if t != "-"]
            blocks = file_blocks[hno - 1]
            hunk_section = section
            for bi, b in enumerate(blocks):
                role = file_roles.get((hno - 1, bi))
                rem, add = b["rem"], b["add"]
                section = enclosing_section(ft, lines, b["lo"], hunk_section)
                kind = "rewrite" if add and rem else ("add" if add else "delete")
                # the block with its context: the changes of other blocks as the new side has them
                sub = []
                for i, (t, x) in enumerate(lines):
                    if b["lo"] <= i < b["hi"]:
                        sub.append((t, x))
                    elif t != "-":
                        sub.append((" ", x))
                placement, at_end = classify(ft, section, sub)
                if kind == "delete":
                    hooks.append(Hook(folder, path, section, "unknown", "", "\n".join(rem), "delete", placement, 0, 0, None, hno))
                    violate("C6", path, section, "-" + "\n-".join(x.strip() for x in rem),
                            hooks=hooks[-1:], fact="%d Mozilla lines removed" % len(rem))
                    rewrites.append(Rewrite(folder, path, hno, section, tuple(rem), (), tuple(x for t, x in lines if t == "+"),
                                            False, tuple(hooks[-1:])))
                    continue
                nonblank = [(i, x.rstrip()) for i, x in enumerate(add) if x.strip()]
                paired = bool(rem) and len(rem) == len(nonblank)       # a rewrite line for line
                single_pair = paired and len(rem) == 1
                forms, nb, block_hooks = [], 0, []
                block_parameter = bool(rem) and kind == "rewrite" and not role and threaded_parameter(ft, rem, add) is not None
                for run in _runs(nonblank):
                    codes = [marker_split(x) for _, x in run]
                    if _marker_before_directive(ft, run, codes):
                        # G50: the marker alone on the line before the directive is the marker of the directive: one hook
                        run, codes = [run[1]], [(codes[1][0], codes[0][1], codes[1][2])]
                    run_text = "\n".join(x for _, x in run)
                    # one hook = one line, but two adjacent lines are two hooks when each has its marker and is complete
                    multi_ok = all(_own_line(ft, c, mk) for c, mk, _ in codes)
                    run_forms, run_hooks = [], []
                    for j, (i, x) in enumerate(run):
                        code, mk, extra = codes[j]
                        rm = ""
                        if kind == "rewrite":
                            rm = rem[nb] if paired else ("\n".join(rem) if nb == 0 else "")
                        nb += 1
                        form, remainder = line_form(ft, base, code, rm, kind, placement, single_pair, renames, paired, fields)
                        if role:            # G53: the two ends of a multi-line wrap of Mozilla's expression
                            form, remainder = "wrap-expression", (code if role == "open" else ")")
                        if len(run) > 1 and not multi_ok:        # a form is the form of a one-line hook
                            form, remainder = "unknown", code
                        if block_parameter and form == "unknown":       # G62: every line of the block belongs to the one parameter
                            form = "parameter"
                        run_forms.append((form, remainder))
                        hk = Hook(folder, path, section, form, x, rm, kind, placement, len(run), j, mk, hno)
                        hooks.append(hk)
                        run_hooks.append(hk)
                        block_hooks.append(hk)
                        if mk is not None and extra:
                            violate("C3", path, section, x, hooks=[hk], fact=extra)
                        if is_comment_line(x, ft):
                            violate("C4", path, section, x, hooks=[hk])
                        if ft in IDL and NUMBERED.search(x) and not is_comment_line(x, ft) and not (
                                ft == "webidl" and not CONST_LINE.match(x)):   # a dictionary member's default is no numbered space
                            violate("C11", path, section, x, hooks=[hk])
                        if kind == "add" and is_include(code):
                            at = b["ns"] + i
                            before = new_side[at - 1] if at >= 1 else None
                            after = new_side[at + 1] if at + 1 < len(new_side) else None
                            if (before and before[0] == " " and is_include(before[1]) and not MARKER_RE.search(before[1])) or                                (after and after[0] == " " and is_include(after[1]) and not MARKER_RE.search(after[1])):
                                violate("C8", path, section, x, hooks=[hk])
                    forms += [f_ for f_, _ in run_forms]
                    if len(run) > 1 and not multi_ok:
                        violate("C1", path, section, run_text, hooks=run_hooks, fact="%d lines" % len(run))
                    if not any(mk is not None for _, mk, _ in codes) and not all(is_include(c) for c, _, _ in codes):
                        violate("C2", path, section, run_text, hooks=run_hooks)
                    for (form, remainder), hk, (_, x) in zip(run_forms, run_hooks, run) if multi_ok else ():
                        if (form in ("guard", "notice", "anchor", "wrap-expression", "declared-value", "scope", "rewire")
                                or (form == "member" and remainder.startswith("{"))
                                or (form == "unknown" and any(is_stealth_chain(c) for c in calls(remainder))))                                 and has_logic(remainder, ft):
                            violate("C5", path, section, x, hooks=[hk])
                        if form in ("guard", "notice", "anchor", "wrap-expression"):
                            # C10 is about the function of ours a hook calls: Mozilla's own macros and APIs are not read as it
                            cs = [c for c in calls(remainder) if c not in MOZILLA_CALLS]
                            if ft == "js" and PREF_DECLARATION.match(remainder):
                                cs = [c for c in cs if c != "pref"]
                            if cs and not is_stealth_chain(cs[0], ft) and not is_known_name(cs[0]):
                                violate("C10", path, section, x, hooks=[hk], fact=cs[0])
                add_text = "\n".join(x for _, x in nonblank)
                if rem:
                    is_form = bool(forms and ((single_pair and forms[0] in REWRITE_FORMS)
                                              or (paired and all(f_ == "declared-value" for f_ in forms))))
                    rewrites.append(Rewrite(folder, path, hno, section, tuple(rem), tuple(x for _, x in nonblank),
                                            tuple(x for t, x in lines if t == "+"), is_form, tuple(block_hooks)))
                    if not is_form:
                        violate("C6", path, section, "-" + "\n-".join(x.strip() for x in rem) + "\n" + add_text,
                                hooks=block_hooks, fact="%d Mozilla lines removed, %d added" % (len(rem), len(nonblank)))
                elif nonblank:
                    all_inc = all(is_include(marker_split(x)[0]) for _, x in nonblank)
                    # G30/G33: an anchor on the last line of a block or of a JS module is allowed (T2 asks for its why)
                    end_anchor = placement == "end_of_block" and bool(forms) and all(f_ == "anchor" for f_ in forms)
                    if not role and not all_inc and not end_anchor and not all(f_ == "wrap-function" for f_ in forms) and (
                            placement in ("list_entry", "end_of_block")
                            or (at_end and placement not in ("include_block", "build_file"))):
                        violate("C9", path, section, add_text, hooks=block_hooks, fact="placement=%s at_block_end=%s" % (placement, at_end))
    return hooks, _unique(found), rewrites


def _unique(found: list) -> list:
    """Two identical hooks in one function share a key: the second gets `#2`, and so on."""
    seen, out = {}, []
    for v in found:
        n = seen.get(v.key, 0) + 1
        seen[v.key] = n
        out.append(v if n == 1 else Violation(v.rule, v.folder, v.file, v.function, v.text, "%s#%d" % (v.key, n), v.detail, v.ids,
                                              v.failure))
    return out


# --------------------------------------------------------------------------- port-06: a rewrite needs a reason that holds
# A hunk adds lines in one of the fixed forms. A rewrite of Mozilla text outside the rewriting forms (REWRITE_FORMS) is allowed
# only as a declared exception (G35) whose `reason_kind` is one of REASON_KINDS, and only where no form can carry the value:
#   expression   a value inside an expression Mozilla builds
#   declaration  a signature or declaration (an IDL parameter); a C++ one only when the exception says why no side state can carry it
#   macro        a preprocessor condition or macro (an `#if` rewrite)
#   skip         Mozilla's statements must not run; every removed line stays verbatim among the added ones
# C12 no allowed exception; C13 a skip that does not keep Mozilla's lines verbatim; C14 the rewrite fits wrap-expression;
# C15 a parameter threaded through a C++ signature or call (a thread-local or a member of our side object carries it instead).
C_FAMILY = {"cpp", "cc", "c", "h", "hpp", "mm", "m"}
SIDE_STATE = re.compile(r"side[\s-]+state", re.I)
DIRECTIVE_LINE = re.compile(r"^\s*#")


def _is_exception_entry(e) -> bool:
    """G35: an entry with the reason (`exception`) and the pm's approval (tools/hooks_list.py is_declared_exception)."""
    return bool(e) and isinstance(e.get("exception"), str) and bool(e["exception"].strip()) and e.get("pm") == PM_APPROVED


def _code_of(line: str) -> str:
    return marker_split(line.rstrip())[0]


def _preprocessor_only(rem: tuple) -> bool:
    lines = [x for x in rem if x.strip()]
    return bool(lines) and all(DIRECTIVE_LINE.match(x) for x in lines)


def _significant(t: list) -> list:
    """The tokens of a removed text without its closing `;`, `{`, `,`: what Mozilla's expression is."""
    t = list(t)
    while t and t[-1] in (";", "{", ","):
        t.pop()
    return t


def _find_run(needle: list, hay: list) -> int:
    """The index where `needle` occurs as a contiguous run of `hay`, or -1."""
    n = len(needle)
    for k in range(len(hay) - n + 1):
        if hay[k:k + n] == needle:
            return k
    return -1


def _insertions(rem_t: list, add_t: list):
    """Matches the tokens of the removed text as a subsequence of the added ones (leftmost). -> None if it is not one, else
    the list of insertions (previous matched token or None, tokens inserted, next matched token or None)."""
    i, matched = 0, []
    for k, t in enumerate(add_t):
        if i < len(rem_t) and t == rem_t[i]:
            matched.append(k)
            i += 1
    if i < len(rem_t):
        return None
    out, prev = [], -1
    for m in matched + [len(add_t)]:
        if m - prev > 1:
            out.append((add_t[prev] if prev >= 0 else None, add_t[prev + 1:m], add_t[m] if m < len(add_t) else None))
        prev = m
    return out


QUALIFIERS = {"const", "volatile", "noexcept", "override", "final", "operator"}


def _logic_ops(seg: list, prev=None, nxt=None) -> set:
    """The `&&`, `||` and `?` of a token segment (the tokenizer cuts operators into single characters). An `&&` after a type
    qualifier or in front of `=` is an rvalue reference (`const&& = delete`), not a logical and."""
    ops = {"?"} if "?" in seg else set()
    ctx = [prev] + list(seg) + [nxt]
    for i in range(1, len(ctx) - 2):
        if ctx[i] == ctx[i + 1] and ctx[i] in ("&", "|"):
            before, after = ctx[i - 1], ctx[i + 2]
            operand_end = before is not None and (before in (")", "]") or (re.match(r"\w", before) and before not in QUALIFIERS))
            operand_start = after is not None and (re.match(r"[\w!(~*\-+]", after) is not None)
            if operand_end and operand_start:
                ops.add(ctx[i] * 2)
    return ops


def _depth0_comma(seg: list) -> bool:
    """A comma of the segment outside every bracket: it separates the arguments or parameters the segment adds."""
    depth = 0
    for t in seg:
        if t in ("(", "[", "{", "<"):
            depth += 1
        elif t in (")", "]", "}", ">"):
            depth -= 1
        elif t == "," and depth == 0:
            return True
    return False


def _is_parameter(prev, seg: list, nxt) -> bool:
    """An inserted segment between two matched tokens that adds an argument or a parameter to a list."""
    if prev is None or nxt is None or any(t in (";", "{", "}") for t in seg):
        return False
    ops = _logic_ops(seg, prev, nxt)
    if _depth0_comma(seg):
        return not (ops & {"?", "||"})
    return prev in ("(", ",") and nxt in (")", ",") and not ops


def parameter_insertions(rem_t: list, add_t: list) -> list:
    """The one recogniser of a threaded parameter, shared by rule C15 and the form `parameter` (G62): the insertions (previous matched token,
    inserted tokens, next matched token) of the added tokens into Mozilla's removed ones that add an argument or a parameter to a list."""
    sig = _significant(rem_t)
    if len(sig) < 2:
        return []
    return [(prev, seg, nxt) for prev, seg, nxt in (_insertions(sig, add_t) or []) if _is_parameter(prev, seg, nxt)]


PARAM_TOKEN = re.compile(r"^(?:[A-Za-z_]\w*|\*|&|<|>|:|\[|\])$")


def _declares_parameter(seg: list) -> bool:
    """The inserted tokens, a leading comma aside, declare exactly one parameter: a type and a name made of identifiers, `*`, `&`, `::`, `<...>`
    and the brackets of an IDL attribute (`[optional] in double aLatency`); no call, no operator, no literal."""
    t = list(seg)
    if t and t[0] == ",":
        t = t[1:]
    if not t or _depth0_comma(t) or not all(PARAM_TOKEN.match(x) for x in t):
        return False
    return sum(1 for x in t if re.match(r"[A-Za-z_]", x)) >= 2 and bool(re.match(r"[A-Za-z_]", t[-1]))


def threaded_parameter(ft: str, rem, add):
    """G62, the form `parameter`: the removed Mozilla lines `rem` and the added lines `add` differ by exactly one insertion that rule C15's recogniser
    (parameter_insertions) takes for a parameter, and it is ONE trailing parameter of ours in a C, C++ or IDL parameter list (its type and its name),
    or, in a WebIDL file, the extended attribute that makes the binding add the parameter. -> the inserted parameter, or None."""
    if ft not in C_FAMILY and ft not in ("idl", "webidl"):
        return None
    rem_t = _toks(" ".join(x.strip() for x in rem))
    add_t = _significant(_toks(" ".join(_code_of(x).strip() for x in add if x.strip())))
    found = parameter_insertions(rem_t, add_t)
    if len(found) != 1 or len(_insertions(_significant(rem_t), add_t) or ()) != 1:
        return None
    _, seg, nxt = found[0]
    if ft == "webidl":
        names = [t for t in seg if t != ","]
        return names[0] if len(names) == 1 and names[0] in PARAMETER_ATTRIBUTES else None
    return " ".join(t for t in seg if t != ",") if nxt == ")" and _declares_parameter(seg) else None


def rust_fields(file_blocks: list) -> frozenset:
    """G65: the names of the `stealth_x: ...,` lines that a Rust file adds twice, the field and its initializer (`file_blocks`: the blocks of every hunk)."""
    count = {}
    for blocks in file_blocks:
        for b in blocks:
            for x in b["add"]:
                m = RUST_FIELD.match(marker_split(x.rstrip())[0])
                if m:
                    count[m.group(1)] = count.get(m.group(1), 0) + 1
    return frozenset(n for n, c in count.items() if c >= 2)


def _rewrite_tokens(r: Rewrite):
    rem_t = _toks(" ".join(x.strip() for x in r.rem))
    add_t = _toks(" ".join(_code_of(x).strip() for x in r.add))
    return rem_t, add_t


def _verbatim_lines(r: Rewrite) -> set:
    return {norm(_code_of(x)) for x in r.hunk_added if x.strip()}


def _own_line_kept(r: Rewrite) -> bool:
    """Every removed line is kept as a whole added line (a skip's shape, not a wrap)."""
    kept = _verbatim_lines(r)
    real = [x for x in r.rem if len(_toks(x)) >= 3]
    return bool(real) and all(norm(x) in kept for x in real)


def _rewrite_failure(r: Rewrite, rule_id: str, what: str, fix: str | None = None) -> Failure:
    """The message of a port-06 rule about one rewrite: the hook's place, the rule's id before what is broken."""
    return rule_failure(rule_id, hook_where(r.folder, r.file, r.function), "%s: %s" % (rule_id, what),
                        fix if fix is not None else rule_fix(rule_id, r.folder, r.file))


def rule_c12(r: Rewrite, entry, problem: Failure | None = None):
    """C12: the rewrite is none of the forms and no declared exception with an allowed reason_kind covers it. -> Failure or None."""
    if r.is_form or entry is not None:
        return None
    return problem or _rewrite_failure(r, "C12", "the rewrite of the Mozilla lines `%s` is none of the forms and has no declared exception"
                                       % _squeeze(" ".join(r.rem)))


def rule_c13(r: Rewrite, entry):
    """C13: a `skip` keeps every removed Mozilla line verbatim (whitespace aside) among the lines of its hunk. -> Failure or None."""
    if r.is_form or entry is None or entry.get("reason_kind") != "skip":
        return None
    kept = _verbatim_lines(r)
    lost = [x.strip() for x in r.rem if x.strip() and norm(x) not in kept]
    if lost:
        return _rewrite_failure(r, "C13", "the `skip` does not keep the Mozilla line `%s` verbatim among the added lines" % _squeeze(lost[0]))
    return None


def rule_c14(r: Rewrite, entry):
    """C14: the rewrite fits wrap-expression: (i) Mozilla's expression survives intact inside one of our lines, so it is a wrap
    and is declared as one; (ii) the change adds `||`, `&&` or `?:` around Mozilla's expression. A skip is neither (it keeps
    Mozilla's text as whole lines, not evaluated), and a preprocessor line cannot be wrapped. -> Failure or None."""
    if (r.is_form or (entry or {}).get("reason_kind") == "skip" or not r.add or _preprocessor_only(r.rem)
            or file_type_of(r.file) in IDL):         # `Foo?` and `[A, B]` of an IDL are not expressions
        return None
    rem_t, add_t = _rewrite_tokens(r)
    sig = _significant(rem_t)
    if len(sig) < 3 or len(add_t) <= len(sig):
        return None
    # the lines of the block read as one: the recogniser of the one-line forms, on a block that spans several lines
    form, _ = line_form(file_type_of(r.file), r.file.rsplit("/", 1)[-1], " ".join(_code_of(x).strip() for x in r.add),
                        " ".join(x.strip() for x in r.rem), "rewrite", "mid_function", True)
    def survives(kind):
        return "(i) Mozilla's expression `%s` survives intact inside our line, so the rewrite is a %s" % (_squeeze(" ".join(r.rem)), kind)
    if form in ("wrap-expression", "wrap-call") and not _own_line_kept(r):
        return _rewrite_failure(r, "C14", survives(form))
    k = _find_run(sig, add_t)
    if k >= 0 and not _own_line_kept(r) and calls(" ".join(add_t[:k] + add_t[k + len(sig):])):
        return _rewrite_failure(r, "C14", survives("wrap-expression"))
    ins = _insertions(sig, add_t)
    if ins is not None:
        ops = sorted({o for prev, seg, nxt in ins if not _depth0_comma(seg) for o in _logic_ops(seg, prev, nxt)})
        if ops:
            return _rewrite_failure(r, "C14", "(ii) the change adds `%s` around Mozilla's expression, which is a wrap-expression: our call "
                                    "decides inside the expression" % "`, `".join(ops))
    return None


def rule_c15(r: Rewrite, entry):
    """C15: (iii) a parameter added to a C++ signature or call that is not IDL, IPDL or WebIDL: parameter threading. It is
    refused unless reason_kind is `declaration` and the exception names why no side state can carry it. -> Failure or None."""
    if r.is_form or (entry or {}).get("reason_kind") == "skip" or not r.add or _preprocessor_only(r.rem):
        return None
    if file_type_of(r.file) not in C_FAMILY:
        return None
    rem_t, add_t = _rewrite_tokens(r)
    if not parameter_insertions(rem_t, add_t):
        return None
    if (entry or {}).get("reason_kind") == "declaration" and SIDE_STATE.search(entry.get("exception", "")):
        return None
    return _rewrite_failure(r, "C15", "(iii) a parameter is added to a C++ signature or call: `%s` becomes `%s`"
                            % (_squeeze(" ".join(r.rem)), _squeeze(" ".join(r.add))))


def _exception_of(r: Rewrite, by_identity: dict):
    """-> (entry or None, problem): the declared exception of the hooks of the block with an allowed reason_kind; the problem
    is a Failure (C12) when the exception names none, or one that does not fit the lines, else None."""
    declared = []
    for hk in r.hooks:
        for e in by_identity.get(hook_identity(hk), ()):
            if _is_exception_entry(e):
                declared.append(e)
    if not declared:
        return None, None
    for e in declared:
        if e.get("reason_kind") in REASON_KINDS:
            if e["reason_kind"] == "macro" and not (_preprocessor_only(r.rem) or any(x.rstrip().endswith("\\") for x in r.rem)):
                return None, _rewrite_failure(r, "C12", "the exception says reason_kind macro, but no removed line is a preprocessor line "
                                              "or a macro line", "change the `reason_kind` of its HOOKS.json entry: a value inside an "
                                              "expression is `expression`")
            return e, None
    return None, _rewrite_failure(r, "C12", "the exception has no `reason_kind`, or not one of %s (got %r)"
                                  % (_KINDS_LIST, declared[0].get("reason_kind")),
                                  "set `reason_kind` in its HOOKS.json entry to one of %s" % _KINDS_LIST)


def analyse_rewrites(folder: str, text: str, entries=()) -> list:
    """port-06: the C12..C15 violations of one hooks.patch; `entries` are the HOOKS.json entries of the folder (their hand fields
    `exception`, `reason_kind`, `pm` are what a rewrite is judged by). Each rule is a function of the block and its exception."""
    by_identity = {}
    for e in entries:
        if isinstance(e, dict) and all(k in e for k in ("file", "function", "kind", "line")):
            key = (e["file"], _squeeze(e["function"]), e["kind"], norm(e["line"]), norm(e.get("removed", "")))
            by_identity.setdefault(key, []).append(e)
    found = []
    for r in _analyse_patch(folder, text)[2]:
        if r.is_form:
            continue
        entry, problem = _exception_of(r, by_identity)
        txt = "-" + "\n-".join(x.strip() for x in r.rem) + "\n" + "\n".join(x for x in r.add)
        for rule, why in (("C12", rule_c12(r, entry, problem)), ("C13", rule_c13(r, entry)),
                          ("C14", rule_c14(r, entry)), ("C15", rule_c15(r, entry))):
            if why:
                found.append(Violation(rule, folder, r.file, r.function, txt, _key(rule, folder, r.file, r.function, txt), why.what,
                                       tuple(hook_identity(h) for h in r.hooks), why))
    return _unique(found)


def rewrite_violations(root) -> list:
    """port-06: the C12..C15 violations of every non-backport folder, judged with the committed HOOKS.json hand fields."""
    import hooks_list
    root, found = Path(root), []
    for folder in _folders(root):
        found += analyse_rewrites(folder, (root / folder / "hooks.patch").read_text(encoding="utf-8", errors="replace"),
                                  hooks_list.expected(root, folder))
    return found


# --------------------------------------------------------------------------- hook-02 point 3: no local of Mozilla's function as an argument
# A hook passes `this`, the function's parameters or the wrapped expression, never a local of Mozilla's function (a local
# names a statement Mozilla may move or rename at the next tag); only an anchor may. C16 reads the declaration of a local
# from the lines the hunks show of the function (context, removed and added lines of every hunk with the same host function);
# what it cannot see is a local declared in lines the diff does not show (a hunk's 3 lines of context are all it has), a
# parameter hidden behind a macro, and a local declared by a statement the declaration patterns do not read.
NOT_A_DECLARATION = {"return", "else", "delete", "throw", "goto", "case", "new", "co_return", "using", "typedef", "namespace",
                     "class", "struct", "enum", "union", "public", "private", "protected", "template", "default", "do"}
NOT_AN_ARGUMENT = KEYWORDS | NOT_A_DECLARATION | {"this", "true", "false", "nullptr", "null", "NULL", "None", "True", "False",
                                                  "const", "auto", "bool", "int", "void", "char", "unsigned", "static"}
_TYPE = r"(?:[A-Za-z_][\w:]*(?:<[^;=()]*>)?(?:\s*[*&]+\s*|\s+))+"
LOCAL_DECL_C = (
    re.compile(r"^(?:(?:const|static|constexpr|volatile|mutable|thread_local)\s+)*" + _TYPE + r"([A-Za-z_]\w*)\s*(?:=|\(|\{|;|\[)"),
    re.compile(r"\bfor\s*\(\s*(?:const\s+)?" + _TYPE + r"([A-Za-z_]\w*)\s*[:=]"),
    re.compile(r"\b(?:if|while|switch)\s*\(\s*(?:const\s+)?" + _TYPE + r"([A-Za-z_]\w*)\s*="),
)
LOCAL_DECL_JS = re.compile(r"\b(?:const|let|var)\s+([A-Za-z_$][\w$]*)")
LOCALS_FILES = {"cpp", "cc", "c", "mm", "m", "js", "mjs", "jsm", "jsx", "ts"}        # not headers (members and parameters), not rust
TYPE_WORDS = {"bool", "int", "auto", "void", "char", "unsigned", "const"}
EXEMPT_FOR_LOCALS = ("anchor", "registration", "member", "shadow", "rewire")        # a rewire names the variable it reassigns (G61)


def declared_locals(ft: str, lines) -> set:
    """The names a function's visible lines declare as locals (C++: `Type name = ..;`, `Type name(..);`, a range-for, an
    `if (Type name = ..)`; js: const/let/var; rust: let). Signature lines and lines at column 0 are not declarations."""
    names = set()
    for raw in lines:
        if not raw.strip() or is_comment_line(raw, ft) or indent_of(raw) == 0 or raw.lstrip().startswith("#"):
            continue
        s = _strip_literals(marker_split(raw)[0]).strip()
        if ft in ("js", "mjs", "jsm", "jsx", "ts"):
            m = LOCAL_DECL_JS.search(s)
            if m:
                names.add(m.group(1))
            continue
        if ft not in C_FAMILY:
            continue
        first = re.match(r"[A-Za-z_]\w*", s)
        for k, rx in enumerate(LOCAL_DECL_C):
            m = rx.search(s) if k else rx.match(s)
            if not m or (k == 0 and (first is None or first.group(0) in NOT_A_DECLARATION)):
                continue
            if k == 0 and s.endswith("{") and "=" not in s:        # a signature or a block opener, not a declaration
                continue
            names.add(m.group(1))
    return names


def _ours(rem_t: list, add_t: list) -> list:
    """The indexes of `add_t` that are ours: every token of an added line, and for a rewrite the tokens Mozilla's removed
    text does not have (the inserted and the replaced ones)."""
    if not rem_t:
        return list(range(len(add_t)))
    import difflib
    out = []
    for tag, _, _, j1, j2 in difflib.SequenceMatcher(None, rem_t, add_t, autojunk=False).get_opcodes():
        if tag in ("insert", "replace"):
            out += list(range(j1, j2))
    return out


def _passed_identifiers(add_t: list, ours: list) -> list:
    """The names among our tokens that read as a value passed or used by the hook: not a called name, a member, a qualified
    name, a keyword, a literal, nor the name a declaration of the hook itself introduces."""
    found = []
    for k in ours:
        t = add_t[k]
        if not IDENT.match(t) or t in NOT_AN_ARGUMENT:
            continue
        prev, prev2 = (add_t[k - 1] if k >= 1 else ""), (add_t[k - 2] if k >= 2 else "")
        if prev == "." or (prev == ">" and prev2 == "-") or (prev == ":" and prev2 == ":"):
            continue
        nxt, nxt2 = (add_t[k + 1] if k + 1 < len(add_t) else ""), (add_t[k + 2] if k + 2 < len(add_t) else "")
        if nxt == "(" or nxt == "." or (nxt == "-" and nxt2 == ">") or (nxt == "=" and nxt2 != "="):
            continue                                # a called name, a receiver, the target of an assignment: not passed
        declares = (IDENT.match(prev) and (prev not in NOT_AN_ARGUMENT or prev in TYPE_WORDS)) or (
            prev in ("*", "&") and IDENT.match(prev2) and k + 1 < len(add_t) and add_t[k + 1] in ("=", ";"))
        if declares:
            continue                                # `bool stealthPlaced = ..`: the hook declares it
        if t not in found:
            found.append(t)
    return found


MOZILLA_NOT_LOCAL = re.compile(r"^(?:m|s|g|k|a)[A-Z]")        # member, static, global, constant, parameter: Mozilla's naming


def _function_lines(base: list, old_start: int):
    """(signature names, body lines) of the function of the base file that holds old line `old_start`, or None: the nearest
    column-0 line above is the header (a column-0 `}` first means the line is not inside a function), the body runs to the
    next column-0 `}`."""
    i = min(old_start, len(base)) - 1
    while i >= 0:
        ln = base[i]
        if ln.strip() and indent_of(ln) == 0 and not ln.lstrip().startswith(("#", "//", "/*", "*")):
            if ln.startswith("}"):
                return None
            break
        i -= 1
    else:
        return None
    head, j = [], i
    while j < len(base) and not base[j].rstrip().endswith("{") and j < i + 12:
        head.append(base[j])
        j += 1
    head.append(base[j] if j < len(base) else "")
    end = j + 1
    while end < len(base) and not base[end].startswith("}"):
        end += 1
    return set(re.findall(r"[A-Za-z_]\w*", " ".join(head))), base[j + 1:end]


def git_base_reader(source, tag: str):
    """A `base` for analyse_locals: the lines of a Mozilla file at `tag` in the repository `source` (None when it has none)."""
    import subprocess
    cache = {}

    def read(path: str):
        if path not in cache:
            got = subprocess.run(["git", "-C", str(source), "show", "%s:%s" % (tag, path)], capture_output=True)
            cache[path] = got.stdout.decode("utf-8", errors="replace").split(chr(10)) if got.returncode == 0 else None
        return cache[path]
    return read


def tag_in_source(source, tag: str) -> bool:
    """True when `tag` names a commit in the repository `source` (`git -C <source> rev-parse --verify --quiet <tag>^{commit}`, exit 0); False for an empty tag."""
    import subprocess
    if not tag:
        return False
    return subprocess.run(["git", "-C", str(source), "rev-parse", "--verify", "--quiet", "%s^{commit}" % tag], capture_output=True).returncode == 0


def analyse_locals(folder: str, text: str, base=None) -> list:
    """C16 of one hooks.patch: every hook that is not an anchor (nor a registration, member or shadow) and passes a local of
    Mozilla's function. The locals are read from the lines the hunks show of the function; with `base` (a function from a
    Mozilla path to the lines of the file at the tag, see git_base_reader) from the whole function in the base file too.
    Header files and rust are not read (their indented lines are members and parameters; rust declares with `let`)."""
    hooks, _, rewrites = _analyse_patch(folder, text)
    out = []
    for f in parse_patch(text):
        path, ft = f["file"], file_type_of(f["file"])
        if ft not in LOCALS_FILES or _whole_file(f):
            continue
        base_lines = base(path) if base else None
        by_fn = {}           # host function -> its lines in the hunks (the function of a line is the one enclosing_section names)
        for h in f["hunks"]:
            for i, (_, x) in enumerate(h["lines"]):
                by_fn.setdefault(enclosing_section(ft, h["lines"], i + 1, h["section"]), []).append(x)
        # new-file line number of each added line: (hunk number, text) -> [numbers]
        at = {}
        for hno, h in enumerate(f["hunks"], 1):
            n = h["new_start"]
            for tag, x in h["lines"]:
                if tag != "-":
                    if tag == "+":
                        at.setdefault((hno, norm(x)), []).append(n)
                    n += 1
        locals_of = {}
        for section, xs in by_fn.items():
            names = declared_locals(ft, xs)
            names -= set(re.findall(r"[A-Za-z_]\w*", section))          # a parameter named in the host function
            locals_of[section] = names
        units = [(r.hunk, r.function, r.rem, r.add, r.hooks) for r in rewrites if r.file == path and r.add]
        units += [(h.hunk, h.function, (), (h.line,), (h,)) for h in hooks if h.file == path and h.kind == "add" and h.line]
        for hno, section, rem, add, hks in units:
            live = [h for h in hks if h.form not in EXEMPT_FOR_LOCALS]
            if not live:
                continue
            visible, params = set(locals_of.get(section, ())), set()
            fn = _function_lines(base_lines, f["hunks"][hno - 1]["old_start"]) if base_lines else None
            if fn:
                params, body = fn
                visible |= declared_locals(ft, body)
            visible = {n for n in visible if n not in params and not MOZILLA_NOT_LOCAL.match(n)}
            visible -= declared_locals(ft, list(add))            # a name the hook itself declares is its own
            add_t = _toks(" ".join(_code_of(x).strip() for x in add))
            rem_t = _toks(" ".join(x.strip() for x in rem)) if rem else []
            names = [n for n in _passed_identifiers(add_t, _ours(rem_t, add_t)) if n in visible]
            if not names:
                continue
            head = live[0]
            line = (at.get((hno, norm(head.line))) or [0])[0]
            txt = "\n".join(x for x in add) if rem else head.line
            out.append(Violation("C16", folder, path, section, txt, _key("C16", folder, path, section, txt),
                                 "line %d: %s" % (line, ", ".join(names)), tuple(hook_identity(h) for h in hks)))
    return _unique(out)


def locals_violations(root, base=None) -> list:
    """C16 of every non-backport folder (`base`: see analyse_locals)."""
    root, found = Path(root), []
    for folder in _folders(root):
        found += analyse_locals(folder, (root / folder / "hooks.patch").read_text(encoding="utf-8", errors="replace"), base)
    return found


# --------------------------------------------------------------------------- C17: our functions live in `mozilla`, or nowhere
# A function of ours (Stealth-named) lives in the global namespace (C files, Rust FFI) or in `mozilla` (any namespace nested in it:
# `mozilla::StealthX`, `mozilla::net::StealthX`, `mozilla::stealth::StealthX`), never in the top-level namespace of anyone else
# (`JS`, `js`, `xpc`, a library's or a module's). The first component of a qualifier decides: `mozilla` is ours to use; a nested
# namespace of mozilla written relative to it (`net::StealthX` inside `namespace mozilla`) is one of MOZILLA_NESTED_NAMESPACES; a
# class qualifier (`gfxPlatformFontList::StealthX`, a member we declare) is not a namespace. Anything else is a violation.
# What the hook line cannot show: where an UNQUALIFIED name lives. The namespace around the hook in the Mozilla file does not say
# (`using namespace mozilla;` and lookup from the enclosing namespace reach ours), and the hunk header names a function, not a
# namespace. The place is the declaration of the function in our own sources (`<folder>/src`): with `unqualified=True` (the CI
# command, `engine.py hook-locals`) every unqualified Stealth name a hook uses is looked up there, and a declaration inside a top-level
# namespace other than `mozilla` is a violation. A name with no declaration there (a member, a macro, a class) is not judged. A foreign
# namespace that looks like a class (`Foo::`, capitalised with lower-case letters) and a nested mozilla namespace not in the list are
# not told apart: the lists are the constants below.
MOZILLA_NESTED_NAMESPACES = {"gfx", "net", "widget", "dom", "layers", "ipc", "intl", "webgpu", "CanvasUtils", "gl", "image", "css",
                             "a11y", "wr", "places", "storage", "hal"}
QUALIFIED_STEALTH = re.compile(r"((?:[A-Za-z_]\w*::)+)((?:nr_stealth_|Stealth|stealth_)\w*)")
UNQUALIFIED_STEALTH = re.compile(r"(?<![\w:.>])((?:nr_stealth_|Stealth|stealth_)\w*)")
NAMESPACE_OPEN = re.compile(r"^\s*(?:inline\s+)?namespace\s*([\w:]*)\s*\{")
CLASS_LIKE = re.compile(r"^(?:[A-Z][a-z]\w*|(?:ns|gfx|moz)[A-Z]\w*)$")
DECLARATION = re.compile(r"^\s*(?:(?:static|inline|extern|constexpr|const|virtual|MOZ_\w+)\s+)*([A-Za-z_][\w:<>,]*)[\s*&]+"
                         r"((?:nr_stealth_|Stealth|stealth_)\w*)\s*\(")
NOT_A_TYPE = {"return", "else", "new", "delete", "throw", "co_return", "case", "goto", "using", "typedef", "if", "while", "for"}


def _our_qualifier_ok(first: str) -> bool:
    return first == "mozilla" or first in MOZILLA_NESTED_NAMESPACES or bool(CLASS_LIKE.match(first))


def namespace_stacks(lines: list, blocks: bool = False) -> list:
    """For each line, the namespaces that enclose its start, outermost first: the braces of the lines above, outside comments and
    literals; a `{` that opens `namespace A::B {` is named (an anonymous namespace adds none). With `blocks`, each item is
    (namespaces, inside a brace that is not a namespace: a function, a class)."""
    out, stack, in_block = [], [], False
    for ln in lines:
        names = [n for frame in stack if frame for n in frame]
        out.append((names, any(f is None for f in stack)) if blocks else names)
        s = ln
        if in_block:
            if "*/" not in s:
                continue
            s, in_block = s.split("*/", 1)[1], False
        s = re.sub(r"/\*.*?\*/", "", s)
        if "/*" in s:
            s, in_block = s.split("/*", 1)[0], True
        s = _strip_literals(s.split("//", 1)[0])
        if s.lstrip().startswith("#"):
            continue
        ns = NAMESPACE_OPEN.match(s)
        first = True
        for ch in s:
            if ch == "{":
                stack.append([n for n in ns.group(1).split("::") if n] if (first and ns) else None)
                first = False
            elif ch == "}" and stack:
                stack.pop()
    return out


def own_function_namespaces(root) -> dict:
    """{Stealth name: set of the top-level namespaces ('' for the global one) of its declarations in the `src` trees of the
    series}, read from the lines that declare or define a function (a type before the name)."""
    root, found = Path(root), {}
    for folder in _folders(root):
        src = root / folder / "src"
        if not src.is_dir():
            continue
        for p in src.rglob("*"):
            if not p.is_file() or file_type_of(p.name) not in ("h", "hpp", "cpp", "cc", "c", "mm"):
                continue
            lines = p.read_text(encoding="utf-8", errors="replace").split("\n")
            for ln, (stack, inside) in zip(lines, namespace_stacks(lines, blocks=True)):
                m = DECLARATION.match(ln)
                if m and not inside and m.group(1) not in NOT_A_TYPE and "=" not in ln.split(m.group(2))[0]:
                    found.setdefault(m.group(2), set()).add(stack[0] if stack else "")
    return found


def analyse_namespaces(folder: str, text: str, own=None) -> list:
    """C17 of one hooks.patch: every hook line of a C or C++ file that names a Stealth function through a qualifier whose first
    component is neither `mozilla`, a nested namespace of it, nor a class; with `own` (own_function_namespaces) also an unqualified
    name declared in our sources inside a top-level namespace other than `mozilla`."""
    out = []
    for h in _analyse_patch(folder, text)[0]:
        ft = file_type_of(h.file)
        if not h.line or ft not in C_FAMILY or is_comment_line(h.line, ft):
            continue
        code = marker_split(h.line)[0]
        if is_include(code):
            continue
        code = _strip_literals(code)
        why = ""
        for m in QUALIFIED_STEALTH.finditer(code):
            first = m.group(1).split("::")[0]
            if not _our_qualifier_ok(first):
                why = "%s%s is in the namespace %s" % (m.group(1), m.group(2), first)
                break
        if not why and own:
            for m in UNQUALIFIED_STEALTH.finditer(code):
                if code[:m.start()].rstrip().endswith("::"):
                    continue
                bad = sorted(n for n in own.get(m.group(1), ()) if n and n != "mozilla")
                if bad:
                    why = "%s is declared in our sources inside the namespace %s" % (m.group(1), bad[0])
                    break
        if why:
            txt = h.line.strip()
            out.append(Violation("C17", folder, h.file, h.function, txt, _key("C17", folder, h.file, h.function, txt), why,
                                 (hook_identity(h),)))
    return _unique(out)


def namespace_violations(root, unqualified: bool = False) -> list:
    """C17 of every non-backport folder; `unqualified`: also the names declared in our sources (see analyse_namespaces)."""
    root, found = Path(root), []
    own = own_function_namespaces(root) if unqualified else None
    for folder in _folders(root):
        found += analyse_namespaces(folder, (root / folder / "hooks.patch").read_text(encoding="utf-8", errors="replace"), own)
    return found


# --------------------------------------------------------------------------- C18: an anchor is chosen where Mozilla is quiet
# port-07 (docs/decisions/port-07-quiet-anchors.md). tools/churn.py counts, for every hunk of the series, in how many of the last eight
# releases Mozilla changed a line near it (tools/churn.json); a hunk whose churn is at least churn.BAND_MIN_CHURN is in the band. A hook
# in the band carries the HOOKS.json hand field `quiet_anchor_why`, one of
#     {"kind": "only-place", "why": "<words>"}                       no quieter anchor serves, and why
#     {"kind": "deferred", "quieter": "<mozilla file>:<anchor text>"}   a quieter anchor exists and the hook moves there at the next port
# `deferred` holds only while tools/churn.json is for the tag the series is on (UPSTREAM.json `mozilla_tag`): the next port makes every
# one of them red until the hook is moved or given an `only-place` reason. A hook whose hunk is not in tools/churn.json (a new hook, a
# hook that moved or changed) is red: python tools/churn.py --write. Offline: only tools/churn.json and UPSTREAM.json are read. Never debt.
def _quiet_failure(where: str, about: str, what: str, fix: str) -> Failure:
    return fail(where, "C18: %s: the `quiet_anchor_why` is wrong: %s" % (about, what), fix, D_PORT07)


def quiet_anchor_problem(value, where: str, about: str) -> Failure | None:
    """Why a `quiet_anchor_why` is not one of the two forms (None when it is); `where` is the hook's place, `about` names the hook."""
    forms = "{kind: only-place, why: <words>} or {kind: deferred, quieter: <mozilla file>:<anchor text>}"
    if not isinstance(value, dict):
        return _quiet_failure(where, about, "it is not an object", "write %s" % forms)
    kind = value.get("kind")
    if kind not in QUIET_KINDS:
        return _quiet_failure(where, about, "its kind %r is not one of %s" % (kind, "/".join(QUIET_KINDS)),
                              "set `kind` to one of %s: %s" % ("/".join(QUIET_KINDS), forms))
    field_name = "why" if kind == "only-place" else "quieter"
    extra = sorted(set(value) - {"kind", field_name})
    if extra:
        return _quiet_failure(where, about, "a %s has the keys kind and %s, not %s" % (kind, field_name, "/".join(extra)),
                              "delete %s: keep `kind` and `%s`" % ("/".join(extra), field_name))
    text = value.get(field_name)
    if not (isinstance(text, str) and text.strip()):
        return _quiet_failure(where, about, "a %s has no non-empty `%s`" % (kind, field_name), "write the `%s` in words" % field_name)
    if kind == "deferred":
        file_part, sep, anchor = text.partition(":")
        if not (sep and file_part.strip() and anchor.strip() and not re.search(r"\s", file_part.strip())):
            return _quiet_failure(where, about, "`quieter` is %r, not <mozilla file>:<anchor text>" % text,
                                  "write the file with no space, a colon, then the text of the quieter anchor")
    return None


def _c18(folder: str, h: Hook, text: str, why: Failure) -> Violation:
    """The violation of rule C18 for hook `h`, carrying the message `why` (built by the rule that judged it)."""
    return Violation("C18", folder, h.file, h.function, text, _key("C18", folder, h.file, h.function, text), why.what,
                     (hook_identity(h),), why)


def proof_violations(root) -> list:
    """C22 and C23: every hook that changes behaviour names the GitHub run where its test is red without it (`red_on_old`). The
    declared exceptions and the untestable hooks are out. Its own function, like churn_violations: contract_violations is judged on
    any series root, this one on the hand fields of the series' HOOKS.json."""
    import hooks_list      # imports this module: loaded here, not at the top
    root = Path(root)
    found, seen = [], {}
    for folder in hooks_list.folders(root):
        for e in hooks_list.expected(root, folder):
            value = e.get("red_on_old")
            if value not in (None, ""):
                if isinstance(value, str) and RED_ON_OLD_RE.fullmatch(value):
                    continue
                rule, detail = "C23", repr(value)
            elif e["form"] in NO_BEHAVIOUR_FORMS or hooks_list.is_declared_exception(e) or hooks_list.is_untestable(e):
                continue
            else:
                rule, detail = "C22", ""
            same = _key(rule, folder, e["file"], e["function"], e["line"])
            n = seen[same] = seen.get(same, 0) + 1
            text = e["line"] if n == 1 else "%s #%d" % (e["line"], n)        # a second hook with the same key is another entry
            found.append(Violation(rule, folder, e["file"], e["function"], text, _key(rule, folder, e["file"], e["function"], text),
                                   detail, (hooks_list.identity(e),)))
    return sorted(found, key=lambda v: v.key)


def deferred_hooks(root) -> list:
    """[(folder, entry)] of every hook whose `quiet_anchor_why` is of kind `deferred`."""
    import hooks_list      # imports this module: loaded here, not at the top
    return [(folder, e) for folder in hooks_list.folders(Path(root)) for e in hooks_list.expected(Path(root), folder)
            if isinstance(e.get("quiet_anchor_why"), dict) and e["quiet_anchor_why"].get("kind") == "deferred"]


def _deferred_failure(folder: str, e: dict, why: str, fix: str) -> Failure:
    return fail("%s/HOOKS.json" % folder, "C18: the hook `%s` of %s %s" % (e["line"].strip(), e["file"], why), fix, D_PORT07)


def new_deferred_problems(root, main_entries: list) -> list:
    """port-07 against main: a `deferred` reason that main's HOOKS.json files do not have is refused, so their number only shrinks.
    `main_entries` are the entries of every HOOKS.json of main; a hook is told by hooks_list.identity, so one that changes folder is
    the same hook."""
    import hooks_list
    left = {}
    for e in main_entries:
        value = e.get("quiet_anchor_why")
        if isinstance(value, dict) and value.get("kind") == "deferred":
            left[hooks_list.identity(e)] = left.get(hooks_list.identity(e), 0) + 1
    found = []
    for folder, e in deferred_hooks(root):
        key = hooks_list.identity(e)
        if left.get(key, 0):
            left[key] -= 1
            continue
        found.append(_deferred_failure(folder, e, "has a new `deferred` reason, which main does not have",
                                       "move the hook to the quieter anchor now, or give it an `only-place` reason: `deferred` only shrinks against main"))
    return found


def candidate_deferred_problems(root) -> list:
    """port-07 for a candidate or a release: no hook keeps a `deferred` reason."""
    return [_deferred_failure(folder, e, "is still `deferred`, and a candidate or a release has none",
                              "move the hook to the quieter anchor, or give it an `only-place` reason") for folder, e in deferred_hooks(root)]


def _beside(patch: str, file: str, hunk: int, line: str, anchor: str) -> bool:
    """The hook's added block in hunk `hunk` of `file` touches the unchanged line `anchor`: the hook is already where `quieter` sends it."""
    for part in re.split(r"(?m)^(?=diff --git )", patch.replace("\r\n", "\n")):
        if not part.startswith("diff --git a/%s " % file):
            continue
        hunks = re.split(r"(?m)^@@ .*\n", part)[1:]
        if not 0 < hunk <= len(hunks):
            return False
        body = hunks[hunk - 1].split("\n")
        for i, row in enumerate(body):
            if row.startswith("+") and row[1:].strip() == line.strip():
                before = next((r[1:] for r in reversed(body[:i]) if not r.startswith("+")), None)
                after = next((r[1:] for r in body[i + 1:] if not r.startswith("+")), None)
                return anchor.strip() in [t.strip() for t in (before, after) if t is not None]
    return False


def churn_violations(root) -> list:
    """C18 of every non-backport folder: a hook whose hunk is not in tools/churn.json, a hook whose hunk is in the band
    (churn.BAND_MIN_CHURN) without a valid `quiet_anchor_why`, a `quiet_anchor_why` left on a hook below the band or already beside
    the anchor it names (the export keeps hand fields when a hook moves), a `deferred` reason older than the tag the series is on."""
    import churn            # imports this module (and hooks_list does): loaded here, not at the top
    import hooks_list
    root = Path(root)
    problem, data = "", None
    try:
        data = json.loads((root / "tools" / "churn.json").read_text(encoding="utf-8"))
    except OSError:
        problem = "tools/churn.json is missing"
    except ValueError as exc:
        problem = "tools/churn.json is not what tools/churn.py writes (%s)" % exc
    if not problem and not (isinstance(data, dict) and isinstance(data.get("hooks"), list)):
        problem = "tools/churn.json is not what tools/churn.py writes (no list of hooks)"
    try:
        tag = json.loads((root / "UPSTREAM.json").read_text(encoding="utf-8")).get("mozilla_tag")
    except (OSError, ValueError):
        tag = None
    by_key = {h["key"]: h for h in (data or {}).get("hooks", []) if isinstance(h, dict) and "key" in h} if not problem else {}
    keys = churn.hunk_keys(root) if not problem else {}
    fix_churn = "run `python tools/churn.py --source <repo with the tags> --write` and commit tools/churn.json"
    out = []
    for folder in _folders(root):
        patch = (root / folder / "hooks.patch").read_text(encoding="utf-8", errors="replace")
        hooks, _ = analyse_patch(folder, patch)
        entries = hooks_list.expected(root, folder)
        for h, e in zip(hooks, entries):
            text = h.line.strip() or "<%s> %s" % (h.kind, _squeeze(h.removed))
            where = hook_where(folder, h.file, h.function)
            if h.hunk:
                rows = [by_key.get(keys.get((folder, h.file, h.hunk)))]
            else:               # a whole file deleted or replaced: its hunks are its churn
                rows = [by_key.get(k) for (f, p, _), k in keys.items() if (f, p) == (folder, h.file)]
            rows = [r for r in rows if r]
            if not rows:
                out.append(_c18(folder, h, text, fail(
                    where, "C18: the hook `%s`%s has no churn row in tools/churn.json%s"
                    % (text, ", hunk %d," % h.hunk if h.hunk else "", " (%s)" % problem if problem else ""),
                    fix_churn, D_PORT07)))
                continue
            row = max(rows, key=lambda r: r["churn"])
            value = e.get("quiet_anchor_why")
            about = "the hook `%s`, hunk %d, churn %d (releases %s)" % (text, row["hunk"], row["churn"], ", ".join(row["which"]))
            shape = quiet_anchor_problem(value, where, about) if "quiet_anchor_why" in e else None
            if shape:
                out.append(_c18(folder, h, text, shape))
            elif row["churn"] >= churn.BAND_MIN_CHURN and not value:
                out.append(_c18(folder, h, text, fail(
                    where, "C18: %s is at or above BAND_MIN_CHURN of tools/churn.py and has no `quiet_anchor_why`" % about,
                    "name why no quieter anchor serves with the hand field `quiet_anchor_why` of its HOOKS.json entry "
                    "({kind: only-place, why} or {kind: deferred, quieter}), or move the hook to a quieter anchor", D_PORT07)))
            elif value and row["churn"] < churn.BAND_MIN_CHURN:
                out.append(_c18(folder, h, text, fail(
                    where, "C18: %s is below BAND_MIN_CHURN of tools/churn.py and still has a `quiet_anchor_why`" % about,
                    "delete the `quiet_anchor_why` of its HOOKS.json entry: the export keeps hand fields when a hook moves", D_PORT07)))
            elif value and value["kind"] == "deferred" and value["quieter"].partition(":")[0].strip() == h.file and h.hunk and _beside(
                    patch, h.file, h.hunk, h.line, value["quieter"].partition(":")[2]):
                out.append(_c18(folder, h, text, fail(
                    where, "C18: %s is already beside the anchor its `deferred` reason names, %r" % (about, value["quieter"]),
                    "delete the `quiet_anchor_why`, or give it an `only-place` reason if the hook is still in the band", D_PORT07)))
            elif row["churn"] >= churn.BAND_MIN_CHURN and value["kind"] == "deferred" and (data or {}).get("base") != tag:
                out.append(_c18(folder, h, text, fail(
                    where, "C18: %s has a `deferred` reason, which holds only for the port that wrote it (tools/churn.json is for %s, "
                    "the series is on %s)" % (about, (data or {}).get("base"), tag),
                    "move the hook to %s, or give it an `only-place` reason" % value["quieter"], D_PORT07)))
    # a backport folder has no hooks, but its hunks are in tools/churn.json too (churn.py --check compares every hunk of every
    # hooks.patch): a hunk with no row is as red here as it is in the churn job, so `check` finds it before a pull request does
    for folder in _backport_folders(root):
        for (f, path, no), key in sorted(keys.items()):
            if f == folder and key not in by_key:
                text = "a hunk of the backport's patch"
                why = fail(hook_where(folder, path), "C18: the hook `%s`, hunk %d, has no churn row in tools/churn.json" % (text, no),
                           fix_churn, D_PORT07)
                out.append(Violation("C18", folder, path, "", text, _key("C18", folder, path, "", text), why.what, (), why))
    return _unique(out)


def _backport_folders(root: Path) -> list:
    names = (root / "SERIES").read_text(encoding="utf-8").split()
    return [f for f in names if (root / f / "hooks.patch").is_file() and (root / f / "BACKPORT.json").exists()]


def _folders(root: Path) -> list:
    names = (root / "SERIES").read_text(encoding="utf-8").split()
    return [f for f in names if (root / f / "hooks.patch").is_file() and not (root / f / "BACKPORT.json").exists()]


def _analyse(root: Path):
    root = Path(root)
    hooks, found = [], []
    for folder in _folders(root):
        h, v = analyse_patch(folder, (root / folder / "hooks.patch").read_text(encoding="utf-8", errors="replace"))
        hooks += h
        found += v
    return hooks, found


def series_hooks(root) -> list:
    """Every hook of the series: one Hook per added line (one per rewrite pair, one for a deletion) in a
    Mozilla file of the hooks.patch of every folder of SERIES that is not a backport."""
    return _analyse(root)[0]


def backport_files(root, folder: str) -> set:
    """The files of `folder` whose inventory category (the `inventory` of its MANIFEST.json) is `backport`: upstream code, vendored without markers."""
    path = Path(root) / folder / "MANIFEST.json"
    if not path.is_file():
        return set()
    try:
        records = json.loads(path.read_text(encoding="utf-8")).get("inventory", [])
    except ValueError:
        return set()
    return {r["file"] for r in records if isinstance(r, dict) and r.get("category") == "backport" and "file" in r}


def own_patch_text(root, folder: str) -> str:
    """The hooks.patch of `folder` without the sections of its files of category `backport` ('' when there is no hooks.patch)."""
    patch = Path(root) / folder / "hooks.patch"
    if not patch.is_file():
        return ""
    text = patch.read_text(encoding="utf-8", errors="replace")
    skip = backport_files(root, folder)
    if not skip:
        return text
    keep = []
    for part in re.split(r"(?m)^(?=diff --git )", text):
        m = re.match(r"diff --git a/\S+ b/(\S+)", part)
        if not (m and m.group(1) in skip):
            keep.append(part)
    return "".join(keep)


def marker_violations(root) -> list:
    """C20 of every folder of SERIES, backports included (their files of category backport are left out): a hook line whose marker
    names another folder than the one whose hooks.patch holds it."""
    root, found = Path(root), []
    names = (root / "SERIES").read_text(encoding="utf-8").split()
    for folder in names:
        hooks, _ = analyse_patch(folder, own_patch_text(root, folder))
        for h in hooks:
            if h.marker is not None and h.marker != folder:
                text = h.line.strip() or "<%s> %s" % (h.kind, _squeeze(h.removed))
                found.append(Violation("C20", folder, h.file, h.function, text, _key("C20", folder, h.file, h.function, text), h.marker,
                                       (hook_identity(h),)))
    return _unique(found)


def excepted_lacks(entry: dict) -> list:
    """G63: what the HOOKS.json entry lacks to be an `excepted` line: the reason (`exception`), its `reason_kind` and the pm's `pm`; [] when it has all three."""
    lacks = []
    if not (isinstance(entry.get("exception"), str) and entry["exception"].strip()):
        lacks.append("`exception` (the reason, in words)")
    if entry.get("reason_kind") not in REASON_KINDS:
        lacks.append("`reason_kind` (one of %s)" % _KINDS_LIST)
    if entry.get("pm") != PM_APPROVED:
        lacks.append("`pm: \"%s\"`" % PM_APPROVED)
    return lacks


def unknown_form_violations(root) -> list:
    """C21 of every HOOKS.json entry (merged with its hand fields) whose form is `unknown`: no form takes the line, and its exception row, if it
    has one, is not complete (G63). Not left out by a declared exception: the exception row is what turns `unknown` into `excepted`."""
    import hooks_list      # imports this module: loaded here, not at the top
    root, found = Path(root), []
    for folder in hooks_list.folders(root):
        for e in hooks_list.expected(root, folder):
            if e["form"] != "unknown":
                continue
            text = e["line"].strip() or "<%s> %s" % (e["kind"], _squeeze(e.get("removed", "")))
            row = any(k in e for k in ("exception", "reason_kind"))
            detail = ("its exception row is incomplete, it lacks %s" % ", ".join(excepted_lacks(e))) if row else "no form takes it and its entry has no exception row"
            found.append(Violation("C21", folder, e["file"], e["function"], text, _key("C21", folder, e["file"], e["function"], text), detail))
    return _unique(found)


def contract_violations(root) -> list:
    """Every rule the series breaks now, ordered by key. See the module's rules C1..C11, T1..T3. The violations of a
    declared exception (G35: HOOKS.json entry with `exception` and `pm: "approvato"`) are left out: a violation is
    left out when every hook it concerns is one."""
    import hooks_list      # imports this module: loaded here, not at the top
    excepted = {(folder, hooks_list.identity(e)) for folder, e in hooks_list.declared_exceptions(Path(root))}
    anchored = {(folder, hooks_list.identity(e)) for folder in hooks_list.folders(Path(root))
                for e in hooks_list.expected(Path(root), folder) if e.get("anchor") and e.get("why")}

    def end_anchor(v):      # G23/G30/G33: the last statement of a block, declared with its `anchor` and `why`
        return (v.rule == "C9" and bool(v.ids) and re.search(r"placement=(end_of_block|function_top)", v.detail) is not None
                and all((v.folder, i) in anchored for i in v.ids))

    kept = [v for v in _analyse(root)[1]
            if not (v.ids and all((v.folder, i) in excepted for i in v.ids)) and not end_anchor(v)]
    # port-06: a declared exception does not leave these out; they judge the exception itself (C20 too: no exception moves a line)
    return sorted(kept + hooks_list.missing_test_violations(root) + marker_violations(root) + rewrite_violations(root)
                  + locals_violations(root) + namespace_violations(root) + unknown_form_violations(root), key=lambda v: v.key)


# --------------------------------------------------------------------------- the debt list
def entry_of(v: Violation) -> dict:
    return {"key": v.key, "rule": v.rule, "folder": v.folder, "file": v.file,
            "text": _squeeze(v.text)[:120]}


def load_debt(path: Path) -> list:
    path = Path(path)
    return json.loads(path.read_text(encoding="utf-8")) if path.is_file() else []


def debt_text(entries: list) -> str:
    return json.dumps(sorted(entries, key=lambda e: e["key"]), indent=1, ensure_ascii=False) + "\n"


def write_debt(path: Path, entries: list) -> None:
    Path(path).write_text(debt_text(entries), encoding="utf-8", newline="")


def update_debt(entries: list, violations: list, init: bool = False) -> list:
    """The debt after `hook-debt`: with init, every violation of now; without, only the entries that
    still occur (a list never grows by itself)."""
    if init:
        return [entry_of(v) for v in violations if v.rule not in NEVER_DEBT_RULES]
    now = {v.key for v in violations}
    return [e for e in entries if e["key"] in now]


def debt_problems(violations: list, debt: list, main_debt: list | None) -> list:
    """The check, as a list of Failure: a violation not in the debt (the fix is the rule's: the list never adds), an entry that no
    longer occurs, an entry main does not have (the list only shrinks against main; main_debt None: main has no list yet)."""
    found = []
    now = {v.key: v for v in violations}
    listed = {e["key"] for e in debt}
    for key in sorted(k for k in listed if k.split("|", 1)[0] in NEVER_DEBT_RULES):
        found.append(fail("tools/hook-debt.json",
                          "it lists %s, and the rules %s are never debt" % (key, "/".join(NEVER_DEBT_RULES)),
                          "delete the entry (`python tools/engine.py hook-debt` drops it) and fix the hook: a C12 to C17 by an engine change "
                          "or by its HOOKS.json exception, a C18 by moving the hook or by its `quiet_anchor_why`, a C20 by `python tools/engine.py export`", D_HOOK03))
    for key in sorted(set(now) - listed):
        found.append(violation_failure(now[key]))
    for key in sorted(listed - set(now)):
        found.append(fail("tools/hook-debt.json", "it lists %s, which no longer occurs in the series" % key,
                          "run `python tools/engine.py hook-debt`: it drops the entries that are gone", D_HOOK03))
    if main_debt is not None:
        main_keys = {e["key"] for e in main_debt}
        main_rules = {e["rule"] for e in main_debt}
        for key in sorted(k for k in listed - main_keys
                          if not (k.split("|", 1)[0] in INTRODUCED_RULES and k.split("|", 1)[0] not in main_rules)):
            found.append(fail("tools/hook-debt.json", "it has %s, which main's list does not have: the debt only shrinks" % key,
                              "delete the entry from the list and fix the hook (`hook-debt` never adds one)", D_HOOK03))
    return found


def debt_summary(entries: list, top: int = 15) -> str:
    by_rule, by_folder = {}, {}
    for e in entries:
        by_rule[e["rule"]] = by_rule.get(e["rule"], 0) + 1
        by_folder[e["folder"]] = by_folder.get(e["folder"], 0) + 1
    out = ["%d violations in the debt list" % len(entries), "per rule:"]
    for r in sorted(by_rule):
        out.append("  %-4s %4d  %s" % (r, by_rule[r], RULES[r].text))
    out.append("per folder (%d of %d):" % (min(top, len(by_folder)), len(by_folder)))
    for f, n in sorted(by_folder.items(), key=lambda x: (-x[1], x[0]))[:top]:
        out.append("  %4d  %s" % (n, f))
    return "\n".join(out)


# --------------------------------------------------------------------------- the docs generated from the tables
# `python tools/engine.py docs --write` writes, `--check` compares: a section between a begin and an end marker of a doc is the
# output of one function below, so a doc never restates a rule, a form or a G code that the tables above state.
GENERATED = {}          # doc path (from the repository root) -> ((section name, function that returns the section's text), ...)


def _cell(text: str) -> str:
    return text.replace("|", "\\|").replace("\n", " ")


def forms_section() -> str:
    """The table of the hook forms (FORMS_TABLE)."""
    rows = ["| Form | Where | Looks like |", "|---|---|---|"]
    rows += ["| `%s` | %s | %s |" % (form, _cell(where), _cell(looks)) for form, where, looks in FORMS_TABLE]
    return "\n".join(rows) + "\n"


def rules_section(decision: str) -> str:
    """The rules of RULES that belong to `decision`: id, the broken state, the fix."""
    rows = ["| Rule | Broken state | Fix |", "|---|---|---|"]
    rows += ["| %s | %s | %s |" % (r.id, _cell(r.text), _cell(r.fix.replace("{folder}", "<folder>").replace("{file}", "<file>")
                                                           .replace("{detail}", "<detail>")))
             for r in RULES.values() if r.decision == decision]
    return "\n".join(rows) + "\n"


def rules_index_section() -> str:
    """Which decision each rule belongs to."""
    by_decision = {}
    for r in RULES.values():
        by_decision.setdefault(r.decision, []).append(r.id)
    rows = ["| Decision | Rules |", "|---|---|"]
    rows += ["| [%s](decisions/%s.md) | %s |" % (d.split("-", 2)[0] + "-" + d.split("-", 2)[1], d, ", ".join(ids))
             for d, ids in by_decision.items()]
    return "\n".join(rows) + "\n"


def codes_section() -> str:
    """The G codes that the messages and the code of the hook tools name, in words (EXPLAIN)."""
    rows = ["| Code | Meaning |", "|---|---|"]
    rows += ["| %s | %s |" % (code, _cell(text)) for code, text in sorted(EXPLAIN.items(), key=lambda x: int(x[0][1:]))]
    return "\n".join(rows) + "\n"


def _hook02_rules_section() -> str:
    return rules_section(D_HOOK02)


GENERATED["docs/STRUCTURE.md"] = (("hook-forms", forms_section), ("hook-rules", rules_index_section), ("message-codes", codes_section))
GENERATED["docs/decisions/hook-02-shape-and-contract.md"] = (("hook-02-rules", _hook02_rules_section),)


def _markers(name: str) -> tuple:
    return ("<!-- generated:%s begin: written by `python tools/engine.py docs --write` from tools/hook_contract.py; do not edit -->\n" % name,
            "<!-- generated:%s end -->" % name)


def _read(path: Path) -> str:
    with open(path, encoding="utf-8", newline="") as f:
        return f.read()


def generated_docs(root) -> tuple:
    """-> (new texts by doc path, failures): each doc with its generated sections rewritten from the tables, and a Failure for a
    doc that is missing or has no markers for a section."""
    root, texts, found = Path(root), {}, []
    for rel, sections in GENERATED.items():
        path = root / rel
        if not path.is_file():
            found.append(fail(rel, "the doc is missing, and it holds generated sections (%s)" % ", ".join(n for n, _ in sections),
                              "restore the file from git", D_TABLES))
            continue
        text = _read(path)
        for name, make in sections:
            begin, end = _markers(name)
            start = text.find("<!-- generated:%s begin" % name)
            stop = text.find(end)
            if start < 0 or stop < start:
                found.append(fail(rel, "the section `%s` has no begin and end markers" % name,
                                  "add the two lines `%s` and `%s` where the section goes, then run `python tools/engine.py docs --write`"
                                  % (begin.strip(), end), D_TABLES))
                continue
            text = text[:start] + begin + make() + text[stop:]
        texts[rel] = text
    return texts, found


def docs_main(root, argv: list) -> int:
    """`engine.py docs --write` writes the generated sections of the docs; `--check` fails when one differs from the tables."""
    root = Path(root)
    if argv not in (["--write"], ["--check"]):
        print(fail("python tools/engine.py docs", "the arguments are %r, not --write or --check" % " ".join(argv),
                   "run `python tools/engine.py docs --write` to write the sections or `docs --check` to compare them", D_TABLES))
        return 2
    texts, found = generated_docs(root)
    for rel, text in sorted(texts.items()):
        path = root / rel
        now = _read(path)
        if now == text:
            continue
        if argv == ["--write"]:
            path.write_text(text, encoding="utf-8", newline="")
            print("wrote %s" % rel)
        else:
            found.append(fail(rel, "a generated section differs from what tools/hook_contract.py generates",
                              "run `python tools/engine.py docs --write` and commit the doc; never edit a generated section: "
                              "edit RULES, FORMS_TABLE or EXPLAIN in tools/hook_contract.py", D_TABLES))
    for f in found:
        print(f)
    if not found:
        print("ok: the generated sections of %d docs are current" % len(GENERATED))
    return 1 if found else 0
