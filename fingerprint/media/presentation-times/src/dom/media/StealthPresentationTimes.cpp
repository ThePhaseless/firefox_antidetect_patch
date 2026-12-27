/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "StealthPresentationTimes.h"

#include <algorithm>

#include "H264.h"
#include "MP4Decoder.h"
#include "MediaData.h"
#include "PlatformDecoderModule.h"
#include "StealthDeclarationGate.h"

namespace mozilla {

static constexpr uint8_t kNalTypeIdr = 5;

/* static */
bool StealthPresentationTimes::HasIdrSlice(const uint8_t* aData, size_t aSize,
                                           uint32_t aNalLengthSize) {
  if (!aNalLengthSize) {
    for (size_t i = 0; i + 3 < aSize; ++i) {
      if (!aData[i] && !aData[i + 1] && aData[i + 2] == 1 &&
          (aData[i + 3] & 0x1f) == kNalTypeIdr) {
        return true;
      }
    }
    return false;
  }
  size_t at = 0;
  while (aSize - at > aNalLengthSize) {
    size_t length = 0;
    for (uint32_t i = 0; i < aNalLengthSize; ++i) {
      length = (length << 8) | aData[at++];
    }
    if (length > aSize - at) {
      return false;
    }
    if (length && (aData[at] & 0x1f) == kNalTypeIdr) {
      return true;
    }
    at += length;
  }
  return false;
}

/* static */
uint32_t StealthPresentationTimes::WindowsReorderDepth(
    const MediaByteBuffer* aExtraData) {
  SPSData sps;
  if (!aExtraData || !H264::DecodeSPSFromExtraData(aExtraData, sps) ||
      sps.pic_order_cnt_type == 2) {
    return 0;
  }
  // The SPS field has no ceiling when it carries the restriction, and a page
  // writes the bytes. FFmpeg aborts the process over 16 held pictures.
  return std::min(sps.max_num_reorder_frames, 16u);
}

void StealthPresentationTimes::StealthKeep(const CreateDecoderParams& aParams,
                                           int aLibavcodecVersion) {
  if (gfx::StealthEngineActive() && aLibavcodecVersion >= 58 &&
      aParams.mOptions.contains(
          CreateDecoderParams::Option::KeepOriginalPts) &&
      MP4Decoder::IsH264(aParams.mConfig.mMimeType)) {
    mKeep = true;
    mExtraData = aParams.VideoConfig().mExtraData;
  }
}

void StealthPresentationTimes::StealthDepth(int* aHasBFrames) const {
  if (mKeep) {
    *aHasBFrames = static_cast<int>(WindowsReorderDepth(mExtraData));
  }
}

void StealthPresentationTimes::StealthPacket(int64_t aTime,
                                             const uint8_t* aData, size_t aSize,
                                             const MediaRawData* aSample) {
  if (!mKeep || !aData) {
    return;
  }
  const auto avcc = AVCCConfig::Parse(aSample);
  Add(aTime, HasIdrSlice(aData, aSize,
                         avcc.isOk() ? avcc.inspect().NALUSize() : 0));
}

void StealthPresentationTimes::StealthPicture(int64_t* aTime, int aHasBFrames,
                                              bool aKeyFrame) {
  if (!mKeep) {
    return;
  }
  if (Maybe<int64_t> time = Next(aHasBFrames, *aTime, aKeyFrame)) {
    *aTime = *time;
  }
}

int64_t StealthPresentationTimes::TakeSmallest() {
  auto smallest = std::min_element(mHeld.begin(), mHeld.end());
  const int64_t time = *smallest;
  mHeld.RemoveElementAt(smallest);
  return time;
}

void StealthPresentationTimes::Add(int64_t aTime, bool aIdr) {
  if (aIdr) {
    mIdrs.push_back({mPackets, aTime});
  }
  mPackets++;
  mPending.push_back({aTime, aIdr});
}

Maybe<int64_t> StealthPresentationTimes::Next(uint32_t aDepth,
                                              int64_t aPacketTime,
                                              bool aKeyFrame) {
  // An IDR that gave no picture itself is behind us.
  while (!mIdrs.empty() && mIdrs.front().mPacket < mPictures) {
    mIdrs.pop_front();
  }
  if (aKeyFrame && !mIdrs.empty() && mIdrs.front().mTime == aPacketTime) {
    while (mPictures < mIdrs.front().mPacket) {
      Take(aDepth);
      mPictures++;
    }
    mIdrs.pop_front();
  }
  mPictures++;
  return Take(aDepth);
}

Maybe<int64_t> StealthPresentationTimes::Take(uint32_t aDepth) {
  while (mReady.empty() && !mPending.empty()) {
    const Input input = mPending.front();
    mPending.pop_front();
    mHeld.AppendElement(input.mTime);
    // An IDR keeps one, but a decoder that holds no picture back keeps none:
    // the IDR would stay behind and come out after the next picture.
    const size_t kept = std::min<size_t>(aDepth, input.mIdr ? 1 : aDepth);
    while (mHeld.Length() > kept) {
      mReady.push_back(TakeSmallest());
    }
  }
  if (!mReady.empty()) {
    const int64_t time = mReady.front();
    mReady.pop_front();
    return Some(time);
  }
  if (mHeld.IsEmpty()) {
    return Nothing();
  }
  return Some(TakeSmallest());
}

void StealthPresentationTimes::Clear() {
  mPending.clear();
  mReady.clear();
  mHeld.Clear();
  mIdrs.clear();
  mPackets = 0;
  mPictures = 0;
}

}  // namespace mozilla
