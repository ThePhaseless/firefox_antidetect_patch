// RULE: the release of a click is not handed to the widget until the page has handled its press and the popup that
// press opened has said `popupshown`, and it holds the ticket of the page's gate for it, so the command after it (a
// double click's second press) never overtakes it. The wait for the press is bounded at 5 s like every wait on the
// page's input: when it passes, the log says so and the release goes on.
//
// The client sends a click as ONE stroke: the press and the release at `at` 0, without waiting for the reply of the
// press. The gate lets the release go as soon as the press has passed it, which is before the press is dispatched, so
// the release reached the widget before the content process had asked the parent for the select dropdown: no popup
// was known to wait for, and the release arrived at the page as a real event (an extra pointerup; the page forgot the
// press, and the later anchor release made no click).
//
// What this test does, from the tree and without a browser: it takes the real `_dispatchMouseEvent`, the helpers of
// the press and of the release, and the bounded wait out of PageHandler.js, runs them behind the real gate
// (StrokeBirth) on a handler whose door is a stub, whose activation is the global chain, whose ack of a mouse event is
// one the test gives, and whose timers are the ones the test fires.
//
// Negative control: the handler as it was (the release passes the gate at once and waits for the popup inside the
// activation) sends the release before the ack of the press; see the last test.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { settle } from './_turns.mjs';
import { StrokeBirth } from '../StrokeBirth.js';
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

class Target {
  constructor() { this.listeners = new Map(); }
  addEventListener(type, fn) { (this.listeners.get(type) || this.listeners.set(type, new Set()).get(type)).add(fn); }
  removeEventListener(type, fn) { this.listeners.get(type)?.delete(fn); }
  fire(type, event = {}) { for (const fn of [...(this.listeners.get(type) || [])]) fn({target: this, ...event}); }
}

function popup(state = 'showing') {
  const p = new Target();
  Object.assign(p, {id: 'ContentSelectDropdownPopup', state, localName: 'menupopup', getAttribute: () => null});
  return p;
}

// A page handler with the real methods of `code`, behind the real gate of the page.
function handler(code) {
  const sent = [];
  const log = [];
  const timers = new Set();
  const acks = new Map();
  const document = new Target();
  const ids = [1, 2, 3, 4, 5, 6];
  const names = ['_dispatchMouseEvent', '_sendMouseEvent', '_keepOwnEventId', '_disposeDragGestureWatcher',
    '_watchPopupOpenedByPress', '_dropPopupWatch', '_waitForPopupOfPress', '_pressOnArrival', '_endPress', '_watchRollupOfPress', '_pressAckOf',
    '_holdReleaseForItsPress', '_awaitBounded'];
  const methods = names.map(name => methodText(code, name)).join(',\n');
  const make = new Function('EventWatcher', '_stealthfoxHumanize', 'setTimeout', 'clearTimeout', 'dump', 'tracePageHandler',
    'POPUP_SHOWN_WAIT_MS', 'helper', 'PageTarget', 'ChromeUtils', 'return {\n' + methods + '\n};');
  class EventWatcher { dispose() {} }
  const fakeSetTimeout = (fn, ms) => { const t = {fn, ms}; timers.add(t); return t; };
  const fakeClearTimeout = t => { timers.delete(t); };
  const object = make(EventWatcher, {enabled: () => false}, fakeSetTimeout, fakeClearTimeout,
    text => { log.push(text); }, () => {}, 1234,
    {on: () => ({}), removeListeners() {}}, {Events: {DialogOpened: 'DialogOpened'}}, {now: () => 0});
  const door = {
    DEFAULT_MOUSE_POINTER_ID: 1,
    jugglerSendMouseEvent: (...args) => { sent.push(args[0]); return ids.shift(); },
  };
  const page = {contains: () => true, browser: {}, inBrowser: (x, y) => ({x, y})};
  // The activation of the page: one chain, in the order of the calls.
  let chain = Promise.resolve();
  Object.assign(object, {
    _awaitFirstPaint: async () => {},
    _ownEventIds: new Set(),
    _chromeHandledEvents: new Set(),
    _dragGestureWatcher: null,
    _isDragging: false,
    _popupOfPress: null,
    _popupWatch: null,
    _lastPress: null,
    _pendingEventWatchers: [],
    _pageEventSink: {},
    _pageTarget: {
      _window: {windowUtils: door, document},
      activateAndRun: fn => { const result = chain.then(fn); chain = result.catch(() => {}); return result; },
      linkedBrowser: () => ({isRemoteBrowser: true}),
      dialogs: () => [],
    },
    _pagePixels: async () => page,
    _adoptDragSessionIfStarted: async () => {},
    _endGesture() {},
    _dragStarted: () => false,
    _awaitInputHandled: async () => null,
    // The ack of the event `id`: a promise the test settles with ack(id).
    _whenInputHit: id => {
      if (!acks.has(id)) {
        let resolve;
        const promise = new Promise(r => { resolve = r; });
        acks.set(id, {promise, resolve});
      }
      return acks.get(id).promise;
    },
  });
  const ack = id => { object._whenInputHit(id); acks.get(id).resolve(); };
  // The page's own gate, on a clock that never makes an event wait.
  const gate = new StrokeBirth({now: () => 1000, sleep: async () => {}});
  // One command, the way Page.dispatchMouseEvent takes it: enters the gate on arrival, releases in a finally.
  const command = (type, at) => {
    const options = {type, x: 10, y: 20, button: 0, clickCount: 1, modifiers: 0, buttons: type === 'mouseup' ? 0 : 1,
      stroke: 's1', at, latency: 0};
    const ticket = gate.enter(options);
    return (async () => {
      try { return await object._dispatchMouseEvent(options, null, ticket); } finally { ticket.release(); }
    })();
  };
  withArrival(object);
  return {h: object, sent, log, timers, document, ack, command};
}

test('a stroke press and release at 0, the reply not awaited: the release is not dispatched before the ack of the press, and then not before popupshown', async () => {
  const {h, sent, document, ack, command} = handler(source);
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await settle();
  assert.deepEqual(sent, ['mousedown'], 'the press is sent and the release is held at the gate');
  // The content's request for the dropdown comes while the press is on its way.
  const select = popup();
  document.fire('popupshowing', {target: select});
  await settle();
  assert.deepEqual(sent, ['mousedown'], 'a popup showing holds it too');
  ack(1);
  await press;
  await settle();
  assert.deepEqual(sent, ['mousedown'], 'the press is handled, the popup is not yet shown: the release is still held');
  select.state = 'open';
  select.fire('popupshown');
  await release;
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
  assert.equal(h._lastPress, null, 'the record of the press is taken by its release');
});

test('a stroke press and release at 0 with no popup: the release waits for the ack of the press only', async () => {
  const {sent, ack, command} = handler(source);
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await settle();
  assert.deepEqual(sent, ['mousedown']);
  ack(1);
  await Promise.all([press, release]);
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
});

test('a press the door consumed (id 0) holds its release for nothing', async () => {
  const {h, sent, command} = handler(source);
  const door = h._pageTarget._window.windowUtils;
  let first = true;
  const real = door.jugglerSendMouseEvent;
  door.jugglerSendMouseEvent = (...args) => { if (first) { first = false; sent.push(args[0]); return 0; } return real(...args); };
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await Promise.all([press, release]);
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
});

test('a double click: the second press does not overtake the release the first press holds', async () => {
  const {sent, document, ack, command} = handler(source);
  const press1 = command('mousedown', 0);
  const release1 = command('mouseup', 0);
  const press2 = command('mousedown', 0);
  const release2 = command('mouseup', 0);
  await settle();
  const select = popup();
  document.fire('popupshowing', {target: select});
  ack(1);
  await settle();
  assert.deepEqual(sent, ['mousedown'], 'release 1 waits for the popup, and press 2 waits behind it');
  select.state = 'open';
  select.fire('popupshown');
  await release1;
  await settle();
  assert.deepEqual(sent.slice(0, 3), ['mousedown', 'mouseup', 'mousedown'], 'release 1, then press 2');
  ack(3);
  await Promise.all([press1, press2, release2]);
  assert.deepEqual(sent, ['mousedown', 'mouseup', 'mousedown', 'mouseup']);
});

test('the wait for the press is bounded at 5 s: the WARNING is printed, the release goes on', async () => {
  const {sent, log, timers, command} = handler(source);
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await settle();
  assert.deepEqual(sent, ['mousedown']);
  for (let turn = 1; turn <= 5; turn++) {
    const bound = [...timers].filter(t => t.ms === 1000);
    assert.equal(bound.length, 1, 'turn ' + turn + ' of the bound of 5 s is armed');
    assert.deepEqual(sent, ['mousedown'], 'the release is still held');
    timers.delete(bound[0]);
    bound[0].fn();
    await settle();
  }
  await Promise.all([press, release]);
  assert.deepEqual(sent, ['mousedown', 'mouseup'], 'the release goes on');
  assert.deepEqual(log, ['WARNING: the press of this release was not handled by the page within 5 s, the release goes on\n']);
});

test('negative control: the handler as it was passes the release at once, before the ack of the press', async () => {
  const old = source
      .replace("      if (type === 'mouseup')" + String.fromCharCode(10) + "        await this._holdReleaseForItsPress(press);" + String.fromCharCode(10), '')
      .replace("        // The right button: the mouseup, then the contextmenu",
          "        await this._waitForPopupOfPress();" + String.fromCharCode(10) + "        // The right button: the mouseup, then the contextmenu");
  assert.notEqual(old, source);
  assert.ok(!old.includes('await this._holdReleaseForItsPress('), 'the release holds nothing at the gate');
  assert.ok(old.includes('await this._waitForPopupOfPress();'), 'the popup wait is back in the activation');
  const {sent, command} = handler(old);
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await Promise.all([press, release]);
  assert.deepEqual(sent, ['mousedown', 'mouseup'], 'the old release goes with the press still unacknowledged');
});
