// The point of a mouse, drag or wheel event of Juggler is born in the parent as the child's own point (the page's point times
// the zoom, rounded to device pixels as nsContentUtils::ToWidgetPoint rounds it) put through the parent's matrix
// (BrowserParent::TransformChildToParent), whose translation is whole at its birth (nsDisplayRemote's offset is rounded to
// device pixels, layout/generic/StealthRemoteLayerOffset.h, the same rounding as BrowserParent::GetChildProcessOffset).
// The page gets it back through the inverse. Before, the handler added the layout rect of the <browser> to the point in JS,
// which is fractional where the chrome above it is not whole (44 CSS px of chrome at 1.75 is 77.65 device px): the page saw
// R(R(x * s + T) - T), one pixel off for some x.
//
// This test is the arithmetic of those roundings, in the float arithmetic of the engine (Math.fround is the float of the
// IDL argument and of CSSPixel::ToAppUnits), for the device scales and the zoom of the persona: the point the page gets is
// R(x * s) at every scale, for every x, and the point sent to the widget in a still window is the one the old handler sent
// (dom/ipc/gtest/TestStealthJugglerPoint.cpp is the same claim in the engine's own units).
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';

const float = Math.fround;
const round = value => Math.floor(value + 0.5);                       // NSToCoordRound
const toApp = css => round(float(css) * 60);                           // CSSPixel::ToAppUnits: float * 60, rounded
const toDevice = (appUnits, apd) => round(float(appUnits) / float(apd));   // NSAppUnitsToIntPixels

const SCALES = [1, 1.25, 1.5, 1.75, 2];
const apdOf = scale => Math.round(60 / scale);

test('the page gets R(x * s) at every scale, for every x, through the whole translation of the parent', () => {
  for (const scale of SCALES) {
    const apd = apdOf(scale);
    // 44 CSS px of toolbar, 1 of border: the offset of the <browser>, in app units, as the chrome lays it out; the parent's
    // translation is the rounding of the same app units, a whole number of device pixels.
    for (const chromeAppUnits of [44 * 60 + 60, 44 * 60, 0, 40 * 60, 87 * 60 + 30]) {
      const T = toDevice(chromeAppUnits, apd);
      for (let x = 0; x < 400; x += 0.37) {
        const child = toDevice(toApp(x), apd);              // the point in the child's pixels
        const sentToWidget = child + T;                      // BrowserParent::TransformChildToParent
        const inPage = sentToWidget - T;                     // TransformParentToChild
        assert.equal(inPage, child, 'scale ' + scale + ', x = ' + x);
      }
    }
  }
});

test('in a still window the point sent to the widget is the one the old handler sent, but at the ties of the rounding', () => {
  let points = 0;
  let differ = 0;
  for (const scale of [1, 1.25, 1.5, 2]) {
    const apd = apdOf(scale);
    for (const zoom of [1, 1.0909]) {
      for (const chromeAppUnits of [44 * 60 + 60, 44 * 60, 40 * 60, 0]) {
        const T = toDevice(chromeAppUnits, apd);
        const origin = T * apd / 60;                         // what the old handler added: the origin snapped to device pixels
        // Every half pixel of a 1920 px page, and a finer sweep besides.
        const xs = [];
        for (let x = 0; x <= 1920; x += 0.5) xs.push(x);
        for (let i = 0; i < 20000; i++) xs.push(i * 0.0371);
        for (const x of xs) {
          const old = toDevice(toApp(float(x * zoom + origin)), apd);   // ToWidgetPoint of the float the door was given
          const fresh = toDevice(toApp(float(x * zoom)), apd) + T;     // the child's point through the matrix
          points++;
          if (old === fresh) continue;
          differ++;
          // The only differences: one device pixel, where 60 * x * zoom is at a half app unit within the noise of the float
          // sum the old handler made (x * zoom + origin), so that the old value itself was the noise's.
          assert.equal(Math.abs(old - fresh), 1, 'scale ' + scale + ', zoom ' + zoom + ', x = ' + x);
          const fraction = (60 * x * zoom) % 1;
          assert.ok(Math.abs(fraction - 0.5) < 0.02, 'a tie of the app unit: ' + fraction + ' at x = ' + x);
        }
        if (zoom === 1) {
          for (let x = 0; x <= 1920; x += 0.5)
            assert.equal(toDevice(toApp(float(x + origin)), apd), toDevice(toApp(float(x)), apd) + T, 'zoom 1: scale ' + scale + ', x = ' + x);
        }
      }
    }
  }
  assert.ok(points > 500000, 'the sweep is large: ' + points);
  assert.ok(differ < points / 10000, 'the differences are ties only: ' + differ + ' of ' + points);
});

test('the layout rect as an origin is off by one at 1.75: the case this design does not have', () => {
  const apd = 34;                                  // 1.75
  const chromeAppUnits = 44 * 60;                  // 77.65 device pixels
  const wholeParentOffset = toDevice(chromeAppUnits, apd);
  let off = 0;
  for (let x = 0; x < 400; x += 0.37) {
    const oldPoint = x + chromeAppUnits / 60;      // x * zoom + rect.top
    if (toDevice(toApp(oldPoint), apd) - wholeParentOffset !== toDevice(toApp(x), apd))
      off++;
  }
  assert.ok(off > 0, 'a fractional origin is off by one for some x');
});

test('the point of the window follows the matrix of the parent, and the page gets what it asked for at every step of a move', () => {
  // The <browser> moves 0 -> 40 CSS px in the chrome; the matrix of the last paint is at each step where the paint left it,
  // and the layout of the chrome is ahead of it. A point made from the layout (the old handler) is read back by the parent
  // through the matrix, and is off by the difference; a point made from the matrix is read back as asked.
  const apd = 60;
  const y = 40;
  for (const layoutTop of [0, 7, 20, 33, 40]) {
    for (const matrixTop of [0, 5, 20, 40]) {
      const T = matrixTop;                              // the translation of the matrix, in device pixels
      const asked = toDevice(toApp(y), apd);
      const viaLayout = toDevice(toApp(float(y + layoutTop)), apd) - T;     // the old handler
      const viaMatrix = (asked + T) - T;                                      // the door
      assert.equal(viaMatrix, asked);
      assert.equal(viaLayout - asked, layoutTop - matrixTop, 'the old handler is off by the difference of layout and matrix');
    }
  }
});
