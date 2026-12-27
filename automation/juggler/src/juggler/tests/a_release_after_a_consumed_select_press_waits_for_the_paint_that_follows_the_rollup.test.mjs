// RULE: with the select dropdown open, a press on its anchor is consumed by the door and rolls the dropdown up, which
// gives the <browser> its pointer events back (SelectParent, popuphidden). The hit test of the compositor has the
// <browser> as one that takes no event until a paint of the chrome window carries that style; a release sent before it
// finds the top <browser> under it instead of the frame (a cross-site frame: the wrong process). So the release of such a
// press waits at the gate of the page (_holdReleaseForItsPress) for the first MozAfterPaint of the chrome window whose
// transactionId is later than the last transaction when the dropdown started to hide. An event, never a duration; the
// wait is bounded at 5 s like every wait on the page input, and the release then goes on with the WARNING.
//
// What this test does, from the tree and without a browser: it takes the real _dispatchMouseEvent, the helpers of the
// press and of the release, and the bounded wait out of PageHandler.js, runs them behind the real gate (StrokeBirth) on a
// handler whose door is a stub, whose chrome window gives the events the test fires, and whose timers the test fires.
//
// Negative control: the handler as it was (a consumed press holds its release for nothing) sends the release before the
// paint; see the last test.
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
  count(type) { return this.listeners.get(type)?.size || 0; }
}

// A page handler with the real methods of `code`, behind the real gate of the page. `dropdownOpen` is the state of the
// <browser> when the press starts; `consumed` says whether the door consumes the press (the rollup of the dropdown).
function handler(code, {dropdownOpen, consumed}) {
  const sent = [];
  const log = [];
  const timers = new Set();
  const document = new Target();
  const win = new Target();
  const browser = {isRemoteBrowser: true, style: {pointerEvents: dropdownOpen ? 'none' : ''}};
  const state = {lastTransactionId: 10};
  const ids = [7, 8, 9];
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
  const windowUtils = {
    DEFAULT_MOUSE_POINTER_ID: 1,
    get lastTransactionId() { return state.lastTransactionId; },
    jugglerSendMouseEvent: (...args) => {
      sent.push(args[0]);
      if (args[0] === 'mousedown' && consumed) {
        // The rollup of the dropdown: popuphidden reaches the capture listeners of the document before SelectParent,
        // which then gives the <browser> its pointer events back.
        document.fire('popuphidden');
        browser.style.pointerEvents = '';
        return 0;
      }
      return ids.shift();
    },
  };
  Object.assign(win, {windowUtils, document});
  const page = {contains: () => true, browser: {}, inBrowser: (x, y) => ({x, y})};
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
    _rollupPaint: null,
    _pendingEventWatchers: [],
    _pageEventSink: {},
    _pageTarget: {
      _window: win,
      activateAndRun: fn => { const result = chain.then(fn); chain = result.catch(() => {}); return result; },
      linkedBrowser: () => browser,
      dialogs: () => [],
    },
    _pagePixels: async () => page,
    _adoptDragSessionIfStarted: async () => {},
    _endGesture() {},
    _dragStarted: () => false,
    _awaitInputHandled: async () => null,
    _whenInputHit: () => Promise.resolve(),
  });
  const gate = new StrokeBirth({now: () => 1000, sleep: async () => {}});
  const command = (type, at) => {
    const options = {type, x: 10, y: 20, button: 0, clickCount: 1, modifiers: 0, buttons: type === 'mouseup' ? 0 : 1,
      stroke: 's1', at, latency: 0};
    const ticket = gate.enter(options);
    return (async () => {
      try { return await object._dispatchMouseEvent(options, null, ticket); } finally { ticket.release(); }
    })();
  };
  withArrival(object);
  return {h: object, sent, log, timers, win, document, state, command};
}

test('a consumed press on the open dropdown: the release waits for a paint built after the rollup, not for one before it', async () => {
  const {sent, win, state, command} = handler(source, {dropdownOpen: true, consumed: true});
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await settle();
  assert.deepEqual(sent, ['mousedown'], 'the press is sent, the release is held at the gate');
  // The transaction that was already on its way when the dropdown started to hide (id 10) has the old style.
  win.fire('MozAfterPaint', {transactionId: 10});
  await settle();
  assert.deepEqual(sent, ['mousedown'], 'a paint of a transaction built before the rollup does not release it');
  state.lastTransactionId = 11;
  win.fire('MozAfterPaint', {transactionId: 11});
  await Promise.all([press, release]);
  assert.deepEqual(sent, ['mousedown', 'mouseup'], 'the paint after the rollup releases it');
  assert.equal(win.count('MozAfterPaint'), 0, 'the watch is gone');
});

test('the wait is bounded at 5 s: the WARNING is printed, the release goes on', async () => {
  const {sent, log, timers, command} = handler(source, {dropdownOpen: true, consumed: true});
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
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
  assert.deepEqual(log, ['WARNING: the press of this release was not handled by the page within 5 s, the release goes on\n']);
});

test('a consumed press with no dropdown open (a context menu rollup) holds its release for nothing', async () => {
  const {sent, win, command} = handler(source, {dropdownOpen: false, consumed: true});
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await Promise.all([press, release]);
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
  assert.equal(win.count('MozAfterPaint'), 0);
});

test('a press the door did not consume with the dropdown open takes the watch away', async () => {
  const {sent, win, document, command} = handler(source, {dropdownOpen: true, consumed: false});
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await Promise.all([press, release]);
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
  assert.equal(win.count('MozAfterPaint'), 0, 'no paint listener stays');
  assert.equal(document.count('popuphidden'), 0, 'no popuphidden listener stays');
});

test('negative control: the handler as it was holds the release of a consumed press for nothing', async () => {
  const old = source.replace('return rollup ? rollup.whenPainted : undefined;', 'return undefined;');
  assert.notEqual(old, source);
  const {sent, command} = handler(old, {dropdownOpen: true, consumed: true});
  const press = command('mousedown', 0);
  const release = command('mouseup', 0);
  await Promise.all([press, release]);
  assert.deepEqual(sent, ['mousedown', 'mouseup'], 'the old release goes with no paint after the rollup');
});
