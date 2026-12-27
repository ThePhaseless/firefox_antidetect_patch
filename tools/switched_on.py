"""series-02: a product folder says which path switches it on.

The "on" key of its FOLDER.json is one of these, or a list of them:

    "always"                    the code runs in every browser
    "pref:<name>"               a pref the core sets; the folder's own code reads it
    "juggler:<Domain.method>"   a command of the Juggler protocol of the series

A pref of ours whose default switches nothing on (empty, -1, 0, false) is a switch: a
folder that reads one names one of them or a command: it cannot call itself only "always". What text cannot prove is that the core sets the pref: the core is another repository.
"""
import json
import re
from pathlib import Path

import dead_code
from failure import fail

RULE = "series-02-every-folder-states-its-relation-to-mozilla"
PREFS = "platform/prefs/src/modules/libpref/init/StealthPrefList.yaml"
OFF = {'""', "-1", "0", "false"}
NOT_IN_THE_BROWSER = (".py", ".yaml")


def switches(root: Path) -> set:
    """The prefs of the series whose default switches nothing on."""
    path = Path(root) / PREFS
    out = set()
    for block in re.split(r"\n(?=- name: )", path.read_text(encoding="utf-8") if path.is_file() else ""):
        name, value = re.match(r"- name: (\S+)", block), re.search(r"^\s*value: (.*)$", block, re.M)
        if name and value and value.group(1).strip() in OFF:
            out.add(name.group(1))
    return out


def reads(text: str, pref: str) -> bool:
    return bool(re.search(r"(?<![\w.])%s(?![\w.])" % re.escape(pref), text) or re.search(r"\b%s\b" % re.sub(r"[.-]", "_", pref), text))


def commands(code: list) -> set:
    """`Domain.method` for every method of the Juggler protocol of the series."""
    out = set()
    for _, rel, text in code:
        if not rel.endswith("Protocol.js"):
            continue
        domain, inside = None, False
        for line in text.split("\n"):
            started = re.match(r"(?:const|let|var)\s+(\w+)\s*=\s*\{", line) or re.match(r"protocol\.domains\.(\w+)\s*=", line)
            if started:
                domain, inside = started.group(1), False
            elif re.match(r"\s+'?methods'?:\s*\{", line):
                inside = True
            elif inside and domain and re.match(r"\s{4}'(\w+)':", line):
                out.add("%s.%s" % (domain, re.match(r"\s{4}'(\w+)':", line).group(1)))
    return out


def problems(root: Path, folders: list) -> list:
    code, _ = dead_code.read(root, folders)
    off, known = switches(root), commands(code)
    out = []
    for folder in folders:
        path = Path(root) / folder / "FOLDER.json"
        if not path.is_file():
            continue
        data = json.loads(path.read_text(encoding="utf-8"))
        if data.get("relation") != "product":
            continue
        where = folder + "/FOLDER.json"
        on = data.get("on")
        values = on if isinstance(on, list) else [on]
        if not on or not all(isinstance(v, str) and (v == "always" or v.startswith(("pref:", "juggler:"))) for v in values):
            out.append(fail(where, "it does not say what switches the folder on (\"on\": %s)" % json.dumps(on),
                            'add "on": "always", "pref:<name>" or "juggler:<Domain.method>", or a list of them', RULE))
            continue
        text = "\n".join(t for f, rel, t in code if f == folder and not rel.endswith(NOT_IN_THE_BROWSER))
        for value in values:
            kind, _, name = value.partition(":")
            if kind == "pref" and not reads(text, name):
                out.append(fail(where, "it says the pref %s switches it on and no code of the folder reads it" % name,
                                "name the pref the folder reads (src/ and hooks.patch), or \"always\"", RULE))
            elif kind == "juggler" and name not in known:
                out.append(fail(where, "it says the command %s switches it on and the Juggler protocol of the series has no such method" % name,
                                "name a method of juggler/protocol/Protocol.js", RULE))
        read = sorted(p for p in off if reads(text, p))
        if read and not any(v.startswith("juggler:") or v[len("pref:"):] in read for v in values):
            out.append(fail(where, "the folder reads %s, off by default, and names neither it nor a command" % ", ".join(read[:3]),
                            'add the pref or the command that switches its behaviour on to "on"', RULE))
    return out
