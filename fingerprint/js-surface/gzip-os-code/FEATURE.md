# fingerprint/js-surface/gzip-os-code

Category: build
Prefs: none read directly
Test: gtest StealthGzipHeader.HelloIsTheBytesOfRetailWindows (modules/zlib/src/stealth-gtest/TestStealthGzipHeader.cpp, in the candidate filter): the 25 bytes FormatZlib.cpp's gzip deflate gives for "hello" are the bytes retail Firefox 159 writes on Windows, the OS byte 10 among them

## What it does

CompressionStream('gzip') writes the gzip header of zlib-rs: with USE_LIBZ_RS (moz.configure, default on) the MOZ_Z_ symbols FormatZlib.cpp calls are libz-rs-sys's (LIBZ_RS_SYS_PREFIX in python/mozbuild/mozbuild/rust_commands.py), and libxul does not link the C zlib of modules/zlib (toolkit/library/moz.build). The header's OS byte is `gz_header::OS_CODE` (third_party/rust/zlib-rs/src/c_api.rs): 10 under cfg!(windows), 3 under cfg!(unix). A page reads that byte back from the compressed output, so the byte tells a Linux build from the retail Windows Firefox it imitates. The hook gives the unix branch the Windows value 10; on Windows nothing changes. `StealthZlibOsCode.mozbuild`, included by one line at the end of modules/zlib/src/moz.build, registers the gtest directory `stealth-gtest`; the gtest's deflate is the MOZ_Z_ one, so it runs the code CompressionStream runs.

## Hooks in Mozilla files

- `third_party/rust/zlib-rs/src/c_api.rs` (gz_header::OS_CODE, the cfg!(unix) branch, declared-value): the literal 3 becomes 10, the value cfg!(windows) gives.
- `modules/zlib/src/moz.build` (end of modules/zlib/src/moz.build, after the -Wno-deprecated-non-prototype CFLAGS, registration): one include line of StealthZlibOsCode.mozbuild, which registers the gtest directory stealth-gtest.

## Our own files

- `modules/zlib/src/StealthZlibOsCode.mozbuild`
- `modules/zlib/src/stealth-gtest/TestStealthGzipHeader.cpp`
- `modules/zlib/src/stealth-gtest/moz.build`
