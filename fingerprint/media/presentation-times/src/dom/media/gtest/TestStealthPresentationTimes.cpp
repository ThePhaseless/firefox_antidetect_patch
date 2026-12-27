/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include <vector>

#include "MediaData.h"
#include "MediaInfo.h"
#include "PlatformDecoderModule.h"
#include "StealthPresentationTimes.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"

using mozilla::Maybe;
using mozilla::StealthPresentationTimes;

// The measurement: 96 chunks of an H.264 stream with two reordered frames,
// IDR at 0 and 48, decoded by WebCodecs on Firefox 159 on Windows with times
// the page chose (oss-invisible/WebCodecs, timestamp-order).

static constexpr int kChunks = 96;
static constexpr uint32_t kDepth = 2;

// The times of the pictures, one per picture, with a decoder that gives its
// first picture only after aDelay packets have entered it. aDelay is at least
// kDepth: a decoder that holds kDepth pictures back gives its first one only
// once that many more packets are in, and the time it must get is not in before.
static std::vector<int64_t> Decode(const std::vector<int64_t>& aTimes,
                                   int aDelay) {
  StealthPresentationTimes times;
  std::vector<int64_t> out;
  auto leave = [&]() {
    // The times do not depend on which packet the picture came from.
    Maybe<int64_t> time = times.Next(kDepth, -1, false);
    ASSERT_TRUE(time.isSome());
    out.push_back(*time);
  };
  const int count = static_cast<int>(aTimes.size());
  for (int i = 0; i < count; ++i) {
    times.Add(aTimes[i], i == 0 || i == 48);
    if (i >= aDelay) {
      leave();
    }
  }
  while (out.size() < aTimes.size()) {
    leave();
  }
  EXPECT_TRUE(times.Next(kDepth, -1, false).isNothing());
  return out;
}

TEST(StealthPresentationTimes, FallingTimesComeOutAsOnWindows)
{
  std::vector<int64_t> in;
  std::vector<int64_t> expected;
  for (int k = 0; k < kChunks; ++k) {
    in.push_back((1000 - k) * 1000);
  }
  for (int k = 0; k < 46; ++k) {
    expected.push_back((998 - k) * 1000);
  }
  expected.push_back(952000);
  expected.push_back(999000);
  for (int k = 48; k < 94; ++k) {
    expected.push_back(950000 - (k - 48) * 1000);
  }
  expected.push_back(951000);
  expected.push_back(1000000);
  for (int delay : {2, 5, 19}) {
    EXPECT_EQ(expected, Decode(in, delay)) << "delay " << delay;
  }
}

TEST(StealthPresentationTimes, ShuffledTimesComeOutAsOnWindows)
{
  std::vector<int64_t> in;
  for (int k = 0; k < kChunks; ++k) {
    in.push_back((k * 37 % 97) * 1000 + 7);
  }
  const std::vector<int64_t> expected = {
    7, 14007, 37007, 51007, 28007, 65007, 5007, 42007, 74007, 19007, 56007,
    79007, 33007, 70007, 10007, 47007, 84007, 24007, 61007, 1007, 38007,
    75007, 15007, 52007, 88007, 29007, 66007, 6007, 43007, 80007, 20007,
    57007, 89007, 34007, 71007, 11007, 48007, 85007, 25007, 62007, 2007,
    39007, 76007, 16007, 53007, 90007, 30007, 93007, 7007, 44007, 67007,
    21007, 58007, 81007, 35007, 72007, 12007, 49007, 86007, 26007, 63007,
    3007, 40007, 77007, 17007, 54007, 91007, 31007, 68007, 8007, 45007,
    82007, 22007, 59007, 94007, 36007, 73007, 13007, 50007, 87007, 27007,
    64007, 4007, 41007, 78007, 18007, 55007, 92007, 32007, 69007, 9007,
    46007, 83007, 23007, 95007, 96007};
  EXPECT_EQ(expected, Decode(in, 2));
  EXPECT_EQ(expected, Decode(in, 5));
}

TEST(StealthPresentationTimes, TheTimesOfARealFileStayTheSame)
{
  // Decode order of a stream with two reordered frames, shown in order.
  const std::vector<int64_t> in = {0, 3, 1, 2, 6, 4, 5};
  const std::vector<int64_t> expected = {0, 1, 2, 3, 4, 5, 6};
  EXPECT_EQ(expected, Decode(in, 2));
}

// A stream that holds nothing back (max_num_reorder_frames 0), with a decoder
// one packet late, as with frame threads: every picture still gets the time of
// its packet, the IDR included.
TEST(StealthPresentationTimes, ALateDecoderOfAStreamThatHoldsNothingBack)
{
  const std::vector<int64_t> in = {1000, 999, 998, 997};
  StealthPresentationTimes times;
  std::vector<int64_t> out;
  auto leave = [&]() {
    Maybe<int64_t> time = times.Next(0, -1, false);
    ASSERT_TRUE(time.isSome());
    out.push_back(*time);
  };
  for (size_t i = 0; i < in.size(); ++i) {
    times.Add(in[i], i == 0);
    if (i >= 1) {
      leave();
    }
  }
  leave();
  EXPECT_EQ(in, out);
}

TEST(StealthPresentationTimes, AFlushForgetsTheHeldTimes)
{
  StealthPresentationTimes times;
  times.Add(10, true);
  times.Add(20, false);
  times.Clear();
  EXPECT_TRUE(times.Next(kDepth, -1, false).isNothing());
}

// A packet that gives no picture, then an IDR: from there on the times are the
// ones of the pictures again.
TEST(StealthPresentationTimes, APacketWithoutAPictureShiftsNothingPastAnIdr)
{
  // Packets 0..9, IDR at 0 and 5, shown in decode order; packet 2 is dropped.
  const std::vector<int> pictures = {0, 1, 3, 4, 5, 6, 7, 8, 9};
  for (size_t delay : {0, 2, 4}) {
    StealthPresentationTimes times;
    std::vector<int64_t> out;
    size_t left = 0;
    auto leave = [&]() {
      const int packet = pictures[left++];
      Maybe<int64_t> time =
          times.Next(kDepth, packet * 100, packet == 0 || packet == 5);
      ASSERT_TRUE(time.isSome());
      out.push_back(*time);
    };
    size_t entered = 0;
    for (int i = 0; i < 10; ++i) {
      times.Add(i * 100, i == 0 || i == 5);
      entered += i != 2;
      while (entered > left + delay) {
        leave();
      }
    }
    while (left < pictures.size()) {
      leave();
    }
    const std::vector<int64_t> expected = {0,   100, 200, 300, 500,
                                           600, 700, 800, 900};
    EXPECT_EQ(expected, out) << "delay " << delay;
  }
}

TEST(StealthPresentationTimes, FindsAnIdrInBothStreamForms)
{
  const uint8_t startCodes[] = {0, 0, 0, 1, 0x09, 0x10, 0, 0, 1, 0x65, 0x88};
  EXPECT_TRUE(StealthPresentationTimes::HasIdrSlice(startCodes,
                                                    sizeof(startCodes), 0));
  EXPECT_FALSE(StealthPresentationTimes::HasIdrSlice(startCodes, 6, 0));
  const uint8_t lengths[] = {0, 0, 0, 2, 0x06, 0x05, 0, 0, 0, 2, 0x65, 0x88};
  EXPECT_TRUE(
      StealthPresentationTimes::HasIdrSlice(lengths, sizeof(lengths), 4));
  EXPECT_FALSE(StealthPresentationTimes::HasIdrSlice(lengths, 6, 4));
  const uint8_t broken[] = {0xff, 0xff, 0xff, 0xff, 0x65};
  EXPECT_FALSE(
      StealthPresentationTimes::HasIdrSlice(broken, sizeof(broken), 4));
}

// The SPS of streams decoded by Firefox 159 on Windows, and how many pictures
// it held back for each (oss-invisible/WebCodecs, dpb-depth).
TEST(StealthPresentationTimes, HoldsBackAsManyPicturesAsWindows)
{
  const struct {
    std::vector<uint8_t> mSps;
    uint32_t mDepth;
  } cases[] = {
      // p66, 320x240 level 1.3, no restriction
      {{0x67, 0x42, 0xc0, 0x0d, 0xf2, 0x02, 0x83, 0xf4, 0x20, 0x00, 0x00, 0x03, 0x00, 0x20, 0x00, 0x00, 0x06, 0x00, 0x80},
       7},
      // p100 with constraint_set3, intra only
      {{0x67, 0x64, 0x10, 0x0d, 0xac, 0xe4, 0x05, 0x07, 0xe8, 0x40, 0x00, 0x00, 0x03, 0x00, 0x40, 0x00, 0x00, 0x0c, 0x01},
       0},
      // 64x64 level 3.0, no restriction
      {{0x67, 0x4d, 0x40, 0x1e, 0xf2, 0x08, 0x4d, 0x08, 0x00, 0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x03, 0x01, 0x80, 0x20},
       16},
      // pic_order_cnt_type 2, no restriction
      {{0x67, 0x42, 0xc0, 0x0d, 0xd9, 0x01, 0x41, 0xfa, 0x10, 0x00, 0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x03, 0xc0, 0x40},
       0},
      // one B frame, restriction
      {{0x67, 0x4d, 0x40, 0x0d, 0xf2, 0x02, 0x83, 0xf4, 0x20, 0x00, 0x00, 0x03, 0x00, 0x20, 0x00, 0x00, 0x06, 0x01, 0xe2, 0x85, 0x22, 0x40},
       1},
      // restriction 40/40: above the 16 pictures that FFmpeg holds
      {{0x67, 0x42, 0x00, 0x1e, 0xf4, 0x21, 0x34, 0x03, 0xc2, 0x21, 0x10, 0x52, 0x0a, 0x60},
       16},
  };
  for (const auto& entry : cases) {
    // An AVCC record with that one SPS.
    auto extraData = mozilla::MakeRefPtr<mozilla::MediaByteBuffer>();
    const uint8_t header[] = {1,    entry.mSps[1], entry.mSps[2],
                              entry.mSps[3], 0xff, 0xe1,
                              0,    static_cast<uint8_t>(entry.mSps.size())};
    extraData->AppendElements(header, sizeof(header));
    extraData->AppendElements(entry.mSps.data(), entry.mSps.size());
    extraData->AppendElement(0);
    EXPECT_EQ(entry.mDepth,
              StealthPresentationTimes::WindowsReorderDepth(extraData))
        << "level " << int(entry.mSps[3]);
  }
  EXPECT_EQ(0u, StealthPresentationTimes::WindowsReorderDepth(nullptr));

  // Two SPS, the first one with restriction 1000/1000: only the first is
  // read, and FFmpeg may decode with the second.
  const uint8_t twoSps[] = {
      1,    0x42, 0x00, 0x1e, 0xff, 0xe2,
      0,    16,
      0x67, 0x42, 0x00, 0x1e, 0xf4, 0x21, 0x34, 0x03, 0xc2, 0x21, 0x10, 0x07,
      0xd2, 0x00, 0xfa, 0x60,
      0,    14,
      0x67, 0x42, 0x00, 0x1e, 0xf4, 0x21, 0x34, 0x03, 0xc2, 0x21, 0x10, 0x52,
      0x0a, 0x60,
      0};
  auto two = mozilla::MakeRefPtr<mozilla::MediaByteBuffer>();
  two->AppendElements(twoSps, sizeof(twoSps));
  EXPECT_EQ(16u, StealthPresentationTimes::WindowsReorderDepth(two));
}

// The deepest list: 16 pictures held back and 40 frames with falling times.
// Every picture gets the smallest time that entered and has not left.
TEST(StealthPresentationTimes, HoldsSixteenPictures)
{
  StealthPresentationTimes times;
  std::vector<int64_t> out;
  auto leave = [&]() {
    Maybe<int64_t> time = times.Next(16, -1, false);
    ASSERT_TRUE(time.isSome());
    out.push_back(*time);
  };
  for (int i = 0; i < 40; ++i) {
    times.Add(1000 - i, i == 0);
    if (i >= 16) {
      leave();
    }
  }
  while (out.size() < 40) {
    leave();
  }
  // Sixteen are held besides the one that leaves: the smallest of them is
  // always the one that just entered, and the older times come out at the end.
  std::vector<int64_t> expected;
  for (int i = 16; i < 40; ++i) {
    expected.push_back(1000 - i);
  }
  for (int i = 15; i >= 0; --i) {
    expected.push_back(1000 - i);
  }
  EXPECT_EQ(expected, out);
}

// A decoder that was not asked to keep the times, or a browser with no persona,
// runs Mozilla's code: the depth and the time stay as FFmpeg has them.
TEST(StealthPresentationTimes, ADecoderThatDoesNotKeepTheTimesIsUntouched)
{
  StealthPresentationTimes times;
  int hasBFrames = 2;
  times.StealthDepth(&hasBFrames);
  EXPECT_EQ(hasBFrames, 2);
  int64_t time = 42;
  times.StealthPicture(&time, hasBFrames, true);
  EXPECT_EQ(time, 42);
}

// The known limit: below libavcodec 58 the times stay FFmpeg's, because its
// decoder never says that a picture left (FEATURE.md). 58 is the first version
// that takes the rule.
TEST(StealthPresentationTimes, TheRuleIsTakenFromLibavcodec58)
{
  mozilla::Preferences::SetInt("zoom.stealth.fpp.hw_seed", 1);
  mozilla::VideoInfo info;
  info.mMimeType = "video/avc"_ns;
  const mozilla::CreateDecoderParams params(
      info, mozilla::CreateDecoderParams::OptionSet(
                mozilla::CreateDecoderParams::Option::KeepOriginalPts));
  for (int version : {57, 58}) {
    StealthPresentationTimes times;
    times.StealthKeep(params, version);
    int hasBFrames = 2;
    times.StealthDepth(&hasBFrames);
    // There is no SPS here: a decoder that takes the rule holds nothing back.
    EXPECT_EQ(hasBFrames, version < 58 ? 2 : 0) << "libavcodec " << version;
  }
  mozilla::Preferences::ClearUser("zoom.stealth.fpp.hw_seed");
}
