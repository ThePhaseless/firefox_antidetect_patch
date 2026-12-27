// RULE: the mouse and the wheel read the page, and its geometry (`_pagePixels()`), when the event is BORN, after the
// gate of the page, never when the command arrives.
//
// The client sends a stroke at once, each command at its own planned instant; the gate holds an early command until its
// instant (and a release until the press it ends has been handled). Between the arrival and the birth the page may
// navigate, or its zoom may change. `_dispatchMouseEvent` and `_dispatchWheelEvent` used to read `_pagePixels()` first
// (the zoom in effect in the content process, the <browser>) and use it after the gate: a release held beyond a navigation
// was given the geometry of the document that was gone (and an error, where that read is of a window that is dead), and
// every held event went to the door at the zoom of its arrival. Now the read is after the gate, still under the ticket (the
// command after it reads after this one, as the order of the page asks).
//
// What this test does, from the tree and without a browser: it takes the real `Page.dispatchMouseEvent`,
// `_dispatchMouseEvent`, `Page.dispatchWheelEvent`, `_dispatchWheelEvent`, `_pagePixels` and the helpers of the press out of
// PageHandler.js and runs them behind the real gate (StrokeBirth), on a handler whose doors record what they are given
// (the point, and the document that was alive at that moment), whose content process answers the zoom the test sets, and
// whose clock the test moves. Nothing waits for a time: the test waits for the answer of the command, or for the door.
//
// Red on the code as it was: see the messages of each test (an error "the document of the page is gone"; the point at the
// zoom of the arrival).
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
  addEventListener() {}
  removeEventListener() {}
}

// A page handler with the real methods of `code`, behind the real gate of the page, on a clock the test moves.
// `world.zoom` is what the content process answers for `effectiveZoom`; `world.generation` is the document that is alive
// (`navigate()` replaces it). `strict` makes the geometry of a document that is gone throw when it is used, as a read of a
// dead window does.
function handler(code, {strict = false} = {}) {
  const world = {zoom: 1, generation: 1, mouse: [], wheel: [], clock: {t: 1000}, sleepers: [], acks: new Map()};
  const names = ['_pagePixels', '_dispatchMouseEvent', '_dispatchWheelEvent', '_sendMouseEvent', '_keepOwnEventId',
    '_disposeDragGestureWatcher', '_watchPopupOpenedByPress', '_dropPopupWatch', '_waitForPopupOfPress', '_pressOnArrival',
    '_endPress', '_watchRollupOfPress', '_pressAckOf', '_holdReleaseForItsPress', '_awaitBounded'];
  const methods = names.filter(name => find(code, name) >= 0).map(name => textAt(code, find(code, name)));
  for (const command of ["\\['Page\\.dispatchMouseEvent'\\]", "\\['Page\\.dispatchWheelEvent'\\]"]) {
    const at = find(code, command);
    assert.ok(at >= 0, command + ' is a method of PageHandler');
    methods.push(textAt(code, at));
  }
  const make = new Function('EventWatcher', '_stealthfoxHumanize', 'setTimeout', 'clearTimeout', 'dump', 'tracePageHandler',
    'POPUP_SHOWN_WAIT_MS', 'helper', 'PageTarget', 'ChromeUtils', 'return {\n' + methods.join(',\n') + '\n};');
  class EventWatcher { dispose() {} }
  const object = make(EventWatcher, {enabled: () => false}, (fn, ms) => ({fn, ms}), () => {}, () => {}, () => {}, 1000,
    {on: () => ({}), removeListeners() {}}, {Events: {DialogOpened: 'DialogOpened'}}, {now: () => 0});
  const ids = [1, 2, 3, 4, 5, 6];
  const door = {
    DEFAULT_MOUSE_POINTER_ID: 1,
    WHEEL_EVENT_ASYNC_ENABLED: 8,
    // (type, <browser>, x, y, ...): the point the door is given and the document that was alive when it was given.
    jugglerSendMouseEvent: (...args) => {
      world.mouse.push({type: args[0], x: args[2], y: args[3], generation: world.generation});
      return ids.shift();
    },
    jugglerSendWheelEvent: (...args) => {
      world.wheel.push({x: args[1], y: args[2], generation: world.generation});
      // The content says what the notch is worth (a notch of a stroke is not waited for), then the delivery is called.
      world.h._wheelNotchWaiters?.shift()?.(102);
      args[11]();
      return false;
    },
  };
  // What `_pagePixels` reads: the page's size and zoom of the instant it is read, kept by the <browser> and the content
  // process. When `strict`, what was read for a document that is gone throws when it is used.
  const browser = {isRemoteBrowser: true, getBoundingClientRect: () => ({left: 0, top: 0, width: 1920, height: 1080})};
  if (strict) {
    const read = object._pagePixels;
    object._pagePixels = async function() {
      const generation = world.generation;
      const page = await read.call(this);
      const guard = fn => (...args) => {
        if (generation !== world.generation)
          throw new Error('the document of the page is gone (the geometry was read for document ' + generation + ', the alive one is ' + world.generation + ')');
        return fn(...args);
      };
      return {browser: page.browser, contains: guard(page.contains), inBrowser: guard(page.inBrowser)};
    };
  }
  let chain = Promise.resolve();
  const gate = new StrokeBirth({now: () => world.clock.t, sleep: () => new Promise(resolve => world.sleepers.push(resolve))});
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
    _contentPage: {send: async () => ({zoom: world.zoom})},
    _pageTarget: {
      _linkedBrowser: browser,
      _window: {windowUtils: door, document: new Target()},
      activateAndRun: fn => { const result = chain.then(fn); chain = result.catch(() => {}); return result; },
      linkedBrowser: () => browser,
      dialogs: () => [],
    },
    _inputGate: () => gate,
    _adoptDragSessionIfStarted: async () => {},
    _endGesture() {},
    _dragStarted: () => false,
    _awaitInputHandled: async () => null,
    _whenInputHit: id => {
      if (!world.acks.has(id)) {
        let resolve;
        const promise = new Promise(r => { resolve = r; });
        world.acks.set(id, {promise, resolve});
      }
      return world.acks.get(id).promise;
    },
  });
  world.h = object;
  world.ack = id => { object._whenInputHit(id); world.acks.get(id).resolve(); };
  world.navigate = () => { world.generation++; };
  world.advanceTo = async t => {
    world.clock.t = t;
    for (const wake of world.sleepers.splice(0))
      wake();
    await settle();
  };
  // One command of a stroke as the client sends it: in the turn it is made, not awaited. The answer is the error, or null.
  world.mouseCommand = (type, at, stroke = 's1') => object['Page.dispatchMouseEvent']({
    type, x: 10, y: 20, button: 0, clickCount: 1, modifiers: 0, buttons: type === 'mouseup' ? 0 : 1, stroke, at, latency: 0,
  }).then(() => null, error => error.message);
  world.wheelCommand = (at, stroke = 'w1') => object['Page.dispatchWheelEvent']({
    x: 10, y: 20, button: 0, notchX: 0, notchY: 1, modifiers: 0, stroke, at, latency: 0,
  }).then(() => null, error => error.message);
  return world;
}

test('a release held at the gate beyond a navigation is dispatched to the document that is alive, with no error', async () => {
  const w = handler(source, {strict: true});
  const press = w.mouseCommand('mousedown', 0);
  const release = w.mouseCommand('mouseup', 80);
  await settle();
  assert.deepEqual(w.mouse.map(e => e.type), ['mousedown'], 'the press is handed over; the release waits for its instant');
  w.ack(1);
  // The press navigates: the page the release arrived for is gone before the release is born.
  w.navigate();
  await w.advanceTo(1080);
  const error = await release;
  assert.equal(error, null, 'the release answered with the error of the dead document: ' + error);
  assert.equal(await press, null);
  assert.deepEqual(w.mouse.map(e => [e.type, e.generation]), [['mousedown', 1], ['mouseup', 2]],
      'the release reaches the live document (given to the door: ' + JSON.stringify(w.mouse) + ')');
});

test('a held mouse event is given the zoom of the instant it is born, not the zoom of its arrival', async () => {
  const w = handler(source);
  const first = w.mouseCommand('mousemove', 0);
  const second = w.mouseCommand('mousemove', 80);
  await first;
  await settle();
  assert.deepEqual(w.mouse.map(e => [e.x, e.y]), [[10, 20]], 'the first goes out at once, at zoom 1');
  w.zoom = 2;   // the zoom changes while the second waits for its instant
  await w.advanceTo(1080);
  assert.equal(await second, null);
  assert.deepEqual(w.mouse.map(e => [e.x, e.y]), [[10, 20], [20, 40]],
      'the second is at the zoom of its birth, 2 (given to the door: ' + JSON.stringify(w.mouse.map(e => [e.x, e.y])) + ')');
});

test('a held wheel is given the zoom of the instant it is born, not the zoom of its arrival', async () => {
  const w = handler(source);
  const first = w.wheelCommand(0);
  const second = w.wheelCommand(80);
  await first;
  await settle();
  assert.deepEqual(w.wheel.map(e => [e.x, e.y]), [[10, 20]], 'the first goes out at once, at zoom 1');
  w.zoom = 2;
  await w.advanceTo(1080);
  assert.equal(await second, null);
  assert.deepEqual(w.wheel.map(e => [e.x, e.y]), [[10, 20], [20, 40]],
      'the second is at the zoom of its birth, 2 (given to the door: ' + JSON.stringify(w.wheel.map(e => [e.x, e.y])) + ')');
});
