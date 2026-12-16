/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The gzip stream CompressionStream writes is the same bytes on every
// platform, those of retail Firefox 159.0 on Windows (feature
// fingerprint/js-surface/gzip-os-code). Its header's OS byte (byte 9) is 10.
// The deflate that runs is zlib-rs: with USE_LIBZ_RS (moz.configure, default
// on) the MOZ_Z_ symbols zlib.h names are libz-rs-sys's, and libxul does not
// link modules/zlib (toolkit/library/moz.build). zlib-rs gives the byte in
// third_party/rust/zlib-rs/src/c_api.rs (gz_header::OS_CODE): 10 under
// cfg!(windows), 3 under cfg!(unix) without the hook.
//
// The call is the one of dom/compression/FormatZlib.cpp
// (ZLibCompressionStreamAlgorithms::Init, gzip: windowBits 31, memLevel 8,
// Z_DEFAULT_STRATEGY, Z_DEFAULT_COMPRESSION) over the five bytes "hello" and
// Z_FINISH. The expected 25 bytes are the output of retail Firefox 159.0
// (build 20261022150525) on Windows Server 2025, run 46816907929 of the
// oss-invisible/RetailCaptures repository.
//
// Red on Linux without the hook: run 47365181687, linux leg, byte 9 is 3 and
// the other 24 bytes are the same (a define of OS_CODE for modules/zlib, which
// libxul does not link, left it 3). Green on Windows with or without it.

#include "gtest/gtest.h"

#include <string.h>

#include "zlib.h"

TEST(StealthGzipHeader, HelloIsTheBytesOfRetailWindows)
{
  static const unsigned char kRetail[] = {
      0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x0a,  // byte 9: the OS code
      0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00, 0x86, 0xa6,
      0x10, 0x36, 0x05, 0x00, 0x00, 0x00};
  static_assert(sizeof(kRetail) == 25);

  z_stream z;
  memset(&z, 0, sizeof(z));
  ASSERT_EQ(Z_OK, deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8,
                               Z_DEFAULT_STRATEGY));

  unsigned char input[] = {'h', 'e', 'l', 'l', 'o'};
  unsigned char out[64];
  memset(out, 0, sizeof(out));
  z.next_in = input;
  z.avail_in = sizeof(input);
  z.next_out = out;
  z.avail_out = sizeof(out);
  ASSERT_EQ(Z_STREAM_END, deflate(&z, Z_FINISH));
  const uLong written = z.total_out;
  ASSERT_EQ(Z_OK, deflateEnd(&z));

  ASSERT_EQ(sizeof(kRetail), written);
  EXPECT_EQ(10, out[9]);
  EXPECT_EQ(0, memcmp(kRetail, out, sizeof(kRetail)));
}
