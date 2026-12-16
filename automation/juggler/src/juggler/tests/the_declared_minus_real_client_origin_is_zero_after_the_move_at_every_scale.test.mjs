// RULE: (declared - real) client origin is a whole number of CSS px. The page-visible map from the declared screen to the
// real one (StealthRealFromDeclaredCssPx, dom/ipc/StealthScreenToReal.h) works in whole CSS px, and the anchor test of
// the select rollup runs in whole CSS px of the screen: while the real client origin is not on the declared one by a
// whole number of CSS px, the last device pixel of the anchor falls outside it. At 1.25 the real client origin of the
// staggered window is 32 + 9 = 41 device px = 32.8 CSS px, so d = declared - real = -41 device px = -32.8 CSS px, and
// the press on the last pixel of the select (315 device px) rounds to a CSS px that is outside the anchor.
//
// The rule is kept by the move of the real window by d once the viewport has been resized
// (TargetRegistry.js: positionOnDeclaredOrigin, called by _moveOntoDeclaredOrigin, commit 68f4d8c60a): the real client
// origin is then the declared one, d = (0,0), which is a whole number of CSS px at every scale.
//
// What this test does: it takes the real positionOnDeclaredOrigin out of TargetRegistry.js and runs it on a model of the
// window (position in device px, the border between the window and its client area, the declared origin), with the map
// of the parent built from that model as the browsing context builds it (real = v - d, d = declared - real client
// origin). After the move, d is (0,0) at the scales 1, 1.25, 1.5 and 2.
//
// Red on the code before 68f4d8c60a: that code has no positionOnDeclaredOrigin (it read d before the resize, while the
// window was still maximized and d was 0, and the resize then restored the staggered rect), so the function is not found
// and the order of the viewport code does not hold; the model of that order, in the last test, ends with d != 0.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'TargetRegistry.js'), 'utf8');
const strip = text => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');

function positionOnDeclaredOrigin() {
  const m = source.match(/function positionOnDeclaredOrigin\([^)]*\) \{[\s\S]*?\n\}/);
  assert.ok(m, 'positionOnDeclaredOrigin is not in TargetRegistry.js: the real window is not moved onto the declared origin');
  return new Function(`${m[0]}; return positionOnDeclaredOrigin;`)();
}

// The scales and the border (device px) between the window position and its client area: inputs of the model.
const SCALES = [
  { scale: 1, border: 8 },
  { scale: 1.25, border: 9 },
  { scale: 1.5, border: 11 },
  { scale: 2, border: 13 },
];
const STAGGERED = { x: 32, y: 32 };   // the position (device px) Windows gives a window that is restored from maximized
const DECLARED = { x: 0, y: 0 };      // the declared client origin (device px): the maximized one

// d = declared - real client origin, as the map of the parent holds it: real = v - d.
const offsetOf = (position, border) => ({
  x: DECLARED.x - (position.x + border),
  y: DECLARED.y - (position.y + border),
});
const mapOf = d => ({ x: v => v - d.x, y: v => v - d.y });

test('after the move, d is (0,0) at every scale: the real client origin is the declared one', () => {
  const at = positionOnDeclaredOrigin();
  for (const { scale, border } of SCALES) {
    const d = offsetOf(STAGGERED, border);
    const moved = at(STAGGERED, mapOf(d));
    const after = offsetOf(moved, border);
    assert.ok(after.x === 0 && after.y === 0, `scale ${scale}: d after the move is (${after.x},${after.y})`);
    // The rule itself: a whole number of CSS px.
    assert.ok(Number.isInteger(after.x / scale) && Number.isInteger(after.y / scale), `scale ${scale}: not whole CSS px`);
  }
});

test('the cause: before the move, at 1.25, d is not a whole number of CSS px', () => {
  const border = 9;
  const d = offsetOf(STAGGERED, border);
  assert.equal(d.x, -41);
  assert.equal(d.x / 1.25, -32.8);
  assert.ok(!Number.isInteger(d.x / 1.25), 'the anchor test of the rollup runs in whole CSS px and loses the last pixel');
});

test('a second move changes nothing: d is already (0,0)', () => {
  const at = positionOnDeclaredOrigin();
  for (const { border } of SCALES) {
    const once = at(STAGGERED, mapOf(offsetOf(STAGGERED, border)));
    const twice = at(once, mapOf(offsetOf(once, border)));
    assert.deepEqual(twice, once);
  }
});

function updateViewportBody() {
  const body = strip(source).match(/async updateViewportSize\(\) \{[\s\S]*?\n {2}\}/);
  assert.ok(body, 'updateViewportSize not found');
  return body[0];
}

test('the viewport code moves after the resize has taken effect, so d is read from the restored window', () => {
  const body = updateViewportBody();
  const resize = body.search(/this\._window\.resizeBy\(/);
  const awaited = body.search(/await this\._awaitContentSize\(width, height\);/);
  const moved = body.search(/this\._moveOntoDeclaredOrigin\(\)/);
  assert.ok(resize !== -1 && awaited !== -1 && moved !== -1, 'resize, wait and move are all there');
  assert.ok(resize < awaited && awaited < moved, 'resize, then the wait, then the move');
});

test('negative control: reading d before the resize (the window still maximized) leaves d != 0 at 1.25', () => {
  const at = positionOnDeclaredOrigin();
  const border = 9;
  // While maximized the real client origin is the declared one: d is (0,0) and the move is nothing.
  const maximized = { x: DECLARED.x - border, y: DECLARED.y - border };
  const sameSpot = at(maximized, mapOf(offsetOf(maximized, border)));
  assert.deepEqual(sameSpot, maximized);
  // The resize then restores the staggered rect: the real client origin is 41 device px from the declared one.
  const d = offsetOf(STAGGERED, border);
  assert.ok(d.x !== 0 && !Number.isInteger(d.x / 1.25));
});
