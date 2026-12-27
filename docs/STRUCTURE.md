# Structure

Where each kind of change goes. The engine is Firefox as a patch series on a Mozilla tag (`UPSTREAM.json`): one folder per feature, applied in the order of `SERIES`.

## The layers

| Layer | What it is | Where | Registered in |
|---|---|---|---|
| Our own files | `Stealth*` code and its tests, stored byte for byte | `<folder>/src/<tree path>` | Nothing: the folder that holds `<folder>/src/<path>` owns it; a new file is placed once with `export --own` |
| A closed directory | One directory of the Firefox tree (`dest`) that the tag does not have and whose files are in a private repository | Not in the series: the folder holds `<folder>/CLOSED.json`, which pins them (`repo`, `path`, `commit`, `tree_sha256`, `gtest_suites`) | `<folder>/CLOSED.json`, written by `python tools/closed.py pin` |
| Hooks | One-line changes to Mozilla files, each with `STEALTH-HOOK(<folder>)` on the line | `<folder>/hooks.patch` | the `inventory` of the folder's `MANIFEST.json` (one record per Mozilla file that the folder holds lines of) and `layout.FEATURES` |
| Backports | Upstream code carried until the tag has it | `platform/backports/<name>/` (a Mozilla commit, or the upstream commits of a vendored crate that no feature of ours needs); vendored code under `third_party/rust/` in the folder that needs it | `BACKPORT.json` in the folder |

A folder holds `hooks.patch`, `src/`, `MANIFEST.json`, `FEATURE.md`, `HOOKS.json` and `FOLDER.json`. A folder that owns a closed directory holds a `CLOSED.json` too, and no file of that directory under `src/` nor in `MANIFEST.json` ([series-01](decisions/series-01-export-is-the-only-writer.md), "Closed directories"). A folder with a `BACKPORT.json` has no `FOLDER.json`, and a `HOOKS.json` only when it holds hooks of ours (see HOOKS.json below). Rules: [backport-01](decisions/backport-01-upstream-code-as-is.md), [series-02](decisions/series-02-every-folder-states-its-relation-to-mozilla.md).

## Which folder

| The change is | Folder |
|---|---|
| What a page can observe | `fingerprint/<surface>/<name>` |
| What the automation protocol needs from Gecko | `automation/<name>` |
| Proxies, SOCKS, DNS over HTTPS | `network/<name>` |
| A service turned off at birth ([stillborn-01](decisions/stillborn-01-only-what-changes-the-installed-browser.md)) | `stillborn/<name>` |
| The build, branding, CI, repository tooling | `platform/<name>` |
| A Mozilla commit carried ahead | `platform/backports/<name>/` |
| A fix tied to one Firefox version, with its reason to expire | `port/<name>` |

The groups are the order the series is applied in (`layout.GROUP_ORDER`). A new Mozilla file we modify needs an inventory record and a `layout.FEATURES` entry; a new file of ours that no folder holds under `src/` yet is placed once, `export --own <path or dir/>=<folder>`, and the folder that holds it owns it from then on. `export` stops until both exist.

## Which rung

Take the first that gives the same result.

| Rung | What | Mozilla files touched |
|---|---|---|
| 1 | A pref Firefox already reads, a value declared by the core, a build option | none |
| 2 | Our own code | one registration line |
| 3 | A guard or a notice at the top of a function | one line |
| 4 | A wrap of a function or of an expression | one line rewritten |
| 5 | An anchor inside a function, only for a value Mozilla computes halfway | one line, with `anchor` and `why` in `HOOKS.json` |

Rules: [hook-01](decisions/hook-01-own-code-first.md), [hook-02](decisions/hook-02-shape-and-contract.md).

## Hook forms

The value of `form` in `HOOKS.json`. Any other shape is a contract violation. The table is written from `FORMS_TABLE` in `tools/hook_contract.py` by `python tools/engine.py docs --write` (WRITE: it runs on the PC, after `export`). The test `tools/tests/test_hook_rules_table.py` compares the sections with the generator on GitHub, in the job `rules` of `checks.yml`.

<!-- generated:hook-forms begin: written by `python tools/engine.py docs --write` from tools/hook_contract.py; do not edit -->
| Form | Where | Looks like |
|---|---|---|
| `guard` | First statement of a function | `if (StealthX(this, aArg, &rv)) return rv;`; with a value to return (G15) the guard returns it; in JavaScript `if (stealthX(this, aArg)) { return; }` (G66); it may leave by `goto <label>;` of Mozilla's own cleanup (G67) |
| `notice` | First statement of a function | `StealthX(this, aArg);`, in JavaScript `stealthX(this, aArg);`: one call and nothing else (a `try { ... } catch {}` around it is more than the call and is no notice) |
| `wrap-expression` | The line where the value is born | Mozilla's expression, unchanged, inside our call (the whole expression, or a sub-expression of the line, with our extra leading arguments such as `this, `): `return StealthX(<expression>);`; over several lines (G53) one line of ours opens the call with the marker on it, Mozilla's lines between stay unchanged, and the closing line is Mozilla's plus our `)` and the marker |
| `wrap-function` | The signature line | Mozilla's `Foo` becomes `Foo_Mozilla` (G1) or another suffix such as `FooAsDrawn`; our `Foo` calls it and treats the result, and the one-line declarations and the internal calls take the same new name (G2); or the called function is replaced and exactly one plain argument of ours is added (G29, G9) |
| `wrap-call` | The line of a call | The called identifier `Foo` becomes `StealthFoo`, same arguments (G29); or one argument of ours, a Stealth call, is added to a call of Mozilla's line (G9) |
| `declared-value` | The line that gives a default | The value on Mozilla's line is replaced: a literal in place of a literal (in any language: a Python line too), or one STEALTH_ macro in place of one literal or one macro of Mozilla's |
| `registration` | Includes, build files, declarative files | `#include "StealthX.h"` in a block of ours after Mozilla's; `VAR += ["StealthX.cpp"]` after the closing `]` of a `moz.build`; one line in `.ipdl`, `.webidl`, `components.conf`, `jar.mn`; a forward declaration `class X;` or a file-scope declaration of a function of ours (G40); and, of ours (G64): a moz.build `include("StealthX.mozbuild")` or `include("stealth.build")`, a line of a test manifest `.toml` that names a test of ours (`["test_stealth_x.js"]`), a Rust module declaration of ours (`pub mod stealth_x;`, `#[path = "stealth_x.rs"] mod stealth_x;`, `#[cfg(test)] mod stealth_tests;`), one line of a `.md` that imports or links our own file (`@STEALTH_X.md`, `[text](STEALTH_X.md)`) |
| `member` | A Mozilla class | One declaration after an existing member, never the last in the block; of ours (G65): a data member of a Stealth type or named `mStealth...`, whose initializer, if any, is only a call of ours (`StealthX mStealth;`, `uint32_t mStealthId = StealthId();`, and for a Stealth type the braces of its constructor, `StealthX mStealth{mContent};`), a Rust field of ours with its initializer (`stealth_x: T,` and `stealth_x: T::empty(),`, both in the file), a one-line accessor of ours (`bool StealthIsX() const { return mX; }`) |
| `shadow` | Top of a function | `const auto GetX = StealthGetX;` (G21: our value under a Mozilla name) |
| `scope` | First statement of a function | One local of a Stealth-named type, built by its arguments, that lives to the end of the function: `StealthXScope s(this, aArg);`, `const StealthXAnswer a(*this, aArg);` (G60); mid-function the same line is an anchor |
| `rewire` | A new line after the line where the value is born | One line of ours that passes a variable through one call of ours and assigns it back: `x = StealthX(this, x);`, `out = stealth_long_path(out)`, in Rust only `let backends = stealth_x(backends);` (one call of ours, `stealth_` prefix, whose one argument is the variable it shadows; never `let mut`, a type or more than the call) (G61); a line that replaces a Mozilla line is no rewire, it is a rewrite (C12) |
| `parameter` | A declaration of a chain: definition, declaration, `.idl`, `.webidl` | Exactly one trailing parameter of ours added to Mozilla's parameter list on its line (`(nsIPrincipal& aSubject)`, `, double aLatency`), or the extended attribute `[NeedsSubjectPrincipal]` that makes the binding add it (G62); the recogniser is the one of rule C15, and the rewrite is judged by C12 and C15 as before |
| `anchor` | Right after a named Mozilla statement, mid-function (last resort) | `StealthX(this, &locale);` or `if (StealthX(this)) return rv;`; as the last line of a block or of a JS module (G30, G33) it carries its `anchor` and `why` in HOOKS.json |
| `excepted` | A line that no other form takes | The line has no form and its HOOKS.json entry has the complete exception row: `exception` (why), `reason_kind` (expression, declaration, macro or skip) and `pm` (G63, G35); with the row incomplete the form is `unknown` (rule C21) |
<!-- generated:hook-forms end -->

## Hook rules

Every rule of the contract is one entry of `RULES` in `tools/hook_contract.py`, with its broken state, its fix and the decision it belongs to; the decision's file holds it. This table says which decision holds which rules.

<!-- generated:hook-rules begin: written by `python tools/engine.py docs --write` from tools/hook_contract.py; do not edit -->
| Decision | Rules |
|---|---|
| [hook-02](decisions/hook-02-shape-and-contract.md) | C1, C2, C3, C4, C5, C6, C7, C8, C9, C10, C16, C17, C20, C21 |
| [hook-05](decisions/hook-05-no-values-in-mozilla-numbered-spaces.md) | C11 |
| [port-06](decisions/port-06-hooks-only-add.md) | C12, C13, C14, C15 |
| [port-07](decisions/port-07-quiet-anchors.md) | C18 |
| [hook-04](decisions/hook-04-one-test-per-hook.md) | C22, C23, T1, T2, T3 |
<!-- generated:hook-rules end -->

## Message codes

A message of the hook tools may name a G code: a case the code accepts. Each one is explained here and nowhere else (`EXPLAIN` in `tools/hook_contract.py`).

<!-- generated:message-codes begin: written by `python tools/engine.py docs --write` from tools/hook_contract.py; do not edit -->
| Code | Meaning |
|---|---|
| G1 | A function signature or a macro of Mozilla's is renamed on one line, `Foo` to `Foo_Mozilla` or to another suffix (wrap-function). |
| G2 | The one-line declarations and the internal calls of a renamed `Foo` are rewritten to the same new name as part of the same wrap. |
| G9 | One plain argument of ours, a Stealth call, is added to a call on Mozilla's line (wrap-call, wrap-function). |
| G15 | A guard with a value: `if (StealthX(this, aArg, &rv)) return rv;`, the guard returns the value our function computed. |
| G19 | No two files of ours share a basename: among the C, C++, JavaScript and Rust files of ours (but lib.rs, mod.rs, main.rs and build.rs), two with the same name in any folders fail prebuild, as soon as one of them is in scope, unless every one of them is a file media/ffvpx/stealth_ffmpeg_sources.sha256 lists whose sha256 is still the one written there (a byte for byte copy of FFmpeg). |
| G20 | A test must also be run by a round: a suite of tools/gtest-suites.json, a node job, a python step or a cargo step runs it (rule T3). |
| G21 | A shadow: `const auto GetX = StealthGetX;` at the top of a function gives Mozilla's name our value. |
| G23 | An anchor on the last statement of a block, declared with its `anchor` and `why`, is not a C9. |
| G29 | A call wrap: the called identifier `Foo` of Mozilla's line becomes `StealthFoo` with the same arguments; the qualifier may change only when the new last component is Stealth-named. |
| G30 | An anchor may be the last line of a block; it carries its `anchor` and `why` in HOOKS.json (rule T2). |
| G33 | An anchor may be the last line of a JS module; it carries its `anchor` and `why` in HOOKS.json (rule T2). |
| G35 | A declared exception: a HOOKS.json entry with the hand fields `exception` (the reason) and `pm: "approvato"` is a rewritten line no form can express; its violations of C1..C11, T1, T2 and T3 are left out and counted. |
| G40 | A forward declaration `class X;` (alone, or inside one namespace on one line: `namespace net { class X; }`) or a file-scope declaration of a function of ours is a registration. |
| G41 | tools/hook-names.json lists the functions that existed when rule C10 came; a hook may call them without the Stealth prefix, and a new function takes a Stealth name. |
| G50 | In a preprocessed pref file or a JSON file, where a trailing comment is impossible, a marker comment alone on the line before a directive is the marker of the directive: one hook. |
| G51 | Per Mozilla file, the lines the head removes or rewrites (the `-` lines of the diff against the tag) are not more than the base's, unless a HOOKS.json entry of the file carries `replaces` (one rewritten line standing for several hooks); prebuild check 8. |
| G53 | A wrap-expression over several lines: one line of ours opens the call (marker on it), Mozilla's lines between stay unchanged, the closing line is Mozilla's plus our `)` and the marker. |
| G60 | A scope: the first statement of a function is one local of a Stealth-named type built by its arguments (`StealthXScope s(this, aArg);`); the same line mid-function is an anchor (it carries its `anchor` and `why`, rule T2). |
| G61 | A rewire: an added line of ours (never a rewrite of a Mozilla line) that assigns a variable the result of one call of ours that takes the variable itself (`x = StealthX(this, x);`, `out = stealth_long_path(out)`); in Rust, where a `let` variable is not mutable, only the shadowing `let backends = stealth_x(backends);`: one call of ours (last component `stealth_...`, qualifiers `stealth_...`, `crate`, `super` or `self`, no turbofish) whose one argument is the variable, nothing else on the line, never `let mut` or a type; it names the variable it reassigns, so rule C16 does not read it as a local passed by a hook. |
| G62 | A parameter: one trailing parameter of ours is added to Mozilla's parameter list on its line, or the extended attribute `NeedsSubjectPrincipal` is added to a WebIDL member; rule C15 finds the parameter (the same insertion), and C12 and C15 judge the rewrite as before, so it still needs its exception row. |
| G63 | An excepted line: a line that no form takes and whose HOOKS.json entry has `exception`, `reason_kind` (one of expression, declaration, macro, skip) and `pm: "approvato"`; the form is written `excepted` by the tool, and C12 to C15 judge the exception itself. |
| G64 | Registrations of ours: a moz.build `include()` of a file named stealth (`.mozbuild` or `.build`), a test manifest `.toml` line that names a test with stealth in its name, a Rust module declaration of a module named stealth_*, and one `.md` line that imports or links a file named STEALTH_*. |
| G65 | Members of ours: a data member of a Stealth-named type, or named `mStealth...`, whose initializer is only a call of ours (for a Stealth type also the braces of its constructor, with no logic in them); a Rust field `stealth_x:` that has its initializer in the same file (and the initializer that has its field); a one-line accessor of ours `T StealthX() const { return mY; }` in a header. |
| G66 | A guard in JavaScript: `if (stealthX(this, aArg)) { return; }`, the call named stealth<What> or Stealth<What> and a block holding only the return. |
| G67 | A guard may leave by `goto <label>;` of Mozilla's own cleanup of the function instead of a return. |
| G68 | No file of ours under */src/ calls `GetHBFace(` but the one that defines our wrapper type StealthHBFace and StealthGetHBFace (GETHBFACE_ALLOWED_FILE): our code goes through StealthGetHBFace, whose result cannot be turned into a raw hb_face_t* from a temporary, because a direct call could dangle again, as it did in StealthDesignMetrics; Mozilla's files are not scanned (prebuild check 6). |
<!-- generated:message-codes end -->

## HOOKS.json

One per folder, beside `hooks.patch`, one entry per hook. A folder with a `BACKPORT.json` has one only for the hooks of its files that are not upstream code (category `backport`), and none for the upstream files. A hook's entry is in the HOOKS.json of the folder whose `hooks.patch` holds it, and that is the folder its marker `STEALTH-HOOK(<folder>)` names: a line whose marker names another folder is rule C20 (the export writes each line into the `hooks.patch` of its marker's folder). `check` fails when it differs from what the series generates: a hook lost in a merge does not pass silently.

| Fields | Written by | Meaning |
|---|---|---|
| `file`, `function`, `kind`, `form`, `line`, `removed` | `export` or `hooks-list` | The Mozilla file, the host function (the function whose signature is nearest above the block: git's section header of the hunk, or in a C or C++ file a nearer signature inside the hunk), `add` / `rewrite` / `delete` / `file`, the form, the added line, the Mozilla line it replaces |
| `test` | Hand | The test that proves the hook (grammar below); a hook with none is debt T1 |
| `red_on_old` | Hand | A hook that changes behaviour: the GitHub run (id or URL) where its test is red without it (rules C22 and C23, [hook-04](decisions/hook-04-one-test-per-hook.md)) |
| `anchor`, `why` | Hand | Form `anchor` only: the Mozilla statement it follows, and why a guard or a wrap is not enough (debt T2) |
| `own_function`, `renamed`, `calls_mozilla` | Hand | Read by `prebuild`: our functions to link-check besides `Stealth*`, a renamed Mozilla body besides `*_Mozilla`, a direct call of a renamed body that is allowed |
| `quiet_anchor_why` | Hand | A hook in the churn band of `tools/churn.py`: `{kind: only-place, why}` or `{kind: deferred, quieter}`, why no quieter anchor serves (rule C18, [port-07](decisions/port-07-quiet-anchors.md)) |
| `exception`, `reason_kind`, `untestable`, `replaces` | Hand | A declared exception to the contract with the kind of its reason (`expression`, `declaration`, `macro`, `skip`), a hook that cannot be tested, one rewritten line standing for several hooks; the first three count only together with the `pm` field. A line that no form takes and whose entry has `exception`, `reason_kind` and `pm` is written with the form `excepted`; with one of them missing its form stays `unknown` and is rule C21 |

A hook is identified by file, function, kind and normalized text. A hook whose text changes loses its hand fields and `check` asks for them again.

| `test` | Names | Checked by `check` (on GitHub, job `rules` of `checks.yml`) |
|---|---|---|
| `gtest:<Suite>.<Name>` | A `TEST` or `TEST_F` under some folder's `src/` | It exists |
| `node:<path>[#<title>]` | A node test of the tree, with its title | The file exists, the title is in it |
| `py:<path>::<name>` | A python test of ours (`::invariant:<name>` and `::case:<name>` for a check that is not a function) | The file exists and defines the name |
| `wrapper:<path>::<test>` | A test of the wrapper (`::<Class>::<test>`; a parametrized id `<test>[<params>]` is the function). Under `tests/` the name is a test function, because the junit of pytest holds nothing else (a case of a matrix is named by the function that runs it and written on the `Test:` line); `::invariant:<name>` and `::case:<name>` are for `wrapper:scripts/...` only | `check`: the format, and under `tests/` that the name is a test function. `python tools/hooks_list.py wrapper-refs --wrapper <dir>`, the candidate's first minutes, against the wrapper at the plan's `wrapper_commit`, for the references of every `HOOKS.json` and `FEATURE.md` and for the bare `test_x` names of a `Test:` line (which may also be a test of the series): the file exists, defines the name, and a round runs it (the whole unit run of the wrapper, a row of its `ci/required-suites.json` whose marker selects it, or a command of a workflow; for `scripts/`, also a workflow of the series). Exit 0 all resolve and run, 1 a miss, 2 cannot run |
| `cargo:<crate>::<test path>` | A rust test of a crate of ours | The format only |
| `xpcshell:<path>#<test>` | An xpcshell test | The file exists, the title is in it |
| `static:build/<script>.py` | A static check of the tree, for a hook that has no test which can turn red | The script exists under a folder's `src/build/` and names the file of the hook (itself, or in a `.json` beside it that it names); it has a `--self-test` in which taking the line of the hook out turns it red; `checks.yml` runs the script and its `--self-test` (else red) |

A test no round runs is debt T3. Rule: [hook-04](decisions/hook-04-one-test-per-hook.md).

## FEATURE.md and the code of ours

One `FEATURE.md` per folder says what the folder does now and, on its `Test:` line, the tests that prove it. Every name of ours, document and test it cites exists, and no line of it is left to be written; no function, message or flag of ours stays in the folder's `src/` or `hooks.patch` with nothing outside the tests running it ([repo-08](decisions/repo-08-no-unread-file-no-outside-reference.md)). Code of Mozilla's that a file of ours holds is a declared mirror, whether its comment says so or not ([mirror-01](decisions/mirror-01-copied-mozilla-glue.md)).

Its `## Shape` section compares the chosen shape of the folder's change with at least one other, `chosen: hooks=N files=N removed=N conflicts=N; <other shape>: hooks=N files=N removed=N conflicts=N; why <reason>`; a change to the folder's `hooks.patch` or `src/` needs it ([port-10](decisions/port-10-the-shape-is-argued.md)).

## FOLDER.json

One per folder without `BACKPORT.json`, directly in the folder, written by hand, once. It says whether the change is ours for good or a defect of Mozilla's, so that a port knows which folders should die when Mozilla fixes the defect. Rule: [series-02](decisions/series-02-every-folder-states-its-relation-to-mozilla.md).

| Shape | Meaning |
|---|---|
| `{"relation": "product", "on": <path>}` | Ours for good: Mozilla would not make the change. `on` is what switches it on: `"always"`, `"pref:<name>"`, `"juggler:<Domain.method>"` or a list of them |
| `{"relation": "defect", "upstream": "not-filed"}` | A defect of Mozilla's that nobody has reported |
| `{"relation": "defect", "upstream": "https://bugzilla.mozilla.org/show_bug.cgi?id=<N>"}` | The same, with the bug Mozilla has |
| the defect shapes plus `"fixed_in": "FIREFOX_<N>_<M>_RELEASE"` | The release that ships Mozilla's fix: at or before `mozilla_tag` `check` is red, at or before the target of a port `port` stops |
| the defect shapes plus `"cost": "memory"`, `"cpu"` or `"broken"` | The real cost of the defect for the user ([port-08](decisions/port-08-a-mozilla-defect-waits-for-the-port.md)): a defect that is new against `origin/main` has one, a product has none |
| any shape plus `"closed_callers": [<symbol>]` | In the folder that holds a `CLOSED.json`: the `*Stealth*` symbols of ours that only the closed files call (`tools/dead_code.py` accepts exactly these without a caller in the open code) |

No other key, no other value, no path and no other URL. A backport is derived from its `BACKPORT.json`, never written here. `export` neither creates nor edits the file.

## BACKPORT.json

One per backport folder, by hand. Besides the fields of its kind ([backport-01](decisions/backport-01-upstream-code-as-is.md), [port-04](decisions/port-04-backport-as-commits.md)) it carries `purpose` and `reason`: `purpose` is `feature` (code a feature of ours needs, the `reason` names the feature), `legacy-defect` (a backport of a defect of Mozilla's that main already carried, the `reason` names the defect; red on a `BACKPORT.json` that is new against `origin/main`) or `broken-defect` (the backport of a bug of `BROKEN_DEFECTS` in `tools/folders.py`, with `bug`, `"cost": "broken"`, the `reason` and `fixed_in`; red once `mozilla_tag` is at `fixed_in` or after it). Rule: [port-08](decisions/port-08-a-mozilla-defect-waits-for-the-port.md).

## Budgets and debt

Rule: [hook-03](decisions/hook-03-budgets-and-debt-only-go-down.md).

| File | Counts | Moves by |
|---|---|---|
| `tools/hook-budget.json` | Our lines per Mozilla file and folder (key `<file>\|<folder>`) | `shrink-budget` lowers it (WRITE: it runs on the PC, after `export`); a raise above `origin/main` needs a row in `tools/hook-budget-raises.json`, and `check` refuses it on GitHub, in the job `rules` of `checks.yml` |
| `tools/removed-budget.json` | Mozilla lines removed or rewritten per file and folder (key `<file>\|<folder>`); a missing key counts 0 | `shrink-budget` (WRITE: PC, after `export`; the CHECK half is `check`, job `rules`) |
| `tools/hook-debt.json` | Each place that breaks the contract today, keyed by rule, folder, file, function and a hash of the text (no line number) | `hook-debt` drops resolved entries and never adds one (WRITE: it runs on the PC, after `export`); `--summary` counts them; `check` refuses a violation not in the list, an entry that no longer occurs and an entry main's list lacks, on GitHub, in the job `rules` of `checks.yml` |
| `tools/hook-names.json` | Existing function names a hook may call without the `Stealth` prefix | Fixed; a new function is named `Stealth<What>` |
| `tools/birth-ledger.json` | Every place the tree creates a network request, with its verdict ([port-03](decisions/port-03-births-ledger.md)) | Hand, with `tools/births.py` (`--skeleton`, `--accept-changed`, `--prune` are WRITE: they run on the PC; the scan is a CHECK: the job `rebuilds` of `checks.yml` runs it) |
| `tools/mirror-ledger.json` | Each region of Mozilla's code that a file of ours copies on purpose, one row per region: our file and its marker `STEALTH-MIRROR(<id>)`, the Mozilla file, function and two anchors, `lines_at_tag` and `sha` of the region. Prebuild check 14 is red when the sha differs at the tag, the function or an anchor is gone, the marker is missing from the head, or the comment of the marker cites other lines than the tag has; `engine.py port` runs it at the end ([mirror-01](decisions/mirror-01-copied-mozilla-glue.md)). `check` is red on a comment of `src/` that claims a copy and has no marker (`tools/copies.py`) | Hand for the row; `tools/mirrors.py --accept` writes `sha` and `lines_at_tag` after our copy is reread (WRITE: it runs on the PC). Prebuild check 14 is the CHECK: the step `Pre-build static checks (prebuild)` of the job `rebuilds` of `checks.yml` runs it |

## tools

| File | What it is |
|---|---|
| `tools/copy-idioms.json` | The blocks of our code that are Mozilla's lines and no copy, rows `ours`, `sha`, `why`; prebuild check 19 reads it and the list only goes down ([mirror-01](decisions/mirror-01-copied-mozilla-glue.md)) |
| `tools/layout.py` | `GROUP_ORDER`; `FEATURES`: inventory feature name to folder; the owner of a file of ours, read from the `src/` trees (no table) |
| `<folder>/MANIFEST.json`, `inventory` | One record per Mozilla file the folder holds lines of ([repo-07](decisions/repo-07-one-fact-one-place.md)): file, category, feature, prefs, anchor, notes, hookable, verifier by hand (`check` refuses an empty anchor or notes, and a hookable that is not already-hook, movable or hard), the counts by `export` ([repo-06](decisions/repo-06-what-a-tool-can-write-a-tool-writes.md)) |
| `tools/gtest-suites.json` | Every gtest suite the series defines (files under `src/`, lines a `hooks.patch` adds, and the `gtest_suites` rows a `CLOSED.json` pins), each marked windows-only or linux-only where moz.build builds it on one platform, and, for a suite of both platforms, the sorted lists `windows_only_tests` and `linux_only_tests` of its tests built on one platform only (the `NOT_ON_TESTS` of `gtest_run.py` is read from them); the one list the candidate, rule T3 and prebuild check 7 read ([repo-06](decisions/repo-06-what-a-tool-can-write-a-tool-writes.md)) |
| `tools/unrun-tests.json` | The test files (python, node) that no round runs yet, rows `file`, `why`; `tools/tests/test_every_test_file_is_in_a_suite.py` derives the set a round runs from the workflows and `xpcshell_tests.json` and is red on a test file outside it and not listed; the list only shrinks against main (rule T34: a test no round runs is deleted) |
| `tools/closed.py` | The closed directories: it reads every `CLOSED.json`, computes `tree_sha256` (the sha256 of one line `<sha256 of the file>  <relative path>` per file, sorted), checks a directory against its pin, lays it into a tree, and `pin` writes `CLOSED.json` |
| `tools/export_paths.py` | The paths `export` writes in three classes (pure, mixed, own), which the rule «export commits are named `export:`» reads (`scripts/ci/export_commit_names.py`) |
| `tools/host-reads.json` | The WebGL parameters a page reads that are declared or constant, never read from the host (rows `pname`, `why`): prebuild check 12 is red on a host GL getter called with one of them under `dom/canvas` or `gfx/gl`, and green on a Stealth-named callee ([product-01](decisions/product-01-no-value-from-the-host.md)) |
| `tools/prefs-declared.json` | The preference changes a release declares against the latest published engine: rows `name, branch, type, value, reason, decided_by`, each read by the pm in its pull request. A row for a difference that only one system has also holds `os` (`linux` or `windows`) with `why_os`: it applies, and is stale, on that system only (`release-closed.yml` dumps Windows, so a stale `linux` row is red in the next candidate). The prefs job (`xpcshell.yml`, `xpcshell_run.py prefs-compare --declared`) applies them to the published baseline and still allows zero differences; a row the candidate does not hold, and a row the baseline already holds (stale: remove it at the release that published it), are red |
| `tools/no-seconds-exceptions.json` | The Python test cases that still hold seconds (a sleep, a threshold on an elapsed time, a literal timeout handed to a wait), rows `file, function, kind, why`; `tools/tests/test_no_seconds_in_tests.py` is red on a case not listed, on a row whose case is gone and on a row `origin/main` lacks ([test-01](decisions/test-01-no-seconds-in-tests.md)) |
| `tools/real-sites-exceptions.json` | The Python test cases that still hold a real site beside a check, or a real attempt with no `e2e` mark, rows `file, function, kind, why`; `tools/tests/test_real_sites_are_attempted_apart.py` is red on a case not listed, on a row whose case is gone and on a row `origin/main` lacks ([test-02](decisions/test-02-real-sites-apart.md)) |

## Who writes what

| File | Written by |
|---|---|
| `<folder>/hooks.patch`, `<folder>/src/`, `<folder>/MANIFEST.json` (with the `sha256` of every file under `src/`) | `export` |
| `<folder>/MANIFEST.json`, `inventory`: `added`, `removed`, `hunks`, `inline_logic_lines` of each record | `export` (from `hooks.patch`) |
| `tools/hook-budget.json`, `tools/removed-budget.json`: the entry of a (file, folder) patched for the first time | `export`, at the counted value |
| `tools/gtest-suites.json` | `gtest-list --write` (WRITE: it runs on the PC and needs the source), and `export`; prebuild check 7, in the job `rebuilds` of `checks.yml`, is red on a suite that is not in it |
| A folder that owns nothing any more | `export` removes it |
| `SERIES` | `export` |
| `UPSTREAM.json`: `exported_from`, `exported_tree`, and `exported_tree_open` (the same tree without every closed `dest`) when a folder has a `CLOSED.json` | `export` |
| `<folder>/CLOSED.json` | `python tools/closed.py pin` (WRITE: it runs on the PC), from a clean checkout of the private repository; never by hand |
| `HOOKS.json`: machine fields | `export`, `hooks-list` (both WRITE: they run on the PC) |
| `.github/workflows/*.yml` at the root | `export`: copies of `platform/ci/src/.github/workflows/`, except `series.yml` and `noreply-identity.yml`; `check` requires them identical (on GitHub, job `rules` of `checks.yml`) |
| `<folder>/FEATURE.md` | `export` creates it once from the inventory; then by hand |
| `HOOKS.json`: hand fields | By hand |
| `<folder>/FOLDER.json` | By hand (a folder without a `BACKPORT.json`); `export` never writes or edits it |
| `ports/range-diff.txt` | `range-diff --write` (WRITE: it runs on the PC), at every port; the job `range-diff` of `checks.yml` regenerates it and compares byte for byte |
| `<folder>/BACKPORT.json` and the upstream diff beside it | By hand |
| `UPSTREAM.json`: `mozilla_tag`, `source_branch` | `port` (WRITE: it runs on the PC): it writes both once its branch exists |
| `<folder>/MANIFEST.json`, `inventory`: feature, category, prefs, anchor, hookable, notes, verifier (`export` keeps them; a modified file with no record needs one written before the export) | By hand |
| `tools/layout.py`, `tools/hook-budget-raises.json`, `tools/hook-names.json`, `tools/birth-ledger.json`, `tools/host-reads.json`, `tools/copy-idioms.json`, `tools/prefs-declared.json`, `tools/unrun-tests.json` | By hand |
| `tools/mirror-ledger.json`: `sha`, `lines_at_tag` | `mirrors.py --accept` (WRITE: it runs on the PC), after reading the region at the tag and updating our copy |
| `tools/no-seconds-exceptions.json` | By hand, downward only |
| `tools/real-sites-exceptions.json` | By hand, downward only |
| `tools/hook-budget.json`, `tools/removed-budget.json` | By hand, downward; `shrink-budget` (WRITE: PC) |
| `tools/hook-debt.json` | `hook-debt` only (WRITE: PC) |
| `.github/workflows/series.yml`, `.github/workflows/noreply-identity.yml` | By hand |
| `AGENTS.md`, `docs/` | By hand |

## Every change

1. In the source repository, on the source branch: the change, its test, the commit. Before the code is written, the questions of [port-10](decisions/port-10-the-shape-is-argued.md) are answered. A copy of Mozilla's code is declared in this commit ([mirror-01](decisions/mirror-01-copied-mozilla-glue.md)); a name removed or renamed is searched in the folder's `FEATURE.md`.
2. Here, on the PC: `export`, which runs no test; the round of the pushed branch does, on GitHub ([series-01](decisions/series-01-export-is-the-only-writer.md)).
3. `verify` (PC, it needs the source repository): it must say `identical`. On GitHub the job `rebuilds` of `checks.yml` proves the same. With `--closed <dest>=<dir>` for every closed directory it compares the whole tree; without one it says `identical` outside the closed directories and prints `<dest> not verified: no closed source given`.
4. On the PC, after `export`: `churn.py --write` for a new or moved hook ([port-07](decisions/port-07-quiet-anchors.md)); `hook-debt` drops the resolved debt; `shrink-budget` after logic moved (WRITE commands; their CHECK half is `check`, in the job `rules` of `checks.yml`) ([hook-03](decisions/hook-03-budgets-and-debt-only-go-down.md)).
5. A folder `export` made anew has no `FOLDER.json`: write it (`product`, or `defect` with its `upstream`). Fill the hand fields of the touched `HOOKS.json` (`red_on_old`: the run where its test is red without the hook) and the `Test:` line of `FEATURE.md` ([hook-04](decisions/hook-04-one-test-per-hook.md)). The port to the pinned next release runs dry on the pushed branch ([port-09](decisions/port-09-the-next-port-runs-dry.md)).
6. `check`, right after the export, on the PC: the quick look, not a verdict and not a condition. The verdict is the job `gate` of `series.yml` on the pushed commit; its job `rules` of `checks.yml` runs `check` and `tools/tests`.
7. Commit here with the same title as the source commit.
