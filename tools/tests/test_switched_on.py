"""switched_on: a product folder names what switches it on, and the name is checked against the series."""
import json

import switched_on

FOLDER = "fingerprint/x/y"
PREFS = "- name: zoom.stealth.x\n  type: int32_t\n  value: -1\n  mirror: always\n\n- name: zoom.stealth.y\n  type: bool\n  value: true\n"
PROTOCOL = "const Browser = {\n  events: {},\n  methods: {\n    'setThing': {\n    },\n  },\n};\n"


def series(tmp_path, data, code="int F() { return StaticPrefs::zoom_stealth_y(); }\n"):
    files = {switched_on.PREFS: PREFS, "%s/src/juggler/protocol/Protocol.js" % FOLDER: PROTOCOL, "%s/src/dom/a.cpp" % FOLDER: code,
             "%s/FOLDER.json" % FOLDER: json.dumps(data)}
    for name, text in files.items():
        (tmp_path / name).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / name).write_text(text, encoding="utf-8")
    return [str(f) for f in switched_on.problems(tmp_path, [FOLDER])]


def test_a_product_folder_that_does_not_say_is_red_and_a_defect_is_not(tmp_path):
    found = series(tmp_path, {"relation": "product"})
    assert len(found) == 1 and "does not say what switches" in found[0]
    assert series(tmp_path, {"relation": "defect", "upstream": "not-filed"}) == []


def test_the_pref_and_the_command_named_are_those_of_the_series(tmp_path):
    assert series(tmp_path, {"relation": "product", "on": ["pref:zoom.stealth.y", "juggler:Browser.setThing"]}) == []
    found = series(tmp_path, {"relation": "product", "on": ["pref:zoom.stealth.gone", "juggler:Browser.gone"]})
    assert len(found) == 2 and "zoom.stealth.gone" in found[0] and "Browser.gone" in found[1]


def test_a_folder_that_reads_a_switch_cannot_say_only_always(tmp_path):
    code = 'int F() { return Preferences::GetInt("zoom.stealth.x"); }\n'
    found = series(tmp_path, {"relation": "product", "on": "always"}, code)
    assert len(found) == 1 and "zoom.stealth.x, off by default" in found[0]
    assert series(tmp_path, {"relation": "product", "on": "pref:zoom.stealth.x"}, code) == []
    both = code + "int G() { return StaticPrefs::zoom_stealth_y(); }\n"
    assert len(series(tmp_path, {"relation": "product", "on": ["always", "pref:zoom.stealth.y"]}, both)) == 1   # a pref on by default covers no switch
    assert series(tmp_path, {"relation": "product", "on": "always"}) == []
