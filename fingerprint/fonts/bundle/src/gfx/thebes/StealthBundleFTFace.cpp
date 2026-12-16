/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthBundleFTFace.h"

#include <string.h>

#include <utility>

#include "mozilla/UniquePtr.h"
#include "nsDebug.h"
#include "nsString.h"

using mozilla::MakeAndAddRef;
using mozilla::MakeUniqueFallible;
using mozilla::UniquePtr;
using mozilla::gfx::Factory;
using mozilla::gfx::SharedFTFace;

// FT_Generic::finalizer of a bundle face: FT_Done_Face calls it once, after the
// face's stream is closed, with the face. It drops the reference the face took
// on the blob. Nothing else in the engine uses the generic of these faces
// (HarfBuzz's own FreeType glue, which would, is not used on a SharedFTFace).
static void ReleaseBlobOfFace(void* aFace) {
  auto* face = static_cast<FT_Face>(aFace);
  static_cast<StealthBundleFontList::FileBlob*>(face->generic.data)->Release();
  face->generic.data = nullptr;
  face->generic.finalizer = nullptr;
}

already_AddRefed<SharedFTFace> StealthCreateBundleSharedFTFace(
    StealthBundleFontList::FileBlob* aBlob, const nsACString& aPath,
    int aFaceIndex) {
  if (!aBlob || !aBlob->Length()) {
    return nullptr;
  }
  if (aPath.IsEmpty()) {
    NS_WARNING(
        "StealthCreateBundleSharedFTFace: a bundle face with no path is "
        "refused");
    return nullptr;
  }
  FT_Library library = Factory::GetFTLibrary();
  if (!library) {
    return nullptr;
  }

  // The same lock Factory::NewFTFaceFromData takes around FT_New_Memory_Face.
  // The face reads the blob's bytes in place: no copy.
  FT_Face face = nullptr;
  Factory::LockFTLibrary(library);
  const FT_Error error =
      FT_New_Memory_Face(library, static_cast<const FT_Byte*>(aBlob->Data()),
                         static_cast<FT_Long>(aBlob->Length()), aFaceIndex,
                         &face);
  Factory::UnlockFTLibrary(library);
  if (error != FT_Err_Ok || !face) {
    // No face exists, so no finalizer will run: nothing was referenced.
    return nullptr;
  }
  // The face keeps the blob alive; from here every failure is
  // Factory::ReleaseFTFace, whose FT_Done_Face runs the finalizer once.
  aBlob->AddRef();
  face->generic.data = aBlob;
  face->generic.finalizer = &ReleaseBlobOfFace;

  // The charmap selection of Factory::NewSharedFTFaceFromData, done while the
  // face is still private to this function.
  if (FT_Select_Charmap(face, FT_ENCODING_UNICODE) != FT_Err_Ok &&
      FT_Select_Charmap(face, FT_ENCODING_MS_SYMBOL) != FT_Err_Ok) {
    Factory::ReleaseFTFace(face);
    return nullptr;
  }

  // The filename is the one the face is known by (CloneFace opens it); the
  // SharedFTFace owns this copy.
  const size_t length = aPath.Length() + 1;
  UniquePtr<char[]> filename = MakeUniqueFallible<char[]>(length);
  if (!filename) {
    Factory::ReleaseFTFace(face);
    return nullptr;
  }
  memcpy(filename.get(), aPath.BeginReading(), aPath.Length());
  filename[aPath.Length()] = '\0';
  return MakeAndAddRef<SharedFTFace>(face, std::move(filename), aFaceIndex);
}
