"""prebuild check 15, proved through the command: `python tools/engine.py prebuild` run on a git tree whose head adds a header of ours that includes a header
of nICEr is green when it includes nr_stealth_nicer_config.h first and red (with the rule line of check 15) when the configuration comes after or never; and
the configuration header's #define USE_* lines must be the USE_* of the target `nicer` of nicer.gyp.

The test runs the tool of the tree under test as a subprocess with the default checks; it imports no function of the tool.

    python -m pytest tools/tests/test_prebuild_check_15_nicer.py -q
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TRANSPORT = "dom/media/webrtc/transport/"
NICER = TRANSPORT + "third_party/nICEr/"
CONFIG = TRANSPORT + "nr_stealth_nicer_config.h"
USER = TRANSPORT + "StealthUser.h"
USES = ["USE_ICE", "USE_TURN", "USE_RFC_3489_BACKWARDS_COMPATIBLE", "USE_STUN_PEDANTIC"]
NICER_HEADER = '#include "stun_client_ctx.h"\n'
CONFIG_INCLUDE = '#include "nr_stealth_nicer_config.h"\n'
BODY = "struct StealthUser { int mA; };\n"
USER_FIRST = "#pragma once\n" + CONFIG_INCLUDE + NICER_HEADER + BODY
USER_NONE = "#pragma once\n" + NICER_HEADER + BODY
USER_AFTER = "#pragma once\n" + "// comment\n" + NICER_HEADER + CONFIG_INCLUDE + BODY


def gyp(uses_top, uses_win):
    """The nicer.gyp of the tag: a target `nicer` with a `defines` list and, as in the real file, the same again under a Windows condition."""
    return ("{\n  'targets': [\n    {\n      'target_name' : 'other',\n      'defines' : ['USE_OTHER'],\n    },\n    {\n      'target_name' : 'nicer',\n"
            "      'defines' : %r,\n      'conditions' : [\n        ['OS == \"win\"', {\n          'defines' : %r,\n        }],\n      ],\n    },\n  ],\n}\n"
            % (uses_top + ["NR_OTHER=1"], uses_win))


def config_header(uses):
    guards = "".join("#ifndef %s\n#  define %s\n#endif\n\n" % (u, u) for u in uses)
    return "/* USE_COMMENTED is only named in this comment */\n#ifndef nr_stealth_nicer_config_h__\n#define nr_stealth_nicer_config_h__\n\n%s#endif\n" % guards


def git(repo, *args):
    env = {**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.invalid",
           "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.invalid"}
    r = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True, env=env)
    assert r.returncode == 0, r.stderr
    return r.stdout


def write(repo, path, text):
    f = repo / path
    f.parent.mkdir(parents=True, exist_ok=True)
    f.write_text(text, encoding="utf-8", newline="\n")


def fixture(tmp_path, user_text, config_uses=USES, gyp_top=USES, gyp_win=USES):
    """A git repository with a branch `tag` (nicer.gyp with the target `nicer`, and a header of nICEr) and a branch `work` that adds the configuration
    header (defining `config_uses`) and a header of ours holding `user_text`."""
    repo = tmp_path / "source"
    repo.mkdir(parents=True)
    git(repo, "init", "-q", "-b", "tag")
    write(repo, "dom/Other.cpp", "int o;\n")
    write(repo, NICER + "nicer.gyp", gyp(gyp_top, gyp_win))
    write(repo, NICER + "src/stun/stun_client_ctx.h", "#ifndef _stun_client_ctx_h\n#define _stun_client_ctx_h\nstruct nr_stun_client_ctx_ { int params; };\n#endif\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "tag")
    git(repo, "checkout", "-q", "-b", "work")
    write(repo, CONFIG, config_header(config_uses))
    write(repo, USER, user_text)
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "work")
    return repo


def default_checks():
    """The checks prebuild runs when none is named, read from the text of its `--checks` option (the tool is not imported)."""
    text = (ROOT / "tools" / "prebuild.py").read_text(encoding="utf-8")
    m = re.search(r'add_argument\("--checks", default="([0-9,]+)"', text)
    assert m, "tools/prebuild.py has no `--checks` option with a default list"
    return m.group(1).split(",")


#: The default checks that read the series' own rows against the tag, which a fixture's tag cannot satisfy: check 14's mirror ledger names
#: Mozilla files the fixture does not have. Every other default check runs.
ROWS_AGAINST_THE_TAG = {"14", "19"}


def prebuild(repo):
    """The command of the series root on the fixture (tag `tag`, base `tag`, head `work`), with every default check of the tool under test but
    ROWS_AGAINST_THE_TAG. That 15 is one of the defaults is asserted apart (test_check_15_is_a_default_check)."""
    checks = [c for c in default_checks() if c not in ROWS_AGAINST_THE_TAG]
    env = {k: v for k, v in os.environ.items() if k != "FIREFOX_SOURCE"}
    return subprocess.run([sys.executable, "tools/engine.py", "prebuild", "--source", str(repo), "--head", "work", "--base", "tag",
                           "--tag", "tag", "--checks", ",".join(checks)], cwd=ROOT, env=env, capture_output=True, text=True)


def test_check_15_is_a_default_check():
    assert "15" in default_checks(), default_checks()


def test_prebuild_is_red_with_the_rule_of_check_15_when_a_unit_of_ours_includes_nicer_without_its_definitions_first(tmp_path):
    green = prebuild(fixture(tmp_path / "green", USER_FIRST))
    assert green.returncode == 0, green.stdout + green.stderr
    for name, text, line in (("none", USER_NONE, 2), ("after", USER_AFTER, 3)):
        red = prebuild(fixture(tmp_path / name, text))
        out = red.stdout + red.stderr
        assert red.returncode != 0, out
        assert "FAIL %s:%d: " % (USER, line) in out, out
        assert "stun_client_ctx.h" in out, out
        assert "Rule: docs/decisions/hook-02-shape-and-contract.md" in out, out
        assert "prebuild 15 nICEr's definitions in our units: 1 FAIL" in out, out


def test_prebuild_is_red_with_the_rule_of_check_15_when_nicer_gyp_adds_or_drops_a_use_definition(tmp_path):
    green = prebuild(fixture(tmp_path / "green", USER_FIRST))
    assert green.returncode == 0, green.stdout + green.stderr
    for name, top, win, word in (("more", USES + ["USE_FOO"], USES + ["USE_FOO"], "USE_FOO"),
                                 ("less", USES[:-1], USES[:-1], USES[-1])):
        red = prebuild(fixture(tmp_path / name, USER_FIRST, gyp_top=top, gyp_win=win))
        out = red.stdout + red.stderr
        assert red.returncode != 0, out
        fails = [ln for ln in out.splitlines() if ln.startswith("FAIL %s: " % CONFIG)]
        assert len(fails) == 1 and word in fails[0], out
        assert "Rule: docs/decisions/hook-02-shape-and-contract.md" in out, out
        assert "prebuild 15 nICEr's definitions in our units: 1 FAIL" in out, out


def replace_gyp_on_work(repo, text):
    """On the head of the fixture, delete nicer.gyp (text None) or replace it with `text`; the tag keeps the good file."""
    if text is None:
        git(repo, "rm", "-q", NICER + "nicer.gyp")
    else:
        write(repo, NICER + "nicer.gyp", text)
        git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "gyp")


GYP_WITHOUT_TARGET_NICER = "{\n  'targets': [\n    {\n      'target_name' : 'other',\n      'defines' : %r,\n    },\n  ],\n}\n" % USES
GYP_NOT_A_GYP_FILE = "{\n  'targets': [\n    {\n      'target_name' : 'nicer',\n      'defines' : [\n"


def test_prebuild_is_red_with_the_rule_of_check_15_when_nicer_gyp_is_missing_has_no_target_nicer_or_cannot_be_read(tmp_path):
    green = prebuild(fixture(tmp_path / "green", USER_FIRST))
    assert green.returncode == 0, green.stdout + green.stderr
    for name, text in (("missing", None), ("no_target", GYP_WITHOUT_TARGET_NICER), ("unreadable", GYP_NOT_A_GYP_FILE)):
        repo = fixture(tmp_path / name, USER_FIRST)
        replace_gyp_on_work(repo, text)
        red = prebuild(repo)
        out = red.stdout + red.stderr
        assert red.returncode != 0, out
        fails = [ln for ln in out.splitlines() if ln.startswith("FAIL %s: " % (NICER + "nicer.gyp"))]
        assert len(fails) == 1 and "is missing, cannot be read as a gyp file or has no target `nicer`" in fails[0], out
        assert "Rule: docs/decisions/hook-02-shape-and-contract.md" in out, out
        assert "prebuild 15 nICEr's definitions in our units: 1 FAIL" in out, out
