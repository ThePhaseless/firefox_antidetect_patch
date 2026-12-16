# prefs-01: every spoof goes through a pref

**Rule.** Every spoof is switched and parameterised by a pref under `zoom.stealth.*` (or `stealthfox.*`). The core declares the values; the engine reads them. The names are the contract with the core and are never renamed. A pref of ours is declared once: where Mozilla already declares a pref and we change its value, we change it on Mozilla's own line (a `declared-value` hook, [hook-02](hook-02-shape-and-contract.md)); our files declare only prefs Mozilla does not have. *Question:* which `zoom.stealth.*` or `stealthfox.*` pref switches this spoof, and where does the core declare its value and the engine read it (file:line each)?

A few declarations reach the engine as `STEALTHFOX_*` environment variables set at launch instead of prefs (among them `STEALTHFOX_WEBRTC_NETWORK`, `STEALTHFOX_PINGSENDER_ROUTE`, `STEALTHFOX_SECURITY_STATE`, `STEALTHFOX_FONT_MANIFEST`); their names are part of the same contract and are never renamed either. *Question:* which `STEALTHFOX_*` variable carries the declaration, and is its name unchanged against `origin/main`?

**Why.** A pref is the one channel the core already uses to hand the engine a declared value ([product-01](product-01-no-value-from-the-host.md)). The core checks the engine's source for every `zoom.stealth.*` name it emits, so a pref name is kept as one whole literal in our file, and a rename breaks the core's checks against the engine's source. A pref declared twice has a final value that depends on load order, which Mozilla changes without notice.

**Files.** `platform/prefs/src/modules/libpref/init/StealthPrefs.js` and `StealthPrefList.yaml` (our declarations), `platform/prefs/src/modules/libpref/StealthPrefSanitize.cpp` (the prefix is let through to content processes), the tests `test_stealth_prefs_declared_once.py` and `test_stealth_prefs_final_values.py` beside them, `platform/prefs/FEATURE.md`; the core's checks that read the engine tree run in the job `rebuilds` of `.github/workflows/checks.yml`.

**Don't.**
- Rename a `zoom.stealth.*` or `stealthfox.*` pref, or a `STEALTHFOX_*` variable. *Question:* does `git diff origin/main` show every pref and every `STEALTHFOX_*` variable name unchanged?
- Declare a pref in our files that Mozilla also declares. *Question:* does Mozilla declare any pref that our files also declare (grep both trees)?
- Build a pref name from pieces: the core looks for the whole literal. *Question:* does each pref name appear as one whole literal that the core can search for (file:line)?
