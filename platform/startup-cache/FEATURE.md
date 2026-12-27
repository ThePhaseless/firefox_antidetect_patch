# platform/startup-cache

Category: other
Prefs: none read directly
Test: static:build/stealth_check_sources.py

## What it does

StartupCache writes do not take a lowered I/O priority (`nsAutoLowPriorityIO`).
The write holds `mTableLock` from its first entry to its last, and the main
thread takes the same lock in `GetBuffer()` for every module it loads, so a
starved writer is a starved main thread. On Windows the lowered priority is
`THREAD_MODE_BACKGROUND_BEGIN`, which lowers the thread's CPU priority as well
as its I/O, and the write compresses every entry with LZ4 HC. With eleven
browsers at once on Windows the parent's main thread stands in `GetBuffer()`
for 7-27 s with its CPU idle; with background mode refused it never waits more
than 4.5 s and the writes take 0.7-2 s. Mozilla has the same change in Firefox
162.0.1 (bug 2095840); this folder carries it for older tags.

## Hooks in Mozilla files

- `startupcache/StartupCache.h`: the default of `aUseLowPriorityIO` in
  `MaybeWriteOffMainThread` is `false` (declared value). The calls that pass no
  argument take it; the shutdown call passes `false` already.

## Test

`static:build/stealth_check_sources.py`, rule 9 (run by checks.yml, with
`--self-test`): the default in the header is `false` (red with the tag's
`true`), and no call in `StartupCache.cpp` asks for `true`.

## Shape

chosen: hooks=1 files=1 removed=1 conflicts=0; pass false at each call that takes the default: hooks=2 files=1 removed=2 conflicts=0; why the value is written once in Mozilla, in the declaration, and a call that a later tag adds takes it from there.

The other shape rewrites in startupcache/StartupCache.cpp the two calls of MaybeWriteOffMainThread that pass no argument (the initial write and the one of StartupCache::WriteTimeout). A new call with no argument would take the lowered priority again, with no conflict to show it.
