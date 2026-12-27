/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The silent output of a host without an audio device: it takes over only when
// an output is declared, and its stream asks for frames and reports them as
// played the way a WASAPI shared stream does.

#include <algorithm>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

#include "StealthSilentCubeb.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "nsITimer.h"
#include "nsThreadUtils.h"

using namespace mozilla;

namespace stealth_silent_cubeb {

constexpr uint32_t kRate = 48000;

using Clock = std::chrono::steady_clock;

// A stop that waited for the delay would take far longer.
constexpr std::chrono::seconds kHang(30);

struct Heard {
  std::mutex mutex;
  std::vector<long> asked;
  std::vector<cubeb_state> states;
  // The call (from 1) that returns half of what it was asked; 0 is never.
  size_t shortAt = 0;
  // The call (from 1) that returns an error; 0 is never.
  size_t failAt = 0;
  uint64_t given = 0;
};

// The test waits for the stream's thread with the event loop: what the thread
// reports wakes it with an empty runnable.
void Wake() {
  NS_DispatchToMainThread(
      NS_NewRunnableFunction("StealthSilentCubebHeard", [] {}));
}

long Data(cubeb_stream*, void* aUser, const void*, void*, long aFrames) {
  Heard* heard = static_cast<Heard*>(aUser);
  std::lock_guard<std::mutex> lock(heard->mutex);
  heard->asked.push_back(aFrames);
  const long got =
      heard->asked.size() == heard->shortAt ? aFrames / 2 : aFrames;
  if (heard->failAt && heard->asked.size() == heard->failAt) {
    Wake();
    return -1;
  }
  heard->given += got;
  Wake();
  return got;
}

void State(cubeb_stream*, void* aUser, cubeb_state aState) {
  Heard* heard = static_cast<Heard*>(aUser);
  std::lock_guard<std::mutex> lock(heard->mutex);
  heard->states.push_back(aState);
  Wake();
}

// Spins the event loop until aCondition, read under the lock, holds.
template <typename Condition>
bool Until(Heard& aHeard, Condition aCondition) {
  return SpinEventLoopUntil("StealthSilentCubeb"_ns, [&] {
    std::lock_guard<std::mutex> lock(aHeard.mutex);
    return aCondition();
  });
}

// Waits for the state the stream reports.
bool Reported(Heard& aHeard, cubeb_state aState) {
  return Until(aHeard, [&] {
    return !aHeard.states.empty() && aHeard.states.back() == aState;
  });
}

uint64_t Frames(Clock::duration aTime) {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(aTime)
                      .count()) *
         kRate / 1000000;
}

cubeb_stream* Open(cubeb* aContext, Heard* aHeard) {
  cubeb_stream_params params{};
  params.format = CUBEB_SAMPLE_FLOAT32NE;
  params.rate = kRate;
  params.channels = 2;
  params.layout = CUBEB_LAYOUT_STEREO;
  cubeb_stream* stream = nullptr;
  EXPECT_EQ(cubeb_stream_init(aContext, &stream, "test", nullptr, nullptr,
                              nullptr, &params, 480, Data, State, aHeard),
            CUBEB_OK);
  return stream;
}

// Lets aMs go by with the event loop running.
void Pass(int aMs) {
  bool passed = false;
  nsCOMPtr<nsITimer> timer;
  NS_NewTimerWithCallback(
      getter_AddRefs(timer), [&](nsITimer*) { passed = true; }, aMs,
      nsITimer::TYPE_ONE_SHOT, "StealthSilentCubebPass"_ns);
  SpinEventLoopUntil("StealthSilentCubeb"_ns, [&] { return passed; });
}

}  // namespace stealth_silent_cubeb

TEST(StealthSilentCubeb, TheStreamAsksAndPlaysAsWasapi)
{
  using namespace stealth_silent_cubeb;
  cubeb* context = StealthSilentCubebContext();
  Heard heard;
  cubeb_stream* stream = Open(context, &heard);
  ASSERT_TRUE(stream);
  const Clock::time_point beforeStart = Clock::now();
  ASSERT_EQ(cubeb_stream_start(stream), CUBEB_OK);
  const Clock::time_point afterStart = Clock::now();
  uint64_t givenBefore = 0;
  ASSERT_TRUE(Until(heard, [&] {
    givenBefore = heard.given;
    return heard.asked.size() >= 10;
  }));
  const Clock::time_point beforeRead = Clock::now();
  uint64_t position = 0;
  EXPECT_EQ(cubeb_stream_get_position(stream, &position), CUBEB_OK);
  const Clock::time_point afterRead = Clock::now();
  EXPECT_EQ(cubeb_stream_stop(stream), CUBEB_OK);
  // The position is the time since the start at the stream's rate, never past
  // the frames taken. The start and the reading each lie between two readings
  // of the clock, which bounds it on a machine of any speed.
  EXPECT_GE(position,
            std::min(givenBefore, Frames(beforeRead - afterStart)) - 1);
  EXPECT_LE(position, Frames(afterRead - beforeStart) + 1);
  EXPECT_LE(position, heard.given);
  ASSERT_GE(heard.asked.size(), 10u);
  EXPECT_EQ(heard.asked[0], 1056);
  for (size_t i = 1; i < heard.asked.size(); ++i) {
    EXPECT_EQ(heard.asked[i], 480);
  }
  // Nothing moves while the stream is stopped.
  uint64_t stopped = 0;
  uint64_t later = 0;
  cubeb_stream_get_position(stream, &stopped);
  Pass(30);
  cubeb_stream_get_position(stream, &later);
  EXPECT_EQ(stopped, later);
  EXPECT_EQ(heard.states, (std::vector<cubeb_state>{CUBEB_STATE_STARTED,
                                                    CUBEB_STATE_STOPPED}));
  cubeb_stream_destroy(stream);
  cubeb_destroy(context);
}

TEST(StealthSilentCubeb, AShortAnswerDrainsAfterItWasPlayed)
{
  using namespace stealth_silent_cubeb;
  cubeb* context = StealthSilentCubebContext();
  Heard heard;
  heard.shortAt = 3;
  cubeb_stream* stream = Open(context, &heard);
  ASSERT_TRUE(stream);
  ASSERT_EQ(cubeb_stream_start(stream), CUBEB_OK);
  ASSERT_TRUE(Reported(heard, CUBEB_STATE_DRAINED));
  uint64_t position = 0;
  cubeb_stream_get_position(stream, &position);
  {
    std::lock_guard<std::mutex> lock(heard.mutex);
    EXPECT_EQ(position, 1056u + 480u + 240u);
    EXPECT_EQ(heard.asked.size(), 3u);
    EXPECT_EQ(heard.states, (std::vector<cubeb_state>{CUBEB_STATE_STARTED,
                                                      CUBEB_STATE_DRAINED}));
  }
  cubeb_stream_destroy(stream);
  cubeb_destroy(context);
}

TEST(StealthSilentCubeb, AnErrorStopsThePosition)
{
  using namespace stealth_silent_cubeb;
  cubeb* context = StealthSilentCubebContext();
  Heard heard;
  heard.failAt = 3;
  cubeb_stream* stream = Open(context, &heard);
  ASSERT_TRUE(stream);
  ASSERT_EQ(cubeb_stream_start(stream), CUBEB_OK);
  ASSERT_TRUE(Reported(heard, CUBEB_STATE_ERROR));
  uint64_t stopped = 0;
  uint64_t later = 0;
  cubeb_stream_get_position(stream, &stopped);
  Pass(30);
  cubeb_stream_get_position(stream, &later);
  EXPECT_EQ(stopped, later);
  cubeb_stream_destroy(stream);
  cubeb_destroy(context);
}

TEST(StealthSilentCubeb, OnlyTheFirstStreamStartsLate)
{
  using namespace stealth_silent_cubeb;
  constexpr const char* kLow = "zoom.stealth.audio.start_delay_min_ms";
  constexpr const char* kHigh = "zoom.stealth.audio.start_delay_max_ms";
  cubeb* context = StealthSilentCubebContext();
  Preferences::SetInt(kLow, 200);
  Preferences::SetInt(kHigh, 200);
  StealthSilentCubebResetStartDelayForTests();
  Heard heard;
  cubeb_stream* stream = Open(context, &heard);
  ASSERT_TRUE(stream);
  const Clock::time_point before = Clock::now();
  ASSERT_EQ(cubeb_stream_start(stream), CUBEB_OK);
  ASSERT_TRUE(Until(heard, [&] { return !heard.asked.empty(); }));
  EXPECT_GE(Clock::now() - before, std::chrono::milliseconds(200));
  cubeb_stream_destroy(stream);
  // A delay longer than any run of the test: a second stream that waited it
  // would never ask.
  Preferences::SetInt(kLow, 600000);
  Preferences::SetInt(kHigh, 600000);
  Heard second;
  stream = Open(context, &second);
  ASSERT_TRUE(stream);
  ASSERT_EQ(cubeb_stream_start(stream), CUBEB_OK);
  EXPECT_TRUE(Until(second, [&] { return !second.asked.empty(); }));
  cubeb_stream_destroy(stream);
  cubeb_destroy(context);
  Preferences::ClearUser(kLow);
  Preferences::ClearUser(kHigh);
}

TEST(StealthSilentCubeb, AStopDuringTheFirstStartDoesNotWaitForIt)
{
  using namespace stealth_silent_cubeb;
  constexpr const char* kLow = "zoom.stealth.audio.start_delay_min_ms";
  constexpr const char* kHigh = "zoom.stealth.audio.start_delay_max_ms";
  cubeb* context = StealthSilentCubebContext();
  // Longer than any run of the test: only the stop can end the wait.
  Preferences::SetInt(kLow, 600000);
  Preferences::SetInt(kHigh, 600000);
  StealthSilentCubebResetStartDelayForTests();
  Heard heard;
  cubeb_stream* stream = Open(context, &heard);
  ASSERT_TRUE(stream);
  const Clock::time_point before = Clock::now();
  ASSERT_EQ(cubeb_stream_start(stream), CUBEB_OK);
  uint64_t position = 1;
  EXPECT_EQ(cubeb_stream_get_position(stream, &position), CUBEB_OK);
  EXPECT_EQ(position, 0u);
  EXPECT_EQ(cubeb_stream_stop(stream), CUBEB_OK);
  EXPECT_LT(Clock::now() - before, kHang);
  EXPECT_TRUE(heard.asked.empty());
  EXPECT_EQ(heard.states, (std::vector<cubeb_state>{CUBEB_STATE_STARTED,
                                                    CUBEB_STATE_STOPPED}));
  cubeb_stream_destroy(stream);
  cubeb_destroy(context);
  Preferences::ClearUser(kLow);
  Preferences::ClearUser(kHigh);
}

TEST(StealthSilentCubeb, ItTakesOverOnlyForADeclaredOutput)
{
  constexpr const char* kLatency = "zoom.stealth.audio.output_latency_ms";
  constexpr const char* kChannels = "zoom.stealth.audio.max_channel_count";
  StaticRefPtr<CubebUtils::CubebHandle> handle;
  EXPECT_FALSE(StealthSilentCubebTakesOver(handle));
  EXPECT_FALSE(handle);
  Preferences::SetInt(kLatency, 32);
  Preferences::SetInt(kChannels, 2);
  EXPECT_TRUE(StealthSilentCubebTakesOver(handle));
  ASSERT_TRUE(handle);
  uint32_t channels = 0;
  EXPECT_EQ(cubeb_get_max_channel_count(handle->Context(), &channels),
            CUBEB_OK);
  EXPECT_EQ(channels, 2u);
  // A handle that has a device is left as it is.
  EXPECT_FALSE(StealthSilentCubebTakesOver(handle));
  handle = nullptr;
  Preferences::ClearUser(kLatency);
  Preferences::ClearUser(kChannels);
}
