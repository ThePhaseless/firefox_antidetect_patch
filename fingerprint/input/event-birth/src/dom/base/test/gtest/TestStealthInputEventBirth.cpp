/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The properties of the synthesized input event birth ([B299] [B301]) and of
// the Juggler id that rides on a synthesized mouse event ([B217]), the flag a Juggler event does not carry on the
// asynchronous route (APZ).

#include <cmath>
#include <limits>
#include <type_traits>

#include "StealthInputEventBirth.h"
#include "StealthJugglerEventId.h"
#include "gtest/gtest.h"
#include "mozilla/BasicEvents.h"
#include "mozilla/MouseEvents.h"
#include "mozilla/RefPtr.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/TextEvents.h"
#include "mozilla/TextInputProcessor.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/dom/ScriptSettings.h"
#include "nsThreadUtils.h"
#include "xpcpublic.h"

using namespace mozilla;

// The declaration of a birth: an instant, in ms after the creation of this process (the base of ChromeUtils.now()).
namespace {
double BirthAgo(double aMs) { return (TimeStamp::Now() - TimeStamp::ProcessCreation()).ToMilliseconds() - aMs; }
TimeStamp InstantOf(double aBirthMs) { return TimeStamp::ProcessCreation() + TimeDuration::FromMilliseconds(aBirthMs); }

// What crosses from the parent to the content process for a key: the ticks the door of the window
// (jugglerKeyBirth, F418) gives for a declared instant. And the instant those ticks name.
double TicksOf(double aBirthMs, uint64_t aPageId = 0) { return StealthKeyBirthAt(aBirthMs, aPageId); }
TimeStamp InstantOfDoor(double aTicks) { return StealthInstantOfTicks(static_cast<uint64_t>(aTicks)); }

// The pause of a busy machine: a task queued 50 ms later, run by the same event loop that would run it in the product.
void PauseOf50Ms() {
  bool done = false;
  MOZ_ALWAYS_SUCCEEDS(NS_DelayedDispatchToCurrentThread(
      NS_NewRunnableFunction("StealthInputEventBirth::Pause", [&done] { done = true; }), 50));
  MOZ_ALWAYS_TRUE(SpinEventLoopUntil("StealthInputEventBirth::Pause"_ns, [&done] { return done; }));
}
}  // namespace

TEST(StealthInputEventBirth, NoLatencyKeepsTheConstructionStamp)
{
  WidgetEventTime event;
  const TimeStamp before = event.mTimeStamp;
  StealthSetInputEventBirth(event, 0);
  EXPECT_TRUE(event.mTimeStamp == before);
  StealthSetInputEventBirth(event, std::numeric_limits<double>::infinity());
  EXPECT_TRUE(event.mTimeStamp == before);
  StealthSetInputEventBirth(event, std::numeric_limits<double>::quiet_NaN());
  EXPECT_TRUE(event.mTimeStamp == before);
}

TEST(StealthInputEventBirth, BirthIsInThePastAndNotBeforeTheLatency)
{
  WidgetEventTime event;
  const double birth = BirthAgo(20);
  StealthSetInputEventBirth(event, birth, 361);  // a page of its own: no earlier birth holds it back
  EXPECT_TRUE(event.mTimeStamp <= TimeStamp::Now());
  EXPECT_TRUE(event.mTimeStamp == InstantOf(birth));
}

TEST(StealthInputEventBirth, NeverPastThePreviousBirth)
{
  // A short latency, then a long one: the second would be born before the
  // first, so it takes the first's birth.
  WidgetEventTime first, second;
  StealthSetInputEventBirth(first, BirthAgo(10));
  StealthSetInputEventBirth(second, BirthAgo(5000));
  EXPECT_TRUE(second.mTimeStamp == first.mTimeStamp);

  // Whatever the latencies, the births never go back.
  TimeStamp last = second.mTimeStamp;
  for (double latency : {30.0, 2.0, 400.0, 1.0, 90.0, 7.0}) {
    WidgetEventTime event;
    StealthSetInputEventBirth(event, BirthAgo(latency));
    EXPECT_TRUE(event.mTimeStamp >= last);
    last = event.mTimeStamp;
  }
}

// The born-in-the-past time of a key ([B299]): nsITextInputProcessor stamps its copy of the key event with
// StealthKeyBirthOrNull(ticks) before TextEventDispatcher copies it again with AssignKeyEventData. The
// processor itself needs a window and a widget, which a gtest has none of; what these tests hold is the two pieces
// it is made of: the birth the latency gives, and a stamp that the copies of a WidgetKeyboardEvent keep.
TEST(StealthInputEventBirth, KeyNoLatencyIsNoBirth)
{
  EXPECT_TRUE(StealthKeyBirthOrNull(TicksOf(0)).IsNull());
  EXPECT_TRUE(StealthKeyBirthOrNull(TicksOf(std::numeric_limits<double>::quiet_NaN())).IsNull());
  // an infinite value is no birth (it is not an instant); one before the process was created is one (it is an instant)
  EXPECT_TRUE(StealthKeyBirthOrNull(TicksOf(std::numeric_limits<double>::infinity())).IsNull());
  EXPECT_TRUE(StealthKeyBirthOrNull(TicksOf(-5, 999), 999) == InstantOf(-5));
  // and the content process makes no birth out of a value that is no tick
  EXPECT_TRUE(StealthKeyBirthOrNull(0).IsNull());
  EXPECT_TRUE(StealthKeyBirthOrNull(0.5).IsNull());
  EXPECT_TRUE(StealthKeyBirthOrNull(std::numeric_limits<double>::quiet_NaN()).IsNull());
  EXPECT_TRUE(StealthKeyBirthOrNull(std::numeric_limits<double>::infinity()).IsNull());
}

TEST(StealthInputEventBirth, KeyLatencyIsBornInThePast)
{
  const double birth = BirthAgo(35);
  const TimeStamp born = StealthKeyBirthOrNull(TicksOf(birth, 362), 362);
  ASSERT_FALSE(born.IsNull());
  EXPECT_TRUE(born <= TimeStamp::Now());
  EXPECT_TRUE(born == InstantOf(birth));
}

TEST(StealthInputEventBirth, TheStampOfAKeyEventSurvivesTheCopiesOfTheProcessor)
{
  // KeydownInternal copies the event and stamps the copy; TextEventDispatcher builds the event that is dispatched with
  // AssignKeyEventData (and the keypress is a copy of the copy). The stamp must come through all of them.
  WidgetKeyboardEvent original(true, eKeyDown, nullptr);
  const TimeStamp born = original.mTimeStamp - TimeDuration::FromMilliseconds(50);

  WidgetKeyboardEvent copy(original);
  copy.mTimeStamp = born;

  WidgetKeyboardEvent dispatched(true, eKeyDown, nullptr);
  dispatched.AssignKeyEventData(copy, false);
  EXPECT_TRUE(dispatched.mTimeStamp == born);

  WidgetKeyboardEvent keypress(copy);
  keypress.mMessage = eKeyPress;
  EXPECT_TRUE(keypress.mTimeStamp == born);

  // the original was not touched: the processor never modifies the event it is given
  EXPECT_TRUE(original.mTimeStamp != born);
}

TEST(StealthInputEventBirth, KeysAndMouseShareTheOrderOfBirths)
{
  // a key born after a mouse event keeps the order of the system: never before the previous birth, of either kind
  WidgetEventTime mouse;
  StealthSetInputEventBirth(mouse, BirthAgo(5));
  const TimeStamp key = StealthKeyBirthOrNull(TicksOf(BirthAgo(4000)));
  ASSERT_FALSE(key.IsNull());
  EXPECT_TRUE(key >= mouse.mTimeStamp);
}

// The wheel: in lines it is the notch of a mouse wheel, 3 lines a tick, which is what a page reads as wheelDelta 120;
// in pixels it carries no tick. The same door Mozilla's SendWheelEvent takes.
TEST(StealthInputEventBirth, AWheelInLinesCarriesTheTicksOfAMouseWheel)
{
  struct NoPage {
    dom::BrowsingContext* GetBrowsingContext() { return nullptr; }
  } source;

  WidgetWheelEvent notch(true, eWheel, nullptr);
  notch.mDeltaMode = dom::WheelEvent_Binding::DOM_DELTA_LINE;
  notch.mDeltaY = 3;
  StealthSetInputEventBirth(notch, 0, &source);
  EXPECT_EQ(notch.mWheelTicksY, 1);
  EXPECT_EQ(notch.mWheelTicksX, 0);

  WidgetWheelEvent back(true, eWheel, nullptr);
  back.mDeltaMode = dom::WheelEvent_Binding::DOM_DELTA_LINE;
  back.mDeltaX = -3;
  StealthSetInputEventBirth(back, 0, &source);
  EXPECT_EQ(back.mWheelTicksX, -1);

  WidgetWheelEvent pixels(true, eWheel, nullptr);
  pixels.mDeltaMode = dom::WheelEvent_Binding::DOM_DELTA_PIXEL;
  pixels.mDeltaY = 120;
  StealthSetInputEventBirth(pixels, 0, &source);
  EXPECT_EQ(pixels.mWheelTicksY, 0);
}

TEST(StealthJugglerEventId, TravelsOnTheMouseEvent)
{
  WidgetMouseEvent event(true, eMouseDown, nullptr, WidgetMouseEvent::eReal);
  EXPECT_EQ(event.mJugglerEventId, 0u);
  const StealthJugglerIdScope id(7);
  StealthSetJugglerId(event);
  EXPECT_EQ(event.mJugglerEventId, 7u);
  // the id names one event: the next one made inside the same call has none
  WidgetMouseEvent next(true, eMouseDown, nullptr, WidgetMouseEvent::eReal);
  StealthSetJugglerId(next);
  EXPECT_EQ(next.mJugglerEventId, 0u);
}

// The asynchronous (APZ) route marks an event "async synthesized for tests", and nsBaseDragService then sends a drag
// started on it to the native drag loop. A Juggler event (it has an id) must come out of the route without the flag; every
// other event keeps what the route gave it.
TEST(StealthJugglerEventId, ADragStartedByAJugglerEventIsNotAsyncSynthesized)
{
  WidgetMouseEvent juggler(true, eMouseDown, nullptr, WidgetMouseEvent::eReal);
  const StealthJugglerIdScope id(7);
  StealthSetJugglerId(juggler);
  juggler.mFlags.mIsSynthesizedForTests = true;
  juggler.mFlags.mIsAsyncSynthesizedForTests = true;
  StealthJugglerNotAsyncSynthesized(juggler);
  EXPECT_FALSE(juggler.mFlags.mIsAsyncSynthesizedForTests);
  // still a synthesized event: the drag session of the content process stays its own (no native loop)
  EXPECT_TRUE(juggler.mFlags.mIsSynthesizedForTests);
}

TEST(StealthJugglerEventId, AnEventWithNoIdKeepsTheFlagOfTheRoute)
{
  WidgetMouseEvent other(true, eMouseDown, nullptr, WidgetMouseEvent::eReal);
  EXPECT_EQ(other.mJugglerEventId, 0u);
  other.mFlags.mIsSynthesizedForTests = true;
  other.mFlags.mIsAsyncSynthesizedForTests = true;
  StealthJugglerNotAsyncSynthesized(other);
  EXPECT_TRUE(other.mFlags.mIsAsyncSynthesizedForTests);
  EXPECT_TRUE(other.mFlags.mIsSynthesizedForTests);
}

// The scope that nsITextInputProcessor opens around keydown(), keyup() and commitCompositionWith() ([B299]): the latency
// declared with setNextKeyBirth() is taken once, and the key events stamped inside the scope are born in the past.
TEST(StealthKeyBirthScope, NothingDeclaredStampsNothing)
{
  StealthKeyBirth declared;
  StealthKeyBirthScope scope(declared);
  WidgetKeyboardEvent event(true, eKeyDown, nullptr);
  const TimeStamp before = event.mTimeStamp;
  StealthKeyBirthScope::Stamp(event);
  EXPECT_TRUE(event.mTimeStamp == before);
}

TEST(StealthKeyBirthScope, OutsideAScopeStampsNothing)
{
  WidgetKeyboardEvent event(true, eKeyDown, nullptr);
  const TimeStamp before = event.mTimeStamp;
  StealthKeyBirthScope::Stamp(event);
  EXPECT_TRUE(event.mTimeStamp == before);
}

TEST(StealthKeyBirthScope, ADeclaredLatencyIsTakenOnceAndStampsTheEventsInside)
{
  const double birth = BirthAgo(60);
  StealthKeyBirth declared{TicksOf(birth, 363), 363};
  WidgetKeyboardEvent down(true, eKeyDown, nullptr);
  WidgetKeyboardEvent up(true, eKeyUp, nullptr);
  const TimeStamp now = down.mTimeStamp;
  {
    StealthKeyBirthScope scope(declared);
    EXPECT_EQ(declared.mBirthTicks, 0.0);  // used once: the next key declares its own
    StealthKeyBirthScope::Stamp(down);
    StealthKeyBirthScope::Stamp(up);
  }
  EXPECT_TRUE(down.mTimeStamp < now);
  EXPECT_TRUE(down.mTimeStamp == InstantOf(birth));
  // both events of the call carry the one birth
  EXPECT_TRUE(up.mTimeStamp == down.mTimeStamp);

  // the scope is closed: nothing is stamped any more, and a second scope with nothing declared stamps nothing
  WidgetKeyboardEvent after(true, eKeyDown, nullptr);
  const TimeStamp stamp = after.mTimeStamp;
  {
    StealthKeyBirthScope scope(declared);
    StealthKeyBirthScope::Stamp(after);
  }
  EXPECT_TRUE(after.mTimeStamp == stamp);
}

TEST(StealthKeyBirthScope, AScopeThatEndsRestoresTheOneAround)
{
  StealthKeyBirth outer{TicksOf(BirthAgo(80)), 0}, inner;
  StealthKeyBirthScope scope(outer);
  WidgetKeyboardEvent first(true, eKeyDown, nullptr);
  StealthKeyBirthScope::Stamp(first);
  {
    StealthKeyBirthScope nested(inner);  // nothing declared inside: no birth inside
    WidgetKeyboardEvent plain(true, eKeyDown, nullptr);
    const TimeStamp stamp = plain.mTimeStamp;
    StealthKeyBirthScope::Stamp(plain);
    EXPECT_TRUE(plain.mTimeStamp == stamp);
  }
  WidgetKeyboardEvent second(true, eKeyDown, nullptr);
  StealthKeyBirthScope::Stamp(second);
  EXPECT_TRUE(second.mTimeStamp == first.mTimeStamp);
}

// What an inserted text's composition is committed with: the birth of the call in
// progress, or nothing, and then the processor stamps as it always did.
TEST(StealthKeyBirthScope, TheEventTimeIsNullWithoutABirthAndTheBirthInsideAScope)
{
  EXPECT_EQ(StealthKeyBirthScope::StealthEventTime(), nullptr);
  StealthKeyBirth none;
  {
    StealthKeyBirthScope scope(none);
    EXPECT_EQ(StealthKeyBirthScope::StealthEventTime(), nullptr);
  }
  StealthKeyBirth declared{TicksOf(BirthAgo(80)), 0};
  {
    StealthKeyBirthScope scope(declared);
    const WidgetEventTime* born = StealthKeyBirthScope::StealthEventTime();
    ASSERT_NE(born, nullptr);
    WidgetKeyboardEvent key(true, eKeyDown, nullptr);
    StealthKeyBirthScope::Stamp(key);
    EXPECT_TRUE(born->mTimeStamp == key.mTimeStamp);
    StealthKeyBirth inner;
    StealthKeyBirthScope nested(inner);
    EXPECT_EQ(StealthKeyBirthScope::StealthEventTime(), nullptr);
  }
  EXPECT_EQ(StealthKeyBirthScope::StealthEventTime(), nullptr);
}

// The cap on a key's latency is gone ([B299]): a client that sends a key at its planned instant and reaches the engine
// seconds late declares those seconds, and the key is born that far back.
TEST(StealthKeyBirthScope, ALatencyOfSecondsIsHonouredWithNoCap)
{
  const double birth = BirthAgo(1728);
  StealthKeyBirth declared{TicksOf(birth, 201), 201};
  WidgetKeyboardEvent event(true, eKeyDown, nullptr);
  {
    StealthKeyBirthScope scope(declared);
    StealthKeyBirthScope::Stamp(event);
  }
  EXPECT_TRUE(event.mTimeStamp <= TimeStamp::Now() - TimeDuration::FromMilliseconds(1728));
  EXPECT_TRUE(event.mTimeStamp == InstantOf(birth));

  // what used to be past the cap (an hour) is a birth too, never null and never in the future
  const TimeStamp long_ago = StealthKeyBirthOrNull(TicksOf(BirthAgo(7200000), 202), 202);
  ASSERT_FALSE(long_ago.IsNull());
  EXPECT_TRUE(long_ago <= TimeStamp::Now());
}

// One page is one stream: a birth of a page does not move the births of another page of the same process.
TEST(StealthBirthOrder, TwoPagesAreTwoIndependentStreams)
{
  const TimeStamp first = StealthInputEventBirth(BirthAgo(10), 301);
  // another page, a latency of two seconds: on the old process-wide order it was held back to `first`
  const TimeStamp other = StealthInputEventBirth(BirthAgo(2000), 302);
  EXPECT_TRUE(other < first);
  EXPECT_TRUE(other <= TimeStamp::Now() - TimeDuration::FromMilliseconds(1999));
  // the first page is not moved by the second, and the second keeps its own order
  const TimeStamp again = StealthInputEventBirth(BirthAgo(3000), 301);
  EXPECT_TRUE(again == first);
  const TimeStamp otherAgain = StealthInputEventBirth(BirthAgo(1990), 302);
  EXPECT_TRUE(otherAgain >= other);
  EXPECT_TRUE(otherAgain < first);
}

// Keys, mouse and wheel of one page are one stream: in whatever order they come and with whatever latencies, the
// births of the page never go back.
TEST(StealthBirthOrder, KeysMouseAndWheelOfOnePageNeverGoBack)
{
  TimeStamp last;
  for (double latency : {40.0, 900.0, 5.0, 1700.0, 3.0, 250.0, 60.0, 2500.0}) {
    TimeStamp born;
    if (static_cast<int>(latency) % 3 == 0) {
      WidgetEventTime mouse;
      StealthSetInputEventBirth(mouse, BirthAgo(latency), 311);
      born = mouse.mTimeStamp;
    } else {
      StealthKeyBirth declared{TicksOf(BirthAgo(latency), 311), 311};
      WidgetKeyboardEvent key(true, eKeyDown, nullptr);
      {
        StealthKeyBirthScope scope(declared);
        StealthKeyBirthScope::Stamp(key);
      }
      born = key.mTimeStamp;
    }
    if (!last.IsNull()) {
      EXPECT_TRUE(born >= last);
    }
    last = born;
  }
}

// A key of one page does not hold back the mouse of another page (on the old order a key shared the birth of the
// mouse of every page of the process).
TEST(StealthBirthOrder, AKeyOfOnePageDoesNotMoveTheMouseOfAnother)
{
  StealthKeyBirth declared{TicksOf(BirthAgo(5), 321), 321};
  WidgetKeyboardEvent key(true, eKeyDown, nullptr);
  {
    StealthKeyBirthScope scope(declared);
    StealthKeyBirthScope::Stamp(key);
  }
  WidgetEventTime mouse;
  StealthSetInputEventBirth(mouse, BirthAgo(2500), 322);
  EXPECT_TRUE(mouse.mTimeStamp < key.mTimeStamp);
  EXPECT_TRUE(mouse.mTimeStamp <= TimeStamp::Now() - TimeDuration::FromMilliseconds(2499));
}

// The memory is bounded by a few slots: many pages that came and went leave a birth in the past for each, and the one
// that is used again keeps its order.
TEST(StealthBirthOrder, ManyPagesStayBoundedAndInThePast)
{
  for (uint64_t page = 400; page < 600; ++page) {
    const TimeStamp born = StealthInputEventBirth(BirthAgo(15), page);
    EXPECT_TRUE(born <= TimeStamp::Now());
  }
  const TimeStamp a = StealthInputEventBirth(BirthAgo(8), 700);
  const TimeStamp b = StealthInputEventBirth(BirthAgo(900), 700);
  EXPECT_TRUE(b == a);
}

// A latency declared with setNextKeyBirth() and never followed by a key (the caller threw) is taken back by
// setNextKeyBirth(0) of its finally: the next key is not born in the past. The processor itself is not driven
// here (it needs a window and a widget), so this is the field and the scope it feeds.
TEST(StealthKeyBirthScope, ALatencyWithNoKeyThenZeroGivesNoBirthToTheNextKey)
{
  StealthKeyBirth field;
  ASSERT_EQ(StealthSetNextKeyBirth(field, 60, 0, true), NS_OK);
  EXPECT_EQ(field.mBirthTicks, 60.0);
  // no key call follows; the caller takes the latency back
  ASSERT_EQ(StealthSetNextKeyBirth(field, 0, 0, true), NS_OK);
  EXPECT_EQ(field.mBirthTicks, 0.0);

  WidgetKeyboardEvent event(true, eKeyDown, nullptr);
  const TimeStamp before = event.mTimeStamp;
  {
    StealthKeyBirthScope scope(field);  // what keydown() opens
    StealthKeyBirthScope::Stamp(event);
  }
  EXPECT_TRUE(event.mTimeStamp == before);
}

TEST(StealthKeyBirthScope, TheScopeTakesTheLatencyEvenWhenTheCallEndsEarly)
{
  // the scope zeroes the field when it opens, before anything of the call can fail
  StealthKeyBirth field{45, 9};
  { StealthKeyBirthScope scope(field); }
  EXPECT_EQ(field.mBirthTicks, 0.0);
  EXPECT_EQ(field.mPageId, 0u);
}

// The key path with two pages: what setNextKeyBirth() declares (the latency and the page Juggler names) is one
// stream per page, as the mouse and the wheel are.
TEST(StealthKeyBirthScope, TwoPagesAreTwoStreamsThroughTheKeyPath)
{
  WidgetKeyboardEvent first(true, eKeyDown, nullptr), other(true, eKeyDown, nullptr), again(true, eKeyDown, nullptr);
  StealthKeyBirth a{TicksOf(BirthAgo(10), 331), 331};
  {
    StealthKeyBirthScope scope(a);
    StealthKeyBirthScope::Stamp(first);
  }
  EXPECT_EQ(a.mPageId, 0u);  // taken once, the page with it
  StealthKeyBirth b{TicksOf(BirthAgo(2000), 332), 332};
  {
    StealthKeyBirthScope scope(b);
    StealthKeyBirthScope::Stamp(other);
  }
  // on one stream the 2 s birth would have been held back to the 10 ms one
  EXPECT_TRUE(other.mTimeStamp < first.mTimeStamp);
  EXPECT_TRUE(other.mTimeStamp <= TimeStamp::Now() - TimeDuration::FromMilliseconds(1999));
  // and within a page the births never go back
  StealthKeyBirth c{TicksOf(BirthAgo(3000), 331), 331};
  {
    StealthKeyBirthScope scope(c);
    StealthKeyBirthScope::Stamp(again);
  }
  EXPECT_TRUE(again.mTimeStamp == first.mTimeStamp);
}

// The page of a mouse or a wheel event is found from the document or the PresShell the hook has at hand: its browsing
// context, none known is the stream of no page.
namespace {
struct FakeDocument {
  dom::BrowsingContext* GetBrowsingContext() { return nullptr; }
};
struct FakePresShell {
  FakeDocument* GetDocument() { return mDocument; }
  FakeDocument* mDocument = nullptr;
};
}  // namespace

TEST(StealthInputEventBirth, ThePageIsFoundFromTheDocumentOrThePresShellAtHand)
{
  FakeDocument document;
  FakePresShell shell;
  shell.mDocument = &document;
  EXPECT_EQ(StealthPageOfSource(&document, 0), 0u);
  EXPECT_EQ(StealthPageOfSource(&shell, 0), 0u);
  FakePresShell none;
  EXPECT_EQ(StealthPageOfSource(&none, 0), 0u);
  // the overloads of the hooks run, and the births of the stream of no page do not go back
  WidgetEventTime fromDocument, fromShell;
  StealthSetInputEventBirth(fromDocument, BirthAgo(5), &document);
  StealthSetInputEventBirth(fromShell, BirthAgo(4000), &shell);
  EXPECT_TRUE(fromShell.mTimeStamp >= fromDocument.mTimeStamp);
}

// The hook of the mouse path takes the latency the door declared ([B299] [B301]): a mouse event is stamped with it
// once, and an event with no latency declared keeps the stamp of its construction.
TEST(StealthInputEventBirth, TheMouseHookTakesTheDeclaredLatencyAndStampsTheEvent)
{
  FakeDocument document;
  FakePresShell shell;
  shell.mDocument = &document;

  WidgetEventTime none;
  const TimeStamp before = none.mTimeStamp;
  StealthSetMouseEventBirth(none, &shell);
  EXPECT_TRUE(none.mTimeStamp == before);  // the negative control: no latency declared, nothing stamped

  // The fake document has no browsing context, so this is the stream of page 0, which the tests before stamped a few
  // milliseconds ago: its births never go back, and a birth 45 ms in the past would be held to theirs. A fake cannot
  // give a page of its own (StealthPageIdOf takes a real dom::BrowsingContext), so page 0 is given a new order the way
  // the order says it gets one: 16 other pages (the slots) take every slot, and the page that lost its slot starts anew.
  for (uint64_t page = 900001; page <= 900016; ++page) {
    StealthInputEventBirth(BirthAgo(1), page);
  }
  WidgetEventTime declared;
  const double instant = BirthAgo(45);
  const StealthDeclaredBirthScope birth(instant);
  StealthSetMouseEventBirth(declared, &shell);
  EXPECT_TRUE(declared.mTimeStamp <= TimeStamp::Now() - TimeDuration::FromMilliseconds(44));
  EXPECT_TRUE(declared.mTimeStamp == InstantOf(instant));
  // the latency is for one event: the next one inside the same call gets none
  WidgetEventTime next;
  const TimeStamp built = next.mTimeStamp;
  StealthSetMouseEventBirth(next, &shell);
  EXPECT_TRUE(next.mTimeStamp == built);
}

// A real nsITextInputProcessor ([B299]): the field its hooks pass to the scope is private, so the test reaches it by the
// explicit-instantiation access (a member pointer named in an explicit instantiation is not access-checked); the field
// is read where the hooks of TextInputProcessor.cpp read it.
namespace {
auto& StealthTipBirthField(TextInputProcessor&);
template <auto Member>
struct StealthTipBirthAccess {
  friend auto& StealthTipBirthField(TextInputProcessor& aTip) { return aTip.*Member; }
};
template struct StealthTipBirthAccess<&TextInputProcessor::mStealthKeyBirth>;
}  // namespace

TEST(StealthKeyBirthScope, TheMemberOfTheProcessorHasTheShapeOfTheDeclaration)
{
  RefPtr<TextInputProcessor> tip = new TextInputProcessor();
  auto& field = StealthTipBirthField(*tip);
  // the anonymous struct of the header (kept free of an include) and StealthKeyBirth must not drift apart: the scope
  // takes any struct with these two members, so a rename or a change of type fails here at compile time
  static_assert(std::is_same_v<decltype(field.mBirthTicks), double>);
  static_assert(std::is_same_v<decltype(field.mPageId), uint64_t>);
  static_assert(sizeof(field) == sizeof(StealthKeyBirth));
  static_assert(std::is_standard_layout_v<std::remove_reference_t<decltype(field)>>);
  EXPECT_EQ(field.mBirthTicks, 0.0);
  EXPECT_EQ(field.mPageId, 0u);
}

TEST(StealthKeyBirthScope, SetNextKeyBirthOfARealProcessorDeclaresTheNextKeyAndTheScopeTakesIt)
{
  dom::AutoJSAPI jsapi;
  ASSERT_TRUE(jsapi.Init(xpc::PrivilegedJunkScope()));  // a chrome caller, as setNextKeyBirth asks
  RefPtr<TextInputProcessor> tip = new TextInputProcessor();
  auto& field = StealthTipBirthField(*tip);

  const double birth = BirthAgo(60);
  const double declared = TicksOf(birth, 341);
  ASSERT_EQ(tip->SetNextKeyBirth(declared, 341), NS_OK);
  EXPECT_EQ(field.mBirthTicks, declared);
  EXPECT_EQ(field.mPageId, 341u);

  WidgetKeyboardEvent event(true, eKeyDown, nullptr);
  const TimeStamp now = event.mTimeStamp;
  {
    StealthKeyBirthScope scope(field);  // what keydown(), keyup() and commitCompositionWith() open
    EXPECT_EQ(field.mBirthTicks, 0.0);     // the member is cleared: the next key declares its own
    EXPECT_EQ(field.mPageId, 0u);
    StealthKeyBirthScope::Stamp(event);
  }
  EXPECT_TRUE(event.mTimeStamp < now);
  EXPECT_TRUE(event.mTimeStamp == InstantOf(birth));

  // the negative control: nothing declared (or taken back with 0) is no birth
  ASSERT_EQ(tip->SetNextKeyBirth(TicksOf(BirthAgo(60), 341), 341), NS_OK);
  ASSERT_EQ(tip->SetNextKeyBirth(0, 0), NS_OK);
  WidgetKeyboardEvent plain(true, eKeyDown, nullptr);
  const TimeStamp stamp = plain.mTimeStamp;
  {
    StealthKeyBirthScope scope(field);
    StealthKeyBirthScope::Stamp(plain);
  }
  EXPECT_TRUE(plain.mTimeStamp == stamp);
}

// The birth is an instant: whatever happens between the declaration and the stamp (a task queued, a GC, a busy
// machine) does not move it. Declared as a distance from "now", it moved forward by that pause.
TEST(StealthInputEventBirth, APauseBeforeTheStampOfAKeyDoesNotMoveItsBirth)
{
  dom::AutoJSAPI jsapi;
  ASSERT_TRUE(jsapi.Init(xpc::PrivilegedJunkScope()));
  RefPtr<TextInputProcessor> tip = new TextInputProcessor();
  auto& field = StealthTipBirthField(*tip);
  const double birth = BirthAgo(20);
  ASSERT_EQ(tip->SetNextKeyBirth(TicksOf(birth, 351), 351), NS_OK);
  PauseOf50Ms();
  WidgetKeyboardEvent event(true, eKeyDown, nullptr);
  {
    StealthKeyBirthScope scope(field);
    StealthKeyBirthScope::Stamp(event);
  }
  EXPECT_TRUE(event.mTimeStamp == InstantOf(birth));
}

TEST(StealthInputEventBirth, APauseBeforeTheHookOfTheMouseDoesNotMoveItsBirth)
{
  FakeDocument document;
  // a new order for the stream of page 0, which the tests before stamped
  for (uint64_t page = 900101; page <= 900116; ++page) {
    StealthInputEventBirth(BirthAgo(1), page);
  }
  const double birth = BirthAgo(20);
  const StealthDeclaredBirthScope declared(birth);
  PauseOf50Ms();
  WidgetEventTime event;
  StealthSetMouseEventBirth(event, &document);
  EXPECT_TRUE(event.mTimeStamp == InstantOf(birth));
}

TEST(StealthInputEventBirth, ABirthInTheFutureOrNotFiniteIsThePresent)
{
  for (double birth : {BirthAgo(-5000), std::numeric_limits<double>::quiet_NaN(),
                       std::numeric_limits<double>::infinity()}) {
    const TimeStamp before = TimeStamp::Now();
    const TimeStamp born = StealthInputEventBirth(birth, 352);
    EXPECT_TRUE(born >= before);
    EXPECT_TRUE(born <= TimeStamp::Now());
  }
}

// F418: the birth of a key is decided once, in the parent, where the mouse and the wheel of the window are born, and
// crosses to the content process as ticks of the clock. A latency is drawn for every event: decided in two processes,
// a key could be born before the click that came before it.
TEST(StealthKeyBirthDoor, TicksGoAndComeBackAndAreNeverEarlier)
{
  const TimeStamp born = InstantOf(BirthAgo(12));
  EXPECT_TRUE(StealthInstantOfTicks(StealthTicksOf(born)) == born);
  EXPECT_TRUE(StealthInstantOfTicks(static_cast<uint64_t>(StealthTicksToDouble(StealthTicksOf(born)))) == born);
  // above 2^53 a number of JavaScript skips integers: the next one, never the one below
  const uint64_t exact = uint64_t(1) << 53;
  EXPECT_EQ(StealthTicksToDouble(exact), 9007199254740992.0);
  EXPECT_EQ(StealthTicksToDouble(exact + 1), 9007199254740994.0);
  for (uint64_t ticks :
       {exact + 1, exact + 3, exact * 2 + 1, exact * 64 + 33}) {
    EXPECT_EQ(StealthTicksOf(StealthInstantOfTicks(ticks)), ticks);
    const double n = StealthTicksToDouble(ticks);
    EXPECT_GE(static_cast<uint64_t>(n), ticks);
    EXPECT_LT(static_cast<uint64_t>(std::nextafter(n, 0.0)), ticks);
  }
  // and it is the very number the maths library names as the next one
  for (uint64_t ticks :
       {exact + 1, (uint64_t(1) << 60) + 1, (uint64_t(1) << 63) + 1}) {
    EXPECT_EQ(StealthTicksToDouble(ticks),
              std::nextafter(static_cast<double>(ticks),
                             std::numeric_limits<double>::infinity()));
  }
}

TEST(StealthKeyBirthDoor, AKeyAndTheMouseOfOneWindowNeverGoBackEitherWay)
{
  WidgetEventTime mouse;
  StealthSetInputEventBirth(mouse, BirthAgo(5), 371);
  // a longer latency drawn for the key than for the click before it
  const double key = TicksOf(BirthAgo(4000), 371);
  EXPECT_TRUE(InstantOfDoor(key) >= mouse.mTimeStamp);
  // and for the click after a key
  const double next = TicksOf(BirthAgo(1), 371);
  WidgetEventTime after;
  StealthSetInputEventBirth(after, BirthAgo(4000), 371);
  EXPECT_TRUE(after.mTimeStamp >= InstantOfDoor(next));
}

TEST(StealthKeyBirthDoor, AnotherWindowDoesNotMoveTheKey)
{
  WidgetEventTime mouse;
  StealthSetInputEventBirth(mouse, BirthAgo(5), 372);
  EXPECT_TRUE(InstantOfDoor(TicksOf(BirthAgo(2500), 373)) < mouse.mTimeStamp);
}

TEST(StealthKeyBirthDoor, NothingDeclaredIsZeroAndLeavesTheOrder)
{
  TicksOf(BirthAgo(3000), 374);
  EXPECT_EQ(TicksOf(0, 374), 0.0);
  EXPECT_EQ(TicksOf(std::numeric_limits<double>::quiet_NaN(), 374), 0.0);
  EXPECT_EQ(TicksOf(std::numeric_limits<double>::infinity(), 374), 0.0);
  // had a call with no birth moved the order to the present, this one would be held there
  EXPECT_TRUE(InstantOfDoor(TicksOf(BirthAgo(2000), 374)) <= TimeStamp::Now() - TimeDuration::FromMilliseconds(1999));
}

TEST(StealthKeyBirthDoor, NoBirthIsInTheFuture)
{
  const double door = TicksOf(BirthAgo(-5000), 375);
  EXPECT_TRUE(InstantOfDoor(door) <= TimeStamp::Now());
  const TimeStamp later = TimeStamp::Now() + TimeDuration::FromSeconds(5);
  const TimeStamp born = StealthKeyBirthOrNull(StealthTicksToDouble(StealthTicksOf(later)), 376);
  ASSERT_FALSE(born.IsNull());
  EXPECT_TRUE(born <= TimeStamp::Now());
}
