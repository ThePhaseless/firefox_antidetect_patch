/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef StealthJugglerInput_h
#define StealthJugglerInput_h

// Members of nsDOMWindowUtils for the Juggler protocol: a mouse event with an
// event id, and a drag event. They are member definitions because they need
// the protected GetWidget and GetPresShell. This header is included by
// dom/base/nsDOMWindowUtils.cpp and by nothing else; a second includer would
// define the members twice and fail to link.

#include "StealthChromeOffset.h"
#include "StealthDeclarationGate.h"
#include "StealthDragGesture.h"
#include "StealthJugglerRollup.h"
#include "Units.h"
#include "mozilla/EventForwards.h"
#include "mozilla/Logging.h"
#include "mozilla/MouseEvents.h"
#include "mozilla/PresShell.h"
#include "mozilla/RefPtr.h"
#include "mozilla/Result.h"
#include "mozilla/dom/BindingDeclarations.h"
#include "mozilla/dom/Element.h"
#include "mozilla/dom/FunctionBinding.h"
#include "mozilla/dom/MouseEventBinding.h"
#include "mozilla/dom/WindowBinding.h"
#include "mozilla/widget/InitData.h"
#include "mozilla/widget/nsAutoRollup.h"
#include "nsCOMPtr.h"
#include "nsContentUtils.h"
#include "nsDOMWindowUtils.h"
#include "nsError.h"
#include "nsGkAtoms.h"
// Stealthfox [B212]: jugglerSendDragEvent sets the session's drag action from
// the modifier state, the way nsNativeDragTarget::ProcessDrag does.
#include "nsIDragService.h"
#include "nsIDragSession.h"
#include "nsIRollupListener.h"
#include "nsIWidget.h"
#include "nsIWidgetListener.h"
#include "nsMenuPopupFrame.h"
#include "nsPoint.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "nsXULAppAPI.h"

// The one counter of the Juggler event ids: the mouse door and the drag door
// draw from it, so an id names one event of the page whichever door sent it
// and the ack (layout/base/StealthJugglerAck.h) tells them apart by id alone.
static uint32_t StealthNextJugglerEventId() {
  static uint32_t sJugglerEventId = 0;
  return ++sJugglerEventId;
}

// Whether the popup of a frame takes part in Juggler's input path: the popup's
// own type, given to mozilla::StealthPopupTakesPart (StealthJugglerRollup.h),
// which holds the decision and the Mozilla lines it reads.
static bool StealthFrameTakesPart(nsMenuPopupFrame* aFrame) {
  return mozilla::StealthPopupTakesPart(aFrame->GetPopupType());
}

// What the door's mirror of nsWindow::DealWithPopups reads of a popup widget
// (StealthJugglerRollup.h): its screen rectangle, whether its popup is open,
// which is nsMenuPopupFrame::IsVisible, the test of
// nsXULPopupManager::GetVisiblePopups, and whether it takes part in Juggler's
// input path (StealthFrameTakesPart). The popup of a widget is its widget
// listener (nsMenuPopupFrame::GetAsMenuPopupFrame). A widget with no popup frame
// is not known to be closed, and takes part, as before.
static mozilla::StealthPopupGeometry StealthPopupGeometryOf(
    nsIWidget* aWidget) {
  mozilla::StealthPopupGeometry geometry;
  geometry.mBounds = aWidget->GetScreenBounds();
  geometry.mOpen = true;
  if (nsIWidgetListener* listener = aWidget->GetWidgetListener()) {
    if (nsMenuPopupFrame* frame = listener->GetAsMenuPopupFrame()) {
      geometry.mOpen = frame->IsVisible();
      geometry.mTakesPart = StealthFrameTakesPart(frame);
    }
  }
  return geometry;
}

static mozilla::LazyLogModule sStealthJugglerRollupLog("JugglerRollup");

static const char* StealthPopupStateName(nsPopupState aState) {
  switch (aState) {
    case ePopupClosed:
      return "closed";
    case ePopupShowing:
      return "showing";
    case ePopupPositioning:
      return "positioning";
    case ePopupOpening:
      return "opening";
    case ePopupVisible:
      return "visible";
    case ePopupShown:
      return "shown";
    case ePopupHiding:
      return "hiding";
    case ePopupInvisible:
      return "invisible";
  }
  return "unknown";
}

// The trace of a mouse event while a popup of the browser window is open (the
// log module JugglerRollup, level Info): the popup that the rollup listener
// names, its element id, its state, its rectangle, whether it takes part in the
// input path, and the point, and what the door decided. It names which popup
// took an event that the page never saw. The popup is read before the decision
// (the rollup it runs may close it) and only when the module is on.
struct StealthRollupTrace {
  bool mOn = false;
  bool mHasPopup = false;
  nsCString mId;
  const char* mState = "no popup frame";
  bool mTakesPart = true;
  mozilla::LayoutDeviceIntRect mBounds;
};

static StealthRollupTrace StealthBeginRollupTrace(nsIRollupListener* aListener) {
  StealthRollupTrace trace;
  if (!MOZ_LOG_TEST(sStealthJugglerRollupLog, mozilla::LogLevel::Info)) {
    return trace;
  }
  trace.mOn = true;
  nsIWidget* popup = aListener ? aListener->GetRollupWidget() : nullptr;
  if (!popup) {
    return trace;
  }
  trace.mHasPopup = true;
  trace.mBounds = popup->GetScreenBounds();
  if (nsIWidgetListener* listener = popup->GetWidgetListener()) {
    if (nsMenuPopupFrame* frame = listener->GetAsMenuPopupFrame()) {
      trace.mState = StealthPopupStateName(frame->PopupState());
      trace.mTakesPart = StealthFrameTakesPart(frame);
      if (nsIContent* content = frame->GetContent()) {
        if (nsAtom* atom = content->GetID()) {
          atom->ToUTF8String(trace.mId);
        }
      }
    }
  }
  return trace;
}

static void StealthEndRollupTrace(
    const StealthRollupTrace& aTrace, const nsAString& aType,
    const mozilla::LayoutDeviceIntPoint& aScreenPoint,
    const mozilla::StealthMouseRollup& aResult) {
  if (!aTrace.mOn || !aTrace.mHasPopup) {
    return;
  }
  MOZ_LOG(sStealthJugglerRollupLog, mozilla::LogLevel::Info,
          ("%s at (%d,%d): rollup widget popup id=\"%s\" state=%s "
           "bounds=(%d,%d %dx%d) takes_part=%d -> inside=%d consumed=%d",
           NS_ConvertUTF16toUTF8(aType).get(), aScreenPoint.x, aScreenPoint.y,
           aTrace.mId.get(), aTrace.mState, aTrace.mBounds.x, aTrace.mBounds.y,
           aTrace.mBounds.width, aTrace.mBounds.height, aTrace.mTakesPart ? 1 : 0,
           aResult.mPopup ? 1 : 0, aResult.mConsumed ? 1 : 0));
}

// Playwright: dispatch a synthetic mouse event and return a monotonically
// incrementing event identifier. Restored from the FF146 Juggler patch;
// dropped during the FF150 port and now re-added for issue #9.
//
// The id is stored on the event itself as WidgetMouseEventBase::mJugglerEventId
// (widget/MouseEvents.h, see automation/input/FEATURE.md).
NS_IMETHODIMP
nsDOMWindowUtils::JugglerSendMouseEvent(
    const nsAString& aType, float aX, float aY, int32_t aButton,
    int32_t aClickCount, int32_t aModifiers, bool aIgnoreRootScrollFrame,
    float aPressure, unsigned short aInputSourceArg,
    bool aIsDOMEventSynthesized, bool aIsWidgetEventSynthesized,
    int32_t aButtons, uint32_t aIdentifier, double aLatency,
    uint32_t* aJugglerEventId) {
  *aJugglerEventId = StealthNextJugglerEventId();

  // Stealthfox [B299]: aLatency took the place of aDisablePointerEvent, which
  // this method accepted for FF146's signature and ignored (FF150's
  // SynthesizeMouseEvent gates pointer dispatch on the event type). XPConnect
  // takes 15 arguments at most, and a 16th failed the build.

  RefPtr<mozilla::PresShell> presShell = GetPresShell();
  if (!presShell) {
    return NS_ERROR_FAILURE;
  }

  nsPoint offset;
  nsCOMPtr<nsIWidget> widget = GetWidget(&offset);
  if (!widget) {
    return NS_ERROR_FAILURE;
  }

  mozilla::LayoutDeviceIntPoint refPoint = nsContentUtils::ToWidgetPoint(
      mozilla::CSSPoint(aX, aY), offset, presShell->GetPresContext());

  // STEALTH-MIRROR(nsautorollup-scope) nsWindow::WindowProcInternal, nsWindow.cpp:4711-4716 at FIREFOX_159_0_RELEASE
  // The window procedure holds this across DealWithPopups and the processing of
  // the message, so that the popup the rollup closed is not reopened by the
  // press that closed it; here it is held across the dispatch below.
  mozilla::widget::nsAutoRollup autoRollup;

  // STEALTH-MIRROR(dealwithpopups-press) nsWindow::DealWithPopups, nsWindow.cpp:7711-7733 at FIREFOX_159_0_RELEASE
  // An event that Juggler hands to the widget does not pass the window
  // procedure, which is where a real press reaches the popup manager. While a
  // popup is open the press goes through the same decision: a left press on
  // the anchor of the select dropdown is consumed (the page sees no
  // pointerdown and no mousedown; the release and the click reach it), a press
  // outside closes the popup and reaches the page, a press inside the popup
  // goes to the popup's widget. Every type of event at a point inside a popup
  // goes to the popup's widget.
  nsCOMPtr<nsIWidget> target = widget;
  {
    const mozilla::LayoutDeviceIntPoint screenPoint =
        refPoint + widget->WidgetToScreenOffset();
    const StealthRollupTrace trace =
        StealthBeginRollupTrace(nsIWidget::GetActiveRollupListener());
    const mozilla::StealthMouseRollup rollup =
        mozilla::StealthJugglerMouseRollup(
            nsIWidget::GetActiveRollupListener(),
            aType.EqualsLiteral("mousedown"), screenPoint, aButton,
            aClickCount, StealthPopupGeometryOf);
    StealthEndRollupTrace(trace, aType, screenPoint, rollup);
    if (rollup.mConsumed) {
      *aJugglerEventId = 0;
      return NS_OK;
    }
    if (rollup.mPopup) {
      target = rollup.mPopup;
      refPoint = screenPoint - target->WidgetToScreenOffset();
    }
  }

  mozilla::dom::SynthesizeMouseEventData mouseEventData;
  mouseEventData.mIdentifier = aIdentifier;
  mouseEventData.mButton = aButton;
  mouseEventData.mButtons.Construct(aButtons);
  mouseEventData.mClickCount.Construct(aClickCount);
  mouseEventData.mPressure.Construct(aPressure);
  mouseEventData.mInputSource = aInputSourceArg;
  mouseEventData.mModifiers = aModifiers;
  mouseEventData.mJugglerEventId = *aJugglerEventId;
  // Stealthfox [B299]: born that many milliseconds before its dispatch; see
  // nsContentUtils::SynthesizeMouseEvent.
  mouseEventData.mLatency = aLatency;

  mozilla::dom::SynthesizeMouseEventOptions options;
  options.mIgnoreRootScrollFrame = aIgnoreRootScrollFrame;
  options.mIsDOMEventSynthesized = aIsDOMEventSynthesized;
  options.mIsWidgetEventSynthesized = aIsWidgetEventSynthesized;
  // Stealthfox [F6]: asynchronous means the APZ hit test: the event gets the
  // layers id of the process that owns the point (an iframe of another site
  // is handled in its own process), and EventStateManager sends it there. On
  // the controller thread (the main thread) the dispatch is still in place,
  // not queued, so the id this call returns is on the event that is routed.
  // Without the hit test a click on such an iframe never reaches it.
  options.mIsAsyncEnabled = true;

  auto result = nsContentUtils::SynthesizeMouseEvent(
      presShell, target, aType, refPoint, mouseEventData, options,
      mozilla::dom::Optional<
          mozilla::OwningNonNull<mozilla::dom::VoidFunction>>{});
  return result.isOk() ? NS_OK : result.unwrapErr();
}

// Playwright: the wheel of Juggler while a popup of the browser window is
// open. True when the wheel is consumed: the caller sends nothing, and the
// page sees no event and does not scroll. Retail consumes the wheel with a
// select dropdown or a context menu open, rolls only the autocomplete list up
// on it, and leaves the wheel over the popup to the popup. The decision is
// StealthJugglerWheelRollup (StealthJugglerRollup.h).
NS_IMETHODIMP
nsDOMWindowUtils::JugglerRollupForWheel(float aX, float aY, bool* aConsumed) {
  *aConsumed = false;
  RefPtr<mozilla::PresShell> presShell = GetPresShell();
  if (!presShell) {
    return NS_ERROR_FAILURE;
  }
  nsPoint offset;
  nsCOMPtr<nsIWidget> widget = GetWidget(&offset);
  if (!widget) {
    return NS_ERROR_FAILURE;
  }
  const mozilla::LayoutDeviceIntPoint refPoint = nsContentUtils::ToWidgetPoint(
      mozilla::CSSPoint(aX, aY), offset, presShell->GetPresContext());
  mozilla::widget::nsAutoRollup autoRollup;
  *aConsumed = mozilla::StealthJugglerWheelRollup(
      nsIWidget::GetActiveRollupListener(),
      refPoint + widget->WidgetToScreenOffset(), StealthPopupGeometryOf);
  return NS_OK;
}

// Playwright: whether the declared engine is on (the same answer as every
// declaration of the engine reads); the select dropdown's parent actor asks it
// to give the popup on Linux and macOS the attributes it has on Windows.
NS_IMETHODIMP
nsDOMWindowUtils::GetStealthEngineActive(bool* aActive) {
  *aActive = mozilla::gfx::StealthEngineActive();
  return NS_OK;
}

// Stealthfox [B212]: a drag event needs its own door.
//
// jugglerSendDragEvent dispatches a drag event the way the platform's own drop
// target does, in the PARENT process, on the top-level widget of the browser
// window, and returns the Juggler event id of the event.
//
// A drag has ONE session, and it belongs to the parent. The content process of
// the page only starts it: its session is not synthesized (the
// neverAllowSessionIsSynthesizedForTests of the drag service, set by Juggler in
// the content processes only), so it sends PBrowser::InvokeDragSession, and the
// parent's next mouse move from the mouse door begins the parent session
// (EventStateManager::GenerateDragGesture). From then on the parent routes
// every drag event of this door by itself, as it does for a real drag: the APZ
// layers id of the point names the process that owns it, an out-of-process
// frame included, and a session end goes to every browser of the session.
// Before, the drag events were dispatched in the content process of the top
// document and never reached a frame of another process.
//
// This is deliberately NOT a mode of jugglerSendMouseEvent. A drag event is a
// WidgetDragEvent, not a WidgetMouseEvent, and routing it through the mouse
// synthesizer is what made it impossible: nsContentUtils::
// SynthesizeMouseEvent maps ten mouse type strings and returns
// NS_ERROR_FAILURE for everything else, so "dragover" could never be
// dispatched at all - that is [B212], where the drop never reached the
// target and drag_and_drop raised instead.
//
// The implementation mirrors nsNativeDragTarget (widget/windows): the
// dispatch of DispatchDragDropEvent, the session action of ProcessDrag, and
// for the drop and the exit the end of the session that Drop and the end of
// the source's drag loop do (nsNativeDragTarget::Drop, nsDragSession::
// InvokeDragSessionImpl). It is not the mIsSynthesizedForTests path that
// EventStateManager also accepts: both deliver the event, only one puts the
// engine on the code path a retail Firefox runs, for the same reason
// inputSource moved from 0 to MOZ_SOURCE_MOUSE.
//
// The id is the one of the mouse door's counter, and the renderer that
// handles the event acks it (StealthJugglerAck.h): the caller learns that the
// page has handled a dragover or a drop the way it learns it for a mouse
// event. Whether the page called preventDefault is NOT reported back: the drop
// decision is the page's, and the caller learns it from the session.
NS_IMETHODIMP
nsDOMWindowUtils::JugglerSendDragEvent(const nsAString& aType, float aX,
                                       float aY, int32_t aModifiers,
                                       int32_t aButtons,
                                       uint32_t* aJugglerEventId) {
  *aJugglerEventId = 0;
  // Named refusal: a drag session of the page lives in the parent. A content
  // process that dispatched here would start a second one, which is the
  // defect this door replaces.
  if (!XRE_IsParentProcess()) {
    return NS_ERROR_NOT_AVAILABLE;
  }

  // What each type of the door does is the table of StealthDragDoorStepOf, the
  // one of the platform's drop target.
  const mozilla::StealthDragDoorStep step =
      mozilla::StealthDragDoorStepOf(aType);
  if (!step.mKnown) {
    // Named refusal: the caller asked for something this door does not open.
    // Returning NS_ERROR_FAILURE here would reproduce the very defect above,
    // where a wrong type was indistinguishable from a broken engine.
    return NS_ERROR_INVALID_ARG;
  }

  RefPtr<mozilla::PresShell> presShell = GetPresShell();
  if (!presShell) {
    return NS_ERROR_FAILURE;
  }

  nsPoint offset;
  nsCOMPtr<nsIWidget> widget = GetWidget(&offset);
  if (!widget) {
    return NS_ERROR_FAILURE;
  }

  mozilla::WidgetDragEvent event(true, step.mMessage, widget);
  event.mRefPoint = nsContentUtils::ToWidgetPoint(
      mozilla::CSSPoint(aX, aY), offset, presShell->GetPresContext());
  // The point of the top-level widget, as it was made: the dispatch may move
  // the event's own point into the space of the process it goes to.
  const mozilla::LayoutDeviceIntPoint widgetPoint = event.mRefPoint;
  event.mModifiers = nsContentUtils::GetWidgetModifiers(aModifiers);
  // The buttons held when the event is made, as the platform's drop target
  // reads them for every drag event it dispatches (nsNativeDragTarget::
  // DispatchDragDropEvent -> ModifierKeyState::InitInputEvent -> InitMouseEvent,
  // widget/windows/KeyboardLayout.cpp: GetKeyState of each button, at the
  // moment of the event). The caller says them, as it does for a mouse event:
  // the pressed button for the events of the drag, none for the drop, which
  // the platform dispatches after the release.
  event.mButtons = static_cast<int16_t>(aButtons);
  // A real drag carries the input source of the session that started it; ours
  // is always a mouse. Leaving this at the default would reintroduce the tell
  // that P2.4b removed from the mouse path.
  event.mInputSource = mozilla::dom::MouseEvent_Binding::MOZ_SOURCE_MOUSE;
  *aJugglerEventId = StealthNextJugglerEventId();
  event.mJugglerEventId = *aJugglerEventId;

  nsCOMPtr<nsIDragService> dragService =
      do_GetService("@mozilla.org/widget/dragservice;1");
  if (dragService) {
    if (nsCOMPtr<nsIDragSession> session =
            dragService->GetCurrentSession(widget)) {
      // The user's Escape marks the session before the exit is dispatched
      // (the source's drag loop, nsNativeDragSource::QueryContinueDrag).
      if (step.mUserCancelled) {
        session->UserCancelled();
      }
      // The `drag` event at the drag source comes first, as the drop target of
      // the platform does on every DragOver (nsNativeDragTarget::DragOver:
      // FireDragEventAtSource(eDrag), then ProcessDrag). A source in another
      // process fires its own `drag` when the dragover reaches it
      // (BrowserChild::RecvRealDragEvent); this one is the source of the
      // parent's session.
      if (step.mFireDragAtSource) {
        session->FireDragEventAtSource(mozilla::eDrag, event.mModifiers);
      }
      // The real drop target sets the session's action from the modifier
      // state before dispatching (nsNativeDragTarget::ProcessDrag ->
      // GetGeckoDragAction): Ctrl+Shift LINK, Shift MOVE, Ctrl COPY. Without
      // this the session keeps whatever action it was left with, and the
      // dropEffect the page reads stops following the keys the user is
      // holding.
      uint32_t action = nsIDragService::DRAGDROP_ACTION_MOVE;
      if (event.IsControl()) {
        action = event.IsShift() ? nsIDragService::DRAGDROP_ACTION_LINK
                                 : nsIDragService::DRAGDROP_ACTION_COPY;
      }
      session->SetDragAction(action);
    }
  }

  // DispatchInputEvent, not DispatchEvent: the input path is the one that
  // gives the event its APZ layers id, which is what sends it to the process
  // that owns the point.
  widget->DispatchInputEvent(&event);

  // A drop and an exit end the gesture: the platform's drop target ends the
  // session at the drop (nsNativeDragTarget::Drop), and the source's drag loop
  // ends it when the release found no drop target (nsDragSession::
  // InvokeDragSessionImpl). The session is looked up again: the page may have
  // ended it during the dispatch.
  //
  // The end point is set first, as retail sets it, and it is not the same
  // point for the two:
  // - a drop: the SCREEN point of the cursor (nsNativeDragTarget::Drop,
  //   ::GetMessagePos then SetDragEndPoint, then EndDragSession), here the
  //   declared screen point of the drop (StealthDropEndPoint);
  // - no drop (the release found no drop target, or Escape): the drag loop of
  //   the source ends the session with the cursor's position converted to the
  //   client coordinates of the source window (nsDragService.cpp,
  //   InvokeDragSessionImpl: ScreenToClient, then SetDragEndPoint and
  //   EndDragSession), which is the point of the top-level widget.
  if (step.mEndsSession && dragService) {
    if (nsCOMPtr<nsIDragSession> session =
            dragService->GetCurrentSession(widget)) {
      mozilla::LayoutDeviceIntPoint end = widgetPoint;
      if (step.mEnd == mozilla::StealthDragEnd::Screen) {
        RefPtr<mozilla::dom::WindowContext> sourceTop =
            session->GetSourceTopWindowContext();
        end = mozilla::dom::StealthDropEndPoint(sourceTop, widgetPoint);
      }
      session->SetDragEndPoint(end.x.value, end.y.value);
      session->EndDragSession(true, event.mModifiers);
    }
  }
  return NS_OK;
}

#endif  // StealthJugglerInput_h
