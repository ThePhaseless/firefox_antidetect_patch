/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef StealthClickCount_h
#define StealthClickCount_h

// The click count of a mouse event that Juggler hands to the widget. On Windows
// the count is not the caller's: the window procedure makes it from the time
// and the place of the presses, so two clicks at one point within the
// double-click time are a double click whatever the program that moved the
// mouse meant. An event that does not pass the window procedure gets the same
// count here.
//
// STEALTH-MIRROR(click-count) nsWindow::DispatchMouseEvent, nsWindow.cpp at FIREFOX_159_0_RELEASE
// - a press counts up on the last one when it comes within the double-click
//   time of the last press, inside the movement threshold of the last release,
//   with the button of that release; otherwise it is the first;
// - a press Windows delivers as WM_*BUTTONDBLCLK is the second, whatever was
//   counted before: a run of clicks reads 1, 2, 3, 2;
// - a move outside the threshold resets the count to 0; every event carries the
//   count.
// Windows makes a WM_*BUTTONDBLCLK of the second press of the same button on
// the same window within the double-click time and inside the rectangle of
// SM_CXDOUBLECLK by SM_CYDOUBLECLK around the first one, and starts over after
// it. From xxxScanSysQueue in win32kfull.sys 10.0.26100.10248 (sha256
// 78fd66f8db8f120f921c1629153887c8d0e7b4d40070df6cd27eefe2a3d6fa37): a press
// stores its button, window, point and the last millisecond of the
// double-click time; the next is a double click when its time is not past that
// one and PtInRect holds it in {x - cx/2, y - cy/2, x + cx/2, y + cy/2}, so
// the left and top edges are inside and the right and bottom ones are not; a
// double click clears the stored time.
//
// The values are those of a Windows with the default mouse settings:
// GetDoubleClickTime() is 500 ms and SM_CXDOUBLECLK and SM_CYDOUBLECLK are 4
// pixels of the screen at every scale (GetSystemMetricsForDpi from 96 to 288
// DPI). They are not read from the host.
//
// The one difference from nsWindow: the state is per window, not per process.
// A user has one mouse, so two windows never take presses at the same time;
// the pages of one automated browser do, and must not count each other's.

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "Units.h"
#include "mozilla/TimeStamp.h"

namespace mozilla {

enum class StealthClickEvent { Press, Release, Move, Other };

class StealthClickCounter {
 public:
  static constexpr double kDoubleClickTimeMs = 500.0;
  static constexpr int32_t kDoubleClickSize = 4;

  // True when Windows would deliver this press as a WM_*BUTTONDBLCLK.
  bool IsDoubleClickPress(const void* aWindow,
                          const LayoutDeviceIntPoint& aPoint, int16_t aButton,
                          const TimeStamp& aWhen) const {
    const State* state = Find(aWindow);
    if (!state || state->mFirstPress.IsNull() ||
        state->mFirstButton != aButton ||
        (aWhen - state->mFirstPress).ToMilliseconds() > kDoubleClickTimeMs) {
      return false;
    }
    // PtInRect of the rectangle around the first press.
    const int32_t dx = aPoint.x.value - state->mFirstPoint.x.value;
    const int32_t dy = aPoint.y.value - state->mFirstPoint.y.value;
    constexpr int32_t half = kDoubleClickSize / 2;
    return dx >= -half && dx < half && dy >= -half && dy < half;
  }

  // A press an open popup consumed: Windows has seen it, nsWindow's count has
  // not.
  void NoteConsumedPress(const void* aWindow,
                         const LayoutDeviceIntPoint& aPoint, int16_t aButton,
                         const TimeStamp& aWhen) {
    TrackPress(Slot(aWindow), IsDoubleClickPress(aWindow, aPoint, aButton, aWhen),
               aPoint, aButton, aWhen);
  }

  // The count the event carries. aAsked is the caller's and only raises the
  // platform's: a caller that sends the second press of a double click says so
  // (a slow dblclick stays one), and one that asks for less than the presses
  // already made does not lower it (click then dblclick reads 1, 2, 3).
  int32_t Count(StealthClickEvent aEvent, const void* aWindow,
                const LayoutDeviceIntPoint& aPoint, int16_t aButton,
                const TimeStamp& aWhen, int32_t aAsked) {
    const bool doubleClick =
        aEvent == StealthClickEvent::Press &&
        IsDoubleClickPress(aWindow, aPoint, aButton, aWhen);
    State& state = Slot(aWindow);
    const bool inside =
        abs(state.mReleasePoint.x.value - aPoint.x.value) < kDoubleClickSize &&
        abs(state.mReleasePoint.y.value - aPoint.y.value) < kDoubleClickSize;

    switch (aEvent) {
      case StealthClickEvent::Press:
        if (doubleClick) {
          state.mCount = 2;
        } else if (!state.mLastPress.IsNull() &&
                   (aWhen - state.mLastPress).ToMilliseconds() <
                       kDoubleClickTimeMs &&
                   inside && aButton == state.mReleaseButton) {
          state.mCount++;
        } else {
          state.mCount = 1;
        }
        state.mLastPress = aWhen;
        TrackPress(state, doubleClick, aPoint, aButton, aWhen);
        break;
      case StealthClickEvent::Release:
        state.mReleasePoint = aPoint;
        state.mReleaseButton = aButton;
        break;
      case StealthClickEvent::Move:
        if (!inside) {
          state.mCount = 0;
        }
        break;
      case StealthClickEvent::Other:
        break;
    }
    if (aAsked > state.mCount) {
      state.mCount = aAsked;
    }
    return state.mCount;
  }

 private:
  struct State {
    const void* mWindow = nullptr;
    uint64_t mUsed = 0;
    TimeStamp mLastPress;
    TimeStamp mFirstPress;
    LayoutDeviceIntPoint mFirstPoint;
    LayoutDeviceIntPoint mReleasePoint;
    int16_t mFirstButton = -1;
    int16_t mReleaseButton = -1;
    int32_t mCount = 0;
  };

  static void TrackPress(State& aState, bool aDoubleClick,
                         const LayoutDeviceIntPoint& aPoint, int16_t aButton,
                         const TimeStamp& aWhen) {
    // After a double click Windows starts over.
    aState.mFirstPress = aDoubleClick ? TimeStamp() : aWhen;
    aState.mFirstPoint = aPoint;
    aState.mFirstButton = aButton;
  }

  const State* Find(const void* aWindow) const {
    for (const State& state : mStates) {
      if (state.mWindow == aWindow) {
        return &state;
      }
    }
    return nullptr;
  }

  // The state of the window; the one used longest ago makes room for a new one.
  State& Slot(const void* aWindow) {
    State* oldest = &mStates[0];
    for (State& state : mStates) {
      if (state.mWindow == aWindow) {
        state.mUsed = ++mClock;
        return state;
      }
      if (state.mUsed < oldest->mUsed) {
        oldest = &state;
      }
    }
    *oldest = State();
    oldest->mWindow = aWindow;
    oldest->mUsed = ++mClock;
    return *oldest;
  }

  static constexpr size_t kWindows = 64;
  State mStates[kWindows];
  uint64_t mClock = 0;
};

}  // namespace mozilla

#endif  // StealthClickCount_h
