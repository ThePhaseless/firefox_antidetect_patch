"""`engine.py export` writes the series and runs nothing else: no pytest, no `engine.py check`, no node, no other test of the series.

Every test and check that guarded an export runs in the round of the pushed branch or pull request (checks.yml, called by series.yml), on the commit
that holds the export, so the export itself has no gate: it goes from the command line to the writer, and from there to files.

  * the command runs the writer once, with the source, the tag and the head, and returns 0, and no process it starts is a test runner;
  * it needs no environment variable of a test tree or of Node;
  * no module of tools/ is a gate of the export any more.

    python -m pytest -q tools/tests/test_export_runs_no_test.py
"""
import subprocess
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402

# What a process of a gate would name: a test runner, the checks of the series, the tests of the engine tree.
RUNNERS = ("pytest", "node", "hook-locals", "births", "check")


def test_the_export_command_writes_once_and_starts_no_test_runner(monkeypatch, tmp_path):
    started, written = [], []

    def record(command, *args, **kwargs):
        started.append(command)
        return subprocess.CompletedProcess(command, 0, "" if kwargs.get("text") else b"", "" if kwargs.get("text") else b"")

    for name in ("ENGINE_NODE_GATE_TREE", "ENGINE_NODE", "FIREFOX_SOURCE", "ENGINE_SOURCE"):
        monkeypatch.delenv(name, raising=False)
    monkeypatch.setattr(subprocess, "run", record)
    monkeypatch.setattr(engine, "export", lambda source, base, head, declared=None: written.append((source, base, head, declared)))
    monkeypatch.setattr(sys, "argv", ["engine.py", "export", "--source", str(tmp_path), "--head", "work", "--base", "TAG"])
    try:
        status = engine.main()
        stop = None
    except SystemExit as stopped:
        status, stop = None, stopped.code
    assert written == [(tmp_path, "TAG", "work", {})], "the export did not reach the writer: %r" % (stop,)
    assert status == 0, stop
    words = [str(word) for command in started for word in (command if isinstance(command, (list, tuple)) else [command])]
    assert not [w for w in words if any(runner == w or w.endswith("/" + runner) or w.endswith(runner + ".py") for runner in RUNNERS)], started


def test_no_module_of_tools_is_a_gate_of_the_export():
    assert not (TOOLS / "export_gate.py").exists(), "the export has no gate: its tests and checks are the round's"
    text = (TOOLS / "engine.py").read_text(encoding="utf-8")
    assert "export_gate" not in text and "ENGINE_NODE_GATE_TREE" not in text, "engine.py still names the gate of the export"
