/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// What the door of Juggler does with a mouse press and a wheel while a popup of
// the browser window is open (dom/base/StealthJugglerRollup.h, the decision of
// nsWindow::DealWithPopups). The door's own method needs a window, so the
// decision is a function of the rollup listener and of the geometry of each
// popup widget (its screen rectangle and whether its popup is open), and this
// test gives both: a mock nsIRollupListener, and a table of geometries by
// widget. The widgets are never dereferenced; they are only addresses that the
// table and the mock agree on.

#include <map>

#include "StealthJugglerRollup.h"
#include "gtest/gtest.h"
#include "mozilla/widget/nsAutoRollup.h"
#include "nsIRollupListener.h"
#include "nsIWidget.h"

using namespace mozilla;

// The names of this file live in a namespace of their own: a unified build puts
// the files of this directory in one unit, where an anonymous namespace does not
// keep them apart from those of the other files.
namespace stealth_juggler_rollup {

namespace {

char sPopupSlot;
char sChainSlot[3];

nsIWidget* AsWidget(char* aSlot) { return reinterpret_cast<nsIWidget*>(aSlot); }

class MockRollupListener final : public nsIRollupListener {
 public:
  bool Rollup(const RollupOptions& aOptions,
              nsIContent** aLastRolledUp = nullptr) override {
    ++mRollups;
    mCount = aOptions.mCount;
    mHadPoint = !!aOptions.mPoint;
    if (aOptions.mPoint) {
      mPoint = *aOptions.mPoint;
    }
    mAnimations = aOptions.mAllowAnimations;
    if (aLastRolledUp) {
      *aLastRolledUp = nullptr;
    }
    return mRollupResult;
  }
  bool ShouldRollupOnMouseWheelEvent() override { return mRollupOnWheel; }
  bool ShouldConsumeOnMouseWheelEvent() override { return mConsumeWheel; }
  bool ShouldRollupOnMouseActivate() override { return false; }
  uint32_t GetSubmenuWidgetChain(nsTArray<nsIWidget*>* aChain) override {
    for (nsIWidget* widget : mChain) {
      aChain->AppendElement(widget);
    }
    return mSameTypeCount;
  }
  nsIWidget* GetRollupWidget() override { return mPopup; }

  nsIWidget* mPopup = AsWidget(&sPopupSlot);
  nsTArray<nsIWidget*> mChain;
  uint32_t mSameTypeCount = 0;
  bool mRollupResult = true;
  bool mRollupOnWheel = false;
  bool mConsumeWheel = true;

  int mRollups = 0;
  uint32_t mCount = 0;
  bool mHadPoint = false;
  LayoutDeviceIntPoint mPoint;
  AllowAnimations mAnimations = AllowAnimations::No;
};

// The popup is the rectangle (100, 100) to (200, 200) in screen coordinates, and
// every popup is open unless the test says it is not.
struct Geometry {
  std::map<nsIWidget*, LayoutDeviceIntRect> mRects{
      {AsWidget(&sPopupSlot), LayoutDeviceIntRect(100, 100, 100, 100)},
      {AsWidget(&sChainSlot[0]), LayoutDeviceIntRect(100, 100, 100, 100)},
      {AsWidget(&sChainSlot[1]), LayoutDeviceIntRect(300, 100, 100, 100)},
  };
  std::map<nsIWidget*, bool> mNotOpen;
  std::map<nsIWidget*, bool> mTakesNoPart;
  // A notification or arrow panel: open, with a rectangle, and no part in the
  // input path.
  void NoPart(char* aSlot) { mTakesNoPart[AsWidget(aSlot)] = true; }
  // A popup that is opening or hiding: its widget still has the rectangle it
  // had, and the rollup listener still returns it.
  void NotOpen(char* aSlot) { mNotOpen[AsWidget(aSlot)] = true; }
  StealthPopupGeometry operator()(nsIWidget* aWidget) const {
    StealthPopupGeometry geometry;
    geometry.mBounds = mRects.at(aWidget);
    geometry.mOpen = mNotOpen.find(aWidget) == mNotOpen.end();
    geometry.mTakesPart = mTakesNoPart.find(aWidget) == mTakesNoPart.end();
    return geometry;
  }
};

const LayoutDeviceIntPoint kOutside(500, 500);
const LayoutDeviceIntPoint kInside(150, 150);

StealthMouseRollup Mouse(MockRollupListener& aListener, bool aIsPress,
                         const LayoutDeviceIntPoint& aPoint, int32_t aButton,
                         int32_t aClickCount,
                         const Geometry& aGeometry = Geometry()) {
  // The door holds one across the dispatch; the decision stores the last
  // rolled-up popup in it.
  widget::nsAutoRollup autoRollup;
  return StealthJugglerMouseRollup(&aListener, aIsPress, aPoint, aButton,
                                   aClickCount, aGeometry);
}

}  // namespace

TEST(StealthJugglerRollup, ALeftPressOutsideRollsUpWithItsPointAndTheConsumeIsHonoured)
{
  MockRollupListener listener;
  listener.mRollupResult = true;
  StealthMouseRollup consumed = Mouse(listener, true, kOutside, 0, 1);
  EXPECT_EQ(listener.mRollups, 1);
  EXPECT_TRUE(listener.mHadPoint);
  EXPECT_EQ(listener.mPoint, kOutside);
  EXPECT_EQ(listener.mCount, UINT32_MAX);
  EXPECT_EQ(listener.mAnimations, nsIRollupListener::AllowAnimations::Yes);
  EXPECT_TRUE(consumed.mConsumed);
  EXPECT_EQ(consumed.mPopup, nullptr);

  // The popup says the press is not consumed: it rolled up, and the press goes
  // on to the page.
  MockRollupListener passes;
  passes.mRollupResult = false;
  StealthMouseRollup goesOn = Mouse(passes, true, kOutside, 0, 1);
  EXPECT_EQ(passes.mRollups, 1);
  EXPECT_FALSE(goesOn.mConsumed);
}

TEST(StealthJugglerRollup, ARightPressIsNeverConsumed)
{
  MockRollupListener listener;
  listener.mRollupResult = true;
  StealthMouseRollup rolled = Mouse(listener, true, kOutside, 2, 1);
  // It still rolls the popup up, with no point, and the answer is not honoured.
  EXPECT_EQ(listener.mRollups, 1);
  EXPECT_FALSE(listener.mHadPoint);
  EXPECT_FALSE(rolled.mConsumed);
}

TEST(StealthJugglerRollup, AMiddlePressRollsUpWithNoPointAndTheConsumeIsHonoured)
{
  MockRollupListener listener;
  listener.mRollupResult = true;
  StealthMouseRollup rolled = Mouse(listener, true, kOutside, 1, 1);
  EXPECT_EQ(listener.mRollups, 1);
  EXPECT_FALSE(listener.mHadPoint);
  EXPECT_TRUE(rolled.mConsumed);
}

TEST(StealthJugglerRollup, TheSecondPressOfADoubleClickIsNotRolledUp)
{
  MockRollupListener listener;
  StealthMouseRollup second = Mouse(listener, true, kOutside, 0, 2);
  EXPECT_EQ(listener.mRollups, 0);
  EXPECT_FALSE(second.mConsumed);
  StealthMouseRollup fourth = Mouse(listener, true, kOutside, 0, 4);
  EXPECT_EQ(listener.mRollups, 0);
  EXPECT_FALSE(fourth.mConsumed);
  // The third is a press again.
  StealthMouseRollup third = Mouse(listener, true, kOutside, 0, 3);
  EXPECT_EQ(listener.mRollups, 1);
  EXPECT_TRUE(third.mConsumed);
}

TEST(StealthJugglerRollup, APressInsideThePopupRollsNothingUpAndGoesToThePopup)
{
  MockRollupListener listener;
  StealthMouseRollup inside = Mouse(listener, true, kInside, 0, 1);
  EXPECT_EQ(listener.mRollups, 0);
  EXPECT_FALSE(inside.mConsumed);
  EXPECT_EQ(inside.mPopup, AsWidget(&sPopupSlot));
  // The edge: the left and top are in, the right and bottom are out.
  EXPECT_EQ(Mouse(listener, true, LayoutDeviceIntPoint(100, 100), 0, 1).mPopup,
            AsWidget(&sPopupSlot));
  EXPECT_EQ(Mouse(listener, true, LayoutDeviceIntPoint(200, 150), 0, 1).mPopup,
            nullptr);
  // A right press inside the popup is the popup's too.
  EXPECT_EQ(Mouse(listener, true, kInside, 2, 1).mPopup,
            AsWidget(&sPopupSlot));
  EXPECT_EQ(listener.mRollups, 1);  // only the press at x == 200, outside
}

TEST(StealthJugglerRollup, EveryTypeOfEventInsideThePopupGoesToIt)
{
  MockRollupListener listener;
  // A move and a release (not presses) at a point inside the popup.
  EXPECT_EQ(Mouse(listener, false, kInside, 0, 0).mPopup,
            AsWidget(&sPopupSlot));
  EXPECT_EQ(Mouse(listener, false, kInside, 0, 1).mPopup,
            AsWidget(&sPopupSlot));
  EXPECT_EQ(listener.mRollups, 0);
}

TEST(StealthJugglerRollup, AMoveOrAReleaseOutsideRollsNothingUpAndGoesToTheWindow)
{
  MockRollupListener listener;
  StealthMouseRollup move = Mouse(listener, false, kOutside, 0, 0);
  EXPECT_EQ(listener.mRollups, 0);
  EXPECT_FALSE(move.mConsumed);
  EXPECT_EQ(move.mPopup, nullptr);
}

TEST(StealthJugglerRollup, WithNoListenerOrNoPopupNothingHappens)
{
  StealthMouseRollup none = StealthJugglerMouseRollup(
      nullptr, true, kOutside, 0, 1, Geometry());
  EXPECT_FALSE(none.mConsumed);
  EXPECT_EQ(none.mPopup, nullptr);
  MockRollupListener listener;
  listener.mPopup = nullptr;
  StealthMouseRollup noPopup = Mouse(listener, true, kOutside, 0, 1);
  EXPECT_EQ(listener.mRollups, 0);
  EXPECT_FALSE(noPopup.mConsumed);
  EXPECT_FALSE(StealthJugglerWheelRollup(nullptr, kOutside, Geometry()));
}

TEST(StealthJugglerRollup, ASubmenuOfTheSameTypeKeepsTheChainAndAHigherOneRollsOnlyItsTypeUp)
{
  // Two popups of the chain: the topmost (slot 0) and its parent menu (slot 1,
  // at another place). sameTypeCount is 2 when both are of the topmost's
  // type, 1 when only the topmost is.
  MockRollupListener sameType;
  sameType.mChain.AppendElement(AsWidget(&sChainSlot[0]));
  sameType.mChain.AppendElement(AsWidget(&sChainSlot[1]));
  sameType.mSameTypeCount = 2;
  StealthMouseRollup inParent =
      Mouse(sameType, true, LayoutDeviceIntPoint(350, 150), 0, 1);
  EXPECT_EQ(sameType.mRollups, 0);
  EXPECT_EQ(inParent.mPopup, AsWidget(&sChainSlot[1]));

  MockRollupListener higher;
  higher.mChain.AppendElement(AsWidget(&sChainSlot[0]));
  higher.mChain.AppendElement(AsWidget(&sChainSlot[1]));
  higher.mSameTypeCount = 1;
  StealthMouseRollup inHigher =
      Mouse(higher, true, LayoutDeviceIntPoint(350, 150), 0, 1);
  EXPECT_EQ(higher.mRollups, 1);
  EXPECT_EQ(higher.mCount, 1u);
  EXPECT_TRUE(inHigher.mConsumed);
  EXPECT_EQ(inHigher.mPopup, AsWidget(&sChainSlot[1]));
}

TEST(StealthJugglerRollup, AWheelOutsideIsConsumedAndRollsNothingUpWhenThePopupDoesNotRollUpOnIt)
{
  MockRollupListener listener;
  listener.mConsumeWheel = true;
  listener.mRollupOnWheel = false;
  EXPECT_TRUE(StealthJugglerWheelRollup(&listener, kOutside, Geometry()));
  EXPECT_EQ(listener.mRollups, 0);

  // A popup that does not consume it (an arrow panel) lets the page have it.
  listener.mConsumeWheel = false;
  EXPECT_FALSE(StealthJugglerWheelRollup(&listener, kOutside, Geometry()));
  EXPECT_EQ(listener.mRollups, 0);
}

TEST(StealthJugglerRollup, AWheelRollsTheAutocompleteListUpWithNoPoint)
{
  MockRollupListener listener;
  listener.mConsumeWheel = true;
  listener.mRollupOnWheel = true;
  listener.mRollupResult = true;
  EXPECT_TRUE(StealthJugglerWheelRollup(&listener, kOutside, Geometry()));
  EXPECT_EQ(listener.mRollups, 1);
  EXPECT_FALSE(listener.mHadPoint);
  EXPECT_EQ(listener.mCount, UINT32_MAX);
}

TEST(StealthJugglerRollup, AWheelInsideThePopupIsThePopupsOwn)
{
  MockRollupListener listener;
  listener.mRollupOnWheel = true;
  EXPECT_FALSE(StealthJugglerWheelRollup(&listener, kInside, Geometry()));
  EXPECT_EQ(listener.mRollups, 0);
}

// A popup that the rollup listener returns while it is opening (showing,
// positioning, opening) or in its hiding animation has the bounds of its widget
// from before the move or the resize: they catch up at the next refresh tick.
// Mozilla's own hit test counts only the popups that are open and visible
// (nsXULPopupManager::GetVisiblePopups), so a point that only such a stale
// rectangle holds is not inside any popup.
TEST(StealthJugglerRollup, APopupThatIsNotOpenHoldsNoPointWhateverItsStaleRectangleSays)
{
  Geometry hiding;
  hiding.NotOpen(&sPopupSlot);

  // The release (or the move) that follows a press that closed the popup, sent
  // one round trip later: it is the window's, not the closing popup's.
  MockRollupListener release;
  StealthMouseRollup up = Mouse(release, false, kInside, 0, 1, hiding);
  EXPECT_EQ(up.mPopup, nullptr);
  EXPECT_FALSE(up.mConsumed);
  EXPECT_EQ(release.mRollups, 0);

  // The next press at the same point: outside, so it rolls up as DealWithPopups
  // does whatever the listener answers (and the listener answers for a popup
  // that is already going away), and goes to the window.
  MockRollupListener press;
  press.mRollupResult = false;
  StealthMouseRollup down = Mouse(press, true, kInside, 0, 1, hiding);
  EXPECT_EQ(down.mPopup, nullptr);
  EXPECT_FALSE(down.mConsumed);
  EXPECT_EQ(press.mRollups, 1);
  EXPECT_EQ(press.mPoint, kInside);

  // The same popup, open: the point is inside it (the control that keeps the
  // inside test alive).
  MockRollupListener open;
  EXPECT_EQ(Mouse(open, false, kInside, 0, 1).mPopup, AsWidget(&sPopupSlot));
  EXPECT_EQ(Mouse(open, true, kInside, 0, 1).mPopup, AsWidget(&sPopupSlot));
  EXPECT_EQ(open.mRollups, 0);
}

TEST(StealthJugglerRollup, AMenuOfTheChainThatIsNotOpenIsNotInsideButTheOpenOnesAre)
{
  Geometry parentClosing;
  parentClosing.NotOpen(&sChainSlot[1]);
  MockRollupListener listener;
  listener.mChain.AppendElement(AsWidget(&sChainSlot[0]));
  listener.mChain.AppendElement(AsWidget(&sChainSlot[1]));
  listener.mSameTypeCount = 2;
  // In the stale rectangle of the parent that is going away: nothing is inside.
  StealthMouseRollup inStale = Mouse(listener, false, LayoutDeviceIntPoint(350, 150), 0, 1, parentClosing);
  EXPECT_EQ(inStale.mPopup, nullptr);
  // In the open one of the chain: inside it.
  StealthMouseRollup inOpen = Mouse(listener, false, kInside, 0, 1, parentClosing);
  EXPECT_EQ(inOpen.mPopup, AsWidget(&sPopupSlot));
  StealthMouseRollup inOpenOfChain = Mouse(listener, false, LayoutDeviceIntPoint(150, 150), 0, 1, [&] {
    Geometry g;
    g.NotOpen(&sPopupSlot);
    g.NotOpen(&sChainSlot[1]);
    return g;
  }());
  EXPECT_EQ(inOpenOfChain.mPopup, AsWidget(&sChainSlot[0]));
}

TEST(StealthJugglerRollup, AWheelOverAPopupThatIsNotOpenIsOutsideItAndIsConsumed)
{
  Geometry hiding;
  hiding.NotOpen(&sPopupSlot);
  MockRollupListener listener;
  listener.mConsumeWheel = true;
  EXPECT_TRUE(StealthJugglerWheelRollup(&listener, kInside, hiding));
  // Open, the wheel over the popup is the popup's own.
  EXPECT_FALSE(StealthJugglerWheelRollup(&listener, kInside, Geometry()));
}

// The popup's own type, as Mozilla describes it: only a menu (the select
// dropdown the page opened, the page's context menu) takes part in Juggler's
// input path. Every panel is the browser's own UI and does not, whatever its
// type attribute: the notification or arrow panel, and the autocomplete list
// (#PopupAutoComplete, type "autocomplete-richlistbox"), which Firefox opens on
// its own for the login of a focused field. A tooltip does not either.
TEST(StealthJugglerRollup, OnlyAMenuTakesPartInTheInputPath)
{
  using widget::PopupType;
  EXPECT_TRUE(StealthPopupTakesPart(PopupType::Menu));
  EXPECT_FALSE(StealthPopupTakesPart(PopupType::Panel));
  EXPECT_FALSE(StealthPopupTakesPart(PopupType::Tooltip));
}

// The password doorhanger (#notification-popup, an arrow panel) is open over
// the page, and a click lands on a page element under it. Stock Playwright
// sends the press to the page through browser-chrome panels, so the point is
// not inside the panel: the press goes to the window, is not consumed, and
// still rolls the panel up as a real press outside does (the Windows retail
// answer for its parent, a popupset, is "never consume").
TEST(StealthJugglerRollup, APressOverAnArrowPanelGoesToThePageAndIsNotConsumed)
{
  Geometry panel;
  panel.NoPart(&sPopupSlot);
  MockRollupListener listener;
  listener.mRollupResult = true;  // what the popup manager says for a panel
  StealthMouseRollup down = Mouse(listener, true, kInside, 0, 1, panel);
  EXPECT_EQ(down.mPopup, nullptr);
  EXPECT_FALSE(down.mConsumed);
  EXPECT_EQ(listener.mRollups, 1);
  EXPECT_EQ(listener.mPoint, kInside);

  // The move and the release over it go to the window too.
  MockRollupListener others;
  EXPECT_EQ(Mouse(others, false, kInside, 0, 0, panel).mPopup, nullptr);
  EXPECT_EQ(Mouse(others, false, kInside, 0, 1, panel).mPopup, nullptr);
  EXPECT_EQ(others.mRollups, 0);

  // A wheel over it is the page's too, whatever the popup says of the wheel.
  MockRollupListener wheel;
  wheel.mConsumeWheel = true;
  EXPECT_FALSE(StealthJugglerWheelRollup(&wheel, kInside, panel));
  EXPECT_FALSE(StealthJugglerWheelRollup(&wheel, kOutside, panel));
  EXPECT_EQ(wheel.mRollups, 0);
}

// The control: the select dropdown (a menu popup, which takes part) holds its
// point, and a press outside it still rolls it up and is consumed.
TEST(StealthJugglerRollup, ASelectDropdownStillHoldsItsPointAndAPressOutsideRollsItUpAndIsConsumed)
{
  MockRollupListener listener;
  listener.mRollupResult = true;
  StealthMouseRollup inside = Mouse(listener, true, kInside, 0, 1);
  EXPECT_EQ(inside.mPopup, AsWidget(&sPopupSlot));
  EXPECT_FALSE(inside.mConsumed);
  EXPECT_EQ(listener.mRollups, 0);
  StealthMouseRollup outside = Mouse(listener, true, kOutside, 0, 1);
  EXPECT_EQ(outside.mPopup, nullptr);
  EXPECT_TRUE(outside.mConsumed);
  EXPECT_EQ(listener.mRollups, 1);
  EXPECT_EQ(listener.mPoint, kOutside);
}

// A panel that takes no part and a menu in the same chain: a press in the
// panel's rectangle is outside the menu, so it rolls the menu up.
TEST(StealthJugglerRollup, APanelOfTheChainThatTakesNoPartIsNotInsideButTheMenuIs)
{
  Geometry g;
  g.NoPart(&sChainSlot[1]);
  MockRollupListener listener;
  listener.mChain.AppendElement(AsWidget(&sChainSlot[0]));
  listener.mChain.AppendElement(AsWidget(&sChainSlot[1]));
  listener.mSameTypeCount = 1;
  EXPECT_EQ(Mouse(listener, false, LayoutDeviceIntPoint(350, 150), 0, 1, g).mPopup,
            nullptr);
  EXPECT_EQ(Mouse(listener, false, LayoutDeviceIntPoint(150, 150), 0, 1, g).mPopup,
            AsWidget(&sPopupSlot));
}

}  // namespace stealth_juggler_rollup
