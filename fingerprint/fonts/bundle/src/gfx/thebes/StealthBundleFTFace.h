/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHBUNDLEFTFACE_H
#define GFX_STEALTHBUNDLEFTFACE_H

// The bundle's font files, handed to FreeType (Linux).
//
// The bundle's bytes are the mapping of the file
// (StealthBundleFontList::FileBlob), one per file, shared by every face. A face
// is opened over them with FT_New_Memory_Face, the call Mozilla's own
// Factory::NewFTFaceFromData makes, so no FreeType symbol beyond the ones
// Firefox already imports is needed. The face's FT_Generic holds one reference
// to the blob and its finalizer releases it: FreeType calls the finalizer
// exactly once, from FT_Done_Face, so the bytes live exactly as long as the
// face does, whatever happens to the cache and to the caller's own reference.
// When FT_New_Memory_Face fails no face exists and nothing was referenced.
// FontData (Mozilla's refcounted buffer) is not involved: it stays the tag's.
//
// One entry for the rest of the engine, StealthCreateBundleSharedFTFace: the
// blob is borrowed (the face takes its own reference), the result is owned
// (already_AddRefed).

#include <ft2build.h>
#include FT_FREETYPE_H

#include "StealthBundleFontList.h"
#include "mozilla/AlreadyAddRefed.h"
#include "mozilla/RefPtr.h"
#include "mozilla/gfx/2D.h"
#include "nsStringFwd.h"

// The SharedFTFace of face aFaceIndex of the bundle file aBlob, which is at
// aPath. The face reads from the mapping (memory stream); GetFontData() is null
// and GetFilename() is aPath, so Mozilla's own code takes the by-file branches
// (CloneFace opens the path, CreateFontInstance reads FC_FILE). The charmap is
// Unicode, else MS symbol, as Factory::NewSharedFTFaceFromData selects it.
//
// aBlob is borrowed; the result is owned. Null when aBlob is null or empty,
// when aPath is empty (a face with no path is refused: nothing downstream can
// describe it), when FreeType cannot open the face or when it has no usable
// charmap. In every failure the blob is as it was (the reference the face took,
// if any, has been released).
already_AddRefed<mozilla::gfx::SharedFTFace> StealthCreateBundleSharedFTFace(
    StealthBundleFontList::FileBlob* aBlob, const nsACString& aPath,
    int aFaceIndex);

#endif  // GFX_STEALTHBUNDLEFTFACE_H
