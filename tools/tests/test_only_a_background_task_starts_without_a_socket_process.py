"""The socket process is turned off for background tasks and nowhere else.

The preference belongs to toolkit's background-task defaults, which Firefox
reads only in a background task: a browser with the same line would do its
networking in the parent process.
"""
import re
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import folders  # noqa: E402

TASK_DEFAULTS = "toolkit/components/backgroundtasks/defaults/backgroundtasks.js"
OFF = 'pref("network.process.enabled", false);'
# Every way a preference file declares it, with any value: pref, lockPref, user_pref, defaultPref, sticky_pref, any quotes and spaces.
DECLARED = re.compile(r"""(?<![\w.])(?:lockP|user_p|defaultP|sticky_p|p)ref\s*\(\s*["']network\.process\.enabled["']""")


def _added_lines(root):
    """(file of Firefox, line) for every line the series' folders add to it, at whatever depth a folder sits."""
    for folder in folders.series_folders(root):
        patch = root / folder / "hooks.patch"
        target = None
        if patch.is_file():
            for line in patch.read_text(encoding="utf-8").splitlines():
                if line.startswith("+++ b/"):
                    target = line[6:]
                elif line.startswith("+"):
                    yield target, line[1:]
        sources = root / folder / "src"
        for source in sorted(sources.rglob("*")):
            if source.is_file():
                target = source.relative_to(sources).as_posix()
                for line in source.read_text(encoding="utf-8", errors="replace").splitlines():
                    yield target, line


def _turned_off_in(root):
    return [target for target, line in _added_lines(root) if DECLARED.search(line)]


def test_only_the_background_task_defaults_turn_the_socket_process_off():
    found = _turned_off_in(ROOT)
    assert found == [TASK_DEFAULTS], found
    assert any(target == TASK_DEFAULTS and OFF in line for target, line in _added_lines(ROOT))


@pytest.mark.parametrize("folder", ["group/folder", "group/topic/folder"])
def test_a_second_place_is_seen_in_a_folder_of_any_depth(tmp_path, folder):
    (tmp_path / "SERIES").write_text(folder + "\n", encoding="utf-8")
    (tmp_path / folder / "src" / "dom").mkdir(parents=True)
    (tmp_path / folder / "src" / "dom" / "StealthX.js").write_text(OFF + "\n", encoding="utf-8")
    (tmp_path / folder / "hooks.patch").write_text("+++ b/modules/libpref/init/all.js\n+" + OFF + "\n", encoding="utf-8")
    assert _turned_off_in(tmp_path) == ["modules/libpref/init/all.js", "dom/StealthX.js"]


@pytest.mark.parametrize("line", [
    'pref("network.process.enabled",false);',
    "pref('network.process.enabled', false);",
    'pref ( "network.process.enabled" , true);',
    'lockPref("network.process.enabled", false);',
    'pref("network.process.enabled", false, locked);',
    'user_pref("network.process.enabled", false);',
])
def test_every_form_of_the_declaration_is_seen(line):
    assert DECLARED.search("  " + line)
