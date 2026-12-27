// After the viewport is set, the real window is moved by d = declared - real so
// that its real client origin is the declared one (d == (0,0)).
//
// The viewport is set with window.resizeBy (TargetRegistry.updateViewportSize),
// which reaches AppWindow::MoveResize size-only: a window that opened maximized
// goes back to Normal (AppWindow.cpp:692-693) and Windows restores the
// staggered normal rect, so the real client origin is (26,26), (32,32), (37,37)
// while the declared one stays the maximized origin. d is therefore read AFTER
// the resize has taken effect (read before it, the window is still maximized,
// d is 0 and nothing moves), from the ChromeOnly map of the browsing context
// (stealthScreen{X,Y}DevPxToReal: real = v - d), and the window moves by it with
// a position-only call.
//
// Negative control: the same reader on a copy that reads d before the resize
// (the move placed before resizeBy) fails the order test, and a position that
// is not moved by d fails the arithmetic test.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'TargetRegistry.js'), 'utf8');
// The code, not the comments that explain it.
const strip = text => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');

function positionOnDeclaredOrigin() {
  const m = source.match(/function positionOnDeclaredOrigin\([^)]*\) \{[\s\S]*?\n\}/);
  assert.ok(m, 'positionOnDeclaredOrigin is gone from TargetRegistry.js');
  return new Function(`${m[0]}; return positionOnDeclaredOrigin;`)();
}

// The map of the parent for a tab with offset d = declared - real: real = v - d.
const mapOf = (dx, dy) => ({ x: v => v - dx, y: v => v - dy });

test('a window whose real client origin is (26,26) while the declared one is (0,0) moves by d = (-26,-26)', () => {
  const at = positionOnDeclaredOrigin();
  assert.deepEqual(at({ x: 100, y: 80 }, mapOf(-26, -26)), { x: 74, y: 54 });
});

test('the staggered offsets of the logs: 26, 32, 37', () => {
  const at = positionOnDeclaredOrigin();
  for (const k of [26, 32, 37]) {
    const out = at({ x: 200, y: 150 }, mapOf(-k, -k));
    // The real origin after the move is real + (out - current): the declared one.
    assert.equal(out.x - 200, -k);
    assert.equal(out.y - 150, -k);
  }
});

test('a window already on the declared origin (d = 0) is not moved', () => {
  const at = positionOnDeclaredOrigin();
  assert.deepEqual(at({ x: -8, y: -8 }, mapOf(0, 0)), { x: -8, y: -8 });
});

test('d is a whole number of device pixels and moves the window by exactly that', () => {
  const at = positionOnDeclaredOrigin();
  const out = at({ x: 37, y: 41 }, mapOf(-7, 3));
  assert.deepEqual(out, { x: 30, y: 44 });
  assert.ok(Number.isInteger(out.x) && Number.isInteger(out.y));
});

function updateViewportBody(text) {
  const body = strip(text).match(/async updateViewportSize\(\) \{[\s\S]*?\n {2}\}/);
  assert.ok(body, 'updateViewportSize not found');
  return body[0];
}

test('updateViewportSize keeps resizeBy and moves only after the size is awaited, with the declared screen on', () => {
  const body = updateViewportBody(source);
  const resize = body.search(/this\._window\.resizeBy\(/);
  const awaited = body.search(/await this\._awaitContentSize\(width, height\);/);
  const moved = body.search(/if \(stealthW > 0 && \(resized \|\| this\._window\.windowState !== this\._window\.STATE_MAXIMIZED\)\)\s*this\._moveOntoDeclaredOrigin\(\);/);
  assert.ok(resize !== -1 && awaited !== -1 && moved !== -1);
  assert.ok(resize < awaited && awaited < moved, 'resize, then the wait, then the move');
});

test('the move is a position-only call, mapped through the browsing context', () => {
  const method = strip(source).match(/_moveOntoDeclaredOrigin\(\) \{[\s\S]*?\n {2}\}/);
  assert.ok(method, '_moveOntoDeclaredOrigin not found');
  assert.match(method[0], /treeOwner\.QueryInterface\(Ci\.nsIBaseWindow\)/);
  assert.match(method[0], /stealthScreenXDevPxToReal/);
  assert.match(method[0], /stealthScreenYDevPxToReal/);
  assert.match(method[0], /baseWindow\.setPosition\(/);
  assert.doesNotMatch(method[0], /setPositionAndSize|resizeBy|resizeTo|setSize\(/);
});

test('a copy that moves before the resize is found', () => {
  const bad = source
    .replace(/      if \(stealthW > 0 && [^\n]*\)\n        this\._moveOntoDeclaredOrigin\(\);\n/, '')
    .replace(/(      const dw = )/, '      if (stealthW > 0)\n        this._moveOntoDeclaredOrigin();\n$1');
  const body = updateViewportBody(bad);
  const resize = body.search(/this\._window\.resizeBy\(/);
  const moved = body.search(/this\._moveOntoDeclaredOrigin\(\)/);
  assert.ok(moved !== -1 && moved < resize, 'the mutated copy moves first');
});
