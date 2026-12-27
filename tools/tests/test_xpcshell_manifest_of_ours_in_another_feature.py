"""One folder of the tree can be spread over two features: the test sits in one, and the xpcshell-stealth.toml of ours that lists it, with its head and
support files, in another. The runner reads that manifest and those files wherever they are in the series, not only beside the test: reading beside the test
alone, it falls back to Mozilla's manifest of the folder and the test runs without the preferences and the head it was written for."""
import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "platform" / "ci" / "src" / "scripts" / "ci"))
import test_xpcshell_run as runner_fixture  # noqa: E402

MANIFEST = '''[DEFAULT]
head = "head_ours.js head_x.js"
prefs = ["ours.number=7"]
support-files = ["ours.dat"]

["test_declared.js"]
'''


def test_a_manifest_of_ours_is_read_from_another_feature(tmp_path):
    tree = runner_fixture.Tree(tmp_path, {"test_declared.js": runner_fixture.PASSING}, minimum=2)
    other = tree.series / "grp" / "other" / "src" / "dir" / "unit"
    other.mkdir(parents=True)
    (other / "xpcshell-stealth.toml").write_text(MANIFEST, encoding="utf-8")
    (other / "head_ours.js").write_text("// a head file of ours, in another feature\n", encoding="utf-8")
    (other / "ours.dat").write_bytes(b"ours")
    capture = tmp_path / "capture.json"

    code, result, output, _ = tree.run(capture=capture)

    assert code == 0, output
    seen = json.loads(capture.read_text(encoding="utf-8"))
    assert 'user_pref("ours.number", 7);' in seen["prefs"]
    assert 'user_pref("demo.number", 3);' not in seen["prefs"]
    assert [Path(head).name for head in seen["evals"]["_HEAD_FILES"]] == ["head_ours.js", "head_x.js"]
    assert "ours.dat" in seen["cwd_files"]
