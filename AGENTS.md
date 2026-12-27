# The engine as a patch series

This repository is a Firefox engine kept as a patch series on a Mozilla tag: one folder per feature,
applied in the order of `SERIES`. The tag and the source branch are in `UPSTREAM.json`.
The series is exported from a Firefox repository (the source repository: `--source`, or the
environment variable `FIREFOX_SOURCE`) and rebuilt on the tag by `verify` and by CI. `export` runs no
test and no check: the round of the pushed branch runs them (series-01).
A folder with a `CLOSED.json` owns one directory of the tree (its `dest`) whose files are in a
private repository, pinned by commit and hash. A command given those files (`--closed <dest>=<dir>`)
rebuilds the whole tree; one not given them rebuilds the tree without that directory and prints
`<dest> not verified: no closed source given` (series-01, "Closed directories").

Start from `docs/README.md`. Every rule lives in `docs/` only.

## Commands

Every command below says where it runs. There are two classes, and only two.

- WRITE: it runs on the PC, after `export`, because it writes a file of the series or reads the source repository, which exists only there. A file it writes goes into the commit.
- CHECK: it runs on GitHub, in the round of the pushed branch (`series.yml` calls `checks.yml`), in the job named on its line. The verdict is the job `gate` of `series.yml` on the exact commit. No command of this class is a condition on the PC.
- The one exception on the PC: `python tools/engine.py check` right after `export`, as a quick look. It is not a verdict and not a condition.

```
python tools/engine.py status          # PC: has the source branch moved since the last export?
python tools/engine.py apply --head <branch> [--force] [--closed <dest>=<dir>] [--require-closed]   # PC, in the source repository: the tag plus one commit per folder
python tools/engine.py export          # WRITE (PC): write the series from the source branch
python tools/engine.py verify [--closed <dest>=<dir>] [--require-closed]   # WRITE class (PC: it reads the source repository): rebuild the tree from the series and compare: "identical" or red; with a closed directory not given, "identical ... outside the closed directories <dest>". On GitHub the job `rebuilds` of `checks.yml` does the same with `materialize`
python tools/engine.py check [--against <tag>] [--closed <dest>=<dir>]   # CHECK: the series' own rules, offline; the job `rules` of `checks.yml` runs it with `tools/tests` on every pull request and every push to main; on the PC only as the quick look after `export`; --against also tries the backports on a tag
python tools/open_defects.py --file tools/open-defects.json --regressions tools/regressions.json --kind release   # CHECK: red while a known defect is open; the job `open-defects` of `checks.yml` and the publication run it on the files of main
python tools/engine.py materialize --into <dir> [--closed <dest>=<dir>] [--require-closed]   # CHECK (GitHub): the tag, the series applied, the tree checked out; the jobs `rebuilds` and `tree` of `checks.yml` run it
python tools/engine.py hooks-list      # WRITE (PC): rewrite every HOOKS.json from the series (export does it too)
python tools/engine.py hook-debt [--summary]     # WRITE (PC, after `export`): drop resolved entries of tools/hook-debt.json; --summary counts them. The check half (a violation not in the list, an entry that no longer occurs, an entry main's list lacks) is `check`, job `rules`
python tools/engine.py hook-locals     # CHECK: hooks that pass a local of Mozilla's function, read from the tag; the job `rebuilds` of `checks.yml` runs it
python tools/engine.py shrink-budget   # WRITE (PC, after `export`): lower the budgets to the lines the patches carry now. The check half (a budget above main's) is `check`, job `rules`
python tools/engine.py drift --to <tag>          # PC: our patched Mozilla files that Mozilla changed up to the new tag
python tools/engine.py port --to <tag> [--closed <dest>=<dir>]   # WRITE (PC): every folder merged three-way onto the new tag, then the birth points and the mirrors
python tools/closed.py pin --folder <folder> --dest <dest> --repo <owner/name> --path <path in the repo> --checkout <checkout>   # WRITE (PC): write the folder's CLOSED.json from a clean checkout of the private repository
python tools/engine.py range-diff --source <repo> [--old-series <ref>] [--fetch] [--write|--check]   # ports/range-diff.txt: the old series' layers on its tag against this series' on its tag (partial clone). `--write` is WRITE (PC, after `export`, at a port); `--check` is CHECK, job `range-diff` of `checks.yml`
python tools/engine.py births --tree <dir>       # CHECK: same as tools/births.py: birth points against tools/birth-ledger.json; the job `rebuilds` of `checks.yml` runs it
python tools/births.py --tree <dir> [--skeleton | --accept-changed | --prune | --tsv out.tsv]   # birth-point scan (CHECK: job `rebuilds`) and ledger upkeep (`--skeleton`, `--accept-changed`, `--prune` are WRITE: PC, after reading each entry)
python tools/prebuild.py --head <branch> [--base <branch>] [--folder <folder>] [--checks 1,3] [--json out.json]   # CHECK: the static checks before a build (also `engine.py prebuild`); the job `rebuilds` of `checks.yml` runs them on every pull request and every push to main
python tools/mirrors.py --source <source> [--accept]   # the copies of Mozilla's code against the tag (also `engine.py mirrors`; prebuild check 14). Without `--accept` it is CHECK: job `rebuilds` of `checks.yml`, step prebuild. `--accept` is WRITE (PC, after rereading the region)
```
