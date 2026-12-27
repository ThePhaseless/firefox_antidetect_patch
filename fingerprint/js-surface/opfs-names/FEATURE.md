# fingerprint/js-surface/opfs-names

Category: spoof
Prefs: none (no pref, no engine gate: every build behaves like Windows)
Test: wrapper `tests/test_opfs_names_refuse_a_backslash_e2e.py::test_opfs_names_refuse_a_backslash`

## What it does

On the retail Windows Firefox a private file system name with a backslash is refused with a TypeError: `IsValidName` (`dom/fs/shared/FileSystemHelpers.cpp`) rejects the backslash under `XP_WIN`, where it is the path separator. On Linux Firefox accepts it and creates the file. The engine refuses the name on every build, toward Windows, with no pref and no engine gate.

`StealthIsReservedName` in `dom/fs/shared/StealthFileSystemNames.h` answers true for a name with a backslash; `IsValidName` asks it first. Mozilla's own code is as in the tag, and on a Windows build the answer is the one that code already gives.

## Hooks in Mozilla files

- `dom/fs/shared/FileSystemHelpers.cpp`: Registration `#include "StealthFileSystemNames.h"`; guard, the first statement of `IsValidName`: `if (StealthIsReservedName(aName)) return false;`.

## Shape

chosen: hooks=2 files=1 removed=0 conflicts=0; the `#ifdef XP_WIN` of IsValidName rewritten to hold on every build: hooks=1 files=1 removed=1 conflicts=0; why the added guard: it saves one line only by rewriting a line of Mozilla's, which every port then has to reconcile.

That shape would turn the preprocessor line of IsValidName (dom/fs/shared/FileSystemHelpers.cpp) that keeps the backslash test to Windows into one that is always true.
A change of Mozilla's inside that block (another character of Windows added to the test) would then reach the other builds with no notice at the port, while the guard leaves Mozilla's function as in the tag.
