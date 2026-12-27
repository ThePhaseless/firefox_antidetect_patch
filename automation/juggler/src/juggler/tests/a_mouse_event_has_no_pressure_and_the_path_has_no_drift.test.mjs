// RULE: a mouse has no pressure sensor, and the path the humanized mouse takes leans to no side.
//
// Retail Firefox on Windows writes a mouse event's pressure only for a pen (widget/windows/nsWindow.cpp), so MouseEvent.mozPressure of a mouse is 0, and the Pointer
// Events pressure is made by the engine from the buttons (ComputeMouseButtonPressure in widget/WidgetEventImpl.cpp: 0.5 while a button is down). Juggler passed 0.5 to
// the door whenever a button was down, which a page read in mozPressure. The vertical jitter of the humanized path added a Gaussian of mean 1 px, so every path
// leaned downwards.
//
// What this test does, from the tree and without a browser: the mouse door takes no pressure and gives each event 0 (read in its source); it runs the real
// `_dispatchMouseEvent` on a handler whose door records what it is given, on the direct move, the press, the release and the humanized move, and each call has
// exactly the arguments of the door's idl; what a page reads is in the wrapper's tests/test_a_mouse_has_no_pressure_as_a_real_mouse_e2e.py, against retail; and the real `_stealthfoxHumanize.trajectory` on a level curve, with a fixed sequence of random numbers, where what a point is off
// the line is the jitter.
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

// The text of a method of PageHandler (two spaces) or of the object of the humanized path.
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

function humanizeObject() {
  const at = source.indexOf('const _stealthfoxHumanize = {');
  assert.ok(at >= 0, 'the humanized path is in PageHandler.js');
  const end = source.indexOf('\n};\n', at);
  assert.ok(end > at, 'the object of the humanized path ends');
  return new Function('Services', 'return ' + source.slice(at + 'const _stealthfoxHumanize = '.length, end + 2) + ';')({prefs: {}});
}

function handler(humanize) {
  const calls = [];
  const names = ['_pagePixels', '_dispatchMouseEvent', '_sendMouseEvent', '_keepOwnEventId', '_disposeDragGestureWatcher', '_watchPopupOpenedByPress',
    '_dropPopupWatch', '_waitForPopupOfPress', '_pressOnArrival', '_endPress', '_watchRollupOfPress', '_pressAckOf', '_holdReleaseForItsPress', '_sendDragEvent', '_sendDragMove'];
  const methods = names.map(name => methodText(source, name)).join(',\n');
  const make = new Function('EventWatcher', '_stealthfoxHumanize', 'setTimeout', 'clearTimeout', 'dump', 'tracePageHandler', 'POPUP_SHOWN_WAIT_MS', 'return {\n' + methods + '\n};');
  class EventWatcher { dispose() {} }
  const object = make(EventWatcher, humanize, fn => { fn(); return 0; }, () => {}, () => {}, () => {}, 1000);
  const browser = {isRemoteBrowser: true, getBoundingClientRect: () => ({left: 0, top: 0, width: 1920, height: 1080})};
  const door = {
    DEFAULT_MOUSE_POINTER_ID: 1,
    jugglerSendMouseEvent: (...args) => { calls.push(args); return calls.length; },
  };
  Object.assign(object, {
    _awaitFirstPaint: async () => {},
    _ownEventIds: new Set(),
    _dragGestureWatcher: null,
    _isDragging: false,
    _pendingEventWatchers: [],
    _pageEventSink: {},
    _contentPage: {send: async () => ({zoom: 1})},
    _pageTarget: {
      _linkedBrowser: browser,
      _window: {windowUtils: door, devicePixelRatio: 1, document: {addEventListener() {}, removeEventListener() {}}},
      activateAndRun: async fn => await fn(),
      linkedBrowser: () => browser,
    },
    _adoptDragSessionIfStarted: async () => {},
    _endGesture() {},
    _lastPress: null,
    _chromeHandledEvents: new Set(),
    _whenInputHit: () => Promise.resolve(),
    _awaitBounded: async promise => { await promise; return 'done'; },
    _awaitInputHandled: async () => null,
    _parentDragSession: () => null,
    _dragStarted: () => false,
  });
  withArrival(object);
  return {h: object, calls};
}

const ticket = {mustWait: () => false, release() {}, tagged: false, birthToDeclare: () => 0, birthBefore: () => 0};
const event = (type, buttons) => ({type, x: 50, y: 40, button: 0, clickCount: type === 'mousemove' ? 0 : 1, modifiers: 0, buttons});
// The door's source is read inside the tests: a tree that lacks it (the parent of a fix, where only the series' files are) still runs the assertions on the calls.
const doorSource = () => fs.readFileSync(path.join(JUGGLER, '../dom/base/StealthJugglerInput.h'), 'utf8');
const doorArgumentsOfIdl = () => fs.readFileSync(path.join(JUGGLER, '../dom/interfaces/base/nsIDOMWindowUtils.idl'), 'utf8')
  .split('\n').find(line => /\bjugglerSendMouseEvent\(/.test(line)).match(/\bin \w[^,)]*/g);

// What the door does with the pressure of an event: it takes none from its caller and gives each event 0.
const pressureProblem = (args, code) =>
  args.some(a => /pressure/i.test(a)) ? 'the door takes a pressure'
  : !/mouseEventData\.mPressure\.Construct\(0\);/.test(code) ? 'the door does not give the event pressure 0' : '';

test('the mouse door takes no pressure and gives every event pressure 0', () => {
  const door = doorSource(), doorArguments = doorArgumentsOfIdl();
  assert.equal(pressureProblem(doorArguments, door), '');
  assert.notEqual(pressureProblem([...doorArguments, 'in float aPressure'], door), '');
  assert.notEqual(pressureProblem(doorArguments, door.replace('mPressure.Construct(0)', 'mPressure.Construct(0.5)')), '');
  assert.notEqual(pressureProblem(doorArguments, door.replace('  mouseEventData.mPressure.Construct(0);\n', '')), '');
});

test('a press, a release and a move with a button down or up give the door only what it takes', async () => {
  const off = {enabled: () => false};
  const on = {enabled: () => true, trajectory: () => [[0, 0], [10, 10], [20, 20], [50, 40]], maxTimeS: () => 1, stepMs: () => 0, _gauss: () => 0};
  const made = [];
  for (const humanize of [off, on]) {
    for (const [type, buttons] of [['mousemove', 0], ['mousedown', 1], ['mousemove', 1], ['mouseup', 0], ['mousedown', 2]]) {
      const {h, calls} = handler(humanize);
      await h._dispatchMouseEvent(event(type, buttons), null, ticket);
      assert.ok(calls.length > 0, type + ': the door was given an event');
      made.push({calls, what: type + ' with buttons ' + buttons + ', humanized ' + humanize.enabled()});
    }
  }
  // 0.5 is the pressure of a button down: no call carries it. Judged on every event before the idl is read.
  for (const {calls, what} of made)
    assert.ok(!calls.some(args => args.includes(0.5)), what + ': the door was given a pressure');
  const doorArguments = doorArgumentsOfIdl();
  for (const {calls, what} of made)
    assert.deepEqual([...new Set(calls.map(args => args.length))], [doorArguments.length], what);
});

test('the vertical jitter of the humanized path leans to no side', () => {
  const humanize = humanizeObject();
  humanize.stepMs = () => 10;
  // The curve is a level line at y = 500, so what a point of the path is off it is the jitter.
  humanize._curve = () => Array.from({length: 200}, (_, i) => [100 + i * 4, 500]);
  const random = Math.random;
  let seed = 1;
  let total = 0, points = 0;
  try {
    Math.random = () => (seed = (seed * 48271) % 2147483647) / 2147483647;
    for (let run = 0; run < 100; run++) {
      const made = humanize.trajectory(100, 500, 896, 500, 10);
      for (let i = 1; i < made.length - 1; i++) {
        total += made[i][1] - 500;
        points++;
      }
    }
  } finally {
    Math.random = random;
  }
  assert.ok(points > 1000, 'the paths were read (' + points + ' points)');
  assert.ok(Math.abs(total / points) < 0.1, 'the mean of the jitter is ' + (total / points) + ' px, a lean to one side');
});
