# platform/build-tools

Category: build, port-fix
Prefs: none read directly
Test: scripts/ci/test_stealth_build_tools.py (AbsoluteObjectPathsTest, including the link rule written by recursivemake.py, LongPathTest, JarFlatOutputTest, UnifiedNamesTest: the object path, the extended-length path, the jar.py line itself - the removal takes Mozilla's path, the open the hooked one - and the unified file names); scripts/ci/test_stealth_download_watchdog.py (the SDK download watchdog: cut file, timeout, unpicklable error, the call handed by the hook); both run by the "source tree" job of checks.yml ("Our python tests of the tree" and "The plan's own tests"), on a full tree

## What it does

Four fixes of the build tools of Mozilla's tree, none of which reads or changes
what a page sees: the link rules list absolute object paths (mozmake 4.4.1 on
Win32 fails on relative paths over about 150 characters, libwebrtc's deeply
nested objects; an absolute path bypasses the bug and the linker accepts either,
on every platform and every build); the unified source files take the last 30
characters of the directory for their name instead of 20 (in libwebrtc, two
directories end with the same 20 characters and collided; 30 gives two names), for
every build; the flat jar output opens its file (and only opens it: the removal of a previous file is Mozilla's, on the short path) with the Windows extended-length
prefix (the webcompat built-in add-ons have CSS file names long enough to
overflow MAX_PATH 260 from the objdir; abspath collapses the `..`, and the
prefix lifts the limit); and the SDK downloader of the cross build has a
per-file watchdog, which resumes a file served cut and bounds a dripping one
(see `stealth_download_watchdog.py`).

## Hooks in Mozilla files

All wrap-expressions or value changes; the logic is in
`python/mozbuild/mozbuild/stealth_build_tools.py` and the watchdog.

- `python/mozbuild/mozbuild/backend/recursivemake.py`, `RecursiveMakeBackend._process_linked_libraries`: the `objs_ref` line is Mozilla's, with its generator element wrapped: `stealth_absolute_object_path(o, os.path.relpath(o, obj.objdir))`. The function returns its first argument (the absolute path); Mozilla's relative one is still evaluated and not used (it could raise only across drives, and objects are under the objdir). Import in a block of ours after Mozilla's.
- `python/mozbuild/mozbuild/frontend/data.py`, `UnifiedSources.__init__`: the number 20 is 30 on the two lines of Mozilla that carry it (the length test and the slice), a marker on each.
- `python/mozbuild/mozbuild/jar.py`, `OutputHelper_flat.getOutput`: one added line after Mozilla's removal of the previous output, `out = stealth_long_path(out)`, before the `open`. Mozilla's lines are the tag's: `os.remove` still receives the short path `ensureDirFor` returned, so a file that stayed before stays (over MAX_PATH the removal does nothing, as without the hook); only the `open` takes the extended-length path. Import in a block of ours.
- `third_party/python/vsdownload/vsdownload.py`, `_downloadPayload`: `stealth_urlretrieve(payload, destname, fileid, download=lambda: urllib.request.urlretrieve(payload["url"], destname))`. Mozilla's call is the lambda's body, so it is Mozilla's call that the alarm, the resume of a cut file and the conversion of an error that cannot cross the pool's pickling guard; `payload["url"]` is still read with the alarm armed. Import in a block of ours.

## Our own files

- `python/mozbuild/mozbuild/stealth_build_tools.py`
- `scripts/ci/test_stealth_build_tools.py`
- `scripts/ci/test_stealth_download_watchdog.py`
- `third_party/python/vsdownload/stealth_download_watchdog.py`
- `build/stealth_check_build_files.py`
- `build/stealth_check_sources.py`
- `build/stealth_check_version_reads.py` (and its list, `build/stealth_version_reads.json`)

## Shape

chosen: hooks=8 files=4 removed=4 conflicts=0; keep the 20 characters of Mozilla in UnifiedSources: hooks=6 files=3 removed=2 conflicts=0; why two directories of libwebrtc end with the same 20 characters and their unified files collide; the other shape is to be tried again at the next port.

The other shape would drop the two rewritten lines of UnifiedSources.__init__ (python/mozbuild/mozbuild/frontend/data.py).
Firefox 160 changes data.py, so the names of those directories are to be checked again there.
