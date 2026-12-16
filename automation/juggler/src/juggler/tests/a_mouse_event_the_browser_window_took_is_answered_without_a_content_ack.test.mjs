// RULE: a mouse event that the parent handled in the browser window and did not forward to the content process (an
// open popup takes it: the select dropdown, the context menu) has no content ack to wait for, so `Page.dispatchMouseEvent`
// answers at once for it. An event the parent did forward is waited for as ever.
//
// The parent says which it was: PresShell notifies the ack in the parent process too, with a third token read after
// the event was handled (layout/base/StealthJugglerAck.h): "<type> <id> remote" when the event was posted to the
// content process (EventStateManager::HandleCrossProcessEvent), "<type> <id> chrome" when it was not. The page handler
// records the "chrome" ids, and `_awaitInputHandled` answers for them without the wait: the landing of an armed event
// as "not landed, handled by the browser window", null for a plain event (the result of the command stays {}), the
// armed entry taken out of the mux either way. A page whose <browser> is not remote has its own frame tree acking in
// the parent process, and keeps the wait.
//
// What this test does, from the tree and without a browser: it takes the real methods out of PageHandler.js, runs
// them on a handler with a stub of the bounded wait (which records that a wait began), and feeds the observer the
// strings the parent notifies.
//
// Negative control: the handler without the shortcut waits for a "chrome" id (the wait that expires after 5 s in the
// product), and an id the parent said "remote" waits in both handlers.
//
// Run: node --test juggler/tests/*.test.mjs

import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { ContentMux } from '../ContentMux.js';

const JUGGLER = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = fs.readFileSync(path.join(JUGGLER, 'protocol/PageHandler.js'), 'utf8');

// The text of the method `name` of the class, comments and all, by matching its braces.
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

// A page handler with only what the answer path touches, the real methods of `code`, and the wait stubbed to record
// that it began (and to answer, as an ack would).
function handler(code, {remote = true} = {}) {
  const waits = [];
  const mux = new ContentMux({pageTarget: {}, name: 'x', createChannel: () => ({})});
  const names = ['_onParentMouseAck', '_handledByTheBrowserWindow', '_awaitInputHandled', '_landingVerdict'];
  const methods = names.map(name => methodText(code, name)).join(',\n');
  const object = new Function('return {\n' + methods + '\n};')();
  Object.assign(object, {
    _chromeHandledEvents: new Set(),
    _landingVerdicts: new Map(),
    _contentChannel: mux,
    _pageTarget: {linkedBrowser: () => ({isRemoteBrowser: remote})},
    _whenInputHit: () => Promise.resolve(),
    _awaitBounded: async (promise, what) => { waits.push(what); await promise; return 'done'; },
  });
  return {h: object, mux, waits};
}

const arm = (mux, rootId, rootToken) => {
  const muxToken = ++mux._nextToken;
  mux._armed.set(muxToken, {rootId, rootToken});
  return muxToken;
};

const TOPIC = 'juggler-mouse-event-hit-renderer';

test('a "chrome" event answers at once: null for a plain event, so the result of the command stays {}', async () => {
  const {h, waits} = handler(source);
  h._onParentMouseAck(null, TOPIC, 'mouseup 41 chrome');
  assert.equal(await h._awaitInputHandled(41, 'mouseup', 0), null);
  assert.deepEqual(waits, [], 'no wait began');
  // The command turns null into {} (`landing ? {landing} : {}`), as for a click that was acked.
  assert.match(source, /const landing = await this\._awaitInputHandled\([^;]*\);\s*return landing \? \{ landing \} : \{\};/);
});

test('a "chrome" event with an armed landing answers "not landed" and the armed entry is taken out of the mux', async () => {
  const {h, mux, waits} = handler(source);
  const token = arm(mux, 7, 1);
  h._onParentMouseAck(null, TOPIC, 'mousedown 42 chrome');
  assert.deepEqual(await h._awaitInputHandled(42, 'mousedown', token),
                   {type: 'mousedown', landed: false, seen: 0, on: 'handled by the browser window (a popup)'});
  assert.deepEqual(waits, []);
  assert.equal(mux.armedEntry(token), undefined, 'the armed landing does not stay in the mux');
});

test('a "remote" event is waited for, as ever, and is not recorded', async () => {
  const {h, waits} = handler(source);
  h._onParentMouseAck(null, TOPIC, 'mouseup 43 remote');
  assert.equal(h._chromeHandledEvents.size, 0);
  assert.equal(await h._awaitInputHandled(43, 'mouseup', 0), null);
  assert.deepEqual(waits, ['mouse event 43']);
});

test('an event nobody notified is waited for, and so is a string with no third token', async () => {
  const {h, waits} = handler(source);
  h._onParentMouseAck(null, TOPIC, 'mouseup 44');
  h._onParentMouseAck(null, TOPIC, 'mouseup');
  h._onParentMouseAck(null, TOPIC, 'mouseup 0 chrome');
  assert.equal(h._chromeHandledEvents.size, 0);
  await h._awaitInputHandled(44, 'mouseup', 0);
  await h._awaitInputHandled(45, 'mouseup', 0);
  assert.deepEqual(waits, ['mouse event 44', 'mouse event 45']);
});

test('a page whose <browser> is not remote keeps the wait: its own frame tree acks in the parent process', async () => {
  const {h, waits} = handler(source, {remote: false});
  h._onParentMouseAck(null, TOPIC, 'mousedown 46 chrome');
  await h._awaitInputHandled(46, 'mousedown', 0);
  assert.deepEqual(waits, ['mouse event 46']);
});

test('the answer is read once, and the record is bounded', async () => {
  const {h, waits} = handler(source);
  h._onParentMouseAck(null, TOPIC, 'mouseup 50 chrome');
  assert.equal(await h._awaitInputHandled(50, 'mouseup', 0), null);
  await h._awaitInputHandled(50, 'mouseup', 0);
  assert.deepEqual(waits, ['mouse event 50'], 'the second ask for the same id finds no record');
  for (let id = 100; id < 400; id++)
    h._onParentMouseAck(null, TOPIC, 'mousemove ' + id + ' chrome');
  assert.equal(h._chromeHandledEvents.size, 256);
  assert.equal(h._chromeHandledEvents.has(100), false, 'the oldest went first');
  assert.equal(h._chromeHandledEvents.has(399), true);
});

test('the observer is one of the listeners that the page handler removes when it is disposed', () => {
  assert.match(source, /this\._eventListeners = \[[\s\S]*?helper\.addObserver\(this\._onParentMouseAck\.bind\(this\), 'juggler-mouse-event-hit-renderer'\),[\s\S]*?\n    \];/);
  assert.match(source, /this\._disposed = true;[\s\S]*?helper\.removeListeners\(this\._eventListeners\)/);
});

test('negative control: the handler without the shortcut waits for a "chrome" event', async () => {
  const old = source.replace(/\n      \/\/ A popup of the browser window took the event[\s\S]*?\n      }\n(?=      \/\/ The root that owns the landing)/, '\n');
  assert.notEqual(old, source, 'the shortcut was found and taken out');
  const {h, waits} = handler(old);
  h._onParentMouseAck(null, TOPIC, 'mouseup 60 chrome');
  await h._awaitInputHandled(60, 'mouseup', 0);
  assert.deepEqual(waits, ['mouse event 60'], 'the old handler waits for an ack that never comes');
});
