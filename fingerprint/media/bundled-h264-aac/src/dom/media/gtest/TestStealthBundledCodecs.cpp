/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "ADTSDemuxer.h"
#include "FFVPXRuntimeLinker.h"
#include "FFmpegRuntimeLinker.h"
#include "ImageContainer.h"
#include "MediaData.h"
#include "MediaInfo.h"
#include "MockMediaResource.h"
#include "PDMFactory.h"
#include "PlatformDecoderModule.h"
#include "VideoUtils.h"
#include "gfxPlatform.h"
#include "gtest/gtest.h"
#include "mozilla/Base64.h"
#include "mozilla/Preferences.h"
#include "mozilla/ScopeExit.h"
#include "mozilla/TaskQueue.h"
#include "mozilla/gtest/WaitFor.h"
#include "nsString.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__)

namespace mozilla {

// The first chunk (an IDR with its parameter sets, Annex B) of the 320x240
// stream "base" of the wrapper's tests/data/webcodecs_h264_times.json, made by
// x264 from a test pattern.
static const char kH264Idr[] =
    "AAAAAWdCwA3ZAUH6EAAAAwAQAAADAwDxQqSAAAAAAWjLg8sgAAABBgX//1zcRem95tlIt5Ys"
    "2CDZI+7veDI2NCAtIGNvcmUgMTY1IC0gSC4yNjQvTVBFRy00IEFWQyBjb2RlYyAtIENvcHls"
    "ZWZ0IDIwMDMtMjAyNSAtIGh0dHA6Ly93d3cudmlkZW9sYW4ub3JnL3gyNjQuaHRtbCAtIG9w"
    "dGlvbnM6IGNhYmFjPTAgcmVmPTMgZGVibG9jaz0xOjA6MCBhbmFseXNlPTB4MToweDExMSBt"
    "ZT1oZXggc3VibWU9NyBwc3k9MSBwc3lfcmQ9MS4wMDowLjAwIG1peGVkX3JlZj0xIG1lX3Jh"
    "bmdlPTE2IGNocm9tYV9tZT0xIHRyZWxsaXM9MSA4eDhkY3Q9MCBjcW09MCBkZWFkem9uZT0y"
    "MSwxMSBmYXN0X3Bza2lwPTEgY2hyb21hX3FwX29mZnNldD0tMiB0aHJlYWRzPTEgbG9va2Fo"
    "ZWFkX3RocmVhZHM9MSBzbGljZWRfdGhyZWFkcz0wIG5yPTAgZGVjaW1hdGU9MSBpbnRlcmxh"
    "Y2VkPTAgYmx1cmF5X2NvbXBhdD0wIGNvbnN0cmFpbmVkX2ludHJhPTAgYmZyYW1lcz0wIHdl"
    "aWdodHA9MCBrZXlpbnQ9MTIga2V5aW50X21pbj03IHNjZW5lY3V0PTAgaW50cmFfcmVmcmVz"
    "aD0wIHJjX2xvb2thaGVhZD0xMiByYz1jcmYgbWJ0cmVlPTEgY3JmPTIzLjAgcWNvbXA9MC42"
    "MCBxcG1pbj0wIHFwbWF4PTY5IHFwc3RlcD00IGlwX3JhdGlvPTEuNDAgYXE9MToxLjAwAIAA"
    "AAFliIQK8RigACbtHAAEE6OAAINXw//grBRFAAM8QAIAeIAAQAAeDoExg6BMQcQCYwcQCYiI"
    "KRQDHAGOAMnJycnJycnJycnJycnJycnJ//x+C0PYMEmWVFWbTbieie//8AYLRnA6COyBmQGd"
    "YDdvhWcvAS1b6TMcsWg6GssMKOv580Jmmtra2tra2tra2tra2tra2trNHlgACABHAAEAeOAA"
    "IA9LSHigAGbW1tbW1tbW1tbW1tbW1tbW1rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr"
    "rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr"
    "rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr"
    "rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrw==";

// The decoder that aModule makes for aParams: only the factory may ask a
// module for one, so it is asked through a factory that has no other module.
static RefPtr<MediaDataDecoder> CreateWith(PlatformDecoderModule* aModule,
                                           const CreateDecoderParams& aParams) {
  PDMFactory::AutoForcePDM forced(aModule);
  RefPtr<PDMFactory> factory = MakeRefPtr<PDMFactory>();
  auto created = WaitFor(factory->CreateDecoder(aParams));
  if (created.isErr()) {
    return nullptr;
  }
  return created.unwrap();
}

// Every frame the decoder gives for these samples, the drain included.
static MediaDataDecoder::DecodedData DecodeAll(
    MediaDataDecoder* aDecoder,
    const nsTArray<RefPtr<MediaRawData>>& aSamples) {
  MediaDataDecoder::DecodedData frames;
  auto init = WaitFor(aDecoder->Init());
  if (init.isErr()) {
    ADD_FAILURE() << "the decoder does not start";
    return frames;
  }
  for (const auto& sample : aSamples) {
    auto decoded = WaitFor(aDecoder->Decode(sample));
    if (decoded.isErr()) {
      ADD_FAILURE() << "the decoder refuses a sample";
      return frames;
    }
    frames.AppendElements(decoded.unwrap());
  }
  for (;;) {
    auto drained = WaitFor(aDecoder->Drain());
    if (drained.isErr()) {
      ADD_FAILURE() << "the decoder does not drain";
      return frames;
    }
    MediaDataDecoder::DecodedData rest = drained.unwrap();
    if (rest.IsEmpty()) {
      return frames;
    }
    frames.AppendElements(std::move(rest));
  }
}

// The bundled libavcodec decodes H.264 and AAC, as the Windows system decoders
// do: without the piece the two answers are empty.
TEST(StealthBundledCodecs, FfvpxDecodesH264AndAac)
{
  ASSERT_TRUE(FFVPXRuntimeLinker::Init());
  RefPtr<PlatformDecoderModule> ffvpx = FFVPXRuntimeLinker::CreateDecoder();
  ASSERT_TRUE(ffvpx);
  for (const char* mime : {"video/avc", "audio/mp4a-latm"}) {
    EXPECT_FALSE(
        ffvpx->SupportsMimeType(nsDependentCString(mime), nullptr).isEmpty())
        << mime;
  }
}

// The libavcodec of the system is never asked for the two codecs: its module
// says no to both, and yes to VP8, so it is there and the two answers are a
// refusal. The runner installs it (release.yml, linux-deps-gtest).
TEST(StealthBundledCodecs, SystemFFmpegRefusesH264AndAac)
{
  gfxPlatform::GetPlatform();
  RefPtr<PlatformDecoderModule> system = FFmpegRuntimeLinker::CreateDecoder();
  ASSERT_TRUE(system) << "no libavcodec of the system on this runner";
  EXPECT_FALSE(
      system->SupportsMimeType("video/vp8"_ns, nullptr).isEmpty());
  for (const char* mime : {"video/avc", "audio/mp4a-latm"}) {
    EXPECT_TRUE(
        system->SupportsMimeType(nsDependentCString(mime), nullptr).isEmpty())
        << mime;
  }
}

TEST(StealthBundledCodecs, FfvpxDecodesAnH264AnnexBFrame)
{
  gfxPlatform::GetPlatform();
  ASSERT_TRUE(FFVPXRuntimeLinker::Init());
  RefPtr<PlatformDecoderModule> ffvpx = FFVPXRuntimeLinker::CreateDecoder();
  ASSERT_TRUE(ffvpx);

  nsCString bytes;
  ASSERT_TRUE(
      NS_SUCCEEDED(Base64Decode(nsDependentCString(kH264Idr), bytes)));
  RefPtr<MediaRawData> sample = MakeRefPtr<MediaRawData>(
      reinterpret_cast<const uint8_t*>(bytes.get()), bytes.Length());
  sample->mKeyframe = true;
  sample->mTime = media::TimeUnit::Zero();
  sample->mTimecode = media::TimeUnit::Zero();
  sample->mDuration = media::TimeUnit::FromMicroseconds(33333);

  VideoInfo info(320, 240);
  info.mMimeType = "video/avc"_ns;
  RefPtr<layers::ImageContainer> container =
      MakeRefPtr<layers::ImageContainer>(
          layers::ImageUsageType::VideoFrameContainer,
          layers::ImageContainer::ASYNCHRONOUS);
  RefPtr<MediaDataDecoder> decoder = CreateWith(
      ffvpx, CreateDecoderParams{info, container.get(),
                                 CreateDecoderParams::WrapperSet{}});
  ASSERT_TRUE(decoder);
  auto shutdown =
      MakeScopeExit([&] { WaitForResolve(decoder->Shutdown()); });
  EXPECT_EQ(decoder->GetDescriptionName(), "ffvpx video decoder"_ns);

  nsTArray<RefPtr<MediaRawData>> samples{sample};
  MediaDataDecoder::DecodedData frames = DecodeAll(decoder, samples);
  ASSERT_EQ(frames.Length(), 1u);
  VideoData* video = frames[0]->As<VideoData>();
  ASSERT_TRUE(video->mImage);
  EXPECT_EQ(video->mImage->GetSize(), gfx::IntSize(320, 240));
}

// The decoder's flush forgets the times it holds for the pictures the flush
// drops (StealthPresentationTimes). The frame threads of this stream keep the
// first picture inside the decoder, so its time is still held at the flush.
TEST(StealthPresentationTimes, AFlushOfTheDecoderForgetsTheHeldTimes)
{
  gfxPlatform::GetPlatform();
  const char* seed = "zoom.stealth.fpp.hw_seed";
  const int32_t oldSeed = Preferences::GetInt(seed, 0);
  Preferences::SetInt(seed, 1);
  auto restoreSeed =
      MakeScopeExit([&] { Preferences::SetInt(seed, oldSeed); });

  ASSERT_TRUE(FFVPXRuntimeLinker::Init());
  RefPtr<PlatformDecoderModule> ffvpx = FFVPXRuntimeLinker::CreateDecoder();
  ASSERT_TRUE(ffvpx);

  nsCString bytes;
  ASSERT_TRUE(
      NS_SUCCEEDED(Base64Decode(nsDependentCString(kH264Idr), bytes)));
  auto idrAt = [&](int64_t aMicroseconds) {
    RefPtr<MediaRawData> sample = MakeRefPtr<MediaRawData>(
        reinterpret_cast<const uint8_t*>(bytes.get()), bytes.Length());
    sample->mKeyframe = true;
    sample->mTime = media::TimeUnit::FromMicroseconds(aMicroseconds);
    sample->mTimecode = sample->mTime;
    sample->mDuration = media::TimeUnit::FromMicroseconds(33333);
    return sample;
  };

  VideoInfo info(320, 240);
  info.mMimeType = "video/avc"_ns;
  RefPtr<layers::ImageContainer> container =
      MakeRefPtr<layers::ImageContainer>(
          layers::ImageUsageType::VideoFrameContainer,
          layers::ImageContainer::ASYNCHRONOUS);
  RefPtr<MediaDataDecoder> decoder = CreateWith(
      ffvpx,
      CreateDecoderParams{info, container.get(),
                          CreateDecoderParams::OptionSet{
                              CreateDecoderParams::Option::KeepOriginalPts},
                          CreateDecoderParams::WrapperSet{}});
  ASSERT_TRUE(decoder);
  auto shutdown =
      MakeScopeExit([&] { WaitForResolve(decoder->Shutdown()); });
  ASSERT_TRUE(WaitFor(decoder->Init()).isOk());

  auto first = WaitFor(decoder->Decode(idrAt(100000).get()));
  ASSERT_TRUE(first.isOk());
  ASSERT_TRUE(first.inspect().IsEmpty())
      << "the picture left before the flush: this proves nothing";
  ASSERT_TRUE(WaitFor(decoder->Flush()).isOk());

  auto second = WaitFor(decoder->Decode(idrAt(200000).get()));
  ASSERT_TRUE(second.isOk());
  MediaDataDecoder::DecodedData frames = second.unwrap();
  auto drained = WaitFor(decoder->Drain());
  ASSERT_TRUE(drained.isOk());
  frames.AppendElements(drained.unwrap());
  ASSERT_EQ(frames.Length(), 1u);
  EXPECT_EQ(frames[0]->mTime.ToMicroseconds(), 200000);
}

TEST(StealthBundledCodecs, FfvpxDecodesAdtsAac)
{
  gfxPlatform::GetPlatform();
  ASSERT_TRUE(FFVPXRuntimeLinker::Init());
  RefPtr<PlatformDecoderModule> ffvpx = FFVPXRuntimeLinker::CreateDecoder();
  ASSERT_TRUE(ffvpx);

  RefPtr<MockMediaResource> resource = new MockMediaResource("adts.aac");
  ASSERT_TRUE(NS_SUCCEEDED(resource->Open()));
  RefPtr<ADTSDemuxer> demuxer = new ADTSDemuxer(resource);
  RefPtr<TaskQueue> taskQueue = TaskQueue::Create(
      GetMediaThreadPool(MediaThreadType::SUPERVISOR),
      "TestStealthBundledCodecs");
  auto shutdownTaskQueue = MakeScopeExit([&] {
    taskQueue->BeginShutdown();
    taskQueue->AwaitShutdownAndIdle();
  });
  WaitForResolve(
      InvokeAsync(taskQueue, __func__, [demuxer] { return demuxer->Init(); }));
  RefPtr<MediaTrackDemuxer> track =
      demuxer->GetTrackDemuxer(TrackInfo::kAudioTrack, 0);
  ASSERT_TRUE(track);
  UniquePtr<TrackInfo> info = track->GetInfo();
  ASSERT_TRUE(info && info->GetAsAudioInfo());
  EXPECT_EQ(info->mMimeType, "audio/mp4a-latm"_ns);
  auto demuxed = WaitFor(InvokeAsync(
      taskQueue, __func__, [track] { return track->GetSamples(10); }));
  ASSERT_TRUE(demuxed.isOk());
  const nsTArray<RefPtr<MediaRawData>>& samples =
      demuxed.inspect()->GetSamples();
  ASSERT_FALSE(samples.IsEmpty());

  RefPtr<MediaDataDecoder> decoder = CreateWith(
      ffvpx, CreateDecoderParams{*info->GetAsAudioInfo(),
                                 CreateDecoderParams::WrapperSet{}});
  ASSERT_TRUE(decoder);
  auto shutdown =
      MakeScopeExit([&] { WaitForResolve(decoder->Shutdown()); });
  EXPECT_EQ(decoder->GetDescriptionName(), "ffvpx audio decoder"_ns);

  MediaDataDecoder::DecodedData frames = DecodeAll(decoder, samples);
  ASSERT_FALSE(frames.IsEmpty());
  uint64_t decodedFrames = 0;
  for (const auto& data : frames) {
    AudioData* audio = data->As<AudioData>();
    EXPECT_EQ(audio->mRate, info->GetAsAudioInfo()->mRate);
    EXPECT_EQ(audio->mChannels, info->GetAsAudioInfo()->mChannels);
    decodedFrames += audio->Frames();
  }
  EXPECT_GT(decodedFrames, 0u);
}

}  // namespace mozilla

#endif  // Linux x86_64
