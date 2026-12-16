// RULE: a wheel that an open popup consumed is not sent to the page, and its command is answered at once.
//
// With a select dropdown or a context menu open the platform consumes the wheel (nsWindow::DealWithPopups): the page gets
// no wheel event and nothing scrolls, and the popup stays open (only the autocomplete list rolls up on it). The door
// `jugglerRollupForWheel` (nsDOMWindowUtils, dom/base/StealthJugglerInput.h) runs that decision and answers true when the
// wheel is consumed. `Page.dispatchWheelEvent` asks it first: on true it sends no wheel and answers at once, with no
// wait for a delivery that nothing will call; on false it sends the wheel through the APZ route and waits for the
// delivery, as before. Juggler no longer closes any popup on the wheel.
//
// What this test does, from the tree and without a browser: it takes the real `_dispatchWheelEvent` out of PageHandler.js
// and runs it on a handler whose window utils are a stub.
//
// Negative control: the handler as it was (it closed the menus and always sent the wheel) fails the checks; see the last
// test.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'protocol/PageHandler.js'), 'utf8');

function methodText(code, name) {
  const at = code.search(new RegExp('^  (?:async )?' + name + '[(]', 'm'));
  assert.ok(at >= 0, name + ' is a method of PageHandler');
  const open = code.indexOf('{', code.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < code.length; i++) {
    if (code[i] === '{') depth++;
    else if (code[i] === '}' && --depth === 0)
      return code.slice(at, i + 1);
  }
  throw new Error('unbalanced ' + name);
}

// A page handler with the real wheel method of `code`; the door says `consumed` for the wheel.
function handler(code, consumed) {
  const calls = [];
  const waits = [];
  const make = new Function('return {\n' + methodText(code, '_dispatchWheelEvent') + '\n};');
  const object = make();
  const windowUtils = {
    WHEEL_EVENT_ASYNC_ENABLED: 4,
    jugglerRollupForWheel: (x, y) => { calls.push('jugglerRollupForWheel ' + x + ',' + y); return consumed; },
    sendWheelEvent: (...args) => { calls.push('sendWheelEvent ' + args[0] + ',' + args[1]); args[10](); },
  };
  Object.assign(object, {
    _pagePixels: async () => ({inWindow: (x, y) => ({x: x + 100, y: y + 200})}),
    _pageTarget: {
      _window: {windowUtils},
      ensureContextMenuClosed: () => { calls.push('ensureContextMenuClosed'); },
      activateAndRun: async fn => await fn(),
    },
    _awaitBounded: async (promise, what) => { waits.push(what); await promise; return 'done'; },
  });
  return {h: object, calls, waits};
}

const ticket = {mustWait: () => false, release() {}, tagged: false, latency: () => 0};
const wheel = {x: 5, y: 6, deltaX: 0, deltaY: 120, deltaZ: 0, modifiers: 0, latency: 0};

test('a wheel the door says is consumed is not sent, and is answered at once without a wait', async () => {
  const {h, calls, waits} = handler(source, true);
  await h._dispatchWheelEvent(wheel, ticket);
  assert.deepEqual(calls, ['jugglerRollupForWheel 105,206'], 'the door was asked at the point of the window, and nothing was sent');
  assert.deepEqual(waits, [], 'no wait for a delivery began');
});

test('a wheel the door does not consume is sent, and waited for', async () => {
  const {h, calls, waits} = handler(source, false);
  await h._dispatchWheelEvent(wheel, ticket);
  assert.deepEqual(calls, ['jugglerRollupForWheel 105,206', 'sendWheelEvent 105,206']);
  assert.deepEqual(waits, ['the wheel event']);
});

test('negative control: the handler as it was closed the menus and sent the wheel whatever the door said', async () => {
  const old = source.replace(/      \/\/ The wheel with a select dropdown[\s\S]*?consumed = true;\n        return;\n      }\n\n/,
      '      this._pageTarget.ensureContextMenuClosed();\n');
  assert.notEqual(old, source);
  const {h, calls, waits} = handler(old, true);
  await h._dispatchWheelEvent(wheel, ticket);
  assert.deepEqual(calls, ['ensureContextMenuClosed', 'sendWheelEvent 105,206']);
  assert.deepEqual(waits, ['the wheel event']);
});
