// RULE: a press that an open popup consumed is not sent to the page, and its command is answered at once.
//
// While a select dropdown is open, the platform consumes a left press on the anchor: the page gets no pointerdown and no
// mousedown. The door (jugglerSendMouseEvent) runs that decision (nsWindow::DealWithPopups, mirrored in
// dom/base/StealthJugglerRollup.h) and answers with the event id 0 when it consumed the press: nothing was sent, so no ack
// will come and no gesture started. `Page.dispatchMouseEvent` then sends nothing more for the press, takes out the gesture
// watcher it had made, and answers `{}` without waiting. The release that follows is sent and awaited as ever (the page
// gets the mouseup, and Gecko fires the click from the stored press target). A press the door did not consume is sent and
// awaited, and a right press, which the door never consumes, sends its mousedown (its contextmenu comes with the release).
//
// What this test does, from the tree and without a browser: it takes the real `_dispatchMouseEvent`, `_sendMouseEvent`,
// `_keepOwnEventId`, `_disposeDragGestureWatcher` and the popup watch (`_watchPopupOpenedByPress`, `_dropPopupWatch`,
// `_waitForPopupOfPress`) out of PageHandler.js and runs them on a handler whose door is a stub
// (it returns the ids it is told to), whose wait for the ack records that it began.
//
// Negative control: the handler as it was (it closed the menus itself and sent on after an id 0) fails the same checks;
// see the last test.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { withArrival } from './_arrival.mjs';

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

// A page handler with the real methods of `code` and a door that answers `ids` in turn (one per call).
function handler(code, ids) {
  const sent = [];
  const waits = [];
  const watchers = [];
  class EventWatcher {
    constructor() { this.disposed = false; watchers.push(this); }
    dispose() { this.disposed = true; }
  }
  const names = ['_dispatchMouseEvent', '_sendMouseEvent', '_keepOwnEventId', '_disposeDragGestureWatcher',
    '_watchPopupOpenedByPress', '_dropPopupWatch', '_waitForPopupOfPress', '_pressOnArrival', '_endPress', '_watchRollupOfPress', '_pressAckOf', '_holdReleaseForItsPress'];
  const methods = names.map(name => methodText(code, name)).join(',\n');
  const make = new Function('EventWatcher', '_stealthfoxHumanize', 'setTimeout', 'clearTimeout', 'dump', 'tracePageHandler',
    'POPUP_SHOWN_WAIT_MS', 'return {\n' + methods + '\n};');
  const object = make(EventWatcher, {enabled: () => false}, setTimeout, clearTimeout, () => {}, () => {}, 1000);
  const door = {
    DEFAULT_MOUSE_POINTER_ID: 1,
    jugglerSendMouseEvent: (...args) => { sent.push(args[0]); return ids.length ? ids.shift() : 0; },
  };
  const page = {contains: () => true, browser: {}, inBrowser: (x, y) => ({x, y})};
  Object.assign(object, {
    _awaitFirstPaint: async () => {},
    _ownEventIds: new Set(),
    _dragGestureWatcher: null,
    _isDragging: false,
    _pendingEventWatchers: [],
    _pageEventSink: {},
    _pageTarget: {
      _window: {windowUtils: door, document: {addEventListener() {}, removeEventListener() {}}},
      // The call the old handler made, and the activation the page handler runs inside.
      ensureContextMenuClosed: () => { sent.push('ensureContextMenuClosed'); },
      activateAndRun: async fn => await fn(),
      linkedBrowser: () => ({isRemoteBrowser: true}),
    },
    _pagePixels: async () => page,
    _adoptDragSessionIfStarted: async () => {},
    _endGesture() {},
    _lastPress: null,
    _chromeHandledEvents: new Set(),
    _whenInputHit: () => Promise.resolve(),
    _awaitBounded: async promise => { await promise; return 'done'; },
    _awaitInputHandled: async (id, type) => { waits.push(type + ' ' + id); return null; },
  });
  withArrival(object);
  return {h: object, sent, waits, watchers};
}

const ticket = {mustWait: () => false, release() {}, tagged: false, birthToDeclare: () => 0, birthBefore: () => 0};
const event = (type, button = 0) => ({type, x: 10, y: 20, button, clickCount: 1, modifiers: 0, buttons: type === 'mouseup' ? 0 : 1});

test('a press the door answers 0 for sends nothing more, keeps no gesture watcher, and is answered {} at once', async () => {
  const {h, sent, waits, watchers} = handler(source, [0]);
  const answer = await h._dispatchMouseEvent(event('mousedown'), null, ticket);
  assert.deepEqual(answer, {});
  assert.deepEqual(sent, ['mousedown'], 'the door was asked once, and nothing else was sent or closed');
  assert.deepEqual(waits, [], 'no wait for an ack began');
  assert.equal(h._dragGestureWatcher, null, 'no gesture watcher is left');
  assert.ok(watchers.every(w => w.disposed), 'the one that was made for the press is disposed');
  assert.equal(h._ownEventIds.size, 0, 'the id 0 is no event of this page');
});

test('a press the door answers 0 for, with a landing armed, answers that nothing was dispatched, without a wait', async () => {
  const {h, waits} = handler(source, [0]);
  const answer = await h._dispatchMouseEvent(event('mousedown'), {token: 5}, ticket);
  assert.deepEqual(answer, {landing: {type: 'mousedown', landed: false, seen: 0, on: 'no mouse event was dispatched'}});
  assert.deepEqual(waits, []);
});

test('the release after a consumed press is still sent and awaited', async () => {
  const {h, sent, waits} = handler(source, [0, 41]);
  await h._dispatchMouseEvent(event('mousedown'), null, ticket);
  const answer = await h._dispatchMouseEvent(event('mouseup'), null, ticket);
  assert.deepEqual(answer, {});
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
  assert.deepEqual(waits, ['mouseup 41']);
});

test('a press the door did not consume is sent and awaited, and its watcher stays for the gesture', async () => {
  const {h, sent, waits, watchers} = handler(source, [7]);
  await h._dispatchMouseEvent(event('mousedown'), null, ticket);
  assert.deepEqual(sent, ['mousedown']);
  assert.deepEqual(waits, ['mousedown 7']);
  assert.equal(watchers.length, 1);
  assert.equal(watchers[0].disposed, false);
});

test('a right press sends its mousedown and nothing else, and waits for it', async () => {
  const {h, sent, waits} = handler(source, [8]);
  await h._dispatchMouseEvent(event('mousedown', 2), null, ticket);
  assert.deepEqual(sent, ['mousedown']);
  assert.deepEqual(waits, ['mousedown 8']);
});

test('negative control: the handler as it was closed the menus and sent on after an id 0', async () => {
  const old = source.replace('      // If someone asks us to dispatch mouse event outside of viewport',
      "      if (type === 'mousedown')\n        this._pageTarget.ensureContextMenuClosed();\n      // If someone asks us to dispatch mouse event outside of viewport");
  assert.notEqual(old, source);
  const closing = handler(old, [0]);
  await closing.h._dispatchMouseEvent(event('mousedown'), null, ticket);
  assert.deepEqual(closing.sent, ['ensureContextMenuClosed', 'mousedown']);
  const keeps = source.replace('        if (!lastEventId)\n          this._disposeDragGestureWatcher();\n', '');
  assert.notEqual(keeps, source);
  const watcher = handler(keeps, [0]);
  await watcher.h._dispatchMouseEvent(event('mousedown'), null, ticket);
  assert.ok(watcher.watchers.some(w => !w.disposed), 'the gesture watcher of the consumed press stays');
});
