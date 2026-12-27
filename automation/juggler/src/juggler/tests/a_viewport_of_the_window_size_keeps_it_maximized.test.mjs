// A viewport of the size the window already has resizes nothing: window.resizeBy(0, 0)
// leaves the maximized mode (AppWindow::MoveResize, size-only), and a window of the
// maximized size in the normal mode has the declared frame of a normal window, so its
// client area is 8 rows taller than the maximized one and a video of the window ends
// in an empty band.
//
// The statements of TargetRegistry.updateViewportSize that resize and then move the
// window are run against a window that records its calls.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'TargetRegistry.js'), 'utf8');

async function run({ inner, viewport, bar = 85, barAfter = bar, maximized = true, stealthW = 1920 }) {
  const m = source.match(/\n {6}const dw = [\s\S]*?this\._moveOntoDeclaredOrigin\(\);\n/);
  assert.ok(m, 'the resize and the move are gone from TargetRegistry.updateViewportSize');
  const AsyncFunction = (async () => {}).constructor;
  const statements = new AsyncFunction('width', 'height', 'toolbarTop', 'stealthW', m[0]);
  const resizes = [];
  let moved = false;
  // The state stays what it was: a window manager that has not answered yet.
  const win = {
    innerWidth: inner[0], innerHeight: inner[1], STATE_MAXIMIZED: 1, windowState: maximized ? 1 : 3,
    resizeBy(x, y) { resizes.push([x, y]); this.innerWidth += x; this.innerHeight += y; },
  };
  const target = {
    _window: win,
    _linkedBrowser: { closest: () => ({ getBoundingClientRect: () => ({ y: barAfter }) }) },
    _awaitContentSize: async () => {},
    _moveOntoDeclaredOrigin: () => { moved = true; },
  };
  await statements.call(target, viewport[0], viewport[1], bar, stealthW);
  return { resizes, moved };
}

test('the viewport of the maximized window resizes nothing and does not move it', async () => {
  assert.deepEqual(await run({ inner: [1920, 1032], viewport: [1920, 947] }), { resizes: [], moved: false });
});

test('less than a whole pixel is nothing: resizeBy takes integers', async () => {
  const out = await run({ inner: [1536, 816], viewport: [1536, 730.5], bar: 85.25 });
  assert.deepEqual(out, { resizes: [], moved: false });
});

test('a bar that changed by less than a whole pixel resizes nothing', async () => {
  const out = await run({ inner: [1920, 1032], viewport: [1920, 947], barAfter: 85.4 });
  assert.deepEqual(out, { resizes: [], moved: false });
});

test('a viewport the client chose resizes by the difference, on either axis', async () => {
  const at = async viewport => (await run({ inner: [1920, 1032], viewport, maximized: false })).resizes;
  assert.deepEqual(await at([1280, 720]), [[-640, -227]]);
  assert.deepEqual(await at([1920, 720]), [[0, -227]]);
  assert.deepEqual(await at([1280, 947]), [[-640, 0]]);
});

test('after a resize the window moves, even while its state still reads maximized', async () => {
  assert.equal((await run({ inner: [1920, 1032], viewport: [1280, 720] })).moved, true);
  const bar = await run({ inner: [1920, 1032], viewport: [1920, 947], barAfter: 89 });
  assert.deepEqual(bar, { resizes: [[0, 4]], moved: true });
});

test('a window that is not maximized moves, resized or not', async () => {
  assert.equal((await run({ inner: [1920, 1032], viewport: [1920, 947], maximized: false })).moved, true);
});
