#!/usr/bin/env python3
"""Every `xvfb-run` of the workflows starts its Xvfb with `-noreset`, so the server stays up when its last client leaves.

Without `-noreset` an Xvfb regenerates when its last client disconnects, and in doing so it also closes a client it had already accepted but that had not finished the setup of its
connection; that browser reads the end of the connection and prints only `Error: cannot open display: :99` (the wrapper's e2e run 48680630126, job 149630503456; probe 48692536402).

`-s` replaces the default arguments of `xvfb-run` (`-screen 0 1280x1024x24` on Ubuntu), so a call with no `-s` becomes `-s "-screen 0 1280x1024x24 -noreset"`, and one that has `-s` gets
` -noreset` at the end of it. A command is a line of a workflow with its continuations joined (`\\` at the end of a line), comment lines left out; a prefix kept in a shell variable is a
command too (`PREFIX="xvfb-run -a"` cannot carry its own quotes: an array, `PREFIX=(xvfb-run -a -s "... -noreset")`, used as `"${PREFIX[@]}" cmd`). The workflows are read as text (no YAML
library is needed).

    python3 scripts/ci/test_xvfb_noreset.py
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORKFLOWS = ROOT / ".github" / "workflows"
XVFB_RUN = re.compile(r"(?<![\w-])xvfb-run(?![\w-])")
SERVER_ARGS = re.compile(r"(?<=\s)-s\s+(?:\"([^\"]*)\"|'([^']*)')")
NORESET = re.compile(r"(?<![\w-])-noreset(?![\w-])")


def commands(text: str) -> list:
    """[(line, command)] of a workflow: the physical lines joined at their trailing backslash, the line number being the first of each command, comment lines left out."""
    found, pending, start = [], [], 0
    for number, raw in enumerate(text.splitlines(), 1):
        if not pending and raw.strip().startswith("#"):
            continue
        if not pending:
            start = number
        if raw.rstrip().endswith("\\"):
            pending.append(raw.rstrip()[:-1])
            continue
        pending.append(raw)
        found.append((start, " ".join(part.strip() for part in pending)))
        pending = []
    if pending:
        found.append((start, " ".join(part.strip() for part in pending)))
    return found


def keeps_its_server(command: str) -> bool:
    """True when the `-s` of the command has -noreset in its arguments."""
    return any(NORESET.search(m.group(1) or m.group(2) or "") for m in SERVER_ARGS.finditer(command))


def xvfb_runs(text: str) -> list:
    return [(line, command) for line, command in commands(text) if XVFB_RUN.search(command)]


def xvfb_runs_without_noreset(text: str) -> list:
    return [(line, command) for line, command in xvfb_runs(text) if not keeps_its_server(command)]


def workflow_texts() -> dict:
    return {p.name: p.read_text(encoding="utf-8") for p in sorted(WORKFLOWS.glob("*.yml"))}


def cases(texts: dict | None = None) -> list:
    """[(title, ok)]. `texts` ({workflow name: text}) is for a check on other text than the tree's (the red-on-old proof)."""
    texts = workflow_texts() if texts is None else texts
    out = []
    bad = ["%s:%d: %s" % (name, line, command.strip()) for name, text in texts.items() for line, command in xvfb_runs_without_noreset(text)]
    out.append(("xvfb-run: every xvfb-run of the workflows has -noreset in its -s, so the server stays up when its last client leaves (otherwise a browser accepted just before the "
                "regeneration prints only 'cannot open display')" + ("" if not bad else ": %s" % bad), not bad))
    total = sum(len(xvfb_runs(text)) for text in texts.values())
    out.append(("xvfb-run: the detection finds at least 9 xvfb-run commands in the workflows, so it is not broken" + ("" if total >= 9 else ": %d found" % total), total >= 9))
    refused = [
        "          xvfb-run -a python x.py\n",
        "          PRE=\"xvfb-run -a\"\n          $PRE python x.py\n",
        "          xvfb-run -a -s \"-screen 0 1920x1080x24\" python x.py\n",
        "          xvfb-run -a \\\n            python x.py\n",
    ]
    accepted = [
        "          xvfb-run -a -s \"-screen 0 1280x1024x24 -noreset\" python x.py\n",
        "          PRE=(xvfb-run -a -s \"-screen 0 1280x1024x24 -noreset\")\n          \"${PRE[@]}\" python x.py\n",
        "          xvfb-run -a -s \"-screen 0 1920x1080x24 -noreset\" \\\n            python x.py\n",
        "          # xvfb-run -a is only in a comment\n          python x.py\n",
    ]
    wrong = ([("not found", t) for t in refused if not xvfb_runs_without_noreset(t)] + [("found", t) for t in accepted if xvfb_runs_without_noreset(t)])
    out.append(("xvfb-run: the detector, on fake text, finds a plain call, a prefix in a string variable, a -s without -noreset and a continued line, and not the forms with -noreset inside -s "
                "(string, array, continued) or a comment" + ("" if not wrong else ": %s" % wrong), not wrong))
    return out


def _the_case(start: str) -> None:
    found = [(name, ok) for name, ok in cases() if name.startswith(start)]
    assert len(found) == 1 and found[0][1], "the case %r: %r" % (start, found)


def test_every_xvfb_run_of_the_workflows_keeps_its_server_when_the_last_client_leaves():
    """The xvfb-run of the series' workflows started Xvfb without -noreset, so it regenerated when its last client left and closed a browser already accepted that had not finished its connection setup ('cannot open display')."""
    _the_case("xvfb-run: every xvfb-run of the workflows has -noreset")


def main() -> int:
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
