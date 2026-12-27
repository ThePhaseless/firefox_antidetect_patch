# platform/prefs

Category: other, prefs
Prefs: browser.translations.select.enable, juggler.locale.override, juggler.timezone.override, network.proxy.socks_password, network.proxy.socks_username, network.trr.stealth.roads, termsofuse.acceptedDate, termsofuse.acceptedVersion, ui.font.-moz-button, ui.font.-moz-button.size, ui.font.-moz-field, ui.font.-moz-field.size, ui.font.-moz-list, ui.font.-moz-list.size, ui.font.-moz-pull-down-menu, ui.font.-moz-pull-down-menu.size, ui.font.caption, ui.font.caption.size, ui.font.icon, ui.font.icon.size, ui.font.menu, ui.font.menu.size, ui.font.message-box, ui.font.message-box.size, ui.font.small-caption, ui.font.small-caption.size, ui.font.status-bar, ui.font.status-bar.size, zoom.stealth., zoom.stealth.audio.fp_noise, zoom.stealth.audio.max_channel_count, zoom.stealth.audio.output_latency_ms, zoom.stealth.audio.sample_rate, zoom.stealth.branding.archive, zoom.stealth.canvas.edge_tolerance, zoom.stealth.canvas.substitute_pixels, zoom.stealth.focus.ignore_os_deactivation, zoom.stealth.font.fontlist, zoom.stealth.fonts.generics, zoom.stealth.fonts.manifest, zoom.stealth.fpp.hw_seed, zoom.stealth.hw_concurrency, zoom.stealth.max_touch_points, zoom.stealth.media.decode_support, zoom.stealth.media.decoding_info, zoom.stealth.media.enumeration_ms, zoom.stealth.pointer.all, zoom.stealth.pointer.primary, zoom.stealth.screen.avail_device_height, zoom.stealth.screen.avail_device_width, zoom.stealth.screen.color_depth, zoom.stealth.screen.frame_border, zoom.stealth.screen.height, zoom.stealth.screen.maximized_ui, zoom.stealth.screen.popup_ui, zoom.stealth.screen.taskbar_px, zoom.stealth.screen.width, zoom.stealth.storage.quota_mb, zoom.stealth.text.coverage_ladder, zoom.stealth.text.freetype_antialias, zoom.stealth.text.freetype_hintstyle, zoom.stealth.text.system_quality, zoom.stealth.voices.list, zoom.stealth.webgl.extensions, zoom.stealth.webgl.float_params, zoom.stealth.webgl.int2_params, zoom.stealth.webgl.int_params, zoom.stealth.webgl.renderer, zoom.stealth.webgl.shader_output_language, zoom.stealth.webgl.shader_precisions, zoom.stealth.webgl.vendor, zoom.stealth.webgl2.extensions, zoom.stealth.widget.occlusion_tracking.enabled
Test: modules/libpref/test/test_stealth_prefs_declared_once.py (no pref of ours declared twice), modules/libpref/test/test_stealth_prefs_final_values.py (final values in load order, our defaults reach it through greprefs.js, the generator gets our list and group; each with the stock-Firefox reader as negative control), modules/libpref/test/gtest/TestStealthPrefSanitize.cpp (gtest StealthPrefSanitize.*: the prefix is allowed, names outside it are not, and Preferences serialises our string pref to a content process unsanitised), juggler/tests/geolocation_network_url_is_empty_by_default.test.mjs (geo.provider.network.url line), juggler/tests/the_resolver_chooses_by_context.test.mjs (the registry of the roads network.trr.stealth.roads is declared once, by its exact name)

## What it does

Changes a Mozilla pref value on the line where Mozilla declares it (translations
off; the empty geo.provider.network.url line on the same pattern belongs to
fingerprint/geolocation/no-host-provider), and adds the lines that make the
browser read our defaults: greprefs.js includes StealthPrefs.js after all.js (so
our defaults win), moz.build adds StealthPrefList.yaml as a second generator
input and the "juggler" and "stealthfox" groups to pref_groups (the first word of
the names our list declares; network.* and zoom.* are Mozilla's groups), and
Preferences.cpp lets "zoom.stealth." through to content processes.

The monospace font sizes of the Unix block are not set here:
fingerprint/fonts/font-list includes StealthWindowsFontPrefs.js there, which
declares the Windows values.

## Hooks in Mozilla files

- `browser/app/profile/firefox.js`: `pref("browser.translations.enable", false);` and `pref("browser.translations.select.enable", false);` (declared-value, one line each). Mozilla declares both twice (all.js false, firefox.js true, firefox.js loaded last); with false on firefox.js's own line the final value is false.
- `modules/libpref/greprefs.js`: `#include init/StealthPrefs.js` after `#include init/all.js` (registration). The marker is the line before: the preprocessor takes the rest of an `#include` line as the file name, so a trailing marker would break the include.
- `modules/libpref/moz.build`: `pref_groups += ["juggler", "stealthfox"]` after the closing bracket of the list, `gen_inputs += ["init/StealthPrefList.yaml"]` after Mozilla's `gen_inputs`, and `UNIFIED_SOURCES += ["StealthPrefSanitize.cpp"]` after Mozilla's list (registration).
- `modules/libpref/Preferences.cpp`: `#include "StealthPrefSanitize.h"` in a block of ours, and `if (StealthPrefAllowedInContent(aPref->Name())) return false;` in `ShouldSanitizePreference`, after Mozilla's diagnostic assert (guard as anchor: the assert keeps running for every name). The function, in `modules/libpref/StealthPrefSanitize.cpp/.h`, answers as an entry `"zoom.stealth."` of `sDynamicPrefOverrideList` would: a name with that prefix is not a `$$$` pref, no entry of `sRestrictFromWebContentProcesses` is a prefix of it, and every other branch answers false.
- `modules/libpref/test/gtest/moz.build`: `UNIFIED_SOURCES += ["TestStealthPrefSanitize.cpp"]` after Mozilla's list.

## Values changed on Mozilla's own lines

No pref of ours is declared twice: a Mozilla pref whose value we change is
changed on the line where Mozilla declares it, marked
`// STEALTH-HOOK(platform/prefs)` at the end of the line, and our files declare
only prefs Mozilla does not have (modules/libpref/init/StealthPrefs.js, included
by greprefs.js; StealthPrefList.yaml for static prefs). Enforced by
modules/libpref/test/test_stealth_prefs_declared_once.py.

### First run (terms of use, data-reporting notice)

The first-run state belongs to the core: invisible_core declares it on every host
(browser.preonboarding.enabled false, termsofuse.acceptedVersion,
termsofuse.acceptedDate, in user.js before the window exists). The engine leaves
Mozilla's lines: tools/tests/test_first_run_is_the_cores.py.

### browser.translations.enable and browser.translations.select.enable

Translations are off, which is all.js's value; firefox.js turns them on in
retail. With them on, TranslationsParent loads a language detector worker
(cld-worker.js) in the parent process for every page, which costs about 17 MB.
Translation is browser chrome and no web API exposes the pref. What a page can
observe (its document, the requests its server sees, the load times) is compared
with a retail Firefox that has translations on by
wrapper:tests/test_a_long_page_reads_the_same_with_translations_off_as_on_retail_e2e.py::test_a_long_page_in_another_language_reads_as_on_retail.

## Shape

chosen: hooks=9 files=5 removed=2 conflicts=0; an entry in sDynamicPrefOverrideList: hooks=7 files=5 removed=2 conflicts=0; why a row of a table has no form in the hook contract and would be an exception to it.

The other shape touches modules/libpref/Preferences.cpp: our prefix is one more row of Mozilla's list instead of a call to a function of ours.
It saves our source file, its build line and the test of the function.
