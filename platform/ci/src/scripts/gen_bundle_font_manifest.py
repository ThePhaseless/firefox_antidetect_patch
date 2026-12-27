#!/usr/bin/env python3
"""Offline generator for browser/fonts/bundle-fonts.list.

Reads every bundled font file (.ttf / .ttc) under browser/fonts/ with
fontTools, expands .ttc collections into their individual faces, groups the
faces into the families Windows exposes, and emits a line-based manifest consumed at runtime by the (later, C++) uniform
font list builder. No OS font enumeration is involved - everything here is
derived straight from the font files themselves.

Manifest format (pipe-delimited, one record per line, ASCII, LF-terminated) -
chosen so the C++ reader is a trivial getline + split, safe at font-list-init:
  # <comment header>
  F|<family name>
  f|<file>|<index>|<w_min>|<w_max>|<stretch_min>|<stretch_max>|<style>|<psname>
    |<upem>|<ascent>|<descent>|<lineGap>|<xHeight>|<capHeight>
    |<underlineOffset>|<underlineSize>|<strikeoutOffset>|<strikeoutSize>
(the second line is a continuation of the same record - one physical line)
An `f` record belongs to the most recent `F` family. Family/PostScript names
never contain `|`, so the split is unambiguous.

WHICH FILES. windows-font-source.json, next to this script, written on the
reference Windows by gen_windows_font_source.py: every font file Windows itself
installs (its component is a Microsoft one), with its sha256, and the
FontSubstitutes of that registry. The bundle must hold exactly those files, byte
for byte, plus the one Firefox ships by itself; anything else is refused.

WHICH NAMES. Every name comes from a rule, never from a list written here:
  * a family per face, from the Windows name records (nameID 21, 16, else 1);
  * a family per nameID 1 that differs from it, with only its own faces, which
    is what a page gets for "Segoe UI Semibold" or "Calibri Light";
  * an alias per FontSubstitutes entry and per Mozilla's sDirectWriteSubs;
  * an alias per optical size of a variable font (STAT axis `opsz`):
    "<family> <optical size name>" resolves to the family. Retail Firefox
    resolves such a name in a page that asks for it before the family, and
    draws the fallback in a page that asked for the family first (159.0 on
    Windows 11 26200); the alias answers it in both;
  * an alias per localized family name: every nameID 1 or 16 record of the
    Windows platform that is not ASCII, the names Mozilla's
    ReadOtherFamilyNamesForFace gives a face once the font loader has read its
    name table. As an alias it is there from the first page.

Usage: python gen_bundle_font_manifest.py
Writes: browser/fonts/bundle-fonts.list
"""
from __future__ import annotations

import hashlib
import json
import os
import re

from fontTools.ttLib import TTCollection, TTFont

SOURCE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "windows-font-source.json")

# OS/2 usWidthClass (1-9) -> CSS font-stretch percentage.
WIDTH_CLASS_TO_PERCENT = {
    1: 50.0,
    2: 62.5,
    3: 75.0,
    4: 87.5,
    5: 100.0,
    6: 112.5,
    7: 125.0,
    8: 150.0,
    9: 200.0,
}

# Standard OpenType OS/2.usWeightClass names (the spec's own weight-class
# table). Used only to recognize a compound family name (nameID 1) that
# encodes its weight as a trailing word - e.g. "Franklin Gothic Medium" - so a
# WWS base family ("Franklin Gothic") can be derived for a face whose file
# carries no typographic-family (nameID 16) or WWS-family (nameID 21) record
# of its own.
WEIGHT_WORD_TO_CLASS = {
    "Thin": 100,
    "ExtraLight": 200,
    "UltraLight": 200,
    "Light": 300,
    "Medium": 500,
    "SemiBold": 600,
    "DemiBold": 600,
    "Demi": 600,
    "Bold": 700,
    "ExtraBold": 800,
    "UltraBold": 800,
    "Black": 900,
    "Heavy": 900,
}

# Legacy GDI-era compound family names that predate the WWS/typographic-family
# model. These files also carry a typographic-family (nameID 16) record
# pointing at a shorter base (e.g. "Arial Black" -> nameID16 "Arial").
#
# EMPTY since 2026-08-07, and the reason is worth keeping. It used to hold
# "Arial Black", on the stated premise that "the classic/CSS-visible Windows
# font list keeps the compound name as its own family". That premise was never
# checked and is FALSE for the thing that matters, which is not the Windows
# font list but what Firefox exposes to a page on Windows. Driven directly -
# retail Firefox 152.0.6, throwaway profile, no Playwright and no build of ours
# in the loop - "Arial Black" does NOT resolve as a family name, while "Arial"
# does. DWrite groups it as the 900 weight of Arial, so folding it into the
# typographic family is what reproduces a real browser.
#
# The test that found it needs TWO different fallbacks (`"X", monospace` and
# `"X", cursive`): a single monospace fallback calls Consolas unresolved,
# because Consolas IS the monospace fallback.
# [PROVEN AND WITHDRAWN ON 2026-08-09.] For a few hours this set held
# "Arial Black", to emit that family separately instead of folding it. The
# measurement that justified it was taken against a local build that reports
# 151.0 but is NOT a retail: unsigned, ProductName "Nightly", IsPrivateBuild
# true. Against a 151.0 downloaded from archive.mozilla.org and verified by
# Authenticode as signed by Mozilla, the answer is the opposite: `font-weight:900`
# on Arial measures 277.5833, that is, the retail USES Arial Black as the
# weight-900 face - which is exactly what the folding reproduces, and what this
# build already did. The line above was right; the "defect" was the comparison
# build.
KEEP_GDI_NAME = set()

# The fonts a STOCK Firefox ships itself, by file name.
#
# The attribution test above answers "did this come from Windows?". That is the
# wrong question, and the comment above it says so out loud: it names Twemoji
# Mozilla as something to EXCLUDE because Mozilla wrote it. The question that
# decides realness is a different one - "does a real Firefox on Windows have
# this?" - and the two answers differ on exactly one file in the whole bundle.
#
# Verified by opening two signed retail installs: their <install>/fonts/
# directory contains ONE file, and it is this one. It is not a Windows font, it
# is Firefox's own colour-emoji fallback, and a page reaches it.
#
# Measured 2026-08-16, 72px, one browser per case, against a certified retail
# 151.0: with the family undeclared a flag sequence measured 52.599998 (the sum
# of two separate Segoe UI Emoji glyphs, so no ligature) and a lone regional
# indicator 23.066667; with it declared both measure 72.0, which is what the
# judge answers. The manifest already NAMED it in the colour-fallback prefix
# line (`P|Segoe UI Emoji|Twemoji Mozilla`), pointing at a family that did not
# exist, so that half of the line was inert.
#
# By FILE NAME and not by attribution, because the file name is what upstream
# controls; a rename upstream must break this loudly rather than silently drop
# the family again.
_FIREFOX_SUPPLIED_FILES = ("TwemojiMozilla.ttf",)


def _name(name_table, name_id):
    """Record `name_id` of a face, read by THIS generator's rule: the first
    English record in table order - Macintosh (1, 0) or Windows (3, 0x409),
    and the table is sorted by platform, so Macintosh when a font has both -
    else any record that decodes, else None.

    WARNING: OUR RULE, NOT THE LIBRARY'S. This was `name_table.getDebugName`, whose
    preference is fontTools' to change, and fontTools 4.67 changed it to the
    Windows record first. Microsoft Himalaya carries 'MicrosoftHimalaya'
    (Macintosh) and 'Microsoft Himalaya' (Windows) as its PostScript name, so
    the same 120 files gave two different manifests depending on what was
    installed (measured 2026-10-25, 4.60 against 4.67), and nothing in CI ran
    the generator to notice. The rule kept is the one every manifest so far
    was generated with: the face names it picks are the ones the release gate
    validated, the PostScript name included, which is what CoreText matches a
    face by (CoreTextFontList.cpp).
    """
    any_name = None
    for record in name_table.names:
        if record.nameID != name_id:
            continue
        try:
            value = record.toUnicode()
        except UnicodeDecodeError:
            continue
        if (record.platformID, record.langID) in ((1, 0), (3, 0x409)):
            return value
        any_name = value
    return any_name


def _windows_name(name_table, name_id):
    """Record `name_id` in the Windows platform, English (3, 1, 0x409): the one
    DirectWrite names a family by. A face without it falls to `_name`."""
    record = name_table.getName(name_id, 3, 1, 0x409)
    return record.toUnicode() if record else _name(name_table, name_id)


def _check_files(fonts_dir, source):
    """The font files of `fonts_dir` are those of `source` and Firefox's own,
    byte for byte. A file missing, changed or added is refused by name."""
    expected = {row["file"]: row["sha256"] for row in source["files"]}
    present = {n for n in os.listdir(fonts_dir)
               if n.lower().endswith((".ttf", ".ttc", ".otf"))}
    wrong = ["missing %s" % n for n in sorted(set(expected) - present)]
    wrong += ["not in the source %s" % n for n in sorted(
        present - set(expected) - set(_FIREFOX_SUPPLIED_FILES))]
    for name in sorted(present & set(expected)):
        with open(os.path.join(fonts_dir, name), "rb") as fh:
            if hashlib.sha256(fh.read()).hexdigest() != expected[name]:
                wrong.append("other bytes %s" % name)
    if wrong:
        raise SystemExit("gen_bundle_font_manifest: the bundle is not the "
                         "source: " + "; ".join(wrong))


def _iter_faces(fonts_dir):
    """Yield (file_name, face_index, TTFont) for every face of every bundled
    .ttf/.ttc under fonts_dir, expanding .ttc collections face by face."""
    for file_name in sorted(os.listdir(fonts_dir)):
        low = file_name.lower()
        path = os.path.join(fonts_dir, file_name)
        if low.endswith(".ttc"):
            coll = TTCollection(path, lazy=True)
            for index in range(len(coll.fonts)):
                yield file_name, index, TTFont(path, fontNumber=index, lazy=True)
        elif low.endswith(".ttf") or low.endswith(".otf"):
            yield file_name, 0, TTFont(path, lazy=True)


def _face_style(os2, head):
    italic = bool(os2.fsSelection & 0x0001) or bool(head.macStyle & 0x0002)
    return "italic" if italic else "normal"


def _weight_range(tt, os2, index, directwrite):
    """The axis of a variable face; of a static one, the weight DirectWrite
    gives it (the source records it; OS/2 only for the fonts a test builds)."""
    if "fvar" in tt:
        for axis in tt["fvar"].axes:
            if axis.axisTag == "wght":
                return [int(round(axis.minValue)), int(round(axis.maxValue))]
    w = int(os2.usWeightClass) if directwrite is None else directwrite[str(index)]
    return [w, w]


def _stretch_range(tt, os2):
    if "fvar" in tt:
        for axis in tt["fvar"].axes:
            if axis.axisTag == "wdth":
                return [float(axis.minValue), float(axis.maxValue)]
    pct = WIDTH_CLASS_TO_PERCENT.get(int(os2.usWidthClass), 100.0)
    return [pct, pct]


# OS/2 fsSelection bit 7: "use the sTypo* fields as the default line spacing".
USE_TYPO_METRICS = 1 << 7

# DirectWrite's grayscale glyph-coverage ladder - the alpha values a Windows
# Firefox actually produces when it rasterises text.
#
# WHY THIS EXISTS. The coverage of a glyph's antialiased edge is computed by the
# platform rasteriser, and the two disagree STRUCTURALLY, not marginally.
# Measured 2026-08-07 over 48 combinations (4 families x 6 sizes x 2 weights),
# black text on transparent so the alpha channel IS the coverage:
#
#     Windows / DirectWrite :   9-19 distinct alpha levels per render
#     Linux   / FreeType    : 193-256 distinct levels; 16 of the 48 used all 256
#
# So a detector does not need to compare a hash to tell the two apart - it can
# COUNT the levels. That is a far more robust tell than a hash mismatch, because
# two genuine Windows machines produce different hashes anyway (the value varies
# with the Windows build and the ClearType settings) while both produce a level
# COUNT in the low tens.
#
# THE VALUES. Union over the 48 Windows cases was 32 levels, but they are not 32
# independent ladders: 9 of these appear in all 48 renders and 8 more in about
# half, while the remaining 15 show up in 1-8 cases each. The 17 below are the
# ones present in >=10 of 48 - i.e. the ladder itself, with the rest being
# occasional extras. The step sizes narrow towards the top
# (18,17,18,17,17,17,17,17,15,16,16,15,15,15,13,12), which is the signature of
# gamma-corrected quantisation.
#
# This is MEASURED data, not derived from the font files, so unlike everything
# else in this generator it is a constant here rather than something read out of
# the fonts. It is shipped in the manifest so the runtime has one canonical copy
# and no platform computes it.
DWRITE_COVERAGE_LADDER = [
    0, 18, 35, 53, 70, 87, 104, 121, 138, 153, 169, 185, 200, 215, 230, 243, 255
]


def _vertical_metrics(tt, os2, head):
    """Vertical metrics in FONT UNITS, resolved the way DirectWrite resolves
    them - because the persona this build claims is Windows, so the numbers a
    real Windows Firefox produces are the correct target, not the font's raw
    tables.

    DWRITE_FONT_METRICS uses OS/2 usWinAscent/usWinDescent + hhea lineGap,
    except when fsSelection bit 7 (USE_TYPO_METRICS) is set, where it switches
    to the sTypo* trio. That rule was validated offline against the shipped
    Windows build with the canvas metrics override disabled: it reproduces
    DWrite's own output for 72/72 bundled families, including the four
    (Cambria Math, Gabriola, Sitka Small, Bahnschrift) where the raw usWin*
    numbers differ wildly - those are exactly the USE_TYPO_METRICS ones.

    Descent is stored POSITIVE (distance below the baseline), matching both
    usWinDescent and gfxFont::Metrics.

    Only the VERTICAL axis is carried. Measured 2026-08-07 cross-OS on the
    shipped binary: every width (advance, spaceWidth, zeroWidth) is already
    byte-identical because shaping is HarfBuzz in-tree, while ascent/descent
    diverged on 58 of 72 families, capHeight on 10 and xHeight on 5. Width
    fields here would be data nobody needs.
    """
    if getattr(os2, "fsSelection", 0) & USE_TYPO_METRICS:
        ascent = int(os2.sTypoAscender)
        descent = int(-os2.sTypoDescender)
    else:
        ascent = int(os2.usWinAscent)
        descent = int(os2.usWinDescent)

    # The LINE GAP is the "absorbed" one, not hhea.lineGap raw.
    #
    # Ascent/descent above were validated against the shipped Windows build for
    # 72/72 families; the gap never was, and taking hhea.lineGap directly was
    # simply wrong. It shows up in the LINE BOX rather than in ascent+descent,
    # so an inline-span probe cannot see it - which is why the parity gate
    # reported these families as matching while a position:absolute box did not.
    #
    # Measured 2026-08-07: line-height:normal per family on the real Windows
    # build, against every candidate rule. The classic "the win metrics already
    # absorbed the gap" formula wins:
    #
    #     hhea.lineGap                                      58/69
    #     OS/2.sTypoLineGap                                 20/69
    #     0                                                 52/69
    #     max(0, hhea.lineGap - (winAsc+winDesc            *63/69*
    #                            - (hheaAsc - hheaDesc)))
    #
    # A variant taking ascent/descent always from usWin* scores 64/69 on line
    # height but is rejected: it wrecks ascent/descent, e.g. Cambria Math 401px
    # against the 85px Windows actually produces. The pair below is the one that
    # holds BOTH axes.
    #
    # Six families still miss - Bahnschrift, Cambria Math, Gabriola, Segoe
    # Fluent Icons, Segoe MDL2 Assets, Sitka Small - all symbol/math/decorative
    # faces where our internal and external leading both come out 0, so layout
    # takes the emHeight*1.2 branch (ReflowInput's kNormalLineHeightFactor)
    # while Windows produces something else. Two of them land on exactly
    # 72*1.35 = 97.2, a non-integer that em+IL+EL cannot produce, so Windows is
    # on a path not yet identified. Documented rather than guessed at.
    hhea = tt["hhea"] if "hhea" in tt else None
    if getattr(os2, "fsSelection", 0) & USE_TYPO_METRICS:
        # The font asked for its typo metrics to be the line spacing, and
        # DirectWrite takes the trio WHOLE - gap included, not absorbed.
        # Measured on the four bundled faces that set the bit: the leading
        # Windows produces is exactly sTypoLineGap scaled, 15/13/51/19 px at
        # 72px for Bahnschrift, Cambria Math, Gabriola and Sitka Small, where
        # the absorbed formula gives 0 and layout then falls into the
        # emHeight*1.2 branch at 86.4px.
        line_gap = int(os2.sTypoLineGap)
    elif hhea is not None:
        absorbed = (int(os2.usWinAscent) + int(os2.usWinDescent)) - (
            int(hhea.ascender) - int(hhea.descender))
        line_gap = max(0, int(hhea.lineGap) - absorbed)
    else:
        line_gap = 0

    # sxHeight / sCapHeight exist only from OS/2 version 2. 0 means "absent",
    # and the C++ side derives a fallback the way the backends already do.
    has_v2 = int(getattr(os2, "version", 0)) >= 2
    x_height = int(getattr(os2, "sxHeight", 0) or 0) if has_v2 else 0
    cap_height = int(getattr(os2, "sCapHeight", 0) or 0) if has_v2 else 0

    post = tt["post"] if "post" in tt else None

    return {
        "upem": int(head.unitsPerEm),
        "ascent": ascent,
        "descent": descent,
        "lineGap": line_gap,
        "xHeight": x_height,
        "capHeight": cap_height,
        "underlineOffset": int(post.underlinePosition) if post else 0,
        "underlineSize": int(post.underlineThickness) if post else 0,
        "strikeoutOffset": int(getattr(os2, "yStrikeoutPosition", 0) or 0),
        "strikeoutSize": int(getattr(os2, "yStrikeoutSize", 0) or 0),
    }


def _parse_substitute_table(path: str, table_name: str) -> list[tuple[str, str]]:
    """Extract the {"alias", "target"} pairs of one C table, in file order.

    Parsed out of the C source rather than transcribed, because a second copy
    of a list is a copy that drifts - this repository already carries that
    exact defect in ci_font_gate.py's hand-copied EXPECTED_72, and its own docs
    flag it as a risk.
    """
    with open(path, "r", encoding="utf-8") as f:
        src = f.read()
    start = src.index(table_name)
    end = src.index("};", start)
    body = src[start:end]
    pairs = re.findall(r'\{\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*\}', body)
    if not pairs:
        raise SystemExit(f"no pair extracted from {table_name} in {path}")
    return [(a, b) for a, b in pairs]


def build_aliases(substitutes, gfx_dir: str, opsz=(), families=()):
    """The alias table, the same on every OS.

    WHY THIS IS DATA AND NOT A LOOKUP. A font name that is not a family can
    still resolve, through Windows' substitute table, and a page reads the
    difference. gfxDWriteFontList reads that table from the HOST REGISTRY, which
    differs per Windows install and does not exist on Linux, so the table is
    declared here instead.

    Sources, the first that names an alias wins: the FontSubstitutes of the
    reference Windows (`substitutes`), Mozilla's sDirectWriteSubs, and the
    optical sizes of the bundled variable fonts (`opsz`). A target that is
    itself an alias is followed to its end (Helv -> MS Sans Serif -> Microsoft
    Sans Serif). A name that is a declared family is not aliased. A target we do
    not declare stays: it falls back exactly as if the row were not there.
    """
    pairs = []
    for name, value in substitutes:
        # "Arial Baltic,186" -> "Arial,186": the number is the GDI charset.
        # "@name" entries are the vertical variants, which no page asks for.
        if not name.startswith("@"):
            pairs.append((name.split(",")[0], value.split(",")[0]))
    dwrite = os.path.join(gfx_dir, "gfxDWriteFontList.cpp")
    pairs += _parse_substitute_table(dwrite, "sDirectWriteSubs[]")
    pairs += list(opsz)

    declared = {n.lower() for n in families}
    table = {}
    for alias, target in pairs:
        key = alias.lower()
        # The non-ASCII entries of these two tables are the Japanese GDI spellings, which target
        # families of the same spelling that this list does not declare.
        if not (alias.isascii() and target.isascii()):
            continue
        if key in table or key == target.lower() or key in declared:
            continue
        table[key] = (alias, target)

    out = []
    for key, (alias, target) in table.items():
        seen = {key}
        while target.lower() in table and target.lower() not in seen:
            seen.add(target.lower())
            target = table[target.lower()][1]
        out.append((alias, target))
    return sorted(out, key=lambda p: p[0].lower())


def _optical_size_aliases(tt, family):
    """("<family> <value name>", family) for every value of the STAT axis
    `opsz` of a variable font with that axis."""
    if "fvar" not in tt or "STAT" not in tt:
        return []
    if "opsz" not in [a.axisTag for a in tt["fvar"].axes]:
        return []
    stat = tt["STAT"].table
    if not stat.AxisValueArray:
        return []
    tags = [a.AxisTag for a in stat.DesignAxisRecord.Axis]
    out = []
    for value in stat.AxisValueArray.AxisValue:
        if value.Format == 4 or tags[value.AxisIndex] != "opsz":
            continue
        name = _windows_name(tt["name"], value.ValueNameID)
        if name:
            out.append(("%s %s" % (family, name), family))
    return out


def _localized_names(tt, name_id):
    """The non-ASCII Windows records `name_id` of a face, every language."""
    out = []
    for record in tt["name"].names:
        if record.nameID == name_id and record.platformID == 3:
            value = record.toUnicode()
            if not value.isascii():
                out.append(value)
    return out


def _localized_aliases(found, declared):
    """(alias, target) per localized name. A name that two families carry has no
    single answer and stops the generator."""
    table = {}
    for name, target in found:
        if name.lower() in declared:
            continue
        assert "|" not in name and name.isprintable(), name
        other = table.setdefault(name.lower(), (name, target))
        if other[1] != target:
            raise SystemExit("gen_bundle_font_manifest: %r names both %s and %s"
                             % (name, other[1], target))
    return [table[k] for k in sorted(table)]


def _script_enum_values(intl_dir: str) -> dict[str, int]:
    """NAME -> numeric value of mozilla::intl::Script, read from the tree.

    The numeric value is the manifest key for the fallback table, because it is
    what the C++ side already has in hand (`int16_t(aRunScript)`) and needs no
    name lookup at all. UnicodeScriptCodes.h declares every value explicitly
    (`HAN = 17`), so this is a read, not an assumption about ordering.
    """
    path = os.path.join(intl_dir, "UnicodeScriptCodes.h")
    with open(path, "r", encoding="utf-8") as f:
        src = f.read()
    start = src.index("enum class Script : int16_t {")
    end = src.index("};", start)
    out = {}
    for name, val in re.findall(r"(\w+)\s*=\s*(-?\d+)", src[start:end]):
        out[name] = int(val)
    if "HAN" not in out or "LATIN" not in out:
        raise SystemExit("UnicodeScriptCodes.h: enum Script non parsato")
    return out


def build_script_fallback(gfx_dir: str, intl_dir: str) -> dict:
    """The Windows common-fallback font lists, for every OS.

    WHY THIS IS DATA. `gfxPlatform::GetCommonFallbackFonts` is per-platform and
    the two implementations are not the same shape: Windows is a 93-case switch
    on the script plus a character-dependent tail, while the GTK one was a flat
    list with four Windows names prepended - described in its own patch as
    "the same order as gfxWindowsPlatform", which it never was. That is what
    differ. CORRECTED 2026-08-08: this used to cite a bare U+2764 measuring
    31.77 against 40.03 as the motive. Those are Arial's own aveCharWidth - the
    missing-glyph hex box - and both lists actually resolve U+2764 to Segoe UI
    Symbol. The table's real evidence is CJK: U+4E00 is covered by twelve
    bundled families, so a whole-list scan lands on MS Gothic while S|17 gives
    SimSun, as Windows does. Moving the NAMES here makes the choice a
    property of the file; the character CLASSIFICATION (colour presentation,
    Unicode block, general category) stays in shared C++, because it is Unicode
    and identical on every host - it was never the platform's font engine.

    Parsed from gfxWindowsPlatform.cpp, not transcribed, for the same reason as
    build_aliases(): a second copy of a 54-entry list is a copy that drifts.

    CONDITIONALS ARE FLATTENED. A few cases add a font under an `if` on the
    character (`if (aCh > 0xFFFF) SimSun-ExtB`). They are emitted
    unconditionally, which is safe HERE because CommonFontFallback only accepts
    a family that actually has a cmap entry for the character - a font offered
    to a character it does not cover is a no-op. It is not safe in general, so
    the count of flattened conditionals is returned and printed: if it grows,
    re-check that assumption instead of trusting this comment.
    """
    path = os.path.join(gfx_dir, "gfxWindowsPlatform.cpp")
    with open(path, "r", encoding="utf-8") as f:
        src = f.read()

    sig = "void gfxWindowsPlatform::GetCommonFallbackFonts("
    start = src.index(sig)
    # The function ends at the first closing brace in column 0 after it.
    end = src.index("\n}\n", start)
    body = src[start:end]

    sw = body.index("switch (aRunScript) {")
    head, rest = body[:sw], body[sw:]
    # Matching close of the switch: scan braces from the switch keyword.
    depth, cut = 0, None
    for i, ch in enumerate(rest):
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                cut = i
                break
    if cut is None:
        raise SystemExit("switch (aRunScript) non chiuso: parser da rivedere")
    switch_body, tail = rest[:cut], rest[cut + 1:]

    def _strip_comments(s: str) -> str:
        """Remove C comments BEFORE looking for AppendElement calls.

        The first version of this parser did not, and reported LATIN and COMMON
        as offering "Arial" because gfxWindowsPlatform.cpp carries

            // We always append Arial below, so no need to add it here.
            // aFontList.AppendElement("Arial");

        inside those cases. It is the defect the project rules name as the most
        repeated one in this project - a check written against the comment
        instead of the code - and it produced a table that looked plausible.
        """
        s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
        return "\n".join(ln for ln in s.splitlines()
                         if not ln.lstrip().startswith("//"))

    appends = lambda s: re.findall(r'AppendElement\("([^"]+)"\)',
                                   _strip_comments(s))

    # --- prefix: the colour-presentation emoji fonts -----------------------
    prefix = appends(head)
    if not prefix:
        raise SystemExit("prefisso PrefersColor non trovato")

    # --- per-script lists -------------------------------------------------
    values = _script_enum_values(intl_dir)
    per_script: dict[int, list[str]] = {}
    pending: list[str] = []
    fonts: list[str] = []
    flattened = 0
    for line in switch_body.splitlines():
        m = re.match(r"\s*case Script::(\w+):", line)
        if m:
            if fonts:  # a new label group after a block with no break
                pending = []
                fonts = []
            pending.append(m.group(1))
            continue
        got = appends(line)
        if got:
            fonts.extend(got)
        if re.search(r"\bif\s*\(", line):
            flattened += 1
        if "break;" in line:
            for name in pending:
                if name in values and fonts:
                    per_script[values[name]] = list(fonts)
            pending, fonts = [], []

    if len(per_script) < 30:
        raise SystemExit(
            f"only {len(per_script)} scripts extracted: the parser no longer holds")

    # --- tail: Arial, then the symbol/punctuation block, then the rest -----
    # Order in the function is: Arial | if(symbolish){...} | Arial Unicode MS |
    # if(!PrefersColor){emoji}. Split on the conditional block so the C++ side
    # can reproduce the same order under the same condition.
    sym = re.search(r"if \(aRunScript == Script::COMMON.*?\{(.*?)\n  \}",
                    tail, re.S)
    if not sym:
        raise SystemExit("symbol/punctuation block not found in the tail")
    before = tail[:sym.start()]
    after = tail[sym.end():]
    return {
        "prefix": prefix,                       # P|
        "per_script": per_script,               # S|
        "tail_before": appends(before),         # T|
        "symbolish": appends(sym.group(1)),     # Y|
        "tail_after": [f for f in appends(after) if f not in prefix],  # Z|
        "flattened_conditionals": flattened,
    }


def build_manifest(fonts_dir: str, gfx_dir: str | None = None,
                   source_path: str = SOURCE_FILE) -> dict:
    # The alias table belongs to the manifest, so ONE function produces the
    # whole file: building it separately in main() meant build_manifest() and
    # the file on disk disagreed, which the round-trip test caught.
    if gfx_dir is None:
        gfx_dir = os.path.normpath(
            os.path.join(fonts_dir, "..", "..", "gfx", "thebes"))
    with open(source_path, encoding="utf-8") as fh:
        source = json.load(fh)
    _check_files(fonts_dir, source)
    weights = {row["file"]: row.get("weights") for row in source["files"]}
    families: dict[str, list[dict]] = {}
    # nameID 1 -> the faces that carry it and are filed under another family.
    legacy: dict[str, list[dict]] = {}
    opsz: dict[str, str] = {}
    localized: list[tuple[str, str]] = []

    def add_face(name, face):
        families.setdefault(name, []).append(face)

    for file_name, index, tt in _iter_faces(fonts_dir):
        if "name" not in tt or "OS/2" not in tt or "head" not in tt:
            continue

        name_table = tt["name"]
        gdi_name = _windows_name(name_table, 1)
        if not gdi_name:
            continue

        typo_name = _windows_name(name_table, 16)
        wws_name = _windows_name(name_table, 21)
        psname = _name(name_table, 6) or ""

        os2 = tt["OS/2"]
        head = tt["head"]
        face = {
            "file": file_name,
            "index": index,
            "weight": _weight_range(tt, os2, index, weights.get(file_name)),
            "stretch": _stretch_range(tt, os2),
            "style": _face_style(os2, head),
            "psname": psname,
            "vmetrics": _vertical_metrics(tt, os2, head),
        }

        family = gdi_name
        if wws_name and wws_name != gdi_name:
            family = wws_name
        elif typo_name and typo_name != gdi_name and gdi_name not in KEEP_GDI_NAME:
            family = typo_name

        add_face(family, face)
        opsz.update(_optical_size_aliases(tt, family))
        if file_name not in _FIREFOX_SUPPLIED_FILES:
            localized += [(n, gdi_name) for n in _localized_names(tt, 1)]
            localized += [(n, family) for n in _localized_names(tt, 16)]
        if family != gdi_name and file_name not in _FIREFOX_SUPPLIED_FILES:
            legacy.setdefault(gdi_name, []).append(face)

        # A compound name with no typographic-family record of its own
        # (Franklin Gothic Medium has neither nameID 16 nor 21): Windows
        # exposes the weight-word-stripped base as a family as well.
        if family == gdi_name and not typo_name and not wws_name:
            words = gdi_name.split(" ")
            if (
                len(words) > 1
                and words[-1] in WEIGHT_WORD_TO_CLASS
                and gdi_name not in KEEP_GDI_NAME
            ):
                add_face(" ".join(words[:-1]), dict(face))

    declared = {n.lower() for n in families}
    for name, faces in legacy.items():
        if name.isascii() and name.lower() not in declared:
            families[name] = faces

    result_families = []
    for name in sorted(families):
        faces = sorted(families[name], key=lambda f: (f["file"].lower(), f["index"]))
        result_families.append({"name": name, "faces": faces})

    intl_dir = os.path.normpath(
        os.path.join(gfx_dir, "..", "..", "intl", "components", "src"))
    return {"families": result_families,
            "aliases": build_aliases(source["substitutes"], gfx_dir,
                                     sorted(opsz.items()),
                                     [f["name"] for f in result_families])
            + _localized_aliases(localized, declared | {n.lower() for n in families}),
            "script_fallback": build_script_fallback(gfx_dir, intl_dir)}


def emit_manifest(manifest: dict) -> str:
    """Serialize the manifest dict to the pipe-delimited line format the C++
    reader consumes. See the module docstring for the grammar."""
    lines = [
        "# bundle-fonts.list v3 - generated by scripts/gen_bundle_font_manifest.py; do not edit by hand",
        "# NOTE: the L| coverage ladder was removed 2026-08-08. It is not a property",
        "#   of any font FILE - it is what the rasteriser does to a glyph edge - so it",
        "#   is declared by invisible_core and delivered as a pref. Keeping it here as",
        "#   well would have been a second copy of a value with one owner.",
        "# A|alias|target  - Windows font substitutes, applied on EVERY OS in place of",
        "#   the per-host lookup of HKLM\\...\\FontSubstitutes. Sources: that table of the",
        "#   reference Windows (windows-font-source.json), Mozilla's sDirectWriteSubs,",
        "#   the optical sizes of the bundled variable fonts and their localized names",
        "#   (name table, UTF-8).",
        "# f|file|index|w_min|w_max|stretch_min|stretch_max|style|psname"
        "|upem|ascent|descent|lineGap|xHeight|capHeight"
        "|underlineOffset|underlineSize|strikeoutOffset|strikeoutSize",
        "# v2 adds the vertical metrics, in FONT UNITS (scale by size/upem).",
        "# They exist so no platform backend (DWrite/FreeType/CoreText) computes",
        "# them: each derived its own from the same file and they disagreed on 58",
        "# of 72 families. Descent is positive. See _vertical_metrics().",
    ]
    lines += [
        "# P|font|...        - common-fallback prefix used when the character asks for",
        "#   COLOUR presentation; the same list is appended LAST when it asks for",
        "#   monochrome, which is what gfxWindowsPlatform does.",
        "# S|<Script>|font|...- per-script common-fallback list, keyed by the NUMERIC",
        "#   value of mozilla::intl::Script (HAN=17, LATIN=25, ...), read from",
        "#   UnicodeScriptCodes.h so the key cannot drift from the enum.",
        "# T|font|...        - appended after the per-script list, always.",
        "# Y|font|...        - appended only for symbols/punctuation (the character",
        "#   test stays in shared C++: it is Unicode, not a host font engine).",
        "# Z|font|...        - appended after Y.",
        "#   All five come from gfxWindowsPlatform::GetCommonFallbackFonts, PARSED",
        "#   from the tree. They exist because that function is per-platform and the",
        "#   GTK one was a flat list with four Windows names in front - which is why",
        "#   U+4E00 resolves to MS Gothic without it and SimSun with it.",
    ]
    sf = manifest.get("script_fallback") or {}
    if sf:
        lines.append("P|" + "|".join(sf["prefix"]))
        lines.append("T|" + "|".join(sf["tail_before"]))
        lines.append("Y|" + "|".join(sf["symbolish"]))
        lines.append("Z|" + "|".join(sf["tail_after"]))
        for value in sorted(sf["per_script"]):
            lines.append("S|%d|%s" % (value, "|".join(sf["per_script"][value])))
    for alias, target in manifest.get("aliases", []):
        lines.append("A|%s|%s" % (alias, target))
    for fam in manifest["families"]:
        lines.append("F|" + fam["name"])
        for fc in fam["faces"]:
            w = fc["weight"]
            s = fc["stretch"]
            v = fc["vmetrics"]
            lines.append(
                "f|%s|%d|%d|%d|%g|%g|%s|%s|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d"
                % (fc["file"], fc["index"], w[0], w[1], s[0], s[1],
                   fc["style"], fc["psname"],
                   v["upem"], v["ascent"], v["descent"], v["lineGap"],
                   v["xHeight"], v["capHeight"],
                   v["underlineOffset"], v["underlineSize"],
                   v["strikeoutOffset"], v["strikeoutSize"])
            )
    return "\n".join(lines) + "\n"


def main():
    scripts_dir = os.path.dirname(os.path.abspath(__file__))
    fonts_dir = os.path.normpath(os.path.join(scripts_dir, "..", "browser", "fonts"))
    manifest = build_manifest(fonts_dir)
    out_path = os.path.join(fonts_dir, "bundle-fonts.list")
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(emit_manifest(manifest))
    print(f"wrote {out_path} ({len(manifest['families'])} families)")


if __name__ == "__main__":
    main()
