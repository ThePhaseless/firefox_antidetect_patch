# fingerprint/canvas/color-profile

Category: build, spoof
Prefs: none of its own; the engine gate reads `zoom.stealth.fpp.hw_seed` (`StealthEngineActive()`)
Test: gtest:StealthColorProfile.TheBytesAreFixed

## What it does

With the engine on, the output colour profile is the same on every machine: the Windows sRGB display profile (header, white point and colorants extracted by gen_stealth_color_profile.py from the file Windows ships, its curve from the sRGB formula). Retail Firefox on Windows converts tagged images to that profile. The host profile and the display profile pref are never read, on Windows or Linux, and the conversion is Firefox's own code.

## Hooks in Mozilla files

- `gfx/thebes/gfxPlatform.cpp`: the include of `StealthColorProfile.h` and the first line of `gfxPlatform::GetPrefCMSOutputProfileData`, the one getter both platforms call before they ask the system: with the engine on it returns the declared profile. Test red without it: gtest:StealthColorProfile.TheEngineIgnoresTheDisplayProfilePref (Linux) and gtest:StealthColorProfile.TheWindowsPlatformDoesNotReadTheHostOrThePref (Windows).
- `gfx/thebes/moz.build`: includes `StealthColorProfile.mozbuild`.
- `gfx/tests/gtest/moz.build`: adds the gtest file.

## Our own files

- `gfx/tests/gtest/TestStealthColorProfile.cpp`
- `gfx/thebes/StealthColorProfile.cpp`
- `gfx/thebes/StealthColorProfile.h`
- `gfx/thebes/StealthColorProfile.mozbuild`
- `gfx/thebes/StealthColorProfileData.inc`
- `gfx/thebes/gen_stealth_color_profile.py`

## Shape

chosen: hooks=4 files=3 removed=0 conflicts=0; a profile file named by the pref gfx.color_management.display_profile: hooks=0 files=0 removed=0 conflicts=0; why a file that cannot be opened leaves the profile of the host, with no error.

The other shape touches no Mozilla file: the launcher would write the same bytes to disk and point the pref at them.
GetPrefCMSOutputProfileData in gfx/thebes/gfxPlatform.cpp reads the path with qcms_data_from_path, which opens it with fopen and a narrow path; on a failure it returns nothing, and gfxPlatformGtk and gfxWindowsPlatform then ask the system for the display profile.
The bytes would also live outside the engine, so a tagged image would convert to the sRGB profile of Windows only for a launch that writes them.
