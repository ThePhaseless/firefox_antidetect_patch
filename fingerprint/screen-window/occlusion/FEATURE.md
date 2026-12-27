# fingerprint/screen-window/occlusion

Category: spoof
Prefs: zoom.stealth.widget.occlusion_tracking.enabled (declared in modules/libpref/init/StaticPrefList.yaml)
Test: wrapper:tests/test_window_occlusion_e2e.py::test_a_covered_window_stays_visible_unless_occlusion_tracking_is_enabled (Linux under Xvfb: a second window covers the first; pref false keeps `document.visibilityState` "visible"; control: pref true makes it "hidden")

## What it does

GTK/Linux only. With `zoom.stealth.widget.occlusion_tracking.enabled` false, as the core declares it, a window that is fully covered stays visible: the page does not see `hidden`, as on Windows where the same declaration turns occlusion tracking off. Without it, a second session's window makes the first one's page `hidden` (B149).

`nsWindow::OnVisibilityNotifyEvent` still calls `NotifyOcclusionState` (with UNKNOWN when the pref is false): the state it is given is answered before Mozilla reads it, and Mozilla's ternary is untouched.

## Hooks in Mozilla files

Each is one line with the marker on the line.

- `widget/gtk/nsWindow.cpp`:
  - the include of `StealthOcclusion.h`, in a block of ours after Mozilla's includes (Mozilla's list does not include `StaticPrefs_zoom.h`: our header includes it);
  - one added line at the head of `nsWindow::OnVisibilityNotifyEvent`: `aState = StealthOcclusionState(aState);`. No other line of the function reads `aState` before Mozilla's ternary, which stays as Mozilla wrote it; the pref is read only when the window is obscured, and `NotifyOcclusionState` is still called.

## Our own files

- `widget/gtk/StealthOcclusion.h` (header-only): `StealthOcclusionState(GdkVisibilityState aState)`: `GDK_VISIBILITY_UNOBSCURED` for a fully obscured window when `StaticPrefs::zoom_stealth_widget_occlusion_tracking_enabled()` is false, else `aState`.

## Shape

chosen: hooks=2 files=1 removed=0 conflicts=0; the condition of Mozilla's ternary wrapped: hooks=2 files=1 removed=1 conflicts=0; why it rewrites a line of Mozilla's, which is a conflict at any change of that expression.

That shape would touch the first line of the ternary in nsWindow::OnVisibilityNotifyEvent, widget/gtk/nsWindow.cpp.
The added line answers the state before the ternary reads it, and the same NotifyOcclusionState call follows.
