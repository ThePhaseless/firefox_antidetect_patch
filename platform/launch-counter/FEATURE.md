# platform/launch-counter

Category: other
Prefs: none (the counter is mandatory: no preference gates it and none moves it)
Test: node:juggler/tests/the_launch_counter_starts_from_one_category_entry_at_final_ui_startup.test.mjs; browser/components/tests/unit/test_stealth_launch_counter.js (xpcshell: test_sends_one_plain_get_to_the_fixed_address, test_old_prefs_neither_stop_it_nor_move_it, test_a_failed_request_is_swallowed, test_the_module_reads_no_preference, test_the_category_fires_the_counter); wrapper:tests/test_the_launch_counter_is_one_plain_get_before_any_page_e2e.py::test_the_browser_sends_one_plain_get_to_the_counter_before_any_page

## What it does

An anonymous launch counter. Once per browser process, at the end of
BrowserGlue._beforeUIStartup (final-ui-startup, before any page can exist),
Firefox runs the `browser-before-ui-startup` category; our manifest registers
StealthLaunchCounter.fire() in it. fire() sends one GET with no payload,
credentials omitted and cache no-store to a fixed release asset whose download
count is the global launch counter. Errors are swallowed inside fire() (a throw
of fetch and a rejection of its promise); the category runs each entry on its
own, so a module that does not load is logged by the browser and reaches nothing
else. The address is a constant of the module, the same in every binary. It adds
traffic of our own and removes nothing of Firefox's. The disclosure is in the
README of the tree (STEALTH_README.md, one pointer line in README.md). The build
round refuses a package without the module, or without the manifest line that
starts it (`scripts/validate_release.py`).

## Hooks in Mozilla files

- `browser/components/moz.build`: two lines, after the closing `]` of the list:
  `EXTRA_JS_MODULES += ["StealthLaunchCounter.sys.mjs"]` and
  `EXTRA_COMPONENTS += ["StealthLaunchCounter.manifest"]` (registration).
- `browser/components/tests/unit/xpcshell.toml`: the entry of the test, the last
  line of the file after an empty line.

`BrowserGlue.sys.mjs` is as in the tag.

## Our own files

- `browser/components/StealthLaunchCounter.sys.mjs`
- `browser/components/StealthLaunchCounter.manifest`
- `browser/components/tests/unit/test_stealth_launch_counter.js`

## Shape

chosen: hooks=2 files=2 removed=0 conflicts=0; category line in BrowserComponents.manifest: hooks=3 files=3 removed=0 conflicts=0; why a manifest of our own adds no line to a list that Mozilla edits and hooks one Mozilla file less.

The other shape is the same category entry written in `browser/components/BrowserComponents.manifest`, next to Mozilla's `browser-before-ui-startup` entries, instead of in `StealthLaunchCounter.manifest`.
`browser/components/moz.build` would still need the module registered and `xpcshell.toml` the test, so it hooks three Mozilla files instead of two, to save one file of ours.
Firefox 160.0.1 adds entries to that manifest, while a manifest of our own is read the same way at build time and no release of Mozilla can touch it.
