# platform/release

Category: own files only
Prefs: none read directly
Test: scripts/test_make_seal.py (the Playwright window), scripts/test_check_upstream_source.py (the source record)

## What it does

Two data files of the release, read by CI.

- `browser/config/stealth_playwright_range.txt`: the supported Playwright window,
  minimum and maximum, one per line. `scripts/make_seal.py` reads it into the
  seal (publish.yml passes it with `--playwright-range`); an unreadable file is
  an error, with no default.
- `browser/config/upstream_source.txt`: the version, repository and hg changeset
  the retail of this version says it was built from. `.mozconfig` reads it into
  the official build's source stamp, and `scripts/upstream_toolchain.py` picks the
  toolchain lock of that tag. `scripts/check_upstream_source.py` (with `--online`
  in checks.yml) refuses a version that is not the tree's or values that differ
  from Mozilla's build record. Every port to a new Firefox updates it.

## Hooks in Mozilla files

None.

## Shape

chosen: hooks=0 files=0 removed=0 conflicts=0; the two values written in the workflows that read them: hooks=0 files=0 removed=0 conflicts=0; why one data file for each value is read by the build and by its check, while values written in the workflows would be copies to keep equal.

Neither shape touches a Mozilla file. A port updates `upstream_source.txt`, and `scripts/check_upstream_source.py` refuses values that are not the tree's.

## Our own files

- `browser/config/stealth_playwright_range.txt`
- `browser/config/upstream_source.txt`
