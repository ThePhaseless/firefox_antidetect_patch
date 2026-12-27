# Moving the series to another Firefox version

For whoever does the next move, an engineer or an LLM agent. No script does it: each conflict is a decision about what Mozilla changed and where our line belongs now. This file gives the order of work, the commands, and what each kind of break means.

Start with `python tools/engine.py` (no argument): it prints the state of the series, every command with one line, and `next:`, the command to run now. Every command that stops ends with `next: <the exact command>`.

`OLD` is `mozilla_tag` in `UPSTREAM.json`, `NEW` the target tag (the commands below read them as shell variables, `OLD=FIREFOX_...`). `<source>` is the source repository (`--source`, or the environment variable `FIREFOX_SOURCE`). Commands run in the root of this repository. `<R>` is the number of the engine release: the last published `firefox-<R-1>` plus one. It counts our releases, not Firefox versions.

Rules behind it: [port-01](decisions/port-01-one-run.md), [port-02](decisions/port-02-stable-retail-of-the-target.md), [port-03](decisions/port-03-births-ledger.md), [hook-02](decisions/hook-02-shape-and-contract.md), [backport-01](decisions/backport-01-upstream-code-as-is.md), [port-04](decisions/port-04-backport-as-commits.md), [port-07](decisions/port-07-quiet-anchors.md), [port-09](decisions/port-09-the-next-port-runs-dry.md), [port-10](decisions/port-10-the-shape-is-argued.md), [mirror-01](decisions/mirror-01-copied-mozilla-glue.md), [series-02](decisions/series-02-every-folder-states-its-relation-to-mozilla.md), [series-01](decisions/series-01-export-is-the-only-writer.md), [hook-03](decisions/hook-03-budgets-and-debt-only-go-down.md), [hook-04](decisions/hook-04-one-test-per-hook.md), [ci-01](decisions/ci-01-builds-from-main-or-latitude-branches.md). The hook forms are in [STRUCTURE.md](STRUCTURE.md).

## What can break, and what tells you

| Layer | Breaks when | You learn it from |
|---|---|---|
| Hooks (`hooks.patch`) | Mozilla changed the lines next to ours, or removed the code | `port`: the list of conflicts |
| Function wraps and our own code that calls Mozilla APIs | A renamed body (`<Name>_Mozilla`) or a Mozilla function we call changed its signature | The step `Pre-build static checks (prebuild)` of the job `rebuilds` of `checks.yml` (seconds), then the compile-only candidate |
| Backports of a Mozilla commit | The tag already contains the commit | `port`, and `check --against <NEW>`, both on the PC only: no job runs this test |
| Vendored backports (`third_party/rust/`) | Mozilla vendors another revision, or regenerated a checksum | `check` (the vendored revision is no longer in the patch; job `rules` of `checks.yml`), then `port`, which replays the commits |
| Behaviour | A hook applies and compiles, but the value is now born somewhere else | The hook's own test, which has a negative control (`HOOKS.json`, rule [hook-04](decisions/hook-04-one-test-per-hook.md)) |
| Network births | Mozilla added a place that creates a request, or changed the context handling around one | `births.py`: NEW, CHANGED, MOVED, GONE. It runs on GitHub, in the step `The birth points of a request, against the ledger` of the job `rebuilds` of `checks.yml`, and at the end of `port` on the PC |
| Mirrored code | Mozilla changed, moved or removed a region that a file of ours copies (every row of `tools/mirror-ledger.json`) | `mirrors.py` (prebuild check 14: it runs on GitHub, in the step `Pre-build static checks (prebuild)` of the job `rebuilds` of `checks.yml`; `port` runs it at the end on the PC): reread the region at the tag, update our copy, then run `mirrors.py --accept` on the PC ([mirror-01](decisions/mirror-01-copied-mozilla-glue.md)) |
| Values pinned to the old retail | The retail of the new version gives another value | The re-measure of step 10, and the retail parity checks of the build |

## 1. Choose the tag

Only an official stable release tag: `FIREFOX_<major>_<minor>_RELEASE` or `FIREFOX_<major>_<minor>_<patch>_RELEASE`, digits only. Never a beta (`b<k>` in the name) and never an ESR tag. The series is the retail of that version.

You need a clone of the source repository that has both tags. CI fetches the tag from `mozilla_repository` of `UPSTREAM.json`, so it must exist there. To add a tag:

```
git -C <source> fetch --depth 1 <mozilla_repository> refs/tags/$NEW:refs/tags/$NEW
```

`port` needs git 2.40 or later (`git merge-tree --write-tree --merge-base`).

**The next release is measured before it is chosen.** `tools/next-tag.json` pins it and lists the folders that do not merge onto it; the job `port-dry` of `checks.yml` keeps that list true on every pull request and candidate ([port-09](decisions/port-09-the-next-port-runs-dry.md)). The port to the pinned tag pins the release after it in the same change.

## 2. Measure before changing anything

```
python tools/engine.py drift --to $NEW --source <source>
```

Run it on the PC: it reads the source repository.

It prints one line per file we patch that Mozilla changed between the two tags (`changed`, `DELETED by Mozilla`, `added`; the folders that patch it in parentheses), then `N of our M patched Mozilla files changed between OLD and NEW`. Only those files can conflict. It reads the `inventory` of the MANIFEST.json files, so it does not see a Mozilla function our own code calls: step 6 does.

`python tools/engine.py numbers` prints what the port has to replay, against the previous release tag (`--since` for another): hooks, lines added and removed in Mozilla files, Mozilla files, exceptions, anchors `deferred` and `only-place`.

## 3. Port: one run, every conflict

```
python tools/engine.py port --to $NEW --source <source>
```

Run it on the PC: it writes the port branch in the source repository. The births and mirrors it runs at its end are the same checks that GitHub runs in the job `rebuilds` of `checks.yml`.

- It applies the series on `OLD`, then replays each folder in the order of `SERIES` on `NEW` with a three-way merge (`git merge-tree`, the old layer as the base). A conflicted folder still gets its commit, titled `<folder> (CONFLICT: <files>)`, with markers in the files, and the run goes on.
- The result is the branch `port/<NEW>` in `<source>`: one commit per folder. `--head <branch>` names it otherwise. A branch that exists is refused unless you pass `--force`, which rebuilds it (its commits are lost).
- A file whose conflicts are additions only is resolved by itself: every line of the base is still there, in order, both in Mozilla's side and in ours, and the result is Mozilla's plus our lines (moz.build lists stay sorted). It prints `RESOLVED <folder> (additions only): <files>`; read those in the diff of the branch. A line of Mozilla's changed or removed where we add is never resolved. The last word on what is left is `by hand: N folder(s): ...`.
- It prints `CONFLICT <folder>: <files>` per conflict and a total: `N folders moved from OLD to NEW, N clean, N with conflicts (N files)`.
- A backport of a Mozilla commit whose change the tag already holds is printed as `FAIL <folder>: the tag NEW already contains the backport of <file> (commit <sha>): take the backport out of the series`. Take it out in step 4.
- Before it merges anything it stops when a folder's `FOLDER.json` has a `fixed_in` at or before `NEW` ([series-02](decisions/series-02-every-folder-states-its-relation-to-mozilla.md)). Review each folder first (its `upstream` is the bug): drop it (remove its change on the source branch; `export` removes the folder with its `FOLDER.json`) or rebase it onto Mozilla's fix and change or delete its `fixed_in`; then run `port` again.
- It writes `mozilla_tag` (`NEW`) and `source_branch` (the branch it made) in `UPSTREAM.json` itself, once the branch exists, whether or not there are conflicts: it knows both, so no step types them. `export` writes `exported_from` and `exported_tree`. A port run again after this finds `NEW` as `mozilla_tag` and stops: name the old tag with `--base <OLD>` and pass `--force` to rebuild the branch.
- It ends with the births of the new tag against `tools/birth-ledger.json` (step 7). Exit code 1 for a conflict, a backport already in the tag, or a red birth scan; it then ends with `next:` (the export, once the branch is resolved).

## 4. Resolve, on `port/<NEW>`

The branch is written without a checkout. Check it out where you can work:

```
git -C <source> worktree add <dir> port/<NEW>
```

Resolve each file listed as a conflict, `git add`, commit on the branch. A folder's own files (`<folder>/src/`) rarely conflict, because Mozilla has no file at their path; one that does is renamed on our side. Where Mozilla renamed a file we patch, the new file needs an inventory record and a `tools/layout.py` entry; `export` stops until both exist.

| What Mozilla did | What to do |
|---|---|
| Edited a line next to ours (a guard, a notice, an include, a member, a `moz.build` list) | Take Mozilla's line and put ours back as it was: a guard or notice stays the first statement of the function, an include stays in our block after Mozilla's, a `VAR += [...]` stays after the closing `]` |
| Added a line at the same spot as our registration | Keep both: ours in a block of its own after Mozilla's, separated by an empty line; in a `moz.build`, after the closing `]` of the list |
| Renamed what our line names (the host function, a member, a parameter, a type) | Follow the rename in our line and in our function, then in `HOOKS.json` if it names the field |
| Changed the expression we wrap (`wrap-expression`) | Read the new expression. Wrap it, unchanged inside our call, only if the value is still born there |
| Changed the signature of a function we wrap (`wrap-function`) | Follow it in the renamed body `<Name>_Mozilla` and in our `<Name>`, which keeps the same parameters; `prebuild` check 2 compares them |
| Changed the line that gives a default (`declared-value`) | Take Mozilla's line; put our value back on it only if that line still gives the default. A pref is declared once |
| Changed the statement an `anchor` hook follows | Read the statement named in `anchor` in `HOOKS.json`; put the hook right after it, or after what replaced it. If a guard or a wrap now says the same, use that form |
| Removed or moved the code the hook sits in | Find where the value is born now and hook there; the folder's `FEATURE.md` says why the value mattered. If nothing decides it any more, the hook goes and its test tells whether the feature still holds. A folder that owns nothing is removed by `export` |
| A vendored backport (`third_party/rust/`) | Nothing is merged: `port` replays the commits of its `BACKPORT.json` on the revision the new tag vendors and puts the result on the branch, in a commit of its own, over what the merge made of those paths. It prints the commits the revision already has and the commits that do not apply. Run `python tools/backport_replay.py record --source <source> --tag <NEW> --folder <folder>`: it sets `vendored` and, on each commit the revision has, `contained_in`. A commit that does not apply is rebased in a clone of the upstream repository onto the revision (`git rebase`, then `git format-patch`), its patch file replaced in `commits/` and its `sha256` updated; then run `python tools/backport_replay.py report` until it has no conflict ([port-04](decisions/port-04-backport-as-commits.md)) |
| A `.cargo-checksum.json` | Regenerate, never merge: the replay writes it with `tools/regen_checksums.py` (the sha256 of each file of the crate the commits changed; `package` stays as Mozilla has it) |
| A backport of a Mozilla commit the tag already has | Restore its files to the tag's (`git checkout <NEW> -- <file>`) so the branch no longer changes them, and delete its record from the `inventory` of its folder's MANIFEST.json. `export` removes the folder |
| A numbered space (flag bits, enums, IDL constants) now uses a value of ours | Move our constant in our own file to a value Mozilla leaves free, and keep its test ([hook-05](decisions/hook-05-no-values-in-mozilla-numbered-spaces.md)) |

Where a hook moves, or a new one is placed, take the anchor with the least churn among the places its form allows (rule [port-07](decisions/port-07-quiet-anchors.md)): `churn.py --write` in step 5 gives the churn of every hunk, and the ones in the band need a reason.

Never grow a hook to make it fit: the extra lines go into the folder's own files. Never copy Mozilla's new lines into our files: a copy stops following Mozilla, and nothing conflicts the next time.

## 5. Export and prove

`UPSTREAM.json` says `NEW` and the branch of step 3: `port` wrote them, and `export` takes the tag as its base and refuses a head that does not descend from it. Then run these on the PC, in this order. They are the WRITE commands: each one writes a file of the series (`verify` writes nothing but needs the source repository), and the file goes into the commit. None of them is a verdict: the verdict is the job `gate` of `series.yml` on the pushed commit. The last line, `check`, is the quick look after `export` and not a condition.

```
python tools/engine.py export --source <source>
python tools/engine.py verify --source <source>
python tools/churn.py --source <source> --write
python tools/engine.py range-diff --source <tags-repo> --old-series origin/main --fetch --write
python tools/engine.py hook-debt
python tools/engine.py shrink-budget
python tools/engine.py check --source <source> --against $NEW
```

- `export` writes the series and runs no test and no check ([series-01](decisions/series-01-export-is-the-only-writer.md)); the round of the pushed branch runs them (`series.yml` calls `checks.yml`), and its red names the rule. The job `rules` of `checks.yml` runs `tools/tests` and `check` on the commit. A text only a later step can write (the empty `anchor`, `notes` or `hookable` of an inventory record the export derived, the churn rows of a hunk it moved) is red in `check` until it is written: fill the fields by hand, and run `python tools/churn.py --source <source> --write`.
- `verify` must print `identical`. On GitHub the same proof is the step `The Mozilla tag from Mozilla, the series applied, the declared tree` of the job `rebuilds` of `checks.yml`: `materialize` stops when the tree is another one.
- `range-diff --write` writes `ports/range-diff.txt`, the one file that says what the port did to every folder ([series-02](decisions/series-02-every-folder-states-its-relation-to-mozilla.md)). Run it on the PC after `export`; the CHECK half, `range-diff --check`, runs on GitHub in the job `range-diff` of `checks.yml`. `<tags-repo>` is a directory of its own that `--fetch` makes a partial clone of Mozilla's repository in, or `<source>` when it already has both tags (then without `--fetch`). Read it before the pull request: a `!` is a layer whose patch changed (the diff of the patches is under it), `<` and `>` a layer that went or came.
- `churn.py --write` runs on the PC and recomputes `tools/churn.json` for `mozilla_tag` (now `NEW`); commit the file. The CHECK half, `churn.py --check` (byte for byte), runs on GitHub in the job `churn` of `checks.yml` ([port-07](decisions/port-07-quiet-anchors.md)). `<source>` needs the 9 tags (`FIREFOX_<N-8>_0_RELEASE` to `NEW`); a missing one is named with the `git fetch --depth 1` that adds it. Then place every moved hook at the quietest anchor its form allows, `churn.py --write` again, and read the band: a hunk in it needs `quiet_anchor_why`. Expect every `deferred` reason of the old port to be red (rule C18): move the hook there, or replace it with an `only-place` reason.
- `hook-debt` and `shrink-budget` run on the PC: they write `tools/hook-debt.json` and the two budget files, and only downward. Their CHECK half (a violation not in the list, an entry that no longer occurs, a budget above main's) is `check`, in the job `rules` of `checks.yml`.
- A hook whose text changed lost its hand fields: fill them as `check` asks ([STRUCTURE.md](STRUCTURE.md), HOOKS.json; [hook-04](decisions/hook-04-one-test-per-hook.md)). `python tools/engine.py hooks-list` (WRITE: PC) rewrites every `HOOKS.json` from the `hooks.patch` files alone.
- `check --against <NEW>` runs on the PC, as the quick look after `export`. It tries each backport of a Mozilla commit against the tag, to find one the tag already contains, and replays the commits of each vendored backport on the revision the tag vendors ([backport-01](decisions/backport-01-upstream-code-as-is.md), [port-04](decisions/port-04-backport-as-commits.md)). On GitHub only the replay of the vendored backports runs, in the step `The vendored backports, replayed on the Mozilla tag` of the job `rebuilds` of `checks.yml`. The test of a Mozilla-commit backport that the tag already contains runs only on the PC, in `port` and in `check --against`: no job runs it. `check` reads `origin/main` for the budgets and fetches it once if it is missing.

## 6. Before any build: `prebuild`

The step `Pre-build static checks (prebuild)` of the job `rebuilds` of `checks.yml` runs `tools/prebuild.py` on every pull request and every push to main. It runs on GitHub; on the PC only `port` runs part of it (births, mirrors). It answers in seconds, from git objects, with no checkout and no compiler, what a failed build says an hour later. `--tag` defaults to `mozilla_tag`, so it follows the export of step 5. One line per problem: `FAIL <where>: <what>; <how to fix>`, or `WARN <where>: cannot tell: <what>` where the text does not decide, or `NOTE <where>: cannot tell: <what>` where checks 10 and 11 cannot see a case (neither changes the exit code). Exit code 1 if any FAIL.

| Check | What it proves |
|---|---|
| 1 hook link | Each hook calls a function of ours that is declared, included by the host file, defined, built, with the right number of arguments and namespace |
| 2 rename | Each `<Name>_Mozilla`: the declaration is renamed, the original name is defined by us with the same parameters, no Mozilla file calls the renamed body directly |
| 3 Mozilla tokens | The Mozilla lines the series rewrites or removes are the ones the recorded forms allow |
| 6 our files | Every source of ours is compiled or shipped by a build file; no two share a name. `--tree <full checkout>` also runs that tree's build-file check |
| 7 gtest suites | Every gtest suite of ours is in `tools/gtest-suites.json`, the one list the candidate runs |
| 9 binding headers | Every `mozilla/dom/<X>Binding.h` that a file of ours or a hook line includes is generated by a `.webidl` file of the tree; the fix names the header of the webidl that declares the interface |
| 10 this from a const member | A hook line inside a const member function does not pass `this` to a function of ours whose parameter is a non-const pointer or reference; a case the text does not show is a NOTE naming the hook |
| 11 refcounted on the stack | A file or test of ours does not build a refcounted class (`NS_INLINE_DECL_REFCOUNTING`, `NS_DECL_ISUPPORTS`, a private or protected destructor) on the stack: `RefPtr<T> x = new T(...)` or `MakeRefPtr<T>(...)` |
| 14 mirrors | Each region of `tools/mirror-ledger.json` is as the ledger pins it at the tag, our file has its `STEALTH-MIRROR(<id>)` marker, and the comment of the marker cites no line numbers |

Checks 4, 5 and 8 (`--base`) compare the head with a branch on the same tag, the form of a rework between two exports. Across two tags they would list everything Mozilla changed, so leave `--base` out. Fix a FAIL in our own files; the hook stays one line.

## 7. Births

```
python tools/births.py --repo <source> --rev port/$NEW
```

(`--tree <dir>` scans a tree on disk instead. The scan is a CHECK and runs on GitHub; the PC runs it at the end of `port`, and to write the ledger.) Every place the tree creates a channel, a socket, a lookup or a speculative connection must be in `tools/birth-ledger.json` with a verdict reviewed by hand. The output lists:

| State | Meaning | What to do |
|---|---|---|
| `NEW` | A site the ledger does not have | `--skeleton` prints a ledger entry for each, verdict `review`. Read the code, decide `ok`, `hooked`, `accepted`, `dead` or `fix` with its reason, and write it into the ledger by hand |
| `CHANGED` | Same site, but its statement or its context handling changed | Read the function; if the verdict still holds, `--accept-changed` rewrites the signature of every changed entry (read each one first) |
| `MOVED` | Same statement and context in another file | Copy the verdict after reading it |
| `GONE` | A ledger entry with no site | `--prune` |
| `INVALID` | An entry that breaks the grammar, or a `hooked` verdict whose hook is gone | Fix the entry or restore the hook |

The `tag` of the ledger is derived by `births.py` from `mozilla_tag` of `UPSTREAM.json`; no step types it. Exit 0 is clean, 1 is a problem, 2 means only open items (`fix`) remain. `port` runs it at its end on the branch, and the step `The birth points of a request, against the ledger` of the job `rebuilds` of `checks.yml` runs it on every pull request and every push to main. Read its list, and write the ledger on the PC with `--skeleton`, `--accept-changed` and `--prune`; the ledger file goes into the commit, and the job `rebuilds` is the verdict.

The birth scan of the job `rebuilds` must be green on the series pull request ([port-03](decisions/port-03-births-ledger.md)).

## 8. The compile-only candidate

Push the series to a branch `latitude/<name>` born from `main` ([ci-01](decisions/ci-01-builds-from-main-or-latitude-branches.md)). Then:

```
gh workflow run release.yml --ref latitude/<name> -f kind=candidate -f stop_after=objects
```

Both legs (Linux and Windows x86_64) compile the objects of every directory the series touches, then stop: no link, no package, no gtest, no gate. All the errors of all the directories come out in one run, listed by file in the summary. Fix each error in our files; if a hook is the cause, in its form, never by adding lines to it. Push again; a newer push cancels the older run.

A port that adds or removes library sources, `moz.build` entries, symbols or assembly (new tag or not) is tried with `-f stop_after=link`: the same, then the browser's build up to the link of its binaries and libraries, where a missing symbol or a bad relocation shows ([ci-01](decisions/ci-01-builds-from-main-or-latitude-branches.md)).

## 9. The core of the new version

The core is the package that declares the identity values the engine reads. It follows the engine, so the same move happens there, on a branch of its own:

- **The engine it serves.** Until its own seal exists, a port branch of the core carries a declaration file at its root naming the engine commit and the upstream version. The tests that read the engine's source use it; a test refuses the file once the seal pins that engine.
- **The seal** (`seal.json` in the core's package directory). It pairs the core with one engine build, is generated by `scripts/make_seal.py` in the release, and is copied in with `gh release download firefox-<R> -p seal.json`. Never edit it by hand. The version, the binary name and the user agent derive from it.
- **The branding** (`branding/SOURCE.json` and the archives). The core regenerates them from Mozilla's tree: `python scripts/gen_branding_archives.py --mozilla <checkout with the tag> --tag $NEW`. A test fails while `SOURCE.json` names another tag than the engine's.
- **The WebGL extension lists.** The core's tests hold the official lists per Firefox version, and `WebGLExtensionID` order (`dom/canvas/WebGLTypes.h`) that `getSupportedExtensions()` follows. Edit them by hand from a measurement of the new retail, in a page, on a real Windows machine: the set the retail reports for WebGL and WebGL2, in the engine's order.
- **The graphics device data** (`_fpforge/data/win_gfx_devices.json`): the blocklist outcome the official build gives each device, measured on the official build of the new version.
- **The language list.** The core builds the default language list per locale from `locale_service_default_accept_languages` (`intl/locale/rust/locale_service_glue/src/lib.rs`). Compare that function between the tags and update the core's table where it changed.
- **The core under the checks.** The `rebuilds` job of `checks.yml` checks out the core the wrapper pins ([ci-05](decisions/ci-05-a-candidates-references-are-one-consistent-set.md)) and runs its checks against the tree this repository materializes. Nothing is moved by hand: the wrapper's pin must name the core version made for the new tag before the pull request.

Run the full candidate (step 11) with `core_ref` set to that core branch and `wrapper_ref` to a wrapper ref that pins the version of the core.

## 10. Re-measure what was pinned to the old retail

The series is the retail of the new version. Each of these is a value measured once on the old retail. Measure it again on the official build of the new version, with a fresh profile and no automation, and change it only where it differs.

| What | Where | How measured |
|---|---|---|
| The retail's source: `version`, `repo`, `changeset` | `platform/release/src/browser/config/upstream_source.txt` | From Mozilla's build record of the release (`archive.mozilla.org/pub/firefox/candidates/<version>-candidates/build<N>/.../firefox-<version>.json`: `moz_source_repo`, `moz_source_stamp`). `python scripts/check_upstream_source.py --online`, run in the materialized tree and by `release.yml` before the build, refuses another version and compares the values with that record |
| The retail's rustc and PGO profile | `scripts/upstream_toolchain.py` | Derived from `upstream_source.txt` through Mozilla's own task index: nothing to type. After the build, `scripts/toolchain_parity.py` compares compilers and code-generation options with the retail's `about:buildconfig`; a difference that stays goes in `toolchain_parity_exceptions.json` with its reason |
| The retail's files a page can read | `scripts/stock_parity.py` | Downloads the complete MAR of the same version and platform and verifies it against the release's `SHA256SUMS`, then compares every file a page can load. A difference a page cannot see goes in `stock_parity_exceptions.json` with its measurement; a stale declaration fails |
| Archive names `firefox-<version>-stealth-*` | `scripts/linux_release.sh`, `scripts/make_release.sh`, and the core's version from the seal | `python scripts/check_release_naming.py` (run by `release.yml`) lists each name that is not the version of `browser/config/version_display.txt` |
| The xpcshell lock of unmodified Mozilla files | `scripts/ci/xpcshell_support.json` | `python scripts/ci/xpcshell_run.py lock --git <source> --series <this repository> --out scripts/ci/xpcshell_support.json` (WRITE: it runs on the PC), from the source tree, then commit it on the source branch and export again. Its sha256 are those of the files at the new tag |
| WebGPU features and limits | `fingerprint/webgpu/adapter-declaration/FEATURE.md` (declared by the core, clamped to the real adapter by the engine) | `adapter.features` and `adapter.limits` on the retail, headed, on Windows 11; compare with the Linux answer the engine gives |
| Graphics feature statuses | `platform/declaration-gate/FEATURE.md` and the core's device data | Mozilla's `MOZ_GFX_SPOOF_*` variables on the official build, then `nsIGfxInfo.getFeatureStatus` for each live feature of `widget/GfxInfoFeatureDefs.inc` |
| First-run prefs (terms of use, data-reporting notice) | `platform/prefs/FEATURE.md`, the core's declaration, the test `tools/tests/test_first_run_is_the_cores.py` | A fresh profile on the retail: whether a modal or a notice appears, and the minimum terms-of-use version the retail reads |
| Storage quota | `fingerprint/hardware/storage-quota/FEATURE.md` (the hook sits in `EstimateOp::GetResponse`) | `navigator.storage.estimate().quota` on the retail, and whether the function the hook sits in changed |
| Canvas text hashes | `fingerprint/fonts/idwr/FEATURE.md` (the wrapper's canvas text test) | The RGBA hashes of the canvas text cases on the retail, per case |
| Speech voices | `fingerprint/media/speech-voices/FEATURE.md` (the wrapper's voices test) | `speechSynthesis.getVoices()` on the retail: names, order, the default |
| Popup position | `fingerprint/screen-window/popup-position/FEATURE.md` | `screenX` and `screenY` of a popup opened with no position, at three display scales |
| Window frame | `fingerprint/screen-window/geometry/FEATURE.md` (the frame is declared by the core) | `outerWidth - innerWidth` and the content origin of a popup and of a maximized window on the retail |
| Media decode and encode answers, WebRTC codecs, system colours | the core's data | `decodingInfo` for the codecs the core declares, and the system colour keywords, on the retail |

## 11. Full candidate, release, merge

On the `latitude/<name>` branch, the whole run. It always runs the gtests: `release.yml` has no `gtests` input, and GitHub refuses a dispatch that passes one.

```
gh workflow run release.yml --ref latitude/<name> -f kind=candidate -f core_ref=<core branch> -f wrapper_ref=<wrapper ref>
```

It builds both legs, runs the gtests (the default `gtest_filter` is every suite of ours), the retail parity checks of step 10, the drive gate with the core and the wrapper you named, and the named hook tests. It publishes nothing: the gate seals the binary with a local seal named `firefox-<R>-candidate`. Every red is read; a red that depends on the binary is fixed in the engine, one that does not, where it is. The run id is in the run's URL. Its `asset-*` archives are kept 7 days.

After a green full candidate, the release is published from that candidate's build, with no second build. Dispatch `republish.yml` from the same branch, at the commit the candidate built:

```
gh workflow run republish.yml --ref latitude/<name> -f build_run_id=<candidate run id> -f release_tag=firefox-<R> -f wrapper_ref=<sha> -f core_ref=<sha>
```

It checks the tag, runs the gate again on the candidate's archives with the refs you give (the gate includes `package-ab`), and creates the draft release `firefox-<R>` with the archives, `checksums.txt`, `source-commit.txt`, `series-commit.txt` and `seal.json`. The gtests and the named hook tests are the candidate's own: this workflow does not run them. The `series_commit` of the seal is the commit the candidate built (`series-commit.txt` of its run). `wrapper_ref` and `core_ref` default to `main`.

Check the draft before anything else. A draft is not visible to `gh release download`: read its assets by id through the API.

```
gh api repos/oss-invisible/firefox_antidetect_patch/releases --jq '.[] | select(.draft and .tag_name=="firefox-<R>") | .assets[] | "\(.id) \(.name)"'
gh api -H "Accept: application/octet-stream" repos/oss-invisible/firefox_antidetect_patch/releases/assets/<id> > seal.json
gh api -H "Accept: application/octet-stream" repos/oss-invisible/firefox_antidetect_patch/releases/assets/<id> > checksums.txt
gh api repos/oss-invisible/firefox_antidetect_patch/actions/runs/<candidate run id> --jq .head_sha
```

For each name in `assets` of `seal.json`, its `sha256` must be the one in `checksums.txt`; `series_commit` must be the `head_sha` of the candidate run.

Then merge: a pull request from the series branch into `main`, with `series.yml` green (its `gate` job requires the call of `checks.yml`: `rules`, `rebuilds`, `noreply-identity` and `tree`). Merge it with a merge commit, never a squash or a rebase: `series_commit` of the seal must stay reachable from `main`. `package-ab` of the next candidate fetches the `series_commit` of the published seal by its sha, and `tools/engine.py apply` rebuilds the engine commit from it. When a green run has built the same tree, a candidate gates those bytes again instead of compiling (`scripts/ci/reuse_run.py`).

Then publish the draft, with its tag on the merge commit:

```
gh release edit firefox-<R> --target <merge commit> --draft=false
```

Copy `seal.json` of that release into the core (step 9), remove the core's engine declaration file, and release the core and the wrapper against it.

The other path is `kind=release`, which builds again and does not reuse the candidate's build:

```
gh workflow run release.yml --ref main -f kind=release -f release_tag=firefox-<R>
```

It builds, gates, runs the gtests and the named hook tests, and makes `seal.json` and the draft `firefox-<R>`, as above.

## 12. Close

- `FEATURE.md` and the hand fields of every folder whose hook moved or changed ([hook-04](decisions/hook-04-one-test-per-hook.md)).
- [NEXT.md](NEXT.md) rewritten with the measure of the version after this one (the output of step 2 for it), or emptied.
- `docs/` describes only what is now ([repo-07](decisions/repo-07-one-fact-one-place.md)): a decision that changed is rewritten in its place.
