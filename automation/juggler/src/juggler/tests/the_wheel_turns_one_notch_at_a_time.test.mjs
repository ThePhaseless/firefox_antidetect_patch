// RULE: `Page.dispatchWheelEvent` turns the wheel by one notch, as a mouse does, and answers what the notch is worth.
//
// The wheel of Windows sends notches: a page reads deltaMode 1 with deltaY 3 (or the pixels of 3 lines, when it reads
// deltaY first) and wheelDelta -120. One event with a distance in pixels read wheelDelta -3 times the pixels, which no
// mouse gives. So the command takes a notch, not a distance; the pixels of the notch come back from the content process
// (StealthJugglerAck.h), and the client counts the notches of its distance.
//
// This test takes the real methods out of PageHandler.js and runs them with the real gate (StrokeBirth) on a handler
// whose door records the notches.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'protocol/PageHandler.js'), 'utf8').replace(/\r\n/g, '\n');
const handlerSource = source.slice(source.indexOf('export class PageHandler'));
const { StrokeBirth } = await import(pathToFileURL(path.join(JUGGLER, 'StrokeBirth.js')));

function methodText(header) {
  const at = handlerSource.indexOf('\n  ' + header);
  assert.ok(at >= 0, header + ' is a method of PageHandler');
  const open = handlerSource.indexOf('{\n', handlerSource.indexOf(') {', at));
  return handlerSource.slice(at, handlerSource.indexOf('\n  }\n', open) + 4);
}

// A page whose box scrolls 102 CSS px a notch (3 lines of 17 px on the root, at the system's factor 2). `order` says
// whether the pixels of the content process come before or after the delivery.
function page({pixels = 102, consumed = false, inside = true, order = 'pixels first', roots = 1, remote = true,
               says = Infinity} = {}) {
  const PageTarget = {Events: {DialogOpened: 'dialog'}};
  const helper = {on: () => ({}), removeListeners: () => {}};
  const headers = ["async ['Page.dispatchWheelEvent'](", 'async _dispatchWheelEvent(', '_inputGate(',
    '_onPageInputEvent(', 'async _awaitBounded('];
  const make = new Function('helper', 'PageTarget', 'StrokeBirth', 'ChromeUtils', 'dump',
      'return {\n' + headers.map(methodText).join(',\n') + '\n};');
  const h = make(helper, PageTarget, StrokeBirth, {now: () => performance.now()}, () => {});
  const notches = [];
  const windowUtils = {
    WHEEL_EVENT_ASYNC_ENABLED: 4,
    jugglerSendWheelEvent: (browser, x, y, dx, dy, dz, mode, modifiers, lineX, lineY, options, delivered) => {
      notches.push({dx, dy, dz, mode, lineX, lineY});
      if (consumed)
        return true;
      const speaks = notches.length <= says;
      const say = () => {
        for (let i = 0; speaks && inside && remote && i < roots; i++)
          h._onPageInputEvent({type: 'wheel', pixels}, {rootId: 'root' + i});
      };
      setImmediate(() => {
        if (order === 'pixels first') {
          say();
          delivered();
        } else {
          delivered();
          setImmediate(say);
        }
      });
      return false;
    },
  };
  Object.assign(h, {
    _awaitFirstPaint: async () => {},
    _pagePixels: async () => ({browser: {isRemoteBrowser: remote}, contains: () => inside, inBrowser: (x, y) => ({x, y})}),
    _pageTarget: {_window: {windowUtils}, dialogs: () => [], activateAndRun: async fn => await fn()},
  });
  const wheel = (notchX, notchY, stroke) => h["Page.dispatchWheelEvent"](
    {x: 5, y: 6, notchX, notchY, modifiers: 0, ...(stroke ? {stroke, at: 0} : {})});
  return {h, notches, wheel};
}

test('one notch is 3 lines on one axis, and the answer is its pixels', async () => {
  const {notches, wheel} = page();
  assert.deepEqual(await wheel(0, 1), {pixels: 102});
  assert.deepEqual(await wheel(0, -1), {pixels: 102});
  assert.deepEqual(await wheel(1, 0), {pixels: 102});
  assert.deepEqual(notches, [
    {dx: 0, dy: 3, dz: 0, mode: 1, lineX: 0, lineY: 3},
    {dx: 0, dy: -3, dz: 0, mode: 1, lineX: 0, lineY: -3},
    {dx: 3, dy: 0, dz: 0, mode: 1, lineX: 3, lineY: 0},
  ]);
});

test('the pixels may come after the delivery, and every root of the process says them', async () => {
  const late = page({order: 'delivery first'});
  assert.deepEqual(await late.wheel(0, 1), {pixels: 102});
  const roots = page({roots: 3});
  assert.deepEqual(await roots.wheel(0, 1), {pixels: 102});
  assert.equal(roots.h._wheelNotchWaiters.length, 0);
});

test('a wheel the page did not get answers 0 pixels, at once', async () => {
  for (const options of [{consumed: true}, {inside: false}]) {
    const {h, wheel} = page(options);
    assert.deepEqual(await wheel(0, 1), {pixels: 0});
    assert.equal((h._wheelNotchWaiters || []).length, 0);
  }
});

test('a distance, two axes or no axis are not a notch of a mouse wheel', async () => {
  const {notches, wheel} = page();
  for (const [x, y] of [[0, 600], [0, 2], [1, 1], [0, 0], [0, 0.5], [undefined, undefined]])
    await assert.rejects(wheel(x, y), /one notch of one axis/);
  assert.deepEqual(notches, []);
});

// The page coalesces the wheels of a series and says once what they were worth: no reply may wait for a second word.
test('the notches of a stroke do not wait for pixels, and one word from the content answers none of them late', async () => {
  const {h, wheel} = page({says: 1});
  const at = performance.now();
  assert.deepEqual(await Promise.all([wheel(0, 1, 's'), wheel(0, 1, 's'), wheel(0, 1, 's')]),
    [{pixels: 0}, {pixels: 0}, {pixels: 0}]);
  assert.ok(performance.now() - at < 1000, 'no bound expired');
  assert.equal((h._wheelNotchWaiters || []).length, 0);
});

test('a page of the parent process says nothing, and the notch does not wait for it', async () => {
  const {wheel} = page({remote: false});
  const at = performance.now();
  assert.deepEqual(await wheel(0, 1), {pixels: 0});
  assert.ok(performance.now() - at < 1000, 'no bound expired');
});
