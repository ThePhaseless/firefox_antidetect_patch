/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// [B217]: the renderer acks a Juggler mouse event once, after handling it, with
// "<type> <id>" on juggler-mouse-event-hit-renderer, plus a third token in the
// parent process: "remote" when the event was posted to the content process,
// "chrome" when the parent handled it. The object of
// layout/base/StealthJugglerAck.h is the first local of PresShell::HandleEvent,
// so its destructor runs when the function returns.

#include "StealthJugglerAck.h"

#include "gtest/gtest.h"
#include "mozilla/MouseEvents.h"
#include "mozilla/RefPtr.h"
#include "mozilla/Services.h"
#include "nsCOMPtr.h"
#include "nsIObserver.h"
#include "nsIObserverService.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsXULAppAPI.h"

using namespace mozilla;

namespace {

constexpr const char* kStealthAckTopic = "juggler-mouse-event-hit-renderer";

class StealthAckObserver final : public nsIObserver {
 public:
  NS_DECL_ISUPPORTS

  NS_IMETHOD Observe(nsISupports*, const char* aTopic,
                     const char16_t* aData) override {
    if (!strcmp(aTopic, kStealthAckTopic)) {
      mNotifications.AppendElement(NS_ConvertUTF16toUTF8(aData));
    }
    return NS_OK;
  }

  nsTArray<nsCString> mNotifications;

 private:
  ~StealthAckObserver() = default;
};

NS_IMPL_ISUPPORTS(StealthAckObserver, nsIObserver)

class StealthScopedAckObserver {
 public:
  StealthScopedAckObserver() : mObserver(new StealthAckObserver()) {
    nsCOMPtr<nsIObserverService> os = services::GetObserverService();
    if (os) {
      os->AddObserver(mObserver, kStealthAckTopic, false);
    }
  }
  ~StealthScopedAckObserver() {
    nsCOMPtr<nsIObserverService> os = services::GetObserverService();
    if (os) {
      os->RemoveObserver(mObserver, kStealthAckTopic);
    }
  }
  StealthAckObserver* operator->() { return mObserver; }

 private:
  RefPtr<StealthAckObserver> mObserver;
};

}  // namespace

TEST(StealthJugglerMouseAck, AnEventWithAnIdIsAckedOnceWhenTheScopeEnds)
{
  StealthScopedAckObserver observer;
  WidgetMouseEvent event(true, eMouseDown, nullptr);
  event.mJugglerEventId = 7;
  {
    StealthJugglerMouseAck ack(&event);
    EXPECT_EQ(observer->mNotifications.Length(), 0u);
  }
  ASSERT_EQ(observer->mNotifications.Length(), 1u);
  EXPECT_TRUE(observer->mNotifications[0].EqualsLiteral("mousedown 7 chrome"));
  // The id is cleared, so a nested handler of the same event stays quiet.
  EXPECT_EQ(event.mJugglerEventId, 0u);
}

TEST(StealthJugglerMouseAck, TheTypeFollowsTheMessage)
{
  StealthScopedAckObserver observer;
  const EventMessage messages[] = {eMouseMove, eMouseUp, eContextMenu};
  for (EventMessage message : messages) {
    WidgetMouseEvent event(false, message, nullptr);
    event.mJugglerEventId = 1;
    { StealthJugglerMouseAck ack(&event); }
  }
  ASSERT_EQ(observer->mNotifications.Length(), 3u);
  EXPECT_TRUE(observer->mNotifications[0].EqualsLiteral("mousemove 1 chrome"));
  EXPECT_TRUE(observer->mNotifications[1].EqualsLiteral("mouseup 1 chrome"));
  EXPECT_TRUE(observer->mNotifications[2].EqualsLiteral("contextmenu 1 chrome"));
}

TEST(StealthJugglerMouseAck, ADragEventOfTheDragDoorIsAcked)
{
  // The drag door (jugglerSendDragEvent) sets the id on a WidgetDragEvent,
  // which is a mouse event by class: the ack covers the drag types its caller
  // waits for. dragenter is the one the door's caller never waits for.
  StealthScopedAckObserver observer;
  const EventMessage messages[] = {eDragOver, eDrop, eDragExit, eDragEnter};
  for (EventMessage message : messages) {
    WidgetDragEvent event(true, message, nullptr);
    event.mJugglerEventId = 9;
    { StealthJugglerMouseAck ack(&event); }
    EXPECT_EQ(event.mJugglerEventId, message == eDragEnter ? 9u : 0u);
  }
  ASSERT_EQ(observer->mNotifications.Length(), 3u);
  EXPECT_TRUE(observer->mNotifications[0].EqualsLiteral("dragover 9 chrome"));
  EXPECT_TRUE(observer->mNotifications[1].EqualsLiteral("drop 9 chrome"));
  EXPECT_TRUE(observer->mNotifications[2].EqualsLiteral("dragexit 9 chrome"));
}

TEST(StealthJugglerMouseAck, AnEventWithoutAnIdIsNotAcked)
{
  // Negative control: a native event has no id and nobody is told.
  StealthScopedAckObserver observer;
  WidgetMouseEvent event(true, eMouseDown, nullptr);
  { StealthJugglerMouseAck ack(&event); }
  EXPECT_EQ(observer->mNotifications.Length(), 0u);
}

TEST(StealthJugglerMouseAck, AnIdThatAnotherHandlerTookIsNotAckedAgain)
{
  StealthScopedAckObserver observer;
  WidgetMouseEvent event(true, eMouseMove, nullptr);
  event.mJugglerEventId = 3;
  {
    StealthJugglerMouseAck ack(&event);
    event.mJugglerEventId = 0;
  }
  EXPECT_EQ(observer->mNotifications.Length(), 0u);
}

TEST(StealthJugglerMouseAck, AMessageWithoutAnAckTypeIsNotAcked)
{
  StealthScopedAckObserver observer;
  WidgetMouseEvent event(true, eMouseEnterIntoWidget, nullptr);
  event.mJugglerEventId = 4;
  { StealthJugglerMouseAck ack(&event); }
  EXPECT_EQ(observer->mNotifications.Length(), 0u);
}

// The gtest binary runs in the parent process, where the ack carries the third
// token. The content-process string ("<type> <id>" alone) is not reachable
// from here: XRE_IsParentProcess() is fixed for the process.
TEST(StealthJugglerMouseAck, TheParentSaysWhetherTheEventWentToTheContentProcess)
{
  ASSERT_TRUE(XRE_IsParentProcess());
  StealthScopedAckObserver observer;
  {
    WidgetMouseEvent event(true, eMouseDown, nullptr);
    event.mJugglerEventId = 11;
    event.MarkAsPostedToRemoteProcess();
    ASSERT_TRUE(event.HasBeenPostedToRemoteProcess());
    { StealthJugglerMouseAck ack(&event); }
  }
  {
    WidgetMouseEvent event(true, eMouseUp, nullptr);
    event.mJugglerEventId = 12;
    ASSERT_FALSE(event.HasBeenPostedToRemoteProcess());
    { StealthJugglerMouseAck ack(&event); }
  }
  ASSERT_EQ(observer->mNotifications.Length(), 2u);
  EXPECT_TRUE(observer->mNotifications[0].EqualsLiteral("mousedown 11 remote"));
  EXPECT_TRUE(observer->mNotifications[1].EqualsLiteral("mouseup 12 chrome"));
}

TEST(StealthJugglerMouseAck, TheMarkIsReadAfterTheHandlingNotBeforeIt)
{
  // The forward is decided while the event is handled, after the object is
  // built: the token says what happened by the end of the scope.
  StealthScopedAckObserver observer;
  WidgetMouseEvent event(true, eMouseMove, nullptr);
  event.mJugglerEventId = 13;
  {
    StealthJugglerMouseAck ack(&event);
    event.MarkAsPostedToRemoteProcess();
  }
  ASSERT_EQ(observer->mNotifications.Length(), 1u);
  EXPECT_TRUE(observer->mNotifications[0].EqualsLiteral("mousemove 13 remote"));
}

TEST(StealthJugglerMouseAck, NegativeControlTheOldStringHasNoThirdToken)
{
  // Red on the old header: it notified "<type> <id>" alone, which has no
  // second space and no token.
  StealthScopedAckObserver observer;
  WidgetMouseEvent event(true, eMouseDown, nullptr);
  event.mJugglerEventId = 14;
  { StealthJugglerMouseAck ack(&event); }
  ASSERT_EQ(observer->mNotifications.Length(), 1u);
  const nsCString& info = observer->mNotifications[0];
  int32_t firstSpace = info.FindChar(' ');
  ASSERT_GE(firstSpace, 0);
  int32_t secondSpace = info.FindChar(' ', firstSpace + 1);
  EXPECT_GE(secondSpace, 0) << "the string carries no third token";
  EXPECT_TRUE(info.EqualsLiteral("mousedown 14 chrome"));
}
