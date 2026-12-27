/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef DOM_MEDIA_STEALTHPRESENTATIONTIMES_H_
#define DOM_MEDIA_STEALTHPRESENTATIONTIMES_H_

#include <cstddef>
#include <cstdint>
#include <deque>

#include "mozilla/Maybe.h"
#include "mozilla/RefPtr.h"
#include "nsTArray.h"

namespace mozilla {

class MediaByteBuffer;
class MediaRawData;
struct CreateDecoderParams;

// The presentation times of the H.264 pictures of a decoder that was asked to
// keep the times of the packets (WebCodecs), by the rule Firefox applies on
// Windows: every time that enters is put in a sorted list, and each picture, as
// it leaves, takes the smallest one (dom/media/platforms/wmf/
// WMFVideoMFTManager.cpp:507-509 and :1005-1012). Which times are in the list
// when a picture leaves depends on how late the decoder gives it: the Windows
// decoder holds aDepth pictures back, and at an IDR the held pictures leave
// before the new sequence fills again. With the times of a real file this is
// the identity; it shows when a page chooses the times of its chunks.
class StealthPresentationTimes final {
 public:
  // True if the access unit holds an IDR slice. aNalLengthSize is the size of
  // the length before each NAL unit, or 0 for a stream with start codes.
  static bool HasIdrSlice(const uint8_t* aData, size_t aSize,
                          uint32_t aNalLengthSize);

  // How many pictures the Windows decoder holds back for a stream with this
  // SPS: what the stream says, or what Mozilla infers from its profile, level
  // and size when it says nothing (H264.cpp, max_num_reorder_frames), and none
  // when the picture order is the decoding order (pic_order_cnt_type 2). 0 if
  // there is no SPS to read.
  //
  // FFmpeg takes this as has_b_frames, so it must be set before the codec is
  // opened: with frame threads the copies of the context are made then. FFmpeg
  // only raises it, never lowers it.
  static uint32_t WindowsReorderDepth(const MediaByteBuffer* aExtraData);

  // A packet enters the decoder.
  void Add(int64_t aTime, bool aIdr);

  // A picture leaves the decoder, which holds back aDepth pictures. aPacketTime
  // and aKeyFrame say which packet the decoder made it from. Nothing if no time
  // is left.
  //
  // A packet can give no picture. Every picture of the sequences before an IDR
  // leaves before the picture of the IDR, so when this one leaves, the packets
  // before it that gave none are known: their turns are spent then, and the
  // times are right again from the IDR on.
  Maybe<int64_t> Next(uint32_t aDepth, int64_t aPacketTime, bool aKeyFrame);

  void Clear();

  // What FFmpeg's decoder calls, one line each. Until StealthKeep has found a
  // persona and a decoder asked to keep the times of its H.264 packets, each of
  // the others leaves what it is given as it is: Mozilla's code.
  //
  // Nothing below libavcodec 58: there FFmpeg's decoder calls StealthPacket
  // but never StealthPicture or StealthClear, and the list would only grow.
  void StealthKeep(const CreateDecoderParams& aParams, int aLibavcodecVersion);
  // Before the codec is opened.
  void StealthDepth(int* aHasBFrames) const;
  void StealthPacket(int64_t aTime, const uint8_t* aData, size_t aSize,
                     const MediaRawData* aSample);
  void StealthPicture(int64_t* aTime, int aHasBFrames, bool aKeyFrame);
  void StealthClear() { Clear(); }

 private:
  struct Input {
    int64_t mTime;
    bool mIdr;
  };

  struct Idr {
    uint64_t mPacket;  // how many packets entered before it
    int64_t mTime;
  };

  Maybe<int64_t> Take(uint32_t aDepth);
  int64_t TakeSmallest();

  std::deque<Input> mPending;
  std::deque<int64_t> mReady;
  nsTArray<int64_t> mHeld;
  std::deque<Idr> mIdrs;  // the IDRs whose picture has not left yet
  uint64_t mPackets = 0;
  uint64_t mPictures = 0;
  RefPtr<MediaByteBuffer> mExtraData;
  bool mKeep = false;
};

}  // namespace mozilla

#endif  // DOM_MEDIA_STEALTHPRESENTATIONTIMES_H_
