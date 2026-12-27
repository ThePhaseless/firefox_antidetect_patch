// RULE: (1) the release of a click waits, on the condition and not on a time, for the popup its press opened to say
// `popupshown`; (2) a right click is a mousedown at the press, then a mouseup and a contextmenu at the release, as on
// Windows.
//
// (1) The press of a click on a select makes the content process ask the parent for the dropdown (Forms:ShowDropDown).
// The popup goes through `showing`, and its state becomes `open` only after its first layout, just before `popupshown`.
// SelectParent passes a mouseup on only when the state is `open`, so a release that Juggler sends a round trip behind
// the press, while the popup is still `showing`, is dropped and the page never sees it (a real mouse is a human's time
// behind its press). The release waits on `popupshown` of the popup that opened since the press, at most
// POPUP_SHOWN_WAIT_MS, and then goes on and says so in the log. No other release and no press waits.
//
// (2) Windows sends WM_CONTEXTMENU after WM_RBUTTONUP, so a page sees mousedown, mouseup, auxclick, contextmenu. The
// auxclick is the engine's own, made after the mouseup: Juggler sends mousedown at the press and mouseup, contextmenu at
// the release. The retail cells are in the catalogue of the window geometry (round 9, the right press on the anchor).
//
// What this test does, from the tree and without a browser: it takes the real `_dispatchMouseEvent` and its helpers out
// of PageHandler.js and runs them on a handler whose door is a stub, whose window has a document and a popup that fire
// the events a test tells them to, and whose timer is one the test fires.
//
// Negative control: the handler as it was (contextmenu at the press, no wait) fails the same checks; see the last test.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { settle } from './_turns.mjs';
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

// An event target that records its listeners and fires them when told.
class Target {
  constructor() { this.listeners = new Map(); }
  addEventListener(type, fn) { (this.listeners.get(type) || this.listeners.set(type, new Set()).get(type)).add(fn); }
  removeEventListener(type, fn) { this.listeners.get(type)?.delete(fn); }
  fire(type, event = {}) { for (const fn of [...(this.listeners.get(type) || [])]) fn({target: this, ...event}); }
  count() { let n = 0; for (const set of this.listeners.values()) n += set.size; return n; }
}

// A popup of the browser window, `showing` until the test says it is open.
function popup(id = 'ContentSelectDropdownPopup', state = 'showing') {
  const p = new Target();
  Object.assign(p, {id, state, localName: 'menupopup', getAttribute: () => null});
  return p;
}

// A page handler with the real methods of `code`: a door that answers `ids` in turn, a document, and a timer that the
// test fires (`timers`) and that is never a time.
function handler(code, ids) {
  const sent = [];
  const waits = [];
  const log = [];
  const timers = new Set();
  const document = new Target();
  const names = ['_dispatchMouseEvent', '_sendMouseEvent', '_keepOwnEventId', '_disposeDragGestureWatcher',
    '_watchPopupOpenedByPress', '_dropPopupWatch', '_waitForPopupOfPress', '_pressOnArrival', '_endPress', '_watchRollupOfPress', '_pressAckOf', '_holdReleaseForItsPress'];
  const methods = names.map(name => methodText(code, name)).join(',\n');
  const make = new Function('EventWatcher', '_stealthfoxHumanize', 'setTimeout', 'clearTimeout', 'dump', 'tracePageHandler',
    'POPUP_SHOWN_WAIT_MS', 'return {\n' + methods + '\n};');
  class EventWatcher {
    dispose() {}
  }
  const fakeSetTimeout = fn => { const t = {fn}; timers.add(t); return t; };
  const fakeClearTimeout = t => { timers.delete(t); };
  const object = make(EventWatcher, {enabled: () => false}, fakeSetTimeout, fakeClearTimeout,
    text => { log.push(text); }, () => {}, 1000);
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
    _popupOfPress: null,
    _popupWatch: null,
    _pendingEventWatchers: [],
    _pageEventSink: {},
    _pageTarget: {
      _window: {windowUtils: door, document},
      activateAndRun: async fn => await fn(),
      linkedBrowser: () => ({isRemoteBrowser: true}),
    },
    _pagePixels: async () => page,
    _adoptDragSessionIfStarted: async () => {},
    _endGesture() {},
    _dragStarted: () => false,
    _lastPress: null,
    _chromeHandledEvents: new Set(),
    _whenInputHit: () => Promise.resolve(),
    _awaitBounded: async promise => { await promise; return 'done'; },
    _awaitInputHandled: async (id, type) => { waits.push(type + ' ' + id); return null; },
  });
  withArrival(object);
  return {h: object, sent, waits, log, timers, document};
}

const ticket = {mustWait: () => false, release() {}, tagged: false, birthToDeclare: () => 0, birthBefore: () => 0};
const event = (type, button = 0) => ({type, x: 10, y: 20, button, clickCount: 1, modifiers: 0, buttons: type === 'mouseup' ? 0 : 1});

test('a right click is a mousedown at the press, then a mouseup and a contextmenu at the release, and each waits for its last event', async () => {
  const {h, sent, waits} = handler(source, [1, 2, 3]);
  await h._dispatchMouseEvent(event('mousedown', 2), null, ticket);
  assert.deepEqual(sent, ['mousedown'], 'the press sends no contextmenu');
  assert.deepEqual(waits, ['mousedown 1']);
  await h._dispatchMouseEvent(event('mouseup', 2), null, ticket);
  assert.deepEqual(sent, ['mousedown', 'mouseup', 'contextmenu'], 'mousedown, then mouseup and contextmenu (the auxclick is the engine\'s, between them)');
  assert.deepEqual(waits, ['mousedown 1', 'mouseup 3']);
});

test('a left click sends a mousedown and a mouseup, no contextmenu', async () => {
  const {h, sent} = handler(source, [1, 2]);
  await h._dispatchMouseEvent(event('mousedown'), null, ticket);
  await h._dispatchMouseEvent(event('mouseup'), null, ticket);
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
});

test('the release does not go while the popup its press opened is showing, and goes when the popup says popupshown', async () => {
  const {h, sent, document, timers} = handler(source, [1, 2]);
  await h._dispatchMouseEvent(event('mousedown'), null, ticket);
  // The parent handles Forms:ShowDropDown: the popup fires popupshowing and is `showing`.
  const select = popup();
  document.fire('popupshowing', {target: select});
  let released = false;
  const release = h._dispatchMouseEvent(event('mouseup'), null, ticket).then(() => { released = true; });
  await settle();
  assert.deepEqual(sent, ['mousedown'], 'the release is held');
  assert.equal(released, false);
  assert.equal(timers.size, 1, 'and the bound is armed');
  // The first layout is done: the state is open just before popupshown.
  select.state = 'open';
  select.fire('popupshown');
  await release;
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
  assert.equal(timers.size, 0, 'the bound is cleared');
  assert.equal(select.count(), 0, 'and no listener is left on the popup');
  assert.equal(document.count(), 0, 'nor on the document');
});

test('a popup that never says popupshown holds the release for the bound only, and the log says so', async () => {
  const {h, sent, log, timers} = handler(source, [1, 2]);
  await h._dispatchMouseEvent(event('mousedown'), null, ticket);
  h._popupOfPress = popup();
  const release = h._dispatchMouseEvent(event('mouseup'), null, ticket);
  await settle();
  assert.deepEqual(sent, ['mousedown']);
  assert.equal(timers.size, 1);
  [...timers][0].fn();           // the bound passes
  await release;
  assert.deepEqual(sent, ['mousedown', 'mouseup'], 'the release goes on');
  assert.equal(log.length, 1);
  assert.match(log[0], /ContentSelectDropdownPopup did not say popupshown within 1000 ms/);
});

test('a popup that goes away while the release waits ends the wait', async () => {
  const {h, sent} = handler(source, [1, 2]);
  await h._dispatchMouseEvent(event('mousedown'), null, ticket);
  const select = popup();
  h._popupOfPress = select;
  const release = h._dispatchMouseEvent(event('mouseup'), null, ticket);
  await settle();
  select.state = 'hiding';
  select.fire('popuphiding');
  await release;
  assert.deepEqual(sent, ['mousedown', 'mouseup']);
});

test('no other release waits: no popup opened, a popup already open, a tooltip, and a popup of an earlier press', async () => {
  // no popup opened by the press
  let c = handler(source, [1, 2]);
  await c.h._dispatchMouseEvent(event('mousedown'), null, ticket);
  await c.h._dispatchMouseEvent(event('mouseup'), null, ticket);
  assert.deepEqual(c.sent, ['mousedown', 'mouseup']);
  assert.equal(c.timers.size, 0);
  // a popup that is open already
  c = handler(source, [1, 2]);
  await c.h._dispatchMouseEvent(event('mousedown'), null, ticket);
  c.document.fire('popupshowing', {target: popup('x', 'open')});
  await c.h._dispatchMouseEvent(event('mouseup'), null, ticket);
  assert.deepEqual(c.sent, ['mousedown', 'mouseup']);
  assert.equal(c.timers.size, 0);
  // a tooltip is not rolled up by a press and is not waited for
  c = handler(source, [1, 2]);
  await c.h._dispatchMouseEvent(event('mousedown'), null, ticket);
  const tip = popup('tip');
  tip.localName = 'tooltip';
  c.document.fire('popupshowing', {target: tip});
  await c.h._dispatchMouseEvent(event('mouseup'), null, ticket);
  assert.deepEqual(c.sent, ['mousedown', 'mouseup']);
  assert.equal(c.timers.size, 0);
  // the popup of an earlier press is not the next press's
  c = handler(source, [1, 2, 3, 4]);
  await c.h._dispatchMouseEvent(event('mousedown'), null, ticket);
  c.document.fire('popupshowing', {target: popup()});
  await c.h._dispatchMouseEvent(event('mousedown'), null, ticket);
  await c.h._dispatchMouseEvent(event('mouseup'), null, ticket);
  assert.deepEqual(c.sent, ['mousedown', 'mousedown', 'mouseup']);
  assert.equal(c.timers.size, 0);
});

test('negative control: the handler as it was sent the contextmenu at the press and the release while the popup was showing', async () => {
  const old = source
      .replace("await sendEvents(['mousedown']);", "await sendEvents(button === 2 ? ['mousedown', 'contextmenu'] : ['mousedown']);")
      .replace("      if (type === 'mouseup')" + String.fromCharCode(10) + "        await this._holdReleaseForItsPress(press);" + String.fromCharCode(10), '');
  assert.notEqual(old, source);
  assert.ok(!old.includes('await this._holdReleaseForItsPress('), 'the wait is taken out of the release');
  assert.ok(old.includes("button === 2 ? ['mousedown', 'contextmenu']"), 'the contextmenu is back at the press');
  const right = handler(old, [1, 2]);
  await right.h._dispatchMouseEvent(event('mousedown', 2), null, ticket);
  assert.deepEqual(right.sent, ['mousedown', 'contextmenu'], 'the old press sends the contextmenu');
  const held = handler(old, [1, 2]);
  await held.h._dispatchMouseEvent(event('mousedown'), null, ticket);
  held.h._popupOfPress = popup();
  await held.h._dispatchMouseEvent(event('mouseup'), null, ticket);
  assert.deepEqual(held.sent, ['mousedown', 'mouseup'], 'the old release goes at once, while the popup is showing');
  assert.equal(held.timers.size, 0, 'and waited for nothing');
});
