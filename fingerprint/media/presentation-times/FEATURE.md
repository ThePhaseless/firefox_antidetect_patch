# fingerprint/media/presentation-times

Category: spoof
Prefs: none of its own; active with the persona on (zoom.stealth.fpp.hw_seed > 0)
Test: wrapper `tests/test_webcodecs_h264_times_are_those_of_windows_e2e.py`; gtest `StealthPresentationTimes.*` (among them AFlushOfTheDecoderForgetsTheHeldTimes, which drives the decoder's flush); the build check `build/stealth_check_sources.py` rule 6 (every FFmpeg video context, hardware included, declares the depth)

## What it does

WebCodecs hands a page the time of every decoded picture. With reordered H.264 pictures and times the page chose, the two decoders differ: FFmpeg gives each picture the time of its own chunk, the Windows decoder gives it the smallest time that has not left. The rule is Mozilla's own: `dom/media/platforms/wmf/WMFVideoMFTManager.cpp:507-509` (the sorted queue) and `:1005-1012` (the smallest one goes out), only with `CreateDecoderParams::Option::KeepOriginalPts`, which only `dom/media/webcodecs/DecoderAgent.cpp:116` passes. On Linux the same rule applies to FFmpeg, with the number of pictures Windows holds back: the SPS `max_num_reorder_frames` as Mozilla derives it (`H264::DecodeSPSFromExtraData`, restriction or level), 0 for picture order count type 2. The value is capped at 16: the field has no ceiling when the SPS carries the restriction, a page writes the bytes, and FFmpeg aborts the process over 16 held pictures.

VP9, AV1 and HEVC are not touched (the rule is taken only for an H.264 stream): on retail Windows 159 a VP9 or AV1 picture keeps the time of its own chunk, as FFmpeg gives it; HEVC could not be configured in headless retail, so it is not measured.

## Known limit

With a system libavcodec below 58 nothing is done and the times stay FFmpeg's: there its decoder never reaches the calls that take the time of a picture or empty the list at a flush, so the list would grow for as long as the decoder lives.

With `optimizeForLatency` (FFmpeg low delay) an FFmpeg up to 2.8, or libav 9, lowers a depth of 1 to 0 when it opens the stream (`if (has_b_frames < 2) has_b_frames = !low_delay`). It matters only for a stream without a restriction whose level allows one picture in the buffer. FFmpeg 3.4 and later do not do it; 3.0 to 3.3 were not read.

The hardware decode path does not run in CI (no hardware decoder on the runners): the build check above is what covers its depth line.

## Hooks in Mozilla files

- `dom/media/platforms/ffmpeg/FFmpegDecoderModule.h` (CreateVideoDecoder): one call that hands the parameters and the version of libavcodec to the decoder. The rule is taken only with the persona on, `KeepOriginalPts`, H.264 and libavcodec 58 or later.
- `dom/media/platforms/ffmpeg/FFmpegVideoDecoder.cpp`: the depth before the codec opens (software and hardware paths), the time kept when a chunk enters, the time taken when a picture leaves, the list emptied at flush. One line each; the conditions are in `StealthPresentationTimes`.
- `dom/media/platforms/ffmpeg/FFmpegVideoDecoder.h`: the include and the member that holds the times.
- `dom/media/moz.build`, `dom/media/gtest/moz.build`: build and test our files.

Port note: Firefox 160 makes `CreateVideoDecoder` private and moves it, so the hook line in `FFmpegDecoderModule.h` conflicts once: it goes back after the `MakeRefPtr` of the new function.

## Our own files

- `dom/media/StealthPresentationTimes.cpp`
- `dom/media/StealthPresentationTimes.h`
- `dom/media/gtest/TestStealthPresentationTimes.cpp`

## Shape

chosen: hooks=11 files=5 removed=0 conflicts=1; decorator MediaDataDecoder of our own added in PDMFactory: hooks=5 files=3 removed=1 conflicts=0; why it cannot set has_b_frames before the codec opens, so FFmpeg holds back its own number of pictures and not the number Windows holds.

The other shape wraps the decoder that PDMFactory::CreateDecoderWithPDM returns and rewrites the time of each output, without touching the FFmpeg files of dom/media/platforms.
The number of held pictures is AVCodecContext::has_b_frames, written in FFmpegVideoDecoder::InitCodecContext and InitHWCodecContext before avcodec_open2 reads it, and a wrapper never sees that context.
A page counts the frames its VideoDecoder has output after each decode(), so a different depth is readable even with the times rewritten.
