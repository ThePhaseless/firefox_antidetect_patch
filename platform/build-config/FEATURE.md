# platform/build-config

Category: own files only
Prefs: none read directly
Test: juggler/tests/updater_refuses_what_follows_the_check.test.mjs (MAR channels, no --disable-updater, maintenance-service or update-agent); juggler/tests/trr_connection_info_is_not_cached_in_this_build.test.mjs; scripts/toolchain_parity.py (Rust SIMD); scripts/validate_release.py (one BuildID, MAR channel)

## What it does

The repository's `.mozconfig`: the build options of the retail win64 release
(official build, release channel, source repository and changeset of the retail,
one BuildID per build, updater and agents compiled, Rust SIMD), with the Windows
font bundle enabled, no installer, no debug symbols and the sccache compile
cache. `scripts/ci/mozconfig.py` appends the per-target options of each leg. The
comments in the file give the reason of each option.

## Hooks in Mozilla files

None: `.mozconfig` is a file of ours.

## Our own files

- `.mozconfig`

## Shape

chosen: hooks=0 files=0 removed=0 conflicts=0; write every build option from scripts/ci/mozconfig.py: hooks=0 files=0 removed=0 conflicts=0; why .mozconfig is what Mozilla's mach reads by itself, so every build of the tree gets the release options, and the script only adds what belongs to one target.

The other shape touches no Mozilla file either. A build started without the script would take the defaults of build/moz.configure and toolkit/moz.configure, which is not an official release build.
