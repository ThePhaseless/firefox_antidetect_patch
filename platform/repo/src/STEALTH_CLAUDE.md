# This tree is not mozilla-central: it is our patched Firefox

Mozilla's instructions above apply; these come first when they contradict.

## You are in the only place where the source is changed

This is the source repository. Do not look for another and do not create
one: a build mirror only exists because Firefox compiles natively on each
system, and a pre-commit hook there refuses commits. The series repository
(`oss-invisible/firefox_antidetect_patch`) holds the same work as patches on
the Mozilla tag, produced from this tree with `tools/engine.py`
(`export`, `verify`, `check`).

There is a single `.mozconfig`, at the root, identical for both machines - and
it also decides what the CI builds, which has none of its own and only appends
the per-target options.

## Building

Firefox is compiled by CI (`release.yml`), not on a developer machine.

**The cost of a change depends on WHAT you touch, not on how much you write.** A
lone `.cpp` is cheap; a widely included header such as `dom/base/Element.h` rebuilds
most of the tree. When the same change can be made without touching such a header,
make that choice while writing the patch.

`.mozconfig`, at the root, is the only one: it decides what CI builds, which only
appends the per-target options. Touching it forces a reconfigure. The compile cache
(`sccache`, for Rust too) is declared there.

## Building in CI (`release.yml`)

- **Candidate** (`kind=candidate`): a run by hand from a branch; builds and runs the
  gate, publishes nothing. `republish.yml` publishes a candidate without
  recompiling.
- **Release** (`kind=release`): launched by hand from `main`; no build starts from a
  tag.
- `compile_cache` is `disk` (default: sccache over a folder that actions/cache saves
  and restores, one entry per leg) or `off` (a cold build).
- Every build runs with `--keep-going`: a failed run lists all the errors of the
  leg, not only the first.
- The decision lives in one place, `scripts/release_plan.py` (with its cases in
  `scripts/test_release_plan.py`); the workflows only read the plan.
- An empty `core_ref` means `main`. A new version of the engine passes the branch
  of the core that follows it: the surface check judges the branding that core
  declares.

## The two rules that break the product if ignored

1. **Every spoof comes from outside the engine**: a pref `zoom.stealth.*` or
   `stealthfox.*`, or `STEALTHFOX_*` for the binary/Juggler contract. Never values
   hardwired in C++ or in Python, and **never rename those prefs**: they are the
   contract between the binary and the wrapper.
2. **Look real, not "lose nothing".** A suppressed, blocked or empty signal is
   itself a clue and counts as a failure. Before writing "real browsers do
   this", test it on a retail Firefox of the same major version we declare.

## Where the rest is written

The design documents are NOT in this tree: they are kept outside it, in
the project's private documentation. They hold the list of our patches and
why, and the open bugs.

**Every change to the source updates those documents in the same piece of
work.**
