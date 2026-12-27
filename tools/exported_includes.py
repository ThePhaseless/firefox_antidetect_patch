"""A header of ours that another header includes has an EXPORTS line.

The tree copies an exported header into dist/include, and every file that includes it then looks for what it includes there too. A header of ours that only its
own directory holds is not found from that other place: the build stops an hour in, at a file that names neither header. The series has no source, so it cannot
read which header of Mozilla's is exported: the rule is that every `#include "StealthX.h"` a header carries (a header of Mozilla's in a hunk of ours, or an
exported header of ours) has an EXPORTS line of ours, and a pair that builds without one is named below with why.
"""
from __future__ import annotations

import re
from pathlib import Path

#: (the header of ours, the header that includes it): every file that reaches the includer has the directory of ours on its include path.
NOT_EXPORTED = {
    ("StealthConnectTarget.h", "netwerk/protocol/http/nsHttpConnectionInfo.h"),
    ("StealthDesignFontAccess.h", "gfx/thebes/gfxHarfBuzzShaper.h"),
    ("StealthConfigH264Aac.h", "media/ffvpx/config_override.h"),
    ("StealthFfvpxDecodes.h", "dom/media/platforms/ffmpeg/FFmpegDecoderModule.h"),
    ("StealthIceResolverContext.h", "dom/media/webrtc/transport/nriceresolver.h"),
    ("StealthStackPrincipal.h", "js/src/vm/Realm.h"),
    ("StealthWebGLShaderLanguage.h", "dom/canvas/WebGLShaderValidator.h"),
    ("nr_stealth_test_network.h", "dom/media/webrtc/transport/test/gtest_utils.h"),
}

QUOTED_HEADER = re.compile(r"""["']([^"']+\.h)["']""")
INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"')
MOZ_BUILD = ("moz.build", ".mozbuild")


def _name(path: str) -> str:
    return path.rsplit("/", 1)[-1]


def read(root: Path) -> tuple:
    """(the names a moz.build line of ours quotes, {name of a header of ours: the headers that include it})."""
    exported, includes, ours = set(), {}, {}
    for patch in sorted(root.glob("*/**/hooks.patch")):
        target = ""
        for line in patch.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("+++ "):
                target = line[6:].strip()
            elif not line.startswith("+"):
                continue
            elif target.endswith(MOZ_BUILD):
                exported.update(_name(h) for h in QUOTED_HEADER.findall(line))
            elif target.endswith(".h"):
                found = INCLUDE.match(line[1:])
                if found:
                    includes.setdefault(_name(found.group(1)), set()).add(target)
    for path in sorted(root.glob("*/**/src/**/*")):
        if path.name.endswith(MOZ_BUILD):
            exported.update(_name(h) for h in QUOTED_HEADER.findall(path.read_text(encoding="utf-8", errors="replace")))
        elif path.suffix == ".h":
            ours[path.name] = path
    for name, path in sorted(ours.items()):
        if name not in exported:
            continue
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            found = INCLUDE.match(line)
            if found:
                includes.setdefault(_name(found.group(1)), set()).add(path.relative_to(root).as_posix().split("/src/", 1)[1])
    return exported, {name: by for name, by in includes.items() if name in ours or name.startswith("Stealth")}


def missing(root: Path) -> list:
    """[(header of ours, header that includes it)] with no EXPORTS line and no entry in NOT_EXPORTED."""
    exported, includes = read(root)
    return [(name, by) for name, includers in sorted(includes.items()) if name not in exported
            for by in sorted(includers) if (name, by) not in NOT_EXPORTED]
