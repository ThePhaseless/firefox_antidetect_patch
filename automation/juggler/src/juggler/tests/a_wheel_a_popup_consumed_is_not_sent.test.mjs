// RULE: a wheel that an open popup consumed is not sent to the page, and its command is answered at once.
//
// With a select dropdown or a context menu open the platform consumes the wheel (nsWindow::DealWithPopups): the page gets
// no wheel event and nothing scrolls, and the popup stays open (only the autocomplete list rolls up on it). The door
// `jugglerSendWheelEvent` (nsDOMWindowUtils, dom/base/StealthJugglerInput.h) runs that decision and, when the wheel is not
// consumed, sends it with Mozilla's own sendWheelEvent in the same call; it answers true when the wheel is consumed.
// `Page.dispatchWheelEvent` makes that one call: on true nothing was sent and it answers at once, with no wait for a
// delivery that nothing will call; on false the wheel went through the APZ route and it waits for the delivery, as
// before. Juggler no longer closes any popup on the wheel.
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
    // The door: the rollup and the send in one call. It calls the delivery only when it sent the wheel.
    jugglerSendWheelEvent: (...args) => {
      calls.push('jugglerSendWheelEvent ' + args[1] + ',' + args[2] + (consumed ? ' consumed' : ' sent'));
      if (consumed)
        return true;
      args[11]();
      return false;
    },
  };
  Object.assign(object, {
    _awaitFirstPaint: async () => {},
    _pagePixels: async () => ({browser: {}, contains: () => false, inBrowser: (x, y) => ({x: x + 100, y: y + 200})}),
    _pageTarget: {
      _window: {windowUtils},
      ensureContextMenuClosed: () => { calls.push('ensureContextMenuClosed'); },
      activateAndRun: async fn => await fn(),
    },
    // A wait that begins is recorded, and does not hang on a delivery that nothing will call.
    _awaitBounded: async (promise, what) => { waits.push(what); await Promise.race([promise, Promise.resolve()]); return 'done'; },
  });
  return {h: object, calls, waits};
}

const ticket = {mustWait: () => false, release() {}, tagged: false, birthToDeclare: () => 0, birthBefore: () => 0};
const wheel = {x: 5, y: 6, notchX: 0, notchY: 1, modifiers: 0, latency: 0};

test('a wheel the door says is consumed is not sent, and is answered at once without a wait', async () => {
  const {h, calls, waits} = handler(source, true);
  await h._dispatchWheelEvent(wheel, ticket);
  assert.deepEqual(calls, ['jugglerSendWheelEvent 105,206 consumed'], 'the door was called once, at the point of the page, and sent nothing');
  assert.deepEqual(waits, [], 'no wait for a delivery began');
});

test('a wheel the door does not consume is sent, and waited for', async () => {
  const {h, calls, waits} = handler(source, false);
  await h._dispatchWheelEvent(wheel, ticket);
  assert.deepEqual(calls, ['jugglerSendWheelEvent 105,206 sent']);
  assert.deepEqual(waits, ['the wheel event']);
});

test('negative control: a handler that does not read the door\'s answer waits for a delivery that nothing will call', async () => {
  const old = source.replace('consumed = win.windowUtils.jugglerSendWheelEvent(', 'win.windowUtils.jugglerSendWheelEvent(');
  assert.notEqual(old, source);
  const {h, calls, waits} = handler(old, true);
  await h._dispatchWheelEvent(wheel, ticket);
  assert.deepEqual(calls, ['jugglerSendWheelEvent 105,206 consumed']);
  assert.deepEqual(waits, ['the wheel event'], 'the control really waits');
});
