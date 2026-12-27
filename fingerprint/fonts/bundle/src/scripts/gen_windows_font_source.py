#!/usr/bin/env python3
"""Writes windows-font-source.json: which font files the bundle holds.

Runs on the reference Windows only, read only. A file of C:\\Windows\\Fonts is
in when Windows itself installed it: one of its hard links is in the component
store under a component signed by Microsoft. A Windows with an optional
language font package is refused, because a page there sees more fonts than on
a plain install. The FontSubstitutes of the registry are written next to the
files. Only names, sizes, sha256 and component names are written.

For every file it also writes the weight DirectWrite gives each face, by face
index (IDWriteFont::GetWeight, what Firefox reads), with the sha256 of
the DWrite.dll that said it. It is not always the OS/2 usWeightClass of the file
(candaral.ttf: DirectWrite 300, OS/2 400).

On a new retail, put_windows_fonts.py then puts the listed files into
browser/fonts, and gen_windows_font_prefs.py writes the font prefs.

Usage: python -I gen_windows_font_source.py
"""
from __future__ import annotations

import ctypes
import glob
import hashlib
import json
import os
import re
import uuid
import winreg
from ctypes import wintypes

MICROSOFT_TOKEN = "31bf3856ad364e35"
_CURRENT_VERSION = r"SOFTWARE\Microsoft\Windows NT\CurrentVersion"


def _hard_links(path):
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.FindFirstFileNameW.restype = wintypes.HANDLE
    k.FindFirstFileNameW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD,
                                     ctypes.POINTER(wintypes.DWORD), wintypes.LPWSTR]
    k.FindNextFileNameW.argtypes = [wintypes.HANDLE,
                                    ctypes.POINTER(wintypes.DWORD), wintypes.LPWSTR]
    k.FindClose.argtypes = [wintypes.HANDLE]
    buf = ctypes.create_unicode_buffer(32768)
    size = wintypes.DWORD(len(buf))
    handle = k.FindFirstFileNameW(path, 0, ctypes.byref(size), buf)
    if handle == wintypes.HANDLE(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    links = [buf.value]
    while True:
        size = wintypes.DWORD(len(buf))
        if not k.FindNextFileNameW(handle, ctypes.byref(size), buf):
            break
        links.append(buf.value)
    k.FindClose(handle)
    return links


def _components(path):
    """"<name> <version>" of the Microsoft components that hold the file."""
    out = set()
    for link in _hard_links(path):
        parts = link.split("\\")
        if len(parts) > 3 and parts[2].lower() == "winsxs":
            m = re.match(r"^(?:amd64|arm64|x86|wow64|msil)_(.+?)_([0-9a-f]{16})_([0-9.]+)_",
                         parts[3], re.I)
            if m and m.group(2).lower() == MICROSOFT_TOKEN:
                out.add("%s %s" % (m.group(1).lower(), m.group(3)))
    return sorted(out)


_IID_FACTORY3 = "9A1B41C3-D3BB-466A-87FC-FE67556A3B65"


def _method(obj, slot, restype, argtypes, *args):
    """Calls the method at `slot` of the vtable of a COM object."""
    table = ctypes.cast(obj, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    proto = ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)
    return proto(table[slot])(obj, *args)


def _hr(obj, slot, argtypes, *args):
    result = _method(obj, slot, ctypes.c_long, argtypes, *args)
    if result < 0:
        raise OSError("DirectWrite %#x" % (result & 0xffffffff))


def _directwrite():
    factory = ctypes.c_void_p()
    iid = (ctypes.c_ubyte * 16)(*uuid.UUID(_IID_FACTORY3).bytes_le)
    create = ctypes.windll.dwrite.DWriteCreateFactory
    create.argtypes = [ctypes.c_int, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
    create.restype = ctypes.c_long
    if create(1, ctypes.cast(iid, ctypes.c_void_p), ctypes.byref(factory)) < 0:
        raise OSError("no DirectWrite factory")
    return factory


def _weights(factory, path):
    """Face index -> DirectWrite weight, for the faces of one file."""
    ptr = ctypes.POINTER(ctypes.c_void_p)
    reference, builder, font_set, collection = (ctypes.c_void_p() for _ in range(4))
    # IDWriteFactory3: CreateFontFileReference 7, CreateFontCollectionFromFontSet 37,
    # CreateFontSetBuilder 43. IDWriteFontSetBuilder: AddFontFile is 7, CreateFontSet 6.
    _hr(factory, 7, [wintypes.LPCWSTR, ctypes.c_void_p, ptr], path, None, ctypes.byref(reference))
    _hr(factory, 43, [ptr], ctypes.byref(builder))
    _hr(builder, 7, [ctypes.c_void_p], reference)
    _hr(builder, 6, [ptr], ctypes.byref(font_set))
    _hr(factory, 37, [ctypes.c_void_p, ptr], font_set, ctypes.byref(collection))
    out = {}
    for i in range(_method(collection, 3, ctypes.c_uint32, [])):
        family = ctypes.c_void_p()
        _hr(collection, 4, [ctypes.c_uint32, ptr], i, ctypes.byref(family))
        for j in range(_method(family, 4, ctypes.c_uint32, [])):
            font, face = ctypes.c_void_p(), ctypes.c_void_p()
            _hr(family, 5, [ctypes.c_uint32, ptr], j, ctypes.byref(font))
            if _method(font, 10, ctypes.c_int, []):  # a simulated bold or oblique
                continue
            # IDWriteFont::CreateFontFace 13, IDWriteFontFace::GetIndex 5.
            _hr(font, 13, [ptr], ctypes.byref(face))
            index = _method(face, 5, ctypes.c_uint32, [])
            out[str(index)] = _method(font, 4, ctypes.c_int, [])
    return dict(sorted(out.items()))


def _registry_values(key_path):
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key_path) as key:
        return [winreg.EnumValue(key, i)[:2]
                for i in range(winreg.QueryInfoKey(key)[1])]


def main():
    windows = os.environ["SystemRoot"]
    optional = sorted(os.path.basename(p) for p in glob.glob(os.path.join(
        windows, "servicing", "Packages", "*LanguageFeatures-Fonts-*.mum")))
    if optional:
        raise SystemExit("optional language font packages installed, not a plain "
                         "Windows: %s" % ", ".join(optional[:3]))
    version = dict(_registry_values(_CURRENT_VERSION))
    folder = os.path.join(windows, "Fonts")
    files = []
    factory = _directwrite()
    for name in sorted(os.listdir(folder), key=str.lower):
        if not name.lower().endswith((".ttf", ".ttc", ".otf")):
            continue
        path = os.path.join(folder, name)
        components = _components(path)
        if not components:
            print("not a Windows component, left out: %s" % name)
            continue
        with open(path, "rb") as fh:
            data = fh.read()
        files.append({"file": name, "size": len(data),
                      "sha256": hashlib.sha256(data).hexdigest(),
                      "component": components,
                      "weights": _weights(factory, path)})
    substitutes = sorted(
        [list(pair) for pair in _registry_values(_CURRENT_VERSION + r"\FontSubstitutes")],
        key=lambda p: p[0].lower())
    out = {"windows": {"build": "%s.%s" % (version["CurrentBuild"], version["UBR"]),
                       "lab": version["BuildLabEx"]},
           "files": files, "substitutes": substitutes}
    with open(os.path.join(windows, "System32", "DWrite.dll"), "rb") as fh:
        out["dwrite_sha256"] = hashlib.sha256(fh.read()).hexdigest()
    target = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "windows-font-source.json")
    with open(target, "w", encoding="utf-8", newline="\n") as fh:
        json.dump(out, fh, indent=1, ensure_ascii=True)
        fh.write("\n")
    print("%d files, %d substitutes -> %s" % (len(files), len(substitutes), target))


if __name__ == "__main__":
    main()
