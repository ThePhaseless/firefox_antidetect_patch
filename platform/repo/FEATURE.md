# platform/repo

Category: build, other
Prefs: none read directly
Test: tools/tests/test_repo_files_are_ours.py of the series (test_claude_md_is_the_tag_plus_one_line_naming_a_file_that_exists, test_readme_md_is_the_tag_plus_one_line_naming_a_file_that_exists)

## What it does

The text this fork adds for readers and agents lives in files of ours, not inside Mozilla's.

- `STEALTH_README.md`: what is patched and why, where the patch series is, the disclosure of the anonymous launch counter (what is sent, when, why; the address is a constant of `browser/components/StealthLaunchCounter.sys.mjs`), where to report bugs of the fork, and the notice that the project is an unaffiliated fork of Firefox.
- `STEALTH_CLAUDE.md`: the instructions for agents working in the tree.

## Hooks in Mozilla files

- `README.md`: one line at the top that points to `STEALTH_README.md`, so the disclosure that this is a modified Firefox, and the launch counter's, stays one click away. The rest is the tag.
- `CLAUDE.md`: one line, `@STEALTH_CLAUDE.md`, before Mozilla's `@AGENTS.md`. The rest is the tag.

## Our own files

- `STEALTH_CLAUDE.md`
- `STEALTH_README.md`

## Shape

chosen: hooks=2 files=2 removed=0 conflicts=0; the notes only in files of ours: hooks=0 files=0 removed=0 conflicts=0; why someone reading the source tree, not the repository page, would not see that it is modified.

The other shape would keep the notes in new files of ours and leave CLAUDE.md and README.md as Mozilla has them.
Those two files of Mozilla are the ones a reader of the tree opens first.
