#!/usr/bin/env python3
"""Binary-level sanitization of the stripped Linux Firefox build.

Operates on files in-place under the staging dir.
Replaces the build user's build-directory paths (the source tree, the build state, the
home directory, all read from the running build) with a neutral same-length path so that __FILE__ macros in .rodata (assertion
messages, panic strings, tracing events) no longer reveal the build machine's layout.

Same-length replacement preserves all pointer offsets — binaries stay
functional, only the strings shown in panic/assert messages change.
"""
import os
import sys
from pathlib import Path

# The build-host prefixes come from the running build, never from a literal path: a
# list of one user's directories says whose machine it was, and it goes stale when the
# next build runs from another user or another folder.
#
#   * the source tree (topsrcdir, which holds the objdir): SOURCE_DIR, which
#     scripts/linux_release.sh exports;
#   * the build state (MOZBUILD_STATE_PATH, else ~/.mozbuild): the toolchains
#     bootstrap fetches, clang, sccache, the sysroot;
#   * the home directory of the user running the build (os.path.expanduser("~")).
#
# Each becomes a neutral path of EXACTLY the same length, so every offset inside a
# binary stays where it was.
_SRC_TEMPLATE = b"/b/firefox-stealth/src/gecko"
_STATE_TEMPLATE = b"/b/firefox-stealth/mozbuild"
_HOME_TEMPLATE = b"/home/build"
# A prefix shorter than this ("/", "/root") would rewrite unrelated strings.
_MIN_PREFIX = 5


def _same_length(template: bytes, n: int) -> bytes:
    """`template` padded with underscores, or cut, to exactly n bytes."""
    return template.ljust(n, b"_")[:n]


def build_prefixes(env=None, home=None):
    """(label, path, template) for the paths of the running build, specific first and the
    home directory last. The one derivation of the build machine's own paths: this file
    rewrites them in the binaries, and scripts/validate_release.py refuses any that is
    still there, so the two cannot drift apart."""
    env = os.environ if env is None else env
    home = os.path.expanduser("~") if home is None else home
    wanted = []
    if env.get("SOURCE_DIR"):
        wanted.append(("SOURCE_DIR", env["SOURCE_DIR"], _SRC_TEMPLATE))
    wanted.append(("MOZBUILD_STATE_PATH",
                   env.get("MOZBUILD_STATE_PATH") or os.path.join(home, ".mozbuild"),
                   _STATE_TEMPLATE))
    wanted.append(("home directory", home, _HOME_TEMPLATE))
    return wanted


def build_replacements(env=None, home=None):
    """(src_path, dst_path) pairs for this build, equal byte lengths.

    ORDER MATTERS: the specific prefixes (source tree, build state) come first and the
    bare home directory LAST, as a catch-all. Reversed, the catch-all would rewrite
    the prefix of every specific path and none of them would ever match again.

    The catch-all comes from a real leak. Listing the paths that existed on 2026-08-14
    was not enough: on 2026-08-23 a locally built Linux package still carried four
    personal paths in chrome/toolkit/content/global/buildconfig.html, which is the
    about:buildconfig page: clang and clang++ and sccache under the build state, and
    rustc under ~/.rustup. An enumerated list goes stale every time the build
    configuration moves, and it goes stale silently. scripts/validate_release.py saw it
    and refused the package, which is the correct behaviour: it is the rule-4 gate. The
    fix belongs here and not there, because the origin is that this file knew a few
    paths instead of knowing the home directory.
    """
    pairs = []
    for _label, path, template in build_prefixes(env, home):
        src = os.fsencode(path.replace("\\", "/")).rstrip(b"/")
        if len(src) < _MIN_PREFIX or any(src == s for s, _ in pairs):
            continue
        pairs.append((src, _same_length(template, len(src))))
    return pairs


REPLACEMENTS = build_replacements()
for a, b in REPLACEMENTS:
    assert len(a) == len(b), f"length mismatch: {len(a)} ({a!r}) vs {len(b)} ({b!r})"

STAGING = Path(os.environ.get("STAGING", Path.home() / "ff-build" / "stealth-staging"))


def sanitize_file(path: Path) -> int:
    """Return number of replacements done. 0 if none."""
    try:
        data = path.read_bytes()
    except (OSError, IsADirectoryError):
        return 0
    total = 0
    new = data
    for src, dst in REPLACEMENTS:
        if src in new:
            total += new.count(src)
            new = new.replace(src, dst)
    if total == 0:
        return 0
    path.write_bytes(new)
    return total


def main() -> int:
    if not STAGING.is_dir():
        print(f"ERROR: staging dir not found: {STAGING}", file=sys.stderr)
        return 1

    total_files = 0
    total_replacements = 0
    touched_files = 0

    for root, _dirs, files in os.walk(STAGING):
        for name in files:
            p = Path(root) / name
            if p.is_symlink():
                continue
            total_files += 1
            n = sanitize_file(p)
            if n > 0:
                total_replacements += n
                touched_files += 1

    print(f"[sanitize] scanned: {total_files} files")
    print(f"[sanitize] touched: {touched_files} files")
    print(f"[sanitize] replaced: {total_replacements} occurrences across "
          f"{len(REPLACEMENTS)} patterns")
    for s, d in REPLACEMENTS:
        print(f"           {s.decode()!r} -> {d.decode()!r}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
