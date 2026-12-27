/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The arithmetic of the point of an input event of Juggler (dom/base/
// StealthJugglerPoint.h): the doors give the page's point to BrowserParent::
// TransformChildToParent, in the same call that sends the event, and the parent
// hands the event to the child with the inverse of the same matrix.
//  - in a still window the point of the widget is the one the handler made
//    before, when it added the whole origin of the <browser> in JS: the same at
//    every scale for a zoom of 1, and different only at the ties of the
//    rounding for a zoom that is not a whole number;
//  - the page gets back the point it was given, through a translation whole in
//    device pixels, at every scale;
//  - the wheel door hands its point of the widget to Mozilla's SendWheelEvent
//    as the CSS point that ToWidgetPoint turns back into that very point, at
//    every scale and offset.

#include <cmath>
#include <cstdlib>

#include "StealthJugglerPoint.h"
#include "Units.h"
#include "UnitTransforms.h"
#include "gtest/gtest.h"
#include "mozilla/gfx/Matrix.h"
#include "nsPoint.h"

using namespace mozilla;

// The names of this file live in a namespace of their own: a unified build puts
// the files of this directory in one unit, where an anonymous namespace does not
// keep them apart from those of the other files.
namespace stealth_juggler_point {

namespace {

// The app units per device pixel of the scales 1, 1.25, 1.5, 1.75, 2, and of two
// odd ones.
const int32_t kAppUnitsPerDevPx[] = {60, 48, 40, 34, 30, 27, 25};

// ToWidgetPoint of nsContentUtils with no visual viewport offset: app units of
// the CSS point plus the offset, rounded to device pixels.
LayoutDeviceIntPoint ToWidgetPoint(const CSSPoint& aPoint,
                                   const nsPoint& aOffset, int32_t aApd) {
  return LayoutDeviceIntPoint::FromAppUnitsRounded(
      CSSPoint::ToAppUnits(aPoint) + aOffset, aApd);
}

// What the handler sent before: the page's point times the zoom plus the origin
// of the <browser> snapped to whole device pixels, as the float of the IDL
// argument, through ToWidgetPoint.
LayoutDeviceIntPoint TheOldHandlersPoint(double aX, double aY, double aZoom,
                                         int32_t aOriginDevPx, int32_t aApd) {
  const double origin = double(aOriginDevPx) * aApd / 60.0;
  return ToWidgetPoint(CSSPoint(float(aX * aZoom + origin),
                                float(aY * aZoom + origin)),
                       nsPoint(), aApd);
}

LayoutDeviceIntPoint TheDoorsPoint(double aX, double aY, double aZoom,
                                   int32_t aOriginDevPx, int32_t aApd) {
  const LayoutDeviceIntPoint child = StealthBrowserDevicePoint(
      CSSPoint(float(aX * aZoom), float(aY * aZoom)), aApd);
  return child + LayoutDeviceIntPoint(aOriginDevPx, aOriginDevPx);
}

}  // namespace

TEST(StealthJugglerPoint, AStillWindowGivesTheSamePointAsTheHandlerThatAddedTheOrigin)
{
  for (int32_t apd : kAppUnitsPerDevPx) {
    // The offsets of the <browser>: 44 CSS px of toolbar and 1 of border, 44,
    // 40 and none. The whole origin is their rounding in device pixels.
    for (int32_t chromeAppUnits : {44 * 60 + 60, 44 * 60, 40 * 60, 0}) {
      const int32_t whole =
          LayoutDevicePixel::FromAppUnitsRounded(chromeAppUnits, apd).value;
      for (double x = 0; x <= 1920; x += 0.5) {
        const LayoutDeviceIntPoint before =
            TheOldHandlersPoint(x, x / 2, 1.0, whole, apd);
        const LayoutDeviceIntPoint after =
            TheDoorsPoint(x, x / 2, 1.0, whole, apd);
        EXPECT_EQ(before.x.value, after.x.value) << "x=" << x << " apd=" << apd;
        EXPECT_EQ(before.y.value, after.y.value) << "x=" << x << " apd=" << apd;
      }
    }
  }
}

TEST(StealthJugglerPoint, AZoomThatIsNotWholeDiffersFromTheOldPointOnlyAtTheTiesOfTheRounding)
{
  // The zoom in effect after the first Ctrl++ step: 1.0909.
  const double zoom = 1.0909;
  for (int32_t apd : kAppUnitsPerDevPx) {
    const int32_t whole =
        LayoutDevicePixel::FromAppUnitsRounded(44 * 60 + 60, apd).value;
    for (double x = 0; x <= 1920; x += 0.37) {
      const LayoutDeviceIntPoint before =
          TheOldHandlersPoint(x, x, zoom, whole, apd);
      const LayoutDeviceIntPoint after = TheDoorsPoint(x, x, zoom, whole, apd);
      if (before.y.value == after.y.value) {
        continue;
      }
      // One device pixel, at a half app unit within the noise of the float sum
      // the old handler made.
      EXPECT_EQ(1, std::abs(before.y.value - after.y.value))
          << "x=" << x << " apd=" << apd;
      const double fraction = std::fmod(60.0 * x * zoom, 1.0);
      EXPECT_LT(std::fabs(fraction - 0.5), 0.02) << "x=" << x << " apd=" << apd;
    }
  }
}

TEST(StealthJugglerPoint, ThePageGetsBackThePointItWasGivenThroughAWholeTranslation)
{
  for (int32_t apd : kAppUnitsPerDevPx) {
    for (int32_t translation : {0, 1, 5, 41, 77, 78, 300}) {
      const LayoutDeviceToLayoutDeviceMatrix4x4 matrix =
          LayoutDeviceToLayoutDeviceMatrix4x4::Translation(
              LayoutDevicePoint(float(translation), float(translation)));
      for (double x = 0; x < 400; x += 0.37) {
        const LayoutDeviceIntPoint child = StealthBrowserDevicePoint(
            CSSPoint(float(x), float(x)), apd);
        // BrowserParent::TransformChildToParent (TransformPoint: the matrix on
        // the float point, rounded), then TransformParentToChild (the matrix
        // inverted, UntransformBy).
        const LayoutDeviceIntPoint parent =
            RoundedToInt(matrix.TransformPoint(LayoutDevicePoint(child)));
        LayoutDeviceToLayoutDeviceMatrix4x4 inverse = matrix;
        ASSERT_TRUE(inverse.Invert());
        const Maybe<LayoutDeviceIntPoint> back = UntransformBy(inverse, parent);
        ASSERT_TRUE(back.isSome());
        const LayoutDeviceIntPoint page = *back;
        EXPECT_EQ(child.x.value, page.x.value) << "x=" << x << " apd=" << apd;
        EXPECT_EQ(child.y.value, page.y.value) << "x=" << x << " apd=" << apd;
      }
    }
  }
}

TEST(StealthJugglerPoint, TheWheelsCssPointIsTurnedBackIntoItsPointOfTheWidgetByToWidgetPoint)
{
  for (int32_t apd : kAppUnitsPerDevPx) {
    // The offset of the root frame to the widget: none for the chrome window,
    // and some (a fraction of a device pixel too) for a frame that is not at
    // the origin of its widget.
    for (const nsPoint offset :
         {nsPoint(0, 0), nsPoint(13, -7), nsPoint(apd * 3 + apd / 2, apd * 5)}) {
      for (int32_t x = -50; x <= 4000; x += 7) {
        for (int32_t y : {-3, 0, 1, 77, 78, 1079}) {
          const LayoutDeviceIntPoint point(x, y);
          const CSSPoint css = StealthCssPointOfLayoutPoint(
              StealthDevicePointInAppUnits(point, apd), offset);
          const LayoutDeviceIntPoint back = ToWidgetPoint(css, offset, apd);
          EXPECT_EQ(point.x.value, back.x.value)
              << "x=" << x << " apd=" << apd << " offset=" << offset.x;
          EXPECT_EQ(point.y.value, back.y.value)
              << "y=" << y << " apd=" << apd << " offset=" << offset.y;
        }
      }
    }
  }
}

TEST(StealthJugglerPoint, NegativeControlAnOffsetLeftOutOfTheWheelsCssPointIsFound)
{
  const int32_t apd = 40;
  const nsPoint offset(apd * 3, apd * 5);
  const LayoutDeviceIntPoint point(100, 200);
  // The point as the door gives it, with the offset left out, and the offset
  // that ToWidgetPoint adds: it is three device pixels to the right and five
  // down.
  const CSSPoint wrong = StealthCssPointOfLayoutPoint(
      StealthDevicePointInAppUnits(point, apd), nsPoint());
  const LayoutDeviceIntPoint back = ToWidgetPoint(wrong, offset, apd);
  EXPECT_NE(point.x.value, back.x.value);
  EXPECT_NE(point.y.value, back.y.value);
}

TEST(StealthJugglerPoint, NegativeControlAPointMadeWithAnotherTranslationThanTheMatrixsIsReadBackOff)
{
  // The <browser> is at 40 device pixels in the layout of the chrome, and the
  // matrix of the last paint has it at 20: a point made from the layout and
  // handed to the child through the matrix is 20 pixels off.
  const LayoutDeviceToLayoutDeviceMatrix4x4 matrix =
      LayoutDeviceToLayoutDeviceMatrix4x4::Translation(
          LayoutDevicePoint(20.0f, 20.0f));
  const LayoutDeviceIntPoint child(50, 40);
  const LayoutDeviceIntPoint fromTheLayout = child + LayoutDeviceIntPoint(40, 40);
  LayoutDeviceToLayoutDeviceMatrix4x4 inverse = matrix;
  ASSERT_TRUE(inverse.Invert());
  const Maybe<LayoutDeviceIntPoint> back = UntransformBy(inverse, fromTheLayout);
  ASSERT_TRUE(back.isSome());
  EXPECT_EQ(child.x.value + 20, back->x.value);
  EXPECT_EQ(child.y.value + 20, back->y.value);
  EXPECT_NE(child.y.value, back->y.value);
}

}  // namespace stealth_juggler_point
