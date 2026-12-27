/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DOM_MEDIA_STEALTHMEDIADECLARATION_H_
#define DOM_MEDIA_STEALTHMEDIADECLARATION_H_

#include "MediaCodecsSupport.h"
#include "mozilla/Maybe.h"
#include "mozilla/MozPromise.h"
#include "mozilla/RefPtr.h"
#include "nsStringFwd.h"

#include <stdint.h>

namespace mozilla {

class EncoderConfig;
struct SupportDecoderParams;

/**
 * What this build reports it can decode, DECLARED by invisible_core instead of
 * derived from what the machine has installed.
 *
 * PDMFactory is asked about a TRACK mime type (video/avc, video/hevc,
 * video/av1, video/vp9, a dozen names Gecko defines), so declaring those covers
 * every type string built from them; container rules, the codec-list AND and
 * the H.264 profile and level windows of IsAllowedH264Codec stay Gecko's own
 * host-independent logic, so there is no hook in DecoderTraits.cpp.
 *
 * Only query roads answer from the declaration: PDMFactory::Supports
 * (MP4Decoder, MatroskaDecoder, WebMDecoder, KeySystemConfig,
 * MediaKeySystemAccess, GMPParent, MediaCapabilities with the codec-support
 * cache off) and PDMFactory::SupportsAsync (the WebRTC branch of decodingInfo
 * and the cache-backed path), which asks each platform module directly and so
 * has its own hook. Decoder creation is untouched: CreateDecoder,
 * GetDecoderModule and StrictSupportsAsync ask each module's own Supports, and
 * the non-WebRTC decodingInfo is answered by StealthDeclaredDecodingInfoFor.
 *
 * The declaration is consulted before the EME module, so it wins over the EME
 * answer. A declared "yes" for a codec the build cannot decode (a platform
 * without a bundled or system decoder) makes a site pick it and the video does
 * not play.
 */

/**
 * Declared decode support for a track mime type.
 *
 * Returns false when invisible_core has not declared this type, and the caller
 * must then fall through to the real platform answer - an override, never a
 * replacement, so the failure mode stays "we fail to disguise" rather than "the
 * page breaks".
 *
 * On true, aSoftware/aHardware carry the declared DecodeSupport flags; both
 * false means the declaration is "this build cannot decode it".
 */
bool StealthDeclaredDecodeSupport(const nsACString& aTrackMimeType,
                                  bool& aSoftware, bool& aHardware);

/**
 * The declaration as a DecodeSupportSet, ready for PDMFactory::Supports to
 * return: Nothing() when StealthDeclaredDecodeSupport has not declared this
 * type (the caller then falls through to the real platform answer), otherwise
 * Some(set) with SoftwareDecode and/or HardwareDecode added as declared. Some
 * with an empty set is the declaration "this build cannot decode it" and must
 * be returned as it is, not treated as a fall-through.
 *
 * Called first in PDMFactory::Supports: what this build reports it can decode is
 * DECLARED, not derived from what the machine happens to have installed. That
 * is the layer where the host-dependence lives and the key space is finite -
 * see the measurement above for why it sits here rather than in DecoderTraits,
 * where it was a list of type strings that could never be complete. Everything
 * above (container rules, the codec-list AND, the H.264 profile and level
 * windows) is Gecko's own logic and already identical on every platform.
 */
Maybe<media::DecodeSupportSet> StealthDeclaredDecodeSupportSet(
    const nsACString& aTrackMimeType);

/**
 * The hook of PDMFactory::Supports: true, with the declared set in *aOut, when
 * StealthDeclaredDecodeSupportSet declares the track mime type of aParams
 * (an empty set is an answer and is returned as it is); false when it does not
 * and Mozilla's code (EME, then the platform module) answers. It is the first
 * statement of Supports, so neither the EME module nor the host's module is
 * asked for a declared type.
 */
bool StealthDeclaredDecodeSupportFor(const SupportDecoderParams& aParams,
                                     media::DecodeSupportSet* aOut);

// The same type as PDMSupportsDecoderPromise (PlatformDecoderModule::
// SupportsDecoderPromise), named here so this header does not pull the decoder
// module in (asserted in the .cpp).
using StealthDecodeSupportPromise =
    MozPromise<media::DecodeSupportSet, nsresult, /* IsExclusive = */ true>;

/**
 * The hook of PDMFactory::SupportsAsync: a promise already resolved with the
 * declared set when the track mime type of aParams is declared, nullptr when it
 * is not (Mozilla's code then answers). Same declaration and same first place
 * as the synchronous road, so the two agree.
 */
RefPtr<StealthDecodeSupportPromise> StealthDeclaredDecodeSupportAsyncFor(
    const SupportDecoderParams& aParams);

/**
 * Declared mediaCapabilities.decodingInfo answer, keyed by container mime type
 * plus the codec token's family prefix (the part before the first '.', so
 * "avc1", "hev1", "av01", "vp09", "vp8").
 *
 * WHY NOT THE TRACK MIME. powerEfficient is not a property of it. Measured on
 * retail Windows, headed: vp09.00.10.08 reports powerEfficient TRUE and a bare
 * vp9 reports FALSE - in the SAME container, video/webm - and both build a track
 * whose mime type is video/vp9. The fully specified string carries the profile
 * and bit depth the hardware check needs; the bare one does not. Keying on the
 * track mime would have to pick one of the two and would then be wrong for the
 * other, in the direction that MOVES a row our two builds already agree on.
 *
 * The container is part of the key as well, which the measurement does not
 * require - av01 and vp09 answer the same in mp4 and in webm - and it is kept
 * because it is the identity of what was actually measured. Four extra rows.
 *
 * WHY THE CALLER GATES ON Gecko's OWN ANSWER FIRST. The family key is too coarse
 * in exactly one place: avc1.424028 and avc1.6E4028 share the family "avc1" and
 * retail answers for the first and not the second. Splitting the key finer would
 * mean declaring the H.264 profile space, which the paragraph above establishes
 * is Gecko's compiled constant and not ours. So StealthDeclaredDecodingInfoFor
 * asks CanHandleContainerType first and only consults this table for a type Gecko
 * already considers playable - a precondition on host-independent logic, not a
 * fallback to host-dependent logic.
 *
 * WHY IT IS MEASURED HEADED. The judge is the retail Firefox a user runs, and
 * powerEfficient answers differently under -headless: avc1, av01 and vp09 all
 * report FALSE headless and TRUE headed on the same machine, because the
 * hardware check has no compositor to ask. Measuring the judge in the mode our
 * product runs in rather than the mode our users' machines run in would have
 * pinned the wrong three values.
 *
 * THE THIRD BIT IS "HARDWARE DECODE", NOT powerEfficient. Retail decides
 * powerEfficient = hardware decode || width * height <= 640 * 480, for ANY codec
 * (MediaCapabilities.cpp, CreateVideoDecodingInfo), and the size half is not a
 * property of the codec: it is the same on every machine. The table carries the
 * hardware half, one value per (container, codec family); the size half is
 * StealthPowerEfficientFor, applied by StealthDeclaredDecodingInfoFor over this
 * bit, because only that function knows the size of the configuration.
 */
bool StealthDeclaredDecodingInfo(const nsACString& aContainerMimeType,
                                 const nsACString& aCodec, bool& aSupported,
                                 bool& aSmooth, bool& aPowerEfficient);

/**
 * The largest picture retail calls "low resolution": 640 * 480 pixels, compared
 * by the total (720x360 = 259200 is low, 641x480 is not).
 * MediaCapabilities.cpp kLowResolutionPixelCount.
 */
constexpr uint32_t kStealthLowResolutionPixelCount = 640 * 480;

/**
 * powerEfficient as retail's CreateVideoDecodingInfo computes it for a supported
 * video: the declared hardware-decode bit, or a picture of 640x480 pixels or
 * fewer, whatever the codec. The sizes are taken the way retail takes them
 * (clamped to int32 first, then multiplied as uint32, an overflow is not low
 * resolution). Pure: the same answer on every machine, no pref, no host read.
 */
bool StealthPowerEfficientFor(bool aDeclaredHardware, uint32_t aWidth,
                              uint32_t aHeight);

/**
 * Declared WebRTC ENCODE support for a track mime type, read from
 * zoom.stealth.media.encode_support in the same "trackmime|no|sw|hw|swhw" lines
 * and with the same parser as decode_support. Same contract: false means not
 * declared (absent, or an unrecognised token) and the caller keeps Mozilla's
 * answer.
 */
bool StealthDeclaredEncodeSupport(const nsACString& aTrackMimeType,
                                  bool& aSoftware, bool& aHardware);

Maybe<media::EncodeSupportSet> StealthDeclaredEncodeSupportSet(
    const nsACString& aTrackMimeType);

// The same type as PlatformEncoderModule::SupportsEncoderPromise, named here so
// this header does not pull the encoder module in (asserted in the .cpp).
using StealthEncodeSupportPromise =
    MozPromise<media::EncodeSupportSet, nsresult, /* IsExclusive = */ true>;

/**
 * The declared answer of WebrtcVideoEncoderFactory::SupportsCodec, or nullptr
 * when aConfig's codec is not declared. Called at the head of SupportsCodec,
 * before the creation strategy is looked at.
 *
 * Without it the WebRTC H.264 set came from the host: the OpenH264 plugin
 * (WebrtcGmpEncoderSupports), and when that is empty the platform encoders
 * (PlatformEncodeSupportOrNone). VP8, VP9 and AV1 were already a constant
 * SoftwareEncode on desktop; declaring them too keeps the whole table in one
 * place. The query path only: encoder creation does not ask SupportsCodec.
 */
RefPtr<StealthEncodeSupportPromise> StealthDeclaredWebrtcEncodeSupport(
    const EncoderConfig& aConfig);

/**
 * The declared WebRTC H.264 software gate, standing in for "the OpenH264
 * plugin is installed" in DefaultCodecPreferences::SoftwareH264EnabledStatic
 * and SendingH264PacketizationModeZeroSupportedStatic.
 *
 * Nothing() unless BOTH tables declare video/avc (then Mozilla's plugin check
 * runs); otherwise Some(decode has sw AND encode has sw). That gate decides
 * whether H.264 is in WebrtcCodecInfo at all, so before this the codec followed
 * the profile's plugin and, through HardwareH264Enabled, the GPU blocklist: a
 * Windows VM, or a Linux host whose glxtest fails, answered decodingInfo and
 * encodingInfo for H.264 with false everywhere.
 *
 * HardwareH264EnabledStatic is not declared here and still reads
 * gfxVars::HasWebrtcH264Hw; with video/avc declared sw it cannot change
 * whether H.264 is enabled, only the hardware flag the codec carries.
 */
Maybe<bool> StealthDeclaredSoftwareH264();

/**
 * The form the two hooks of DefaultCodecPreferences call: true, with the
 * answer in *aOut, when StealthDeclaredSoftwareH264 declares it; false when it
 * does not and Mozilla's plugin check decides.
 */
bool StealthDeclaredSoftwareH264(bool* aOut);

/**
 * The core count the encodingInfo "smooth" estimate uses: the declared
 * zoom.stealth.hw_concurrency (what navigator.hardwareConcurrency answers)
 * when it is above 0, otherwise GetNumberOfProcessors().
 *
 * IsSWEncodeSmooth in MediaCapabilities.cpp sizes libwebrtc's encoder threads
 * from the core count, and AV1 720p30 flips there: 4 cores or fewer give 2
 * threads (0.98 x 2 x 2/4 = 0.98, not smooth), more give 4 (1.96, smooth). A
 * page could read the host's core count through it while
 * navigator.hardwareConcurrency said something else. The hook declares a local
 * GetNumberOfProcessors bound to this function at the head of IsSWEncodeSmooth,
 * so only that function sees it; the real thread pools keep the real count.
 */
size_t StealthDeclaredNumberOfProcessors();

namespace dom {

struct MediaCapabilitiesDecodingInfo;
struct MediaDecodingConfiguration;

/**
 * The declared mediaCapabilities.decodingInfo answer for a whole video
 * configuration, or Nothing() when it is not declared (the caller then keeps
 * the engine's own answer). Called from
 * MediaCapabilities::CreateNonWebRTCDecodingInfo before the engine asks a real
 * decoder, whose support and powerEfficient are the host's.
 *
 * Every codec named in the video configuration has to be declared, and the
 * three answers are ANDed across them, as the engine does in that function.
 * One undeclared codec means the whole configuration is undeclared. Audio is
 * not consulted: its decoders are bundled.
 *
 * Declared here rather than at PDMFactory::Supports because powerEfficient is
 * not a property of the track mime type: vp09 in mp4 reports true and a bare
 * vp9 in webm reports false, and both are video/vp9. Nor is it a property of
 * the codec alone: it also depends on the size of the configuration
 * (StealthPowerEfficientFor), which is why this function takes the whole
 * configuration.
 */
Maybe<MediaCapabilitiesDecodingInfo> StealthDeclaredDecodingInfoFor(
    const MediaDecodingConfiguration& aConfiguration);

/**
 * Sets aPowerEfficient to the declared powerEfficient of aConfiguration, and
 * leaves it when nothing is declared for it. For the software DRM branch of decodingInfo,
 * whose answer otherwise comes from a decoder of the host: retail asks that
 * decoder about the same clear stream, so the declaration is the same as
 * without a key system.
 */
void StealthDeclarePowerEfficient(
    const MediaDecodingConfiguration& aConfiguration, bool& aPowerEfficient);

}  // namespace dom

}  // namespace mozilla

#endif  // DOM_MEDIA_STEALTHMEDIADECLARATION_H_
