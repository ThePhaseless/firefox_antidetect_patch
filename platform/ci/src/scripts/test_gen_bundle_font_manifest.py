# scripts/test_gen_bundle_font_manifest.py
"""gen_bundle_font_manifest.py, driven against a built tree.

RUN IT DIRECTLY: `python scripts/test_gen_bundle_font_manifest.py`. This is
NOT a pytest suite - it has no fixtures, so `pytest` collects it by name and
reports whatever it finds as a collection error. That reads exactly like a
broken gate, and on 2026-08-02 it produced one wrong conclusion about this
repository before the files were run the way they are built.

FIXED 2026-08-07: running it directly used to execute NOTHING. The file
defined `test_*` functions and had no `__main__` block, while the docstring
claimed it "asserts at import time" - it does not, and never did. So the
documented invocation exited 0 having checked nothing, which is the
indistinguishable-from-passing shape this project keeps finding. There is a
runner at the bottom now, and it prints what it checked.
"""
import json
import os
import re
import sys

from gen_bundle_font_manifest import build_manifest, emit_manifest

FONTS = os.path.normpath(os.path.join(os.path.dirname(__file__), "..",
                                      "browser", "fonts"))
MANIFEST = os.path.join(FONTS, "bundle-fonts.list")

# The families of the list: one per face's Windows name, one per nameID 1 that
# differs from it, and Firefox's own Twemoji Mozilla.
#
# SOURCE: the retail Firefox 159 on the reference Windows, read side by side
# with a browser holding this list (2026-12-22/23): the same names resolve. It
# replaces the 67 of the 120-file set, which had no family for the styled names
# a retail resolves ("Segoe UI Semibold", "Calibri Light").
EXPECTED = {
    "Arial", "Arial Black", "Bahnschrift", "Calibri", "Calibri Light",
    "Cambria", "Cambria Math", "Candara", "Candara Light", "Comic Sans MS",
    "Consolas", "Constantia", "Corbel", "Corbel Light", "Courier New",
    "Ebrima", "Franklin Gothic", "Franklin Gothic Medium", "Gabriola",
    "Gadugi", "Georgia", "Impact", "Ink Free", "Javanese Text",
    "Leelawadee UI", "Leelawadee UI Semilight", "Lucida Console",
    "Lucida Sans Unicode", "MS Gothic", "MS PGothic", "MS UI Gothic",
    "MV Boli", "Malgun Gothic", "Malgun Gothic Semilight", "Marlett",
    "Microsoft Himalaya", "Microsoft JhengHei", "Microsoft JhengHei Light",
    "Microsoft JhengHei UI", "Microsoft JhengHei UI Light",
    "Microsoft New Tai Lue", "Microsoft PhagsPa", "Microsoft Sans Serif",
    "Microsoft Tai Le", "Microsoft YaHei", "Microsoft YaHei Light",
    "Microsoft YaHei UI", "Microsoft YaHei UI Light", "Microsoft Yi Baiti",
    "MingLiU-ExtB", "MingLiU_HKSCS-ExtB", "MingLiU_MSCS-ExtB",
    "Mongolian Baiti", "Myanmar Text", "NSimSun", "Nirmala Text",
    "Nirmala Text Semilight", "Nirmala UI", "Nirmala UI Semilight",
    "PMingLiU-ExtB", "Palatino Linotype", "Sans Serif Collection",
    "Segoe Fluent Icons", "Segoe MDL2 Assets", "Segoe Print", "Segoe Script",
    "Segoe UI", "Segoe UI Black", "Segoe UI Emoji", "Segoe UI Historic",
    "Segoe UI Light", "Segoe UI Semibold", "Segoe UI Semilight",
    "Segoe UI Symbol", "Segoe UI Variable", "SimSun", "SimSun-ExtB",
    "SimSun-ExtG", "Sitka", "Sitka Text", "Sylfaen", "Symbol", "Tahoma",
    "Times New Roman", "Trebuchet MS", "Twemoji Mozilla", "Verdana",
    "Webdings", "Wingdings", "Yu Gothic", "Yu Gothic Light",
    "Yu Gothic Medium", "Yu Gothic UI", "Yu Gothic UI Light",
    "Yu Gothic UI Semibold", "Yu Gothic UI Semilight",
}

# v2 record: f|file|index|w_min|w_max|stretch_min|stretch_max|style|psname
#            |upem|ascent|descent|lineGap|xHeight|capHeight
#            |underlineOffset|underlineSize|strikeoutOffset|strikeoutSize
FACE_FIELDS = 19


def test_manifest_family_set_equals_the_expected():
    names = {f["name"] for f in build_manifest(FONTS)["families"]}
    assert names == EXPECTED, f"missing={EXPECTED-names} extra={names-EXPECTED}"


def test_every_face_references_an_existing_file():
    for fam in build_manifest(FONTS)["families"]:
        assert fam["faces"], f"{fam['name']} has no faces"
        for fc in fam["faces"]:
            assert os.path.exists(os.path.join(FONTS, fc["file"]))
            assert isinstance(fc["index"], int) and fc["index"] >= 0


def test_checked_in_manifest_matches_the_generator():
    """The shipped file must be exactly what the generator produces.

    It is read at font-list init and its numbers now drive layout, so a hand
    edit or a stale copy after a font file changes would be invisible until it
    showed up as a rendering difference.
    """
    with open(MANIFEST, "r", encoding="utf-8", newline="") as f:
        on_disk = f.read()
    regenerated = emit_manifest(build_manifest(FONTS))
    assert on_disk == regenerated, (
        "browser/fonts/bundle-fonts.list is not what the generator emits - "
        "re-run scripts/gen_bundle_font_manifest.py (never hand-edit it)")


def test_a_static_face_has_the_weight_directwrite_gives_it():
    """Firefox on Windows reads IDWriteFont::GetWeight, which is not always
    OS/2 usWeightClass: DirectWrite says 300 for Candara Light, OS/2 says 400,
    and "Candara Light" text then measured other than on a retail."""
    with open(os.path.join(os.path.dirname(__file__),
                           "windows-font-source.json"), encoding="utf-8") as f:
        weights = {r["file"]: r["weights"] for r in json.load(f)["files"]}
    with open(MANIFEST, "r", encoding="utf-8") as f:
        faces = [line.split("|")[1:5] for line in f if line.startswith("f|")]
    static = [(name, index, int(w)) for name, index, w, top in faces
              if w == top and name in weights]
    assert [(n, i, w) for n, i, w in static if weights[n][i] != w] == []
    assert ("Candaral.ttf", "0", 300) in static


def test_names_are_read_by_the_generators_rule_not_the_librarys():
    """The same files must give the same manifest whatever fontTools is
    installed. 4.67 changed `getDebugName` to prefer the Windows record, and
    Microsoft Himalaya's PostScript name differs between its two records:
    the regenerated manifest changed one row with no file changed (2026-10-25).
    Here on the real file, and on a table with only one of the two records."""
    from fontTools.ttLib import TTFont, newTable
    from gen_bundle_font_manifest import _name

    himalaya = TTFont(os.path.join(FONTS, "himalaya.ttf"), lazy=True)["name"]
    records = {(r.platformID, r.langID): r.toUnicode()
               for r in himalaya.names if r.nameID == 6}
    assert records[(1, 0)] != records[(3, 0x409)], (
        "the file no longer has two different PostScript names: this test "
        "needs another face that does")
    assert _name(himalaya, 6) == "MicrosoftHimalaya"
    with open(MANIFEST, "r", encoding="utf-8") as f:
        assert "|normal|MicrosoftHimalaya|" in f.read()

    windows_only = newTable("name")
    windows_only.names = []
    windows_only.setName("Only Windows", 6, 3, 1, 0x409)
    assert _name(windows_only, 6) == "Only Windows"
    assert _name(windows_only, 16) is None


def test_every_face_record_has_the_v2_field_count():
    with open(MANIFEST, "r", encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            if line.startswith("f|"):
                got = len(line.rstrip("\n").split("|"))
                assert got == FACE_FIELDS, (
                    f"line {n}: {got} fields, expected {FACE_FIELDS}")


def test_vertical_metrics_are_present_and_sane():
    """Guards the numbers gfxFont::SanitizeMetrics imposes on all three
    backends. A zero upem would make every derived metric garbage; a
    non-positive ascent or a negative descent would mean the usWin*-vs-sTypo*
    resolution picked the wrong sign, which is the one mistake in
    _vertical_metrics() that would still produce plausible-looking output.
    """
    seen = 0
    for fam in build_manifest(FONTS)["families"]:
        for fc in fam["faces"]:
            v = fc["vmetrics"]
            where = f"{fam['name']} / {fc['file']}#{fc['index']}"
            assert 16 <= v["upem"] <= 16384, f"{where}: upem {v['upem']}"
            assert v["ascent"] > 0, f"{where}: ascent {v['ascent']}"
            assert v["descent"] >= 0, (
                f"{where}: descent {v['descent']} - it is stored POSITIVE")
            assert v["lineGap"] >= 0, f"{where}: lineGap {v['lineGap']}"
            # An em box more than 4x the design size means the wrong table.
            assert v["ascent"] + v["descent"] <= 4 * v["upem"], (
                f"{where}: ascent+descent {v['ascent'] + v['descent']} "
                f"vs upem {v['upem']}")
            assert 0 <= v["xHeight"] <= v["upem"], f"{where}: xHeight"
            assert 0 <= v["capHeight"] <= v["upem"], f"{where}: capHeight"
            assert v["underlineSize"] >= 0, f"{where}: underlineSize"
            seen += 1
    assert seen >= 100, f"only {seen} faces carried metrics"


def test_use_typo_metrics_actually_selects_a_different_source():
    """The USE_TYPO_METRICS branch is the whole reason the offline model
    reproduces DirectWrite. If no bundled font sets the bit, the branch has
    never executed and the agreement with Windows would be luck.
    """
    from fontTools.ttLib import TTCollection, TTFont
    from gen_bundle_font_manifest import USE_TYPO_METRICS, _iter_faces

    with_bit = []
    for file_name, index, tt in _iter_faces(FONTS):
        if "OS/2" not in tt:
            continue
        if getattr(tt["OS/2"], "fsSelection", 0) & USE_TYPO_METRICS:
            with_bit.append(f"{file_name}#{index}")
    assert with_bit, (
        "no bundled face sets USE_TYPO_METRICS, so that branch of "
        "_vertical_metrics() is dead code and untested")
    print(f"    USE_TYPO_METRICS set on {len(with_bit)} faces "
          f"(e.g. {with_bit[:3]})")


def test_alias_table_is_present_and_canonical():
    """The alias table, which replaces the host registry on Windows and gives
    the other platforms the same set.

    The two names a commercial fingerprinting service actually probes must be
    there: they are why this exists (raw_fonts_n was 8 on Windows and 6 on
    Linux, measured 2026-08-07 on the shipped firefox-18).

    55 rows: the 17 localized names of the bundled fonts, and 38 of the
    FontSubstitutes of the reference registry, sDirectWriteSubs and the optical
    sizes, the set the retail comparison of 2026-12-22 ran on. The
    22 rows written by hand are gone: a name that is now a family of its own
    ("Sitka Text") is not an alias.
    """
    manifest = build_manifest(FONTS)
    aliases = dict((a.lower(), t) for a, t in manifest["aliases"])
    families = {f["name"].lower() for f in manifest["families"]}
    assert len(aliases) == 55, f"{len(aliases)} aliases"
    assert aliases.get("helv") == "Microsoft Sans Serif"
    assert aliases.get("tms rmn") == "Times New Roman"
    assert aliases.get("small fonts") == "Arial"
    assert aliases.get("sitka banner") == "Sitka"
    for a, t in aliases.items():
        # Never at itself, never a declared family, never a chain.
        assert a != t.lower(), f"self-referencing alias: {a}"
        assert a not in families, f"alias of a declared family: {a}"
        assert t.lower() not in aliases, f"unfollowed chain: {a} -> {t}"
        # A target is always a family of the list, and those are ASCII.
        assert t.isascii(), f"non-ASCII target: {a} -> {t}"
    # The names retail gives these five families in their own language.
    assert aliases["\u5b8b\u4f53"] == "SimSun"
    assert aliases["\u5fae\u8edf\u6b63\u9ed1\u9ad4"] == "Microsoft JhengHei"
    assert aliases["\u5fae\u8f6f\u96c5\u9ed1"] == "Microsoft YaHei"
    assert aliases["\u6e38\u30b4\u30b7\u30c3\u30af"] == "Yu Gothic"
    assert aliases["\ub9d1\uc740 \uace0\ub515"] == "Malgun Gothic"


def test_alias_records_round_trip_through_the_manifest():
    with open(MANIFEST, "r", encoding="utf-8") as f:
        on_disk = [l.rstrip("\n") for l in f if l.startswith("A|")]
    assert on_disk, "no A| record in the manifest"
    for line in on_disk:
        parts = line.split("|")
        assert len(parts) == 3, f"malformed alias record: {line}"
        assert parts[1] and parts[2], f"empty field: {line}"


def _synthetic(path, family, *, legacy=None, sizes=()):
    """A small real font: Windows name records, and with `sizes` a variable font
    whose STAT axis `opsz` names them."""
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.ttGlyphPen import TTGlyphPen

    fb = FontBuilder(1000, isTTF=True)
    fb.setupGlyphOrder([".notdef", "A"])
    fb.setupCharacterMap({65: "A"})
    fb.setupGlyf({g: TTGlyphPen(None).glyph() for g in (".notdef", "A")})
    fb.setupHorizontalMetrics({".notdef": (500, 0), "A": (500, 0)})
    fb.setupHorizontalHeader(ascent=800, descent=-200)
    names = {"familyName": legacy or family, "styleName": "Regular",
             "psName": (legacy or family).replace(" ", "")}
    if legacy:
        names["typographicFamily"] = family
    fb.setupNameTable(names, mac=False)
    fb.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800,
                usWinDescent=200)
    fb.setupPost()
    if sizes:
        fb.setupFvar([("opsz", 8, 12, 72, "Optical Size")], [])
        fb.setupStat(
            [{"tag": "opsz", "name": "Optical Size",
              "values": [{"value": v, "name": n} for n, v in sizes]}])
    fb.save(path)


def _source(folder, files, substitutes=()):
    """A source file that lists `files` with the sha256 they have in folder."""
    import hashlib
    import json

    rows = []
    for name in files:
        with open(os.path.join(folder, name), "rb") as fh:
            rows.append({"file": name,
                         "sha256": hashlib.sha256(fh.read()).hexdigest()})
    path = os.path.join(folder, "source.json")
    with open(path, "w", encoding="utf-8") as fh:
        json.dump({"files": rows, "substitutes": list(substitutes)}, fh)
    return path


GFX = os.path.normpath(os.path.join(os.path.dirname(__file__), "..",
                                    "gfx", "thebes"))


def test_families_and_aliases_come_from_the_files_and_the_registry():
    """The three rules of the names, on fonts built here."""
    import tempfile

    with tempfile.TemporaryDirectory() as d:
        _synthetic(os.path.join(d, "base.ttf"), "Probe Sans")
        # nameID 1 differs from the typographic family: two families.
        _synthetic(os.path.join(d, "semi.ttf"), "Probe Sans",
                   legacy="Probe Sans Semibold")
        _synthetic(os.path.join(d, "var.ttf"), "Probe Flow",
                   sizes=(("Small", 8), ("Text", 12), ("Banner", 72)))
        source = _source(d, ["base.ttf", "semi.ttf", "var.ttf"],
                         substitutes=[["Probe Old,0", "Probe Middle"],
                                      ["Probe Middle", "Probe Sans,186"],
                                      ["Probe Sans", "Arial"],
                                      ["@Probe Vertical", "Probe Sans"]])
        manifest = build_manifest(d, GFX, source_path=source)
    families = {f["name"]: [fc["file"] for fc in f["faces"]]
                for f in manifest["families"]}
    assert families == {"Probe Sans": ["base.ttf", "semi.ttf"],
                        "Probe Sans Semibold": ["semi.ttf"],
                        "Probe Flow": ["var.ttf"]}, families
    aliases = dict(manifest["aliases"])
    assert aliases["Probe Old"] == "Probe Sans", "the chain is not followed"
    assert aliases["Probe Flow Small"] == "Probe Flow"
    assert aliases["Probe Flow Banner"] == "Probe Flow"
    assert "Probe Sans" not in aliases, "a declared family was aliased"
    assert "@Probe Vertical" not in aliases


def test_a_bundle_that_is_not_the_source_is_refused():
    """A file missing, changed or added stops the generator and is named; the
    one font Firefox ships itself is allowed without being in the source."""
    import tempfile

    def refusal(d, source):
        try:
            build_manifest(d, GFX, source_path=source)
        except SystemExit as exc:
            return str(exc)
        return ""

    with tempfile.TemporaryDirectory() as d:
        _synthetic(os.path.join(d, "one.ttf"), "Probe One")
        _synthetic(os.path.join(d, "two.ttf"), "Probe Two")
        source = _source(d, ["one.ttf", "two.ttf"])
        _synthetic(os.path.join(d, "TwemojiMozilla.ttf"), "Twemoji Mozilla")
        assert refusal(d, source) == ""
        _synthetic(os.path.join(d, "three.ttf"), "Probe Three")
        assert "not in the source three.ttf" in refusal(d, source)
        os.remove(os.path.join(d, "three.ttf"))
        with open(os.path.join(d, "one.ttf"), "ab") as fh:
            fh.write(b"\0")
        assert "other bytes one.ttf" in refusal(d, source)
        os.remove(os.path.join(d, "two.ttf"))
        assert "missing two.ttf" in refusal(d, source)


def main() -> int:
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_")]
    failed = []
    for t in tests:
        try:
            t()
            print(f"  [ok ] {t.__name__}")
        except AssertionError as exc:
            failed.append((t.__name__, exc))
            print(f"  [FAIL] {t.__name__}: {exc}")
        except Exception as exc:  # a broken test is not a pass either
            failed.append((t.__name__, exc))
            print(f"  [ERROR] {t.__name__}: {type(exc).__name__}: {exc}")
    print()
    if failed:
        print(f"{len(failed)}/{len(tests)} FAILED")
        return 1
    print(f"all {len(tests)} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())


def test_the_package_list_ships_every_font_file():
    """A file in browser/fonts that StealthFonts.mozbuild does not name is in
    no package, and the list declares a face the browser does not have."""
    with open(os.path.join(FONTS, "StealthFonts.mozbuild"), encoding="utf-8") as f:
        named = set(re.findall(r'^ {8}"([^"]+)",$', f.read(), re.M))
    present = {n for n in os.listdir(FONTS)
               if n.lower().endswith((".ttf", ".ttc", ".otf"))}
    # TwemojiMozilla.ttf is Firefox's own, listed by browser/fonts/moz.build.
    assert named - {"bundle-fonts.list"} == present - {"TwemojiMozilla.ttf"}
