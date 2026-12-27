// RULE: the point of an input event reaches the page as it was asked for, whatever the <browser> is doing in the chrome.
//
// The parent hands a mouse event, a drag event and a wheel to the page with the inverse of the matrix of the last paint
// (BrowserParent::TransformParentToChild of GetChildToParentConversionMatrix). Juggler used to make the point of the window
// itself, in JS, from the layout of the chrome of the moment (the <browser>'s getBoundingClientRect, added to the page's
// point): while the <browser> moves in the chrome (a notification bar slides in above it, 0 to 40 px) the layout and the
// matrix differ, and the page got another point than the one asked for (mousemove asked at (50, 40), arrived at (50, 78)).
// Now the handler gives each door the point relative to the <browser> and the <browser> itself, and the door makes the
// point of the window in C++ (dom/base/StealthJugglerInput.h, StealthJugglerWidgetPoint), with the same matrix the parent
// uses. This test reads the handler's side: the point it gives the door is the page's point times the zoom, the <browser>
// goes with it, and nothing of the layout of the chrome (the origin, `inWindow`) is read for an event.
//
// What this test does, from the tree and without a browser: it takes the real `_pagePixels`, `_dispatchMouseEvent`,
// `_dispatchWheelEvent` and the drag senders out of PageHandler.js and runs them on a handler whose <browser> sits where
// the chrome puts it at each step of the animation, and whose doors record what they are given.
//
// Negative control: the handler as it was (it added the origin of the <browser>) gives the door another point as the
// <browser> moves; see the last tests.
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
const strip = text => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/(^|[^:])\/\/[^\n]*/gm, '$1');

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

// A page handler with the real methods of `code`. The <browser> is at `placed.top` CSS pixels below the top of the chrome,
// the zoom is `zoom`, the device scale is `dpr`; every door records its arguments.
function handler(code, {zoom = 1, dpr = 1, humanize = null} = {}) {
  const placed = {left: 0, top: 0};
  const calls = [];
  const names = ['_pagePixels', '_dispatchMouseEvent', '_dispatchWheelEvent', '_sendMouseEvent', '_keepOwnEventId',
    '_disposeDragGestureWatcher', '_watchPopupOpenedByPress', '_dropPopupWatch', '_waitForPopupOfPress', '_pressOnArrival', '_endPress', '_watchRollupOfPress',
    '_pressAckOf', '_holdReleaseForItsPress', '_sendDragEvent', '_sendDragMove'];
  // The old handler read the origin in the layout of the chrome, in a method of its own.
  if (/^  _browserOrigin\(/m.test(code))
    names.push('_browserOrigin');
  const methods = names.map(name => methodText(code, name)).join(',\n');
  const make = new Function('EventWatcher', '_stealthfoxHumanize', 'setTimeout', 'clearTimeout', 'dump', 'tracePageHandler',
    'POPUP_SHOWN_WAIT_MS', 'return {\n' + methods + '\n};');
  class EventWatcher { dispose() {} }
  const object = make(EventWatcher, humanize || {enabled: () => false}, fn => { fn(); return 0; }, () => {}, () => {}, () => {}, 1000);
  const browser = {
    isRemoteBrowser: true,
    getBoundingClientRect: () => ({left: placed.left, top: placed.top, width: 1920, height: 1080}),
  };
  const door = {
    DEFAULT_MOUSE_POINTER_ID: 1,
    WHEEL_EVENT_ASYNC_ENABLED: 8,
    jugglerSendMouseEvent: (...args) => { calls.push({door: 'mouse', args}); return calls.length; },
    jugglerSendDragEvent: (...args) => { calls.push({door: 'drag', args}); return calls.length; },
    jugglerSendWheelEvent: (...args) => { calls.push({door: 'wheel', args}); object._wheelNotchWaiters.shift()(102); args[11](); return false; },
  };
  Object.assign(object, {
    _awaitFirstPaint: async () => {},
    _ownEventIds: new Set(),
    _dragGestureWatcher: null,
    _isDragging: false,
    _pendingEventWatchers: [],
    _pageEventSink: {},
    _contentPage: {send: async () => ({zoom})},
    _pageTarget: {
      _linkedBrowser: browser,
      _window: {windowUtils: door, devicePixelRatio: dpr, document: {addEventListener() {}, removeEventListener() {}}},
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
  return {h: object, placed, calls, browser};
}

const ticket = {mustWait: () => false, release() {}, tagged: false, birthToDeclare: () => 0, birthBefore: () => 0};
const move = (x, y, type = 'mousemove') => ({type, x, y, button: 0, clickCount: type === 'mousemove' ? 0 : 1, modifiers: 0, buttons: type === 'mouseup' ? 0 : 1});
// A mouse door call is (type, <browser>, x, y, ...).
const pointOf = call => ({browser: call.args[1], x: call.args[2], y: call.args[3]});

// The <browser> as the chrome has it at each step of a notification bar sliding in above it: 0 to 40 CSS pixels, and the
// scale of the window.
const STEPS = [0, 7, 20, 33, 40];
const SETTINGS = [{zoom: 1, dpr: 1}, {zoom: 1.0909, dpr: 1.25}, {zoom: 1, dpr: 1.5}, {zoom: 1.0909, dpr: 2}];

test('a mouse event is given the page\'s point times the zoom and the browser element, at every step of the browser element\'s move', async () => {
  for (const {zoom, dpr} of SETTINGS) {
    for (const type of ['mousemove', 'mousedown', 'mouseup']) {
      const {h, placed, calls, browser} = handler(source, {zoom, dpr});
      for (const top of STEPS) {
        placed.top = top;
        await h._dispatchMouseEvent(move(50, 40, type), null, ticket);
      }
      assert.equal(calls.length, STEPS.length, type + ': one event per step');
      for (const call of calls) {
        assert.equal(call.door, 'mouse');
        assert.equal(call.args[0], type);
        assert.deepEqual(pointOf(call), {browser, x: 50 * zoom, y: 40 * zoom}, type + ' at zoom ' + zoom + ' scale ' + dpr);
      }
    }
  }
});

test('the move off the web content is a point of the chrome: no <browser>, the corner of the window', async () => {
  const {h, calls} = handler(source);
  await h._dispatchMouseEvent(move(5000, 40), null, ticket);
  assert.equal(calls.length, 1);
  assert.deepEqual(pointOf(calls[0]), {browser: null, x: 0, y: 0});
});

test('the intermediate moves of the humanized trajectory are given the same way', async () => {
  const humanize = {
    enabled: () => true,
    trajectory: () => [[0, 0], [10, 8], [30, 20], [50, 40]],
    maxTimeS: () => 1,
    stepMs: () => 10,
    _gauss: () => 0,
  };
  const {h, placed, calls, browser} = handler(source, {zoom: 1.0909, dpr: 1.25, humanize});
  placed.top = 33;
  await h._dispatchMouseEvent(move(50, 40), null, ticket);
  assert.deepEqual(calls.map(pointOf), [
    {browser, x: 10 * 1.0909, y: 8 * 1.0909},
    {browser, x: 30 * 1.0909, y: 20 * 1.0909},
    {browser, x: 50 * 1.0909, y: 40 * 1.0909},
  ]);
});

test('a wheel is given the page\'s point times the zoom and the browser element, and answers when the page has it', async () => {
  for (const {zoom, dpr} of SETTINGS) {
    const {h, placed, calls, browser} = handler(source, {zoom, dpr});
    for (const top of STEPS) {
      placed.top = top;
      await h._dispatchWheelEvent({x: 50, y: 40, notchX: 0, notchY: 1, modifiers: 0, latency: 0}, ticket);
    }
    assert.equal(calls.length, STEPS.length);
    for (const call of calls) {
      assert.equal(call.door, 'wheel');
      assert.deepEqual({browser: call.args[0], x: call.args[1], y: call.args[2]}, {browser, x: 50 * zoom, y: 40 * zoom});
    }
  }
});

test('a drag event is given the point and the browser element it is sent with', () => {
  const {h, calls, browser} = handler(source);
  h._sendDragMove(h._pageTarget._window, browser, {x: 11, y: 22}, 0, 1);
  h._sendDragMove(h._pageTarget._window, browser, {x: 12, y: 23}, 0, 1);
  assert.deepEqual(calls.map(call => [call.args[0], call.args[1] === browser, call.args[2], call.args[3]]), [
    ['dragenter', true, 11, 22], ['dragover', true, 11, 22], ['dragover', true, 12, 23]]);
});

test('every drag event of the handler is sent with the <browser> its point is relative to', () => {
  // The callers: the two senders themselves pass the <browser> they were given on.
  const code = strip(source).replace(strip(methodText(source, '_sendDragMove')), '');
  const sends = [...code.matchAll(/this\._sendDragEvent\(([^;]*?)\);/g)].map(m => m[1]);
  const moves = [...code.matchAll(/this\._sendDragMove\(([^;]*?)\)/g)].map(m => m[1]);
  assert.ok(sends.length === 2 && moves.length === 2, 'the senders are found');
  for (const args of [...sends, ...moves])
    assert.match(args, /\bpage\.browser\b/, 'a drag event of the handler without its <browser>: ' + args);
});

test('nothing of the handler reads where the <browser> is in the window to make the point of an event', () => {
  const code = strip(source);
  assert.doesNotMatch(code, /_browserOrigin|inWindow|jugglerRollupForWheel|\.sendWheelEvent\(/);
  // The layout of the chrome is read for the size of the <browser> alone (`contains`), once, in the one place of the conversion.
  const reads = code.match(/getBoundingClientRect\(\)/g) || [];
  assert.equal(reads.length, 1, 'getBoundingClientRect is read in one place');
  const pagePixels = strip(methodText(source, '_pagePixels'));
  assert.match(pagePixels, /contains: \(x, y\) => \{\s*const rect = browser\.getBoundingClientRect\(\);\s*return x >= 0 && y >= 0 && x \* zoom <= rect\.width && y \* zoom <= rect\.height;/);
  assert.doesNotMatch(pagePixels, /rect\.(left|top)/);
  // The conversion is the zoom, and only that.
  assert.match(pagePixels, /inBrowser: \(x, y\) => \(\{ x: x \* zoom, y: y \* zoom \}\)/);
});

test('every mouse event is sent through one sender, with the <browser> before the point', () => {
  const code = strip(source);
  assert.equal(code.split('windowUtils.jugglerSendMouseEvent(').length - 1, 1, 'one call of the door');
  for (const call of code.matchAll(/this\._sendMouseEvent\(win,\s*([^)]*?)\n?\s*(?:\)|,\s*latency)/g)) {
    const args = call[1].replace(/\s+/g, ' ');
    assert.match(args, /^(?:type|'mousemove'), (?:page\.browser|null)/, 'the <browser> follows the type: ' + args);
  }
});

// ---- negative controls ------------------------------------------------------------------------------------------------

test('negative control: the handler as it was gives the door another point as the <browser> moves', async () => {
  // The handler of before: `_pagePixels` adds the origin of the layout of the <browser> to the page's point.
  const old = source.replace('inBrowser: (x, y) => ({ x: x * zoom, y: y * zoom }),',
      'inBrowser: (x, y) => ({ x: x * zoom, y: y * zoom + browser.getBoundingClientRect().top }),');
  assert.notEqual(old, source);
  const {h, placed, calls} = handler(old, {zoom: 1, dpr: 1});
  placed.top = 0;
  await h._dispatchMouseEvent(move(50, 40), null, ticket);
  placed.top = 40;
  await h._dispatchMouseEvent(move(50, 40), null, ticket);
  assert.deepEqual([calls[0], calls[1]].map(c => pointOf(c).y), [40, 80], 'the old handler asks for (50, 40) and sends (50, 80)');
});

test('negative control: a drop sent with no <browser> is found', () => {
  const noBrowser = source.replace("this._sendDragEvent(win, dropEffect !== 'none' ? 'drop' : 'dragexit', page.browser,",
      "this._sendDragEvent(win, dropEffect !== 'none' ? 'drop' : 'dragexit', null,");
  assert.notEqual(noBrowser, source);
  const sends = [...strip(noBrowser).matchAll(/this\._sendDragEvent\(([^;]*?)\);/g)].map(m => m[1]);
  assert.ok(sends.some(args => !/\bpage\.browser\b/.test(args)), 'a drop with no <browser> is found');
});

test('negative control: the origin read again in the conversion is found', () => {
  const old = source.replace('inBrowser: (x, y) => ({ x: x * zoom, y: y * zoom }),',
      'inBrowser: (x, y) => ({ x: x * zoom, y: y * zoom + browser.getBoundingClientRect().top }),');
  assert.notEqual(old, source);
  assert.equal((strip(old).match(/getBoundingClientRect\(\)/g) || []).length, 2, 'a second read of the layout is found');
});

// ---- the doors (dom/base/StealthJugglerInput.h, the idl) --------------------------------------------------------------------

const TREE = path.join(JUGGLER, '..');
const doorSource = fs.readFileSync(path.join(TREE, 'dom/base/StealthJugglerInput.h'), 'utf8');
const idl = fs.readFileSync(path.join(TREE, 'dom/interfaces/base/nsIDOMWindowUtils.idl'), 'utf8');

function blockFrom(code, at) {
  assert.ok(at >= 0, 'the text is in the source');
  const open = code.indexOf('{', code.indexOf(')', at));
  let depth = 0;
  for (let i = open; i < code.length; i++) {
    if (code[i] === '{') depth++;
    else if (code[i] === '}' && --depth === 0)
      return code.slice(at, i + 1);
  }
  throw new Error('unbalanced block');
}

// What the three doors and their one conversion must be, as text of the header.
function doorsProblem(code) {
  const text = strip(code);
  const helper = blockFrom(text, text.indexOf('StealthJugglerWidgetPoint(\n'));
  if (!/BrowserParent::GetFrom\(aBrowser\)/.test(helper) || !/parent->TransformChildToParent\(child\)/.test(helper))
    return 'the conversion does not go through the matrix of the <browser>\'s BrowserParent';
  if (!/if \(!aBrowser\) \{\s*return nsContentUtils::ToWidgetPoint\(point, aOffset, aPresContext\);/.test(helper))
    return 'a point with no <browser> is not a point of the chrome';
  if (!/FrameToWidgetOffset\(frame, aWidget\)/.test(helper))
    return 'a <browser> with no BrowserParent has no offset of its frame';
  for (const [name, args] of [['JugglerSendMouseEvent', /aBrowser, aX, aY/], ['JugglerSendDragEvent', /aBrowser, aX, aY/], ['JugglerSendWheelEvent', /aBrowser, aX, aY/]]) {
    const at = text.indexOf('nsDOMWindowUtils::' + name + '(');
    if (at < 0)
      return 'no door ' + name;
    const body = blockFrom(text, at);
    if (!/mozilla::dom::Element\* aBrowser/.test(body) || !args.test(body))
      return name + ' does not take the <browser> and the point of the page';
    if (!/StealthJugglerWidgetPoint\(\s*aBrowser, aX, aY, widget, offset, /.test(body))
      return name + ' does not make the point of the window with the one conversion';
    if (/ToWidgetPoint/.test(body))
      return name + ' makes a point of the window of its own';
  }
  // The wheel: the rollup is decided at the point, held only across the decision, then Mozilla's own SendWheelEvent sends it.
  const wheel = blockFrom(text, text.indexOf('nsDOMWindowUtils::JugglerSendWheelEvent('));
  const rollup = wheel.indexOf('StealthJugglerWheelRollup(');
  const consumed = wheel.indexOf('if (*aConsumed) {');
  const send = wheel.indexOf('return SendWheelEvent(');
  if (!(rollup > 0 && consumed > rollup && send > consumed))
    return 'the wheel is not decided, then sent, in this order';
  if (!/\{\s*mozilla::widget::nsAutoRollup autoRollup;[\s\S]*?StealthJugglerWheelRollup\([\s\S]*?\}\s*if \(\*aConsumed\)/.test(wheel))
    return 'the rollup is held beyond its own decision';
  if (!/StealthCssPointOfLayoutPoint\(\s*mozilla::ViewportUtils::VisualToLayout\(visualPoint,/.test(wheel))
    return 'the wheel does not hand the point over as the CSS point that ToWidgetPoint turns back';
  // No door calls the old, second conversion of the window point.
  if (/jugglerRollupForWheel|JugglerRollupForWheel/.test(text))
    return 'the apart rollup door is still there';
  return '';
}

test('the doors take the <browser> and the point of the page, and make the point of the window with one conversion', () => {
  assert.equal(doorsProblem(doorSource), '');
});

test('negative control: a door that makes its own point, a conversion with no matrix, a wheel sent before it is decided, are found', () => {
  const without = (from, to = '') => {
    assert.ok(doorSource.includes(from), 'the control changes something: ' + from);
    return doorSource.replace(from, to);
  };
  assert.notEqual(doorsProblem(without('parent->TransformChildToParent(child)', 'child')), '');
  assert.notEqual(doorsProblem(without('event.mRefPoint = StealthJugglerWidgetPoint(\n      aBrowser, aX, aY, widget, offset, presShell->GetPresContext());',
      'event.mRefPoint = nsContentUtils::ToWidgetPoint(mozilla::CSSPoint(aX, aY), offset, presShell->GetPresContext());')), '');
  assert.notEqual(doorsProblem(without('  if (*aConsumed) {\n    return NS_OK;\n  }\n', '')), '');
  assert.notEqual(doorsProblem(without('  {\n    mozilla::widget::nsAutoRollup autoRollup;\n    *aConsumed', '  mozilla::widget::nsAutoRollup autoRollup;\n  {\n    *aConsumed')), '');
});

// XPConnect takes 15 arguments at most, the return value of a non-void method among them.
const idlLine = name => {
  const line = idl.split('\n').find(l => new RegExp('\\b' + name + '\\(').test(l));
  assert.ok(line, name + ' is in the idl');
  return line;
};
const argumentsOf = line => (line.match(/\bin /g) || []).length + (/^\s*(\[[^\]]*\]\s*)?void /.test(line) ? 0 : 1);

test('the idl of the doors: the <browser> is an argument, and no door has more than XPConnect takes', () => {
  for (const name of ['jugglerSendMouseEvent', 'jugglerSendDragEvent', 'jugglerSendWheelEvent']) {
    const line = idlLine(name);
    assert.match(line, /in Element aBrowser/, name);
    assert.ok(argumentsOf(line) <= 15, name + ' has ' + argumentsOf(line) + ' arguments');
  }
  // The mouse door takes no argument that every caller would pass as the same constant.
  assert.doesNotMatch(idlLine('jugglerSendMouseEvent'), /aIgnoreRootScrollFrame/);
  // The event's own ten, and aBeginsDrag.
  assert.equal(argumentsOf(idlLine('jugglerSendMouseEvent')), 11);
  assert.ok(!/jugglerRollupForWheel/.test(idl), 'the apart rollup door is gone');
});

test('negative control: a door with one argument more than XPConnect takes is found', () => {
  const line = idlLine('jugglerSendMouseEvent');
  const extra = ' in boolean aExtra,'.repeat(16 - argumentsOf(line));
  assert.equal(argumentsOf(line.replace('in float aX,', 'in float aX,' + extra)), 16);
});
