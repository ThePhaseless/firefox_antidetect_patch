/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The decision of [B288] (dom/events/StealthDragGesture.h): a drag gesture that
// a Juggler press started continues only with Juggler moves, and a gesture
// that a native press started continues only with native moves. The id of an
// event is not 0 exactly when jugglerSendMouseEvent sent it.

#include "StealthDragGesture.h"

#include "gtest/gtest.h"
#include "mozilla/MouseEvents.h"
#include "mozilla/TouchEvents.h"

using namespace mozilla;

static WidgetMouseEvent StealthMouseEventWithId(EventMessage aMessage, uint32_t aId) {
  WidgetMouseEvent event(true, aMessage, nullptr);
  event.mJugglerEventId = aId;
  return event;
}

TEST(StealthDragGesture, ThePressOfJugglerDecidesWhichMovesContinueTheGesture)
{
  bool fromJuggler = false;
  StealthDragGestureBegin(fromJuggler, StealthMouseEventWithId(eMouseDown, 3));
  EXPECT_TRUE(fromJuggler);

  // A native move during a Juggler press does not count for the gesture.
  EXPECT_TRUE(
      StealthSkipDragGesture(fromJuggler, StealthMouseEventWithId(eMouseMove, 0)));
  // A move that Juggler sent does.
  EXPECT_FALSE(
      StealthSkipDragGesture(fromJuggler, StealthMouseEventWithId(eMouseMove, 4)));
}

TEST(StealthDragGesture, TheNativePressKeepsTheNativeMoves)
{
  bool fromJuggler = true;
  StealthDragGestureBegin(fromJuggler, StealthMouseEventWithId(eMouseDown, 0));
  EXPECT_FALSE(fromJuggler);

  EXPECT_FALSE(
      StealthSkipDragGesture(fromJuggler, StealthMouseEventWithId(eMouseMove, 0)));
  EXPECT_TRUE(
      StealthSkipDragGesture(fromJuggler, StealthMouseEventWithId(eMouseMove, 9)));
}

TEST(StealthDragGesture, AnEventThatIsNotAMouseEventIsNeverSkipped)
{
  WidgetTouchEvent touch(true, eTouchMove, nullptr);
  EXPECT_FALSE(StealthSkipDragGesture(true, touch));
  EXPECT_FALSE(StealthSkipDragGesture(false, touch));
}

TEST(StealthDragGesture, WithoutBeginAJugglerMoveIsSkipped)
{
  // Negative control: the flag of a gesture that never went through
  // StealthDragGestureBegin is the default of the member (false), so a move
  // that Juggler sent does not continue it.
  bool fromJuggler = false;
  EXPECT_TRUE(
      StealthSkipDragGesture(fromJuggler, StealthMouseEventWithId(eMouseMove, 5)));
}

// What the drag door does for each type it opens is what the drop target of
// Windows does for the call of the system of the same name: the `drag` event at
// the source before a dragover (nsNativeDragTarget::DragOver), the end of the
// session at a drop with the screen point (nsNativeDragTarget::Drop) and at an
// exit with the client point of the source's drag loop (nsDragService.cpp,
// InvokeDragSessionImpl), the user's mark on a cancel
// (nsNativeDragSource::QueryContinueDrag).
TEST(StealthDragGesture, TheDoorStepOfEachTypeIsTheDropTargetOfWindows)
{
  const StealthDragDoorStep enter = StealthDragDoorStepOf(u"dragenter"_ns);
  EXPECT_TRUE(enter.mKnown);
  EXPECT_EQ(enter.mMessage, eDragEnter);
  EXPECT_FALSE(enter.mFireDragAtSource);
  EXPECT_FALSE(enter.mEndsSession);
  EXPECT_EQ(enter.mEnd, StealthDragEnd::None);
  EXPECT_FALSE(enter.mUserCancelled);

  const StealthDragDoorStep over = StealthDragDoorStepOf(u"dragover"_ns);
  EXPECT_TRUE(over.mKnown);
  EXPECT_EQ(over.mMessage, eDragOver);
  EXPECT_TRUE(over.mFireDragAtSource);
  EXPECT_FALSE(over.mEndsSession);
  EXPECT_EQ(over.mEnd, StealthDragEnd::None);
  EXPECT_FALSE(over.mUserCancelled);

  const StealthDragDoorStep drop = StealthDragDoorStepOf(u"drop"_ns);
  EXPECT_TRUE(drop.mKnown);
  EXPECT_EQ(drop.mMessage, eDrop);
  EXPECT_FALSE(drop.mFireDragAtSource);
  EXPECT_TRUE(drop.mEndsSession);
  EXPECT_EQ(drop.mEnd, StealthDragEnd::Screen);
  EXPECT_FALSE(drop.mUserCancelled);

  const StealthDragDoorStep exit = StealthDragDoorStepOf(u"dragexit"_ns);
  EXPECT_TRUE(exit.mKnown);
  EXPECT_EQ(exit.mMessage, eDragExit);
  EXPECT_FALSE(exit.mFireDragAtSource);
  EXPECT_TRUE(exit.mEndsSession);
  EXPECT_EQ(exit.mEnd, StealthDragEnd::Client);
  EXPECT_FALSE(exit.mUserCancelled);

  // The user's Escape is an exit that the user cancelled.
  const StealthDragDoorStep cancel = StealthDragDoorStepOf(u"dragcancel"_ns);
  EXPECT_TRUE(cancel.mKnown);
  EXPECT_EQ(cancel.mMessage, eDragExit);
  EXPECT_FALSE(cancel.mFireDragAtSource);
  EXPECT_TRUE(cancel.mEndsSession);
  EXPECT_EQ(cancel.mEnd, StealthDragEnd::Client);
  EXPECT_TRUE(cancel.mUserCancelled);
}

TEST(StealthDragGesture, ATypeThatTheDoorDoesNotOpenIsUnknownAndDoesNothing)
{
  // Negative control: the old door took four types and refused the rest; a
  // type of the page's own events, or a spelling, is not one of the door's.
  for (const char16_t* type : {u"dragstart", u"dragend", u"drag", u"dragleave",
                               u"DROP", u"", u"mousemove"}) {
    const StealthDragDoorStep step = StealthDragDoorStepOf(nsDependentString(type));
    EXPECT_FALSE(step.mKnown);
    EXPECT_FALSE(step.mFireDragAtSource);
    EXPECT_FALSE(step.mEndsSession);
    EXPECT_EQ(step.mEnd, StealthDragEnd::None);
    EXPECT_FALSE(step.mUserCancelled);
  }
  // Only a dragover fires the `drag` event, and only an exit that is a cancel
  // marks the session as the user's.
  for (const char16_t* type : {u"dragenter", u"drop", u"dragexit", u"dragcancel"}) {
    EXPECT_FALSE(StealthDragDoorStepOf(nsDependentString(type)).mFireDragAtSource);
  }
  EXPECT_FALSE(StealthDragDoorStepOf(u"dragexit"_ns).mUserCancelled);
}
