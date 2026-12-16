/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_TESTSTEALTHBUNDLEDCONSOLAS_H
#define GFX_TESTSTEALTHBUNDLEDCONSOLAS_H

// The bundled Consolas as a data font, for the gtests that need a real font
// entry on every platform: the file is read from <GRE>/fonts and the entry is
// made by the platform font list's MakePlatformFont (fontconfig's on Linux,
// DirectWrite's on Windows). Shared by TestStealthFontMetrics.cpp (Linux) and
// TestStealthHBFace.cpp (both).

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <utility>

#include "FontData.h"
#include "gfxFontEntry.h"
#include "gfxPlatformFontList.h"
#include "mozilla/FontPropertyTypes.h"
#include "nsCOMPtr.h"
#include "nsDirectoryServiceDefs.h"
#include "nsDirectoryServiceUtils.h"
#include "nsIFile.h"
#include "nsIInputStream.h"
#include "nsNetUtil.h"
#include "nsStreamUtils.h"
#include "nsString.h"

// The bundled file, as the product ships it in <GRE>/fonts. Its absence is a
// real failure (the font is part of the product), so the caller asserts; the
// places looked at go to aTried for the message.
inline RefPtr<FontData> StealthLoadBundledConsolas(nsCString& aTried) {
  for (const char* key : {NS_GRE_DIR, NS_XPCOM_CURRENT_PROCESS_DIR}) {
    nsCOMPtr<nsIFile> dir;
    if (NS_FAILED(NS_GetSpecialDirectory(key, getter_AddRefs(dir)))) {
      aTried.AppendPrintf(" [%s: no such directory]", key);
      continue;
    }
    // The directory itself, then its parent (a gtest libxul lives one level
    // below the application).
    for (int level = 0; level < 2 && dir; ++level) {
      nsCOMPtr<nsIFile> file;
      if (NS_FAILED(dir->Clone(getter_AddRefs(file))) ||
          NS_FAILED(file->Append(u"fonts"_ns)) ||
          NS_FAILED(file->Append(u"consola7_00.ttf"_ns))) {
        break;
      }
      // GetPath, not GetNativePath: GetNativePath(nsACString&) exists only where a native path is narrow (not on Windows).
      nsAutoString wide;
      file->GetPath(wide);
      const NS_ConvertUTF16toUTF8 path(wide);
      aTried.AppendPrintf(" [%s]", path.get());
      nsCString bytes;
      nsCOMPtr<nsIInputStream> stream;
      if (NS_SUCCEEDED(
              NS_NewLocalFileInputStream(getter_AddRefs(stream), file))) {
        const nsresult rv = NS_ConsumeStream(stream, UINT32_MAX, bytes);
        stream->Close();
        if (NS_SUCCEEDED(rv) && !bytes.IsEmpty()) {
          // FontData owns a malloc'd buffer and frees it.
          auto* buffer = static_cast<uint8_t*>(malloc(bytes.Length()));
          if (!buffer) {
            return nullptr;
          }
          memcpy(buffer, bytes.get(), bytes.Length());
          const uint8_t* owned = buffer;
          return new FontData(std::move(owned), bytes.Length());
        }
      }
      nsCOMPtr<nsIFile> parent;
      dir->GetParent(getter_AddRefs(parent));
      dir = parent;
    }
  }
  return nullptr;
}

// A NEW entry on aData (main thread), so the font made from it next has its
// metrics computed under the prefs set now.
inline already_AddRefed<gfxFontEntry> StealthMakeConsolasEntry(FontData* aData) {
  gfxPlatformFontList* pfl = gfxPlatformFontList::PlatformFontList();
  if (!pfl) {
    return nullptr;
  }
  return pfl->MakePlatformFont(
      "StealthFontMetricsConsolas"_ns,
      mozilla::WeightRange(mozilla::FontWeight::NORMAL),
      mozilla::WidthRange(mozilla::FontWidth::NORMAL),
      mozilla::SlantStyleRange(mozilla::FontSlantStyle::NORMAL), aData);
}

#endif  // GFX_TESTSTEALTHBUNDLEDCONSOLAS_H
