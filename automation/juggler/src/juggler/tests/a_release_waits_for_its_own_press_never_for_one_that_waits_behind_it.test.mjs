// RULE: the release of a click waits for the ack of the press that ARRIVED before it, never for the ack of a press that
// arrived after it and waits behind it at the gate.
//
// The client sends every event of a double click at once, each with its `stroke` and `at`: press 1, release 1, press 2,
// release 2. The gate of the page holds each of them until its instant and passes them one after the other. The press
// makes the promise of its ack, and the release waits for it (_holdReleaseForItsPress). The promise used to be made by
// the press when it began to be dispatched, which for press 2 is while release 1 still waits at the gate for its
// instant, and the release read "the last promise" when it passed the gate: so release 1 waited for the ack of press 2,
// and press 2 could not start until release 1 left the gate. Both stood still up to the bound of 5 s, and the release
// went on with a WARNING. Now the press makes its record on arrival, in order, before any await, and the release takes
// the record of the press before it (_pressOnArrival).
//
// What this test does, from the tree and without a browser: it takes the real `Page.dispatchMouseEvent`,
// `_dispatchMouseEvent`, the helpers of the press and of the release and the bounded wait out of PageHandler.js and runs
// them behind the real gate (StrokeBirth) on a handler whose door is a stub, whose activation is the global chain, whose
// ack of a mouse event is one the test gives, and whose clock and timers are the ones the test moves and fires: no time
// is waited for.
//
// Red on the handler as it was: the same file finds the methods the handler has (the old one has `_beginPress` where the
// new one has `_pressOnArrival`), and the answer it reads is `sent`. See also the negative control below, which puts the
// late reading back into the current code.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { settle } from './_turns.mjs';
import { StrokeBirth } from '../StrokeBirth.js';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'protocol/PageHandler.js'), 'utf8');

const find = (code, pattern) => code.search(new RegExp('^  (?:async )?' + pattern + '[(]', 'm'));

function textAt(code, at) {
  const open = code.indexOf('{', code.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < code.length; i++) {
    if (code[i] === '{') depth++;
    else if (code[i] === '}' && --depth === 0)
      return code.slice(at, i + 1);
  }
  throw new Error('unbalanced method');
}

class Target {
  constructor() { this.listeners = new Map(); }
  addEventListener(type, fn) { (this.listeners.get(type) || this.listeners.set(type, new Set()).get(type)).add(fn); }
  removeEventListener(type, fn) { this.listeners.get(type)?.delete(fn); }
}

// A page handler with the real methods of `code` that exist in it, behind the real gate of the page, on a clock the test
// moves. `pagePixels` is the call the press makes before it can be dispatched.
function handler(code, {pagePixels} = {}) {
  const sent = [];
  const timers = new Set();
  const acks = new Map();
  const sleepers = [];
  const clock = {t: 1000};
  const ids = [1, 2, 3, 4, 5, 6];
  const names = ['_dispatchMouseEvent', '_sendMouseEvent', '_keepOwnEventId', '_disposeDragGestureWatcher',
    '_watchPopupOpenedByPress', '_dropPopupWatch', '_waitForPopupOfPress', '_pressOnArrival', '_endPress',
    '_watchRollupOfPress', '_beginPress', '_pressAckOf', '_holdReleaseForItsPress', '_awaitBounded'];
  const methods = names.filter(name => find(code, name) >= 0).map(name => textAt(code, find(code, name)));
  const command = find(code, "\\['Page\\.dispatchMouseEvent'\\]");
  assert.ok(command >= 0, 'Page.dispatchMouseEvent is a method of PageHandler');
  methods.push(textAt(code, command));
  const make = new Function('EventWatcher', '_stealthfoxHumanize', 'setTimeout', 'clearTimeout', 'dump', 'tracePageHandler',
    'POPUP_SHOWN_WAIT_MS', 'helper', 'PageTarget', 'ChromeUtils', 'return {\n' + methods.join(',\n') + '\n};');
  class EventWatcher { dispose() {} }
  const object = make(EventWatcher, {enabled: () => false},
    (fn, ms) => { const t = {fn, ms}; timers.add(t); return t; }, t => { timers.delete(t); },
    () => {}, () => {}, 1000, {on: () => ({}), removeListeners() {}}, {Events: {DialogOpened: 'DialogOpened'}}, {now: () => 0});
  const door = {
    DEFAULT_MOUSE_POINTER_ID: 1,
    jugglerSendMouseEvent: (...args) => { sent.push(args[0]); return ids.shift(); },
  };
  const page = {contains: () => true, browser: {}, inBrowser: (x, y) => ({x, y})};
  let chain = Promise.resolve();
  // The page's own gate, on the test's clock: an event that is early sleeps until the test moves the clock.
  const gate = new StrokeBirth({now: () => clock.t, sleep: () => new Promise(resolve => { sleepers.push(resolve); })});
  Object.assign(object, {
    _awaitFirstPaint: async () => {},
    _ownEventIds: new Set(),
    _chromeHandledEvents: new Set(),
    _dragGestureWatcher: null,
    _isDragging: false,
    _popupOfPress: null,
    _popupWatch: null,
    _lastPress: null,
    _pressHandled: null,
    _rollupPaint: null,
    _pendingEventWatchers: [],
    _pageEventSink: {},
    _pageTarget: {
      _window: {windowUtils: door, document: new Target()},
      activateAndRun: fn => { const result = chain.then(fn); chain = result.catch(() => {}); return result; },
      linkedBrowser: () => ({isRemoteBrowser: true}),
      dialogs: () => [],
    },
    _inputGate: () => gate,
    _pagePixels: pagePixels || (async () => page),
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
  // The clock reaches `t`: every event that sleeps for its instant wakes, and the turns that follow run.
  const advanceTo = async t => {
    clock.t = t;
    for (const wake of sleepers.splice(0))
      wake();
    await settle();
  };
  // One command of a stroke, as the client sends it: all of them in the turn they are made, none awaited.
  const send = (type, at, stroke = 's1') => object['Page.dispatchMouseEvent']({
    type, x: 10, y: 20, button: 0, clickCount: 1, modifiers: 0, buttons: type === 'mouseup' ? 0 : 1, stroke, at, latency: 0});
  return {h: object, sent, timers, ack, advanceTo, send};
}

const shows = sent => JSON.stringify(sent);

test('a double click sent at once: release 1 is handed over at the ack of press 1, without the ack of press 2', async () => {
  const {sent, ack, advanceTo, send} = handler(source);
  const all = [send('mousedown', 0), send('mouseup', 80), send('mousedown', 160), send('mouseup', 240)];
  await settle();
  assert.deepEqual(sent, ['mousedown'], 'press 1 is handed over; release 1 waits for its instant: ' + shows(sent));
  ack(1);
  await advanceTo(1080);
  assert.deepEqual(sent, ['mousedown', 'mouseup'],
    'release 1 was not handed over at the ack of press 1 (id 1), its instant being come; sent so far: ' + shows(sent) +
    '. It waits for the ack of press 2, which waits behind it at the gate');
  await advanceTo(1160);
  assert.deepEqual(sent, ['mousedown', 'mouseup', 'mousedown'], 'press 2 follows release 1: ' + shows(sent));
  ack(3);
  await advanceTo(1240);
  await Promise.all(all);
  assert.deepEqual(sent, ['mousedown', 'mouseup', 'mousedown', 'mouseup']);
});

test('a single click: the release waits for the ack of its press and is handed over after it, as before', async () => {
  const {sent, ack, advanceTo, send} = handler(source);
  const all = [send('mousedown', 0), send('mouseup', 80)];
  await settle();
  await advanceTo(1080);
  assert.deepEqual(sent, ['mousedown'], 'the ack of the press has not come: the release is held: ' + shows(sent));
  ack(1);
  await Promise.all(all);
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
});

test('a second release has no press to wait for: the record is taken by the first', async () => {
  const {h, sent, ack, advanceTo, send} = handler(source);
  const all = [send('mousedown', 0), send('mouseup', 80), send('mouseup', 160)];
  assert.equal(h._lastPress, null, 'the release took the record of the press on arrival');
  await settle();
  ack(1);
  await advanceTo(1080);
  await advanceTo(1160);
  await Promise.all(all);
  assert.deepEqual(sent, ['mousedown', 'mouseup', 'mouseup']);
});

test('a press that failed before it was handed over does not hold its release', async () => {
  let calls = 0;
  const {sent, advanceTo, send} = handler(source, {
    pagePixels: async () => {
      if (++calls === 1)
        throw new Error('the page is gone');
      return {contains: () => true, browser: {}, inBrowser: (x, y) => ({x, y})};
    },
  });
  const press = send('mousedown', 0).catch(e => e.message);
  const release = send('mouseup', 80);
  await settle();
  await advanceTo(1080);
  await release;
  assert.equal(await press, 'the page is gone');
  assert.deepEqual(sent, ['mouseup'], 'the release went on at once: ' + shows(sent));
});

test('negative control: a release that reads the last press when it passes the gate (as it was) waits for press 2', async () => {
  // The late reading put back: the press leaves its record where the release looks for it at the gate, and the release
  // takes it there, not the one it took on arrival.
  const old = source
      .replace('this._lastPress = {handled, settle, rollup: null};', 'this._lastPress = this._latestPress = {handled, settle, rollup: null};')
      .replace('await this._holdReleaseForItsPress(press);', 'await this._holdReleaseForItsPress(this._latestPress);');
  assert.notEqual(old, source);
  assert.ok(old.includes('this._holdReleaseForItsPress(this._latestPress)'), 'the release reads the latest press at the gate');
  const {sent, ack, advanceTo, send} = handler(old);
  send('mousedown', 0);
  send('mouseup', 80);
  send('mousedown', 160);
  send('mouseup', 240);
  await settle();
  ack(1);
  await advanceTo(1080);
  assert.deepEqual(sent, ['mousedown'], 'the old release is stuck behind the ack of press 2: ' + shows(sent));
});
