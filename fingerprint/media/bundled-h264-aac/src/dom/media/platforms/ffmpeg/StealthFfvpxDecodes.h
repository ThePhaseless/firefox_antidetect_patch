/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef StealthFfvpxDecodes_h
#define StealthFfvpxDecodes_h

#include "FFmpegLibs.h"

namespace mozilla {

// True in the module of the system libavcodec for the codecs the bundled ffvpx
// decodes: that module says "no", so the host is never asked for them. Static:
// the value differs between the ffvpx build and the system one.
static inline bool StealthFfvpxDecodes(AVCodecID aId) {
#if defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__) && \
    !defined(FFVPX_VERSION)
  return aId == AV_CODEC_ID_H264 || aId == AV_CODEC_ID_AAC;
#else
  return false;
#endif
}

}  // namespace mozilla

#endif  // StealthFfvpxDecodes_h
