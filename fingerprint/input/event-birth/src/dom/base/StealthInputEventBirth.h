/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_StealthInputEventBirth_h
#define mozilla_StealthInputEventBirth_h

#include <cmath>
#include <utility>

#include "mozilla/Assertions.h"
#include "mozilla/BasicEvents.h"  // WidgetEventTime
#include "mozilla/Casting.h"
#include "mozilla/MouseEvents.h"  // WidgetWheelEvent
#include "mozilla/TimeStamp.h"
#include "mozilla/dom/BrowsingContext.h"
#include "mozilla/dom/WheelEventBinding.h"
#include "nsError.h"

namespace mozilla {

/**
 * Stealthfox [B299] [B301]: the id of the page (the top-level browsing context)
 * an input event is for. Two pages of one content process are two independent
 * event streams, each with its own order of births. 0 when the caller does not
 * know the page: those events share one stream.
 */
inline uint64_t StealthPageIdOf(dom::BrowsingContext* aBrowsingContext) {
  if (!aBrowsingContext) {
    return 0;
  }
  dom::BrowsingContext* top = aBrowsingContext->Top();
  return top ? top->Id() : aBrowsingContext->Id();
}

/**
 * Stealthfox [B299] [B301]: the order of the births of ONE page, keys, mouse and
 * wheel together: a birth never goes before the previous one of the same page.
 * A birth of another page does not move it. The state is a few slots kept by
 * page id (the least recently used one is reused, so the memory is bounded
 * whatever the number of pages that came and went; a page that lost its slot
 * starts a new order, which only loosens the guard for a page that was idle).
 * The main thread only, as the births themselves.
 */
class StealthBirthOrder {
 public:
  // The birth for aPageId at aBorn, held back to the previous birth of that
  // page when it would go before it. In the parent, where the mouse, the wheel
  // and the keys of a command are born, the page is the document of the browser
  // window: the order is that of the window's input.
  static TimeStamp Keep(uint64_t aPageId, TimeStamp aBorn) {
    Slot& slot = SlotFor(aPageId);
    if (!slot.mLast.IsNull() && aBorn < slot.mLast) {
      aBorn = slot.mLast;
    }
    slot.mLast = aBorn;
    return aBorn;
  }

 private:
  struct Slot {
    uint64_t mPage = 0;
    uint64_t mUsed = 0;  // 0: never used
    TimeStamp mLast;
  };
  static constexpr size_t kSlots = 16;

  static Slot& SlotFor(uint64_t aPageId) {
    // An inline function's static: ONE instance in the whole binary, so the
    // mouse path (nsContentUtils), the wheel path and the key door
    // (nsDOMWindowUtils) share it.
    static Slot sSlots[kSlots];
    static uint64_t sClock = 0;
    Slot* oldest = &sSlots[0];
    for (Slot& slot : sSlots) {
      if (slot.mUsed && slot.mPage == aPageId) {
        slot.mUsed = ++sClock;
        return slot;
      }
      if (slot.mUsed < oldest->mUsed) {
        oldest = &slot;
      }
    }
    *oldest = Slot();
    oldest->mPage = aPageId;
    oldest->mUsed = ++sClock;
    return *oldest;
  }
};

/**
 * Stealthfox [B299] [B301]: a birth is declared as an INSTANT, aBirthMs
 * milliseconds after TimeStamp::ProcessCreation() of this process, the base of
 * ChromeUtils.now(), with which Juggler computes it. No "now" is read between
 * that computation and the stamp, so a pause between the two (a task queued, a
 * GC, a busy machine) does not move the birth. 0 and a value that is not finite
 * declare no birth.
 *
 * The birth of a key is declared in the same way and in the same process as that
 * of a mouse event, the parent (jugglerKeyBirth), and crosses to the content
 * process, which dispatches the key, as ticks of the clock (below).
 */
inline bool StealthIsBirthDeclared(double aBirthMs) {
  return std::isfinite(aBirthMs) && aBirthMs != 0;
}

/**
 * The instant of aBirthMs: never in the future, and the present when no birth
 * is declared, or when it falls before the clock starts (the conversion to
 * ticks saturates).
 */
inline TimeStamp StealthBirthInstant(double aBirthMs) {
  const TimeStamp now = TimeStamp::Now();
  if (!StealthIsBirthDeclared(aBirthMs)) {
    return now;
  }
  const TimeStamp born = TimeStamp::ProcessCreation() +
                         TimeDuration::FromMilliseconds(aBirthMs);
  return born.IsNull() || born > now ? now : born;
}

/**
 * Stealthfox [B299] [B301]: the birth of a synthesized input event: the
 * declared instant, before a page's handler runs, as a system's event has one,
 * and a page can tell: its `timeStamp` is below `performance.now()` there (born
 * at its dispatch, a synthesized one was dropped by a tracker that keeps only
 * events from the past). Never before the previous birth of the same page
 * (aPageId), key, mouse or wheel, so the times stay in order as a system's do.
 *
 * An inline function: the C++17 rule gives the state of StealthBirthOrder ONE
 * instance in the whole binary. No lock, as before. No limit on how far back a
 * birth is: a client that sent a key at its planned instant and reaches the
 * engine seconds late declares that instant.
 */
inline TimeStamp StealthInputEventBirth(double aBirthMs,
                                        uint64_t aPageId = 0) {
  return StealthBirthOrder::Keep(aPageId, StealthBirthInstant(aBirthMs));
}

/**
 * Stealthfox [B299] [B301]: born before the page sees it. Stamp aEvent with
 * the birth aBirthMs when the caller declared one. Works for the mouse and the
 * wheel event alike (the wheel as the mouse): mTimeStamp lives on their common
 * base. With no birth declared the event keeps the stamp it got at its
 * construction.
 */
inline void StealthSetInputEventBirth(WidgetEventTime& aEvent,
                                      double aBirthMs,
                                      uint64_t aPageId = 0) {
  if (StealthIsBirthDeclared(aBirthMs)) {
    aEvent.mTimeStamp = StealthInputEventBirth(aBirthMs, aPageId);
  }
}

/**
 * Stealthfox [B299] [B301]: the page of an event is found here, from what the
 * call site has at hand, so that the hook in Mozilla's file stays one line:
 * a Document (its browsing context), or a PresShell (its Document). Templates
 * on the pointer, so this header needs neither Document.h nor PresShell.h:
 * the type is complete where the hook is written.
 */
template <class Source>
inline auto StealthPageOfSource(Source* aSource, int)
    -> decltype(StealthPageIdOf(aSource->GetBrowsingContext())) {
  return aSource ? StealthPageIdOf(aSource->GetBrowsingContext()) : 0;
}

template <class Source>
inline auto StealthPageOfSource(Source* aSource, long)
    -> decltype(StealthPageOfSource(aSource->GetDocument(), 0)) {
  return aSource ? StealthPageOfSource(aSource->GetDocument(), 0) : 0;
}

template <class Source>
inline auto StealthSetInputEventBirth(WidgetEventTime& aEvent,
                                      double aBirthMs, Source* aSource)
    -> decltype(StealthPageOfSource(aSource, 0), void()) {
  StealthSetInputEventBirth(aEvent, aBirthMs,
                            StealthPageOfSource(aSource, 0));
}

/**
 * Stealthfox [B299] [B301]: the birth the caller of a Juggler door declared for
 * the one event the door is about to hand to Mozilla's synthesizer. The door
 * opens the scope around that call; the hook in the synthesizer takes the value
 * (once: an event synthesized from inside the dispatch gets none). With no
 * scope open there is no birth. The main thread only.
 */
class StealthDeclaredBirthScope {
 public:
  explicit StealthDeclaredBirthScope(double aBirthMs) : mPrevious(Current()) {
    Current() = aBirthMs;
  }
  ~StealthDeclaredBirthScope() { Current() = mPrevious; }
  StealthDeclaredBirthScope(const StealthDeclaredBirthScope&) = delete;
  StealthDeclaredBirthScope& operator=(const StealthDeclaredBirthScope&) =
      delete;

  static double Take() { return std::exchange(Current(), 0.0); }

 private:
  static double& Current() {
    static double sBirthMs = 0;
    return sBirthMs;
  }
  const double mPrevious;
};

/**
 * The wheel of SendWheelEvent: its birth, as above, and, when it is in lines, the ticks of a mouse wheel: one tick for
 * each 3 lines, the notch of Windows (WinMouseScrollHandler builds the same event), so that a page reads wheelDelta
 * -120 a notch. A wheel in pixels keeps no ticks. The hook in nsDOMWindowUtils.cpp stays one line: this overload is
 * the one a WidgetWheelEvent takes.
 */
template <class Source>
inline auto StealthSetInputEventBirth(WidgetWheelEvent& aEvent,
                                      double aBirthMs, Source* aSource)
    -> decltype(StealthPageOfSource(aSource, 0), void()) {
  StealthSetInputEventBirth(static_cast<WidgetEventTime&>(aEvent), aBirthMs,
                            StealthPageOfSource(aSource, 0));
  if (aEvent.mDeltaMode == dom::WheelEvent_Binding::DOM_DELTA_LINE) {
    aEvent.mWheelTicksX = aEvent.mDeltaX / 3;
    aEvent.mWheelTicksY = aEvent.mDeltaY / 3;
  }
}

/**
 * Stealthfox [B299] [B301]: the hooks of the two synthesizers of Mozilla,
 * nsContentUtils::SynthesizeMouseEvent and nsDOMWindowUtils::SendWheelEvent:
 * stamp the event that is about to be dispatched with the birth the door
 * declared (StealthDeclaredBirthScope), for the page of aSource (the
 * PresShell or the Document at hand). The wheel one also gives a wheel in lines
 * its ticks, with or without a birth.
 */
template <class Source>
inline void StealthSetMouseEventBirth(WidgetEventTime& aEvent,
                                      Source* aSource) {
  StealthSetInputEventBirth(aEvent, StealthDeclaredBirthScope::Take(),
                            aSource);
}

template <class Source>
inline void StealthSetWheelEventBirth(WidgetWheelEvent& aEvent,
                                      Source* aSource) {
  StealthSetInputEventBirth(aEvent, StealthDeclaredBirthScope::Take(),
                            aSource);
}

/**
 * Stealthfox [F418]: an instant as ticks of the clock, the same value in every
 * process of one browser: what IPC::ParamTraits<TimeStamp> writes when Mozilla
 * hands a TimeStamp from one process to another. The two functions
 * (StealthInputEventBirth.cpp) go through that message code, so no member of
 * TimeStamp is reached and no file of Mozilla changes.
 */
uint64_t StealthTicksOf(TimeStamp aInstant);
TimeStamp StealthInstantOfTicks(uint64_t aTicks);

/**
 * Ticks as a number of JavaScript. A double holds every integer up to 2^53 (the
 * clock of Windows, 10 MHz, passes it after 28 years of uptime, that of Linux,
 * in nanoseconds, after 104 days); above it the double that is not below the
 * ticks, so that the instant is never earlier than the one declared.
 */
inline double StealthTicksToDouble(uint64_t aTicks) {
  const double ticks = static_cast<double>(aTicks);
  // Here ticks is at least 2^53 (below, the conversion is exact), and the next
  // double of a positive one is its bits plus one: no call to the host's libm.
  return static_cast<uint64_t>(ticks) < aTicks
             ? mozilla::BitwiseCast<double>(
                   mozilla::BitwiseCast<uint64_t>(ticks) + 1)
             : ticks;
}

/**
 * Stealthfox [F418]: the birth of a key event or of an inserted text, decided
 * once, in the parent process. The door nsIDOMWindowUtils.jugglerKeyBirth() of
 * the browser window calls this when Juggler hands the command to the page, with
 * the instant declared as that of a mouse event: it joins the order of births of
 * aPageId, where the mouse and the wheel of that window are born, and returns the
 * ticks the content process stamps. 0 when none is declared.
 */
inline double StealthKeyBirthAt(double aBirthMs, uint64_t aPageId) {
  if (!StealthIsBirthDeclared(aBirthMs)) {
    return 0;
  }
  const double ticks = StealthTicksToDouble(
      StealthTicksOf(StealthInputEventBirth(aBirthMs, aPageId)));
  // The order keeps the instant the content stamps: the declared one, or the
  // next one a double can name.
  StealthBirthOrder::Keep(
      aPageId, StealthInstantOfTicks(static_cast<uint64_t>(ticks)));
  return ticks;
}

/**
 * Stealthfox [B299] [F418]: the birth of a key event in the content process,
 * for nsITextInputProcessor (chrome only; nothing is added to the web-exposed
 * KeyboardEventInit): the instant of the ticks the parent's door gave, never in
 * the future. Nothing is computed from the clock of this process. A null stamp
 * when none was declared (below 1, NaN or infinite): the event then keeps the
 * stamp it got at its construction. The parent hands the births of a page out in
 * order, so StealthBirthOrder leaves them as they are.
 */
inline TimeStamp StealthKeyBirthOrNull(double aBirthTicks,
                                       uint64_t aPageId = 0) {
  if (!std::isfinite(aBirthTicks) || aBirthTicks < 1) {
    return TimeStamp();
  }
  const TimeStamp now = TimeStamp::Now();
  return StealthBirthOrder::Keep(
      aPageId,
      aBirthTicks < StealthTicksToDouble(StealthTicksOf(now))
          ? StealthInstantOfTicks(static_cast<uint64_t>(aBirthTicks))
          : now);
}

/**
 * Stealthfox [B299]: the birth of the key that nsITextInputProcessor is
 * delivering. The caller declares the birth of the NEXT key with
 * setNextKeyBirth() (stored in the processor, mStealthKeyBirth);
 * keydown(), keyup() and commitCompositionWith() each open this scope as the
 * first statement of the method, passing the field; it takes the declared
 * birth (one use: it is cleared) and holds the birth for the duration of the
 * call. Only two release assertions of Mozilla (the argument pointer and
 * IsCallerChrome) come after the scope's opening; they read nothing of it and
 * end the process when they fail. KeydownInternal() and KeyupInternal() stamp their
 * copy of the key event through Stamp(); TextEventDispatcher copies the stamp
 * with AssignKeyEventData, and the keypress events are copies of the keydown,
 * so every key event of the call carries the birth. With no birth declared the
 * scope holds no birth and Stamp() does nothing: the event keeps the stamp of
 * its construction. The scopes nest (a restore on exit); the processor lives
 * on the main thread only, as the births of the mouse and the wheel do.
 *
 * The composition of commitCompositionWith() is born with its key: the call of
 * TextEventDispatcher::CommitComposition() in TextInputProcessor.cpp is given
 * StealthEventTime(), which Firefox copies to compositionstart, compositionupdate and
 * compositionend. beforeinput and input keep the time of their delivery, as an
 * editor's input event does for a key.
 */
class StealthKeyBirthScope {
 public:
  // aBirth: what setNextKeyBirth() declared for the next key, any struct
  // with mBirthTicks and mPageId (the page the key is for; Juggler gives it).
  // It is taken once: cleared here.
  template <class Birth>
  explicit StealthKeyBirthScope(Birth& aBirth)
      : mBorn(StealthKeyBirthOrNull(aBirth.mBirthTicks, aBirth.mPageId)),
        mPrevious(Current()) {
    Current() = mBorn.mTimeStamp.IsNull() ? nullptr : &mBorn;
    aBirth.mBirthTicks = 0;
    aBirth.mPageId = 0;
  }
  ~StealthKeyBirthScope() { Current() = mPrevious; }
  StealthKeyBirthScope(const StealthKeyBirthScope&) = delete;
  StealthKeyBirthScope& operator=(const StealthKeyBirthScope&) = delete;

  static void Stamp(WidgetEventTime& aEvent) {
    if (Current()) {
      aEvent.mTimeStamp = Current()->mTimeStamp;
    }
  }

  // The birth of the call in progress, or null when it has none.
  static const WidgetEventTime* StealthEventTime() { return Current(); }

 private:
  static const WidgetEventTime*& Current() {
    static const WidgetEventTime* sBorn = nullptr;
    return sBorn;
  }
  WidgetEventTime mBorn;
  const WidgetEventTime* mPrevious;
};

/**
 * Stealthfox [B299]: nsITextInputProcessor.setNextKeyBirth(). Chrome only (as
 * the rest of the interface); stores the birth of the next key in the
 * processor's field, to be taken by the scope above.
 */
template <class Birth>
inline nsresult StealthSetNextKeyBirth(Birth& aField, double aBirthTicks,
                                       uint64_t aPageId, bool aIsCallerChrome) {
  MOZ_RELEASE_ASSERT(aIsCallerChrome);
  aField.mBirthTicks = aBirthTicks;
  aField.mPageId = aPageId;
  return NS_OK;
}

/**
 * Stealthfox [B299]: what setNextKeyBirth() declares for the next key. The
 * processor's header (a Mozilla file with a budget of one line) holds an
 * anonymous struct of this shape as its member mStealthKeyBirth, declared
 * where the member is, without an include. A gtest holds the two to the same
 * shape (StealthKeyBirthScope.TheMemberOfTheProcessorHasTheShapeOfTheDeclaration).
 */
struct StealthKeyBirth {
  double mBirthTicks = 0;
  uint64_t mPageId = 0;
};

}  // namespace mozilla

#endif  // mozilla_StealthInputEventBirth_h
