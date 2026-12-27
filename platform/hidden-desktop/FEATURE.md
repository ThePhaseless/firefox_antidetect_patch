# platform/hidden-desktop

Category: other
Prefs: none read directly
Test: dom/media/webrtc/tests/gtest/TestStealthWindowInputDesktop.cpp (StealthWindowInputDesktop.OnlyAWindowOfThisProcessOnAnotherDesktopIsOff; Windows only; the moz.build line and the header), wrapper:tests/test_hidden_desktop.py::test_hidden_desktop_takes_the_window_off_screen_but_keeps_rendering (the launch off the input desktop, and the guard: a screencast of that window delivers frames)

## What it does

Windows only, libwebrtc only. A window created on a Win32 desktop object other
than the input desktop passes the visibility check of
CroppingWindowCapturerWin::ShouldUseScreenCapturer
(IsWindowVisibleOnCurrentDesktop): it is visible, not iconic, not cloaked, and
the shell's virtual desktop manager has no opinion about it. Yet the screen
shows the input desktop only, so a crop of the screen can never contain it.
Worse, the screen capturers move the capture thread onto the input desktop,
after which the window capturer cannot read the window either: the capture
ends with no frame at all. PrintWindow with PW_RENDERFULLCONTENT reads such a
window in full from a thread on its own desktop, so the
window capturer is the only path that can deliver. The hook excludes the
window from the screen capturer, so it goes to the window capturer.

StealthIsWindowOnInputDesktop (StealthWindowInputDesktop.h, namespace mozilla) compares, by name
and case-insensitively, the desktop of the window's own thread with the input
desktop. Only a thread of this process can be asked which desktop it was
created on: a window of another process, a window without a thread, a thread
whose desktop cannot be read and an input desktop that cannot be opened or
named are all reported as on the input desktop. The handle GetThreadDesktop
returns is not closed (it is not ours). StealthIsOffInputDesktop is its
negation, the one the hook calls.

## Hooks in Mozilla files

- `third_party/libwebrtc/modules/desktop_capture/cropping_window_capturer_win.cc`: our include in a block of ours after Mozilla's (registration); in `CroppingWindowCapturerWin::ShouldUseScreenCapturer`, an anchor guard `if (mozilla::StealthIsOffInputDesktop(selected)) return false;` right after the `IsWindowVisibleOnCurrentDesktop` check (it needs the local `selected` and the order of the Windows calls as Mozilla has it).
- `dom/media/webrtc/moz.build`: `TEST_DIRS += ["tests/gtest"]` (registration of the gtest below).
- `window_capture_utils.{h,cc}` of libwebrtc are as in the tag: there is no member `WindowCaptureHelperWin::IsWindowOnInputDesktop`.

## Our own files

- `third_party/libwebrtc/modules/desktop_capture/win/StealthWindowInputDesktop.h`
- `dom/media/webrtc/tests/gtest/moz.build`
- `dom/media/webrtc/tests/gtest/TestStealthWindowInputDesktop.cpp`

## Shape

chosen: hooks=3 files=2 removed=0 conflicts=0; choose the capturer once, where the capture options are built: hooks=3 files=2 removed=0 conflicts=0; why the choice needs the window that is being captured, which does not exist yet when the options are built.

The other shape registers the same gtest in dom/media/webrtc/moz.build and turns set_allow_cropping_window_capturer off in dom/media/systemservices/video_engine/desktop_capture_impl.cc. The window id reaches the capturer later, through SelectSource, so the decision could only be per process: every window would lose Firefox's cropping path, including a window on the input desktop.
A guard inside WindowCaptureHelperWin::IsWindowVisibleOnCurrentDesktop (window_capture_utils.cc) costs the same and also reaches the GDI capturer (window_capturer_win_gdi.cc), which would then refuse the very window that has to be captured.
