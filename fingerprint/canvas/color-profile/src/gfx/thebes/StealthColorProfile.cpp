/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The output colour profile the stealth engine declares (see StealthColorProfile.h). It
// replaces what the host answers (Windows GetICMProfileW, Linux's _ICC_PROFILE and EDID
// atoms) at the getter both platforms call before they read it,
// gfxPlatform::GetPrefCMSOutputProfileData.

#include "StealthColorProfile.h"

#include "StealthDeclarationGate.h"

namespace mozilla {
namespace gfx {

namespace {

constexpr uint32_t kHeaderSize = 128;
constexpr uint32_t kTagCount = 7;
constexpr uint32_t kTagTableSize = 4 + 12 * kTagCount;
constexpr uint32_t kXYZTagSize = 20;
constexpr uint32_t kCurveTagSize = 12 + 2 * kStealthColorProfileCurvePoints;
constexpr uint32_t kFirstTagOffset = kHeaderSize + kTagTableSize;
constexpr uint32_t kCurveOffset = kFirstTagOffset + 4 * kXYZTagSize;
static_assert(kCurveOffset + kCurveTagSize == kStealthColorProfileSize,
              "the profile's layout");

constexpr uint32_t Sig(char a, char b, char c, char d) {
  return (uint32_t(uint8_t(a)) << 24) | (uint32_t(uint8_t(b)) << 16) |
         (uint32_t(uint8_t(c)) << 8) | uint32_t(uint8_t(d));
}

// kSourceHeader, kWtpt, kRXYZ, kGXYZ, kBXYZ and kCurve: the header, white point and
// colorants of the Windows system profile and the sRGB curve, generated.
#include "StealthColorProfileData.inc"

static_assert(sizeof(kSourceHeader) == kHeaderSize, "the ICC header");
static_assert(sizeof(kCurve) == 2 * kStealthColorProfileCurvePoints, "the curve");

void Put32(nsTArray<uint8_t>& aOut, uint32_t aValue) {
  aOut.AppendElement(uint8_t(aValue >> 24));
  aOut.AppendElement(uint8_t(aValue >> 16));
  aOut.AppendElement(uint8_t(aValue >> 8));
  aOut.AppendElement(uint8_t(aValue));
}

void Put16(nsTArray<uint8_t>& aOut, uint16_t aValue) {
  aOut.AppendElement(uint8_t(aValue >> 8));
  aOut.AppendElement(uint8_t(aValue));
}

// A tag table entry: signature, offset, size.
void PutTag(nsTArray<uint8_t>& aOut, uint32_t aSig, uint32_t aOffset,
            uint32_t aSize) {
  Put32(aOut, aSig);
  Put32(aOut, aOffset);
  Put32(aOut, aSize);
}

// An `XYZ ` tag: the type, 4 reserved bytes, three s15Fixed16 numbers (raw).
void PutXYZ(nsTArray<uint8_t>& aOut, const uint32_t (&aXYZ)[3]) {
  Put32(aOut, Sig('X', 'Y', 'Z', ' '));
  Put32(aOut, 0);
  for (uint32_t v : aXYZ) {
    Put32(aOut, v);
  }
}

}  // namespace

nsTArray<uint8_t> StealthSystemColorProfileData() {
  nsTArray<uint8_t> out;
  out.SetCapacity(kStealthColorProfileSize);

  // The header of the system's profile, with the size of this one (it carries fewer
  // tags: the ones qcms reads for a matrix and curves profile).
  Put32(out, kStealthColorProfileSize);
  out.AppendElements(kSourceHeader + 4, kHeaderSize - 4);

  // The tag table.
  Put32(out, kTagCount);
  PutTag(out, Sig('w', 't', 'p', 't'), kFirstTagOffset, kXYZTagSize);
  PutTag(out, Sig('r', 'X', 'Y', 'Z'), kFirstTagOffset + kXYZTagSize, kXYZTagSize);
  PutTag(out, Sig('g', 'X', 'Y', 'Z'), kFirstTagOffset + 2 * kXYZTagSize,
         kXYZTagSize);
  PutTag(out, Sig('b', 'X', 'Y', 'Z'), kFirstTagOffset + 3 * kXYZTagSize,
         kXYZTagSize);
  PutTag(out, Sig('r', 'T', 'R', 'C'), kCurveOffset, kCurveTagSize);
  PutTag(out, Sig('g', 'T', 'R', 'C'), kCurveOffset, kCurveTagSize);
  PutTag(out, Sig('b', 'T', 'R', 'C'), kCurveOffset, kCurveTagSize);

  // The tag data: the white point and the colorants of the Windows profile, then the curve.
  PutXYZ(out, kWtpt);
  PutXYZ(out, kRXYZ);
  PutXYZ(out, kGXYZ);
  PutXYZ(out, kBXYZ);
  Put32(out, Sig('c', 'u', 'r', 'v'));
  Put32(out, 0);
  Put32(out, kStealthColorProfileCurvePoints);
  for (uint16_t v : kCurve) {
    Put16(out, v);
  }
  return out;
}

Maybe<nsTArray<uint8_t>> StealthDeclaredColorProfileData() {
  if (!StealthEngineActive()) {
    return Nothing();
  }
  return Some(StealthSystemColorProfileData());
}

}  // namespace gfx
}  // namespace mozilla
