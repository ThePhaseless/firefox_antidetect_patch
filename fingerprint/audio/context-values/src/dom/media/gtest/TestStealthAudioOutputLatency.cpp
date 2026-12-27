/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// AudioCallbackDriver::AudioOutputLatency, where Firefox asks the output stream:
// every reader gets the declared latency once there is a stream to ask, or when
// the machine can open none, and 0 before the stream has started.

#include <chrono>
#include <cmath>
#include <thread>

#include "CubebUtils.h"
#include "GraphDriver.h"
#include "MediaTrackGraphImpl.h"
#include "MockCubeb.h"
#include "MockGraphInterface.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "mozilla/Attributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "nsThreadUtils.h"

using namespace mozilla;

namespace stealth_output_latency {

constexpr TrackRate kRate = 44100;
constexpr const char* kPref = "zoom.stealth.audio.output_latency_ms";

// The host's stream answers 10 ms, a number the declaration (37 ms) is not.
// The mock backend has no latency question of its own.
int HostLatency(cubeb_stream*, uint32_t* aFrames) {
  *aFrames = kRate / 100;
  return CUBEB_OK;
}

// A host that cannot open any stream, on every attempt.
int HostWithoutADevice(cubeb*, cubeb_stream**, const char*, cubeb_devid,
                       cubeb_stream_params*, cubeb_devid, cubeb_stream_params*,
                       unsigned int, cubeb_data_callback, cubeb_state_callback,
                       void*) {
  return CUBEB_ERROR_DEVICE_UNAVAILABLE;
}

MockCubeb* Host(bool aCanOpenAStream) {
  MockCubeb* cubeb = new MockCubeb();
  // MockCubeb's first member is its table of operations, as in a real backend.
  auto** table = reinterpret_cast<const cubeb_ops**>(cubeb->AsCubebContext());
  static cubeb_ops ops;
  ops = **table;
  ops.stream_get_latency = HostLatency;
  if (!aCanOpenAStream) {
    ops.stream_init = HostWithoutADevice;
  }
  *table = &ops;
  CubebUtils::ForceSetCubebContext(cubeb->AsCubebContext());
  return cubeb;
}

void ExpectTheDeclaredLatency(bool aNoStreamCanBeOpened)
    MOZ_CAN_RUN_SCRIPT_BOUNDARY {
  Preferences::SetInt(kPref, 37);
  Host(!aNoStreamCanBeOpened);
  auto graph = MakeRefPtr<::testing::NiceMock<MockGraphInterface>>(kRate);
  // Without a stream nothing else wakes the fallback driver: it waits for ever
  // for the next iteration, and never sees that the graph stopped.
  graph->SetEnsureNextIteration(true);
  auto driver = MakeRefPtr<AudioCallbackDriver>(
      graph, nullptr, kRate, 2, 0, nullptr, nullptr, AudioInputType::Unknown,
      Some<AudioInputProcessingParamsRequest>(
          {0, CUBEB_INPUT_PROCESSING_PARAM_NONE}));
  EXPECT_DOUBLE_EQ(driver->AudioOutputLatency().ToSeconds(), 0.0);

  graph->SetCurrentDriver(driver);
  driver->Start();
  // The stream starts on another thread, and a machine without a device reads 0
  // while an attempt to open one is in flight: nothing tells the main thread
  // when to read, so the reads wait on a thread of their own.
  double latency = 0.0;
  bool done = false;
  MOZ_ALWAYS_SUCCEEDS(
      NS_DispatchBackgroundTask(NS_NewRunnableFunction(__func__, [&] {
        MOZ_RELEASE_ASSERT(!NS_IsMainThread());
        for (int i = 0; i < 200 && std::abs(latency - 0.037) > 1e-4; ++i) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
          latency = driver->AudioOutputLatency().ToSeconds();
        }
        MOZ_ALWAYS_SUCCEEDS(NS_DispatchToMainThread(
            NS_NewRunnableFunction(__func__, [&] { done = true; })));
      })));
  SpinEventLoopUntil("StealthAudioOutput reads"_ns, [&] { return done; });
  EXPECT_NEAR(latency, 0.037, 1e-4);

  if (!driver->IsStarted()) {
    // No stream takes the graph over: the fallback driver iterates it until
    // the graph stops.
    graph->StopIterating();
  }
  // The fallback driver ends its own thread. If the driver is shut down while
  // it still runs, the thread never ends and the process waits for it for ever
  // at the exit. Nothing tells the main thread when it ended, so the reads wait
  // on a thread of their own.
  bool ended = false;
  MOZ_ALWAYS_SUCCEEDS(
      NS_DispatchBackgroundTask(NS_NewRunnableFunction(__func__, [&] {
        MOZ_RELEASE_ASSERT(!NS_IsMainThread());
        while (driver->OnFallback()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        MOZ_ALWAYS_SUCCEEDS(NS_DispatchToMainThread(
            NS_NewRunnableFunction(__func__, [&] { ended = true; })));
      })));
  SpinEventLoopUntil("StealthAudioOutput fallback ends"_ns, [&] { return ended; });
  MOZ_KnownLive(driver)->Shutdown();
  Preferences::ClearUser(kPref);
}

}  // namespace stealth_output_latency

TEST(StealthAudioOutput, AStartedStreamHasTheDeclaredLatency)
MOZ_CAN_RUN_SCRIPT_BOUNDARY { stealth_output_latency::ExpectTheDeclaredLatency(false); }

TEST(StealthAudioOutput, AMachineWithoutADeviceHasTheDeclaredLatency)
MOZ_CAN_RUN_SCRIPT_BOUNDARY { stealth_output_latency::ExpectTheDeclaredLatency(true); }
