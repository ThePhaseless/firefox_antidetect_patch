/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_StealthDragGesture_h
#define mozilla_StealthDragGesture_h

// Header-only on purpose: it is included by EventStateManager.cpp and by
// dom/base/StealthJugglerInput.h (the drag door), so it needs no line in
// dom/events/moz.build.

#include "mozilla/BasicEvents.h"
#include "mozilla/MouseEvents.h"
#include "nsString.h"

namespace mozilla {

/**
 * Stealthfox [B288]: a drag gesture continues only with moves from where its
 * press came from. In a visible session the system's real pointer sits over
 * the window, and its native moves reach this process during a press that
 * Juggler sent: one from far away crossed the threshold and started a NATIVE
 * drag out of a click on a link. That drag then ended on its own, the
 * driver's release went to a drag session that no longer existed, and the
 * click failed (measured on X11 with XTest moves during the press; seen on
 * Windows as "session is null" in dispatchDragEvent). The id is set on every
 * event from jugglerSendMouseEvent, carried across processes and coalescing,
 * and is 0 for native input. The move is still dispatched; it only does not
 * count for this gesture, and tracking goes on.
 */

// EventStateManager::BeginTrackingDragGesture, after the other gesture fields:
// whether the press that starts the gesture came from Juggler
// (nsIDOMWindowUtils.jugglerSendMouseEvent). aFromJuggler is the member
// EventStateManager::mGestureDownFromJuggler.
inline void StealthDragGestureBegin(bool& aFromJuggler,
                                    const WidgetMouseEvent& aPress) {
  aFromJuggler = aPress.mJugglerEventId != 0;
}

// EventStateManager::GenerateDragGesture, once a gesture is tracked: true for
// a mouse event whose Juggler origin differs from the one of the press. The
// caller returns without updating the gesture.
inline bool StealthSkipDragGesture(bool aFromJuggler,
                                   const WidgetInputEvent& aEvent) {
  if (const WidgetMouseEvent* mouseEvent = aEvent.AsMouseEvent()) {
    return (mouseEvent->mJugglerEventId != 0) != aFromJuggler;
  }
  return false;
}

// Where the end point of a drag that a door step ends is taken from, as retail
// Windows takes it (see StealthDragDoorStep).
enum class StealthDragEnd : uint8_t {
  // The step does not end the session.
  None,
  // The SCREEN point of the cursor: nsNativeDragTarget::Drop, GetMessagePos,
  // SetDragEndPoint, EndDragSession.
  Screen,
  // The cursor's position in the client coordinates of the source window: the
  // source's drag loop (nsDragService.cpp, InvokeDragSessionImpl) after the
  // release found no drop target or the user cancelled, ScreenToClient, then
  // SetDragEndPoint and EndDragSession.
  Client,
};

// What the drag door of Juggler (nsIDOMWindowUtils.jugglerSendDragEvent) does
// for each type it opens, as the platform's drop target and drag loop do it
// for the call of the system that has the same name:
//
//   dragenter   DragEnter  -> ProcessDrag(eDragEnter)
//   dragover    DragOver   -> FireDragEventAtSource(eDrag) at the drag source
//                             first (nsNativeDragTarget.cpp: "Firing 'drag'
//                             event at drag source"), then ProcessDrag(eDragOver)
//   drop        Drop       -> ProcessDrag(eDrop), then the end of the session
//                             at the screen point of the cursor
//   dragexit    DragLeave  -> DispatchDragDropEvent(eDragExit), then the drag
//                             loop of the source ends the session (the release
//                             found no drop target) at the client point
//   dragcancel  the same as dragexit, with the user's Escape: the source's
//                             drag loop marks the session as cancelled by the
//                             user (nsNativeDragSource::QueryContinueDrag)
//                             before the exit is dispatched
struct StealthDragDoorStep {
  // False for a type the door does not open: the caller is told, with a named
  // error, and nothing is dispatched.
  bool mKnown = false;
  EventMessage mMessage = eVoidEvent;
  // FireDragEventAtSource(eDrag) before the event, with the modifiers of the
  // event.
  bool mFireDragAtSource = false;
  // The session ends after the event (EndDragSession(true)), at mEnd.
  bool mEndsSession = false;
  StealthDragEnd mEnd = StealthDragEnd::None;
  // UserCancelled() on the session before the event.
  bool mUserCancelled = false;
};

inline StealthDragDoorStep StealthDragDoorStepOf(const nsAString& aType) {
  StealthDragDoorStep step;
  if (aType.EqualsLiteral("dragenter")) {
    step.mMessage = eDragEnter;
  } else if (aType.EqualsLiteral("dragover")) {
    step.mMessage = eDragOver;
    step.mFireDragAtSource = true;
  } else if (aType.EqualsLiteral("drop")) {
    step.mMessage = eDrop;
    step.mEndsSession = true;
    step.mEnd = StealthDragEnd::Screen;
  } else if (aType.EqualsLiteral("dragexit") ||
             aType.EqualsLiteral("dragcancel")) {
    step.mMessage = eDragExit;
    step.mEndsSession = true;
    step.mEnd = StealthDragEnd::Client;
    step.mUserCancelled = aType.EqualsLiteral("dragcancel");
  } else {
    return step;
  }
  step.mKnown = true;
  return step;
}

}  // namespace mozilla

#endif  // mozilla_StealthDragGesture_h
